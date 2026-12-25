// DW3 XL, Empires Mode: the game's own pictures, read from the player's disc when the mode opens.
//
// The game keeps its files in one big one, with a table of where each is (0x24B160: 16 bytes each, the
// first word its sector, the second how many; 0x24B140 the sector the big file begins at). With ORIGINAL
// loaded it is the third pair of the two. File 2024 has the stage list's pictures, file 2 the faces.
// A file of pictures is: how many, then the size of each in 16 bytes, then the pictures (TIM2).
#include "dw3_empires.hpp"
#include "ps2/buttons.hpp"
#include "ps2/disc.hpp"
#include "ps2/memory.hpp"
#include "gs/gif.hpp"
#include "gs/gs.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>

namespace ps2::empires {

namespace {

constexpr std::uint32_t kFirstSector = 0x0024B140u, kTables = 0x0024B160u, kOriginalLoaded = 0x002D8170u - 0x7CF8u;
constexpr std::uint32_t kStageList = 2024, kFaces = 2, kFaceCount = 57, kOptions = 2030, kLists = 2035;

std::vector<Image> g_stage_list, g_faces, g_options, g_lists;  // (the last two: OPTIONS, DATA BASE)

std::uint32_t word(const std::vector<std::uint8_t> &f, std::size_t at) {
    return at + 4 <= f.size() ? static_cast<std::uint32_t>(f[at] | f[at + 1] << 8 | f[at + 2] << 16) | static_cast<std::uint32_t>(f[at + 3]) << 24 : 0;
}

std::vector<std::uint8_t> read_file(std::uint32_t number) {
    const std::uint32_t pair = ld32(kOriginalLoaded) ? 8 : 0, entry = ld32(kTables + pair) + 16 * number;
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

// The sign of the stage list without its words: each row of the plate goes on from its clean left part.
void clean_plate(Image &p) {
    if (p.w != 248 || p.h != 56) return;
    for (int y = 12; y < 44; ++y)
        for (int x = 34; x < 224; ++x) p.pixels[static_cast<std::size_t>(y * p.w + x)] = p.pixels[static_cast<std::size_t>(y * p.w + 31)];
}

const Image kNothing;
const Image &from(const std::vector<Image> &list, std::size_t i) { return i < list.size() ? list[i] : kNothing; }

}  // namespace

bool load_art() {
    if (!g_stage_list.empty()) return true;
    g_stage_list = decode_all(read_file(kStageList), 64);
    g_faces = decode_all(read_file(kFaces), 64);
    if (g_stage_list.size() < 36 || g_stage_list[0].w != 480 || g_faces.size() != kFaceCount) {
        std::fprintf(stderr, "[emp] the game's pictures were not found (%zu, %zu)\n", g_stage_list.size(), g_faces.size());
        g_stage_list.clear(), g_faces.clear();
        return false;
    }
    clean_plate(g_stage_list[2]);
    g_options = decode_all(read_file(kOptions), 64, {0, 5, 9}), g_lists = decode_all(read_file(kLists), 64, {2, 3, 4});
    return true;
}

const Image &wall() { return from(g_options, 0); }
const Image &frames() { return from(g_options, 9); }
const Image &lights() { return from(g_options, 5); }
const Image &letter_sheet() { return from(g_lists, 2); }
const Image &big_buttons() { return from(g_lists, 3); }
const Image &big_light() { return from(g_lists, 4); }
const Image &map_picture() { return from(g_stage_list, 0); }
const Image &plate() { return from(g_stage_list, 2); }
const Image &ball() { return from(g_stage_list, 5); }
const Image &glow() { return from(g_stage_list, 7); }
const Image &stage_names(int stage) { return from(g_stage_list, stage < 20 ? 8 : 9); }
int stage_name_row(int stage) { return stage < 20 ? stage : stage == 24 ? 0 : stage - 15; }
const Image &force_names() { return from(g_stage_list, 11); }
const Image &stage_picture(int stage) { return from(g_stage_list, static_cast<std::size_t>(12 + (stage == 24 ? 23 : stage))); }
const Image &face(int officer) { return from(g_faces, static_cast<std::size_t>(officer)); }

// The generic officers' faces are drawn in green: what is green in them turns blue for Wei and red for Wu.
const Image &face_in(int number, int kingdom) {
    if (number < 41 || kingdom == kShu || kingdom < 0) return face(number);
    static std::map<int, Image> made;
    Image &out = made[number * kKingdoms + kingdom];
    if (out.pixels.empty()) {
        out = face(number);
        for (std::uint32_t &p : out.pixels) {
            const std::uint32_t r = p & 255, g = p >> 8 & 255, b = p >> 16 & 255;
            if (g * 10 < r * 9 || g * 10 < b * 11) continue;  // (skin has more red, steel is grey)
            const std::uint32_t low = g * 3 / 10, some = g * 45 / 100;
            p = (p & 0xFF000000u) | (kingdom == kWei ? low | some << 8 | g << 16 : g | low << 8 | low << 16);
        }
    }
    return out;
}

// The pictures of the controller's buttons, as they are in the graphics memory now (dw3_buttons.cpp): 24 x 24 each, a
// table of colours for every one.
const Image &button_picture(int number) {
    static std::array<Image, 13> all;
    static std::array<Image, 13> xbox;
    Image &out = all[static_cast<std::size_t>(number)];
    if (buttons::xbox()) {
        Image &x = xbox[static_cast<std::size_t>(number)];
        if (!x.pixels.empty()) return x;
        if (std::array<std::uint32_t, 576> painted; buttons::picture(number, painted)) {
            x.w = x.h = 24, x.pixels.assign(painted.begin(), painted.end());
            return x;
        }
    }
    if (!out.pixels.empty()) return out;
    const auto read = [](std::uint64_t from, std::uint64_t pos, std::uint64_t reg, std::uint8_t *to, std::uint32_t bytes) {
        const std::uint64_t start[] = {0x1000000000008000ull | 4, 0xE, from, 0x50, pos, 0x51, reg, 0x52, 1, 0x53};
        gif::transfer(2, reinterpret_cast<const std::uint8_t *>(start), 5);
        gs::read_image(to, bytes / 16);
        const std::uint64_t stop[] = {0x1000000000008000ull | 4, 0xE, from, 0x50, 0, 0x51, 0, 0x52, 3, 0x53};
        gif::transfer(2, reinterpret_cast<const std::uint8_t *>(stop), 5);
    };
    constexpr std::uint64_t kSheet = 0x37A0, kTables = 0x3EBC, kLeft = 368, kWide = 320, kTop = 232;  // (312 are used, from 376 on)
    std::vector<std::uint8_t> sheet(static_cast<std::size_t>(kWide / 2 * 24));
    read(kSheet | 16ull << 16 | static_cast<std::uint64_t>(gs::PSMT4) << 24, kLeft | kTop << 16, kWide | 24ull << 32, sheet.data(), static_cast<std::uint32_t>(sheet.size()));
    for (std::size_t n = 0; n < all.size(); ++n) {
        alignas(16) std::array<std::uint32_t, 16> colours{};
        read((kTables + n) | 1ull << 16, 0, 8 | 2ull << 32, reinterpret_cast<std::uint8_t *>(colours.data()), 64);
        Image &i = all[n];
        i.w = i.h = 24;
        i.pixels.resize(24 * 24);
        for (std::size_t y = 0; y < 24; ++y)
            for (std::size_t x = 0; x < 24; ++x) {
                const std::size_t at = 8 + 24 * n + x;
                const std::uint32_t c = colours[sheet[y * kWide / 2 + at / 2] >> (at & 1 ? 4 : 0) & 15];
                i.pixels[y * 24 + x] = (c & 0xFFFFFFu) | std::min(255u, (c >> 24) * 2) << 24;
            }
    }
    return out;
}

// The pause menu's words are one picture in the graphics memory: 256 x 512 of 4 bits, a word every 24
// lines in its right half. TACTICS is put together from the letters of START, CONDITIONS and UNIT INFO
// and takes the place of 2P QUIT, which an Empires battle never shows.
bool write_tactics_word() {
    constexpr std::uint64_t kSheet = 0x39A0, kSheetWide = 4, kFormat = gs::PSMT4, kLeft = 128;
    constexpr int kRow = 24, kRows = 8, kPlace = 4;
    static std::vector<std::uint8_t> word;
    const auto set_up = [](std::uint64_t buf, std::uint64_t pos, std::uint64_t reg, std::uint64_t dir) {
        const std::uint64_t packet[] = {0x1000000000008000ull | 4, 0xE, buf, 0x50, pos, 0x51, reg, 0x52, dir, 0x53};
        gif::transfer(2, reinterpret_cast<const std::uint8_t *>(packet), 5);
    };
    if (word.empty()) {
        std::vector<std::uint8_t> sheet(static_cast<std::size_t>(kLeft / 2 * kRow * kRows));
        set_up(kSheet | kSheetWide << 16 | kFormat << 24, kLeft, kLeft | static_cast<std::uint64_t>(kRow * kRows) << 32, 1);
        gs::read_image(sheet.data(), static_cast<std::uint32_t>(sheet.size() / 16));
        set_up(kSheet | kSheetWide << 16 | kFormat << 24, 0, 0, 3);
        const auto at = [&](int row, int x, int y) { return sheet[static_cast<std::size_t>((row * kRow + y) * 64 + x / 2)] >> (x & 1 ? 4 : 0) & 15; };
        // Which word, the letter's first column, and how wide it is.
        struct Letter { int row, x, w; };
        constexpr Letter kT{5, 84, 13}, kA{5, 56, 14}, kC{1, 1, 12}, kI{2, 66, 3}, kS{1, 110, 13};
        // Is it that picture? The stem of the T, the I, and nothing between the lines.
        for (int y = 9; y < 17; ++y)
            if (at(5, 90, y) != 15 || at(2, 67, y) != 15 || at(5, 87, y) > 4 + 11 * (y < 9)) return false;
        for (int x = 0; x < 128; ++x)
            if (at(5, x, 0) || at(1, x, 0)) return false;
        std::vector<std::uint8_t> out(64 * kRow);
        int x = 18;
        for (const Letter &l : {kT, kA, kC, kT, kI, kC, kS}) {
            for (int y = 0; y < kRow; ++y)
                for (int i = 0; i < l.w; ++i) out[static_cast<std::size_t>(y * 64 + (x + i) / 2)] |= static_cast<std::uint8_t>(at(l.row, l.x + i, y) << ((x + i) & 1 ? 4 : 0));
            x += l.w + 2;
        }
        word = std::move(out);
    }
    set_up((kSheet | kSheetWide << 16 | kFormat << 24) << 32, (kLeft | static_cast<std::uint64_t>(kPlace * kRow) << 16) << 32, kLeft | static_cast<std::uint64_t>(kRow) << 32, 0);
    std::vector<std::uint64_t> image(2 + word.size() / 8);
    image[0] = 0x0800000000008000ull | word.size() / 16;
    std::copy(word.begin(), word.end(), reinterpret_cast<std::uint8_t *>(image.data() + 2));
    gif::transfer(2, reinterpret_cast<const std::uint8_t *>(image.data()), static_cast<std::uint32_t>(image.size() / 2));
    return true;
}

}  // namespace ps2::empires
