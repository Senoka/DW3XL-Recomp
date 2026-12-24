// DW3 XL: where the battle's picture ends and the HUD begins (dw3xl/patch_elf.py EFFECTS_*).
//
// For each view 0x1473B0 puts together what is drawn: the map, the people, their shadows, sparks and
// smoke, and then the names, bars and maps of the HUD. A BREAK between the two lets the runtime add a
// marker to the packet for the GS: writes to a register the GS does not have (0x7F), with what the
// effects on the picture need to know (gs/gpu/fx.wgsl): the camera, the light, where the player is.
// The thread that draws finds it in its place among everything else, when the picture is whole and
// the HUD is not there yet. With every effect off nothing is added.
#include "ps2/generated.hpp"
#include "ps2/memory.hpp"
#include "ps2/settings.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace ps2::effects {

namespace {

constexpr std::uint32_t kBreak = 0x0606BC00u, kViewBreak = 0x0606BF00u;
constexpr std::uint32_t kPackets = 0x00461E00u;               // the game's packet structures, one a frame in the making
constexpr std::uint32_t kPacket = 0x07F80000u, kPacketRoom = 0x1000u;  // free memory: a marker for each frame and view
constexpr std::uint32_t kCamera = 0x00369BC0u, kViewStep = 0x40u;      // world to screen, a matrix a view
constexpr std::uint32_t kLights = 0x0032B930u;                // the main light's direction, down the first column of three rows
constexpr std::uint32_t kMainColour = 0x0032B8F0u, kAmbient = 0x0032B920u;  // 128 = full
constexpr std::uint32_t kPlayers = 0x004B03A0u, kPlayerStep = 0x70u;   // +0x24: the player's character

bool wanted() {
    static const bool off = [] { const char *e = std::getenv("PS2_FX"); return e && e[0] == '0'; }();
    if (off) return false;
    if (settings::upscaler()) return true;
    const settings::Effects &e = settings::get().effects;
    return std::any_of(e.begin(), e.end(), [](std::uint8_t v) { return v != 0; });
}

}

bool on_break(Cpu &c, std::uint32_t pc) {
    if (pc != kBreak && pc != kViewBreak) return false;
    if (&c != &g_cpu || !wanted()) return true;
    const bool begins = pc == kViewBreak;
    if (begins && (!settings::upscaler() || c.r[17].w[0] != 1)) return true;  // (two players' views are drawn as ever)
    const std::uint32_t view = c.r[16].w[0] & 3u, half = ld32(0x70003FFCu) & 1u;
    const std::uint32_t packet = kPackets + half * 0x20u;
    std::uint32_t words[32] = {};
    for (std::uint32_t i = 0; i < 16; ++i) words[i] = ld32(kCamera + view * kViewStep + i * 4);
    for (std::uint32_t i = 0; i < 3; ++i) words[16 + i] = ld32(kLights + i * 0x10u);
    words[19] = view;
    const std::uint32_t man = ld32(kPlayers + view * kPlayerStep + 0x24u);
    if (man >= 0x00100000u && man < 0x08000000u) {
        for (std::uint32_t i = 0; i < 3; ++i) words[20 + i] = ld32(man + 0x150u + i * 4);
        words[23] = 1;
    }
    words[24] = static_cast<std::uint32_t>(frame_count());
    for (std::uint32_t i = 0; i < 3; ++i) words[25 + i] = ld32(kMainColour + i * 4), words[28 + i] = ld32(kAmbient + i * 4);

    // The marker: a DIRECT of register writes, 32 bits of it in each (gs.cpp write()).
    constexpr std::uint32_t kWords = 32, kMark = 0x4658u;  // "FX"
    if (begins) std::fill(words, words + 32, 0u), words[24] = static_cast<std::uint32_t>(frame_count()), words[31] = 1;  // (31: begins)
    std::uint32_t at = kPacket + (half * 4 + (begins ? 2 : view)) * kPacketRoom;
    const std::uint32_t start = at;
    const auto qw = [&](std::uint64_t lo, std::uint64_t hi) {
        st64(at, lo);
        st64(at + 8, hi);
        at += 16;
    };
    qw(0, static_cast<std::uint64_t>(0x50000000u | (kWords + 1)) << 32);
    qw(kWords | 0x8000u | 1ull << 60, 0xEu);
    for (std::uint32_t i = 0; i < kWords; ++i) qw(words[i] | static_cast<std::uint64_t>(i) << 32 | static_cast<std::uint64_t>(kMark) << 48, 0x7Fu);

    // Onto the game's packet by reference, as 0x19B1C8 does it: the tag left open is closed first.
    std::uint32_t to = ld32(packet);
    const std::uint32_t open = ld32(packet + 8);
    for (; to & 0xCu; to += 4) st32(to, 0);
    if (open) st32(open, ld32(open) + static_cast<std::uint32_t>((static_cast<std::int32_t>(to - open) >> 4) - 1));
    st32(packet + 8, 0);
    st32(to, 0x30000000u | (at - start) / 16);
    st32(to + 4, start);
    st32(to + 8, 0);
    st32(to + 12, 0);
    st32(packet, to + 16);
    return true;
}

}
