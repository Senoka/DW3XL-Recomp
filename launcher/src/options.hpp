#pragma once

#include "ps2/settings_lists.hpp"
#include "setup.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

// The window's Options page: the settings a player is most likely to want before the first battle.
// All of them, and the rest, are in the game too (F10, and Options > GRAPHICS).
namespace options {

struct Choice {
    std::string label;
    setup::Values values;
};
struct Row {
    std::string label, help;
    std::vector<Choice> choices;
};

inline bool same(const std::string &a, const std::string &b) {
    char *ea = nullptr, *eb = nullptr;
    const double x = std::strtod(a.c_str(), &ea), y = std::strtod(b.c_str(), &eb);
    return ea != a.c_str() && eb != b.c_str() ? std::abs(x - y) < 0.01 : a == b;
}
// The choice the settings are at now; -1: none of them (changed by hand, or in the game).
inline int current(const Row &row, const setup::Values &now) {
    for (std::size_t i = 0; i < row.choices.size(); ++i) {
        bool all = true;
        for (const auto &[key, value] : row.choices[i].values) {
            const auto it = now.find(key);
            all = all && it != now.end() && same(it->second, value);
        }
        if (all) return static_cast<int>(i);
    }
    return -1;
}

inline setup::Values with_effects(setup::Values v, int preset) {
    for (int i = 0; i < ps2::settings::kEffects; ++i)
        if (i != ps2::settings::kFxUpscaling && i != ps2::settings::kFxDlss) v[ps2::settings::kEffectRows[i].key] = std::to_string(ps2::settings::kPresets[preset][i]);
    return v;
}

// `defaults`: the package's settings.default.ini, which is the Balanced preset.
inline std::vector<Row> rows(const setup::Values &defaults) {
    std::vector<Row> all;
    setup::Values balanced;
    for (const char *key : {"scale", "unit_limit", "view_distance", "soldier_distance", "squad_size", "ee_rate", "battle_size", "soldier_fighters", "widescreen", "fsr", "soldier_models", "fov", "battle_sounds"})
        if (const auto it = defaults.find(key); it != defaults.end()) balanced[key] = it->second;
    all.push_back({"Preset", "Sets everything below at once. Balanced suits most PCs.", {
        {"Original", with_effects({{"scale", "1"}, {"unit_limit", "22"}, {"view_distance", "1"}, {"soldier_distance", "1"}, {"squad_size", "1"}, {"ee_rate", "100"}, {"battle_size", "128"}, {"soldier_fighters", "5"}, {"widescreen", "0"}, {"fsr", "0"}, {"soldier_models", "0"}, {"fov", "41.5"}, {"battle_sounds", "0"}}, 0)},
        {"Balanced", with_effects(balanced, 0)},
        {"Big battles", with_effects({{"scale", "3"}, {"unit_limit", "0"}, {"view_distance", "3"}, {"soldier_distance", "0"}, {"squad_size", "3"}, {"ee_rate", "600"}, {"battle_size", "600"}, {"soldier_fighters", "10"}, {"widescreen", "1"}, {"fsr", "1"}, {"soldier_models", "2"}, {"fov", "55"}, {"battle_sounds", "1"}}, 2)},
        {"Everything", with_effects({{"scale", "5"}, {"unit_limit", "1000"}, {"view_distance", "5"}, {"soldier_distance", "0"}, {"squad_size", "3"}, {"ee_rate", "600"}, {"battle_size", "1000"}, {"soldier_fighters", "0"}, {"widescreen", "1"}, {"fsr", "1"}, {"soldier_models", "0"}, {"fov", "55"}, {"battle_sounds", "1"}}, 4)},
    }});
    const auto list = [&](const char *key, const char *label, const char *help, std::initializer_list<std::pair<const char *, const char *>> choices) {
        Row row{label, help, {}};
        for (const auto &[value, name] : choices) row.choices.push_back({name, {{key, value}}});
        all.push_back(row);
    };
    list("earn_characters", "Earn characters", "On: begin with the nine of Dynasty Warriors 3 and earn the others in its Musou Mode.",
         {{"0", "Off, everybody"}, {"1", "On"}});
    std::rotate(all.begin(), all.end() - 1, all.end());   // (above the preset, which does not set it)
    list("scale", "Resolution", "How sharp the picture is. Lower it first if the game runs slowly.",
         {{"1", "640 x 224"}, {"2", "1280 x 448"}, {"3", "1920 x 672"}, {"4", "2560 x 896"}, {"5", "3200 x 1120"}, {"6", "3840 x 1344"}});
    all.push_back({"Screen", "F11 switches while you play.", {{"Window", {{"full_screen", "0"}}}, {"Full screen", {{"full_screen", "1"}}}, {"Exclusive", {{"full_screen", "2"}}}}});
    list("widescreen", "Picture shape", "16:9 shows more at the sides.", {{"1", "16:9"}, {"0", "4:3, original"}});
    Row effects{"Effects", "Shadows, light, glow and haze. High and Ultra need a fast graphics card.", {}};
    for (int i = 0; i < static_cast<int>(ps2::settings::kPresetNames.size()); ++i) effects.choices.push_back({i ? ps2::settings::kPresetNames[i] : "Off, original", with_effects({}, i)});
    all.push_back(effects);
    list("view_distance", "View distance", "How far you can see.", {{"1", "Original"}, {"1.5", "1.5x"}, {"2", "2x"}, {"3", "3x"}, {"4", "4x"}, {"5", "5x"}});
    list("squad_size", "Squad size", "Soldiers in each squad. Bigger squads need a faster PC.",
         {{"1", "Normal (5)"}, {"2", "Large (10)"}, {"3", "Huge (25)"}});
    list("battle_size", "People in battle", "Everyone on the field at once, both armies together.",
         {{"128", "128, original"}, {"240", "240"}, {"360", "360"}, {"480", "480"}, {"600", "600"}, {"800", "800"}, {"1000", "1000"}});
    list("unit_limit", "People on screen", "Automatic shows as many as your PC can draw at 60 frames a second.",
         {{"0", "Automatic"}, {"22", "22, original"}, {"64", "64"}, {"128", "128"}, {"192", "192"}, {"300", "300"}, {"600", "600"}, {"1000", "1000"}});
    list("ee_rate", "Game CPU speed", "Raise it when big battles play in slow motion.", {{"100", "Original"}, {"200", "2x"}, {"300", "3x"}, {"400", "4x"}, {"500", "5x"}, {"600", "As fast as it goes"}});
    return all;
}

}
