// DW3 XL, Empires Mode: shapes and text, with smooth edges.
#include "dw3_empires.hpp"
#include "ps2/buttons.hpp"
#include "ps2/disc.hpp"

#include <algorithm>
#include <atomic>
#include <functional>
#include <optional>
#include <thread>
#include <utility>
#include <cmath>
#include <cstring>

namespace ps2::empires {

std::vector<std::uint32_t> g_picture;

namespace {

// Between draw_later() and draw_now() everything drawn is only noted down; then several threads draw all of it, in
// order, each its own rows of the picture.
bool g_later = false;
std::vector<std::function<void()>> g_noted;
thread_local bool t_drawing = false;
thread_local int t_top = 0, t_foot = kTall;

template <class F>
bool later(F &&draw) {
    if (!g_later || t_drawing) return false;
    g_noted.emplace_back(std::forward<F>(draw));
    return true;
}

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
    if (later([=] { shape(x0, y0, x1, y1, c, alpha, inside); })) return;
    const int left = std::max(0, static_cast<int>(x0 * kFine) - 1), right = std::min(kWide, static_cast<int>(x1 * kFine) + 2);
    const int top = std::max(t_top, static_cast<int>(y0 * kFine) - 1), foot = std::min(t_foot, static_cast<int>(y1 * kFine) + 2);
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
    if (later([=, words = s] { letters(x, y, words, size, c, alpha); })) return;
    const float fine = size * kFine;  // fine pixels to a pixel of the font
    const float sharp = std::max(1.0f, fine * 0.9f);
    for (const char ch : s) {
        if (!shown(ch)) {
            x += kSpace * size;
            continue;
        }
        const int letter = ch - 32, left = g_font.left[static_cast<std::size_t>(letter)], width = g_font.width[static_cast<std::size_t>(letter)];
        const int x0 = static_cast<int>(std::floor(x * kFine - fine)), y0 = static_cast<int>(std::floor(y * kFine));
        for (int py = std::max(y0, t_top); py < std::min(y0 + static_cast<int>(24 * fine) + 2, t_foot); ++py)
            for (int px = x0; px < x0 + static_cast<int>(static_cast<float>(width + 2) * fine) + 2; ++px) {
                const float v = shade_at(letter, (static_cast<float>(px) + 0.5f - x * kFine) / fine + static_cast<float>(left), (static_cast<float>(py) + 0.5f - y * kFine) / fine);
                dot(px, py, c, alpha * std::clamp((v - 0.45f) * sharp + 0.5f, 0.0f, 1.0f) * (v > 0.02f ? 1.0f : 0.0f));
            }
        x += static_cast<float>(width + 2) * size;
    }
}

}  // namespace

void draw_later() { g_later = true; }
bool draw_now() {
    if (!std::exchange(g_later, false)) return false;
    const int hands = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) / 2, 1, 12), parts = hands * 4;
    std::atomic<int> next{0};
    const auto work = [&] {
        t_drawing = true;
        for (int i; (i = next.fetch_add(1)) < parts;) {
            t_top = kTall * i / parts, t_foot = kTall * (i + 1) / parts;
            for (const auto &draw : g_noted) draw();
        }
        t_drawing = false, t_top = 0, t_foot = kTall;
    };
    std::vector<std::thread> threads;
    for (int i = 1; i < hands; ++i) threads.emplace_back(work);
    work();
    for (std::thread &t : threads) t.join();
    g_noted.clear();
    return true;
}

void box(float x0, float y0, float x1, float y1, Colour c, float alpha) {
    if (later([=] { box(x0, y0, x1, y1, c, alpha); })) return;
    const int left = static_cast<int>(std::lround(x0 * kFine)), right = static_cast<int>(std::lround(x1 * kFine));
    for (int y = std::max(static_cast<int>(std::lround(y0 * kFine)), t_top); y < std::min(static_cast<int>(std::lround(y1 * kFine)), t_foot); ++y)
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
    if (later([=, image = &from, ink = colour ? std::optional<Colour>(*colour) : std::nullopt] { put(*image, u, v, w, h, x, y, dw, dh, alpha, ink ? &*ink : nullptr); })) return;
    const int left = static_cast<int>(std::lround(x * kFine)), right = static_cast<int>(std::lround((x + dw) * kFine)), top = static_cast<int>(std::lround(y * kFine)), foot = static_cast<int>(std::lround((y + dh) * kFine));
    const bool big = static_cast<float>(right - left) > w * 1.3f && static_cast<float>(foot - top) > h * 1.3f;
    const int x0 = std::clamp(static_cast<int>(u), 0, from.w - 1), y0 = std::clamp(static_cast<int>(v), 0, from.h - 1), x1 = std::clamp(static_cast<int>(std::ceil(u + w)) - 1, x0, from.w - 1), y1 = std::clamp(static_cast<int>(std::ceil(v + h)) - 1, y0, from.h - 1);
    for (int py = std::max(top, t_top); py < std::min(foot, t_foot); ++py)
        for (int px = std::max(left, 0); px < std::min(right, kWide); ++px) {
            const float fx = std::clamp(u + (static_cast<float>(px - left) + 0.5f) / static_cast<float>(right - left) * w - 0.5f, u, u + w - 1), fy = std::clamp(v + (static_cast<float>(py - top) + 0.5f) / static_cast<float>(foot - top) * h - 0.5f, v, v + h - 1);
            const int ix = static_cast<int>(fx), iy = static_cast<int>(fy);
            float sum[4] = {};
            if (big) {  // (letters and pictures of the console's size have steps otherwise: as gs/gpu/gs.wgsl sample_smooth)
                const auto weight = [](float d) {
                    d = std::abs(d);
                    return d < 1 ? (0.8f * d - 1.45f) * d * d + 0.7666667f : d < 2 ? ((-0.2666667f * d + 1.45f) * d - 2.6f) * d + 1.5333333f : 0.0f;
                };
                for (int j = -1; j <= 2; ++j)
                    for (int i = -1; i <= 2; ++i) {
                        const std::uint32_t c = from.pixels[static_cast<std::size_t>(std::clamp(iy + j, y0, y1) * from.w + std::clamp(ix + i, x0, x1))];
                        const float a = weight(fx - static_cast<float>(ix + i)) * weight(fy - static_cast<float>(iy + j)) * static_cast<float>(c >> 24);
                        for (int k = 0; k < 3; ++k) sum[k] += a * static_cast<float>(c >> (8 * k) & 0xFF);
                        sum[3] += a;
                    }
                for (int k = 0; k < 3; ++k) sum[k] = std::clamp(sum[k], 0.0f, 255 * std::max(sum[3], 0.0f));
                sum[3] = std::min(sum[3], 255.0f);
            }
            for (int i = 0; i < 4 && !big; ++i) {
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
    if (later([=, image = &from] { put_light(*image, x, y, w, h); })) return;
    const int left = static_cast<int>(x * kFine), top = static_cast<int>(y * kFine), wide = static_cast<int>(w * kFine), tall = static_cast<int>(h * kFine);
    for (int py = std::max(0, t_top - top); py < std::min(tall, t_foot - top); ++py)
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
