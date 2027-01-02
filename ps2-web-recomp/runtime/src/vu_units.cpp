// DW3 XL: each soldier's VU1 work on a worker thread.
//
// In a battle 97% of VU1 program calls are three programs, run soldier by soldier: 7D0F (once per
// soldier: turns the uploaded bone matrices into the ones the mesh programs use, in place), then
// about 100 calls of the skinned-mesh program 7967 and a dozen of the rigid-mesh program A8E8.
// Measured (PS2_VU_ISOLATE, 500 frames, every GIF byte equal): a soldier's output does not depend
// on what the previous soldier left behind, only on the registers the last other program left, on
// the uploads, and on vi14 (which output buffer the next mesh call uses; every mesh call flips it).
//
// So the thread that runs VIF1 stops running these programs itself. From a soldier's 7D0F on it
// records what happens to VU1 into a unit: the uploads (each UNPACK, to be repeated word for word)
// and the program calls. A unit starts from a copy of VU1 memory and registers as that thread has
// them and belongs to one worker, which replays it on that copy as the records arrive. For every
// program call a placeholder goes down the GIF path in place of the packet; whoever draws (the
// render thread, or this thread when there is none) waits there for the worker's packet. Order is
// therefore what it always was.
//
// The VIF1 thread's own VU1 state falls behind while units are out: it gets the uploads but not
// what the programs wrote. sync() waits for the workers and copies the last unit's memory and
// registers back; it runs before anything else may look: any other program, MSCNT, a microcode
// upload, a reset, a state save. A unit only ever starts at a 7D0F or right after a sync.
//
// PS2_DW3_DRAW_THREADS=<n>: worker threads (0 = off; default from cpu_threads / the core count).
// PS2_DW3_DRAW_LOG=1: counts every 600 syncs.
#include "vu_units.hpp"

#include "soldier_mesh.hpp"
#include "vu_micro.hpp"

#include "gs/gif.hpp"
#include "gs/gs.hpp"
#ifdef PS2_GPU
#include "gs/gpu/gpu.hpp"
#endif
#include "gs/queue.hpp"
#include "hw.hpp"
#include "vif.hpp"

#include "ps2/settings.hpp"
#include "ps2/system.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <immintrin.h>
#include <mutex>
#include <new>
#include <thread>
#include <vector>

namespace ps2::vu::units {

namespace {

constexpr std::uint64_t kBones = 0x7D0F0838A8040756ull, kSkin = 0x7967228480FB6869ull, kRigid = 0xA8E813D9CE674BC1ull;
constexpr std::uint32_t kMaxRuns = 512, kMaxOps = 4096, kBlock = 1u << 16;
// How many units may be unfinished at once (the recorder waits above the first until the count is
// back at the second). PS2_DW3_ALIVE=<most> sets them (resume at five eighths of it).
const std::uint32_t kMaxAlive = [] { const char *e = std::getenv("PS2_DW3_ALIVE"); return e ? static_cast<std::uint32_t>(std::max(8, std::atoi(e))) : 320u; }();
const std::uint32_t kResumeAlive = kMaxAlive * 5 / 8;

// Fixed blocks of memory handed round between units: what a unit records and what it produces
// must not move while another thread reads it.
std::mutex g_block_mutex;
std::vector<std::uint8_t *> g_free_blocks;

std::uint8_t *take_block() {
    {
        const std::lock_guard<std::mutex> lock(g_block_mutex);
        if (!g_free_blocks.empty()) {
            std::uint8_t *b = g_free_blocks.back();
            g_free_blocks.pop_back();
            return b;
        }
    }
    return static_cast<std::uint8_t *>(_mm_malloc(kBlock, 64));
}

struct Arena {  // one writer
    std::vector<std::uint8_t *> blocks, big;
    std::uint32_t used = kBlock;
    std::uint8_t *take(std::uint32_t bytes) {
        bytes = (bytes + 15u) & ~15u;
        if (bytes > kBlock) {
            big.push_back(static_cast<std::uint8_t *>(_mm_malloc(bytes, 64)));
            return big.back();
        }
        if (used + bytes > kBlock) {
            blocks.push_back(take_block());
            used = 0;
        }
        std::uint8_t *p = blocks.back() + used;
        used += bytes;
        return p;
    }
    void clear() {
        {
            const std::lock_guard<std::mutex> lock(g_block_mutex);
            g_free_blocks.insert(g_free_blocks.end(), blocks.begin(), blocks.end());
        }
        for (std::uint8_t *b : big) _mm_free(b);
        blocks.clear();
        big.clear();
        used = kBlock;
    }
};

struct Op {
    ProgramFn fn;               // a program call, or null: an upload
    std::uint32_t top, itop, run;
    std::uint32_t cmd;
    const std::uint32_t *data;
    vif::UnpackState state;
    const Block *block;         // a whole block, `data` its start; run: its first
    std::uint32_t tops[2];
};
static_assert(sizeof(Op) % 16 == 0);

}

struct Unit {
    alignas(64) std::uint8_t image[16384];
    Vu0Regs regs;
    Op *ops[kMaxOps];
    std::atomic<std::uint32_t> op_count{0}, op_sleeper{0};
    std::atomic<bool> closed{false}, finished{false};
    struct Result {
        const std::uint8_t *data;
        std::uint32_t qwc;
        gs::BakedRun baked;
    } results[kMaxRuns];
    gs::BakedPart parts[kMaxRuns];        // the strips of joined ones, by run
    std::uint32_t batch[4], batches = 0;  // the batches whose data it reads in place
    alignas(64) std::atomic<std::uint32_t> runs_done{0};  // the worker's; the render side waits on this
    std::atomic<std::uint32_t> waiting{0};    // someone sleeps on runs_done
    alignas(64) std::uint32_t runs = 0;       // recording side
    // Holds: the recording side's, the worker's, and one per placeholder. The placeholders' are
    // put in up front for the most runs a unit can have and the unused ones taken back when the
    // unit closes, so while a unit is drawn only the drawing thread touches this.
    alignas(64) std::atomic<std::uint32_t> refs{0};
    Arena in, out;
};

namespace {

// Units: a free list, a queue for the workers, and what the recording thread keeps to itself.
std::mutex g_pool_mutex;
std::condition_variable g_pool_cv;
std::deque<Unit *> g_queue;
std::vector<Unit *> g_free_units;
std::atomic<std::uint32_t> g_alive{0}, g_unfinished{0}, g_progress{0}, g_progress_sleeper{0};
std::atomic<std::uint64_t> g_busy_ns{0};
std::atomic<std::uint32_t> g_batch_users[256];
unsigned g_workers = 0;

Unit *g_open = nullptr, *g_last = nullptr;  // recording thread only
bool g_deferred = false;                    // units have run since the last sync
std::uint16_t g_parity = 0;                 // vi14 as it will be after everything recorded so far
std::uint64_t g_stat_units = 0, g_stat_runs = 0, g_stat_syncs = 0, g_stat_other = 0, g_stat_sync_ns = 0, g_stat_room_ns = 0, g_stat_cause[4] = {};
std::uint64_t g_stat_keys[8][2] = {};

std::atomic<std::uint64_t> g_stat_render_wait_ns{0}, g_stat_render_waits{0}, g_stat_idle_ns{0};

std::uint64_t now_ns() { return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); }

void wake(std::atomic<std::uint32_t> &word, const std::atomic<std::uint32_t> &sleeper);

void release(Unit *u, std::uint32_t holds = 1) {
    if (u->refs.fetch_sub(holds, std::memory_order_acq_rel) != holds) return;
    u->in.clear();
    u->out.clear();
    {
        const std::lock_guard<std::mutex> lock(g_pool_mutex);
        g_free_units.push_back(u);
    }
    // The recorder, when it has run out of room, sleeps until a good part of the units are back:
    // one wake-up for many units, not one each.
    const std::uint32_t left = g_alive.fetch_sub(1, std::memory_order_seq_cst) - 1;
    g_progress.fetch_add(1, std::memory_order_seq_cst);
    if (left <= kResumeAlive) wake(g_progress, g_progress_sleeper);
}

// Waits for `word` to move on from `seen`: a short spin, then asleep (a millisecond at most, in
// case a wake-up is missed). Whoever changes the word wakes the sleeper when `sleeper` is set.
void pause_for(std::atomic<std::uint32_t> &word, std::uint32_t seen, std::atomic<std::uint32_t> &sleeper) {
    static const int spin_for = spins(300);
    for (int spin = 0; spin < spin_for; ++spin) {
        if (word.load(std::memory_order_acquire) != seen) return;
        _mm_pause();
    }
    sleeper.store(1, std::memory_order_seq_cst);
    if (word.load(std::memory_order_seq_cst) == seen) gs::queue::wait_briefly(word, seen, 1);
    sleeper.store(0, std::memory_order_release);
}

void wake(std::atomic<std::uint32_t> &word, const std::atomic<std::uint32_t> &sleeper) {
    if (sleeper.load(std::memory_order_seq_cst)) gs::queue::notify(word);
}

// Records and vertices of one strip after another, so that strips in a row can be drawn as one.
struct Chunk {
    static constexpr std::uint32_t kRecords = 1024, kVertices = 1024;
    std::uint32_t *recs = nullptr, *verts = nullptr;
    std::uint16_t *first = nullptr;
    std::uint32_t records = 0, vertices = 0, serial = 0;
    void renew(Arena &a) {
        std::uint8_t *p = a.take(kRecords * gs::gpu::kBakeRecordWords * 4 + kVertices * gs::gpu::kBakeVertexWords * 4 + kRecords * 2);
        verts = reinterpret_cast<std::uint32_t *>(p);
        recs = verts + kVertices * gs::gpu::kBakeVertexWords;
        first = reinterpret_cast<std::uint16_t *>(recs + kRecords * gs::gpu::kBakeRecordWords);
        records = vertices = 0;
        ++serial;
    }
};

struct Sink {
    Unit *unit;
    std::uint32_t run;
    bool kicked;
    Chunk *chunk = nullptr;  // a block's strips go here
    bool mute = false;       // a program run only for what it leaves behind: its packet goes nowhere
};

// The packet a mesh program sends is two register writes (texture and clamp) and one triangle
// strip. With the few values of GS state the strip's triangle records depend on (gpu::BakeParams,
// as the render thread last had them), the records are made here, on the worker; the render
// thread takes them if those values still hold when the packet's turn comes, and otherwise makes
// them itself as before. PS2_DW3_BAKE=0 turns this off.
void bake(Unit &u, Unit::Result &r, Chunk *chunk) {
#ifdef PS2_GPU
    static const bool on = [] { const char *e = std::getenv("PS2_DW3_BAKE"); return !e || std::atoi(e) != 0; }();
    if (!on) return;
    static const bool log = std::getenv("PS2_DW3_DRAW_LOG") != nullptr;
    // (the log: why a packet was not baked, and how much of the work that is)
    static std::atomic<std::uint64_t> missed[6], missed_qw[6], calls;
    const auto miss = [&](int why, std::uint64_t detail) {
        if (!log) return;
        missed[why].fetch_add(1);
        if (missed_qw[why].fetch_add(r.qwc) < 64) std::fprintf(stderr, "[bake-miss] reason %d detail %llX, %u qwords\n", why, static_cast<unsigned long long>(detail), r.qwc);
    };
    if (log && calls.fetch_add(1) % 500000 == 499999)
        std::fprintf(stderr, "[bake-miss] of %llu packets: not packed %llu (%llu qw), register %llu (%llu qw), ends at registers %llu (%llu qw), other tag %llu (%llu qw), no values yet or other context %llu (%llu qw)\n", static_cast<unsigned long long>(calls.load()), static_cast<unsigned long long>(missed[1].load()), static_cast<unsigned long long>(missed_qw[1].load()), static_cast<unsigned long long>(missed[2].load()), static_cast<unsigned long long>(missed_qw[2].load()), static_cast<unsigned long long>(missed[3].load()), static_cast<unsigned long long>(missed_qw[3].load()), static_cast<unsigned long long>(missed[4].load()), static_cast<unsigned long long>(missed_qw[4].load()), static_cast<unsigned long long>(missed[5].load()), static_cast<unsigned long long>(missed_qw[5].load()));
    const std::uint8_t *p = r.data;
    std::uint32_t i = 0, reg_count = 0, tags = 0, regs[4];
    std::uint64_t values[4];
    bool few_regs = true;
    while (i < r.qwc) {
        ++tags;
        std::uint64_t tag[2];
        std::memcpy(tag, p + static_cast<std::size_t>(i) * 16, 16);
        const std::uint32_t nloop = static_cast<std::uint32_t>(tag[0]) & 0x7FFFu, flg = static_cast<std::uint32_t>(tag[0] >> 58) & 3u, nreg = static_cast<std::uint32_t>(tag[0] >> 60) & 0xFu;
        const bool eop = (tag[0] >> 15) & 1u, pre = (tag[0] >> 46) & 1u;
        const std::uint32_t prim = static_cast<std::uint32_t>(tag[0] >> 47) & 0x7FFu;
        if (flg != 0) return miss(1, tag[0]);
        if (nreg == 1 && (tag[1] & 0xFu) == 0xEu) {  // register writes: only ones that leave the strip's records alone
            if (pre || i + 1 + nloop > r.qwc) return miss(2, 0xFFF);
            for (std::uint32_t k = 0; k < nloop; ++k) {
                std::uint64_t reg, value;
                std::memcpy(&value, p + static_cast<std::size_t>(i + 1 + k) * 16, 8);
                std::memcpy(&reg, p + static_cast<std::size_t>(i + 1 + k) * 16 + 8, 8);
                if (reg_count < 4) regs[reg_count] = static_cast<std::uint32_t>(reg & 0xFFu), values[reg_count] = value, ++reg_count;
                else few_regs = false;
                switch (reg & 0xFFu) {
                case 0x06: case 0x07: case 0x08: case 0x09: case 0x14: case 0x15: case 0x16: case 0x17: case 0x34: case 0x35: case 0x36: case 0x37: case 0x3B: case 0x3F: break;
                default: return miss(2, reg & 0xFFu);
                }
            }
            if (eop) return miss(3, 0);
            i += 1 + nloop;
            continue;
        }
        if (nreg != 3 || (tag[1] & 0xFFFu) != 0x412u || !pre || !eop || ((prim & 7u) != 4u && (prim & 7u) != 3u) || (prim & 0x100u) || nloop < 3 || i + 1 + 3 * nloop != r.qwc) return miss(4, (tag[0] >> 32 << 32) | (tag[1] & 0xFFFFFFFFu));
        gs::gpu::BakeParams params;
        if (!gs::gpu::published_bake_params(params) || ((params.prim ^ prim) & 0x200u)) return miss(5, prim);  // nothing known yet, or for the other context
        params.prim = prim;
        const std::uint8_t *vertices = p + static_cast<std::size_t>(i + 1) * 16;
        const std::uint32_t triangles = (prim & 7u) == 3u ? nloop / 3 : nloop - 2;
        std::uint32_t *recs, *verts;
        std::uint16_t *first;
        if (chunk && triangles <= Chunk::kRecords && nloop <= Chunk::kVertices) {
            if (!chunk->recs || chunk->records + triangles > Chunk::kRecords || chunk->vertices + nloop > Chunk::kVertices) chunk->renew(u.out);
            recs = chunk->recs + static_cast<std::size_t>(chunk->records) * gs::gpu::kBakeRecordWords;
            verts = chunk->verts + static_cast<std::size_t>(chunk->vertices) * gs::gpu::kBakeVertexWords;
            first = chunk->first + chunk->records;
        } else {
            recs = reinterpret_cast<std::uint32_t *>(u.out.take(triangles * gs::gpu::kBakeRecordWords * 4));
            verts = reinterpret_cast<std::uint32_t *>(u.out.take(nloop * gs::gpu::kBakeVertexWords * 4));
            first = reinterpret_cast<std::uint16_t *>(u.out.take(triangles * 2));
        }
        gs::BakedRun &b = r.baked;
        b.records = gs::gpu::bake_strip(params, vertices, nloop, recs, verts, first, b.tried, b.held, b.box);
        b.verts = verts;
        b.vertices = vertices;
        b.count = nloop;
        b.first = first;
        b.xyoffset = params.xyoffset;
        b.scissor = params.scissor;
        b.scale = params.scale;
        b.prim = params.prim;
        b.owner = &u;
        b.release = [](void *unit, std::uint32_t holds) { release(static_cast<Unit *>(unit), holds); };
        b.fast = few_regs;
        b.reg_count = few_regs ? reg_count : 0;
        b.tags = tags;
        for (std::uint32_t k = 0; k < b.reg_count; ++k) b.regs[k] = regs[k], b.values[k] = values[k];
        gs::gpu::strip_tail(prim, vertices, nloop, b.tail, b.tail_count, b.st, b.rgbaq, b.q);
        b.recs = recs;
        return;
    }
#else
    (void)u;
    (void)r;
    (void)chunk;
#endif
}

void sink_kick(void *ctx, const std::uint8_t *packet, std::uint32_t qwc) {
    Sink &s = *static_cast<Sink *>(ctx);
    if (s.mute) return;
    if (s.kicked) {  // these programs kick once; a second packet has nowhere to go
        halt("a soldier's VU1 program sent two packets");
        return;
    }
    static const bool log = std::getenv("PS2_DW3_DRAW_LOG") != nullptr;
    static std::atomic<int> shown{0};
    if (log && shown.fetch_add(1) < 6) {
        std::uint64_t w[8];
        std::memcpy(w, packet, 64);
        std::fprintf(stderr, "[draw] packet of %u qwords: %016llX %016llX | %016llX %016llX | %016llX %016llX | %016llX %016llX\n", qwc, static_cast<unsigned long long>(w[0]), static_cast<unsigned long long>(w[1]),
                     static_cast<unsigned long long>(w[2]), static_cast<unsigned long long>(w[3]), static_cast<unsigned long long>(w[4]), static_cast<unsigned long long>(w[5]), static_cast<unsigned long long>(w[6]), static_cast<unsigned long long>(w[7]));
    }
    std::uint8_t *to = s.unit->out.take(qwc * 16);
    std::memcpy(to, packet, static_cast<std::size_t>(qwc) * 16);
    s.unit->results[s.run].data = to;
    s.unit->results[s.run].qwc = qwc;
    bake(*s.unit, s.unit->results[s.run], s.chunk);
    s.kicked = true;
}

void publish_runs(Unit &u, std::uint32_t done) {
    u.runs_done.store(done, std::memory_order_release);
    if (u.waiting.load(std::memory_order_acquire)) gs::queue::notify(u.runs_done);
}

// Strip `r` right after those joined in `head`: drawn as one with them when the packets set the same
// registers to the same values and the records follow one another in the chunk.
bool same_look(const gs::BakedRun &a, const gs::BakedRun &b) {
    if (a.prim != b.prim || a.xyoffset != b.xyoffset || a.scissor != b.scissor || a.scale != b.scale || a.reg_count != b.reg_count) return false;
    for (std::uint32_t k = 0; k < a.reg_count; ++k)
        if (a.regs[k] != b.regs[k] || a.values[k] != b.values[k]) return false;
    return true;
}

// PS2_HW_SKIN_CHECK=1: each skinned strip's packet against soldier_mesh.cpp's version of it.
void check_skin(Unit &u, const Block &block, std::uint32_t strip, const Unit::Result &r) {
    static std::atomic<std::uint64_t> strips{0}, vertices{0}, other_size{0}, no_pose{0}, held{0}, place[4], deep[3], colour[3], tex{0}, outside_box{0};
    static std::atomic<int> shown{0};
    const soldier::Mesh &m = *block.mesh;
    if (!soldier::pose_fits(u.regs)) {
        no_pose.fetch_add(1);
        return;
    }
    static thread_local std::vector<std::uint32_t> words;
    words.resize(soldier::pose_words(m.rows));
    soldier::Pose p;
    p.rows = m.rows;
    p.data = words.data();
    soldier::take_pose(p, u.regs, u.image);
    const auto look = std::find_if(m.looks.begin(), m.looks.end(), [&](const auto &l) { return strip < l.first_strip + l.strips; });
    std::uint8_t mine[(4 + 3 * 75) * 16];
    const std::uint32_t qwc = soldier::strip_packet(m, *look, strip, p, mine);
    if (qwc != r.qwc || std::memcmp(mine, r.data, 48) != 0 || std::memcmp(mine + 48, r.data + 48, 12) != 0) {
        other_size.fetch_add(1);
        if (shown.fetch_add(1) < 5) {
            std::uint64_t a[8], b[8];
            std::memcpy(a, r.data, 64);
            std::memcpy(b, mine, 64);
            std::fprintf(stderr, "[skin-check] %u quadwords, mine %u; head %016llX %016llX | %016llX %016llX, mine %016llX %016llX | %016llX %016llX\n", r.qwc, qwc, static_cast<unsigned long long>(a[0]), static_cast<unsigned long long>(a[1]),
                         static_cast<unsigned long long>(a[6]), static_cast<unsigned long long>(a[7]), static_cast<unsigned long long>(b[0]), static_cast<unsigned long long>(b[1]), static_cast<unsigned long long>(b[6]), static_cast<unsigned long long>(b[7]));
        }
        return;
    }
    int box[4];
    soldier::look_box(m, *look, p, box);
    for (std::uint32_t at = 4; at < qwc; at += 3) {
        std::int32_t a[12], b[12];
        std::memcpy(a, r.data + static_cast<std::size_t>(at) * 16, 48);
        std::memcpy(b, mine + static_cast<std::size_t>(at) * 16, 48);
        vertices.fetch_add(1);
        if (a[0] != b[0] || a[1] != b[1] || a[2] != b[2]) tex.fetch_add(1);
        const bool adc = (a[11] >> 15) & 1;
        if ((a[11] & 0xFFFF) != (b[11] & 0xFFFF)) held.fetch_add(1);
        if (adc) continue;
        const auto off = [](std::int32_t x, std::int32_t y) { return static_cast<std::uint32_t>(std::abs(static_cast<std::int64_t>(x) - y)); };
        const std::uint32_t xy = std::max(off(a[8], b[8]), off(a[9], b[9])), z = off(a[10] >> 4, b[10] >> 4), c = std::max({off(a[4] & 255, b[4] & 255), off(a[5] & 255, b[5] & 255), off(a[6] & 255, b[6] & 255), off(a[7] & 255, b[7] & 255)});
        place[std::min(xy, 3u)].fetch_add(1);
        deep[z == 0 ? 0 : z == 1 ? 1 : 2].fetch_add(1);
        colour[std::min(c, 2u)].fetch_add(1);
        if (a[8] < box[0] || a[9] < box[1] || a[8] > box[2] || a[9] > box[3]) outside_box.fetch_add(1);
    }
    if (strips.fetch_add(1) % 1000000 == 999999)
        std::fprintf(stderr, "[skin-check] %llu strips, %llu vertices: place same %llu, 1/16 off %llu, 2/16 %llu, more %llu; depth same %llu, 1 off %llu, more %llu; colour same %llu, 1 off %llu, more %llu; texture other %llu; no-draw word other %llu; outside the box %llu; strips of another shape %llu, no pose %llu\n",
                     static_cast<unsigned long long>(strips.load()), static_cast<unsigned long long>(vertices.load()), static_cast<unsigned long long>(place[0].load()), static_cast<unsigned long long>(place[1].load()), static_cast<unsigned long long>(place[2].load()), static_cast<unsigned long long>(place[3].load()),
                     static_cast<unsigned long long>(deep[0].load()), static_cast<unsigned long long>(deep[1].load()), static_cast<unsigned long long>(deep[2].load()), static_cast<unsigned long long>(colour[0].load()), static_cast<unsigned long long>(colour[1].load()), static_cast<unsigned long long>(colour[2].load()),
                     static_cast<unsigned long long>(tex.load()), static_cast<unsigned long long>(held.load()), static_cast<unsigned long long>(outside_box.load()), static_cast<unsigned long long>(other_size.load()), static_cast<unsigned long long>(no_pose.load()));
}

// Skinned blocks left to the graphics card (soldier_mesh.hpp): the worker only takes the person's pose
// and says what goes with it. The program is not run, so what it leaves in VU1's registers and memory
// is made up for (settle) before anything else runs, and when the unit ends.
struct MeshWork {
    soldier::Pose *pose = nullptr;
    const Op *skipped = nullptr;  // the last block that was not run
};

bool mesh_block(Unit &u, const Op &op, MeshWork &work) {
#ifdef PS2_GPU
    static const bool keep_off = std::getenv("PS2_HW_SKIN_CHECK") != nullptr || std::getenv("PS2_RING_HASH") != nullptr;
    if (keep_off || !gs::gpu::mesh_on() || !soldier::pose_fits(u.regs)) return false;
    const soldier::Mesh &m = *op.block->mesh;
    static thread_local std::uint32_t usual_rows = 0;  // the last pose's: the next person is most likely of the same build
    soldier::Pose *p = work.pose;
    if (!p || p->rows < m.rows || !soldier::same_registers(*p, u.regs)) {
        const std::uint32_t rows = p ? std::max(p->rows, m.rows) : std::max(m.rows, m.rows + 60 >= usual_rows ? usual_rows : 0u);
        const std::uint32_t words = soldier::pose_words(rows);
        std::uint8_t *at = u.out.take(static_cast<std::uint32_t>(sizeof(soldier::Pose)) + ((words + 7u) & ~7u) * 4 + 16);
        p = new (at) soldier::Pose;
        p->rows = rows;
        p->words = words;
        p->data = reinterpret_cast<std::uint32_t *>((reinterpret_cast<std::uintptr_t>(p + 1) + 15u) & ~static_cast<std::uintptr_t>(15));
        soldier::take_pose(*p, u.regs, u.image);
        work.pose = p;
        usual_rows = rows;
    }
    static const bool verify = std::getenv("PS2_HW_SKIN_VERIFY") != nullptr;
    if (verify) {  // that nothing since the pose was taken has changed the matrices
        static std::atomic<std::uint64_t> stale{0}, looked{0};
        if (std::memcmp(p->data + soldier::kPoseHeader * 4, u.image + soldier::kLightRows * 16, static_cast<std::size_t>(p->rows) * 16) != 0 ||
            std::memcmp(p->data + (soldier::kPoseHeader + p->rows) * 4, u.image + soldier::kPlaceRows * 16, static_cast<std::size_t>(p->rows) * 16) != 0)
            stale.fetch_add(1);
        if (looked.fetch_add(1) % 200000 == 199999) std::fprintf(stderr, "[skin-verify] %llu blocks, %llu with a pose out of date\n", static_cast<unsigned long long>(looked.load()), static_cast<unsigned long long>(stale.load()));
    }
    for (std::uint32_t k = 0; k < m.looks.size(); ++k) {
        const soldier::Mesh::Look &l = m.looks[k];
        Unit::Result &r = u.results[op.run + l.first_strip];
        r.data = nullptr;
        r.qwc = 0;
        r.baked = gs::BakedRun{};
        gs::BakedRun &b = r.baked;
        b.mesh = &m;
        b.pose = p;
        b.look = k;
        b.runs = l.strips;
        b.count = l.vertices;
        b.tried = l.triangles;
        b.prim = l.prim;
        b.reg_count = l.reg_count;
        for (std::uint32_t i = 0; i < l.reg_count; ++i) b.regs[i] = l.regs[i], b.values[i] = l.values[i];
        b.owner = &u;
        b.release = [](void *unit, std::uint32_t holds) { release(static_cast<Unit *>(unit), holds); };
        soldier::look_box(m, l, *p, b.box);
    }
    if (op.block->runs & 1u) u.regs.vi[14] = static_cast<std::uint16_t>(1u - u.regs.vi[14]);
    work.skipped = &op;
    publish_runs(u, op.run + op.block->runs);
    return true;
#else
    (void)u, (void)op, (void)work;
    return false;
#endif
}

// Runs the last strip of the last block that was not run, for what it leaves behind.
void settle(Unit &u, WorkerVu1 &w, Sink &sink, MeshWork &work) {
    if (!work.skipped) return;
    const Op &op = *work.skipped;
    work.skipped = nullptr;
    const std::vector<BlockStep> &steps = op.block->steps;
    std::size_t end = steps.size();
    while (end && !steps[end - 1].fn) --end;
    std::size_t begin = end - 1;
    while (begin && !steps[begin - 1].fn) --begin;
    const std::uint32_t tops = op.tops[(op.block->runs - 1) & 1u];
    for (std::size_t k = begin; k < end; ++k)
        std::memcpy(u.image + (tops + steps[k].at) * 16u, reinterpret_cast<const std::uint8_t *>(op.data) + steps[k].from, static_cast<std::size_t>(steps[k].qwords) * 16);
    u.regs.vi[14] = static_cast<std::uint16_t>(1u - u.regs.vi[14]);  // (as it was before that strip; it turns it back)
    w.top = tops;
    w.itop = op.itop;
    sink.mute = true;
    steps[end - 1].fn(u.regs, u.image);
    sink.mute = false;
    if (w.escaped) halt("a soldier's VU1 program left its translation");
}

void execute_block(Unit &u, const Op &op, WorkerVu1 &w, Sink &sink, Chunk &chunk) {
    static const bool join = [] { const char *e = std::getenv("PS2_DW3_JOIN"); return !e || std::atoi(e) != 0; }();   // =0: every strip on its own
    constexpr std::uint32_t kMostJoined = 128;
    const auto *data = reinterpret_cast<const std::uint8_t *>(op.data);
    w.itop = op.itop;
    std::uint32_t run = op.run, half = 0, head = 0, head_serial = 0, head_vertices = 0;
    bool open = false;  // strips [head, run) are being joined
    sink.chunk = join ? &chunk : nullptr;
    for (const BlockStep &s : op.block->steps) {
        const std::uint32_t tops = op.tops[half];
        std::memcpy(u.image + (tops + s.at) * 16u, data + s.from, static_cast<std::size_t>(s.qwords) * 16);
        if (!s.fn) continue;
        w.top = tops;
        Unit::Result &r = u.results[run];
        r.data = nullptr;
        r.qwc = 0;
        r.baked = gs::BakedRun{};
        sink.run = run;
        sink.kicked = false;
        s.fn(u.regs, u.image);
        if (w.escaped) halt("a soldier's VU1 program left its translation");
        static const bool check = std::getenv("PS2_HW_SKIN_CHECK") != nullptr;
        if (check && op.block->mesh) check_skin(u, *op.block, run - op.run, r);
        gs::BakedRun &b = r.baked;
        const bool ready = join && b.recs && b.fast && b.recs == chunk.recs + static_cast<std::size_t>(chunk.records) * gs::gpu::kBakeRecordWords;
        if (ready) {
            const std::uint32_t at = chunk.vertices;
            if (b.records) {  // (a strip without records leaves no vertices in a batch either)
                chunk.records += b.records;
                chunk.vertices += b.count;
            }
            gs::BakedRun *h = open ? &u.results[head].baked : nullptr;
            if (h && head_serial == chunk.serial && h->runs < kMostJoined && same_look(*h, b)) {
                u.parts[run] = {b.vertices, b.first, h->records};
                if (h->runs == 1) {
                    u.parts[head] = {h->vertices, h->first, 0};
                    h->parts = &u.parts[head];
                    h->vcount = h->records ? h->count : 0;
                }
                if (b.records) {
                    const std::uint32_t back = at - head_vertices;
                    if (back) {
                        std::uint32_t *rec = chunk.recs + static_cast<std::size_t>(chunk.records - b.records) * gs::gpu::kBakeRecordWords;
                        for (std::uint32_t k = 0; k < b.records; ++k, rec += gs::gpu::kBakeRecordWords) rec[4] += back;
                    }
                    h->vcount = back + b.count;
                    h->box[0] = std::min(h->box[0], b.box[0]);
                    h->box[1] = std::min(h->box[1], b.box[1]);
                    h->box[2] = std::max(h->box[2], b.box[2]);
                    h->box[3] = std::max(h->box[3], b.box[3]);
                }
                ++h->runs;
                h->records += b.records;
                h->count += b.count;
                h->tried += b.tried;
                h->held += b.held;
                h->tags += b.tags;
                h->last_count = b.count;
                h->tail_count = b.tail_count;
                h->tail[0] = b.tail[0];
                h->tail[1] = b.tail[1];
                h->st = b.st;
                h->rgbaq = b.rgbaq;
                h->q = b.q;
            } else {
                if (open) publish_runs(u, run);
                open = true;
                head = run;
                head_serial = chunk.serial;
                head_vertices = at;
            }
        } else {
            open = false;
            publish_runs(u, run + 1);
        }
        ++run;
        half ^= 1u;
    }
    if (open) publish_runs(u, run);
    sink.chunk = nullptr;
}

void execute(Unit &u) {
    WorkerVu1 w;
    w.mem = u.image;
    Sink sink{&u, 0, false};
    w.kick = sink_kick;
    w.ctx = &sink;
    set_worker(&w);
    Chunk chunk;
    MeshWork meshes;
    std::uint32_t at = 0;
    for (;;) {
        const bool closed = u.closed.load(std::memory_order_acquire);
        const std::uint32_t count = u.op_count.load(std::memory_order_acquire);
        if (at == count) {
            if (closed) break;
            const std::uint64_t t = now_ns();
            pause_for(u.op_count, count, u.op_sleeper);
            g_stat_idle_ns.fetch_add(now_ns() - t, std::memory_order_relaxed);
            continue;
        }
        for (; at < count; ++at) {
            const Op &op = *u.ops[at];
            if (op.block) {
                if (op.block->mesh && mesh_block(u, op, meshes)) continue;
                settle(u, w, sink, meshes);
                execute_block(u, op, w, sink, chunk);
                continue;
            }
            settle(u, w, sink, meshes);
            meshes.pose = nullptr;  // (what comes may change the matrices)
            if (!op.fn) {
                vif::unpack_into(u.image, op.state, op.cmd, op.data);
                continue;
            }
            w.top = op.top;
            w.itop = op.itop;
            sink.run = op.run;
            sink.kicked = false;
            u.results[op.run].data = nullptr;
            u.results[op.run].qwc = 0;
            u.results[op.run].baked = gs::BakedRun{};
            op.fn(u.regs, u.image);
            if (w.escaped) halt("a soldier's VU1 program left its translation");
            u.runs_done.store(op.run + 1, std::memory_order_release);
            if (u.waiting.load(std::memory_order_acquire)) gs::queue::notify(u.runs_done);
        }
    }
    if (const Op *last = meshes.skipped) {  // VU1's memory and registers as the last block leaves them
        for (const Block::Piece &p : last->block->left)
            std::memcpy(u.image + (last->tops[p.half] + p.at) * 16u, reinterpret_cast<const std::uint8_t *>(last->data) + p.from, static_cast<std::size_t>(p.qwords) * 16);
        settle(u, w, sink, meshes);
    }
    set_worker(nullptr);
    for (std::uint32_t k = 0; k < u.batches; ++k) g_batch_users[u.batch[k] & 255u].fetch_sub(1, std::memory_order_release);
    u.finished.store(true, std::memory_order_release);
    g_unfinished.fetch_sub(1, std::memory_order_release);
    g_progress.fetch_add(1, std::memory_order_seq_cst);
    wake(g_progress, g_progress_sleeper);
    release(&u);
}

void worker(unsigned csr) {
    _mm_setcsr(csr);
    set_thread_class(ThreadClass::background);  // these have time to spare
    gs::queue::role() = gs::queue::Role::Worker;
    for (;;) {
        Unit *u;
        {
            std::unique_lock<std::mutex> lock(g_pool_mutex);
            g_pool_cv.wait(lock, [] { return !g_queue.empty(); });
            u = g_queue.front();
            g_queue.pop_front();
        }
        const auto start = std::chrono::steady_clock::now();
        execute(*u);
        g_busy_ns.fetch_add(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count()));
    }
}

unsigned workers() {
    static const unsigned n = [] {
        unsigned want;
        if (const char *e = std::getenv("PS2_DW3_DRAW_THREADS")) want = static_cast<unsigned>(std::max(0, std::atoi(e)));
        else if (const unsigned set = settings::cpu_threads()) want = set == 1 ? 0 : set;
        else {
            const unsigned cores = logical_processors();
            want = cores >= 24 ? 10 : cores >= 12 ? 6 : cores >= 8 ? 4 : cores >= 4 ? 2 : 0;
        }
        if (!plain_programs()) want = 0;  // a VU1 debugging mode is on: everything runs in place
        want = std::min(want, 16u);
        const unsigned csr = _mm_getcsr() & ~0x3Fu;
        for (unsigned t = 0; t < want; ++t) std::thread(worker, csr).detach();
        // Units ready before a crowd needs them: making one takes 0.1 to 0.8 ms on the recording
        // thread, and a crowd coming into view wanted a couple of hundred within a few frames.
        if (want) std::thread([] {
            for (std::uint32_t i = 0; i < 256; ++i) {
                Unit *u = new Unit;
                const std::lock_guard<std::mutex> lock(g_pool_mutex);
                g_free_units.push_back(u);
            }
            if (hitch_log_ms() > 0.0) std::fprintf(stderr, "[draw] 256 units made ahead (%zu KB each)\n", sizeof(Unit) >> 10);
        }).detach();
        g_workers = want;
        std::fprintf(stderr, "[draw] soldiers' vertex programs on %u worker thread%s\n", want, want == 1 ? "" : "s");
        return want;
    }();
    return n;
}

void close_open() {
    Unit *u = g_open;
    g_open = nullptr;
    u->closed.store(true, std::memory_order_seq_cst);
    wake(u->op_count, u->op_sleeper);
    if (g_last) release(g_last);
    g_last = u;  // the recording side's hold moves with it
    if (u->runs < kMaxRuns) release(u, kMaxRuns - u->runs);  // the placeholders that were never sent (g_last's hold keeps the unit)
}

void wait_for(const std::atomic<std::uint32_t> &count, std::uint32_t most) {
    // In a run without a render thread this thread also draws: do that while waiting.
    while (count.load(std::memory_order_acquire) > most) {
        if (!gs::queue::active()) gif::drain_inline();
        if (count.load(std::memory_order_acquire) <= most) break;
        const std::uint32_t seen = g_progress.load(std::memory_order_acquire);
        if (count.load(std::memory_order_acquire) <= most) break;
        pause_for(g_progress, seen, g_progress_sleeper);
    }
}

void open_unit() {
    if (g_alive.load() > kMaxAlive) {
        const std::uint64_t t = now_ns();
        wait_for(g_alive, kResumeAlive);
        g_stat_room_ns += now_ns() - t;
        add_vu_idle_ms((now_ns() - t) * 1e-6);  // waiting for the render side: this thread has time to spare
    }
    Unit *u = nullptr;
    {
        const std::lock_guard<std::mutex> lock(g_pool_mutex);
        if (!g_free_units.empty()) {
            u = g_free_units.back();
            g_free_units.pop_back();
        }
    }
    if (!u) {
        const std::uint64_t t = now_ns();
        u = new Unit;
        static std::uint32_t made = 0;
        hitch_note("new unit for the draw workers, number", (now_ns() - t) * 1e-6, static_cast<double>(++made));
    }
    std::memcpy(u->image, g_vu1_mem, sizeof u->image);
    u->regs = regs(1);
    if (!g_deferred) g_parity = u->regs.vi[14];
    u->regs.vi[14] = g_parity;
    u->op_count.store(0);
    u->closed.store(false);
    u->finished.store(false);
    u->runs_done.store(0);
    u->waiting.store(0);
    u->op_sleeper.store(0);
    u->runs = 0;
    u->batches = 0;
    u->refs.store(2 + kMaxRuns);  // the recording side, the worker, and every placeholder there can be
    g_alive.fetch_add(1);
    g_unfinished.fetch_add(1);
    g_deferred = true;
    g_open = u;
    static const bool log = std::getenv("PS2_DW3_DRAW_LOG") != nullptr;
    static std::uint64_t opened = 0, last_ns = 0, syncs_then = 0;
    if (log && ++opened % 3000 == 0) {
        const std::uint64_t t = now_ns();
        std::fprintf(stderr, "[draw] 3000 units in %.0f ms: %llu syncs; recorder waited %.0f ms in syncs, %.0f ms for room; drawing side waited %.0f ms in %llu waits; workers idle-waiting on an open unit %.0f ms; alive %u unfinished %u\n",
                     (t - last_ns) * 1e-6, static_cast<unsigned long long>(g_stat_syncs - syncs_then), g_stat_sync_ns * 1e-6, g_stat_room_ns * 1e-6, g_stat_render_wait_ns.exchange(0) * 1e-6,
                     static_cast<unsigned long long>(g_stat_render_waits.exchange(0)), g_stat_idle_ns.exchange(0) * 1e-6, g_alive.load(), g_unfinished.load());
        last_ns = t;
        syncs_then = g_stat_syncs;
        g_stat_sync_ns = g_stat_room_ns = 0;
    }
    ++g_stat_units;
    {
        const std::lock_guard<std::mutex> lock(g_pool_mutex);
        g_queue.push_back(u);
    }
    g_pool_cv.notify_one();
}

void publish(Unit *u, Op *op) {
    const std::uint32_t n = u->op_count.load(std::memory_order_relaxed);
    u->ops[n] = op;
    // A plain store and a plain look at the sleeper flag: this runs twenty thousand times a frame.
    // The worker can then go to sleep just as this is published and miss the wake-up; its sleep
    // ends by itself within a millisecond.
    u->op_count.store(n + 1, std::memory_order_release);
    if (u->op_sleeper.load(std::memory_order_relaxed)) gs::queue::notify(u->op_count);
}

}

bool run(std::uint32_t address, std::uint32_t top, std::uint32_t itop) {
    if (!workers()) return false;
    std::uint64_t key = 0;
    const ProgramFn fn = program_at(address, key);
    static const bool trace = std::getenv("PS2_DW3_DRAW_LOG") != nullptr;
    static std::uint64_t seen = 0;
    if (trace && ++seen % 200000 == 1) std::fprintf(stderr, "[draw] call %llu: key %016llX fn %d, %llu units so far\n", static_cast<unsigned long long>(seen), static_cast<unsigned long long>(key), fn != nullptr, static_cast<unsigned long long>(g_stat_units));
    if (!fn || (key != kBones && key != kSkin && key != kRigid)) {
        ++g_stat_other;
        if (g_deferred) {
            ++g_stat_cause[0];
            for (auto &k : g_stat_keys)
                if (k[0] == key || !k[0]) {
                    k[0] = key;
                    ++k[1];
                    break;
                }
        }
        sync();
        return false;
    }
    if (g_open && (key == kBones || g_open->runs >= kMaxRuns)) {
        if (key == kBones) close_open();
        else sync();
    }
    if (g_open && g_open->op_count.load(std::memory_order_relaxed) >= kMaxOps - 1) sync();
    if (!g_open) open_unit();
    Unit *u = g_open;
    Op *op = reinterpret_cast<Op *>(u->in.take(sizeof(Op)));
    op->fn = fn;
    op->block = nullptr;
    op->top = top;
    op->itop = itop;
    op->run = u->runs++;
    if (key != kBones) g_parity = static_cast<std::uint16_t>(1u - g_parity);
    publish(u, op);
    gif::defer(1, u, op->run);
    ++g_stat_runs;
    return true;
}

void unpack(std::uint32_t cmd, const std::uint32_t *data, std::uint32_t words, const vif::UnpackState &state) {
    Unit *u = g_open;
    if (!u) return;
    if (u->op_count.load(std::memory_order_relaxed) >= kMaxOps - 1) {
        sync();  // the upload then lands in memory that is up to date
        return;
    }
    static_assert(sizeof(Op) % 16 == 0);
    Op *op = reinterpret_cast<Op *>(u->in.take(sizeof(Op) + words * 4));
    std::uint32_t *copy = reinterpret_cast<std::uint32_t *>(op + 1);
    std::memcpy(copy, data, static_cast<std::size_t>(words) * 4);
    op->fn = nullptr;
    op->block = nullptr;
    op->cmd = cmd;
    op->data = copy;
    op->state = state;
    publish(u, op);
}

void sync() {
    if (!g_deferred) return;
    if (g_open) close_open();
    const std::uint64_t t0 = now_ns();
    wait_for(g_unfinished, 0);
    g_stat_sync_ns += now_ns() - t0;
    if (!gs::queue::active()) gif::drain_inline();
    if (g_last) {
        regs(1) = g_last->regs;
        std::memcpy(g_vu1_mem, g_last->image, sizeof g_last->image);
        release(g_last);
        g_last = nullptr;
    }
    g_deferred = false;
    static const bool log = std::getenv("PS2_DW3_DRAW_LOG") != nullptr;
    ++g_stat_syncs;
    if (false) {
        std::fprintf(stderr, "[draw] 600 syncs: %llu units, %llu calls on workers, %llu other programs; waited %.1f ms in syncs, %.1f ms for room; syncs caused by other programs %llu:", static_cast<unsigned long long>(g_stat_units),
                     static_cast<unsigned long long>(g_stat_runs), static_cast<unsigned long long>(g_stat_other), g_stat_sync_ns * 1e-6, g_stat_room_ns * 1e-6, static_cast<unsigned long long>(g_stat_cause[0]));
        for (auto &k : g_stat_keys) {
            if (k[0]) std::fprintf(stderr, " %04X*%llu", static_cast<unsigned>(k[0] >> 48), static_cast<unsigned long long>(k[1]));
            k[0] = k[1] = 0;
        }
        std::fprintf(stderr, "\n");
        g_stat_units = g_stat_runs = g_stat_other = g_stat_sync_ns = g_stat_room_ns = g_stat_cause[0] = 0;
    }
}

bool recording() { return g_open != nullptr; }

ProgramFn mesh_program(std::uint32_t address) {
    if (!workers()) return nullptr;
    std::uint64_t key = 0;
    const ProgramFn fn = program_at(address, key);
    return fn && (key == kSkin || key == kRigid) ? fn : nullptr;
}

bool skin_program(std::uint32_t address) {
    std::uint64_t key = 0;
    return program_at(address, key) && key == kSkin;
}

bool run_block(const Block &block, const std::uint8_t *data, std::uint32_t tops, std::uint32_t other_tops, std::uint32_t itop, std::uint32_t batch) {
    Unit *u = g_open;
    if (!u || !gs::queue::active() || u->runs + block.runs > kMaxRuns || u->op_count.load(std::memory_order_relaxed) >= kMaxOps - 1) return false;
    if (tops + block.reach > 1024 || other_tops + block.reach > 1024) return false;
    for (const Block::Program &p : block.programs)
        if (mesh_program(p.address) != p.fn) return false;
    if (!u->batches || u->batch[u->batches - 1] != batch) {
        if (u->batches == std::size(u->batch)) return false;
        g_batch_users[batch & 255u].fetch_add(1, std::memory_order_relaxed);  // (seen by the one who waits after the batch's end is)
        u->batch[u->batches++] = batch;
    }
    Op *op = reinterpret_cast<Op *>(u->in.take(sizeof(Op)));
    op->fn = nullptr;
    op->block = &block;
    op->data = reinterpret_cast<const std::uint32_t *>(data);
    op->tops[0] = tops;
    op->tops[1] = other_tops;
    op->itop = itop;
    op->run = u->runs;
    u->runs += block.runs;
    if (block.runs & 1u) g_parity = static_cast<std::uint16_t>(1u - g_parity);
    publish(u, op);
    gif::defer_all(u, op->run, block.runs);
    g_stat_runs += block.runs;
    return true;
}

std::uint32_t batch_users(std::uint32_t batch) { return g_batch_users[batch & 255u].load(std::memory_order_acquire); }

void end_batch() {
    if (g_open && g_open->batches) sync();
}

namespace {
void wait_for_run(Unit *u, std::uint32_t run) {
    for (;;) {
        const std::uint32_t done = u->runs_done.load(std::memory_order_acquire);
        if (done > run) break;
        static const int spin_for = spins(4000);
        for (int spin = 0; spin < spin_for && u->runs_done.load(std::memory_order_acquire) == done; ++spin) _mm_pause();
        if (u->runs_done.load(std::memory_order_acquire) != done) continue;
        const std::uint64_t t = now_ns();
        u->waiting.store(1, std::memory_order_release);
        if (u->runs_done.load(std::memory_order_acquire) == done) gs::queue::wait_briefly(u->runs_done, done, 1);
        u->waiting.store(0, std::memory_order_release);
        g_stat_render_wait_ns.fetch_add(now_ns() - t, std::memory_order_relaxed);
        g_stat_render_waits.fetch_add(1, std::memory_order_relaxed);
    }
}
}

// A block's strips: those the worker joined go as one.
void render_runs(Unit *u, std::uint32_t first, std::uint32_t count) {
    static const bool hash = std::getenv("PS2_RING_HASH") != nullptr;
    for (std::uint32_t run = first, end = first + count; run < end;) {
        wait_for_run(u, run);
        const gs::BakedRun &b = u->results[run].baked;
        const std::uint32_t joined = b.runs;
        if (b.mesh) {
            const std::uint32_t strips = b.look ? 0u : b.mesh->looks.back().first_strip + b.mesh->looks.back().strips;
            if (strips && strips <= end - run && u->runs_done.load(std::memory_order_acquire) >= run + strips) {  // all of a mesh at once
                const soldier::Mesh &m = *b.mesh;
                std::uint32_t mine = 0;  // (the holds nobody took)
                gs::people_begin(b);
                for (const soldier::Mesh::Look &l : m.looks) {
                    const gs::BakedRun &r = u->results[run + l.first_strip].baked;
                    const int drawn = gs::draw_mesh(r);
                    if (!drawn) {
                        alignas(16) std::uint8_t packet[(4 + 3 * 75) * 16];
                        for (std::uint32_t k = 0; k < l.strips; ++k) gif::render(1, packet, soldier::strip_packet(m, l, l.first_strip + k, *r.pose, packet));
                    }
                    if (drawn != 2) mine += l.strips;
                }
                gs::people_end();
                if (mine) release(u, mine);
                run += strips;
                continue;
            }
            const int drawn = gs::draw_mesh(b);
            if (!drawn) {  // a state the graphics card's way does not take: from packets, made here
                alignas(16) std::uint8_t packet[(4 + 3 * 75) * 16];
                const soldier::Mesh::Look &l = b.mesh->looks[b.look];
                for (std::uint32_t k = 0; k < l.strips; ++k) gif::render(1, packet, soldier::strip_packet(*b.mesh, l, l.first_strip + k, *b.pose, packet));
            }
            if (drawn != 2) release(u, joined);
            run += joined;
            continue;
        }
        if (joined == 1) {
            render_run(u, run++);
            continue;
        }
        if (hash && gs::draw_strip(b, true))
            for (std::uint32_t k = 0; k < joined; ++k) gif::hash_drawn(1, u->results[run + k].data, u->results[run + k].qwc);
        if (gs::draw_strip(b)) {
            if (!gs::baked_hold_taken()) release(u, joined);
        } else {  // the values they were made with are not in force: from the packets
            for (std::uint32_t k = 0; k < joined; ++k) {
                gif::render(1, u->results[run + k].data, u->results[run + k].qwc);
                release(u);
            }
        }
        run += joined;
    }
}

// The drawing side, at a placeholder: wait for that call's packet, draw it.
void render_run(Unit *u, std::uint32_t run) {
    wait_for_run(u, run);
    const Unit::Result &r = u->results[run];
    if (r.qwc) {
        const bool baked = r.baked.recs != nullptr;
        if (baked && r.baked.fast) {
            // From the worker's note alone: the packet itself is not read (PS2_RING_HASH reads it,
            // to keep the hash of everything drawn whole).
            static const bool hash = std::getenv("PS2_RING_HASH") != nullptr;
            // Only hashing needs a dry run: drawing can transfer ownership of the packet.
            if (gs::draw_strip(r.baked, hash)) {
                if (hash) {
                    gif::hash_drawn(1, r.data, r.qwc);
                    gs::draw_strip(r.baked);
                }
                if (!gs::baked_hold_taken()) release(u);
                return;
            }
        }
        gs::set_baked(baked ? &r.baked : nullptr);
        gif::render(1, r.data, r.qwc);
        gs::set_baked(nullptr);
        // The run's hold on the unit went with its records, to whoever copies them into the batch.
        if (baked && gs::baked_hold_taken()) return;
    }
    release(u);
}

double busy_ms() { return static_cast<double>(g_busy_ns.load(std::memory_order_relaxed)) * 1e-6; }
unsigned worker_count() { return g_workers; }

}
