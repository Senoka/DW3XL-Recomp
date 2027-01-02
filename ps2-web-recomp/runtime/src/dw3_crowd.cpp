// DW3 XL: room between bodies (dw3xl/patch_elf.py BODY_PUSH), done here instead of by the game.
//
// Once a frame, between the first and second loops of the pose routine, the game moves every
// character that has a draw slot out of the bodies it stands in (0x14DC20). In slot order, 618 down
// to 0, each character
//  - is first moved out of one special body (0x2300A0: radius 170, placed by the matrix at
//    0x2904A0); a character moved there does nothing more this frame;
//  - then looks through the slots (618 down) for the first body it overlaps: radius 50 each, or for
//    a slot with +0x2A of 1 or 2 a radius that depends on the direction (0x151580, by the record's
//    type +0x21F), and within 160 (250) in height (+0x180). It moves straight out of that one body,
//    by up to 49 units, and that is all for it this frame.
// A player character only moves out of other players; some actions (+0x3C: knock-downs and the
// like) keep a character where it is; the last 19 slots only meet each other.
//
// With the 600 draw slots of the onscreen-limit patch that is 600 x 619 pairs a frame, each with
// work before the first test that could rule it out. And in a crowd it throws people about by up to
// five running steps in one frame, out of one neighbour and into the next and back the frame after:
// the jitter, sliding and running on the spot of big battles.
//
// PS2_DW3_PUSH=<mode>:
//   room (the default): as crowd, with manners (pass_room below). Whoever is on his way gives way to
//         those who stand, guard or strike, who hold their ground and at most edge aside; the overlaps
//         are worked out in several rounds, so that a knot of people opens instead of being shoved to
//         and fro; and people near the player who are not drawn keep their distance too. With the game's
//         own way of fighting (soldier_fighters=5) it is crowd: a fight of nine needs none of this.
//   crowd: every overlap counts, all worked out from where everyone stands and then
//         applied at once. Two bodies that could each move for the other share it (half each); a
//         character in several such overlaps gets the average of those halves, at most
//         PS2_DW3_PUSH_CAP (24) units a frame, a little over two running steps (less lets two
//         runners pass through each other). An overlap with a body that cannot move for it (a
//         player, someone knocked down) moves it out in full as before. At most 49 a frame in all.
//   same: the game's rules exactly, with a grid instead of every pair (the same frames as game).
//   game: the game's own pass.
//   off:  no pushes between bodies (the special body still pushes): for comparisons.
// PS2_DW3_PUSH_LOG=1: time, slots and pushes every 600 passes.
//
// Measured on three battles per build (900 frames each, the AI playing; jitter = soldier-seconds
// in a run or walk whose path was over twice the ground covered, jumps = one-frame moves of 30 units
// or more), game -> crowd: original squads jitter 1.5% -> 1.0%, jumps 0.10% -> 0.09%; 20 per squad
// 3.8 -> 2.4, 0.21 -> 0.12; twice the squads 9.8 -> 5.2, 0.54 -> 0.15; 40 per squad 4.3 -> 3.1,
// 0.58 -> 0.15. Bodies stand inside each other somewhat more often with the biggest squads (closer
// than 60 units: 54 -> 75 per 100 soldiers with twice the squads). Summing the halves instead of
// averaging them kept the game's spacing but also more of its jitter; pushing 1.5 or 2 times the
// average, or weighting the overlaps by depth (PS2_DW3_PUSH_STYLE=weighted), did no better overall
// (single battles differ a lot: compare several). The game's pass took 445K-785K emulated cycles a
// frame with 40 per squad (5% of the game thread); this one takes 26-61 us.
#include "dw3_parallel.hpp"
#include "ps2/fpu.hpp"
#include "ps2/generated.hpp"
#include "ps2/memory.hpp"
#include "ps2/settings.hpp"
#include "ps2/system.hpp"
#include "ps2/vu.hpp"

#include <xmmintrin.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace ps2::crowd {

namespace {

constexpr std::uint32_t kBreak = 0x06069A0Cu;  // patch_elf.py BODY_PUSH_CAVE + 12
constexpr std::uint32_t kGamePass = 0x0014DC20u, kObjectPush = 0x002300A0u, kAtan2 = 0x001B5478u, kRadius = 0x00151580u;
constexpr std::uint32_t kRadiusTable = 0x00251010u;
constexpr std::uint32_t kSlotSize = 0x2150u, kSentinel = 0x0A7FFFE0u;
constexpr std::int32_t kBudget = 0x40000000;
constexpr std::uint32_t kPi = 0x40490FDBu, kMinusPi = 0xC0490FDBu, kTwoPi = 0x40C90FDBu;
constexpr std::uint32_t kFifty = 0x42480000u, k160 = 0x43200000u, k250 = 0x437A0000u, kMostStep = 0x42440000u;

enum class Mode { game, same, crowd, off, room };

Mode mode() {
    static const Mode m = [] {
        const char *e = std::getenv("PS2_DW3_PUSH");
        Mode r = Mode::room;
        if (e && !std::strcmp(e, "crowd")) r = Mode::crowd;
        if (e && !std::strcmp(e, "game")) r = Mode::game;
        else if (e && !std::strcmp(e, "same")) r = Mode::same;
        else if (e && !std::strcmp(e, "off")) r = Mode::off;
        std::fprintf(stderr, "[push] room between bodies: %s\n",
                     r == Mode::game ? "the game's own pass" : r == Mode::same ? "the game's rules, done here" : r == Mode::off ? "off (test)" : r == Mode::crowd ? "crowd" : "room");
        return r;
    }();
    return m;
}

// PS2_DW3_PUSH_STYLE=sum|average|weighted (test aid): what a character gets from the overlaps it
// shares: the sum of the halves, their average, or their average weighted by how deep each overlap is.
enum class Style { sum, average, weighted };
Style style() {
    static const Style s = [] {
        const char *e = std::getenv("PS2_DW3_PUSH_STYLE");
        if (e && !std::strcmp(e, "sum")) return Style::sum;
        if (e && !std::strcmp(e, "weighted")) return Style::weighted;
        return Style::average;
    }();
    return s;
}

float shared_cap() {
    static const float cap = [] {
        const char *e = std::getenv("PS2_DW3_PUSH_CAP");
        const float v = e ? static_cast<float>(std::atof(e)) : 24.0f;
        return std::clamp(v, 1.0f, 49.0f);
    }();
    return cap;
}

bool good(std::uint32_t p) { return p >= 0x00100000u && p < 0x08000000u; }

// Where the game's pass keeps its numbers, read from its code (the onscreen-limit patch sets them).
struct Layout {
    std::uint32_t slots = 0;          // draw slots (619)
    std::uint32_t special = 0;        // slots from this one on only meet each other (600)
    std::uint32_t special_reach = 0;  // how many slots, from the top one down, those look through (19)
    std::uint32_t reach = 0;          // how many the others look through (619)
    std::uint32_t top = 0;            // the slot the looking starts from (618)
    std::uint32_t split = 0;          // the countdown of the looking at and above which the action rule applies (600)
    bool ok = false;
};

Layout read_layout() {
    Layout l;
    const std::uint32_t count = ld32(0x0014DC40u), split = ld32(0x0014DC7Cu), special_reach = ld32(0x0014DC98u), reach = ld32(0x0014DD10u);
    const std::uint32_t hi = ld32(0x0014DD2Cu), lo = ld32(0x0014DD30u), split2 = ld32(0x0014DD98u), most = ld32(0x0014E0B4u), knocked = ld32(0x0014DCACu);
    const bool words = (count >> 16) == 0x2412u && (split >> 16) == 0x2A43u && (special_reach >> 16) == 0x2413u && (reach >> 16) == 0x2413u &&
                       (hi >> 16) == 0x3C01u && (lo >> 16) == 0x3421u && (split2 >> 16) == 0x2A63u && most == 0x3C034244u && knocked == 0x2403004Fu;
    if (!words) return l;
    const std::uint32_t offset = ((hi & 0xFFFFu) << 16) | (lo & 0xFFFFu);
    l.slots = (count & 0xFFFFu) + 1;
    l.special = split & 0xFFFFu;
    l.special_reach = special_reach & 0xFFFFu;
    l.reach = reach & 0xFFFFu;
    l.top = offset / kSlotSize;
    l.split = split2 & 0xFFFFu;
    l.ok = offset % kSlotSize == 0 && l.slots <= 1024 && l.top < l.slots && l.reach >= 1 && l.reach <= l.top + 1 && l.special_reach >= 1 &&
           l.special_reach <= l.top + 1 && l.special <= l.slots;
    return l;
}

// Calls into the game's code on a Cpu of our own (the caller's registers, a huge budget), back at a
// return address no code has; the cycles it used are added up to charge the caller.
struct Guest {
    Cpu w;
    std::int64_t spent = 0;
    bool failed = false;

    void start(const Cpu &c) {
        w = c;
        spent = 0;
        failed = false;
    }
    std::uint32_t call(std::uint32_t fn, std::uint32_t a0, std::uint32_t f12 = 0, std::uint32_t f13 = 0) {
        w.budget = kBudget;
        set32(w.r[4], a0);
        w.f[12] = f12;
        w.f[13] = f13;
        set32(w.r[31], kSentinel);
        w.pc = fn;
        const parallel::GameRounding rounding;
        while (w.pc != kSentinel) {
            if (w.pc & kUnwind) {
                failed = true;
                break;
            }
            dispatch(w, 0, 0);
        }
        spent += kBudget - w.budget;
        return w.r[2].w[0];
    }
    std::uint32_t f0() const { return w.f[0]; }
};

std::uint32_t fabs_bits(std::uint32_t x) { return x & fp::kAbs; }
bool le(std::uint32_t a, std::uint32_t b) { return fp::key(a) <= fp::key(b); }
float as_float(std::uint32_t x) { return std::bit_cast<float>(x); }
std::uint32_t as_bits(float f) { return std::bit_cast<std::uint32_t>(f); }

// The angle into (-pi, pi] as the game does it.
std::uint32_t wrap(std::uint32_t th) {
    if (!le(th, kPi)) return fp::sub(th, kTwoPi);
    if (le(th, kMinusPi)) return fp::add(kTwoPi, th);
    return th;
}

bool knocked_about(std::int16_t action) {
    switch (action) {
    case 0x4F: case 0x3D: case 0x3E: case 0x4C: case 0x4D: case 0x5D: case 0x5A: case 0x5B: case 0x6D: case 0x6E: return true;
    default: return false;
    }
}

struct Body {
    std::uint32_t slot = 0, ch = 0, rec = 0, index = 0;
    std::uint32_t reach = 0;      // how many slots it looks through as the one moving (0: it does not move)
    std::int16_t action = 0;
    std::int8_t shape = 0, type = 0;
    std::uint8_t kind = 0;
    bool pusher = false;          // others move out of it (in use, +0x38 clear)
    float bound = 50.0f;          // the most its radius can be
    float x = 0, z = 0;           // for the grid (and the crowd mode's maths)
    bool drawn = true;            // it has a draw slot (the room mode has others too)
};

// Bodies by where they stand: cells of 128 units hashed into buckets.
struct Grid {
    static constexpr std::uint32_t kBuckets = 4096;
    static constexpr float kCell = 128.0f;
    std::vector<std::uint16_t> bucket[kBuckets];
    std::vector<std::uint32_t> used;
    std::vector<std::uint32_t> home;

    static std::int32_t cell(float v) {
        if (!(v > -1.0e7f && v < 1.0e7f)) return 0;
        return static_cast<std::int32_t>(std::floor(v / kCell));
    }
    static std::uint32_t hash(std::int32_t cx, std::int32_t cz) {
        return ((static_cast<std::uint32_t>(cx) * 73856093u) ^ (static_cast<std::uint32_t>(cz) * 19349663u)) & (kBuckets - 1);
    }
    void reset(std::size_t n) {
        for (std::uint32_t b : used) bucket[b].clear();
        used.clear();
        home.assign(n, ~0u);
    }
    void put(std::uint32_t i, float x, float z) {
        const std::uint32_t h = hash(cell(x), cell(z));
        home[i] = h;
        if (bucket[h].empty()) used.push_back(h);
        bucket[h].push_back(static_cast<std::uint16_t>(i));
    }
    void move(std::uint32_t i, float x, float z) {
        const std::uint32_t h = hash(cell(x), cell(z));
        if (h == home[i]) return;
        auto &old = bucket[home[i]];
        old.erase(std::find(old.begin(), old.end(), static_cast<std::uint16_t>(i)));
        home[i] = h;
        if (bucket[h].empty()) used.push_back(h);
        bucket[h].push_back(static_cast<std::uint16_t>(i));
    }
    // Every body whose cell meets the square of half-size r around (x, z), once each.
    template <typename F>
    void around(float x, float z, float r, F &&f) const {
        static thread_local std::vector<std::uint32_t> stamp;   // (several threads look at once: pass_room)
        static thread_local std::uint32_t query = 0;
        if (stamp.size() < home.size()) stamp.resize(home.size(), 0);
        if (++query == 0) {
            std::fill(stamp.begin(), stamp.end(), 0u);
            query = 1;
        }
        const std::int32_t x0 = cell(x - r), x1 = cell(x + r), z0 = cell(z - r), z1 = cell(z + r);
        if (x1 - x0 > 64 || z1 - z0 > 64) {  // far out of the usual: look at everyone
            for (std::uint32_t b : used)
                for (std::uint16_t i : bucket[b])
                    if (stamp[i] != query) {
                        stamp[i] = query;
                        f(i);
                    }
            return;
        }
        for (std::int32_t cx = x0; cx <= x1; ++cx)
            for (std::int32_t cz = z0; cz <= z1; ++cz)
                for (std::uint16_t i : bucket[hash(cx, cz)])
                    if (stamp[i] != query) {
                        stamp[i] = query;
                        f(i);
                    }
    }
};

struct Stats {
    std::uint64_t micro = 0, passes = 0, bodies = 0, movers = 0, tests = 0, pushes = 0, guest_cycles = 0;
};

Grid g_grid;
std::vector<Body> g_bodies;
Guest g_guest;

float radius_bound(std::int8_t shape, std::int8_t type) {
    if (shape != 1 && shape != 2) return 50.0f;
    const std::uint32_t at = kRadiusTable + static_cast<std::uint32_t>(static_cast<std::int32_t>(type) * 8);
    if (!good(at)) return 2000.0f;
    const float a = std::fabs(as_float(ld32(at))), b = std::fabs(as_float(ld32(at + 4)));
    const float m = std::max(a, b);
    return (m == m && m < 2000.0f) ? m * 1.01f + 1.0f : 2000.0f;
}

// The game's look at one pair (0x14DDE8..0x14E180): whether `mover` overlaps `other`, and if so the
// game's push for it (its sum of radii, the distance, d = mover - other).
struct Pair {
    bool hit = false;
    std::uint32_t sum = 0, dist = 0, dx = 0, dz = 0, height = 0;
};

Pair look(Guest &g, Vu0Regs &v, const Body &m, const std::uint32_t p0[4], const Body &o) {
    Pair r;
    const std::uint32_t p1[4] = {ld32(o.ch + 0x150), ld32(o.ch + 0x180), ld32(o.ch + 0x158), ld32(o.ch + 0x15C)};
    r.dx = fp::sub(p0[0], p1[0]);
    r.dz = fp::sub(p0[2], p1[2]);
    std::uint32_t r0 = kFifty, r1 = kFifty, h = k160;
    if (m.shape == 1 || m.shape == 2) {
        g.call(kAtan2, 0, r.dx, r.dz);
        const std::uint32_t th = wrap(fp::sub(fp::add(kPi, g.f0()), ld32(m.ch + 0x44)));
        g.call(kRadius, static_cast<std::uint32_t>(static_cast<std::int32_t>(m.type)), th);
        r0 = g.f0();
    }
    if (o.shape == 1 || o.shape == 2) {
        g.call(kAtan2, 0, r.dx, r.dz);
        const std::uint32_t th = wrap(fp::sub(g.f0(), ld32(o.ch + 0x44)));
        g.call(kRadius, static_cast<std::uint32_t>(static_cast<std::int32_t>(o.type)), th);
        r1 = g.f0();
        h = o.shape == 1 ? k160 : k250;
    }
    r.sum = fp::add(r0, r1);
    if (!le(fabs_bits(fp::sub(p0[0], p1[0])), r.sum) || !le(fabs_bits(fp::sub(p0[2], p1[2])), r.sum)) return r;
    // The distance as the game's VU0 code works it out (vf31.x scales z: 1 in the game).
    v.vf[1].w[0] = p0[0], v.vf[1].w[1] = p0[1], v.vf[1].w[2] = p0[2], v.vf[1].w[3] = p0[3];
    v.vf[2].w[0] = p1[0], v.vf[2].w[1] = p1[1], v.vf[2].w[2] = p1[2], v.vf[2].w[3] = p1[3];
    vu::sub(v, 15u, 3u, 2u, 1u);
    vu::mulbc(v, 8u, 6u, 31u, v.vf[3].w[2]);
    vu::mulabc(v, 8u, 3u, v.vf[3].w[0]);
    vu::maddbc(v, 8u, 4u, 6u, v.vf[3].w[2]);
    vu::sqrt(v, v.vf[4].w[0]);
    r.dist = v.q;
    if (!le(r.dist, r.sum)) return r;
    if (!le(fabs_bits(fp::sub(p0[1], p1[1])), h)) return r;
    r.height = h;
    r.hit = true;
    return r;
}

// May `o` move `m` (the game's rules for the pair, besides the overlap)?
bool rule(const Layout &l, const Body &m, const Body &o) {
    if (!m.reach || !o.pusher || o.index == m.index) return false;
    if (o.index > l.top || l.top - o.index >= m.reach) return false;
    const std::uint32_t countdown = m.reach - (l.top - o.index);
    if (countdown >= l.split) return m.action != 0x4F && m.action != 0x5D;
    return m.kind != 0 || o.kind == 0;
}

void add_to(std::uint32_t ch, std::uint32_t px, std::uint32_t pz) {
    st32(ch + 0x50, fp::add(ld32(ch + 0x50), px));
    st32(ch + 0x58, fp::add(ld32(ch + 0x58), pz));
    st32(ch + 0x150, fp::add(ld32(ch + 0x150), px));
    st32(ch + 0x158, fp::add(ld32(ch + 0x158), pz));
}

// Everyone in a draw slot, in the game's order (top slot first). Returns false when a slot's
// character cannot be right (the game's own pass runs instead).
bool gather(const Layout &l, std::uint32_t base) {
    g_bodies.clear();
    for (std::uint32_t k = 0; k < l.slots; ++k) {
        const std::uint32_t i = l.slots - 1 - k, slot = base + i * kSlotSize;
        if (!static_cast<std::int8_t>(ld8(slot + 0x28))) continue;
        Body b;
        b.slot = slot;
        b.index = i;
        b.ch = ld32(slot + 0x20);
        b.rec = ld32(slot + 0x10);  // read as the game reads it, whatever it holds
        if (!good(b.ch)) return false;
        b.action = static_cast<std::int16_t>(ld16(b.ch + 0x3C));
        b.shape = static_cast<std::int8_t>(ld8(slot + 0x2A));
        b.type = static_cast<std::int8_t>(ld8(b.rec + 0x21F));
        b.kind = ld8(b.rec + 0x232);
        b.pusher = ld32(b.ch + 0x38) == 0;
        b.bound = radius_bound(b.shape, b.type);
        g_bodies.push_back(b);
    }
    return true;
}

// Who moves this frame (the game's tests, in its order, with the special body's push): sets reach.
// In the game the special body's push for one character comes just before that character's own look
// at the others; `per_body` is called there.
template <typename F>
void movers(const Layout &l, Guest &g, Stats &s, F &&per_body) {
    // The special body (0x2300A0): the point at 0x2904A0 turned about the one at 0x58A650. Whoever is further from that one than
    // the turned point can be, its radius of 170, his own and some to spare is not asked about; the answer is no.
    static const bool check = std::getenv("PS2_DW3_PUSH_CHECK") != nullptr;
    static std::int64_t usual = 900;  // (what the last question took, for the clock)
    const float ox = as_float(ld32(0x002904A0u)), oy = as_float(ld32(0x002904A4u)), oz = as_float(ld32(0x002904A8u));
    const float cx = as_float(ld32(0x0058A650u)), cz = as_float(ld32(0x0058A658u));
    const float around = std::sqrt(ox * ox + oy * oy + oz * oz) * 1.001f + 170.0f + 20.0f;
    for (Body &b : g_bodies) {
        b.reach = 0;
        if (!b.pusher) continue;
        std::uint32_t reach;
        if (b.index >= l.special) {
            if (static_cast<std::int16_t>(ld16(b.rec + 0x20A)) == 6) continue;
            reach = l.special_reach;
        } else {
            if (knocked_about(b.action)) continue;
            reach = l.reach;
        }
        const float dx = as_float(ld32(b.ch + 0x150)) - cx, dz = as_float(ld32(b.ch + 0x158)) - cz, far = around + std::max(b.bound, 50.0f);
        const bool away = dx * dx + dz * dz > far * far;  // (false as well for what is no number)
        if (away && check) {
            static std::uint64_t asked = 0, wrong = 0;
            const float x = as_float(ld32(b.ch + 0x150)), z = as_float(ld32(b.ch + 0x158));
            if (g.call(kObjectPush, b.slot) || x != as_float(ld32(b.ch + 0x150)) || z != as_float(ld32(b.ch + 0x158))) ++wrong;
            if (++asked % 20000 == 0) std::fprintf(stderr, "[push-check] %llu left out, %llu wrongly\n", static_cast<unsigned long long>(asked), static_cast<unsigned long long>(wrong));
        }
        bool pushed = false;
        if (away) {
            g.spent += usual;
        } else {
            const std::int64_t before = g.spent;
            pushed = g.call(kObjectPush, b.slot) != 0;
            usual = g.spent - before;
        }
        if (pushed) {
            per_body(b, true);
            continue;
        }
        b.reach = reach;
        ++s.movers;
        per_body(b, false);
    }
}

void pass_same(const Layout &l, Guest &g, const Cpu &c, Stats &s) {
    static Vu0Regs v;
    v.vf[0] = c.vu0.vf[0];
    v.vf[31] = c.vu0.vf[31];
    float most = 50.0f;
    g_grid.reset(g_bodies.size());
    for (std::uint32_t i = 0; i < g_bodies.size(); ++i) {
        Body &b = g_bodies[i];
        b.x = as_float(ld32(b.ch + 0x150));
        b.z = as_float(ld32(b.ch + 0x158));
        most = std::max(most, b.bound);
        g_grid.put(i, b.x, b.z);
    }
    static std::vector<std::uint32_t> candidates;
    movers(l, g, s, [&](Body &m, bool moved_by_object) {
        const std::uint32_t mi = static_cast<std::uint32_t>(&m - g_bodies.data());
        m.x = as_float(ld32(m.ch + 0x150));
        m.z = as_float(ld32(m.ch + 0x158));
        g_grid.move(mi, m.x, m.z);
        if (moved_by_object) return;
        const std::uint32_t p0[4] = {ld32(m.ch + 0x150), ld32(m.ch + 0x180), ld32(m.ch + 0x158), ld32(m.ch + 0x15C)};
        candidates.clear();
        g_grid.around(m.x, m.z, m.bound + most + 1.0f, [&](std::uint32_t j) {
            if (rule(l, m, g_bodies[j])) candidates.push_back(j);
        });
        // The game looks from the top slot down and takes the first one it overlaps.
        std::sort(candidates.begin(), candidates.end(), [](std::uint32_t a, std::uint32_t b) { return g_bodies[a].index > g_bodies[b].index; });
        for (std::uint32_t j : candidates) {
            ++s.tests;
            const Pair p = look(g, v, m, p0, g_bodies[j]);
            if (!p.hit) continue;
            std::uint32_t step = fp::sub(p.sum, p.dist);
            if (le(kMostStep, step)) step = kMostStep;
            std::uint32_t px, pz;
            if (fp::key(0u) == fp::key(p.dist)) {
                px = step;
                pz = 0;
            } else {
                px = fp::div(fp::mul(step, p.dx), p.dist).value;
                pz = fp::div(fp::mul(step, p.dz), p.dist).value;
            }
            add_to(m.ch, px, pz);
            m.x = as_float(ld32(m.ch + 0x150));
            m.z = as_float(ld32(m.ch + 0x158));
            g_grid.move(mi, m.x, m.z);
            ++s.pushes;
            break;
        }
    });
}

void pass_crowd(const Layout &l, Guest &g, const Cpu &c, Stats &s, bool off) {
    // Who moves, with the special body's pushes, in the game's order.
    movers(l, g, s, [](Body &, bool) {});
    if (off) return;
    static Vu0Regs v;
    v.vf[0] = c.vu0.vf[0];
    v.vf[31] = c.vu0.vf[31];
    float most = 50.0f;
    g_grid.reset(g_bodies.size());
    for (std::uint32_t i = 0; i < g_bodies.size(); ++i) {
        Body &b = g_bodies[i];
        b.x = as_float(ld32(b.ch + 0x150));
        b.z = as_float(ld32(b.ch + 0x158));
        most = std::max(most, b.bound);
        g_grid.put(i, b.x, b.z);
    }
    // Everyone's push from where everyone stands now, then all of them at once.
    struct Push {
        float sx = 0, sz = 0;  // shared with bodies that could move for it
        float wx = 0, wz = 0, weight = 0;  // the same, each weighted by its overlap
        float fx = 0, fz = 0;  // from bodies that cannot
        std::uint32_t shared = 0;
        bool any = false;
    };
    static std::vector<Push> push;
    push.assign(g_bodies.size(), Push{});
    for (std::uint32_t mi = 0; mi < g_bodies.size(); ++mi) {
        const Body &m = g_bodies[mi];
        if (!m.reach) continue;
        const std::uint32_t p0[4] = {ld32(m.ch + 0x150), ld32(m.ch + 0x180), ld32(m.ch + 0x158), ld32(m.ch + 0x15C)};
        g_grid.around(m.x, m.z, m.bound + most + 1.0f, [&](std::uint32_t j) {
            const Body &o = g_bodies[j];
            if (!rule(l, m, o)) return;
            ++s.tests;
            const Pair p = look(g, v, m, p0, o);
            if (!p.hit) return;
            const float sum = as_float(p.sum), dist = as_float(p.dist);
            float ux = 1.0f, uz = 0.0f;
            if (dist > 0.0f) {
                ux = as_float(p.dx) / dist;
                uz = as_float(p.dz) / dist;
            } else if (o.index > m.index) {
                ux = -1.0f;  // on the same spot: the two go opposite ways
            }
            const float overlap = sum - dist;
            // Shared when the other could move for this one too (the same rules the other way round).
            const bool both = rule(l, o, m) && std::fabs(as_float(p0[1]) - as_float(ld32(o.ch + 0x180))) <= (m.shape == 2 ? 250.0f : 160.0f);
            Push &q = push[mi];
            q.any = true;
            if (both) {
                q.sx += 0.5f * overlap * ux;
                q.sz += 0.5f * overlap * uz;
                q.wx += 0.5f * overlap * overlap * ux;
                q.wz += 0.5f * overlap * overlap * uz;
                q.weight += overlap;
                ++q.shared;
            } else {
                const float step = std::min(overlap, 49.0f);
                q.fx += step * ux;
                q.fz += step * uz;
            }
        });
    }
    const float cap = shared_cap();
    for (std::uint32_t mi = 0; mi < g_bodies.size(); ++mi) {
        const Push &q = push[mi];
        if (!q.any) continue;
        float sx = q.sx, sz = q.sz;
        if (q.shared > 1 && style() == Style::average) {
            sx /= static_cast<float>(q.shared);
            sz /= static_cast<float>(q.shared);
        } else if (q.shared > 1 && style() == Style::weighted && q.weight > 0.0f) {
            sx = q.wx / q.weight;
            sz = q.wz / q.weight;
        }
        const float shared = std::sqrt(sx * sx + sz * sz);
        if (shared > cap) {
            sx *= cap / shared;
            sz *= cap / shared;
        }
        float px = sx + q.fx, pz = sz + q.fz;
        const float all = std::sqrt(px * px + pz * pz);
        if (all > 49.0f) {
            px *= 49.0f / all;
            pz *= 49.0f / all;
        }
        if (all < 1.0e-4f) continue;
        add_to(g_bodies[mi].ch, as_bits(px), as_bits(pz));
        ++s.pushes;
    }
}

// ---- The room mode

float tuned(const char *name, float fallback) {
    const char *e = std::getenv(name);
    return e ? static_cast<float>(std::atof(e)) : fallback;
}
const float kHold = tuned("PS2_DW3_ROOM_HOLD", 1.0f);          // how far those who stand edge aside in a frame, at most
const float kSlack = tuned("PS2_DW3_ROOM_SLACK", 6.0f);        // and overlaps they do not mind
const float kUndrawn = tuned("PS2_DW3_ROOM_UNDRAWN", 4000.0f); // people who are not drawn count this near the player
const float kFile = tuned("PS2_DW3_ROOM_FILE", 50.0f);       // room between two of a side who are in no fight: their places in a squad are closer than a fight's
const float kAround = tuned("PS2_DW3_ROOM_AROUND", 0.4f);     // of his own step, sideways, past somebody who stands in his way
const int kRounds = static_cast<int>(tuned("PS2_DW3_ROOM_ROUNDS", 5.0f));
constexpr std::uint32_t kPool = 0x002D0640u, kRecord = 0x290u, kPlayers = 0x004B03A0u;
constexpr std::uint32_t kEngageWord = 0x7F30u;  // 0: soldier_fighters=5, the game's own way of fighting

// How readily somebody makes room: 1 on the run .. 0.1 while he strikes.
float ready(const Body &b) {
    float w;
    if (b.action >= 0x96) w = 0.1f;
    else switch (b.action) {
        case 5: w = 1.0f; break;                                       // running
        case 9: case 10: case 0x70: case 0x72: case 0x73: w = 0.7f; break;  // walking, and sideways behind the guard
        case 16: case 17: case 18: w = 0.5f; break;                    // struck
        default: w = 0.2f; break;                                      // standing, turning, on guard
    }
    return b.kind == 7 ? w : w * 0.3f;  // soldiers make room for officers
}
bool holds(const Body &b) { return b.action != 5 && b.action != 9 && b.action != 10 && b.action != 0x70 && b.action != 0x72 && b.action != 0x73 && (b.action < 16 || b.action > 18); }

// People near a player without a draw slot: behind the camera they would crowd together unseen, and
// spread out in plain view when it turns.
void gather_undrawn() {
    const std::uint32_t pool = ld32(kPool);
    if (!good(pool)) return;
    static std::vector<std::uint32_t> known;
    known.clear();
    for (const Body &b : g_bodies) known.push_back(b.ch);
    std::sort(known.begin(), known.end());
    float px[2], pz[2];
    int players = 0;
    for (std::uint32_t k = 0; k < 2; ++k)
        if (const std::uint32_t me = ld32(kPlayers + k * 0x70u + 0x24u); good(me)) px[players] = as_float(ld32(me + 0x150)), pz[players] = as_float(ld32(me + 0x158)), ++players;
    for (std::uint32_t i = 0; i < settings::kMaxPool; ++i) {
        const std::uint32_t ch = pool + i * kRecord;
        if (ld8(ch + 0x238) == 0x4Au || ld8(ch + 0x232) != 7 || ld8(ch + 0x23A) != 0) continue;
        const float x = as_float(ld32(ch + 0x150)), z = as_float(ld32(ch + 0x158));
        bool near = false;
        for (int k = 0; k < players; ++k) near = near || (std::fabs(x - px[k]) < kUndrawn && std::fabs(z - pz[k]) < kUndrawn);
        if (!near || std::binary_search(known.begin(), known.end(), ch)) continue;
        Body b;
        b.ch = b.rec = ch;
        b.index = 0xFFFFu + i;
        b.action = static_cast<std::int16_t>(ld16(ch + 0x3C));
        b.type = static_cast<std::int8_t>(ld8(ch + 0x21F));
        b.kind = 7;
        b.pusher = ld32(ch + 0x38) == 0;
        b.drawn = false;
        b.reach = b.pusher && !knocked_about(b.action) ? 1 : 0;
        g_bodies.push_back(b);
    }
}

// Who runs up against somebody who stands (dw3_target.cpp asks: he then waits, or goes for another).
struct Trail {
    float x = 0, z = 0;
    std::uint64_t pass = 0, bumped = 0, side_at = 0;
    std::uint8_t held = 0;
    std::int8_t side = 0;     // which way round he goes
};
Trail g_trail[settings::kMaxPool];
std::uint64_t g_pass = 1000;
constexpr std::uint64_t kSide = 60;  // he keeps to a side for as long as he is held up, and so many frames more
const int kHeld = static_cast<int>(tuned("PS2_DW3_ROOM_HELD", 3.0f));  // frames without getting on

bool may_move(const Layout &l, const Body &m, const Body &o) {
    if (m.drawn && o.drawn) return rule(l, m, o);
    return m.reach && o.pusher && m.index != o.index && (m.kind != 0 || o.kind == 0);
}

void pass_room(const Layout &l, Guest &g, const Cpu &c, Stats &s) {
    movers(l, g, s, [](Body &, bool) {});
    gather_undrawn();
    static Vu0Regs v;
    v.vf[0] = c.vu0.vf[0];
    v.vf[31] = c.vu0.vf[31];
    const std::size_t n = g_bodies.size();
    float most = 50.0f;
    g_grid.reset(n);
    static std::vector<float> x, z, w, by, bz;
    static std::vector<std::uint8_t> count, hold, hard, wall, fights;
    fights.resize(n);
    ++g_pass;
    x.resize(n), z.resize(n), w.resize(n), by.resize(n), bz.resize(n), count.resize(n), hold.resize(n);
    hard.assign(n, 0);
    wall.assign(n, 0);
    for (std::uint32_t i = 0; i < n; ++i) {
        Body &b = g_bodies[i];
        x[i] = b.x = as_float(ld32(b.ch + 0x150));
        z[i] = b.z = as_float(ld32(b.ch + 0x158));
        w[i] = ready(b);
        hold[i] = holds(b);
        fights[i] = b.kind != 7 || ld8(b.ch + 0x237) == 6;
        most = std::max(most, b.bound);
        g_grid.put(i, b.x, b.z);
    }
    // Who is, or soon may be, in whose way; the game's radii for the pair, once.
    struct Two {
        std::uint32_t a, b;
        float sum, for_a, for_b;  // what part of an overlap each makes up
    };
    static std::vector<Two> pairs;
    pairs.clear();
    constexpr float kSoon = 24.0f;
    // On the posing threads, some people each, and put together in their order: the sums below are the same
    // to the last bit however many take part. Who is not a plain circle needs the game's own test (look),
    // which only this thread can run: those are marked (sum < 0) and settled when all are there.
    constexpr std::uint32_t kShare = 4, kShares = 512;   // (a thread takes 16 shares at a time)
    struct Share {
        std::vector<Two> pairs;
        std::uint64_t tests = 0;
    };
    static Share shares[kShares];
    static const Layout *layout;
    static float reach;
    static unsigned rounding;
    layout = &l, reach = most, rounding = _mm_getcsr();
    const std::uint32_t count_shares = static_cast<std::uint32_t>(std::min<std::size_t>((n + kShare - 1) / kShare, kShares));
    static std::uint32_t per_share;
    per_share = count_shares ? static_cast<std::uint32_t>((n + count_shares - 1) / count_shares) : 0;
    const auto find = [](std::uint32_t part) {
        _mm_setcsr(rounding);   // (the helpers keep that of whatever they did last)
        Share &mine = shares[part];
        mine.pairs.clear(), mine.tests = 0;
        const std::uint32_t all_people = static_cast<std::uint32_t>(g_bodies.size());
        for (std::uint32_t i = part * per_share; i < std::min(all_people, (part + 1) * per_share); ++i) {
        const Body &m = g_bodies[i];
        g_grid.around(m.x, m.z, m.bound + reach + kSoon, [&](std::uint32_t j) {
            if (j <= i) return;
            const Body &o = g_bodies[j];
            const bool a = may_move(*layout, m, o), b = may_move(*layout, o, m);
            if (!a && !b) return;
            float sum = 100.0f;
            const float dx = m.x - o.x, dz = m.z - o.z, high = std::fabs(as_float(ld32(m.ch + 0x180)) - as_float(ld32(o.ch + 0x180)));
            ++mine.tests;
            if (m.shape == 1 || m.shape == 2 || o.shape == 1 || o.shape == 2) {
                sum = -1.0f;
            } else if (!fights[i] && !fights[j] && ld8(m.ch + 0x234) == ld8(o.ch + 0x234)) {
                sum = kFile;
                if (high > 160.0f || dx * dx + dz * dz > (sum + kSoon) * (sum + kSoon)) return;
            } else if (high > 160.0f || dx * dx + dz * dz > (sum + kSoon) * (sum + kSoon)) {
                return;
            }
            const float all = w[i] + w[j];
            mine.pairs.push_back({i, j, sum, a && b ? w[i] / all : a ? 1.0f : 0.0f, a && b ? w[j] / all : b ? 1.0f : 0.0f});
        });
        }
    };
    if (count_shares > 3 && parallel::thread_count() > 1) {
        static parallel::Batch batch;
        parallel::start_batch(batch, c);
        batch.each = find;
        batch.count = count_shares;
        batch.chunk = 1;
        parallel::run_on_all(batch);
        batch.each = nullptr;
    } else {
        for (std::uint32_t part = 0; part < count_shares; ++part) find(part);
    }
    for (std::uint32_t part = 0; part < count_shares; ++part) {
        s.tests += shares[part].tests;
        for (Two &t : shares[part].pairs) {
            if (t.sum < 0.0f) {
                const Body &m = g_bodies[t.a], &o = g_bodies[t.b];
                const std::uint32_t p0[4] = {ld32(m.ch + 0x150), ld32(m.ch + 0x180), ld32(m.ch + 0x158), ld32(m.ch + 0x15C)};
                const Pair p = look(g, v, m, p0, o);
                if (!p.hit) continue;
                t.sum = as_float(p.sum);
            }
            pairs.push_back(t);
        }
    }
    for (int round = 0; round < kRounds; ++round) {
        std::fill(by.begin(), by.end(), 0.0f);
        std::fill(bz.begin(), bz.end(), 0.0f);
        std::fill(count.begin(), count.end(), std::uint8_t{0});
        for (const Two &t : pairs) {
            float dx = x[t.a] - x[t.b], dz = z[t.a] - z[t.b];
            float d = std::sqrt(dx * dx + dz * dz);
            float over = t.sum - d;
            if (hold[t.a] && hold[t.b]) over -= kSlack;
            if (over <= 0.0f) continue;
            if (d < 0.01f) {  // on the same spot: apart in a direction of their own
                const float turn = static_cast<float>(g_bodies[t.a].ch >> 4 & 1023u) * 0.0061359f;
                dx = std::sin(turn), dz = std::cos(turn), d = 1.0f;
            }
            dx *= over / d, dz *= over / d;
            by[t.a] += dx * t.for_a, bz[t.a] += dz * t.for_a, count[t.a] += t.for_a > 0.0f;
            by[t.b] -= dx * t.for_b, bz[t.b] -= dz * t.for_b, count[t.b] += t.for_b > 0.0f;
            if (hold[t.a]) wall[t.b] = 1;
            if (hold[t.b]) wall[t.a] = 1;
            if (t.for_a == 1.0f && t.for_b == 0.0f && g_bodies[t.b].kind < 6) hard[t.a] = 1;  // out of a player's or an officer's way, at once
            if (t.for_b == 1.0f && t.for_a == 0.0f && g_bodies[t.a].kind < 6) hard[t.b] = 1;
        }
        for (std::size_t i = 0; i < n; ++i) {
            if (!count[i]) continue;
            const float k = count[i] > 1 ? 1.4f / static_cast<float>(count[i]) : 1.0f;  // (all of it from each would overshoot)
            x[i] += by[i] * k, z[i] += bz[i] * k;
            // Nobody goes further in a frame than he may, whatever the round.
            const Body &b = g_bodies[i];
            const float ox = x[i] - b.x, oz = z[i] - b.z, far = std::sqrt(ox * ox + oz * oz);
            const float cap = hard[i] ? 49.0f : hold[i] ? kHold : 24.0f;
            if (far > cap) x[i] = b.x + ox * cap / far, z[i] = b.z + oz * cap / far;
        }
    }
    for (std::size_t i = 0; i < n; ++i) {
        float px = x[i] - g_bodies[i].x, pz = z[i] - g_bodies[i].z;
        const std::uint32_t ch = g_bodies[i].ch, pool = ld32(kPool), at = (ch - pool) / kRecord;
        if (g_bodies[i].kind == 7 && ch >= pool && at < settings::kMaxPool) {
            Trail &t = g_trail[at];
            if (t.pass + 1 == g_pass && !hold[i]) {
                // His own step since the last pass, and what is left of it.
                const float ox = g_bodies[i].x - t.x, oz = g_bodies[i].z - t.z, own = ox * ox + oz * oz;
                if (wall[i] && own > 0.6f && own < 900.0f && (ox + px) * ox + (oz + pz) * oz < 0.4f * own) {
                    // Past him, on the side he is already going by (straight behind him: each man to his own).
                    float sx = -oz, sz = ox;
                    const float lean = sx * px + sz * pz;
                    if (!t.side || t.side_at + kSide < g_pass) t.side = (std::fabs(lean) > 0.05f * own ? lean < 0.0f : (at & 1u) != 0) ? -1 : 1;
                    t.side_at = g_pass;
                    if (t.side < 0) sx = -sx, sz = -sz;
                    px += kAround * sx, pz += kAround * sz;
                    if (++t.held >= kHeld) {
                        t.held = 0, t.bumped = g_pass;
                        // On his way to an enemy he stops here (the stick at +0x19C, +0x19E); what next is for his next thought.
                        if (const std::uint8_t mode = ld8(ch + 0x237); mode == 5 || mode == 6) st16(ch + 0x19C, 0), st16(ch + 0x19E, 0);
                    }
                } else if (t.held) {
                    --t.held;
                }
            } else {
                t.held = 0;
            }
            t.pass = g_pass, t.x = g_bodies[i].x + px, t.z = g_bodies[i].z + pz;
        }
        if (px * px + pz * pz < 1.0e-6f) continue;
        add_to(g_bodies[i].ch, as_bits(px), as_bits(pz));
        ++s.pushes;
    }
}

}  // namespace

// Whether this man has just run up against somebody who stands (within the last few frames).
bool bumped(std::uint32_t man) {
    const std::uint32_t pool = ld32(kPool), at = (man - pool) / kRecord;
    return man >= pool && at < settings::kMaxPool && g_trail[at].bumped + 10 > g_pass;
}

bool on_break(Cpu &c, std::uint32_t pc) {
    if (pc != kBreak) return false;
    const Mode m = mode();
    static const bool log = std::getenv("PS2_DW3_PUSH_LOG") != nullptr;
    if (&c != &g_cpu) return true;  // v0 stays 0: the game's own pass
    if (m == Mode::game && !log) return true;
    static const Layout layout = read_layout();
    if (!layout.ok) {
        static bool told = false;
        if (!told) std::fprintf(stderr, "[push] the game's pass is not as expected: it runs as it is\n");
        told = true;
        return true;
    }
    const std::uint32_t base = c.r[4].w[0];
    if (!good(base) || !good(base + layout.slots * kSlotSize)) return true;

    static Stats s;
    const auto started = std::chrono::steady_clock::now();
    g_guest.start(c);
    if (m == Mode::game) {
        g_guest.call(kGamePass, base);
        // What the game's pass leaves in the floating-point and VU0 registers.
        std::memcpy(c.f, g_guest.w.f, sizeof c.f);
        c.facc = g_guest.w.facc;
        c.fcr31 = g_guest.w.fcr31;
        c.vu0 = g_guest.w.vu0;
    } else {
        if (!gather(layout, base)) return true;
        if (m == Mode::same) {
            pass_same(layout, g_guest, c, s);
        } else {
            const fp::HostFloat host;
            if (m == Mode::room && ld32(kEngageWord) != 0) pass_room(layout, g_guest, c, s);
            else pass_crowd(layout, g_guest, c, s, m == Mode::off);
        }
        s.bodies += g_bodies.size();
    }
    if (g_guest.failed) halt("the body push left the translated code");
    c.budget -= static_cast<std::int32_t>(std::min<std::int64_t>(g_guest.spent, 0x20000000));
    set32(c.r[2], 1);

    if (log) {
        s.micro += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count());
        s.guest_cycles += static_cast<std::uint64_t>(g_guest.spent);
        if (++s.passes == 600) {
            const double n = static_cast<double>(s.passes);
            std::fprintf(stderr, "[push] per pass: %.0f us, %.1f bodies, %.1f moving, %.1f looks, %.1f pushes, %.0f guest cycles\n", s.micro / n, s.bodies / n,
                         s.movers / n, s.tests / n, s.pushes / n, s.guest_cycles / n);
            s = Stats{};
        }
    }
    return true;
}

}  // namespace ps2::crowd
