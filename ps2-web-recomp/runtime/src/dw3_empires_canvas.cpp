// DW3 XL, Empires Mode: shapes and text, with smooth edges.
#include "dw3_empires.hpp"
#include "ps2/buttons.hpp"
#include "ps2/disc.hpp"

#include <utility>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace ps2::empires {

std::vector<std::uint32_t> g_picture;

namespace {

void dot(int x, int y, Colour c, float alpha) {
    if (x < 0 || y < 0 || x >= kWide || y >= kTall || alpha <= 0) return;
    std::uint32_t &d = g_picture[static_cast<std::size_t>(y * kWide + x)];
    if (d >> 24 != 0xFF) {  // over a picture one can see through
        const float under = static_cast<float>(d >> 24) / 255, over = std::min(alpha, 1.0f), all = over + under * (1 - over);
        const auto part = [&](std::uint32_t from, int to) { return static_cast<std::uint32_t>((static_cast<float>(to) * over + static_cast<float>(from & 0xFF) * under * (1 - over)) / all); };
        d = part(d, c.r) | part(d >> 8, c.g) << 8 | part(d >> 16, c.b) << 16 | static_cast<std::uint32_t>(all * 255 + 0.5f) << 24;
        return;
    }
    const int a = static_cast<int>(std::min(alpha, 1.0f) * 256);
    const auto mix = [&](std::uint32_t from, int to) { return static_cast<std::uint32_t>((to * a + static_cast<int>(from & 0xFF) * (256 - a)) >> 8); };
    d = mix(d, c.r) | mix(d >> 8, c.g) << 8 | mix(d >> 16, c.b) << 16 | 0xFF000000u;
}

// Everything within `inside` (a distance in fine pixels, below 0 inside) of a box on the screen.
template <class F>
void shape(float x0, float y0, float x1, float y1, Colour c, float alpha, F inside) {
    const int left = std::max(0, static_cast<int>(x0 * kFine) - 1), right = std::min(kWide, static_cast<int>(x1 * kFine) + 2);
    const int top = std::max(0, static_cast<int>(y0 * kFine) - 1), foot = std::min(kTall, static_cast<int>(y1 * kFine) + 2);
    for (int y = top; y < foot; ++y)
        for (int x = left; x < right; ++x) dot(x, y, c, alpha * std::clamp(0.5f - inside(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f), 0.0f, 1.0f));
}

// The game's own font, from the player's disc: USA_FONT.TM2, 256 x 256, 16 colours, cells of 16 x 24 from the space on.
struct Font {
    bool ready = false;
    std::vector<std::uint8_t> shade;
    std::array<int, 96> left{}, width{};
} g_font;

void load_font() {
    if (g_font.ready) return;
    const auto entry = disc::find("USA_FONT.TM2");
    if (!entry) return;
    const auto sectors = static_cast<std::uint32_t>((entry->size + disc::kSector - 1) / disc::kSector);
    std::vector<std::uint8_t> file(static_cast<std::size_t>(sectors) * disc::kSector);
    if (!disc::read(entry->sector, sectors, file.data()) || file.size() < 64 || std::memcmp(file.data(), "TIM2", 4) != 0) return;
    std::uint32_t bytes;
    std::uint16_t head;
    std::memcpy(&bytes, &file[24], 4);
    std::memcpy(&head, &file[28], 2);
    if (bytes != 0x8000 || 16u + head + bytes + 64 > file.size()) return;
    const std::uint8_t *pixels = &file[16u + head], *colours = pixels + bytes;
    g_font.shade.resize(0x10000);
    for (std::size_t i = 0; i < 0x10000; ++i) g_font.shade[i] = static_cast<std::uint8_t>(std::min(255, colours[(pixels[i / 2] >> (i & 1 ? 4 : 0) & 15) * 4 + 3] * 2));
    for (std::size_t c = 0; c < 96; ++c) {
        int lo = 16, hi = -1;
        for (std::size_t y = 0; y < 24; ++y)
            for (int x = 0; x < 16; ++x)
                if (g_font.shade[(c / 16 * 24 + y) * 256 + c % 16 * 16 + static_cast<std::size_t>(x)] > 40) lo = std::min(lo, x), hi = std::max(hi, x);
        g_font.left[c] = hi < 0 ? 0 : lo;
        g_font.width[c] = hi < 0 ? 6 : hi - lo + 1;
    }
    g_font.ready = true;
}

bool shown(char ch) { return ch > 32 && ch < 127; }
constexpr float kSpace = 7;

// How much of a letter is at a point of its cell, between the font's own pixels.
float shade_at(int letter, float x, float y) {
    const auto pixel = [&](int px, int py) {
        if (px < 0 || py < 0 || px >= 16 || py >= 24) return 0.0f;
        return static_cast<float>(g_font.shade[static_cast<std::size_t>((letter / 16 * 24 + py) * 256 + letter % 16 * 16 + px)]) / 255;
    };
    x -= 0.5f, y -= 0.5f;
    const int ix = static_cast<int>(std::floor(x)), iy = static_cast<int>(std::floor(y));
    const float fx = x - static_cast<float>(ix), fy = y - static_cast<float>(iy);
    return (pixel(ix, iy) * (1 - fx) + pixel(ix + 1, iy) * fx) * (1 - fy) + (pixel(ix, iy + 1) * (1 - fx) + pixel(ix + 1, iy + 1) * fx) * fy;
}

void letters(float x, float y, const std::string &s, float size, Colour c, float alpha) {
    const float fine = size * kFine;  // fine pixels to a pixel of the font
    const float sharp = std::max(1.0f, fine * 0.9f);
    for (const char ch : s) {
        if (!shown(ch)) {
            x += kSpace * size;
            continue;
        }
        const int letter = ch - 32, left = g_font.left[static_cast<std::size_t>(letter)], width = g_font.width[static_cast<std::size_t>(letter)];
        const int x0 = static_cast<int>(std::floor(x * kFine - fine)), y0 = static_cast<int>(std::floor(y * kFine));
        for (int py = y0; py < y0 + static_cast<int>(24 * fine) + 2; ++py)
            for (int px = x0; px < x0 + static_cast<int>(static_cast<float>(width + 2) * fine) + 2; ++px) {
                const float v = shade_at(letter, (static_cast<float>(px) + 0.5f - x * kFine) / fine + static_cast<float>(left), (static_cast<float>(py) + 0.5f - y * kFine) / fine);
                dot(px, py, c, alpha * std::clamp((v - 0.45f) * sharp + 0.5f, 0.0f, 1.0f) * (v > 0.02f ? 1.0f : 0.0f));
            }
        x += static_cast<float>(width + 2) * size;
    }
}

}  // namespace

void box(float x0, float y0, float x1, float y1, Colour c, float alpha) {
    const int left = static_cast<int>(std::lround(x0 * kFine)), right = static_cast<int>(std::lround(x1 * kFine));
    for (int y = static_cast<int>(std::lround(y0 * kFine)); y < static_cast<int>(std::lround(y1 * kFine)); ++y)
        for (int x = left; x < right; ++x) dot(x, y, c, alpha);
}
void disc(float x, float y, float radius, Colour c, float alpha) {
    shape(x - radius, y - radius, x + radius, y + radius, c, alpha, [=](float px, float py) { return std::hypot(px - x * kFine, py - y * kFine) - radius * kFine; });
}
void ring(float x, float y, float radius, float thick, Colour c, float alpha) {
    const float out = radius + thick / 2;
    shape(x - out, y - out, x + out, y + out, c, alpha, [=](float px, float py) { return std::abs(std::hypot(px - x * kFine, py - y * kFine) - radius * kFine) - thick * kFine / 2; });
}
void line(float x0, float y0, float x1, float y1, float thick, Colour c, float alpha) {
    const float ax = x0 * kFine, ay = y0 * kFine, dx = x1 * kFine - ax, dy = y1 * kFine - ay, length = std::max(dx * dx + dy * dy, 0.001f);
    shape(std::min(x0, x1) - thick, std::min(y0, y1) - thick, std::max(x0, x1) + thick, std::max(y0, y1) + thick, c, alpha, [=](float px, float py) {
        const float t = std::clamp(((px - ax) * dx + (py - ay) * dy) / length, 0.0f, 1.0f);
        return std::hypot(px - ax - t * dx, py - ay - t * dy) - thick * kFine / 2;
    });
}

void put(const Image &from, float u, float v, float w, float h, float x, float y, float dw, float dh, float alpha, const Colour *colour) {
    if (from.pixels.empty()) return;
    const int left = static_cast<int>(std::lround(x * kFine)), right = static_cast<int>(std::lround((x + dw) * kFine)), top = static_cast<int>(std::lround(y * kFine)), foot = static_cast<int>(std::lround((y + dh) * kFine));
    for (int py = std::max(top, 0); py < std::min(foot, kTall); ++py)
        for (int px = std::max(left, 0); px < std::min(right, kWide); ++px) {
            const float fx = std::clamp(u + (static_cast<float>(px - left) + 0.5f) / static_cast<float>(right - left) * w - 0.5f, u, u + w - 1), fy = std::clamp(v + (static_cast<float>(py - top) + 0.5f) / static_cast<float>(foot - top) * h - 0.5f, v, v + h - 1);
            const int ix = static_cast<int>(fx), iy = static_cast<int>(fy);
            float sum[4] = {};
            for (int i = 0; i < 4; ++i) {
                const float part = (i & 1 ? fx - static_cast<float>(ix) : 1 - fx + static_cast<float>(ix)) * (i & 2 ? fy - static_cast<float>(iy) : 1 - fy + static_cast<float>(iy));
                const std::uint32_t c = from.pixels[static_cast<std::size_t>(std::clamp(iy + (i >> 1), 0, from.h - 1) * from.w + std::clamp(ix + (i & 1), 0, from.w - 1))];
                const float a = part * static_cast<float>(c >> 24);
                for (int k = 0; k < 3; ++k) sum[k] += a * static_cast<float>(c >> (8 * k) & 0xFF);
                sum[3] += a;
            }
            if (sum[3] < 0.5f) continue;
            Colour c{static_cast<int>(sum[0] / sum[3]), static_cast<int>(sum[1] / sum[3]), static_cast<int>(sum[2] / sum[3])};
            if (colour) {
                const float light = static_cast<float>(std::max({c.r, c.g, c.b})) / 170;
                const auto lit = [&](int k) { return static_cast<int>(std::min(255.0f, light < 1 ? static_cast<float>(k) * light : static_cast<float>(k) + (255 - static_cast<float>(k)) * (light - 1) * 1.6f)); };
                c = {lit(colour->r), lit(colour->g), lit(colour->b)};
            }
            dot(px, py, c, alpha * sum[3] / 255);
        }
}

void put_light(const Image &from, float x, float y, float w, float h) {
    if (from.pixels.empty()) return;
    const int left = static_cast<int>(x * kFine), top = static_cast<int>(y * kFine), wide = static_cast<int>(w * kFine), tall = static_cast<int>(h * kFine);
    for (int py = std::max(0, -top); py < std::min(tall, kTall - top); ++py)
        for (int px = std::max(0, -left); px < std::min(wide, kWide - left); ++px) {
            const std::uint32_t c = from.pixels[static_cast<std::size_t>(py * from.h / tall * from.w + px * from.w / wide)];
            std::uint32_t &d = g_picture[static_cast<std::size_t>((top + py) * kWide + left + px)];
            std::uint32_t out = 0xFF000000u;
            for (int s = 0; s < 24; s += 8) out |= std::min(255u, (d >> s & 0xFF) + (c >> s & 0xFF)) << s;
            d = out;
        }
}

float text_width(const std::string &s, float size) {
    load_font();
    float w = 0;
    for (const char ch : s) w += shown(ch) ? static_cast<float>(g_font.width[static_cast<std::size_t>(ch - 32)] + 2) : kSpace;
    return w * size;
}
// "Cross: Choose     Triangle: Back" in the words of the controller in hand.
std::string in_hand(std::string s) {
    if (!s.starts_with("Cross:") || !buttons::xbox()) return s;
    for (const auto &[theirs, ours] : {std::pair{"Cross:", "A:"}, {"Triangle:", "Y:"}, {"Circle:", "B:"}, {"Square:", "X:"}, {"L1 R1:", "LB RB:"}})
        for (std::size_t at; (at = s.find(theirs)) != std::string::npos;) s.replace(at, std::char_traits<char>::length(theirs), ours);
    return s;
}
void text(float x, float y, const std::string &words, float size, Colour c, float edge, Colour around) {
    const std::string s = in_hand(words);
    load_font();
    if (!g_font.ready) return;
    if (edge > 0)
        for (int i = 0; i < 8; ++i) letters(x + edge * std::cos(static_cast<float>(i) * 0.7854f), y + edge * std::sin(static_cast<float>(i) * 0.7854f), s, size, around, 0.55f);
    letters(x, y, s, size, c, 1);
}
void text_centred(float x, float y, const std::string &s, float size, Colour c, float edge, Colour around) { text(x - text_width(s, size) / 2, y, s, size, c, edge, around); }

}  // namespace ps2::empires
