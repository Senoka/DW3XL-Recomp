#pragma once

#include <array>
#include <cmath>
#include <cstdint>

// The steps each setting goes through, for the F10 page (host/settings_page.cpp) and the GRAPHICS
// page in the game's own Options menu (dw3_menu.cpp).
namespace ps2::settings {

inline constexpr std::array<std::uint32_t, 6> kScales{1, 2, 3, 4, 5, 6};
// 0 = Auto: the runtime moves the cap to hold 60 fps
inline constexpr std::array<std::uint32_t, 17> kUnits{22, 32, 48, 64, 80, 96, 128, 160, 192, 236, 300, 600, 700, 800, 900, 1000, 0};
inline constexpr std::array<float, 9> kViews{1.0f, 1.25f, 1.5f, 1.75f, 2.0f, 2.5f, 3.0f, 4.0f, 5.0f};
// 0 = match the view distance
inline constexpr std::array<float, 10> kSoldiers{1.0f, 1.25f, 1.5f, 1.75f, 2.0f, 2.5f, 3.0f, 4.0f, 5.0f, 0.0f};
// Emulated CPU speed in percent of the PS2's. At 100 the game takes two screen refreshes per frame
// once a fight gets big (slow motion, as on the console); more gives it room to stay at 60.
inline constexpr std::array<std::uint32_t, 10> kCpuSpeeds{100, 150, 200, 250, 300, 350, 400, 450, 500, 600};
// People on the field at once (the soldier pool budget), both armies.
inline constexpr std::array<std::uint32_t, 15> kBattleSizes{128, 192, 240, 280, 320, 360, 400, 440, 480, 600, 672, 700, 800, 900, 1000};
// Battle camera field of view in degrees (the game's own is 41.5).
inline constexpr std::array<float, 8> kFovs{41.5f, 45.0f, 50.0f, 55.0f, 60.0f, 64.0f, 70.0f, 75.0f};
// How far the battle camera is raised (0 = the game's), and how fast the right stick turns it.
inline constexpr std::array<std::uint32_t, 6> kCameraAngles{0, 1, 2, 3, 4, 5};
inline constexpr std::array<std::uint32_t, 10> kCameraSpeeds{1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
// How many soldiers may go for one enemy soldier at once (5 = the game's; 0 = no limit).
inline constexpr std::array<std::uint32_t, 6> kFighters{5, 8, 10, 15, 20, 0};

// The effects put on the battle's picture before the HUD is drawn (gs/gpu/fx.wgsl): each has steps,
// the first of them the game as it is. `about`: what it does, for the menu.
enum Effect { kFxShadows, kFxSun, kFxLighting, kFxSkin, kFxMetal, kFxShade, kFxBloom, kFxHaze, kFxWeather, kFxWeatherKind, kFxBright, kFxColors, kFxDepthBlur, kFxMotion, kFxEdges, kFxUpscaling, kFxDlss, kFxSharpen, kFxVignette, kFxGrain, kEffects };
struct EffectRow {
    const char *key, *label, *about;
    int count;
    std::array<const char *, 10> names;
};
inline constexpr std::array<EffectRow, kEffects> kEffectRows{{
    {"fx_shadows", "SHADOWS", "The shadows people cast.", 5, {"Original", "Low", "Medium", "High", "Ultra"}},
    {"fx_sun_height", "SUN HEIGHT", "A lower sun casts longer shadows.", 3, {"Original", "Lower", "Low"}},
    {"fx_lighting", "LIGHTING", "Light on people, point by point.", 3, {"Original", "Soft", "Rich"}},
    {"fx_skin", "SKIN", "Soft light in skin, as in real skin.", 3, {"Original", "Soft", "Full"}},
    {"fx_metal", "METAL", "Weapons and armor reflect like metal.", 3, {"Original", "Soft", "Full"}},
    {"fx_shade", "DEPTH SHADE", "Darker where things meet.", 4, {"Off", "Low", "Medium", "High"}},
    {"fx_bloom", "GLOW", "Bright things shine.", 4, {"Off", "Low", "Medium", "High"}},
    {"fx_haze", "HAZE", "Mist that lies over the field.", 3, {"Off", "Light", "Thick"}},
    {"fx_weather", "WEATHER", "Better rain, snow, fog and fire.", 3, {"Original", "Improved", "Full"}},
    {"fx_weather_kind", "WEATHER TYPE", "The weather in every battle.", 10, {"Original", "Clear", "Light rain", "Storm", "Light snow", "Heavy snow", "Fog", "Night", "Night storm", "Fire"}},
    {"fx_brightness", "BRIGHTNESS", "Lifts the dark parts of the picture.", 4, {"Original", "Light", "Medium", "Strong"}},
    {"fx_colors", "COLORS", "The mood of the picture.", 7, {"Original", "Vivid", "Warm", "Cold", "Film", "Ink", "Mono"}},
    {"fx_depth_blur", "FAR BLUR", "The distance out of focus.", 3, {"Off", "Light", "Strong"}},
    {"fx_motion_blur", "MOTION BLUR", "Blur as the camera turns.", 3, {"Off", "Light", "Strong"}},
    {"fx_edges", "ANTI-ALIASING", "Takes the steps off edges.", 3, {"Off", "Simple", "High"}},
    {"fx_upscaling", "UPSCALING", "Draws battles smaller, for slower graphics cards.", 4, {"Off", "Quality", "Balanced", "Speed"}},
    {"fx_dlss", "DLSS", "NVIDIA's way to do the two above. GeForce RTX.", 2, {"Off", "On"}},
    {"fx_sharpen", "SHARPEN", "Brings out fine detail.", 4, {"Off", "Low", "Medium", "High"}},
    {"fx_vignette", "DARK CORNERS", "Darkens the picture's corners.", 3, {"Off", "Light", "Strong"}},
    {"fx_grain", "FILM GRAIN", "A little noise, as on film.", 3, {"Off", "Light", "Strong"}},
}};
using Effects = std::array<std::uint8_t, kEffects>;
// PRESET's steps; a choice that is none of them shows as Custom.
inline constexpr std::array<const char *, 5> kPresetNames{"Off", "Low", "Medium", "High", "Ultra"};
inline constexpr std::array<Effects, 5> kPresets{{
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {1, 1, 1, 1, 1, 0, 1, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 1, 0, 0},
    {2, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 1, 0},
    {3, 1, 2, 2, 2, 2, 2, 1, 1, 0, 1, 1, 1, 0, 2, 0, 0, 2, 1, 0},
    {4, 1, 2, 2, 2, 3, 2, 1, 2, 0, 1, 1, 1, 1, 2, 0, 0, 2, 1, 1},
}};
// Whether anything is done to how people are lit.
inline bool lights_people(const Effects &e) { return e[kFxLighting] || e[kFxSkin] || e[kFxMetal]; }
// The game's own kinds of weather behind WEATHER TYPE's steps (dw3_effects.cpp).
inline constexpr std::array<int, 10> kWeatherKinds{-1, 0, 3, 4, 1, 2, 14, 16, 7, 23};
// Upscaling and DLSS are about speed and the graphics card, not looks, and which weather there is is a choice of its own: presets leave them as they are.
inline bool of_a_preset(int effect) { return effect != kFxUpscaling && effect != kFxDlss && effect != kFxWeatherKind; }
inline Effects preset_on(const Effects &e, int preset) {
    Effects to = kPresets[preset];
    for (int i = 0; i < kEffects; ++i)
        if (!of_a_preset(i)) to[i] = e[i];
    return to;
}
// The one a choice comes closest to.
inline int nearest_preset(const Effects &e) {
    int best = 0, least = 1 << 20;
    for (int i = 0; i < static_cast<int>(kPresets.size()); ++i) {
        int off = 0;
        for (int k = 0; k < kEffects; ++k)
            if (of_a_preset(k)) off += e[k] > kPresets[i][k] ? e[k] - kPresets[i][k] : kPresets[i][k] - e[k];
        if (off < least) least = off, best = i;
    }
    return best;
}
inline int preset_of(const Effects &e) {
    for (int i = 0; i < static_cast<int>(kPresets.size()); ++i)
        if (preset_on(e, i) == e) return i;
    return -1;
}

template <typename A, typename T>
int nearest(const A &values, T v) {
    int best = 0;
    for (int i = 1; i < static_cast<int>(values.size()); ++i)
        if (std::abs(static_cast<double>(values[i]) - v) < std::abs(static_cast<double>(values[best]) - v)) best = i;
    return best;
}

}
