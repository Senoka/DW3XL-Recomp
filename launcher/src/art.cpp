#include "art.hpp"

#include "discs.hpp"
#include "ps2/image.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace art {

namespace {

using Bytes = std::vector<std::uint8_t>;

template <class T> T at(const Bytes &b, std::size_t o) {
    if (o > b.size() || sizeof(T) > b.size() - o) throw std::runtime_error("short");
    T v;
    std::memcpy(&v, b.data() + o, sizeof v);
    return v;
}

constexpr std::uint32_t kTim2 = 0x324D4954;

struct Head {
    std::size_t dots, colours, end;
    int w, h, bits;
    bool plain;  // the colours lie in their order
};

// One TIM2 picture with a table of 32-bit colours: all of the menus' are of this kind.
Head head(const Bytes &b, std::size_t file) {
    const std::size_t o = file + (at<std::uint8_t>(b, file + 5) == 1 ? 128 : 16);
    Head t;
    t.dots = o + at<std::uint16_t>(b, o + 12);
    t.colours = t.dots + at<std::uint32_t>(b, o + 8);
    t.end = o + at<std::uint32_t>(b, o);
    t.w = at<std::uint16_t>(b, o + 20);
    t.h = at<std::uint16_t>(b, o + 22);
    const int kind = at<std::uint8_t>(b, o + 19), of = at<std::uint8_t>(b, o + 18);
    t.bits = kind == 5 ? 8 : kind == 4 ? 4 : 0;
    t.plain = t.bits == 4 || (of & 0x80);
    const std::size_t size = static_cast<std::size_t>(t.w) * t.h * t.bits / 8, table = t.bits == 8 ? 1024 : 64;
    if (!t.bits || (of & 0x3F) != 3 || t.w < 1 || t.h < 1 || t.w > 1024 || t.h > 1024 || t.dots + size > b.size() || t.colours + table > b.size()) throw std::runtime_error("unknown picture");
    return t;
}

// The file's picture with this number, counted from 0.
Picture picture(const Bytes &b, int number) {
    std::size_t o = 0;
    Head t{};
    for (int n = 0;; ++n) {
        while (at<std::uint32_t>(b, o) != kTim2) o += 4;
        t = head(b, o);
        if (n == number) break;
        if (t.end <= o) throw std::runtime_error("no picture");
        o = (t.end + 3) & ~std::size_t{3};
    }
    std::array<std::array<std::uint8_t, 4>, 256> colour{};
    for (std::size_t i = 0; i < (t.bits == 8 ? 256u : 16u); ++i) {
        const std::size_t j = t.plain ? i : (i & ~std::size_t{0x18}) | ((i & 8) << 1) | ((i & 16) >> 1);
        std::memcpy(colour[i].data(), &b[t.colours + j * 4], 4);
        colour[i][3] = static_cast<std::uint8_t>(std::min(colour[i][3] * 2, 255));  // (the game's 128 is all of it)
    }
    Picture p{t.w, t.h, Bytes(static_cast<std::size_t>(t.w) * t.h * 4)};
    for (std::size_t i = 0; i < p.dots.size() / 4; ++i) {
        const std::uint8_t q = b[t.dots + (t.bits == 8 ? i : i / 2)];
        std::memcpy(&p.dots[i * 4], colour[t.bits == 8 ? q : i & 1 ? q >> 4 : q & 15].data(), 4);
    }
    return p;
}

// Letters are places on one of the game's pictures. Each is drawn large, and its edge made clean again.
class Maker {
public:
    // gap: to the next letter. shrink: for letters that are larger there; down: moves it.
    void add(wchar_t c, const Picture &from, int x, int y, int w, int h, float gap, float shrink = 1, float down = 0) {
        if (x + w > from.w || y + h > from.h) throw std::runtime_error("outside");
        int first = w, last = -1;  // (only what is painted counts for the width)
        for (int yy = 0; yy < h; ++yy)
            for (int xx = 0; xx < w; ++xx)
                if (solid(from, x + xx, y + yy) > 60) first = std::min(first, xx), last = std::max(last, xx);
        if (last < first) return;
        Letter l;
        l.w = (last - first + 3) * kLarge;
        l.h = (h + 2) * kLarge;
        if (at_x_ + l.w > kWide) at_x_ = 0, at_y_ += line_, line_ = 0;
        l.x = at_x_, l.y = at_y_;
        at_x_ += l.w + 2;
        line_ = std::max(line_, l.h + 2);
        l.left = -shrink;
        l.top = down - shrink;
        l.wide = static_cast<float>(l.w) / kLarge * shrink;
        l.high = static_cast<float>(l.h) / kLarge * shrink;
        l.step = static_cast<float>(last - first + 1) * shrink + gap;
        font_.solid.resize(static_cast<std::size_t>(kWide) * (at_y_ + line_));
        const auto dot = [&](int px, int py) { return px < 0 || py < 0 || px >= w || py >= h ? 0.0f : static_cast<float>(solid(from, x + px, y + py)); };
        const auto weight = [](float t) {  // (Catmull-Rom)
            t = std::abs(t);
            return t < 1 ? 1.5f * t * t * t - 2.5f * t * t + 1 : t < 2 ? -0.5f * t * t * t + 2.5f * t * t - 4 * t + 2 : 0.0f;
        };
        for (int py = 0; py < l.h; ++py)
            for (int px = 0; px < l.w; ++px) {
                const float sx = (static_cast<float>(px) + 0.5f) / kLarge - 1.5f + static_cast<float>(first), sy = (static_cast<float>(py) + 0.5f) / kLarge - 1.5f;
                const int ix = static_cast<int>(std::floor(sx)), iy = static_cast<int>(std::floor(sy));
                float v = 0;
                for (int j = -1; j < 3; ++j)
                    for (int i = -1; i < 3; ++i) v += dot(ix + i, iy + j) * weight(sx - static_cast<float>(ix + i)) * weight(sy - static_cast<float>(iy + j));
                const float t = std::clamp((v / 255 - 0.26f) / 0.42f, 0.0f, 1.0f);
                font_.solid[static_cast<std::size_t>(l.y + py) * kWide + l.x + px] = static_cast<std::uint8_t>(t * t * (3 - 2 * t) * 255);
            }
        font_.letters.emplace_back(c, l);
    }
    void space(float step) {
        Letter l;
        l.step = step;
        font_.letters.emplace_back(L' ', l);
    }
    Font done() {
        font_.w = kWide;
        font_.h = static_cast<int>(font_.solid.size() / kWide);
        std::sort(font_.letters.begin(), font_.letters.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
        return std::move(font_);
    }

private:
    static constexpr int kWide = 1024, kLarge = 4;
    static int solid(const Picture &p, int x, int y) {
        const std::uint8_t *d = &p.dots[(static_cast<std::size_t>(y) * p.w + x) * 4];
        return d[0] ? d[3] : 0;
    }
    Font font_;
    int at_x_ = 0, at_y_ = 0, line_ = 0;
};

// USA_FONT.TM2 holds the letters in the order of their codes, 16 a line; the arrows are on another sheet.
Font text_font(const Picture &letters, const Picture &signs) {
    Maker m;
    m.space(7);
    for (int c = 33; c < 127; ++c) m.add(static_cast<wchar_t>(c), letters, (c - 32) % 16 * 16, (c - 32) / 16 * 24, 16, 24, 2);
    const wchar_t arrows[] = {0x2192, 0x2190, 0x2191, 0x2193};  // right, left, up, down
    for (int i = 0; i < 4; ++i) m.add(arrows[i], signs, (9 + i) * 24, 48, 24, 24, 2);
    m.add(0xD7, signs, 3 * 24, 8 * 24, 24, 24, 2);  // (times: closes the window)
    return m.done();
}

Font word_font(const Picture &page) {
    struct At {
        wchar_t c;
        int from, to;
    };
    constexpr At first[] = {{L'A', 285, 302}, {L'B', 303, 318}, {L'C', 318, 332}, {L'D', 342, 357}, {L'E', 358, 372}, {L'F', 373, 387}, {L'G', 401, 416}, {L'H', 418, 432}, {L'I', 434, 439}, {L'J', 456, 468}, {L'K', 470, 484}, {L'L', 484, 496}};
    constexpr At second[] = {{L'M', 283, 302}, {L'N', 304, 319}, {L'O', 321, 336}, {L'P', 342, 357}, {L'Q', 358, 374}, {L'R', 375, 390}, {L'S', 397, 412}, {L'T', 412, 427}, {L'U', 428, 442}, {L'V', 453, 469}, {L'W', 469, 490}, {L'X', 490, 504}};
    Maker m;
    m.space(8);
    for (const At &l : first) m.add(l.c, page, l.from, 53, l.to - l.from, 15, 1.6f);
    for (const At &l : second) m.add(l.c, page, l.from, 93, l.to - l.from, 15, 1.6f);
    m.add(L'Y', page, 298, 130, 21, 18, 1.6f, 13.0f / 16, 0.2f);  // (these two are larger on the page)
    m.add(L'Z', page, 354, 130, 20, 18, 1.6f, 13.0f / 16, 0.2f);
    return m.done();
}

}

Picture Picture::cut(int x, int y, int width, int height) const {
    if (x < 0 || y < 0 || width < 1 || height < 1 || x + width > w || y + height > h) throw std::runtime_error("outside");
    Picture p{width, height, Bytes(static_cast<std::size_t>(width) * height * 4)};
    for (int i = 0; i < height; ++i) std::memcpy(&p.dots[static_cast<std::size_t>(i) * width * 4], &dots[(static_cast<std::size_t>(y + i) * w + x) * 4], static_cast<std::size_t>(width) * 4);
    return p;
}

const Letter *Font::find(wchar_t c) const {
    const auto it = std::lower_bound(letters.begin(), letters.end(), c, [](const auto &a, wchar_t b) { return a.first < b; });
    return it != letters.end() && it->first == c ? &it->second : nullptr;
}

std::shared_ptr<const Art> load(const std::filesystem::path &path) {
    try {
        std::string problem;
        const auto image = ps2::Image::open(path, problem);
        if (!image) return nullptr;
        const auto files = discs::files(*image);
        const auto program = files.find("SLUS_206.17"), archive = files.find("LINKDAT2.BNS"), letters = files.find("USA_FONT.TM2");
        if (program == files.end() || archive == files.end() || letters == files.end()) return nullptr;
        const auto read = [&](std::uint64_t from, std::size_t size) {
            if (size > (32u << 20)) throw std::runtime_error("read");
            Bytes b(size);
            if (image->read(from, b.data(), size) != size) throw std::runtime_error("read");
            return b;
        };
        // The game's list of the files in its archive: 0x290CF0 in its memory, 16 bytes each.
        const auto file = [&](int number) {
            const Bytes row = read(program->second.at + 0x290CF0 - 0x100000 + 0x800 + 16u * static_cast<unsigned>(number), 16);
            return read(archive->second.at + std::uint64_t{at<std::uint32_t>(row, 0)} * 2048, at<std::uint32_t>(row, 8));
        };
        auto a = std::make_shared<Art>();
        const Bytes menu = file(2022), options = file(2030), base = file(2035);
        a->title = picture(menu, 1);
        a->plate = picture(menu, 4).cut(12, 13, 347, 85);
        a->lit = picture(menu, 6).cut(9, 9, 354, 92);
        a->discs = picture(menu, 20);
        a->wall = picture(options, 0);
        const Picture pieces = picture(options, 8);
        a->choice = pieces.cut(4, 96, 172, 31);
        a->back = pieces.cut(128, 1, 10, 19);
        a->pad = pieces.cut(0, 141, 184, 123);
        a->bar = pieces.cut(26, 269, 230, 11);
        a->panel = picture(base, 1).cut(0, 37, 254, 288);
        a->guard = picture(file(2906), 0);
        a->sage = picture(file(2916), 0);
        a->emblem = a->title.cut(14, 112, 180, 180);
        a->words = word_font(picture(base, 2));
        a->text = text_font(picture(read(letters->second.at, letters->second.size), 0), picture(file(2026), 52));
        return a;
    } catch (const std::exception &) {
        return nullptr;
    }
}

}
