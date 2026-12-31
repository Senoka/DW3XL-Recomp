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
#include "ps2/tween.hpp"

#ifdef PS2_GPU
#include "gs/gpu/gpu.hpp"
#endif

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

namespace ps2::effects {

namespace {

constexpr std::uint32_t kBreak = 0x0606BC00u, kViewBreak = 0x0606BF00u;
constexpr std::uint32_t kPackets = 0x00461E00u;               // the game's packet structures, one a frame in the making
constexpr std::uint32_t kPacket = 0x07F80000u, kPacketRoom = 0x1000u;  // free memory: a marker for each frame and view
constexpr std::uint32_t kCamera = 0x00369BC0u, kViewStep = 0x40u;      // world to screen, a matrix a view
constexpr std::uint32_t kLights = 0x0032B930u;                // the main light's direction, down the first column of three rows
constexpr std::uint32_t kMainColour = 0x0032B8F0u, kAmbient = 0x0032B920u;  // 128 = full
constexpr std::uint32_t kPlayers = 0x004B03A0u, kPlayerStep = 0x70u;   // +0x24: the player's character

constexpr std::uint32_t kGp = 0x002D8170u;
constexpr std::uint32_t kRainCue = 0x001FC120u, kSnowCue = 0x00171EBCu, kSnowStep = 0x001FB070u, kFireCue = 0x001F907Cu;  // a snow's own routine (+0x1998)
// WEATHER (0x1F81E0, 0x1F9A50): each of the 26 kinds is 0x60 bytes: +0 how many showers of rain, +1 of snow, +0xC and
// +0x10 the fog, +0x50 its colour, +0x58 what else there is. A view has the number of its kind, and the showers there are now.
constexpr std::uint32_t kKinds = 0x0028C550u, kKind = kGp - 0x7D88u, kRainNow = kGp - 0x7DC0u, kSnowNow = kGp - 0x7DB0u, kSetKind = 0x001F9A50u;

bool own_weather() {
    static const bool off = [] { const char *e = std::getenv("PS2_FX"); return e && e[0] == '0'; }();
    return !off && settings::get().effects[settings::kFxWeather] != 0
#ifdef PS2_GPU
           && gs::gpu::effects_possible();
#else
           && false;
#endif
}

// One of the game's own routines, on registers of its own.
void call_game(const Cpu &c, std::uint32_t routine, std::initializer_list<std::uint32_t> args) {
    constexpr std::uint32_t kSentinel = 0x0A7FFFE0u;
    static Cpu w;
    w = c;
    w.budget = 0x40000000;
    std::size_t r = 4;
    for (const std::uint32_t a : args) set32(w.r[r++], a);
    set32(w.r[29], (c.r[29].w[0] - 0x200u) & ~15u);
    set32(w.r[31], kSentinel);
    w.pc = routine;
    while (w.pc != kSentinel && !(w.pc & kUnwind)) dispatch(w, 0, 0);
    if (w.pc & kUnwind) std::fprintf(stderr, "[fx] the routine at %08X did not come back\n", routine);
}

// WEATHER TYPE: another kind in the place of the battlefield's own, which is kept for when it is wanted again. The
// game changes its weather during some battles, and by the place on some fields: what it sets then is its own again.
// Nothing but the look and the sound goes by the kind.
void force_weather(const Cpu &c, std::uint32_t view) {
    static const char *test = std::getenv("PS2_DW3_WEATHER");
    static std::uint32_t own[2] = {}, forced[2] = {~0u, ~0u};
    const int want = test ? std::atoi(test) : settings::kWeatherKinds[settings::get().effects[settings::kFxWeatherKind]];
    const std::uint32_t now = ld32(kKind + view * 4);
    if (want < 0) {
        if (forced[view] != ~0u && now == forced[view]) call_game(c, kSetKind, {view, own[view]});
        forced[view] = ~0u;
        return;
    }
    if (now == static_cast<std::uint32_t>(want) && forced[view] == now) return;
    if (now != forced[view]) own[view] = now;
    forced[view] = static_cast<std::uint32_t>(want);
    if (now != forced[view]) call_game(c, kSetKind, {view, forced[view]});
}

bool wanted() {
    static const bool off = [] { const char *e = std::getenv("PS2_FX"); return e && e[0] == '0'; }();
    if (off) return false;
    if (settings::upscaler()) return true;
    const settings::Effects &e = settings::get().effects;
    for (int i = 0; i < settings::kEffects; ++i)
        if (e[static_cast<std::size_t>(i)] && i != settings::kFxWeatherKind) return true;  // (which weather there is needs no work on the picture)
    return false;
}

}

bool on_break(Cpu &c, std::uint32_t pc) {
    if (pc == kRainCue || pc == kSnowCue) {  // (v1 is not a0: it is left out)
        const bool falls = pc == kRainCue || ld32(c.r[17].w[0] + 0x1998u) == kSnowStep;
        set32(c.r[3], falls && own_weather() ? 0xFFu : ld32(kGp - 0x79C0u));
        return true;
    }
    if (pc == kFireCue) {
        // The game's firelight jumps every frame, on a console's screen a flicker, here a strobe on everybody.
        // With better weather it wavers as a fire does. (0 to 1 down: the light's direction, not yet of length 1)
        const float t = static_cast<float>(frame_count() % 216000u) / 60.0f;
        const float own = std::bit_cast<float>(c.f[0]);
        const float slow = -0.62f + 0.035f * std::sin(t * 2.3f) + 0.02f * std::sin(t * 5.1f + 1.0f) + 0.01f * std::sin(t * 9.7f + 2.0f);
        st32(c.r[16].w[0] + 0x24u, std::bit_cast<std::uint32_t>(own_weather() ? slow : own));
        return true;
    }
    if (pc != kBreak && pc != kViewBreak) return false;
    if (pc == kViewBreak && &c == &g_cpu && !settings::get().options[settings::kOptMusouPause]) {
        constexpr std::uint32_t kComing = kGp - 0x7A74u, kScenes = 0x00282CC0u + 0xB0u, kBack = 0x00190690u;  // the flags of the next frame; the scenes round the two players; the camera as it was
        const std::uint32_t coming = ld32(kComing);
        if (coming & 0x7800u) {
            st32(kComing, coming & ~0x7800u);
            for (std::uint32_t p = 0; p < 2; ++p)
                if ((coming & 0x800u << p) && ld32(kScenes + p * 0xF0u)) call_game(c, kBack, {p});
        }
    }
    if (&c == &g_cpu && pc == kBreak) force_weather(c, c.r[16].w[0] & 1u);
    const bool tweens = tween::marks() || (pc == kViewBreak && settings::widescreen());   // (pages and views: gs/gpu/page_wide.inl)
    if (&c != &g_cpu || (!tweens && !wanted())) return true;
    const bool begins = pc == kViewBreak, two = c.r[17].w[0] != 1;
    if (begins && !tweens && (!settings::upscaler() || two)) return true;  // (two players' views are drawn as ever)
    const std::uint32_t view = c.r[16].w[0] & 3u, half = ld32(0x70003FFCu) & 1u;
    const std::uint32_t packet = kPackets + half * 0x20u;
    std::uint32_t words[32] = {};
    for (std::uint32_t i = 0; i < 16; ++i) words[i] = ld32(kCamera + view * kViewStep + i * 4);
    for (std::uint32_t i = 0; i < 3; ++i) words[16 + i] = ld32(kLights + i * 0x10u);
    // The view, and its weather: rain, snow, the kind and what else it has.
    const std::uint32_t kind = std::min(ld32(kKind + view % 2 * 4), 25u);
    words[19] = view | std::min(ld32(kRainNow + view % 2 * 4), 31u) << 2 | std::min(ld32(kSnowNow + view % 2 * 4), 31u) << 7 | kind << 12 | (ld32(kKinds + kind * 0x60u + 0x58u) & 0xFFFu) << 17;
    const std::uint32_t man = ld32(kPlayers + view * kPlayerStep + 0x24u);
    if (man >= 0x00100000u && man < 0x08000000u) {
        for (std::uint32_t i = 0; i < 3; ++i) words[20 + i] = ld32(man + 0x150u + i * 4);
        words[23] = 1;
    }
    words[24] = static_cast<std::uint32_t>(frame_count());
    for (std::uint32_t i = 0; i < 3; ++i) words[25 + i] = ld32(kMainColour + i * 4), words[28 + i] = ld32(kAmbient + i * 4);

    // The marker: a DIRECT of register writes, 32 bits of it in each (gs.cpp write()).
    constexpr std::uint32_t kWords = 32, kMark = 0x4658u;  // "FX"
    if (begins) words[31] = 1, words[30] = (two ? 1u : 0u) | (ld32(0x00282F58u) != 0x3F800000u ? 2u : 0u);  // (31: begins)
    std::uint32_t at = kPacket + (half * 4 + (begins ? 2 + view % 2 : view)) * kPacketRoom;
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
