// DW3 XL: EMPIRES in the main menu (dw3_empires.cpp has the mode itself).
//
// The main menu (0x1D8660) is a ring of balls. *(gp-0x7310) = how many, 0x4B0660 = the kind of each
// (2 MUSOU, 3 FREE ... 7 OPTIONS, 8 LOAD ORIGINAL). LOAD ORIGINAL only shows while Dynasty Warriors 3
// is not loaded; it is loaded before the menu here, so patch_elf.py (EMPIRES_CODE) always puts that
// ball on the ring, and it is EMPIRES. Without Dynasty Warriors 3 it stays LOAD ORIGINAL.
//
// Its words and pictures are in the menu's archive. Between reading it and copying it to the GS (0x1D7CE0) this file
// writes over some: every ball's word anew in the letters of the data base, the ball itself without its speckle, and
// for kind 8 the title (from letters of the other titles of the player's own game) and the figure, drawn here.
#include "dw3_empires.hpp"
#include "ps2/empires.hpp"
#include "ps2/memory.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>

namespace ps2::empires {

namespace {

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

struct Spot { int x, y, v; };
// One letter: its bright part, and that with the edge around it.
struct Letter {
    std::vector<Spot> face, all;
    int left = 1 << 20, right = 0, top = 1 << 20, bottom = 0;
};

// The letters of a word in rows y0 .. y1 of a picture, from left to right.
std::vector<Letter> letters(const Picture &p, int y0, int y1, int edge) {
    int most = 0;
    for (int i = 0; i < 16; ++i) most = std::max(most, p.weight(i));
    const auto bright = [&](int x, int y) { return p.weight(p.get(x, y)) * 100 >= most * 84; };
    const auto cell = [&](int x, int y) { return static_cast<std::size_t>(y * p.w + x); };
    std::vector<char> seen(cell(0, p.h));
    std::vector<Letter> out;
    for (int x0 = 0; x0 < p.w; ++x0)
        for (int from = y0; from < y1; ++from) {
            if (seen[cell(x0, from)] || !bright(x0, from)) continue;
            Letter l;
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
    std::sort(out.begin(), out.end(), [](const Letter &a, const Letter &b) { return a.left + a.right < b.left + b.right; });
    return out;
}

// How far right of a letter the next one goes: the slanted faces are `gap` apart where they are closest.
int advance(const Letter &a, const Letter &b, int gap) {
    int by = -1000;
    for (const Spot &p : a.face)
        for (const Spot &q : b.face)
            if (std::abs((p.y - a.bottom) - (q.y - b.bottom)) <= 1) by = std::max(by, p.x - q.x + gap + 1);
    return by;
}

void stamp(const Picture &p, const Letter &l, int dx, int dy, int y0, int y1) {
    for (const Spot &s : l.all) {
        const int x = s.x + dx, y = s.y + dy;
        if (x >= 0 && x < p.w && y >= y0 && y < y1 && p.weight(s.v) > p.weight(p.get(x, y))) p.put(x, y, s.v);
    }
}

// A word set from letters, its middle at x and its foot on row y.
void set_word(const Picture &p, const std::vector<Letter> &word, int gap, int x, int y, int y0, int y1) {
    std::vector<int> at{0};
    for (std::size_t i = 1; i < word.size(); ++i) at.push_back(at.back() + advance(word[i - 1], word[i], gap));
    const int middle = (word.front().left + word.back().right + at.back()) / 2;
    for (std::size_t i = 0; i < word.size(); ++i) {
        // A round letter is higher than the straight ones: it goes over the line at the top and at the foot alike.
        const int over = std::max(0, (word[i].bottom - word[i].top) - (word.front().bottom - word.front().top));
        stamp(p, word[i], at[i] + x - middle, y - word[i].bottom + (over + 1) / 2, y0, y1);
    }
}

// The edge around a set word, anew: letters bring theirs along cut off where they were, and beside each other that is
// ragged. How it fades with the way from the letter's own bright part is learned from a word of the game's (from .. to).
void even_edge(const Picture &p, int y0, int y1, int from, int to, int reach) {
    int most = 0;
    for (int i = 0; i < 16; ++i) most = std::max(most, p.weight(i));
    const auto bright = [&](int x, int y) { return p.weight(p.get(x, y)) * 100 >= most * 84; };
    const auto way = [&](int x, int y, int first, int end) {  // squared, to the nearest bright place
        int least = 1 << 20;
        for (int dy = -reach; dy <= reach; ++dy)
            for (int dx = -reach; dx <= reach; ++dx)
                if (x + dx >= 0 && x + dx < p.w && y + dy >= first && y + dy < end && dx * dx + dy * dy < least && bright(x + dx, y + dy)) least = dx * dx + dy * dy;
        return least;
    };
    const int none = p.nothing(), far = reach * reach + 1;
    std::vector<long long> sum(static_cast<std::size_t>(far) + 1), n(sum.size());
    for (int y = from; y < to; ++y)
        for (int x = 0; x < p.w; ++x)
            if (const int d = way(x, y, from, to); d > 0 && d <= far) sum[static_cast<std::size_t>(d)] += p.weight(p.get(x, y)), ++n[static_cast<std::size_t>(d)];
    std::vector<int> shade(sum.size(), none);
    for (std::size_t d = 1; d < sum.size(); ++d) {
        if (!n[d]) continue;
        const long long want = sum[d] / n[d];
        for (int i = 0; i < 16; ++i)
            if (std::llabs(p.weight(i) - want) < std::llabs(p.weight(shade[d]) - want)) shade[d] = i;
    }
    std::vector<int> now;
    for (int y = y0; y < y1; ++y)
        for (int x = 0; x < p.w; ++x) {
            const int d = way(x, y, y0, y1), v = p.get(x, y);
            now.push_back(d == 0 ? v : d <= 2 && p.weight(v) > p.weight(shade[static_cast<std::size_t>(d)]) ? v : d <= far ? shade[static_cast<std::size_t>(d)] : none);
        }
    for (int y = y0; y < y1; ++y)
        for (int x = 0; x < p.w; ++x) p.put(x, y, now[static_cast<std::size_t>((y - y0) * p.w + x)]);
}

void clear(const Picture &p, int y0, int y1) {
    const int none = p.nothing();
    for (int y = y0; y < y1; ++y)
        for (int x = 0; x < p.w; ++x) p.put(x, y, none);
}

// The menu's words in the letters of the data base (dw3_empires_panels.cpp), light with a dark edge, slanted as the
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
        const float wide = label_width(rows[n], 1), sy = static_cast<float>(tall) / 32 * 1.3f, sx = std::min(sy * 0.92f, (static_cast<float>(p.w) - 2 * kEdge - 2 - 13 * kSlant * sy) / wide);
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

// The figure beside the title: the gate of a walled city, with banners.
bool in_gate(float x, float y) {
    y += 36;  // (its foot goes behind the title's box)
    const float dx = std::abs(x - 128);
    const auto roof = [&](float top, float foot, float ridge, float reach) {
        if (y < top || y > foot) return false;
        const float t = (y - top) / (foot - top), out = ridge + reach, tip = std::max(0.0f, dx - 0.6f * out) / (0.4f * out);
        return dx < ridge + reach * std::pow(t, 1.7f) && y < foot - 9 * tip * tip;
    };
    const auto storey = [&](float half, float top, float foot) {
        if (dx > half || y < top || y > foot) return false;
        return y < top + 6 || y > foot - 4 || std::fmod(dx + 6, 17.0f) < 7;  // posts between the beam and the floor
    };
    const auto banner = [&](float pole) {
        if (x >= pole - 1.5f && x < pole + 1.5f && y > 104 && y < 212) return true;
        const float along = (x - pole) / 34, wave = 3.5f * std::sin(along * 5.5f);
        return along > 0 && along < 1 - 0.18f * std::abs(std::sin((y - 108) * 0.17f)) && y > 108 + wave && y < 146 + wave - 6 * along;
    };
    if (banner(30) || banner(206)) return true;
    if (dx < 20 && y > 73 && y < 80) return true;
    if (dx > 14 && dx < 20 && y > 66 && y < 80) return true;
    if (roof(78, 112, 16, 48) || storey(35, 110, 138) || roof(134, 168, 40, 54) || storey(62, 166, 202)) return true;
    const float wall = 92 + (y - 202) * 0.12f;
    if (y >= 202 && y < 292 && dx < wall) return !(dx < 18 && (y > 250 || dx * dx + (y - 250) * (y - 250) < 18 * 18));
    return y >= 192 && y < 203 && dx < 92 && std::fmod(x + 200, 15.0f) < 9;
}

void draw_figure(const Picture &p) {
    for (std::uint32_t i = 0; i < 16; ++i) st32(p.colours + 4 * i, 0x00F8F8F8u | (i * 128 / 15) << 24);
    for (int y = 0; y < p.h; ++y)
        for (int x = 0; x < p.w; ++x) {
            int n = 0;
            for (int k = 0; k < 16; ++k) n += in_gate(static_cast<float>(x) + (static_cast<float>(k % 4) + 0.5f) / 4, static_cast<float>(y) + (static_cast<float>(k / 4) + 0.5f) / 4);
            p.put(x, y, n * 15 / 16);
        }
}

}  // namespace

void write_menu_pictures(std::uint32_t archive) {
    if (archive < 0x00100000u || archive > 0x07000000u || (archive & 15) || ld32(archive) != 24) return;
    Picture words, titles, figure;
    if (!find_picture(archive, 8, 160, 288, words) || !find_picture(archive, 5, 368, 896, titles) || !find_picture(archive, 20, 256, 320, figure)) return;
    // (all of the balls' words, and those of the smaller menus after them)
    if (load_art() && !letter_sheet().pixels.empty()) {
        write_words(words, {"CONTINUE", "CONTINUE", "MUSOU", "FREE", "VS", "CHALLENGE", "DATA BASE", "OPTIONS", "EMPIRES"});
        Picture more;
        if (find_picture(archive, 21, 288, 96, more)) write_words(more, {"NEW GAME", "LOAD GAME"});
        if (find_picture(archive, 22, 288, 96, more)) write_words(more, {"XTREME", "ORIGINAL"});
        if (find_picture(archive, 23, 288, 96, more)) write_words(more, {"NORMAL BODYGUARD", "WARRIOR BODYGUARD"});
        if (find_picture(archive, 7, 160, 160, more, 5)) clean_ball(more);
    }
    const auto mode = letters(titles, 2 * 112 + 58, 2 * 112 + 98, 4), big = letters(titles, 6 * 112 + 14, 6 * 112 + 98, 4);
    const auto vs = letters(titles, 3 * 112 + 14, 3 * 112 + 55, 4), first = letters(titles, 112 + 14, 112 + 55, 4);
    if (vs.size() == 6 && first.size() == 5 && mode.size() == 4 && big.size() == 7) {
        clear(titles, 7 * 112, 8 * 112);
        set_word(titles, {vs[1], first[0], big[1], big[3], vs[2], vs[1], vs[3]}, 3, 212, vs[1].bottom + 4 * 112, 7 * 112, 8 * 112);
        for (const Letter &l : mode) stamp(titles, l, 0, 5 * 112, 7 * 112, 8 * 112);
        even_edge(titles, 7 * 112, 8 * 112, 2 * 112 + 54, 2 * 112 + 104, 5);
    } else std::fprintf(stderr, "[emp] the title's letters were not found (%zu %zu %zu %zu)\n", vs.size(), mode.size(), big.size(), first.size());
    draw_figure(figure);
}

}  // namespace ps2::empires
