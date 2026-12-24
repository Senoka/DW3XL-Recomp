// Loops of the game that ask something of everybody, one by one, where nearly everybody is much too far
// away. They were made for two dozen people; with 700 they took a tenth of the game's thread. At the top
// of each round the runtime moves the loop's own counter past those for whom the answer is certainly "no",
// with room to spare, and the game's code asks the rest as ever: what comes of it is the same.
// (patch_elf.py SKIP_*; PS2_DW3_SKIPS=0: off; PS2_DW3_SKIPS_LOG=1: counts.)
//
//   0x1E8A20  whom an arrow, a wave or a trap reaches: 50 of those against 1,020 places of the drawing list
//   0x18A140  whether a squadmate is in a soldier's way: he and everyone of his squad
#include "ps2/generated.hpp"
#include "ps2/memory.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace ps2::skips {

namespace {
constexpr std::uint32_t kReachBreak = 0x0606BFA0u, kWayBreak = 0x0606BFC0u;

float fl(std::uint32_t a) { return std::bit_cast<float>(ld32(a)); }
bool good(std::uint32_t p) { return p >= 0x00100000u && p < 0x08000000u && !(p & 3u); }

// s1 = the table's entry (0x70 bytes each), s5 = its number, s2 = the thing (0x60 bytes): place +0x20,
// reach +0x50, or with 0x20000 in its kind's flags +0x54 (a halfword) times +0x48, measured flat.
// The game: distance - 50 < reach.
std::uint32_t reach(Cpu &c) {
    std::uint32_t entry = c.r[17].w[0], number = c.r[21].w[0];
    const std::uint32_t thing = c.r[18].w[0];
    constexpr std::uint32_t kLast = 0x3FAu;
    if (!good(entry) || !good(thing) || number > kLast) return 0;
    const std::uint32_t kind = ld32(thing + 0x44);
    if (!good(kind)) return 0;
    const float far = ld32(kind + 4) & 0x20000u ? static_cast<float>(static_cast<std::int16_t>(ld16(thing + 0x54))) * fl(thing + 0x48) : fl(thing + 0x50);
    const float x = fl(thing + 0x20), z = fl(thing + 0x28);
    if (!std::isfinite(far) || !std::isfinite(x) || !std::isfinite(z) || std::fabs(far) > 1.0e6f) return 0;
    const float most = std::max(far + 50.0f, 0.0f) * 1.001f + 1.0f, most2 = most * most;
    const std::uint32_t from = number;
    for (; number < kLast; ++number, entry += 0x70) {
        const std::uint32_t model = ld32(entry + 0xC);
        if (!model) continue;
        if (!good(model)) break;
        const std::uint8_t used = ld8(model + 0x1A2);
        const std::uint32_t slot = used & 1u ? ld32(model + 0x1B0) : used & 2u ? ld32(model + 0x1B4) : 0u;
        if (!good(slot)) break;
        if (!ld8(slot + 0x28)) continue;
        const std::uint32_t body = ld32(slot + 0x20);
        if (!good(body)) break;
        const float dx = fl(body + 0x150) - x, dz = fl(body + 0x158) - z;
        if (!(dx * dx + dz * dz > most2)) break;   // (near, or not a number: the game's to say)
    }
    set32(c.r[17], entry);
    set32(c.r[21], number);
    return number - from;
}

// s0 = the place in the squad, s3 = that times 4, s4 = the squad's list, s5 = the man. The game: whoever is
// within f20 of where he faces (10 or 20 degrees), or within 70 and closer than 12.3 (150 squared).
std::uint32_t way(Cpu &c) {
    std::uint32_t place = c.r[16].w[0];
    const std::uint32_t list = c.r[20].w[0], man = c.r[21].w[0];
    constexpr std::uint32_t kLast = 99u;
    if (!good(list) || !good(man) || place > kLast) return 0;
    const float x = fl(man + 0x150), z = fl(man + 0x158), faces = fl(man + 0x44), wide = std::bit_cast<float>(c.f[20]);
    if (!std::isfinite(x) || !std::isfinite(z) || !(std::fabs(faces) < 3.2f) || !(wide > 0.0f && wide < 1.0f)) return 0;
    const float s = std::sin(faces), k = std::cos(faces), least = std::cos(wide + 0.01f);
    const std::uint32_t own = ld8(man + 0x233), from = place;
    for (; place < kLast; ++place) {
        if (place == own) continue;
        const std::uint32_t mate = ld32(list + place * 4);
        if (!mate) continue;
        if (!good(mate)) break;
        if (ld8(mate + 0x23A)) continue;
        const float dx = fl(mate + 0x150) - x, dz = fl(mate + 0x158) - z, d2 = dx * dx + dz * dz, along = dx * s + dz * k;
        if (!(d2 > 200.0f)) break;
        if (along > 0.0f && !(along * along < least * least * d2)) break;
        if (!std::isfinite(along)) break;
    }
    set32(c.r[16], place);
    set32(c.r[19], place * 4);
    return place - from;
}
}

bool on_break(Cpu &c, std::uint32_t pc) {
    if (pc != kReachBreak && pc != kWayBreak) return false;
    static const bool off = std::getenv("PS2_DW3_SKIPS") && std::atoi(std::getenv("PS2_DW3_SKIPS")) == 0;
    if (off) return true;
    const std::uint32_t n = pc == kReachBreak ? reach(c) : way(c);
    static const bool log = std::getenv("PS2_DW3_SKIPS_LOG") != nullptr;
    if (log) {
        static std::uint64_t asked[2], skipped[2], calls = 0;
        const int which = pc == kWayBreak;
        ++asked[which], skipped[which] += n;
        if (++calls % 1000000 == 0)
            for (int i = 0; i < 2; ++i) std::fprintf(stderr, "[skips] %s: %llu asked by the game, %llu passed over\n", i ? "in the way" : "reached", static_cast<unsigned long long>(asked[i]), static_cast<unsigned long long>(skipped[i]));
    }
    return true;
}

}
