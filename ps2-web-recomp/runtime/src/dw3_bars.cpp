// DW3 XL: the names and life bars over people's heads, and how far a sound carries (dw3xl/patch_elf.py CONTROLS_*).
//
// 0x1D2360 goes through everybody who is drawn. A flag of the player's own (L2) shows and hides names and bars; soldiers
// (body 0xE0 and up) of the player's own army never get a bar. 0x1D2A50 writes a name, 0x1D2810 a bar: three lines high,
// as long as a quarter of the life its owner can have.
//   names_and_life  the flag is always set
//   ally_bars       soldiers of the own army get bars as well
//   bar_style       1: one bar for a squad, with a block below it for each one who is left; it shows the leader's life,
//                   or, when he is gone, that of the next, and floats over the middle of them all
//                   2: everybody's own bar, in a metal frame
#include "ps2/generated.hpp"
#include "ps2/memory.hpp"
#include "ps2/settings.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>

namespace ps2::bars {

namespace {

constexpr std::uint32_t kWhoBreak = 0x001D2560u, kBarBreak = 0x0606BE00u, kNameBreak = 0x0606BE20u, kSoundBreak = 0x0016B308u, kSoundBreak2 = 0x0016B500u;
constexpr std::uint32_t kPool = 0x002D0640u, kRecord = 0x290u;
constexpr std::uint32_t kCamera = 0x00369BC0u, kViewStep = 0x40u;     // world to screen, a matrix a view
constexpr std::uint32_t kList = 0x00461E00u, kAddToList = 0x0019B1C8u;
constexpr std::uint32_t kPackets = 0x07F90000u, kRoom = 0x20000u;     // free memory, a half for each of the two frames in the making
constexpr std::uint32_t kSentinel = 0x0A7FFFE0u;
constexpr std::uint32_t kLife = 0x21C, kMost = 0x220, kKind = 0x232, kPlaceIn = 0x233, kArmy = 0x234, kSquad = 0x238, kBody = 0x241, kAt = 0x150;
constexpr int kBlocks = 25;       // the most in one row
constexpr float kPart = 1500.0f;  // who is further from the others does not pull the bar along

float ldf(std::uint32_t a) { return std::bit_cast<float>(ld32(a)); }

struct Squad {
    std::uint32_t carrier = 0;  // whose life it shows
    int left = 0;
    float x = 0, y = 0, z = 0;  // the middle of them
};
struct Floats {
    float x = 0, y = 0, z = 0, dx = 0, dy = 0, dz = 0;  // the middle a frame ago, and how far the bar still is from it
    int left = 0, most = 0;
    std::uint64_t seen = 0;
};
std::array<Squad, 256> g_squads;
std::array<Floats, 256> g_floats;
std::array<std::uint64_t, 256> g_drawn[2];   // by view: the last frame its bar was drawn in
std::uint64_t g_looked = ~0ull;
std::uint32_t g_used = 0, g_half = ~0u;

// Whether somebody goes by the squad's bar: soldiers and their leaders. A player and the bodyguards keep their own.
bool in_squad(std::uint32_t who) { return ld8(who + kSquad) < 0x48u && ld8(who + kKind) > 1u; }

void look() {
    const std::uint64_t now = frame_count();
    if (g_looked == now) return;
    if (now < g_looked || now - g_looked > 120) g_floats = {}, g_drawn[0].fill(0), g_drawn[1].fill(0);
    g_looked = now;
    g_squads = {};
    const std::uint32_t pool = ld32(kPool), many = settings::pool_capacity();
    if (pool < 0x00100000u || pool >= 0x08000000u) return;
    const auto each = [&](auto &&f) {
        for (std::uint32_t i = 0; i < many; ++i)
            if (const std::uint32_t who = pool + i * kRecord; in_squad(who) && static_cast<std::int16_t>(ld16(who + kLife)) > 0) f(who, g_squads[ld8(who + kSquad)]);
    };
    each([](std::uint32_t who, Squad &s) {
        if (!s.carrier || ld8(who + kPlaceIn) < ld8(s.carrier + kPlaceIn)) s.carrier = who;
        ++s.left;
        s.x += ldf(who + kAt), s.y += ldf(who + kAt + 4), s.z += ldf(who + kAt + 8);
    });
    std::array<std::array<float, 4>, 256> near{};
    for (Squad &s : g_squads)
        if (s.left) s.x /= static_cast<float>(s.left), s.y /= static_cast<float>(s.left), s.z /= static_cast<float>(s.left);
    each([&](std::uint32_t who, Squad &s) {
        const float x = ldf(who + kAt), z = ldf(who + kAt + 8);
        if (std::hypot(x - s.x, z - s.z) > kPart) return;
        auto &n = near[ld8(who + kSquad)];
        n[0] += x, n[1] += ldf(who + kAt + 4), n[2] += z, n[3] += 1;
    });
    for (std::size_t i = 0; i < g_squads.size(); ++i) {
        Squad &s = g_squads[i];
        if (!s.left) continue;
        if (near[i][3] > 0) s.x = near[i][0] / near[i][3], s.y = near[i][1] / near[i][3], s.z = near[i][2] / near[i][3];
        // It goes with them exactly; only a jump (somebody fell or joined) is kept as a distance, which melts away.
        Floats &f = g_floats[i];
        const float jump = std::hypot(s.x - f.x, s.z - f.z);
        if (f.seen + 30 < now || jump > 2500.0f) f = {}, f.x = s.x, f.y = s.y, f.z = s.z;
        else if (s.left != f.left || jump > 25.0f) f.dx += f.x - s.x, f.dy += f.y - s.y, f.dz += f.z - s.z;
        f.x = s.x, f.y = s.y, f.z = s.z, f.dx *= 0.95f, f.dy *= 0.95f, f.dz *= 0.95f;
        f.left = s.left, f.most = std::max(f.most, s.left), f.seen = now;
    }
}

struct Packet {
    std::uint32_t start, at;
    std::int32_t x, y;      // sixteenths of a dot, of a half line
    std::uint32_t z, alpha;
    void qw(std::uint64_t lo, std::uint64_t hi) { st64(at, lo), st64(at + 8, hi), at += 16; }
    void reg(std::uint32_t number, std::uint64_t value) { qw(value, number); }
    // A field from (x0, y0) to (x1, y1): sixteenths of a dot across, lines down.
    void field(int x0, int y0, int x1, int y1, std::uint32_t rgb) {
        if (x1 <= x0 || y1 <= y0) return;
        reg(0x00, 0x44), reg(0x01, rgb | static_cast<std::uint64_t>(alpha) << 24 | 0x3F800000ull << 32);
        for (int k = 0; k < 4; ++k)
            reg(0x05, static_cast<std::uint64_t>(z) << 32 | static_cast<std::uint64_t>(static_cast<std::uint32_t>(y + (k & 2 ? y1 : y0) * 8) & 0xFFFFu) << 16 | (static_cast<std::uint32_t>(x + (k & 1 ? x1 : x0)) & 0xFFFFu));
    }
};
std::uint32_t shade(std::uint32_t rgb, int percent) {
    std::uint32_t out = 0;
    for (int k = 0; k < 3; ++k) out |= static_cast<std::uint32_t>(std::min<int>(static_cast<int>(rgb >> k * 8 & 0xFFu) * percent / 100, 255)) << k * 8;
    return out;
}

void add_to_list(const Cpu &c, const Packet &p) {
    static Cpu w;
    w = c;
    w.budget = 0x40000000;
    set32(w.r[4], kList + (ld32(0x70003FFCu) & 1u) * 0x20u), set32(w.r[5], p.start), set32(w.r[6], (p.at - p.start) / 16);
    set32(w.r[7], 0), set32(w.r[8], 0), set32(w.r[9], 0);
    set32(w.r[29], (c.r[29].w[0] - 0x100u) & ~15u), set32(w.r[31], kSentinel);
    w.pc = kAddToList;
    while (w.pc != kSentinel) {
        if (w.pc & kUnwind) return halt("a life bar left the translated code");
        dispatch(w, 0, 0);
    }
}

// (0x1D2360's stack.) a1 = how clear, a3 = whose, t0 = the point over the head (x, y, z). Whether it is dealt with.
bool bar(const Cpu &c, int style) {
    const std::uint32_t who = c.r[7].w[0], point = c.r[8].w[0], view = ld32(c.r[29].w[0] + 0xB0u) & 1u;   // (the caller keeps it there)
    std::uint32_t man = who;
    int blocks = 0, left = 0;
    Packet p{0, 0, static_cast<std::int32_t>(ld32(point)), static_cast<std::int32_t>(ld32(point + 4)), ld32(point + 8), std::min(c.r[5].w[0], 0x80u)};
    int wide = 0;
    if (style == 1 && in_squad(who)) {
        look();
        const std::uint32_t n = ld8(who + kSquad);
        const Squad &s = g_squads[n];
        if (!s.carrier) return false;
        if (g_drawn[view][n] == frame_count()) return true;   // (another of them has brought it up already)
        const Floats &f = g_floats[n];
        // Where the middle of the squad is on the screen, as high over it as the game has the bar over the one who asks.
        const std::uint32_t m = kCamera + view * kViewStep;
        const auto seen = [&](float x, float y, float z, float (&to)[4]) {
            for (std::uint32_t k = 0; k < 4; ++k) to[k] = ldf(m + k * 4) * x + ldf(m + 16 + k * 4) * y + ldf(m + 32 + k * 4) * z + ldf(m + 48 + k * 4);
        };
        float to[4];
        seen(f.x + f.dx, f.y + f.dy - 108.0f, f.z + f.dz, to);
        static const bool tell = std::getenv("PS2_BARS_LOG") != nullptr;   // (test aid)
        if (tell && frame_count() % 20 == 0) std::fprintf(stderr, "[bars] squad %u left %d most %d at %.0f %.0f %.0f: %.1f %.1f w %.1f, the game's %d %d\n", n, s.left, f.most, f.x, f.y, f.z, to[0] / to[3] * 16, to[1] / to[3] * 16, to[3], p.x, p.y);
        g_drawn[view][n] = frame_count();
        // Their middle may be behind the camera or beside the picture: then it hangs over the one who asks, or at the edge.
        float x = static_cast<float>(p.x), y = static_cast<float>(p.y);
        if (to[3] > 200.0f) x = std::clamp(to[0] / to[3] * 16.0f, 27648.0f + 700.0f, 37888.0f - 700.0f), y = to[1] / to[3] * 16.0f;
        if (!(y > 0.0f && y < 65000.0f)) return true;
        man = s.carrier, blocks = std::clamp(f.most, 1, kBlocks), left = std::clamp(s.left, 1, blocks);
        wide = 72 * 16;
        p.x = static_cast<std::int32_t>(x) - wide / 2, p.y = static_cast<std::int32_t>(y);
    }
    const int life = std::max<int>(static_cast<std::int16_t>(ld16(man + kLife)), 0), full = std::max<int>(static_cast<std::int16_t>(ld16(man + kMost)), 1);
    if (!wide) wide = std::clamp(full * 4, 12 * 16, 120 * 16), p.x -= 2 * 16;
    const std::uint32_t half = ld32(0x70003FFCu) & 1u;
    if (half != g_half) g_half = half, g_used = 0;
    const std::uint32_t takes = 16u * (90u + 6u * static_cast<std::uint32_t>(blocks));
    if (g_used + takes > kRoom) return true;
    p.start = p.at = kPackets + half * kRoom + g_used;
    p.at += 32;
    // The frame is light metal, five lines high; the life lies in it, brighter above and darker below.
    const std::uint32_t rgb = ld8(man + kArmy) == 0 ? 0xD88A34u : 0x2A18C0u, light = 0xD7FCFF, metal = 0xA0C5C9, low = 0x6C8888, dark = 0x181410;
    const int end = wide + 4 * 16, room = wide, share = std::clamp(life * room / full, life ? 16 : 0, room), y = 2;
    p.field(16, y, end - 16, y + 1, light), p.field(0, y + 1, end, y + 4, metal), p.field(16, y + 4, end - 16, y + 5, low);
    p.field(32 + share, y + 1, 32 + room, y + 4, dark);
    p.field(32, y + 1, 32 + share, y + 2, shade(rgb, 140)), p.field(32, y + 2, 32 + share, y + 3, rgb), p.field(32, y + 3, 32 + share, y + 4, shade(rgb, 72));
    if (blocks) {
        const int x0 = 48, x1 = end - 48, y0 = y + 5, gap = blocks > 12 ? 10 : 16;
        p.field(x0, y0, x1, y0 + 4, dark);
        const int from = x0 + 16, all = x1 - x0 - 32;
        for (int k = 0; k < blocks; ++k) p.field(from + all * k / blocks, y0 + 1, from + all * (k + 1) / blocks - gap, y0 + 3, k < left ? shade(rgb, 150) : 0x3C342Cu);
    }
    const std::uint32_t registers = (p.at - p.start) / 16 - 2;
    st64(p.start, 0x11000000u);
    st64(p.start + 8, static_cast<std::uint64_t>(0x50000000u | (registers + 1)) << 32);
    st64(p.start + 16, registers | 0x8000u | 1ull << 60);
    st64(p.start + 24, 0xEu);
    g_used += (p.at - p.start + 0x3Fu) & ~0x3Fu;
    add_to_list(c, p);
    return true;
}

}

// Every frame, before the pictures are put together (dw3_controls.cpp).
void always_shown() {
    if (!settings::get().options[settings::kOptNames]) return;
    for (std::uint32_t p = 0; p < 2; ++p) st32(0x00495F40u + p * 0x14810u, 1u);
}

bool on_break(Cpu &c, std::uint32_t pc) {
    if (pc == kSoundBreak || pc == kSoundBreak2) {   // f21: how far away
        if (const int reach = settings::get().options[settings::kOptReach]) {
            float far = std::bit_cast<float>(c.f[21]) / static_cast<float>(reach + 1);
            c.f[21] = std::bit_cast<std::uint32_t>(far);
        }
        return true;
    }
    if (pc == kWhoBreak) {   // a1 = the body: v1 = 1: a bar, whichever army
        set32(c.r[3], static_cast<std::int32_t>(c.r[5].w[0]) < 0xE0 || settings::get().options[settings::kOptAllyBars] ? 1u : 0u);
        return true;
    }
    if (pc == kBarBreak) {
        const int style = settings::get().options[settings::kOptBars];
        set32(c.r[3], style && &c == &g_cpu && bar(c, style) ? 1u : 0u);
        return true;
    }
    if (pc != kNameBreak) return false;
    set32(c.r[2], 0);
    return true;
}

}
