// DW3 XL, Empires Mode: the map of China.
//
// The picture is the game's own, from the stage list. The battles stand on it by their real longitude
// and latitude (the game's dots are only roughly right).
//
// Which stages are on it: every Free mode stage that is a battle of two armies. Guan Yu's Escape (3
// squads against 25) and Wan Castle (13 against 63) are flights, and are left out.
//  - Xiang Yang and Fan Castle face each other across the Han: one territory, two battlefields. So are
//    the two battles of He Fei.
//  - "You Ting" is the battle of Shi Ting (228, the same armies and officers).
//  - The Yellow Turban Rebellion is where it ended, at Zhang Jiao's own city.
#include "dw3_empires.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <cmath>
#include <thread>

namespace ps2::empires {

const std::array<Realm, kKingdoms> kRealms{{{"Wei", "Cao Cao", {70, 110, 230}, 11, 2}, {"Shu", "Liu Bei", {60, 185, 80}, 14, 4}, {"Wu", "Sun Quan", {225, 60, 48}, 16, 3}}};

const std::array<Territory, kLands> kTerritories{{
    {"Guang Zong", "Guangzong, Hebei", 115.15f, 37.07f, {0, "The Yellow Turban Rebellion", 184, 0}, {-1, "", 0, 0}, kWei, 7, 6, -8, 1},
    {"Guan Du", "Zhongmu, Henan", 114.03f, 34.73f, {5, "The Battle at Guan Du", 200, 1}, {-1, "", 0, 0}, kWei, 8, 6, -8, 1},
    {"Hu Lao Gate", "Xingyang, Henan", 113.20f, 34.85f, {1, "The Battle at Hu Lao Gate", 191, 0}, {-1, "", 0, 0}, kWei, 7, 16, -22, 0},
    {"Ru Nan", "Runan, Henan", 114.36f, 33.00f, {24, "Battle of Ru Nan", 184, 1}, {-1, "", 0, 0}, kWei, 7, -7, -8, -1},
    {"Tong Gate", "Tongguan, Shaanxi", 110.29f, 34.61f, {10, "The Battle at Tong Gate", 211, 1}, {-1, "", 0, 0}, kWei, 7, -4, -20, 0},
    {"Xiang Yang", "Xiangyang, Hubei", 112.13f, 32.03f, {12, "The Battle at Fan Castle", 219, 0}, {2, "Surprise Attack on Liu Biao", 191, 0}, kWei, 8, 6, -10, 1},
    {"Chang Ban", "Dangyang, Hubei", 111.79f, 30.82f, {7, "The Battle of Chang Ban", 208, 1}, {-1, "", 0, 0}, kWu, 5, 6, -9, 1},
    {"Yi Ling", "Yichang, Hubei", 111.29f, 30.69f, {14, "The Battle at Yi Ling", 222, 0}, {-1, "", 0, 0}, kShu, 5, -6, -6, -1},
    {"Chi Bi", "Chibi, Hubei", 113.55f, 29.87f, {8, "The Battle at Chi Bi", 208, 1}, {-1, "", 0, 0}, kWu, 5, 6, -3, 1},
    {"He Fei", "Hefei, Anhui", 117.29f, 31.87f, {11, "The Battle at He Fei", 215, 1}, {18, "The Siege of He Fei Castle", 234, 1}, kWu, 5, 0, -20, 0},
    {"Shi Ting", "Qianshan, Anhui", 116.55f, 30.76f, {17, "The Battle at You Ting", 228, 0}, {-1, "", 0, 0}, kWu, 5, 6, -4, 1},
    {"Wu", "Suzhou, Jiangsu", 120.62f, 31.30f, {4, "Assault on the Wu Territory", 196, 0}, {-1, "", 0, 0}, kWu, 7, 0, 4, 0},
    {"Wu Zhang", "Qishan, Shaanxi", 107.61f, 34.28f, {19, "The Battle at Wu Zhang Plains", 234, 0}, {-1, "", 0, 0}, kShu, 5, 4, 3, 1},
    {"Jie Ting", "Qin'an, Gansu", 105.97f, 35.00f, {16, "The Battle of Jie Ting", 228, 1}, {-1, "", 0, 0}, kShu, 5, 0, -20, 0},
    {"Mt. Ding Jun", "Mian, Shaanxi", 106.66f, 33.12f, {13, "The Battle of Mt. Ding Jun", 219, 0}, {-1, "", 0, 0}, kShu, 5, -7, -7, -1},
    {"Cheng Du", "Chengdu, Sichuan", 104.07f, 30.66f, {9, "Assault on Cheng Du", 214, 0}, {-1, "", 0, 0}, kShu, 7, 0, 4, 0},
    {"Nanman", "Qujing, Yunnan", 103.80f, 25.50f, {15, "The Nanman Campaign", 225, 0}, {-1, "", 0, 0}, kShu, 4, 0, -21, 0},
}};

namespace {

enum { GZ, GD, HL, RN, TG, XY, CB, YL, CH, HF, ST, WU, WZ, JT, DJ, CD, NM };
constexpr int kRoads[][2] = {{GZ, GD}, {GZ, HL}, {GD, HL}, {GD, RN}, {HL, RN}, {HL, TG}, {HL, XY}, {RN, XY}, {RN, HF}, {TG, XY}, {TG, WZ}, {WZ, JT}, {WZ, DJ}, {JT, DJ},
                             {DJ, XY}, {DJ, CD}, {CD, NM}, {CD, YL}, {YL, CB}, {CB, XY}, {CB, CH}, {CH, ST}, {ST, HF}, {ST, WU}, {HF, WU}};

// --- degrees to the game's map ---
//
// The game's picture of China (480 x 448) is wider than the land and leans a little. These numbers
// were fitted to its capes, bays and islands (Shandong's tip, the gulf of Bohai, Ning Bo, Xia Men, Hong
// Kong, Taiwan, Hainan ...) by their real longitude and latitude; it is right to about 5 of its pixels.

Spot on_picture(float east, float north) {
    const float u = (east - 112) / 10, v = (north - 31) / 10;
    return {261.84f + 166.29f * u + 0.86f * v - 24.23f * u * v, 133.61f - 7.33f * u - 139.17f * v + 4.29f * u * v};
}
// The part that shows: from this corner, so much bigger, to the picture's right edge.
constexpr float kFromX = 60, kFromY = 8, kBigger = 640.0f / (480 - kFromX);

float hash(int x, int y) {
    std::uint32_t h = static_cast<std::uint32_t>(x) * 374761393u + static_cast<std::uint32_t>(y) * 668265263u;
    h = (h ^ h >> 13) * 1274126177u;
    return static_cast<float>((h ^ h >> 16) & 0xFFFF) / 65535.0f;
}
float noise(float x, float y) {
    const float fx = std::floor(x), fy = std::floor(y);
    const int ix = static_cast<int>(fx), iy = static_cast<int>(fy);
    float u = x - fx, v = y - fy;
    u = u * u * (3 - 2 * u), v = v * v * (3 - 2 * v);
    return (hash(ix, iy) * (1 - u) + hash(ix + 1, iy) * u) * (1 - v) + (hash(ix, iy + 1) * (1 - u) + hash(ix + 1, iy + 1) * u) * v;
}
float cloud(float x, float y) {
    float sum = 0, part = 0.5f;
    for (int i = 0; i < 4; ++i, part /= 2, x *= 2.03f, y *= 2.03f) sum += part * noise(x + static_cast<float>(i) * 17.3f, y);
    return sum - 0.47f;
}

template <class F>
void in_rows(int rows, F work) {
    const int hands = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) / 2, 1, 12);
    std::vector<std::thread> threads;
    for (int k = 0; k < hands; ++k)
        threads.emplace_back([=] {
            for (int y = k; y < rows; y += hands) work(y);
        });
    for (std::thread &t : threads) t.join();
}

// The parts that never change, for every pixel of the screen: the game's map, and whose land it is.
struct Ground { std::uint8_t r, g, b, land, tint, edge; };  // land: whose colour; tint: how much of it; edge: how near the next territory
std::vector<Ground> g_ground;

void make_ground() {
    const Image &map = map_picture();
    if (!g_ground.empty() || map.pixels.empty()) return;
    g_ground.resize(static_cast<std::size_t>(kWide * kTall));
    // Land is the green part of the picture; its spots are smoothed away.
    std::vector<float> green(map.pixels.size());
    for (int y = 0; y < map.h; ++y)
        for (int x = 0; x < map.w; ++x) {
            float sum = 0, all = 0;
            for (int dy = -2; dy <= 2; ++dy)
                for (int dx = -2; dx <= 2; ++dx) {
                    const std::uint32_t c = map.pixels[static_cast<std::size_t>(std::clamp(y + dy, 0, map.h - 1) * map.w + std::clamp(x + dx, 0, map.w - 1))];
                    sum += static_cast<float>(c >> 8 & 0xFF) - static_cast<float>(c & 0xFF) * 1.02f, all += static_cast<float>((c >> 8 & 0xFF) + (c & 0xFF)) + 2;
                }
            green[static_cast<std::size_t>(y * map.w + x)] = std::clamp(sum / all * 14, 0.0f, 1.0f);
        }
    const float *greens = green.data();
    in_rows(kTall, [&map, greens](int py) {
        for (int px = 0; px < kWide; ++px) {
            const float x = (static_cast<float>(px) + 0.5f) / kFine, y = (static_cast<float>(py) + 0.5f) / kFine;
            const float mx = std::clamp(x / kBigger + kFromX - 0.5f, 0.0f, static_cast<float>(map.w) - 1.001f), my = std::clamp(y / kBigger + kFromY - 0.5f, 0.0f, static_cast<float>(map.h) - 1.001f);
            const int ix = static_cast<int>(mx), iy = static_cast<int>(my);
            const float u = mx - static_cast<float>(ix), v = my - static_cast<float>(iy);
            const std::size_t at = static_cast<std::size_t>(iy * map.w + ix), w = static_cast<std::size_t>(map.w);
            const float part[4] = {(1 - u) * (1 - v), u * (1 - v), (1 - u) * v, u * v};
            const std::size_t from[4] = {at, at + 1, at + w, at + w + 1};
            float c[3] = {}, land = 0;
            for (int i = 0; i < 4; ++i) {
                for (int k = 0; k < 3; ++k) c[k] += part[i] * static_cast<float>(map.pixels[from[i]] >> (8 * k) & 0xFF);
                land += part[i] * greens[from[i]];
            }
            // The nearest place has the land, with uneven borders; far from all of them it is nobody's.
            const float wx = x + cloud(x * 0.05f, y * 0.05f) * 30, wy = y + cloud(x * 0.05f + 40, y * 0.05f + 40) * 30;
            float first = 1e9f, next = 1e9f;
            int whose = 0;
            for (int i = 0; i < kLands; ++i) {
                const Spot s = place_of(i);
                const float d = std::hypot(wx - s.x, wy - s.y);
                if (d < first) next = first, first = d, whose = i;
                else next = std::min(next, d);
            }
            const float reach = std::clamp((165 - first) / 45, 0.0f, 1.0f) * land;
            const auto byte = [](float f) { return static_cast<std::uint8_t>(std::clamp(f, 0.0f, 255.0f)); };
            constexpr float kLight = 1.75f;  // (the game's picture is dark; names and colours have to stand out)
            g_ground[static_cast<std::size_t>(py * kWide + px)] = {byte(c[0] * kLight), byte(c[1] * kLight), byte(c[2] * kLight), static_cast<std::uint8_t>(whose), byte(255 * reach),
                                                                   byte(255 * std::clamp(1.7f - (next - first) * 0.8f, 0.0f, 1.0f) * reach)};
        }
    });
}

}  // namespace

bool linked(int a, int b) {
    for (const auto &r : kRoads)
        if ((r[0] == a && r[1] == b) || (r[0] == b && r[1] == a)) return true;
    return false;
}

Spot place_of(int land) {
    const Territory &t = kTerritories[static_cast<std::size_t>(land)];
    const Spot p = on_picture(t.east, t.north);
    return {(p.x - kFromX) * kBigger, (p.y - kFromY) * kBigger};
}

void show_dimmed(const std::vector<std::uint32_t> &picture, float light) {
    static std::vector<std::uint32_t> out;
    out.resize(picture.size());
    const std::uint32_t part = static_cast<std::uint32_t>(std::clamp(light, 0.0f, 1.0f) * 256);
    in_rows(kTall, [&picture, part](int y) {
        const std::uint32_t *from = &picture[static_cast<std::size_t>(y * kWide)];
        std::uint32_t *to = &out[static_cast<std::size_t>(y * kWide)];
        for (int x = 0; x < kWide; ++x) to[x] = 0xFF000000u | (((from[x] & 0xFF00FFu) * part >> 8) & 0xFF00FFu) | (((from[x] & 0xFF00u) * part >> 8) & 0xFF00u);
    });
    set_screen(out.data(), kFine);
}

void put_small(const std::vector<std::uint32_t> &from, float x, float y, float w) {
    const int left = static_cast<int>(x * kFine), top = static_cast<int>(y * kFine), wide = static_cast<int>(w * kFine), tall = wide * kTall / kWide;
    if (from.size() < g_picture.size()) return;
    if (draw_now()) draw_later();
    in_rows(tall, [&from, left, top, wide, tall](int row) {
        if (top + row < 0 || top + row >= kTall) return;
        for (int i = 0; i < wide && left + i < kWide; ++i) {
            // Every pixel of the small one is the mean of those it stands for.
            const int x0 = i * kWide / wide, x1 = std::max(x0 + 1, (i + 1) * kWide / wide), y0 = row * kTall / tall, y1 = std::max(y0 + 1, (row + 1) * kTall / tall);
            std::uint32_t r = 0, g = 0, b = 0, n = 0;
            for (int v = y0; v < y1; ++v)
                for (int u = x0; u < x1; ++u) {
                    const std::uint32_t p = from[static_cast<std::size_t>(v * kWide + u)];
                    r += p & 255, g += p >> 8 & 255, b += p >> 16 & 255, ++n;
                }
            g_picture[static_cast<std::size_t>((top + row) * kWide + left + i)] = 0xFF000000u | r / n | g / n << 8 | b / n << 16;
        }
    });
}

void draw_map(const std::array<int, kLands> &owner, const std::array<int, kLands> &men, int lit) {
    make_ground();
    if (g_ground.empty()) return;
    const int *owners = owner.data();
    in_rows(kTall, [owners, lit](int y) {
        std::uint32_t *to = &g_picture[static_cast<std::size_t>(y * kWide)];
        const Ground *g = &g_ground[static_cast<std::size_t>(y * kWide)];
        for (int x = 0; x < kWide; ++x, ++g) {
            const Colour k = kRealms[static_cast<std::size_t>(owners[g->land])].colour;
            const float light = (static_cast<float>(g->r) * 0.35f + static_cast<float>(g->g) * 0.5f + static_cast<float>(g->b) * 0.15f) / 95;
            const float strong = lit < 0 || owners[g->land] == lit ? 0.58f : 0.2f, tint = static_cast<float>(g->tint) / 255 * strong, edge = static_cast<float>(g->edge) / 255 * 0.65f;
            const float from[3] = {static_cast<float>(g->r), static_cast<float>(g->g), static_cast<float>(g->b)}, mine[3] = {static_cast<float>(k.r), static_cast<float>(k.g), static_cast<float>(k.b)};
            std::uint32_t out = 0xFF000000u;
            for (int i = 0; i < 3; ++i) {
                float c = from[i] + (mine[i] * (0.25f + light * 0.7f) - from[i]) * tint;
                c += (14 - c) * edge;
                out |= static_cast<std::uint32_t>(std::clamp(c, 0.0f, 255.0f)) << (8 * i);
            }
            to[x] = out;
        }
    });
    constexpr Colour kDark{8, 6, 6}, kPale{236, 226, 200};
    for (const auto &r : kRoads) {
        const Spot a = place_of(r[0]), b = place_of(r[1]);
        const float length = std::hypot(b.x - a.x, b.y - a.y), ux = (b.x - a.x) / length, uy = (b.y - a.y) / length;
        for (float at = 6; at + 3 < length - 5; at += 5.5f) {
            line(a.x + ux * at, a.y + uy * at, a.x + ux * (at + 2.6f), a.y + uy * (at + 2.6f), 2.2f, kDark, 0.6f);
            line(a.x + ux * at, a.y + uy * at, a.x + ux * (at + 2.6f), a.y + uy * (at + 2.6f), 1.0f, kPale, 0.85f);
        }
    }
    for (int i = 0; i < kLands; ++i) {
        const Spot s = place_of(i);
        disc(s.x, s.y + 0.8f, 6.0f, kDark, 0.7f);
        // The game's own ball of the stage list, in the kingdom's colour.
        put(ball(), 0, 0, 16, 16, s.x - 6, s.y - 6, 12, 12, 1, &kRealms[static_cast<std::size_t>(owner[static_cast<std::size_t>(i)])].colour);
    }
    for (int i = 0; i < kLands; ++i) {
        const Territory &t = kTerritories[static_cast<std::size_t>(i)];
        const Spot s = place_of(i);
        const std::string label = std::string(t.name) + " " + std::to_string(men[static_cast<std::size_t>(i)]);
        const float w = text_width(label, 0.58f), x = s.x + t.label_x - (t.label_side < 0 ? w : t.label_side == 0 ? w / 2 : 0);
        text(std::clamp(x, 4.0f, 636 - w), s.y + t.label_y, label, 0.58f, {255, 250, 236}, 1.0f, kDark);
    }
}

}  // namespace ps2::empires
