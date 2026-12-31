// DW3 XL: the main menu's words and balls, cleaner than on the disc.
//
// The main menu (0x1D8660) is a ring of balls. Its words and pictures are in the menu's archive. Between reading it
// and copying it to the GS (0x1D7CE0, patch_elf.py MENU_ART_CODE) this file writes over some: every ball's word anew
// in the letters of the data base, and the ball itself without its speckle.
//
// EXIT GAME. *(gp-0x7310) = how many balls, 0x4B0660 = the kind of each (2 MUSOU, 3 FREE ... 7 OPTIONS, 8 LOAD ORIGINAL).
// LOAD ORIGINAL is there only while Dynasty Warriors 3 is not loaded, and it is loaded before the menu here: its ball stays
// (patch_elf.py) and is EXIT GAME, with the discs beside it. Its sign is set from letters of the other signs; none of them has an
// X, which is a V on top of another one turned round. Without Dynasty Warriors 3 the ball is what it was.
#include "ps2/disc.hpp"
#include "ps2/generated.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace ps2::menu_art {

namespace {

constexpr std::uint32_t kPicturesBreak = 0x001D7CE0u;  // was move s2,v0: the menu's pictures have been read
constexpr std::uint32_t kOriginalLoaded = 0x002D8170u - 0x7B44u;

// The game's files: one big one, with a table of where each is (0x24B160: 16 bytes each, the first word its sector,
// the second how many; 0x24B140 the sector the big file begins at). With ORIGINAL loaded it is the third pair of the two.
// A file of pictures is: how many, then the size of each in 16 bytes, then the pictures (TIM2).
constexpr std::uint32_t kFirstSector = 0x0024B140u, kTables = 0x0024B160u, kSecondTable = 0x002D8170u - 0x7CF8u;
constexpr std::uint32_t kLists = 2035, kAlphabetSheet = 2;  // (DATA BASE)

struct Image { int w = 0, h = 0; std::vector<std::uint32_t> pixels; };

std::uint32_t word(const std::vector<std::uint8_t> &f, std::size_t at) {
    return at + 4 <= f.size() ? static_cast<std::uint32_t>(f[at] | f[at + 1] << 8 | f[at + 2] << 16) | static_cast<std::uint32_t>(f[at + 3]) << 24 : 0;
}

std::vector<std::uint8_t> read_file(std::uint32_t number) {
    const std::uint32_t pair = ld32(kSecondTable) ? 8 : 0, entry = ld32(kTables + pair) + 16 * number;
    const std::uint32_t sectors = ld32(entry + 4);
    std::vector<std::uint8_t> out;
    if (!sectors || sectors > 8192) return out;
    out.resize(static_cast<std::size_t>(sectors) * disc::kSector);
    if (!disc::read(ld32(kFirstSector + pair) + ld32(entry), sectors, out.data())) out.clear();
    return out;
}

// One TIM2 picture with a table of colours.
Image decode(const std::vector<std::uint8_t> &f, std::size_t at) {
    Image out;
    if (word(f, at) != 0x324D4954u) return out;
    const std::size_t colour_bytes = word(f, at + 20), pixel_bytes = word(f, at + 24), pixels = at + 16 + (word(f, at + 28) & 0xFFFF), colours = pixels + pixel_bytes;
    const std::uint32_t kinds = word(f, at + 32), size = word(f, at + 36);
    const int colour_kind = static_cast<int>(kinds >> 16 & 0x3F), kind = static_cast<int>(kinds >> 24), w = static_cast<int>(size & 0xFFFF), h = static_cast<int>(size >> 16);
    const bool in_order = kinds >> 16 & 0x80;
    if ((kind != 4 && kind != 5) || w <= 0 || h <= 0 || w > 1024 || h > 1024 || colours + colour_bytes > f.size() || static_cast<std::size_t>(w * h) / (kind == 4 ? 2 : 1) > pixel_bytes) return out;
    std::array<std::uint32_t, 256> table{};
    for (std::size_t i = 0; i < 256; ++i) {
        const std::size_t from = kind == 5 && !in_order ? (i & ~std::size_t{0x18}) | (i & 8) << 1 | (i & 16) >> 1 : i;
        std::uint32_t c = 0;
        if (colour_kind == 3 && from * 4 + 4 <= colour_bytes) c = word(f, colours + from * 4);
        else if (colour_kind == 2 && from * 3 + 3 <= colour_bytes) c = static_cast<std::uint32_t>(f[colours + from * 3] | f[colours + from * 3 + 1] << 8 | f[colours + from * 3 + 2] << 16) | 0x80000000u;
        else if (colour_kind == 1 && from * 2 + 2 <= colour_bytes) {
            const std::uint32_t v = static_cast<std::uint32_t>(f[colours + from * 2] | f[colours + from * 2 + 1] << 8);
            c = (v & 31) << 3 | (v >> 5 & 31) << 11 | (v >> 10 & 31) << 19 | (v & 0x8000 ? 0x80000000u : 0);
        }
        table[i] = (c & 0xFFFFFFu) | std::min(255u, (c >> 24) * 2) << 24;
    }
    out.w = w, out.h = h;
    out.pixels.resize(static_cast<std::size_t>(w * h));
    for (std::size_t i = 0; i < out.pixels.size(); ++i) out.pixels[i] = table[kind == 5 ? f[pixels + i] : f[pixels + i / 2] >> (i & 1 ? 4 : 0) & 15];
    return out;
}

// only: those pictures, the others stay empty; none: all.
std::vector<Image> decode_all(const std::vector<std::uint8_t> &f, std::uint32_t most, std::initializer_list<std::uint32_t> only = {}) {
    std::vector<Image> out;
    const std::uint32_t count = word(f, 0);
    if (count == 0 || count > most) return out;
    std::size_t at = (count + 4) / 4 * std::size_t{16};
    for (std::uint32_t i = 0; i < count && at < f.size(); ++i) {
        out.push_back(only.size() == 0 || std::find(only.begin(), only.end(), i) != only.end() ? decode(f, at) : Image{});
        at += word(f, 4 + 4 * i) * std::size_t{16};
    }
    return out;
}

const Image &letter_sheet() {
    static Image sheet;
    if (sheet.pixels.empty())
        if (std::vector<Image> all = decode_all(read_file(kLists), 64, {kAlphabetSheet}); all.size() > kAlphabetSheet) sheet = std::move(all[kAlphabetSheet]);
    return sheet;
}

// The letters of the data base's list. 13 rows high with a soft row on either side, the last two 16.
struct Letter { float u, v, w, h; };
constexpr Letter kAlphabet[26] = {
    {285, 53, 17, 15},      {302.5f, 53, 15.5f, 15}, {318, 53, 14.5f, 15},    {341.5f, 53, 15.5f, 15}, {357.5f, 53, 14.5f, 15}, {373, 53, 14.5f, 15},    {400.5f, 53, 16, 15},
    {418, 53, 14, 15},      {434, 53, 5, 15},        {455.5f, 53, 12.5f, 15}, {469.5f, 53, 14, 15},    {484, 53, 12.5f, 15},    {282.5f, 93, 19.5f, 15}, {303.5f, 93, 15.5f, 15},
    {321, 93, 15.5f, 15},   {341.5f, 93, 15.5f, 15}, {357, 93, 17.5f, 15},    {375, 93, 15.5f, 15},    {396.5f, 93, 16.5f, 15}, {412.5f, 93, 14.8f, 15}, {427.5f, 93, 15, 15},
    {452.5f, 93, 15.7f, 15}, {468, 93, 22, 15},      {490, 93, 14.5f, 15},    {299, 130, 19, 18},      {354.5f, 130, 18, 18}};
constexpr float kGap = 1.6f, kBetween = 8;
float width_of(char c) { return kAlphabet[c - 'A'].w * (kAlphabet[c - 'A'].h > 15 ? 15.0f / 18 : 1.0f); }

float label_width(const std::string &s) {
    float w = -kGap;
    for (const char c : s) w += c == ' ' ? kBetween : width_of(c) + kGap;
    return w;
}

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

// A 16-colour picture of the archive, in the console's memory.
struct Picture {
    std::uint32_t pixels = 0, colours = 0;
    int w = 0, h = 0;
    bool in_order = false;  // (of 256 colours)
    int get(int x, int y) const { return ld8(pixels + static_cast<std::uint32_t>(y * w + x) / 2) >> (x & 1 ? 4 : 0) & 15; }
    void put(int x, int y, int v) const {
        const std::uint32_t at = pixels + static_cast<std::uint32_t>(y * w + x) / 2;
        const int old = ld8(at);
        st8(at, static_cast<std::uint8_t>(x & 1 ? (old & 0x0F) | v << 4 : (old & 0xF0) | v));
    }
    // How much of a colour shows, and which colour shows nothing.
    int weight(int v) const {
        const std::uint32_t c = ld32(colours + 4 * static_cast<std::uint32_t>(v));
        return static_cast<int>((c & 0xFF) + (c >> 8 & 0xFF) + (c >> 16 & 0xFF)) * static_cast<int>(c >> 24);
    }
    int nothing() const {
        int best = 0;
        for (int i = 1; i < 16; ++i)
            if (weight(i) < weight(best)) best = i;
        return best;
    }
};

bool find_picture(std::uint32_t archive, std::uint32_t number, int w, int h, Picture &out, int kind = 4) {
    std::uint32_t at = archive + (ld32(archive) + 4) / 4 * 16;
    for (std::uint32_t i = 0; i < number; ++i) at += ld32(archive + 4 + 4 * i) * 16;
    if (at > 0x07F00000u || ld32(at) != 0x324D4954u || ld16(at + 36) != w || ld16(at + 38) != h || ld8(at + 35) != kind) return false;
    out.w = w;
    out.h = h;
    out.in_order = ld8(at + 34) & 0x80;
    out.pixels = at + 16 + ld16(at + 28);
    out.colours = out.pixels + ld32(at + 24);
    return true;
}

// The menu's words in the letters of the data base (file 2035), light with a dark edge, slanted as the
// game's are. One to a row of the picture; all of its rows, as the colours change with them.
void write_words(const Picture &p, const std::vector<std::string> &rows) {
    constexpr float kSlant = 0.24f, kEdge = 2.1f;
    constexpr int kFineness = 3;
    // The colours: nothing, the dark edge fading in, and from the edge to the letter.
    for (std::uint32_t i = 0; i < 16; ++i) {
        const float t = i < 6 ? 0.0f : static_cast<float>(i - 5) / 10;
        const auto part = [&](float dark, float light) { return static_cast<std::uint32_t>(dark + (light - dark) * t); };
        st32(p.colours + 4 * i, part(20, 250) | part(13, 247) << 8 | part(10, 236) << 16 | std::min(i * 128 / 5, 128u) << 24);
    }
    const int tall = p.h / static_cast<int>(rows.size()), w = p.w * kFineness, h = tall * kFineness, reach = static_cast<int>(kEdge * kFineness + 1);
    for (std::size_t n = 0; n < rows.size(); ++n) {
        const float wide = label_width(rows[n]), sy = static_cast<float>(tall) / 32 * 1.3f, sx = std::min(sy * 0.92f, (static_cast<float>(p.w) - 2 * kEdge - 2 - 13 * kSlant * sy) / wide);
        std::vector<float> in(static_cast<std::size_t>(w * h));
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const float py = (static_cast<float>(y) + 0.5f) / kFineness - static_cast<float>(tall) / 2, px = (static_cast<float>(x) + 0.5f) / kFineness - static_cast<float>(p.w) / 2 + py * kSlant;
                in[static_cast<std::size_t>(y * w + x)] = std::clamp((word_cover(rows[n], px / sx + wide / 2 + 1, py / sy + 7.5f) - 0.45f) * 2.5f + 0.5f, 0.0f, 1.0f);
            }
        for (int y = 0; y < tall; ++y)
            for (int x = 0; x < p.w; ++x) {
                float face = 0, edge = 0;
                const int cx = x * kFineness + kFineness / 2, cy = y * kFineness + kFineness / 2;
                for (int dy = -reach; dy <= reach; ++dy)
                    for (int dx = -reach; dx <= reach; ++dx) {
                        if (cx + dx < 0 || cx + dx >= w || cy + dy < 0 || cy + dy >= h) continue;
                        const float v = in[static_cast<std::size_t>((cy + dy) * w + cx + dx)];
                        if (std::abs(dx) <= kFineness / 2 && std::abs(dy) <= kFineness / 2) face += v / (kFineness * kFineness);
                        edge = std::max(edge, v * std::clamp(kEdge + 0.5f - std::hypot(static_cast<float>(dx), static_cast<float>(dy)) / kFineness, 0.0f, 1.0f));
                    }
                p.put(x, static_cast<int>(n) * tall + y, face > 0.05f ? 5 + static_cast<int>(face * 10 + 0.5f) : static_cast<int>(edge * 5 + 0.5f));
            }
    }
}

// The ball: its rust without the speckle of 256 colours, and a round rim. In 256 new colours, chosen for it.
void clean_ball(const Picture &p) {
    struct Dot { std::array<float, 4> c; };
    const auto colour_at = [&](std::uint32_t i) { return p.colours + 4 * (p.in_order ? i : (i & ~0x18u) | (i & 8) << 1 | (i & 16) >> 1); };
    const std::size_t count = static_cast<std::size_t>(p.w * p.h);
    std::vector<Dot> was(count), now(count);
    int left = p.w, right = 0, top = p.h, foot = 0;
    for (int y = 0; y < p.h; ++y)
        for (int x = 0; x < p.w; ++x) {
            const std::uint32_t c = ld32(colour_at(ld8(p.pixels + static_cast<std::uint32_t>(y * p.w + x))));
            was[static_cast<std::size_t>(y * p.w + x)] = {{static_cast<float>(c & 255), static_cast<float>(c >> 8 & 255), static_cast<float>(c >> 16 & 255), static_cast<float>(c >> 24)}};
            if (c >> 24 >= 64) left = std::min(left, x), right = std::max(right, x), top = std::min(top, y), foot = std::max(foot, y);
        }
    if (right - left < p.w / 2 || foot - top < p.h / 2) return;
    const float mx = static_cast<float>(left + right) / 2, my = static_cast<float>(top + foot) / 2, rx = static_cast<float>(right - left) / 2, ry = static_cast<float>(foot - top) / 2;
    const auto from_middle = [&](float x, float y) { return std::hypot((x - mx) / rx, (y - my) / ry); };
    for (int y = 0; y < p.h; ++y)
        for (int x = 0; x < p.w; ++x) {
            Dot &to = now[static_cast<std::size_t>(y * p.w + x)];
            const float d = from_middle(static_cast<float>(x), static_cast<float>(y)), out = (d - 1) * (rx + ry) / 2;
            if (out > 1.5f) {
                to = {};
                continue;
            }
            // At the rim, the colour from a little further in.
            const float back = d > 0.97f ? 0.97f / d : 1.0f;
            const int sx = static_cast<int>(std::lround(mx + (static_cast<float>(x) - mx) * back)), sy = static_cast<int>(std::lround(my + (static_cast<float>(y) - my) * back));
            const Dot &here = was[static_cast<std::size_t>(sy * p.w + sx)];
            float sum[3] = {}, all = 0;
            for (int j = std::max(0, sy - 2); j <= std::min(p.h - 1, sy + 2); ++j)
                for (int i = std::max(0, sx - 2); i <= std::min(p.w - 1, sx + 2); ++i) {
                    if (from_middle(static_cast<float>(i), static_cast<float>(j)) > 0.985f) continue;
                    const Dot &o = was[static_cast<std::size_t>(j * p.w + i)];
                    float far = 0;
                    for (std::size_t k = 0; k < 3; ++k) far += (o.c[k] - here.c[k]) * (o.c[k] - here.c[k]);
                    const float part = std::exp(-far / (2 * 38 * 38) - static_cast<float>((i - sx) * (i - sx) + (j - sy) * (j - sy)) / (2 * 1.3f * 1.3f));
                    for (std::size_t k = 0; k < 3; ++k) sum[k] += part * o.c[k];
                    all += part;
                }
            for (std::size_t k = 0; k < 3; ++k) to.c[k] = all > 0 ? sum[k] / all : here.c[k];
            to.c[3] = 128 * std::clamp(0.5f - out, 0.0f, 1.0f);
        }
    // 256 colours: each the mean of the dots nearest to it, a few times over.
    std::vector<std::size_t> shown;
    for (std::size_t i = 0; i < count; ++i)
        if (now[i].c[3] >= 1) shown.push_back(i);
    if (shown.size() < 1024) return;
    std::sort(shown.begin(), shown.end(), [&](std::size_t a, std::size_t b) { return now[a].c[0] + now[a].c[1] + now[a].c[2] < now[b].c[0] + now[b].c[1] + now[b].c[2]; });
    std::array<Dot, 256> table{};
    for (std::size_t i = 1; i < 256; ++i) table[i] = now[shown[(i - 1) * (shown.size() - 1) / 254]];
    std::vector<std::uint8_t> which(count);
    for (int round = 0; round < 7; ++round) {
        std::array<Dot, 256> sum{};
        std::array<int, 256> n{};
        for (const std::size_t i : shown) {
            float least = 1e9f;
            for (std::size_t t = 1; t < 256; ++t) {
                float far = 0;
                for (std::size_t k = 0; k < 4; ++k) far += (table[t].c[k] - now[i].c[k]) * (table[t].c[k] - now[i].c[k]);
                if (far < least) least = far, which[i] = static_cast<std::uint8_t>(t);
            }
            for (std::size_t k = 0; k < 4; ++k) sum[which[i]].c[k] += now[i].c[k];
            ++n[which[i]];
        }
        if (round == 6) break;
        for (std::size_t t = 1; t < 256; ++t)
            if (n[t])
                for (std::size_t k = 0; k < 4; ++k) table[t].c[k] = sum[t].c[k] / static_cast<float>(n[t]);
    }
    for (std::uint32_t t = 0; t < 256; ++t) {
        const auto part = [&](std::size_t k) { return static_cast<std::uint32_t>(std::lround(table[t].c[k])); };
        st32(colour_at(t), t ? part(0) | part(1) << 8 | part(2) << 16 | part(3) << 24 : 0);
    }
    for (std::size_t i = 0; i < count; ++i) st8(p.pixels + static_cast<std::uint32_t>(i), which[i]);
}

// --- EXIT GAME's sign, from the letters of the others ---

struct Spot { int x, y, v; };
// One letter: its bright part, and that with the glow around it.
struct SignLetter {
    std::vector<Spot> face, all;
    int left = 1 << 20, right = 0, top = 1 << 20, bottom = 0;
};

// The letters of a word in rows y0 .. y1 of a picture, from left to right.
std::vector<SignLetter> sign_letters(const Picture &p, int y0, int y1, int edge) {
    int most = 0;
    for (int i = 0; i < 16; ++i) most = std::max(most, p.weight(i));
    const auto bright = [&](int x, int y) { return p.weight(p.get(x, y)) * 100 >= most * 84; };
    const auto cell = [&](int x, int y) { return static_cast<std::size_t>(y * p.w + x); };
    std::vector<char> seen(cell(0, p.h));
    std::vector<SignLetter> out;
    for (int x0 = 0; x0 < p.w; ++x0)
        for (int from = y0; from < y1; ++from) {
            if (seen[cell(x0, from)] || !bright(x0, from)) continue;
            SignLetter l;
            std::vector<std::pair<int, int>> open{{x0, from}};
            seen[cell(x0, from)] = 1;
            while (!open.empty()) {
                const auto [x, y] = open.back();
                open.pop_back();
                l.face.push_back({x, y, p.get(x, y)});
                l.left = std::min(l.left, x), l.right = std::max(l.right, x), l.top = std::min(l.top, y), l.bottom = std::max(l.bottom, y);
                for (int ny = std::max(y0, y - 1); ny <= std::min(y1 - 1, y + 1); ++ny)
                    for (int nx = std::max(0, x - 1); nx <= std::min(p.w - 1, x + 1); ++nx)
                        if (!seen[cell(nx, ny)] && bright(nx, ny)) seen[cell(nx, ny)] = 1, open.push_back({nx, ny});
            }
            if (l.face.size() < 12) continue;
            std::vector<char> in(cell(0, p.h));
            for (const Spot &s : l.face)
                for (int dy = -edge; dy <= edge; ++dy)
                    for (int dx = -edge; dx <= edge; ++dx)
                        if (s.x + dx >= 0 && s.x + dx < p.w && s.y + dy >= 0 && s.y + dy < p.h && dx * dx + dy * dy <= edge * edge + 1) in[cell(s.x + dx, s.y + dy)] = 1;
            for (int y = 0; y < p.h; ++y)
                for (int x = 0; x < p.w; ++x)
                    if (in[cell(x, y)]) l.all.push_back({x, y, p.get(x, y)});
            out.push_back(std::move(l));
        }
    std::sort(out.begin(), out.end(), [](const SignLetter &a, const SignLetter &b) { return a.left + a.right < b.left + b.right; });
    return out;
}

// An X: a V half as high, and below it the same one turned round.
SignLetter letter_x(const Picture &p, const SignLetter &v) {
    SignLetter out;
    const int x0 = v.left - 4, y0 = v.top - 4, w = v.right - v.left + 9, tall = v.bottom - v.top + 1, h = tall + 8;
    std::vector<int> was(static_cast<std::size_t>(w * h), p.nothing());
    for (const Spot &s : v.all)
        if (s.x >= x0 && s.x < x0 + w && s.y >= y0 && s.y < y0 + h) was[static_cast<std::size_t>((s.y - y0) * w + s.x - x0)] = s.v;
    // (how far the foot of the V is from its middle: with it on the turning point the strokes go through)
    double foot = 0;
    int n = 0;
    for (const Spot &s : v.face)
        if (s.y > v.bottom - 4) foot += s.x, ++n;
    const double fx = n ? foot / n - x0 : w / 2.0, half = tall / 2.0;
    const auto at = [&](double x, double y) {   // the brighter of the two there; y from the middle, upwards below 0
        const auto of = [&](double px, double from) {   // from: above the foot, 0 at it
            const double py = 4 + tall - 0.5 - from * 1.92;
            const int ix = static_cast<int>(std::lround(px)), iy = static_cast<int>(std::lround(py));
            return ix < 0 || iy < 0 || ix >= w || iy >= h ? p.nothing() : was[static_cast<std::size_t>(iy * w + ix)];
        };
        const int a = of(fx + x, -y), b = of(fx - x, y);
        return p.weight(a) >= p.weight(b) ? a : b;
    };
    for (int y = -static_cast<int>(half) - 4; y <= static_cast<int>(half) + 4; ++y)
        for (int x = -w; x <= w; ++x) {
            const int c = at(x, y);
            if (p.weight(c) == p.weight(p.nothing())) continue;
            const Spot s{x + w, y + static_cast<int>(half) + 4, c};
            out.all.push_back(s);
        }
    int most = 0;
    for (int i = 0; i < 16; ++i) most = std::max(most, p.weight(i));
    for (const Spot &s : out.all)
        if (p.weight(s.v) * 100 >= most * 84) out.face.push_back(s), out.left = std::min(out.left, s.x), out.right = std::max(out.right, s.x), out.top = std::min(out.top, s.y), out.bottom = std::max(out.bottom, s.y);
    return out;
}

// How far right of a letter the next one goes: the slanted faces are `gap` apart where they are closest.
int advance(const SignLetter &a, const SignLetter &b, int gap) {
    int by = -1000;
    for (const Spot &p : a.face)
        for (const Spot &q : b.face)
            if (std::abs((p.y - a.bottom) - (q.y - b.bottom)) <= 1) by = std::max(by, p.x - q.x + gap + 1);
    return by;
}

// A word set from letters, its middle at x and its foot on row y, in rows y0 .. y1.
void set_word(const Picture &p, const std::vector<SignLetter> &letters, int gap, int x, int y, int y0, int y1) {
    std::vector<int> at{0};
    for (std::size_t i = 1; i < letters.size(); ++i) at.push_back(at.back() + advance(letters[i - 1], letters[i], gap));
    const int middle = (letters.front().left + letters.back().right + at.back()) / 2;
    for (std::size_t i = 0; i < letters.size(); ++i)
        for (const Spot &s : letters[i].all) {
            const int px = s.x + at[i] + x - middle, py = s.y + y - letters[i].bottom;
            if (px >= 0 && px < p.w && py >= y0 && py < y1 && p.weight(s.v) > p.weight(p.get(px, py))) p.put(px, py, s.v);
        }
}

void write_sign(const Picture &p) {
    constexpr int kTall = 112, kEdge = 4;
    const auto line = [&](int sign, int from, int to) { return sign_letters(p, sign * kTall + from, sign * kTall + to, kEdge); };
    const auto free = line(2, 14, 55), versus = line(3, 14, 55), mode = line(2, 58, 98), options = line(6, 14, 98), data = line(5, 14, 98), original = line(7, 58, 98);
    if (free.size() != 4 || versus.size() != 6 || mode.size() != 4 || options.size() != 7 || data.size() != 8 || original.size() != 7) {  // (its last A and L touch)
        std::fprintf(stderr, "[menu] the sign's letters were not found (%zu %zu %zu %zu %zu %zu)\n", free.size(), versus.size(), mode.size(), options.size(), data.size(), original.size());
        return;
    }
    const std::vector<SignLetter> exit{free[2], letter_x(p, versus[0]), options[3], options[2]}, game{original[3], data[1], mode[0], mode[3]};
    const int none = p.nothing();
    for (int y = 7 * kTall; y < 8 * kTall; ++y)
        for (int x = 0; x < p.w; ++x) p.put(x, y, none);
    set_word(p, exit, 6, 212, versus[0].bottom + 4 * kTall, 7 * kTall, 8 * kTall);
    set_word(p, game, 3, 212, mode[0].bottom + 5 * kTall, 7 * kTall, 8 * kTall);
}

// --- EXIT GAME's question ---

constexpr std::uint32_t kInputBreak = 0x001D869Cu;     // was ld v0,-0x7838(gp): once a picture, while the menu waits
constexpr std::uint32_t kGp = 0x002D8170u, kPressed = kGp - 0x7838u, kHeld = kGp - 0x7830u, kAgain = kGp - 0x7840u, kIdle = kGp - 0x730Cu;
constexpr std::uint32_t kKinds = 0x004B0660u, kExit = 8, kSound = 0x0016D080u, kSentinel = 0x0A7FFFE0u;
int g_asked = -1;   // 0: NO is chosen, 1: YES

void sound(const Cpu &c, std::uint32_t id) {
    static Cpu w;
    w = c;
    w.budget = 0x40000000;
    set32(w.r[4], id), set32(w.r[5], 0x7Fu), set32(w.r[29], (c.r[29].w[0] - 0x100u) & ~15u), set32(w.r[31], kSentinel);
    w.pc = kSound;
    while (w.pc != kSentinel) {
        if (w.pc & kUnwind) return halt("the main menu left the translated code");
        dispatch(w, 0, 0);
    }
}

void ask(int chosen) {
    g_asked = chosen;
    if (g_options.on_ask_exit) g_options.on_ask_exit(chosen);
}

void menu_input(Cpu &c) {
    constexpr std::uint64_t kSides = 0xA0, kUpDown = 0x50, kStart = 8, kTriangle = 0x1000, kCross = 0x4000;
    const std::uint64_t pressed = ld64(kPressed), again = ld64(kAgain);
    const bool here = ld32(kOriginalLoaded) && ld32(kKinds + 4 * c.r[16].w[0]) == kExit;
    if (g_asked < 0 && here && (pressed & (kCross | kStart))) {
        sound(c, 2), ask(0);
    } else if (g_asked >= 0) {
        if (!here) ask(-1);
        else if (pressed & kTriangle) sound(c, 4), ask(-1);
        else if (pressed & (kCross | kStart)) {
            if (g_asked == 1) halt("Exit");
            sound(c, g_asked ? 3 : 4), ask(-1);
        } else if (again & (kSides | kUpDown)) sound(c, 1), ask(g_asked ^ 1);
    } else {
        return;
    }
    st64(kPressed, 0), st64(kHeld, 0), st64(kAgain, 0);
    st32(kIdle, 0);   // (left alone, the menu goes back to the title)
}

void write_menu_pictures(std::uint32_t archive) {
    if (archive < 0x00100000u || archive > 0x07000000u || (archive & 15) || ld32(archive) != 24 || letter_sheet().pixels.empty()) return;
    // (all of the balls' words, and those of the smaller menus after them)
    Picture p;
    if (!find_picture(archive, 8, 160, 288, p)) return;
    write_words(p, {"CONTINUE", "CONTINUE", "MUSOU", "FREE", "VS", "CHALLENGE", "DATA BASE", "OPTIONS", "EXIT GAME"});
    if (find_picture(archive, 21, 288, 96, p)) write_words(p, {"NEW GAME", "LOAD GAME"});
    if (find_picture(archive, 22, 288, 96, p)) write_words(p, {"XTREME", "ORIGINAL"});
    if (find_picture(archive, 23, 288, 96, p)) write_words(p, {"NORMAL BODYGUARD", "WARRIOR BODYGUARD"});
    if (find_picture(archive, 7, 160, 160, p, 5)) clean_ball(p);
    if (find_picture(archive, 5, 368, 896, p)) write_sign(p);
}

}  // namespace

bool on_break(Cpu &c, std::uint32_t pc) {
    if (pc == kInputBreak) {
        if (&c == &g_cpu) menu_input(c);
        c.r[2].d[0] = ld64(kPressed);
        return true;
    }
    if (pc != kPicturesBreak) return false;
    c.r[18].d[0] = c.r[2].d[0];
    if (ld32(kOriginalLoaded)) write_menu_pictures(c.r[2].w[0]);
    return true;
}

}  // namespace ps2::menu_art
