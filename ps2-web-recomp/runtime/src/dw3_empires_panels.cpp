// DW3 XL, Empires Mode: windows, buttons and headings made of the pictures of the game's own menus (the options and
// the data base), so that both look alike. Everything is read from the player's disc (dw3_empires_art.cpp).
#include "dw3_empires.hpp"

#include <algorithm>
#include <cmath>
#include <map>

namespace ps2::empires {

namespace {

constexpr Colour kInk{240, 234, 214}, kUnder{20, 11, 32}, kLit{255, 214, 0};

// The middle of a picture's piece as big as it takes, its corners as they are.
void stretched(const Image &from, float u, float v, float w, float h, float corner, float x0, float y0, float x1, float y1) {
    const float c = std::min({corner, (x1 - x0) / 2, (y1 - y0) / 2});
    const float us[] = {u, u + corner, u + w - corner}, ws[] = {corner, w - 2 * corner, corner}, xs[] = {x0, x0 + c, x1 - c, x1};
    const float vs[] = {v, v + corner, v + h - corner}, hs[] = {corner, h - 2 * corner, corner}, ys[] = {y0, y0 + c, y1 - c, y1};
    for (int j = 0; j < 3; ++j)
        for (int i = 0; i < 3; ++i)
            if ((i != 1 || j != 1) && xs[i + 1] > xs[i] && ys[j + 1] > ys[j]) put(from, us[i], vs[j], ws[i], hs[j], xs[i], ys[j], xs[i + 1] - xs[i], ys[j + 1] - ys[j]);
    if (from.pixels.empty() || xs[2] <= xs[1] || ys[2] <= ys[1]) return;
    const std::uint32_t m = from.pixels[static_cast<std::size_t>(static_cast<int>(v + h / 2) * from.w + static_cast<int>(u + w / 2))];  // (the middle is of one colour)
    box(xs[1], ys[1], xs[2], ys[2], {static_cast<int>(m & 255), static_cast<int>(m >> 8 & 255), static_cast<int>(m >> 16 & 255)}, static_cast<float>(m >> 24) / 255);
}
void frame_around(float x0, float y0, float x1, float y1) { stretched(frames(), 271, 289, 192, 33, 9, x0, y0, x1, y1); }
void light_around(float x0, float y0, float x1, float y1) { stretched(lights(), 5, 325, 181, 25, 9, x0, y0, x1, y1); }

// The letters of the data base's list. 13 rows high with a soft row on either side, the last two 16.
struct Letter { float u, v, w, h; };
constexpr Letter kAlphabet[26] = {
    {285, 53, 17, 15},      {302.5f, 53, 15.5f, 15}, {318, 53, 14.5f, 15},    {341.5f, 53, 15.5f, 15}, {357.5f, 53, 14.5f, 15}, {373, 53, 14.5f, 15},    {400.5f, 53, 16, 15},
    {418, 53, 14, 15},      {434, 53, 5, 15},        {455.5f, 53, 12.5f, 15}, {469.5f, 53, 14, 15},    {484, 53, 12.5f, 15},    {282.5f, 93, 19.5f, 15}, {303.5f, 93, 15.5f, 15},
    {321, 93, 15.5f, 15},   {341.5f, 93, 15.5f, 15}, {357, 93, 17.5f, 15},    {375, 93, 15.5f, 15},    {396.5f, 93, 16.5f, 15}, {412.5f, 93, 14.8f, 15}, {427.5f, 93, 15, 15},
    {452.5f, 93, 15.7f, 15}, {468, 93, 22, 15},      {490, 93, 14.5f, 15},    {299, 130, 19, 18},      {354.5f, 130, 18, 18}};
constexpr float kGap = 1.6f, kBetween = 8;
float width_of(char c) { return kAlphabet[c - 'A'].w * (kAlphabet[c - 'A'].h > 15 ? 15.0f / 18 : 1.0f); }
bool has_letters(const std::string &s) {
    return !letter_sheet().pixels.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c == ' ' || (c >= 'A' && c <= 'Z'); });
}

}  // namespace

float label_width(const std::string &s, float size) {
    if (!has_letters(s)) return text_width(s, size * 0.9f);
    float w = -kGap;
    for (const char c : s) w += c == ' ' ? kBetween : width_of(c) + kGap;
    return w * size;
}
void label(float x, float y, const std::string &s, float size, Colour c) {
    if (!has_letters(s)) return text(x, y - 4 * size, s, size * 0.9f, c);
    const Colour black{0, 0, 0};
    for (int pass = 0; pass < 2; ++pass) {  // its shadow first
        float at = x + (pass ? 0.0f : 1.2f * size);
        const float top = y + (pass ? 0.0f : 1.4f * size);
        for (const char ch : s) {
            if (ch == ' ') {
                at += kBetween * size;
                continue;
            }
            const Letter &l = kAlphabet[ch - 'A'];
            const float w = width_of(ch) * size;
            put(letter_sheet(), l.u, l.v, l.w, l.h, at, top - size, w, 15 * size, pass ? 1.0f : 0.8f, pass ? &c : &black);
            at += w + kGap * size;
        }
    }
}
void label_centred(float x, float y, const std::string &s, float size, Colour c) { label(x - label_width(s, size) / 2, y, s, size, c); }

// How much of a word is at a place of it, in the sheet's pixels: its capitals stand in rows 1 to 14.
float word_cover(const std::string &word, float px, float py) {
    const Image &sheet = letter_sheet();
    if (sheet.pixels.empty()) return 0;
    const auto weight = [](float d) { d = std::abs(d); return d < 1 ? (0.8f * d - 1.45f) * d * d + 0.7666667f : d < 2 ? ((-0.2666667f * d + 1.45f) * d - 2.6f) * d + 1.5333333f : 0.0f; };
    float at = 1, most = 0;
    for (const char c : word) {
        if (c == ' ') {
            at += kBetween;
            continue;
        }
        const Letter &l = kAlphabet[c - 'A'];
        const float tall = l.h > 15 ? 18.0f / 15 : 1.0f;  // (Y and Z are bigger in the sheet)
        if (const float in = (px - at) * tall; in >= -1 && in < l.w + 1) {
            const float u = l.u + in - 0.5f, v = l.v + py * tall - 0.5f;
            const int iu = static_cast<int>(std::floor(u)), iv = static_cast<int>(std::floor(v));
            float sum = 0;
            for (int j = -1; j <= 2; ++j)
                for (int i = -1; i <= 2; ++i) {
                    const int sx = iu + i, sy = iv + j;
                    if (static_cast<float>(sx) + 0.5f < l.u || static_cast<float>(sx) + 0.5f > l.u + l.w || static_cast<float>(sy) < l.v || static_cast<float>(sy) >= l.v + l.h) continue;
                    sum += weight(u - static_cast<float>(sx)) * weight(v - static_cast<float>(sy)) * static_cast<float>(sheet.pixels[static_cast<std::size_t>(sy * sheet.w + sx)] >> 24) / 255;
                }
            most = std::max(most, sum);
        }
        at += width_of(c) + kGap;
    }
    return most;
}

// The sign at the top: EMPIRES in the same letters, slanted as its frame is, with clear edges at any size.
void sign(float x, float y, float w, float h) {
    put(plate(), 0, 0, 248, 56, x, y, w, h);
    const Image &sheet = letter_sheet();
    if (sheet.pixels.empty()) return;
    static const std::string kWord = "EMPIRES";
    const float size = h * 0.36f / 13, fine = size * kFine;  // (fine pixels to one of the sheet)
    constexpr float kSlant = 0.24f;
    static std::map<int, Image> made;
    Image &word = made[static_cast<int>(std::lround(h * 100))];
    if (word.pixels.empty()) {
        const float wide = label_width(kWord, 1) + 15 * kSlant + 4;
        word.w = static_cast<int>(wide * fine), word.h = static_cast<int>(17 * fine);
        word.pixels.assign(static_cast<std::size_t>(word.w * word.h), 0);
        const auto cover = [&](float px, float py) {
            const float sum = word_cover(kWord, px, py);
            return sum > 0.02f ? std::clamp((sum - 0.45f) * fine * 0.5f + 0.5f, 0.0f, 1.0f) : 0.0f;
        };
        for (int py = 0; py < word.h; ++py)
            for (int px = 0; px < word.w; ++px) {
                const float v = (static_cast<float>(py) + 0.5f) / fine, u = (static_cast<float>(px) + 0.5f) / fine - (15 - v) * kSlant;
                const float ink = cover(u, v), under = 0.85f * cover(u - 1.1f, v - 1.2f) * (1 - ink), all = ink + under;  // (its shadow)
                if (all <= 0) continue;
                const auto part = [&](float c) { return static_cast<std::uint32_t>(c * ink / all); };
                word.pixels[static_cast<std::size_t>(py * word.w + px)] = part(244) | part(240) << 8 | part(228) << 16 | static_cast<std::uint32_t>(all * 255) << 24;
            }
    }
    const float ww = static_cast<float>(word.w) / kFine, wh = static_cast<float>(word.h) / kFine;
    const float left = std::round((x + (w - ww) / 2) * kFine) / kFine, top = std::round((y + h / 2 - 7.5f * size) * kFine) / kFine;
    put(word, 0, 0, static_cast<float>(word.w), static_cast<float>(word.h), left, top, ww, wh);
}

// The dark window in its red frame.
void window(float x0, float y0, float x1, float y1) {
    box(x0, y0, x1, y1, {12, 7, 20}, 0.97f);
    frame_around(x0 - 4, y0 - 4, x1 + 4, y1 + 4);
}
// The yellow light around what is chosen.
void chosen_row(float x0, float y0, float x1, float y1) {
    box(x0 + 2, y0 + 2, x1 - 2, y1 - 2, {110, 14, 20}, 0.42f);
    light_around(x0, y0, x1, y1);
}
// A small framed field, lit or not.
void field(float x0, float y0, float x1, float y1, bool lit) {
    box(x0 + 3, y0 + 3, x1 - 3, y1 - 3, kUnder, 0.6f);
    frame_around(x0, y0, x1, y1);
    if (lit) light_around(x0 + 3, y0 + 3, x1 - 3, y1 - 3);
}
// A button of a menu: from the screen's left edge to its round end.
void menu_button(float y, float right, float tall, const std::string &name, bool lit, Colour c) {
    const float size = tall / 60, cap = 36 * size;
    const auto draw = [&](const Image &from) {
        put(from, 4, 0, 16, 64, 0, y - 2 * size, right - cap, 64 * size);
        put(from, 284, 0, 36, 64, right - cap, y - 2 * size, cap, 64 * size);
    };
    draw(big_buttons());
    if (lit) draw(big_light());
    const float s = tall / 34 * 0.92f;
    label(right - cap * 0.75f - label_width(name, s), y + tall / 2 - 6.5f * s, name, s, c);
}
void tick_box(float x, float y, bool on, bool can) {
    box(x, y, x + 16, y + 16, can ? Colour{200, 160, 40} : Colour{80, 70, 70}), box(x + 1.7f, y + 1.7f, x + 14.3f, y + 14.3f, {16, 9, 24});
    if (on) line(x + 3, y + 8, x + 7, y + 13, 2.2f, kLit), line(x + 7, y + 13, x + 14, y + 1, 2.2f, kLit);
}

// The rusty wall behind the menus.
void wall_behind() {
    static std::vector<std::uint32_t> made;
    const bool waited = draw_now();
    if (made.empty()) {
        g_picture.assign(static_cast<std::size_t>(kWide * kTall), 0xFF000000u);
        draw_later(), put(wall(), 0, 0, 640, 448, 0, 0, 640, 448), draw_now();
        if (!wall().pixels.empty()) made = g_picture;
    } else g_picture = made;
    if (waited) draw_later();
}
// The dark strip the buttons stand on, soft above and below.
void foot(float top, float bottom) {
    for (int i = 0; i < static_cast<int>((bottom - top) * kFine); ++i) {
        const float y = top + static_cast<float>(i) / kFine, below = bottom >= 447 ? 1.0f : (bottom - y) / 4;
        box(0, y, 640, y + 1.0f / kFine, kUnder, (bottom >= 447 ? 0.88f : 0.97f) * std::min({(y - top) / 4, below, 1.0f}));
    }
}

// A button's picture and what it does.
void button(float &x, float y, char which, const std::string &what) {
    if (which == 's') {  // (the game has no picture of SELECT)
        const float w = text_width("SELECT", 0.5f) + 8;
        box(x, y + 4, x + w, y + 16, {70, 66, 80});
        text(x + 4, y + 4, "SELECT", 0.5f, kInk);
        x += w + 5;
    } else if (which == 'S') {  // two pictures side by side
        put(button_picture(9), 4, 0, 20, 24, x, y, 16.7f, 20), put(button_picture(10), 0, 0, 22, 24, x + 16.7f, y, 18.3f, 20);
        x += 38;
    } else {
        const int n = which == '+' ? 6 : which == 'o' ? 0 : which == 'x' ? 1 : which == 'q' ? 3 : which == 'L' ? 7 : which == 'R' ? 8 : 2;
        put(button_picture(n), 0, 0, 24, 24, x - 1, y + 0.5f, 19, 19);
        x += which == 'L' ? 19 : 21;
    }
    if (what.empty()) return;
    text(x, y + 1, what, 0.7f, kInk);
    x += text_width(what, 0.7f) + 16;
}
// "Cross: Pick up     L1 R1: Next officer" as the buttons' pictures.
void buttons_in(float x, float y, const std::string &all) {
    for (std::size_t at = 0; at < all.size();) {
        std::size_t end = all.find("     ", at);
        if (end == std::string::npos) end = all.size();
        const std::string one = all.substr(at, end - at);
        const std::size_t colon = one.find(": ");
        const std::string name = one.substr(0, colon == std::string::npos ? 0 : colon), what = colon == std::string::npos ? one : one.substr(colon + 2);
        if (name == "L1 R1") button(x, y, 'L', ""), button(x, y, 'R', what);
        else if (name.empty()) text(x, y + 1, one, 0.72f, kInk), x += text_width(one, 0.72f) + 16;
        else button(x, y, name == "Cross" ? 'x' : name == "Triangle" ? 't' : name == "Square" ? 'q' : name == "Circle" ? 'o' : 's', what);
        at = end;
        while (at < all.size() && all[at] == ' ') ++at;
    }
}

}  // namespace ps2::empires
