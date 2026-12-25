// DW3 XL: pictures of an Xbox controller's buttons in place of the PlayStation's.
//
// The game keeps them in the last row of a sheet of 1024 x 256 pixels in 16 colours that stays in the GS's
// memory (0x37A0): 24 x 24 each, and a table of colours of its own for every one (from 0x3EBC on). Whenever that
// sheet has been loaded and is about to be used, ours are written over them: A B X Y, LB RB LT RT, drawn here in
// the same manner, light on dark. The directions and START are as they were. With an Xbox controller this happens
// by itself (settings::button_icons: 0), and the game's own are back after the next loading when it is unplugged.
#include "ps2/buttons.hpp"
#include "ps2/settings.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>

namespace ps2::buttons {

namespace {

constexpr std::uint32_t kSheet = 0x37A0u, kTables = 0x3EBCu, kTop = 232;
std::atomic<bool> g_xbox_pad{false};
bool g_fresh = true;  // the drawing thread's: the game's own may be there

struct Point { float x, y; };
struct Line { Point a, b; };
struct Colour { float r, g, b, a; };

float far_from(const Line &l, Point p) {
    const float dx = l.b.x - l.a.x, dy = l.b.y - l.a.y, long2 = dx * dx + dy * dy;
    const float t = long2 > 0 ? std::clamp(((p.x - l.a.x) * dx + (p.y - l.a.y) * dy) / long2, 0.0f, 1.0f) : 0.0f;
    return std::hypot(p.x - l.a.x - t * dx, p.y - l.a.y - t * dy);
}

// A letter in a box of 1 x 1, as strokes.
std::vector<Line> strokes(char letter) {
    const auto chain = [](std::initializer_list<Point> points) {
        std::vector<Line> out;
        const Point *last = nullptr;
        for (const Point &p : points) {
            if (last) out.push_back({*last, p});
            last = &p;
        }
        return out;
    };
    const auto with = [](std::vector<Line> a, const std::vector<Line> &b) {
        a.insert(a.end(), b.begin(), b.end());
        return a;
    };
    const std::vector<Line> bowl = chain({{0, 0}, {0.6f, 0}, {0.9f, 0.12f}, {0.9f, 0.38f}, {0.6f, 0.5f}, {0, 0.5f}}), stem = chain({{0, 0}, {0, 1}});
    switch (letter) {
    case 'A': return with(chain({{0, 1}, {0.5f, 0}, {1, 1}}), chain({{0.19f, 0.66f}, {0.81f, 0.66f}}));
    case 'B': return with(with(stem, bowl), chain({{0.6f, 0.5f}, {1, 0.63f}, {1, 0.87f}, {0.65f, 1}, {0, 1}}));
    case 'X': return with(chain({{0, 0}, {1, 1}}), chain({{1, 0}, {0, 1}}));
    case 'Y': return with(chain({{0, 0}, {0.5f, 0.52f}, {1, 0}}), chain({{0.5f, 0.52f}, {0.5f, 1}}));
    case 'L': return chain({{0, 0}, {0, 1}, {0.9f, 1}});
    case 'R': return with(with(stem, bowl), chain({{0.45f, 0.5f}, {0.95f, 1}}));
    default: return with(chain({{0, 0}, {1, 0}}), chain({{0.5f, 0}, {0.5f, 1}}));  // T
    }
}

struct Icon {
    int left;             // in the sheet
    std::uint32_t table;  // its colours
    const char *letters;
    Colour ink;
    bool round;
};
constexpr Icon kIcons[] = {
    {376, 0, "B", {232, 62, 52, 255}, true},   {400, 1, "A", {104, 196, 62, 255}, true},
    {424, 2, "Y", {250, 192, 44, 255}, true},  {448, 3, "X", {64, 146, 236, 255}, true},
    {544, 7, "LB", {240, 240, 240, 255}, false}, {568, 8, "RB", {240, 240, 240, 255}, false},
    {640, 11, "LT", {240, 240, 240, 255}, false}, {664, 12, "RT", {240, 240, 240, 255}, false},
};

struct Picture {
    std::array<std::uint8_t, 288> pixels;                 // two to a byte
    alignas(16) std::array<std::uint32_t, 16> colours;
};

Picture paint(const Icon &icon) {
    constexpr int kFine = 6;
    // The colours first: nothing, the edge fading out, the rim, the button, and from the button to its letter.
    const Colour base{26, 26, 28, 255};
    std::array<Colour, 16> table{};
    for (int i = 1; i <= 3; ++i) table[static_cast<std::size_t>(i)] = {20, 20, 21, 64.0f * static_cast<float>(i)};
    for (int i = 0; i < 4; ++i) table[static_cast<std::size_t>(4 + i)] = {44 + 28.0f * static_cast<float>(i), 44 + 28.0f * static_cast<float>(i), 46 + 28.0f * static_cast<float>(i), 255};
    for (int i = 0; i < 8; ++i) {
        const float t = static_cast<float>(i) / 7;
        table[static_cast<std::size_t>(8 + i)] = {base.r + (icon.ink.r - base.r) * t, base.g + (icon.ink.g - base.g) * t, base.b + (icon.ink.b - base.b) * t, 255};
    }
    std::vector<Line> lines;
    const auto add = [&](char letter, float x, float y, float w, float h) {
        for (const Line &l : strokes(letter)) lines.push_back({{x + l.a.x * w, y + l.a.y * h}, {x + l.b.x * w, y + l.b.y * h}});
    };
    if (icon.letters[1]) add(icon.letters[0], 4.6f, 7.4f, 5.0f, 9.2f), add(icon.letters[1], 13.2f, 7.4f, 5.8f, 9.2f);
    else add(icon.letters[0], 8.0f, 6.8f, icon.letters[0] == 'B' ? 7.4f : 8.0f, 10.4f);
    const float half = icon.letters[1] ? 0.95f : 1.25f;
    Picture out{};
    for (int y = 0; y < 24; ++y)
        for (int x = 0; x < 24; ++x) {
            Colour sum{0, 0, 0, 0};
            for (int fy = 0; fy < kFine; ++fy)
                for (int fx = 0; fx < kFine; ++fx) {
                    const Point p{static_cast<float>(x) + (static_cast<float>(fx) + 0.5f) / kFine, static_cast<float>(y) + (static_cast<float>(fy) + 0.5f) / kFine};
                    float in;  // how far inside the button's edge
                    if (icon.round) in = 11.4f - std::hypot(p.x - 12, p.y - 12);
                    else {
                        const float qx = std::fabs(p.x - 12) - 7.4f, qy = std::fabs(p.y - 12) - 5.4f;
                        in = 4.0f - std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f)) - std::min(std::max(qx, qy), 0.0f);
                    }
                    if (in <= 0) continue;
                    Colour c = base;
                    if (in < 1.4f) {  // the rim, brighter above
                        const float l = 116 - 3.0f * p.y;
                        c = {l, l, l + 2, 255};
                    }
                    for (const Line &l : lines)
                        if (far_from(l, p) < half) c = icon.ink;
                    sum.r += c.r, sum.g += c.g, sum.b += c.b, sum.a += 255;
                }
            const float covered = sum.a / 255;
            const Colour c = covered > 0 ? Colour{sum.r / covered, sum.g / covered, sum.b / covered, sum.a / (kFine * kFine)} : Colour{0, 0, 0, 0};
            std::size_t best = 0;
            float least = 1e9f;
            for (std::size_t i = 0; i < 16; ++i) {
                const Colour &t = table[i];
                const float seen = c.a / 255, d = seen * ((t.r - c.r) * (t.r - c.r) + (t.g - c.g) * (t.g - c.g) + (t.b - c.b) * (t.b - c.b)) + 4 * (t.a - c.a) * (t.a - c.a);
                if (d < least) least = d, best = i;
            }
            out.pixels[static_cast<std::size_t>(y * 12 + x / 2)] |= static_cast<std::uint8_t>(best << (x & 1 ? 4 : 0));
        }
    for (std::size_t i = 0; i < 16; ++i) {
        const auto byte = [](float v) { return static_cast<std::uint32_t>(std::lround(std::clamp(v, 0.0f, 255.0f))); };
        out.colours[i] = byte(table[i].r) | byte(table[i].g) << 8 | byte(table[i].b) << 16 | byte(table[i].a * 128 / 255) << 24;
    }
    out.colours[0] = 0;
    return out;
}

}  // namespace

bool xbox() {
    const std::uint32_t choice = settings::button_icons();
    return choice == 2 || (choice == 0 && g_xbox_pad.load(std::memory_order_relaxed));
}

bool picture(int number, std::array<std::uint32_t, 576> &out) {
    for (const Icon &i : kIcons) {
        if (static_cast<int>(i.table) != number) continue;
        const Picture p = paint(i);
        for (std::size_t k = 0; k < out.size(); ++k) {
            const std::uint32_t c = p.colours[p.pixels[k / 2] >> (k & 1 ? 4 : 0) & 15];
            out[k] = (c & 0xFFFFFFu) | std::min(255u, (c >> 24) * 2) << 24;
        }
        return true;
    }
    return false;
}

void pad_is_xbox(bool yes) { g_xbox_pad.store(yes, std::memory_order_relaxed); }

void uploaded(std::uint64_t bitbltbuf) {
    const std::uint32_t to = static_cast<std::uint32_t>(bitbltbuf >> 32) & 0x3FFFu;
    if (to >= 0x3780u && to <= 0x3EC8u) g_fresh = true;
}

const std::vector<Upload> &due(std::uint64_t tex0) {
    static const std::vector<Upload> none;
    // 1024 pixels wide, 256 high, 4 bits each, with one of the row's tables.
    const std::uint32_t table = static_cast<std::uint32_t>(tex0 >> 37) & 0x3FFFu;
    if (!g_fresh || (tex0 & 0x3FFFu) != kSheet || (tex0 >> 14 & 63u) != 16 || (tex0 >> 20 & 63u) != 0x14 || (tex0 >> 26 & 15u) != 10 || (tex0 >> 30 & 15u) != 8 || table < kTables || table > kTables + 12) return none;
    if (!xbox()) return none;
    g_fresh = false;
    static std::vector<Upload> all;
    static std::vector<Picture> pictures;
    if (all.empty()) {
        for (const Icon &i : kIcons) pictures.push_back(paint(i));
        for (std::size_t i = 0; i < pictures.size(); ++i) {
            const auto to = [](std::uint64_t place, std::uint64_t wide, std::uint64_t format) { return (place | wide << 16 | format << 24) << 32; };
            all.push_back({to(kSheet, 16, 0x14), (static_cast<std::uint64_t>(kIcons[i].left) | static_cast<std::uint64_t>(kTop) << 16) << 32, 24 | 24ull << 32, pictures[i].pixels.data(), pictures[i].pixels.size()});
            all.push_back({to(kTables + kIcons[i].table, 1, 0), 0, 8 | 2ull << 32, reinterpret_cast<const std::uint8_t *>(pictures[i].colours.data()), 64});
        }
    }
    return all;
}

}  // namespace ps2::buttons
