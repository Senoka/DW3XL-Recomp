// DW3 XL: the game's soldier posing on several host threads (dw3xl/patch_elf.py PARALLEL_POSE).
//
// The pose routine's first and last loops over the draw slots only do maths on one soldier's own
// skeleton. The patched game stops at a BREAK ahead of each; on_break() then runs the loop's body
// (copied into a function of its own, one call per slot) for every slot in use, spread over a few
// threads. Each thread runs the translated game code on a Cpu of its own (registers, FPU, VU0
// registers) and a stack of its own in memory the game never uses; guest memory is shared, which
// is safe because a body writes only its own slot, character and skeleton.
//
// Kept exactly as the game's own loop would leave things:
//  - slots whose skeleton hangs on something outside itself (a rider), that share a skeleton, or
//    that are not plain bodies run alone on the calling thread, at their place in the order;
//  - the registers the loop leaves behind are those of the slot the game would do last;
//  - the cycles the threads used are charged to the emulation thread's budget.
// What differs: no interrupt lands in the middle of these loops any more.
//
// A third loop goes the same way (read_keys, patch_elf.py KEYS_*): 0x116EB0 reads every animated
// model's keyframes, one call of 0x1682A0 each. The first six threads work on the fast cores; on a
// PC that has slow cores too up to six more work there (thread_class.cpp, ThreadClass::spare).
//
// PS2_DW3_POSE_THREADS=<n>: 0 = the game's own loop, 1 = this path on the calling thread alone,
// more = that many threads in all (default by core count). Test aids: PS2_DW3_POSE_ORDER=reverse
// (one thread, slots in the opposite order), PS2_DW3_POSE_HASH=<n> (a hash of guest memory at the
// n-th pass), PS2_DW3_POSE_CHECK=1 (reports VU0 data memory written by the bodies),
// PS2_DW3_POSE_LOG=1 (counts and time every 600 passes).
#include "dw3_parallel.hpp"
#include "ps2/generated.hpp"
#include "ps2/memory.hpp"
#include "ps2/settings.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <immintrin.h>
#include <mutex>
#include <thread>
#include <vector>

namespace ps2::parallel {

namespace {

constexpr std::uint32_t kBreak1 = 0x06069000u, kBreak4 = 0x06069040u, kBody1 = 0x06069100u, kBody4 = 0x06069400u;
// The walk over the animated models (patch_elf.py KEYS_*): its break, the routine that reads one
// model's animation keys, the size of a model's record, the instruction that holds their number.
constexpr std::uint32_t kBreakKeys = 0x06069E84u, kReadKeys = 0x001682A0u, kModel = 0x70u, kModelTest = 0x00116EECu;
constexpr std::uint32_t kSlot = 0x2150u, kSentinel = 0x0A7FFFF0u, kStacks = 0x0A000000u, kStackRoom = 0x40000u;
constexpr std::int32_t kBudget = 0x40000000;
constexpr unsigned kFastHelpers = 6;
// The far-soldier caves in the last loop (patch_elf.py MODEL_LOD_SWAP / POSE_LOD_CODE).
constexpr std::uint32_t kLoopHook = 0x0014D6FCu, kSwapCave = 0x06067600u, kPoseCave = 0x06067500u, kWantLight = 0x060AA400u, kFar = 0x060AA000u;
constexpr std::uint32_t kEntries = 0x060D8000u, kShadowDelta = 0x060DC000u - kEntries, kEntrySpan = 56u * 0xC8u;  // patch_elf.py KINDS_*

// The VU0 data memory of the thread's Cpu: the game's VU0 programs keep temporaries there.
thread_local std::uint8_t *t_vu0_memory = nullptr;

void run_items(Batch &b, unsigned thread) {
    if (b.each) {
        for (std::uint32_t at; (at = b.next.fetch_add(16, std::memory_order_relaxed)) < b.count;)
            for (std::uint32_t k = at; k < std::min(at + 16, b.count); ++k) b.each(k);
        return;
    }
    _mm_setcsr(b.csr);
    fp::t_chop = b.chop;
    alignas(16) std::uint8_t memory[4096];
    std::memcpy(memory, vu0_data(), sizeof memory);
    t_vu0_memory = memory;
    Cpu w = *b.base;
    w.budget = kBudget;
    const std::uint32_t sp = kStacks + (thread + 1) * kStackRoom - 0x100u;
    for (;;) {
        const std::uint32_t at = b.next.fetch_add(b.chunk, std::memory_order_relaxed);
        if (at >= b.count) break;
        for (std::uint32_t k = at; k < std::min(at + b.chunk, b.count); ++k) {
            set32(w.r[29], sp);
            set32(w.r[31], kSentinel);
            if (b.before) {
                if (!b.before(w, b.items[k], thread)) continue;
            } else {
                set32(w.r[b.body == kReadKeys ? 4 : 16], b.items[k].slot);
                set32(w.r[19], b.items[k].index);
                w.pc = b.body;
            }
            while (w.pc != kSentinel) {
                if (w.pc & kUnwind) {
                    b.failed.store(true);
                    break;
                }
                dispatch(w, 0, 0);
            }
            if (b.done) b.done(w, b.items[k], thread);
            if (k == b.last) {
                b.after = w;
                std::memcpy(b.memory_after, memory, sizeof memory);
            }
        }
    }
    b.spent.fetch_add(kBudget - w.budget, std::memory_order_relaxed);
    t_vu0_memory = nullptr;
}

struct Pool {
    std::vector<std::thread> threads;
    std::mutex m;
    std::condition_variable wake, done;
    std::atomic<std::uint64_t> generation{0};
    std::atomic<unsigned> pending{0};
    Batch *batch = nullptr;

    void helper(unsigned thread) {
        // The emulation thread waits for these. The first few on the fast cores, beside the three
        // threads that have to be there; more of them there only got in each other's way (9 in all took
        // 4.1 ms where 6 took 2.9), so the rest work on the slow cores, where there is room.
        set_thread_class(thread < kFastHelpers || !slow_processors() ? ThreadClass::critical : ThreadClass::spare);
        std::uint64_t seen = 0;
        // A short look for the next piece of a pass, then asleep: watching from pass to pass (20,000) was a fifth of
        // all the processor time the game used, for the same speed.
        const int spin_for = spins(1000);
        for (;;) {
            for (int spin = 0; spin < spin_for && generation.load(std::memory_order_acquire) == seen; ++spin) _mm_pause();
            Batch *b;
            {
                std::unique_lock<std::mutex> lock(m);
                wake.wait(lock, [&] { return generation.load() != seen; });
                seen = generation.load();
                b = batch;
            }
            run_items(*b, thread);
            if (pending.fetch_sub(1) == 1) {
                const std::lock_guard<std::mutex> lock(m);
                done.notify_one();
            }
        }
    }

    void start(unsigned helpers) {
        for (unsigned t = 0; t < helpers; ++t) threads.emplace_back([this, t] { helper(t + 1); }).detach();
    }

    void run(Batch &b) {
        {
            const std::lock_guard<std::mutex> lock(m);
            batch = &b;
            pending.store(static_cast<unsigned>(threads.size()));
            generation.fetch_add(1, std::memory_order_release);
        }
        wake.notify_all();
        run_items(b, 0);
        static const int spin_for = spins(20000);
        for (int spin = 0; spin < spin_for && pending.load(std::memory_order_acquire) != 0; ++spin) _mm_pause();
        std::unique_lock<std::mutex> lock(m);
        done.wait(lock, [&] { return pending.load() == 0; });
    }
};

Pool g_pool;

unsigned count_threads() {
    static const unsigned n = [] {
        unsigned want;
        if (const char *e = std::getenv("PS2_DW3_POSE_THREADS")) want = static_cast<unsigned>(std::max(0, std::atoi(e)));
        else if (const unsigned set = settings::cpu_threads()) want = set == 1 ? 0 : set;
        else {
            const unsigned cores = logical_processors();
            want = cores >= 12 ? 6 : cores >= 8 ? 4 : cores >= 4 ? 2 : 0;
            if (want == 6) want += std::min(6u, slow_processors() / 2);
        }
        want = std::min(want, kMaxThreads);
        if (want > 1) g_pool.start(want - 1);
        std::fprintf(stderr, "[pose] soldier posing on %u thread%s\n", want, want == 1 ? "" : "s");
        return want;
    }();
    return n;
}

bool good(std::uint32_t p) { return p >= 0x00100000u && p < 0x08000000u; }

std::uint32_t node_count(std::uint32_t slot) {
    const std::uint32_t entry = ld32(slot + 0x24);
    if (!good(entry)) return 0;
    const std::uint32_t model = ld32(entry + 8);
    if (!good(model)) return 0;
    const std::uint32_t skeleton = ld32(model + 4);
    return good(skeleton) ? ld16(skeleton) : 0;
}

// A slot the bodies can do in any order, next to any other: a plain body whose skeleton's parents
// are its own nodes or its own character.
bool looks_plain(std::uint32_t slot) {
    if (ld8(slot + 0x2A) != 0) return false;
    const std::uint32_t instance = ld32(slot + 0x14), character = ld32(slot + 0x20), nodes = node_count(slot);
    if (!good(instance) || !good(character) || nodes == 0 || nodes > 128) return false;
    const std::uint32_t skeleton = ld32(instance + 8);
    if (!good(skeleton)) return false;
    for (std::uint32_t n = 0; n < nodes; ++n) {
        const std::uint32_t parent = ld32(skeleton + n * 0x90u + 0x88);
        if (parent && parent - skeleton >= nodes * 0x90u && parent - character >= 0x290u) return false;
    }
    return true;
}

// The same answer for both loops of a frame: looking at every parent is a cache miss each, a
// millisecond a frame with 800 people. Kept by slot, for this frame and these pointers only.
bool plain(std::uint32_t slot, std::uint32_t index) {
    struct Known {
        std::uint64_t frame = ~0ull;
        std::uint32_t instance = 0, character = 0;
        bool plain = false;
    };
    static Known known[1024];
    Known &k = known[index & 1023u];
    const std::uint32_t instance = ld32(slot + 0x14), character = ld32(slot + 0x20);
    const std::uint64_t frame = frame_count();
    if (k.frame != frame || k.instance != instance || k.character != character) k = {frame, instance, character, looks_plain(slot)};
    return k.plain;
}

// What the two far-soldier caves do at the top of the last loop's body. Returns true when the
// slot's pose is last frame's (copied here) and the body is not to run.
bool far_soldier(std::uint32_t slot, std::uint32_t index, bool swap, bool half_rate) {
    if (swap) {
        const std::uint32_t want = ld8(kWantLight + index), entry = ld32(slot + 0x24);
        if (entry - kEntries < kEntrySpan) {
            const std::uint32_t shadow = entry + kShadowDelta;
            if (want && ld32(shadow + 8) && ld32(shadow + 0xC0)) st32(slot + 0x24, shadow);
        } else if (entry - kEntries - kShadowDelta < kEntrySpan) {
            if (!want) st32(slot + 0x24, entry - kShadowDelta);
        }
    }
    if (!half_rate || !ld8(kFar + index)) return false;
    const std::uint32_t frame = ld32(0x70003FFCu);
    if (!((frame ^ index) & 1u)) return false;
    const std::uint32_t instance = ld32(slot + 0x14);
    const std::uint32_t skeleton = instance ? ld32(instance + 8) : 0;
    if (!skeleton) return true;
    const std::uint32_t now = frame << 2, nodes = ld16(ld32(ld32(ld32(slot + 0x24) + 8) + 4));
    for (std::uint32_t n = 0; n < nodes; ++n) {
        const std::uint32_t node = skeleton + n * 0x90u, to = ld32(node + 0x80 + now), from = ld32(node + 0x80 + (now ^ 4u));
        if (to && from) std::memcpy(fast<std::uint8_t>(to), fast<std::uint8_t>(from), 64);
    }
    return true;
}

std::uint64_t memory_hash(const Cpu &c) {
    // Guest memory the game uses, without the stretch under the stack pointer (dead frames there
    // depend on where the bodies ran).
    const std::uint32_t sp = c.r[29].w[0], from = 0x00100000u, to = 0x08000000u;
    std::uint64_t h = 0xCBF29CE484222325ull;
    for (std::uint32_t a = from; a < to; a += 8) {
        if (a >= sp - 0x20000u && a < sp) continue;
        std::uint64_t v;
        std::memcpy(&v, fast<std::uint8_t>(a), 8);
        h = (h ^ v) * 0x100000001B3ull;
    }
    return h;
}

// The game's walk over its animated models, each model's keys read by whichever thread is free.
// A model whose joints lie over another's is done alone, at its place in the order.
bool read_keys(Cpu &c) {
    const unsigned threads = thread_count();
    const std::uint32_t base = c.r[16].w[0], test = ld32(kModelTest), count = test & 0xFFFFu;  // slti v1,s1,<models>
    if (threads <= 1 || &c != &g_cpu || !good(base) || (test >> 16) != 0x2A23u || !has_code(kReadKeys)) return true;
    const auto started = std::chrono::steady_clock::now();
    struct Span {
        std::uint32_t from, to, item;
    };
    static std::vector<Item> all, items;
    static std::vector<Span> spans;
    static std::vector<std::uint8_t> alone;
    all.clear();
    spans.clear();
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t model = base + i * kModel;
        if (!ld32(model + 0x0C)) continue;
        // The last joint any of its motions writes: its own, and up to three on top of it.
        int last = std::max<int>(0, static_cast<std::int16_t>(ld16(model + 0x1E)));
        if (ld32(model + 0x68))
            for (std::uint32_t k = 0; k < 3; ++k) last = std::max<int>(last, static_cast<std::int16_t>(ld16(model + 0x20 + k * 0x18 + 0x12)));
        const std::uint32_t joints = ld32(model + 8);
        spans.push_back({joints, joints + (static_cast<std::uint32_t>(last) + 1) * 0x90u, static_cast<std::uint32_t>(all.size())});
        all.push_back({model, i});
    }
    if (all.empty()) return true;
    alone.assign(all.size(), 0);
    std::sort(spans.begin(), spans.end(), [](const Span &a, const Span &b) { return a.from < b.from; });
    for (std::size_t k = 1, top = 0; k < spans.size(); ++k) {  // top: the one that reaches furthest so far
        if (spans[k].from < spans[top].to) alone[spans[k].item] = alone[spans[top].item] = 1;
        if (spans[k].to > spans[top].to) top = k;
    }

    static Batch b;
    const unsigned csr = _mm_getcsr();
    std::int64_t spent = 0;
    std::uint32_t lone = 0;
    const auto flush = [&] {
        if (items.empty()) return;
        b.body = kReadKeys;
        b.items = items.data();
        b.count = static_cast<std::uint32_t>(items.size());
        b.last = b.count - 1;
        b.next.store(0);
        b.chunk = 4;
        b.base = &c;
        b.csr = csr;
        b.chop = fp::t_chop;
        b.spent.store(0);
        if (b.count >= 8) g_pool.run(b);
        else run_items(b, 0);
        spent += b.spent.load();
        if (b.failed.load()) halt("a pose worker left the translated code");
        items.clear();
    };
    items.clear();
    for (std::size_t k = 0; k < all.size(); ++k) {
        if (alone[k]) {
            flush();  // everything before it in the game's order is done first
            ++lone;
        }
        items.push_back(all[k]);
        if (alone[k]) flush();
    }
    flush();

    const Cpu &a = b.after;  // what the game's loop would leave in the registers a routine may use
    for (int r : {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 24, 25}) c.r[r] = a.r[r];
    c.hi = a.hi;
    c.lo = a.lo;
    c.sa = a.sa;
    std::memcpy(c.f, a.f, sizeof c.f);
    c.facc = a.facc;
    c.fcr31 = a.fcr31;
    set32(c.r[3], 0);                            // the loop's test has failed
    set32(c.r[4], base + (count - 1) * kModel);  // the last record it looked at
    set32(c.r[16], 0);                           // the loop is over
    c.budget -= static_cast<std::int32_t>(std::min<std::int64_t>(spent, 0x20000000));

    static const bool log = std::getenv("PS2_DW3_POSE_LOG") != nullptr;
    if (log) {
        static std::uint64_t micro, models, lones, passes;
        micro += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count());
        models += all.size();
        lones += lone;
        if (++passes % 120 == 0) {
            std::fprintf(stderr, "[pose] keys per pass: %.0f us for %.0f models (%.1f alone)\n", micro / 120.0, models / 120.0, lones / 120.0);
            micro = models = lones = 0;
        }
    }
    return true;
}

}

unsigned thread_count() { return count_threads(); }

void start_batch(Batch &b, const Cpu &c) {
    b.next.store(0);
    b.base = &c;
    b.csr = _mm_getcsr();
    b.chop = fp::t_chop;
    b.spent.store(0);
}

void run_on_all(Batch &b) { g_pool.run(b); }
void run_here(Batch &b) { run_items(b, 0); }

std::uint8_t *worker_vu0_memory() { return t_vu0_memory; }

bool on_break(Cpu &c, std::uint32_t pc) {
    if (pc == kBreakKeys) return read_keys(c);
    if (pc != kBreak1 && pc != kBreak4) return false;
    static const bool reverse = [] { const char *e = std::getenv("PS2_DW3_POSE_ORDER"); return e && e[0] == 'r'; }();
    static const long hash_at = [] { const char *e = std::getenv("PS2_DW3_POSE_HASH"); return e ? std::atol(e) : -1L; }();
    static const bool check = std::getenv("PS2_DW3_POSE_CHECK") != nullptr, log = std::getenv("PS2_DW3_POSE_LOG") != nullptr;
    static long passes = 0;
    if (pc == kBreak4 && ++passes == hash_at)
        std::fprintf(stderr, "[pose] pass %ld (frame %llu): memory hash %016llX\n", passes, static_cast<unsigned long long>(frame_count()), static_cast<unsigned long long>(memory_hash(c)));
    const unsigned threads = thread_count();
    if (threads == 0 || &c != &g_cpu || !has_code(kBody1) || !has_code(kBody4)) return true;  // the game's own loop runs

    const bool first = pc == kBreak1;
    std::uint32_t base, count;
    if (first) {
        count = c.r[19].w[0] + 1;
        if (count == 0 || count > 1024) return true;
        base = c.r[16].w[0] - (count - 1) * kSlot;
    } else {
        const std::uint32_t test = ld32(0x0014D8A8u);  // slti v1,s3,<slots>
        if ((test >> 16) != 0x2A63u) return true;
        count = test & 0xFFFFu;
        base = c.r[16].w[0];
    }
    if (!good(base) || count > 1024) return true;

    const auto started = std::chrono::steady_clock::now();
    static std::uint8_t vu0_before[4096];
    if (check) std::memcpy(vu0_before, vu0_data(), sizeof vu0_before);

    // Slots that share a skeleton with another slot are not plain.
    static std::vector<std::uint32_t> instances, shared;
    instances.clear();
    shared.clear();
    for (std::uint32_t i = 0; i < count; ++i)
        if (ld8(base + i * kSlot + 0x28)) instances.push_back(ld32(base + i * kSlot + 0x14));
    std::sort(instances.begin(), instances.end());
    for (std::size_t k = 1; k < instances.size(); ++k)
        if (instances[k] == instances[k - 1]) shared.push_back(instances[k]);

    const std::uint32_t hook = first ? 0 : ld32(kLoopHook);
    const bool swap = hook == (0x08000000u | (kSwapCave >> 2));
    const bool half_rate = hook == (0x08000000u | (kPoseCave >> 2)) || (swap && ld32(kPoseCave) == 0x3C08060Au);

    static std::uint64_t part_us[4], part_runs;  // the log's: before the look, the look, the bodies, the rest
    auto last_mark = started;
    const auto mark = [&](int part) {
        const auto t = std::chrono::steady_clock::now();
        part_us[part] += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(t - last_mark).count());
        last_mark = t;
    };
    // Which slots are plain: looking at every parent is a cache miss each, two milliseconds with 700
    // people on one thread. Everyone looks at a share, before the first loop (plain() keeps the answers,
    // a place for each slot).
    static std::uint32_t look_base;
    look_base = base;
    if (threads > 1 && first) {
        Batch b;
        b.each = [](std::uint32_t i) {
            const std::uint32_t slot = look_base + i * kSlot;
            if (ld8(slot + 0x28)) plain(slot, i);
        };
        b.count = std::min(count, 1024u);
        mark(0);
        g_pool.run(b);
        mark(1);
    }

    static std::vector<Item> items;
    Batch state;  // carries the totals and the last Cpu across the batches of this pass
    bool ran = false;
    std::int64_t spent = 0;
    std::uint32_t posed = 0, alone = 0, skipped = 0;
    const unsigned csr = _mm_getcsr();
    const auto flush = [&](bool is_last_of_pass) {
        if (items.empty()) return;
        Batch b;
        b.body = first ? kBody1 : kBody4;
        if (reverse) std::reverse(items.begin(), items.end());
        b.items = items.data();
        b.count = static_cast<std::uint32_t>(items.size());
        b.last = reverse ? 0 : b.count - 1;
        b.base = &c;
        b.csr = csr;
        b.chop = fp::t_chop;
        if (first) mark(3);
        if (threads > 1 && !reverse && b.count >= 8) g_pool.run(b), ++part_runs;
        else run_items(b, 0);
        if (first) mark(2);
        spent += b.spent.load();
        if (b.failed.load()) halt("a pose worker left the translated code");
        state.after = b.after;
        std::memcpy(state.memory_after, b.memory_after, sizeof b.memory_after);
        ran = true;
        posed += b.count;
        items.clear();
        (void)is_last_of_pass;
    };
    items.clear();
    for (std::uint32_t k = 0; k < count; ++k) {
        const std::uint32_t i = first ? count - 1 - k : k, slot = base + i * kSlot;
        if (!ld8(slot + 0x28)) continue;
        if (!first && far_soldier(slot, i, swap, half_rate)) {
            ++skipped;
            continue;
        }
        if (plain(slot, i) && std::find(shared.begin(), shared.end(), ld32(slot + 0x14)) == shared.end()) {
            items.push_back({slot, i});
            continue;
        }
        flush(false);  // everything before it in the game's order is done first
        items.push_back({slot, i});
        flush(false);
        ++alone;
    }
    flush(true);

    if (ran) {  // what the game's loop would leave in the registers it does not restore
        const Cpu &a = state.after;
        for (int r : {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 17, 24, 25}) c.r[r] = a.r[r];
        c.hi = a.hi;
        c.lo = a.lo;
        c.sa = a.sa;
        std::memcpy(c.f, a.f, sizeof c.f);
        c.facc = a.facc;
        c.fcr31 = a.fcr31;
        c.vu0 = a.vu0;
        std::memcpy(vu0_data(), state.memory_after, sizeof state.memory_after);
    }
    c.budget -= static_cast<std::int32_t>(std::min<std::int64_t>(spent, 0x20000000));
    if (first) {
        set32(c.r[19], 0xFFFFFFFFu);
        set32(c.r[16], base - kSlot);
    } else {
        set32(c.r[19], count);
        set32(c.r[16], base + count * kSlot);
    }

    if (check && ran && std::memcmp(vu0_before, state.memory_after, sizeof vu0_before) != 0) {
        static int told = 0;
        if (told++ < 5) std::fprintf(stderr, "[pose] VU0 data memory changed during the %s loop\n", first ? "first" : "last");
    }
    if (log) {
        static std::uint64_t micro[2], slots[2], lone[2], skips;
        micro[first ? 0 : 1] += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count());
        slots[first ? 0 : 1] += posed;
        lone[first ? 0 : 1] += alone;
        skips += skipped;
        if (!first && passes % 120 == 0) {
            std::fprintf(stderr, "[pose] per pass: first loop %.0f us for %.0f slots (%.1f alone), last loop %.0f us for %.0f slots (%.1f alone, %.0f copied)\n", micro[0] / 120.0,
                         slots[0] / 120.0, lone[0] / 120.0, micro[1] / 120.0, slots[1] / 120.0, lone[1] / 120.0, skips / 120.0);
            std::fprintf(stderr, "[pose] first loop: %.0f us gathering, %.0f looking, %.0f posing (%.1f batches), %.0f between\n", part_us[0] / 120e3, part_us[1] / 120e3, part_us[2] / 120e3, part_runs / 120.0, part_us[3] / 120e3);
            part_us[0] = part_us[1] = part_us[2] = part_us[3] = part_runs = 0;
            micro[0] = micro[1] = slots[0] = slots[1] = lone[0] = lone[1] = skips = 0;
        }
    }
    return true;
}

}
