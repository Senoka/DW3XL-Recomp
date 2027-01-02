// DW3 XL: the list that draws the people, written on several host threads (dw3xl/patch_elf.py DRAW_*).
//
// Once for each view 0x15C7E0 sorts the draw slots in use by model, and appends to the packet for VIF1
// what draws each person, then the trails of their weapons and (0x15CC50) their shadows. At a BREAK
// ahead of the sort, and at another ahead of the shadows, the runtime does that part instead:
//  - the sort in the same order the game's comes to. It is no stable one: the game exchanges a slot
//    with every later one that is smaller, so slots of one model end up in an order of their own;
//    the same exchanges are made here, on a list of the keys alone;
//  - each person, trail and shadow by whichever thread is free, in copies of the game's routines
//    that take the packet and the light they work out from k1: every thread writes to memory of its
//    own, and the pieces are put together in the game's order. A piece holds no address in the
//    packet, so it is the same wherever it is written;
//  - the player characters on the calling thread, in order: the after-images of a Musou attack
//    are kept in buffers they share.
//
// PS2_DW3_DRAWLIST=0: the game's own loops.
#include "dw3_parallel.hpp"
#include "gs/gpu/gpu.hpp"
#include "vif.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <emmintrin.h>
#include <utility>
#include <vector>

namespace ps2::drawlist {

namespace {

constexpr std::uint32_t kBreakPeople = 0x0606A004u, kBreakShadows = 0x0606A044u;
constexpr std::uint32_t kBodyPerson = 0x0606B900u, kBodyShadow = 0x0606BB00u, kTrail = 0x0606B400u;
constexpr std::uint32_t kSlot = 0x2150u, kTrails = 0x3B0u, kTrailSize = 0xEB0u, kTrailOn = 0xEA0u;
constexpr std::uint32_t kTrailCount = 0x0015CC04u, kShadowCount = 0x0015CD64u;  // slti v0,s1,<slots>
// The game's packet structures (one for each of the two frames in the making) and the light.
constexpr std::uint32_t kPackets = 0x00461E00u, kLights = 0x0032B900u, kLightRoom = 0x500u, kLightOut = 0x0032B9A0u, kLightOutSize = 0x70u;
// What a thread has of its own: room for one piece, and k1 with the light and the packet around it
// at the distances they have from 0x330000 and 0x460000 in the game's code.
constexpr std::uint32_t kWork = 0x0A500000u, kWorkRoom = 0x10000u, kPieceRoom = 0x8000u, kK1 = 0xC800u;
constexpr std::uint32_t kUntouched = 0xFFFFFFFFu;

struct Piece {
    std::uint32_t thread = 0, offset = 0, size = 0;
    bool known = false;  // it can go to the VIF1 thread as it is (vif.hpp)
    std::uint32_t last_tag = 0;
    vif::Effect effect;
    std::uint32_t open_code = kUntouched, unpack = kUntouched;  // the structure's words at +0x0C and +0x10, when written
};

std::vector<Piece> g_pieces;
std::vector<std::uint8_t> g_out[parallel::kMaxThreads + 1];
vif::PeopleList *g_list = nullptr;  // where the pieces go instead, when they are people's
static_assert(vif::PeopleList::kThreads >= parallel::kMaxThreads + 1);
std::vector<std::uint8_t> &out_of(unsigned thread) { return g_list ? g_list->own[thread].out : g_out[thread]; }
std::uint8_t g_light_after[kLightOutSize];
std::uint32_t g_frame_half = 0, g_view = 0, g_last_person = 0, g_people = 0;
std::atomic<bool> g_bad{false};

std::uint32_t area_of(unsigned thread) { return kWork + thread * kWorkRoom; }
std::uint32_t own_packet(unsigned thread) { return area_of(thread) + kK1 + 0x1E00u + g_frame_half * 0x20u; }
std::uint32_t &word(std::uint32_t a) { return *reinterpret_cast<std::uint32_t *>(g_ram + a); }

void prepare(Cpu &w, unsigned thread) {
    const std::uint32_t area = area_of(thread), k1 = area + kK1, packet = own_packet(thread);
    if (w.r[27].w[0] != k1) {  // the thread's first item of this batch
        set32(w.r[27], k1);
        std::memcpy(g_ram + k1 - (0x00330000u - kLights), g_ram + kLights, kLightRoom);
    }
    word(packet) = area;
    word(packet + 4) = area;
    word(packet + 8) = 0;
    word(packet + 0x0C) = kUntouched;
    word(packet + 0x10) = kUntouched;
}

bool before_person(Cpu &w, const parallel::Item &item, unsigned thread) {
    if (item.index < g_people) {
        prepare(w, thread);
        set32(w.r[18], item.slot);
        w.pc = kBodyPerson;
        return true;
    }
    if (!ld8(item.slot + 0x28)) return false;
    const std::uint32_t trail = item.slot + kTrails + ((item.index - g_people) & 1u) * kTrailSize;
    if (!ld32(trail + kTrailOn)) return false;
    prepare(w, thread);
    set32(w.r[4], g_view);
    set32(w.r[5], trail);
    w.pc = kTrail;
    return true;
}

bool before_shadow(Cpu &w, const parallel::Item &item, unsigned thread) {
    if (!ld8(item.slot + 0x28) || ld32(ld32(item.slot + 0x20) + 0x38)) return false;
    prepare(w, thread);
    set32(w.r[16], item.slot);
    set32(w.r[18], g_view);
    w.pc = kBodyShadow;
    return true;
}

void keep_piece(Cpu &, const parallel::Item &item, unsigned thread) {
    const std::uint32_t area = area_of(thread), packet = own_packet(thread), size = word(packet) - area;
    if (size > kPieceRoom || (size & 15u) || word(packet + 8)) {
        g_bad = true;
        return;
    }
    std::vector<std::uint8_t> &out = out_of(thread);
    Piece &p = g_pieces[item.index];
    p = Piece{};
    p.thread = thread, p.offset = static_cast<std::uint32_t>(out.size()), p.size = size;
    p.open_code = word(packet + 0x0C), p.unpack = word(packet + 0x10);
    if (g_list && size) p.known = vif::look_through(*g_list, thread, g_ram + area, size, p.effect, p.last_tag);
    out.insert(out.end(), g_ram + area, g_ram + area + size);
    if (item.index == g_last_person) std::memcpy(g_light_after, g_ram + area + kK1 - (0x00330000u - kLightOut), kLightOutSize);
}

// The pieces onto the game's packet, in their order.
void put_together(std::uint32_t packet) {
    std::uint32_t total = 0, open_code = kUntouched, unpack = kUntouched;
    for (const Piece &p : g_pieces) {
        total += p.size;
        if (p.open_code != kUntouched) open_code = p.open_code;
        if (p.unpack != kUntouched) unpack = p.unpack;
    }
    if (!total) return;
    // The tag left open before them is closed first (0x19B118).
    std::uint32_t at = ld32(packet);
    const std::uint32_t open = ld32(packet + 8);
    for (; at & 0xCu; at += 4) st32(at, 0);
    if (open) st32(open, ld32(open) + static_cast<std::uint32_t>((static_cast<std::int32_t>(at - open) >> 4) - 1));
    st32(packet + 8, 0);
    const std::uint32_t to = at & 0x0FFFFFFFu;
    for (std::uint32_t a = to & ~((1u << kRefPageShift) - 1u); a < to + total; a += 1u << kRefPageShift)
        if (g_ref_epoch[a >> kRefPageShift] > g_ref_done_seen) ref_write_wait(a);
    std::uint8_t *out = g_ram + to;
    for (const Piece &p : g_pieces) {
        if (!p.size) continue;
        const std::uint8_t *from = out_of(p.thread).data() + p.offset;
        std::memcpy(out, from, p.size);
        if (g_list && p.known) {
            const auto at_now = static_cast<std::uint32_t>(out - g_ram);
            std::vector<vif::PeopleList::Segment> &s = g_list->segments;
            if (s.empty() || s.back().from + s.back().size != at_now) s.push_back({at_now, 0, static_cast<std::uint32_t>(g_list->pieces.size()), 0});
            s.back().size += p.size;
            ++s.back().count;
            g_list->pieces.push_back({from, p.size, p.last_tag, p.effect});
        }
        out += p.size;
    }
    st32(packet, at + total);
    if (open_code != kUntouched) st32(packet + 0x0C, open_code);
    if (unpack != kUntouched) st32(packet + 0x10, unpack);
}

// The game's sort: for each place in turn, every later slot that is smaller changes places with
// the one there. key[] and slot[] move together.
void exchange_sort(std::vector<std::int32_t> &key, std::vector<std::uint32_t> &slot) {
    const std::size_t n = key.size();
    for (std::size_t i = 0; i + 1 < n; ++i) {
        std::int32_t here = key[i];
        __m128i all = _mm_set1_epi32(here);
        for (std::size_t j = i + 1; j < n;) {
            if (j + 8 <= n) {
                const __m128i a = _mm_cmpgt_epi32(all, _mm_loadu_si128(reinterpret_cast<const __m128i *>(&key[j])));
                const __m128i b = _mm_cmpgt_epi32(all, _mm_loadu_si128(reinterpret_cast<const __m128i *>(&key[j + 4])));
                const int smaller = _mm_movemask_epi8(_mm_packs_epi32(a, b));
                if (!smaller) {
                    j += 8;
                    continue;
                }
                j += static_cast<std::size_t>(__builtin_ctz(static_cast<unsigned>(smaller))) >> 1;
            } else if (key[j] >= here) {
                ++j;
                continue;
            }
            std::swap(key[i], key[j]);
            std::swap(slot[i], slot[j]);
            here = key[i];
            all = _mm_set1_epi32(here);
            ++j;
        }
    }
}

std::int32_t signed8(std::uint32_t a) { return static_cast<std::int8_t>(ld8(a)); }

bool ready(const Cpu &c, std::uint32_t body) {
    static const bool off = [] { const char *e = std::getenv("PS2_DW3_DRAWLIST"); return e && e[0] == '0'; }();
    if (off || &c != &g_cpu || parallel::thread_count() <= 1 || !has_code(body)) return false;
    g_frame_half = ld32(0x70003FFCu);
    if (g_frame_half > 1) return false;
    const std::uint32_t at = ld32(kPackets + g_frame_half * 0x20u), kind = at >> 28;
    return kind == 0 || kind == 2 || kind == 3;  // main memory, cached or not
}

void log_time(int which, std::chrono::steady_clock::time_point started, std::size_t count) {
    static const bool log = std::getenv("PS2_DW3_POSE_LOG") != nullptr;
    if (!log) return;
    static std::uint64_t micro[2], items[2], passes[2];
    micro[which] += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count());
    items[which] += count;
    if (++passes[which] % 120) return;
    std::fprintf(stderr, "[drawlist] %s per pass: %.0f us for %.0f\n", which ? "shadows" : "people and trails", micro[which] / 120.0, items[which] / 120.0);
    micro[which] = items[which] = 0;
}

void clear_out() {
    for (std::vector<std::uint8_t> &o : g_out) o.clear();
    g_bad = false;
}

// s0 = the slots, s3 = how many are on the list at sp+0x70, s5 = the view.
bool people(Cpu &c) {
    const std::uint32_t base = c.r[16].w[0], n = c.r[19].w[0], list = c.r[29].w[0] + 0x70u, test = ld32(kTrailCount), slots = test & 0xFFFFu;
    if (n > 1024 || (test >> 16) != 0x2A22u || slots > 1024 || !ready(c, kBodyPerson) || !has_code(kTrail)) return true;
    const auto started = std::chrono::steady_clock::now();
    static std::vector<std::int32_t> key;
    static std::vector<std::uint32_t> slot;
    key.resize(n);
    slot.resize(n);
    for (std::uint32_t i = 0; i < n; ++i) {
        const std::uint32_t s = slot[i] = ld32(list + i * 4);
        key[i] = static_cast<std::int32_t>((ld32(s + 0x24) << 8) + static_cast<std::uint32_t>(signed8(s + 0x2B)) + (static_cast<std::uint32_t>(signed8(s + 0x2A)) << 4));
    }
    exchange_sort(key, slot);
    // Where a model begins on the list (+0x30) and where its colours change (+0x31).
    std::uint32_t model = 0;
    std::int32_t colours = 0xFF;
    static std::vector<parallel::Item> items, players;
    items.clear();
    players.clear();
    for (std::uint32_t i = 0; i < n; ++i) {
        const std::uint32_t s = slot[i], m = ld32(s + 0x24);
        const std::int32_t k = signed8(s + 0x2B);
        st32(list + i * 4, s);
        st8(s + 0x30, m != model);
        st8(s + 0x31, m != model || k != colours);
        model = m;
        colours = k;
        const bool player = ld8(s + 0x2A) == 0 && ld8(ld32(s + 0x10) + 0x232) == 0;
        (player ? players : items).push_back({s, i});
    }
    g_view = c.r[21].w[0];
    g_people = n;
    g_last_person = n - 1;
    for (std::uint32_t i = 0; i < slots; ++i)
        for (std::uint32_t k = 0; k < 2; ++k) items.push_back({base + i * kSlot, n + i * 2 + k});
    g_pieces.assign(n + slots * 2, Piece{});
    clear_out();
    g_list = vif::people_on() ? vif::people_list() : nullptr;

    static parallel::Batch b;
    std::int64_t spent = 0;
    for (std::vector<parallel::Item> *work : {&players, &items}) {
        if (work->empty()) continue;
        parallel::start_batch(b, c);
        b.items = work->data();
        b.count = static_cast<std::uint32_t>(work->size());
        b.last = b.count;  // (nobody asks for the registers)
        b.chunk = 4;
        b.before = before_person;
        b.done = keep_piece;
        if (work == &items) parallel::run_on_all(b);
        else parallel::run_here(b);
        spent += b.spent.load();
        if (b.failed.load() || g_bad) halt("a helper could not write its piece of the drawing list");
    }
    put_together(kPackets + g_frame_half * 0x20u);
    if (g_list) vif::people_ready(std::exchange(g_list, nullptr));
    if (n) std::memcpy(g_ram + kLightOut, g_light_after, kLightOutSize);
    c.budget -= static_cast<std::int32_t>(std::min<std::int64_t>(spent, 0x20000000));
    set32(c.r[2], 1);
    log_time(0, started, n);
    return true;
}

// s0 = the slots, s2 = the view.
bool shadows(Cpu &c) {
    const std::uint32_t base = c.r[16].w[0], test = ld32(kShadowCount), slots = test & 0xFFFFu;
    if ((test >> 16) != 0x2A22u || slots > 1024 || !ready(c, kBodyShadow)) return true;
#ifdef PS2_GPU
    if (gs::gpu::shadows_cast()) {  // the effects draw them (gs/gpu/fx.inl)
        set32(c.r[16], base + slots * kSlot);
        set32(c.r[17], slots);
        set32(c.r[2], 1);
        return true;
    }
#endif
    const auto started = std::chrono::steady_clock::now();
    static std::vector<parallel::Item> items;
    items.clear();
    for (std::uint32_t i = 0; i < slots; ++i) items.push_back({base + i * kSlot, i});
    g_view = c.r[18].w[0];
    g_last_person = kUntouched;
    g_pieces.assign(slots, Piece{});
    clear_out();
    static parallel::Batch b;
    parallel::start_batch(b, c);
    b.items = items.data();
    b.count = b.last = slots;
    b.chunk = 8;
    b.before = before_shadow;
    b.done = keep_piece;
    parallel::run_on_all(b);
    if (b.failed.load() || g_bad) halt("a helper could not write its piece of the drawing list");
    put_together(kPackets + g_frame_half * 0x20u);
    c.budget -= static_cast<std::int32_t>(std::min<std::int64_t>(b.spent.load(), 0x20000000));
    set32(c.r[16], base + slots * kSlot);
    set32(c.r[17], slots);
    set32(c.r[2], 1);
    log_time(1, started, slots);
    return true;
}

}

bool on_break(Cpu &c, std::uint32_t pc) {
    if (pc == kBreakPeople) return people(c);
    if (pc == kBreakShadows) return shadows(c);
    return false;
}

}
