#include "settings_page.hpp"

#include <SDL_scancode.h>

#include "ps2/disc.hpp"
#include "ps2/settings.hpp"
#include "ps2/settings_lists.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace settings_page {

namespace {

constexpr int kW = 640, kH = 448;

struct Rgb {
    std::uint8_t r, g, b;
};

// Colours sampled from the game's own dialog boxes (memory card / voice-line boxes).
constexpr Rgb kText{240, 240, 240}, kDim{150, 150, 165}, kGold{255, 214, 0}, kBorder{168, 26, 38};

// --- the game's font: USA_FONT.TM2, 256x256 4-bit, 16x24 cells, ASCII 0x20-0x7F ---
struct Font {
    bool loaded = false;
    std::vector<std::uint8_t> alpha;  // 256x256, 0-255
    std::array<int, 96> left{}, width{};
};
Font g_font;

bool load_font() {
    if (g_font.loaded) return true;
    const auto entry = ps2::disc::find("USA_FONT.TM2");
    if (!entry) return false;
    std::vector<std::uint8_t> file((entry->size + ps2::disc::kSector - 1) / ps2::disc::kSector * ps2::disc::kSector);
    if (!ps2::disc::read(entry->sector, static_cast<std::uint32_t>(file.size() / ps2::disc::kSector), file.data())) return false;
    if (file.size() < 128 || std::memcmp(file.data(), "TIM2", 4) != 0) return false;
    std::uint32_t image_size;
    std::uint16_t header_size, w, h;
    std::memcpy(&image_size, file.data() + 16 + 8, 4);
    std::memcpy(&header_size, file.data() + 16 + 12, 2);
    std::memcpy(&w, file.data() + 16 + 20, 2);
    std::memcpy(&h, file.data() + 16 + 22, 2);
    if (w != 256 || h != 256 || file[16 + 19] != 4) return false;
    const std::uint8_t *pixels = file.data() + 16 + header_size;
    const std::uint8_t *clut = pixels + image_size;
    std::uint8_t level[16];
    for (int i = 0; i < 16; ++i) level[i] = static_cast<std::uint8_t>(std::min(255, clut[i * 4 + 3] * 2));
    g_font.alpha.resize(256 * 256);
    for (int y = 0; y < 256; ++y)
        for (int x = 0; x < 256; ++x) {
            const std::uint8_t b = pixels[(y * 256 + x) / 2];
            g_font.alpha[y * 256 + x] = level[(x & 1) ? b >> 4 : b & 15];
        }
    for (int c = 0; c < 96; ++c) {
        const int cx = (c % 16) * 16, cy = (c / 16) * 24;
        int lo = 16, hi = -1;
        for (int y = 0; y < 24; ++y)
            for (int x = 0; x < 16; ++x)
                if (g_font.alpha[(cy + y) * 256 + cx + x] > 40) lo = std::min(lo, x), hi = std::max(hi, x);
        g_font.left[c] = hi < 0 ? 0 : lo;
        g_font.width[c] = hi < 0 ? 7 : hi - lo + 1;
    }
    g_font.loaded = true;
    return true;
}

// --- drawing into the 640x448 overlay ---
std::vector<std::uint32_t> g_px(kW * kH);

void blend(int x, int y, Rgb c, int a) {
    if (x < 0 || y < 0 || x >= kW || y >= kH || a <= 0) return;
    std::uint32_t &d = g_px[y * kW + x];
    const int da = static_cast<int>(d >> 24), dr = d & 0xFF, dg = (d >> 8) & 0xFF, db = (d >> 16) & 0xFF;
    const int oa = a + da * (255 - a) / 255;
    if (oa == 0) return;
    const auto mixc = [&](int src, int dst) { return (src * a + dst * da * (255 - a) / 255) / oa; };
    d = static_cast<std::uint32_t>(mixc(c.r, dr)) | static_cast<std::uint32_t>(mixc(c.g, dg)) << 8 | static_cast<std::uint32_t>(mixc(c.b, db)) << 16 |
        static_cast<std::uint32_t>(oa) << 24;
}

void rect(int x0, int y0, int x1, int y1, Rgb c, int a) {
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) blend(x, y, c, a);
}

int text_width(const std::string &s) {
    int w = 0;
    for (const unsigned char ch : s) w += (ch < 0x20 || ch > 0x7F) ? 8 : (ch == ' ' ? 8 : g_font.width[ch - 0x20] + 2);
    return w;
}

void text(int x, int y, const std::string &s, Rgb c) {
    for (const unsigned char ch : s) {
        if (ch <= 0x20 || ch > 0x7F) {
            x += 8;
            continue;
        }
        const int g = ch - 0x20, cx = (g % 16) * 16 + g_font.left[g], cy = (g / 16) * 24;
        for (int yy = 0; yy < 24; ++yy)
            for (int xx = 0; xx < g_font.width[g]; ++xx) blend(x + xx, y + yy, c, g_font.alpha[(cy + yy) * 256 + cx + xx]);
        x += g_font.width[g] + 2;
    }
}

void text_right(int right, int y, const std::string &s, Rgb c) { text(right - text_width(s), y, s, c); }

// --- the page ---
bool g_open = false;
using namespace ps2::settings;  // the steps of each setting (settings_lists.hpp)

constexpr int kOwnRows = 18, kShown = 15;   // (more than fit: the page scrolls)
// The settings by category, as in the game's own GRAPHICS menu (dw3_menu.cpp). Below 0: the name of a category, -1 the first.
constexpr int own(Option o) { return kOwnRows + o; }
const std::vector<int> kLines{
    -1 - kInCamera, 7, 14, own(kOptStick), 15, own(kOptAttackCamera),
    -1 - kInDetail, 2, 3, 9, own(kOptGround),
    -1 - kInEffects, 12,
    -1 - kInSystem, 0, own(kOptScreen), 10, own(kOptRate), own(kOptSkip), own(kOptVsync), own(kOptRenderer), 5,
    -1 - kInDisplay, 8, own(kOptNames), own(kOptBars), own(kOptAllyBars), own(kOptRateShown),
    -1 - kInSound, 13, own(kOptVoices), own(kOptReach),
    -1 - kInBattle, 16, own(kOptMorale), own(kOptMusouPause), own(kOptReward), 17, own(kOptPickup),
    -1 - kInArmies, 6, 1, 4, 11};
const int kRows = static_cast<int>(kLines.size());
int g_line = 1, g_top = 0;
int g_row = kLines[1];   // the setting in the chosen line

void move_to(int by) {
    do g_line = (g_line + by + kRows) % kRows;
    while (kLines[static_cast<std::size_t>(g_line)] < 0);
    g_row = kLines[static_cast<std::size_t>(g_line)];
}

std::string value_text(int row, const ps2::settings::Values &v) {
    char buf[64];
    if (row >= kOwnRows) return kOptionRows[static_cast<std::size_t>(row - kOwnRows)].names[v.options[static_cast<std::size_t>(row - kOwnRows)]];
    if (row == 0 && v.widescreen) {
        // In 16:9 the picture's 640 columns per step fill a 16:9 screen's width: the steps are the
        // usual 16:9 resolutions (the picture has 448 rows per step, a little more than those need).
        static const char *const kNames[7] = {"", "", ", 720p", ", 1080p", ", 1440p", "", ", 4K"};
        std::snprintf(buf, sizeof buf, "%ux  (%u x %u%s)", v.scale, 640 * v.scale, 360 * v.scale, kNames[std::min(v.scale, 6u)]);
    }
    else if (row == 0) std::snprintf(buf, sizeof buf, v.scale >= 5 ? "%ux  (%u x %u, 4K)" : "%ux  (%u x %u)", v.scale, 640 * v.scale, 448 * v.scale);
    else if (row == 1 && v.unit_limit == 0) std::snprintf(buf, sizeof buf, "Auto 60 fps  (now %u)", ps2::settings::current_auto_limit());
    else if (row == 1) std::snprintf(buf, sizeof buf, v.unit_limit == 22 ? "%u  (original)" : "%u", v.unit_limit);
    else if (row == 2) std::snprintf(buf, sizeof buf, v.view_distance == 1.0f ? "%.2fx  (original)" : "%.2fx", static_cast<double>(v.view_distance));
    else if (row == 4) std::snprintf(buf, sizeof buf, "%s", ps2::settings::kSquadNames[v.squad_size]);
    else if (row == 5) std::snprintf(buf, sizeof buf, v.ee_rate == 100 ? "100%%  (PS2: big fights slow down)" : "%u%%", v.ee_rate);
    else if (row == 6) std::snprintf(buf, sizeof buf, v.battle_size == 128 ? "%u  (original)" : "%u", v.battle_size);
    else if (row == 7) std::snprintf(buf, sizeof buf, v.fov < 41.6f ? "%.1f  (original)" : "%.0f", static_cast<double>(v.fov));
    else if (row == 14) std::snprintf(buf, sizeof buf, v.camera_angle ? "%u" : "Original", v.camera_angle);
    else if (row == 15) std::snprintf(buf, sizeof buf, "%u", v.camera_speed);
    else if (row == 16) std::snprintf(buf, sizeof buf, v.turn_lock ? "On  (original)" : "Off");
    else if (row == 17) std::snprintf(buf, sizeof buf, v.horse_call == 1 ? "L3" : v.horse_call ? "D-pad Up" : "Off  (original)");
    else if (row == 8) std::snprintf(buf, sizeof buf, v.widescreen ? "16:9" : "4:3  (original)");
    else if (row == 10) std::snprintf(buf, sizeof buf, v.fsr ? "On" : "Off");
    else if (row == 13) std::snprintf(buf, sizeof buf, "%s", v.battle_sounds == 1 ? "Calm" : v.battle_sounds ? "Livelier" : "All at once");
    else if (row == 12) std::snprintf(buf, sizeof buf, "%s", preset_of(v.effects) < 0 ? "Your own choice" : preset_of(v.effects) == 0 ? "Off  (original)" : kPresetNames[preset_of(v.effects)]);
    else if (row == 11) std::snprintf(buf, sizeof buf, v.soldier_fighters == 0 ? "No limit" : v.soldier_fighters == 5 ? "%u  (original)" : "%u", v.soldier_fighters);
    else if (row == 9) std::snprintf(buf, sizeof buf, v.soldier_models == 2 ? "Normal near, light far" : v.soldier_models ? "Light  (fastest)" : "Normal  (original)");
    else if (v.soldier_range <= 0.0f) std::snprintf(buf, sizeof buf, "Match view  (%.2fx)", static_cast<double>(v.view_distance));
    else std::snprintf(buf, sizeof buf, v.soldier_range == 1.0f ? "%.2fx  (original)" : "%.2fx", static_cast<double>(v.soldier_range));
    return buf;
}

void draw() {
    std::fill(g_px.begin(), g_px.end(), 0u);
    const ps2::settings::Values &v = ps2::settings::get();
    const int x0 = 48, y0 = 14, x1 = 592, y1 = 434;
    rect(0, 0, kW, kH, Rgb{0, 0, 0}, 90);                    // dim the game behind
    rect(x0, y0, x1, y1, Rgb{8, 8, 28}, 228);                // dialog fill
    rect(x0, y0, x1, y0 + 2, kBorder, 255);                  // red frame, as the game's boxes
    rect(x0, y1 - 2, x1, y1, kBorder, 255);
    rect(x0, y0, x0 + 2, y1, kBorder, 255);
    rect(x1 - 2, y0, x1, y1, kBorder, 255);
    text(x0 + 24, y0 + 16, "GRAPHICS SETTINGS", kText);
    rect(x0 + 24, y0 + 44, x1 - 24, y0 + 45, kBorder, 200);
    static const char *const kLabels[kOwnRows] = {"Resolution", "Units on screen", "View distance", "Soldier distance", "Squad size", "Game CPU speed", "People on the field", "Field of view", "Picture shape", "Soldier models", "FSR upscaling", "Fighters per enemy", "Effects", "Battle sounds", "Camera angle", "Camera speed", "Turn lock", "Summon horse"};
    g_top = std::clamp(g_top, std::max(0, std::min(g_line + 2, kRows) - kShown), std::max(0, g_line - 1));
    rect(x1 - 20, y0 + 50, x1 - 16, y0 + 50 + 20 * kShown - 6, kBorder, 90);
    rect(x1 - 20, y0 + 50 + (20 * kShown - 6) * g_top / kRows, x1 - 16, y0 + 50 + (20 * kShown - 6) * (g_top + kShown) / kRows, kDim, 255);
    for (int line = g_top; line < g_top + kShown; ++line) {
        const int y = y0 + 47 + (line - g_top) * 20, row = kLines[static_cast<std::size_t>(line)];
        if (row < 0) {
            const std::string name = kCategoryRows[static_cast<std::size_t>(-1 - row)].label;
            text(x0 + 18, y, name, kGold);
            rect(x0 + 26 + text_width(name), y + 12, x1 - 28, y + 13, kBorder, 160);
            continue;
        }
        const bool sel = row == g_row;
        if (sel) rect(x0 + 12, y - 1, x1 - 24, y + 20, Rgb{60, 40, 10}, 120);
        std::string name = row < kOwnRows ? kLabels[row] : kOptionRows[static_cast<std::size_t>(row - kOwnRows)].label;
        if (row >= kOwnRows)
            for (std::size_t i = 1; i < name.size(); ++i) name[i] = static_cast<char>(name[i] >= 'A' && name[i] <= 'Z' && name.compare(0, i + 1, "KO") != 0 && name != "Show FPS" ? name[i] + 32 : name[i]);
        text(x0 + 28, y, name, sel ? kText : kDim);
        const std::string value = value_text(row, v);
        text_right(x1 - 52, y, value, sel ? kGold : kText);
        if (sel) {
            text(x1 - 52 - text_width(value) - 22, y, "<", kGold);
            text(x1 - 40, y, ">", kGold);
        }
    }
    const std::uint32_t battle = ps2::settings::battle_squad_size();
    if (battle && v.squad_size != battle) text(x0 + 28, y1 - 58, "Squad size: applies in the next battle.", kGold);
    else if (v.scale != ps2::settings::startup_scale()) text(x0 + 28, y1 - 58, "Resolution applies after restarting.", kGold);
    else if ((v.widescreen != 0) != ps2::g_options.widescreen) text(x0 + 28, y1 - 58, "Picture shape applies after restarting.", kGold);
    else if (g_row == 9) text(x0 + 28, y1 - 58, "Soldier models: applies in the next battle.", kGold);
    else if (g_row == 10) text(x0 + 28, y1 - 58, "FSR: for a resolution below the window's size.", kGold);
    else if (g_row == 11) text(x0 + 28, y1 - 58, "Soldiers fighting soldiers. Not those after you.", kGold);
    else if (g_row == 13) text(x0 + 28, y1 - 58, "How much of a big fight is heard. You always are.", kGold);
    else if (g_row >= kOwnRows) {
        std::string about = kOptionRows[static_cast<std::size_t>(g_row - kOwnRows)].about;
        std::replace(about.begin(), about.end(), '\n', ' ');
        const auto stop = about.find(". ");
        text(x0 + 28, y1 - 58, stop == std::string::npos ? about : about.substr(0, stop + 1), kGold);
    }
    else if (g_row == 16) text(x0 + 28, y1 - 58, "Off: the left stick turns you during attacks.", kGold);
    else if (g_row == 17) text(x0 + 28, y1 - 58, "It brings your horse. Hold it to get on. Keyboard: 3.", kGold);
    else if (g_row == 12) text(x0 + 28, y1 - 58, "One by one: Options, GRAPHICS, EFFECTS.", kGold);
    text(x0 + 28, y1 - 34, "Arrows: select and change     F10: close", kDim);
    ps2::set_overlay(g_px.data());
    // PS2_PAGE_DUMP=<file> (test aid, with PS2_PAGE_KEYS): the page's pixels each time it is drawn,
    // 640 x 448 RGBA bytes.
    if (const char *dump = std::getenv("PS2_PAGE_DUMP"))
        if (std::FILE *f = std::fopen(dump, "wb")) {
            std::fwrite(g_px.data(), 4, g_px.size(), f);
            std::fclose(f);
        }
}

void change(int dir) {
    ps2::settings::Values v = ps2::settings::get();
    if (g_row == 0) v.scale = kScales[std::clamp(nearest(kScales, v.scale) + dir, 0, static_cast<int>(kScales.size()) - 1)];
    else if (g_row == 1) v.unit_limit = kUnits[std::clamp(nearest(kUnits, v.unit_limit) + dir, 0, static_cast<int>(kUnits.size()) - 1)];
    else if (g_row == 2) v.view_distance = kViews[std::clamp(nearest(kViews, v.view_distance) + dir, 0, static_cast<int>(kViews.size()) - 1)];
    else if (g_row == 4) v.squad_size = std::clamp<int>(static_cast<int>(v.squad_size) + dir, 1, static_cast<int>(ps2::settings::kMostSquad));
    else if (g_row == 5) v.ee_rate = kCpuSpeeds[std::clamp(nearest(kCpuSpeeds, v.ee_rate) + dir, 0, static_cast<int>(kCpuSpeeds.size()) - 1)];
    else if (g_row == 6) v.battle_size = kBattleSizes[std::clamp(nearest(kBattleSizes, v.battle_size) + dir, 0, static_cast<int>(kBattleSizes.size()) - 1)];
    else if (g_row == 7) v.fov = kFovs[std::clamp(nearest(kFovs, v.fov) + dir, 0, static_cast<int>(kFovs.size()) - 1)];
    else if (g_row == 14) v.camera_angle = kCameraAngles[std::clamp(nearest(kCameraAngles, v.camera_angle) + dir, 0, static_cast<int>(kCameraAngles.size()) - 1)];
    else if (g_row == 15) v.camera_speed = kCameraSpeeds[std::clamp(nearest(kCameraSpeeds, v.camera_speed) + dir, 0, static_cast<int>(kCameraSpeeds.size()) - 1)];
    else if (g_row == 16) v.turn_lock = v.turn_lock ? 0u : 1u;
    else if (g_row == 17) v.horse_call = static_cast<std::uint32_t>(std::clamp(static_cast<int>(v.horse_call) + dir, 0, 2));
    else if (g_row >= kOwnRows) {
        const std::size_t o = static_cast<std::size_t>(g_row - kOwnRows);
        v.options[o] = static_cast<std::uint8_t>(std::clamp(v.options[o] + dir, 0, kOptionRows[o].count - 1));
    }
    else if (g_row == 8) v.widescreen = v.widescreen ? 0u : 1u;
    else if (g_row == 10) v.fsr = v.fsr ? 0u : 1u;
    else if (g_row == 13) {  // in the order calm, livelier, all
        const int at = std::clamp((v.battle_sounds == 1 ? 0 : v.battle_sounds == 2 ? 1 : 2) + dir, 0, 2);
        v.battle_sounds = at == 0 ? 1u : at == 1 ? 2u : 0u;
    }
    else if (g_row == 12) v.effects = preset_on(v.effects, std::clamp(nearest_preset(v.effects) + (dir > 0 ? 1 : preset_of(v.effects) < 0 ? 0 : -1), 0, static_cast<int>(kPresets.size()) - 1));
    else if (g_row == 11) v.soldier_fighters = kFighters[std::clamp(nearest(kFighters, v.soldier_fighters) + dir, 0, static_cast<int>(kFighters.size()) - 1)];
    else if (g_row == 9) {  // in the order normal, near/far, light
        const int at = std::clamp((v.soldier_models == 0 ? 0 : v.soldier_models == 2 ? 1 : 2) + dir, 0, 2);
        v.soldier_models = at == 0 ? 0u : at == 1 ? 2u : 1u;
    }
    else v.soldier_range = kSoldiers[std::clamp(nearest(kSoldiers, v.soldier_range <= 0.0f ? 0.0f : v.soldier_range) + dir, 0, static_cast<int>(kSoldiers.size()) - 1)];
    ps2::settings::set(v);
}

// SHOW FPS: the number over every picture, in the game's font, twice as fine as the page. In 16:9 the picture's 640 columns
// are wider than the letters were made for: they get three quarters of theirs.
int g_rate = 0;       // the last second's
int g_rate_up = -1;   // the number that is up; -1: none
int g_asked = -1;     // EXIT GAME's question: what is chosen
void draw_rate() {
    if (g_asked >= 0) return;
    const bool on = ps2::settings::get().options[kOptRateShown] && g_rate > 0 && load_font();
    if (!on) {
        if (g_rate_up >= 0) ps2::set_overlay(nullptr);
        g_rate_up = -1;
        return;
    }
    if (g_rate_up == g_rate) return;
    g_rate_up = g_rate;
    constexpr int kTimes = 2, kWide = kW * kTimes, kHigh = kH * kTimes;
    static std::vector<std::uint32_t> px;
    px.assign(static_cast<std::size_t>(kWide) * kHigh, 0);
    const std::string s = std::to_string(g_rate) + " FPS";
    const double across = ps2::g_options.widescreen ? 0.75 : 1.0;
    const auto letters = [&](double at, double down, bool dark) {
        for (const char ch : s) {
            if (ch == ' ') {
                at += 7 * across;
                continue;
            }
            const int g = ch - 0x20, w = g_font.width[static_cast<std::size_t>(g)], cx = (g % 16) * 16, cy = (g / 16) * 24, left = g_font.left[static_cast<std::size_t>(g)];
            const auto dot = [&](int x, int y) { return x < 0 || y < 0 || x > 15 || y > 23 ? 0.0 : static_cast<double>(g_font.alpha[static_cast<std::size_t>((cy + y) * 256 + cx + x)]); };
            for (int y = static_cast<int>(down * kTimes); y < static_cast<int>((down + 24) * kTimes); ++y)
                for (int x = static_cast<int>(at * kTimes) - 1; x < static_cast<int>((at + (w + 1) * across) * kTimes); ++x) {
                    const double u = ((x + 0.5) / kTimes - at) / across + left - 0.5, v = (y + 0.5) / kTimes - down - 0.5;
                    const int iu = static_cast<int>(std::floor(u)), iv = static_cast<int>(std::floor(v));
                    const double fu = u - iu, fv = v - iv;
                    const int a = static_cast<int>((dot(iu, iv) * (1 - fu) + dot(iu + 1, iv) * fu) * (1 - fv) + (dot(iu, iv + 1) * (1 - fu) + dot(iu + 1, iv + 1) * fu) * fv);
                    if (a <= 0 || x < 0 || y < 0 || x >= kWide || y >= kHigh) continue;
                    std::uint32_t &d = px[static_cast<std::size_t>(y) * kWide + static_cast<std::size_t>(x)];
                    if (dark) {
                        d = std::max(d, static_cast<std::uint32_t>(a) << 24);
                    } else {
                        const std::uint32_t c = static_cast<std::uint32_t>(kText.r * a / 255);
                        d = std::max(d >> 24, static_cast<std::uint32_t>(a)) << 24 | c << 16 | c << 8 | c;
                    }
                }
            at += (w + 2) * across;
        }
    };
    constexpr double kLeft = 12, kDown = 8;
    letters(kLeft + 1, kDown + 1, true);
    letters(kLeft, kDown, false);
    ps2::set_overlay(px.data(), kTimes);
}

// EXIT GAME: a box as the game's own questions have, with its font (twice as fine, as above).
void draw_question() {
    constexpr int kTimes = 2, kWide = kW * kTimes, kHigh = kH * kTimes;
    static std::vector<std::uint32_t> px;
    px.assign(static_cast<std::size_t>(kWide) * kHigh, 0);
    const double across = ps2::g_options.widescreen ? 0.75 : 1.0;
    const auto dot = [&](int x, int y, Rgb c, double a) {
        if (x < 0 || y < 0 || x >= kWide || y >= kHigh || a <= 0) return;
        std::uint32_t &d = px[static_cast<std::size_t>(y) * kWide + static_cast<std::size_t>(x)];
        const double b = (d >> 24) / 255.0 * (1 - a), all = a + b;
        const auto part = [&](std::uint8_t v, int shift) { return static_cast<std::uint32_t>((v * a + (d >> shift & 255u) * b) / all + 0.5) << shift; };
        d = part(c.r, 0) | part(c.g, 8) | part(c.b, 16) | static_cast<std::uint32_t>(all * 255 + 0.5) << 24;
    };
    // The box: round corners, a red line round it.
    constexpr double kTall = 116, kRound = 5, kLine = 2;
    const double wide = 372;   // (in the letters' own measure)
    for (int y = static_cast<int>((kH - kTall) / 2 * kTimes); y < static_cast<int>((kH + kTall) / 2 * kTimes); ++y)
        for (int x = static_cast<int>((kW - wide * across) / 2 * kTimes); x < static_cast<int>((kW + wide * across) / 2 * kTimes); ++x) {
            const double dx = std::max(std::fabs((x + 0.5) / kTimes - kW / 2.0) / across - (wide / 2 - kRound), 0.0), dy = std::max(std::fabs((y + 0.5) / kTimes - kH / 2.0) - (kTall / 2 - kRound), 0.0);
            const double in = kRound - (dx > 0 && dy > 0 ? std::hypot(dx, dy) : std::max(dx, dy));
            if (in <= 0) continue;
            dot(x, y, in < kLine ? kBorder : Rgb{8, 8, 28}, in < kLine ? std::min(1.0, in * 2) : 0.92);
        }
    const auto words = [&](const std::string &s, double middle, double down, Rgb c) {
        double at = kW / 2.0 + (middle - text_width(s) / 2.0) * across;
        for (const char ch : s) {
            if (ch == ' ') {
                at += 8 * across;
                continue;
            }
            const int g = ch - 0x20, w = g_font.width[static_cast<std::size_t>(g)], cx = (g % 16) * 16, cy = (g / 16) * 24, left = g_font.left[static_cast<std::size_t>(g)];
            const auto of = [&](int x, int y) { return x < 0 || y < 0 || x > 15 || y > 23 ? 0.0 : static_cast<double>(g_font.alpha[static_cast<std::size_t>((cy + y) * 256 + cx + x)]); };
            for (int y = static_cast<int>(down * kTimes); y < static_cast<int>((down + 24) * kTimes); ++y)
                for (int x = static_cast<int>(at * kTimes) - 1; x < static_cast<int>((at + (w + 1) * across) * kTimes); ++x) {
                    const double u = ((x + 0.5) / kTimes - at) / across + left - 0.5, v = (y + 0.5) / kTimes - down - 0.5;
                    const int iu = static_cast<int>(std::floor(u)), iv = static_cast<int>(std::floor(v));
                    const double fu = u - iu, fv = v - iv;
                    dot(x, y, c, ((of(iu, iv) * (1 - fu) + of(iu + 1, iv) * fu) * (1 - fv) + (of(iu, iv + 1) * (1 - fu) + of(iu + 1, iv + 1) * fu) * fv) / 255);
                }
            at += (w + 2) * across;
        }
    };
    words("Do you want to exit the game?", 0, kH / 2.0 - 38, kText);
    words("YES", -34, kH / 2.0 + 14, g_asked == 1 ? kGold : kDim);
    words("NO", 34, kH / 2.0 + 14, g_asked == 0 ? kGold : kDim);
    ps2::set_overlay(px.data(), kTimes);
    if (const char *dump = std::getenv("PS2_ASK_DUMP"))   // (test aid: the picture, 1280 x 896 RGBA)
        if (std::FILE *f = std::fopen(dump, "wb")) std::fwrite(px.data(), 4, px.size(), f), std::fclose(f);
}

void close_page() {
    g_open = false;
    ps2::set_overlay(nullptr);
    g_rate_up = -1;
    if (g_asked >= 0) draw_question();
    draw_rate();
    if (!ps2::settings::save()) std::fprintf(stderr, "[settings] not saved (no --settings file)\n");
}

}

bool open() { return g_open; }

void ask_exit(int chosen) {
    if (!load_font()) return;
    g_asked = chosen;
    if (g_open) return;
    if (chosen >= 0) return draw_question();
    ps2::set_overlay(nullptr);
    g_rate_up = -1;
    draw_rate();
}

void show_rate(double pictures) {
    g_rate = static_cast<int>(pictures + 0.5);
    if (!g_open) draw_rate();
}

bool key_named(const char *name) {
    static const struct {
        const char *name;
        SDL_Scancode code;
    } kNames[] = {{"F10", SDL_SCANCODE_F10}, {"UP", SDL_SCANCODE_UP}, {"DOWN", SDL_SCANCODE_DOWN}, {"LEFT", SDL_SCANCODE_LEFT},
                  {"RIGHT", SDL_SCANCODE_RIGHT}, {"RETURN", SDL_SCANCODE_RETURN}, {"ESCAPE", SDL_SCANCODE_ESCAPE}};
    for (const auto &k : kNames)
        if (std::strcmp(k.name, name) == 0) return key(k.code);
    return false;
}

bool key(int scancode) {
    const auto code = static_cast<SDL_Scancode>(scancode);
    if (code == SDL_SCANCODE_F10) {
        if (g_open) {
            close_page();
        } else if (load_font()) {
            g_open = true;
            draw();
        } else {
            std::fprintf(stderr, "[settings] USA_FONT.TM2 not found on the disc\n");
        }
        return true;
    }
    if (!g_open) return false;
    switch (code) {
    case SDL_SCANCODE_UP: move_to(-1); break;
    case SDL_SCANCODE_DOWN: move_to(1); break;
    case SDL_SCANCODE_LEFT: change(-1); break;
    case SDL_SCANCODE_RIGHT: change(1); break;
    case SDL_SCANCODE_ESCAPE:
    case SDL_SCANCODE_RETURN: close_page(); return true;
    default: return true;
    }
    draw();
    return true;
}

}
