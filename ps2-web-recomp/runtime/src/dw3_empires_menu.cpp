// DW3 XL: EMPIRES in the main menu (dw3_empires.cpp has the mode itself).
//
// The main menu (0x1D8660) is a ring of balls. *(gp-0x7310) = how many, 0x4B0660 = the kind of each
// (2 MUSOU, 3 FREE ... 7 OPTIONS, 8 LOAD ORIGINAL). LOAD ORIGINAL only shows while Dynasty Warriors 3
// is not loaded; it is loaded before the menu here, so patch_elf.py (EMPIRES_CODE) always puts that
// ball on the ring, and it is EMPIRES. Without Dynasty Warriors 3 it stays LOAD ORIGINAL.
//
// Its words and its figure are pictures in the menu's archive. Between reading it and copying it to
// the GS (0x1D7CE0) this file writes over the ones of kind 8: EMPIRES is set from letters of the other words of
// the player's own game, the figure is drawn here.
#include "ps2/empires.hpp"
#include "ps2/memory.hpp"

#include <algorithm>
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

bool find_picture(std::uint32_t archive, std::uint32_t number, int w, int h, Picture &out) {
    std::uint32_t at = archive + (ld32(archive) + 4) / 4 * 16;
    for (std::uint32_t i = 0; i < number; ++i) at += ld32(archive + 4 + 4 * i) * 16;
    if (at > 0x07F00000u || ld32(at) != 0x324D4954u || ld16(at + 36) != w || ld16(at + 38) != h || ld8(at + 35) != 4) return false;
    out.w = w;
    out.h = h;
    out.pixels = at + 16 + ld16(at + 28);
    out.colours = out.pixels + ld32(at + 24);
    return true;
}

struct Spot { int x, y, v; };
// One letter: its bright part, and that with the edge around it.
struct Letter {
    std::vector<Spot> face, all;
    int left = 1 << 20, right = 0, bottom = 0;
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
                l.left = std::min(l.left, x), l.right = std::max(l.right, x), l.bottom = std::max(l.bottom, y);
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
    for (std::size_t i = 0; i < word.size(); ++i) stamp(p, word[i], at[i] + x - middle, y - word[i].bottom, y0, y1);
}

void clear(const Picture &p, int y0, int y1) {
    const int none = p.nothing();
    for (int y = y0; y < y1; ++y)
        for (int x = 0; x < p.w; ++x) p.put(x, y, none);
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
    const auto free = letters(words, 3 * 32, 4 * 32, 3), musou = letters(words, 2 * 32, 3 * 32, 3), options = letters(words, 7 * 32, 8 * 32, 3);
    if (free.size() == 4 && musou.size() == 5 && options.size() == 7) {
        clear(words, 8 * 32, 9 * 32);
        set_word(words, {free[2], musou[0], options[1], options[3], free[1], free[3], options[6]}, 2, 80, free[2].bottom + 5 * 32, 8 * 32, 9 * 32);
    } else std::fprintf(stderr, "[emp] the ball's letters were not found (%zu %zu %zu)\n", free.size(), musou.size(), options.size());
    const auto mode = letters(titles, 2 * 112 + 58, 2 * 112 + 98, 4), big = letters(titles, 6 * 112 + 14, 6 * 112 + 98, 4);
    const auto vs = letters(titles, 3 * 112 + 14, 3 * 112 + 55, 4), first = letters(titles, 112 + 14, 112 + 55, 4);
    if (vs.size() == 6 && first.size() == 5 && mode.size() == 4 && big.size() == 7) {
        clear(titles, 7 * 112, 8 * 112);
        set_word(titles, {vs[1], first[0], big[1], big[3], vs[2], vs[1], vs[3]}, 3, 212, vs[1].bottom + 4 * 112, 7 * 112, 8 * 112);
        for (const Letter &l : mode) stamp(titles, l, 0, 5 * 112, 7 * 112, 8 * 112);
    } else std::fprintf(stderr, "[emp] the title's letters were not found (%zu %zu %zu %zu)\n", vs.size(), mode.size(), big.size(), first.size());
    draw_figure(figure);
}

}  // namespace ps2::empires
