// DW3 XL: a GRAPHICS page in the game's own Options menu.
//
// Options (overlay opt.bin at 0x5A6000) is a ring of ten balls, one for each page. The ring has
// twelve places: the top one and the bottom one are empty. GRAPHICS takes the bottom one, with a
// label under it, and opens a page of sliders like the game's own SOUND page. Its rows are the
// settings of the F10 page that a player is most likely to look for.
//
// How the menu works (g = the work area, *(gp-0x6CE8)):
//  - g+0x110 is the page shown (1 = the ring), g+0x114 the one before it, g+0x118 the row (on the
//    ring: which ball), g+0x120 + 4 * page the row each page was left on.
//  - Every frame it runs the page's input routine (table 0x5CEA30; the answer 1 leaves the page, to
//    the routine of the new page in the table 0x5CEA90), marks the page's sprites (0x5BA4A0: a word
//    per sprite at g+0x19C holds the page it belongs to), moves and fades them, and sends every
//    marked sprite's packet (0x5BD8F0).
//  - Page 22 is not used by the game. The tables have room for it, and both drawing routines leave
//    it alone.
//
// The hooks:
//  - overlays/edits.txt turns two nops of the overlay into breaks (in the translation only): after a
//    page's sprites are marked, and in the loop that sends them. At the first one this file marks the
//    background and hands the texts to the game's text routine; at the second one, right after the
//    background, it adds one packet of its own to the frame's list.
//  - The input tables get the address of a small routine in expanded memory (patch_elf.py MENU_CAVE),
//    which stops here too.
//
// The pictures all come from the menu's own textures, which are in the GS's memory anyway: boxes,
// slider, balls, and the words, letter by letter from other labels. Three letters that none of those
// labels has (H, Q and Z) and the icon are drawn by this file. Fading, the pulse of the chosen row
// and the big ball are the game's: this file reads the brightness of a sprite the game fades.
//
// It opens with the names of the categories (settings_lists.hpp Category), as the GRAPHICS menu of the Dynasty Warriors 4
// recomp does: Cross opens one, Triangle goes back to the names, L1 and R1 go on to the next one. All of them are the same
// page 22 with other rows. Where there are more than fit (the effects), all but the last two scroll.
//
// PS2_DW3_MENU=0 leaves the menu as it was.
#include "ps2/buttons.hpp"
#include "ps2/generated.hpp"
#include "ps2/memory.hpp"
#include "ps2/settings.hpp"
#include "ps2/settings_lists.hpp"
#include "ps2/system.hpp"
#ifdef PS2_GPU
#include "gs/gpu/gpu.hpp"
#endif

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace ps2::menu {

namespace {

constexpr std::uint32_t kCave = 0x06069CC0u, kInputBreak = kCave + 12;     // patch_elf.py MENU_CODE
constexpr std::uint32_t kPlacedBreak = 0x005BA834u, kSendBreak = 0x005BDB1Cu;  // overlays/edits.txt
constexpr std::uint32_t kPage = 22, kRing = 1, kRingRow = 10;
constexpr std::uint32_t kInputTable = 0x005CEA30u, kEnterTable = 0x005CEA90u, kEnterPage = 0x005ACEF0u, kRingInput = 0x005B3D60u;
constexpr std::uint32_t kBarTable = 0x005CDCD0u, kRingOrder = 0x005CDA50u, kRingAngles = 0x005CDA80u, kFreeWord = 0x005CDEF8u;
constexpr float kRingAngle = 7.854f, kNeighbourAngle = 8.395f;  // of GRAPHICS' ball and of ball 4
constexpr std::uint32_t kSpriteTable = 0x005C51C0u, kSpriteSize = 0xB0u;
// The game's routines.
constexpr std::uint32_t kGoTo = 0x005B4260u, kText = 0x005BE330u, kSound = 0x0016D080u, kAddToList = 0x0019B1C8u;
// Sprites borrowed for their brightness: SETTINGS' title (the ring lights sprite 16 + row, which is
// that one for row 10), SOUND's title, and the yellow frame of the chosen row.
constexpr std::uint32_t kRingLit = 26, kFade = 56, kRowLit = 428, kRingLabel = 5, kBall = 0x26C;
// Free expanded memory: a packet for each of the two frames, the drawn letters, the texts.
constexpr std::uint32_t kPackets = 0x07F00000u, kPacketRoom = 0x20000u, kArt = 0x07F40000u, kTexts = 0x07F50000u;
// Where the drawn letters go in GS memory: inside the background picture, which the game uploads
// again at the start of every frame and has already drawn by then.
constexpr std::uint32_t kArtBlock = 0x2A20u, kArtW = 128, kArtH = 64;
constexpr std::uint32_t kSentinel = 0x0A7FFFE0u;
constexpr std::int32_t kBudget = 0x40000000;

enum Row { kView, kTroops, kSoldiersShown, kBattle, kSquad, kResolution, kCpu, kWide, kFov, kAngle, kSpeed, kTurn, kCall, kFsr, kSmooth, kModels, kFighting, kSounds, kDefault, kBack, kRows, kFirstOption = 100 };   // (from there on: settings::kOptionRows)

std::uint32_t g_gp = 0;
std::uint32_t g_row = 0;         // the row the page was left on
constexpr int kNames = -1;
int g_page = kNames;             // which category shows (settings::Category); kNames: their names
std::uint32_t g_left_at[settings::kCategories] = {};   // the rows they were left on
int g_top = 0;                   // the first setting of the page that shows
bool g_list = false;             // RESOLUTION's list is open
int g_pick = 0;                  // the line chosen in it
int g_unsaved = 0;               // frames until a change is written to the file
bool g_from_right = false;       // which side of the ring the player came down

bool enabled() {
    static const bool on = [] { const char *e = std::getenv("PS2_DW3_MENU"); return !e || e[0] != '0'; }();
    return on;
}

std::uint32_t area() { return ld32(g_gp - 0x6CE8u); }
std::uint32_t buffer() { return ld32(g_gp - 0x6CF0u + 4 * ld32(0x70003FFCu)); }
std::uint32_t sprite(std::uint32_t n) { return buffer() + n * kSpriteSize; }
std::uint32_t mark_of(std::uint32_t n) { return area() + 0x19Cu + 4 * n; }

// Runs one of the game's routines on a copy of the CPU: only what it does to memory stays.
struct Guest {
    Cpu w;
    std::uint32_t call(const Cpu &c, std::uint32_t fn, std::initializer_list<std::uint32_t> args, std::initializer_list<std::int32_t> stack = {}) {
        w = c;
        w.budget = kBudget;
        std::uint32_t r = 4;
        for (const std::uint32_t a : args) set32(w.r[r++], a);
        const std::uint32_t sp = (c.r[29].w[0] - 0x100u) & ~15u;
        set32(w.r[29], sp);
        std::uint32_t at = sp;
        for (const std::int32_t s : stack) {
            st64(at, static_cast<std::uint64_t>(static_cast<std::int64_t>(s)));
            at += 8;
        }
        set32(w.r[31], kSentinel);
        w.pc = fn;
        while (w.pc != kSentinel) {
            if (w.pc & kUnwind) {
                halt("the graphics menu left the translated code");
                break;
            }
            dispatch(w, 0, 0);
        }
        return w.r[2].w[0];
    }
};
Guest g_guest;

void sound(const Cpu &c, std::uint32_t id) { g_guest.call(c, kSound, {id, 0x7Fu}); }

// --- the letters and the icon this file draws ---

struct Point { float x, y; };

bool in_quad(Point p, const Point (&q)[4]) {
    bool left = false, right = false;
    for (int i = 0; i < 4; ++i) {
        const Point a = q[i], b = q[(i + 1) % 4];
        const float side = (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
        (side < 0 ? left : right) = true;
    }
    return !(left && right);
}
bool in_box(Point p, float x0, float y0, float x1, float y1) { return p.x >= x0 && p.x < x1 && p.y >= y0 && p.y < y1; }

// Label letters are 10 rows high, strokes of about two and a half columns and two rows.
bool letter_h(Point p) { return in_box(p, 0.2f, 0, 2.7f, 10) || in_box(p, 9.3f, 0, 11.8f, 10) || in_box(p, 2, 4.1f, 10, 5.9f); }
bool letter_z(Point p) {
    static constexpr Point kStroke[4] = {{7.9f, 1.8f}, {11.4f, 1.8f}, {3.7f, 8.2f}, {0.2f, 8.2f}};
    return in_box(p, 0.3f, 0, 11.4f, 1.9f) || in_box(p, 0.2f, 8.1f, 11.6f, 10) || in_quad(p, kStroke);
}
// The stroke that makes an O a Q.
bool letter_q_tail(Point p) {
    static constexpr Point kStroke[4] = {{6.6f, 6.2f}, {9.4f, 6.2f}, {13.8f, 11.2f}, {11.0f, 11.2f}};
    return in_quad(p, kStroke);
}

// A picture in a frame: 0 = nothing, 1 = black, 2 = orange, 3 = dark.
int icon(Point p) {
    const auto rounded = [&](float x0, float y0, float x1, float y1, float r) {
        if (!in_box(p, x0, y0, x1, y1)) return false;
        const float dx = std::max({x0 + r - p.x, p.x - (x1 - r), 0.0f}), dy = std::max({y0 + r - p.y, p.y - (y1 - r), 0.0f});
        return dx * dx + dy * dy <= r * r;
    };
    if (!rounded(0, 0, 40, 30, 3)) return 0;
    if (!rounded(1.2f, 1.2f, 38.8f, 28.8f, 2.2f)) return 1;
    if (!rounded(4, 4, 36, 26, 1)) return 2;
    if (!in_box(p, 5, 5, 35, 25)) return 1;
    const auto peak = [&](float x, float y, float slope, float grow) { return p.y > y - grow && std::abs(p.x - x) < (p.y - y + grow) * slope; };
    if (peak(14, 14, 0.85f, 0)) return 2;
    if (peak(14, 14, 0.85f, 1.6f)) return 3;
    if (peak(25, 9, 0.75f, 0)) return 2;
    const float sx = p.x - 11, sy = p.y - 9;
    return sx * sx + sy * sy < 6.5f ? 2 : 3;
}

const std::array<std::uint32_t, kArtW * kArtH> &art() {
    static const auto pixels = [] {
        std::array<std::uint32_t, kArtW * kArtH> out{};
        constexpr int kFine = 8;
        const auto letter = [&](int x0, bool (*inside)(Point)) {
            for (int y = 0; y < 14; ++y)
                for (int x = 0; x < 15; ++x) {
                    int n = 0;
                    for (int k = 0; k < kFine * kFine; ++k) n += inside({x + (k % kFine + 0.5f) / kFine, y + (k / kFine + 0.5f) / kFine});
                    out[(y + 1) * kArtW + x0 + x] = 0x00FFFFFFu | static_cast<std::uint32_t>(n * 128 / (kFine * kFine)) << 24;
                }
        };
        letter(48, letter_h);
        letter(64, letter_z);
        letter(80, letter_q_tail);
        static constexpr int kColours[4][3] = {{0, 0, 0}, {10, 5, 0}, {197, 108, 9}, {44, 22, 6}};
        for (int y = 0; y < 30; ++y)
            for (int x = 0; x < 40; ++x) {
                int n = 0, sum[3] = {};
                for (int k = 0; k < kFine * kFine; ++k) {
                    const int c = icon({x + (k % kFine + 0.5f) / kFine, y + (k / kFine + 0.5f) / kFine});
                    if (!c) continue;
                    ++n;
                    for (int i = 0; i < 3; ++i) sum[i] += kColours[c][i];
                }
                if (n) out[y * kArtW + x] = static_cast<std::uint32_t>(sum[0] / n) | static_cast<std::uint32_t>(sum[1] / n) << 8 | static_cast<std::uint32_t>(sum[2] / n) << 16 |
                                            static_cast<std::uint32_t>(n * 128 / (kFine * kFine)) << 24;
            }
        return out;
    }();
    return pixels;
}

// --- packets ---

struct Colour { std::uint32_t r = 0x80, g = 0x80, b = 0x80, a = 0x80; };

// Pictures of the menu by number (TEX0 at g + 8 + 8 * number), and the one drawn here.
constexpr std::uint32_t kWords = 4, kRingLight = 5, kWordsLit = 6, kWidgets = 8, kBoxes = 9, kDrawn = 99;

struct Packet {
    std::uint32_t start, at, open = 0;
    std::uint32_t picture = ~0u;
    bool smooth = false;

    explicit Packet(std::uint32_t where) : start(where), at(where) {}
    void qw(std::uint64_t lo, std::uint64_t hi) {
        st64(at, lo);
        st64(at + 8, hi);
        at += 16;
    }
    void reg(std::uint32_t number, std::uint64_t value) { qw(value, number); }
    // A block of register writes for the GIF, sent through the VIF's DIRECT as the game's sprites are.
    void begin() {
        open = at;
        at += 32;
    }
    void end(std::uint32_t image_bytes = 0) {
        const std::uint32_t registers = (at - open) / 16 - 2;
        st64(open + 16, registers | (image_bytes ? 0u : 0x8000u) | 1ull << 60);
        st64(open + 24, 0xEu);
        if (image_bytes) {
            qw(image_bytes / 16 | 0x8000u | 2ull << 58, 0);
            at += image_bytes;
        }
        st64(open, 0x11000000u);
        st64(open + 8, static_cast<std::uint64_t>(0x50000000u | ((at - open) / 16 - 1)) << 32);
    }
    void use(std::uint32_t number, bool filtered) {
        if (picture == number && smooth == filtered) return;
        picture = number;
        smooth = filtered;
        reg(0x07, number == kDrawn ? kArtBlock | (kArtW / 64) << 14 | 7ull << 26 | 6ull << 30 | 1ull << 34 : ld64(area() + 8 + 8 * number));
        reg(0x15, filtered ? 0x60u : 0u);
    }
    static std::uint64_t colour(Colour c) { return c.r | c.g << 8 | c.b << 16 | static_cast<std::uint64_t>(c.a) << 24 | 0x3F800000ull << 32; }
    static std::uint64_t uv(float u, float v) {
        return static_cast<std::uint64_t>(std::lround(u * 16) + 8) | static_cast<std::uint64_t>(std::lround(v * 16) + 8) << 16;
    }
    static std::uint64_t xyz(float x, float y, std::uint32_t z) {
        return static_cast<std::uint64_t>(std::lround(x * 16) + 0x6C00) | static_cast<std::uint64_t>(std::lround(y * 8) + 0x7900) << 16 | static_cast<std::uint64_t>(z) << 32;
    }
    // Texels outside the piece are not touched when it is drawn bigger.
    void clamp(float u0, float v0, float u1, float v1) {
        const auto whole = [](float f) { return static_cast<std::uint64_t>(std::max(0L, std::lround(f))); };
        reg(0x09, 0xAu | whole(u0) << 4 | (whole(u1) - 1) << 14 | whole(v0) << 24 | (whole(v1) - 1) << 34);
    }
    // The piece (u, v, w, h) of a picture at (x, y), dw x dh big. The menu is drawn at half its
    // height, so every other row of a picture shows: the even ones, as the game places its sprites.
    // A piece whose y is even where its v is odd (or the other way round) loses its thin lines.
    void piece(std::uint32_t number, float u, float v, float w, float h, float x, float y, float dw, float dh, std::uint32_t z, Colour c) {
        const bool scaled = std::abs(w - dw) > 0.01f || std::abs(h - dh) > 0.01f;
        use(number, scaled);
        clamp(u, v, u + w, v + h);
        reg(0x00, 0x356);
        reg(0x01, colour(c));
        reg(0x03, uv(u, v));
        reg(0x05, xyz(x, y, z));
        reg(0x03, uv(u + w, v + h));
        reg(0x05, xyz(x + dw, y + dh, z));
    }
    void piece(std::uint32_t number, float u, float v, float w, float h, float x, float y, std::uint32_t z, Colour c) { piece(number, u, v, w, h, x, y, w, h, z, c); }
    // A piece of a slanted title: u0 and u1 are where its edges meet the bottom row.
    void slanted(float u0, float u1, float v, float h, float x, float y, float dw, float dh, std::uint32_t z, Colour c) {
        constexpr float kSlant = 0.27f;
        use(kBoxes, std::abs(u1 - u0 - dw) > 0.01f || std::abs(h - dh) > 0.01f);
        clamp(272, v, 512, v + h);
        reg(0x00, 0x354);
        reg(0x01, colour(c));
        const float su = h * kSlant, sx = dh * kSlant;
        reg(0x03, uv(u0 + su, v));
        reg(0x05, xyz(x + sx, y, z));
        reg(0x03, uv(u1 + su, v));
        reg(0x05, xyz(x + dw + sx, y, z));
        reg(0x03, uv(u0, v + h));
        reg(0x05, xyz(x, y + dh, z));
        reg(0x03, uv(u1, v + h));
        reg(0x05, xyz(x + dw, y + dh, z));
    }
};

// --- words ---

// Where a letter is in the picture of white labels (10 rows high).
struct Letter { char name; std::uint16_t u, v, w; };
constexpr Letter kLetters[] = {
    {'A', 356, 237, 13}, {'B', 329, 357, 12}, {'C', 192, 421, 11}, {'D', 439, 197, 12}, {'E', 190, 101, 10}, {'F', 193, 141, 10}, {'G', 154, 221, 12},
    {'I', 405, 13, 3},   {'K', 370, 357, 11}, {'L', 178, 381, 9},  {'M', 168, 221, 15}, {'N', 426, 13, 12},  {'O', 188, 381, 13}, {'P', 185, 181, 11},
    {'R', 365, 13, 12},  {'S', 170, 181, 12}, {'T', 377, 93, 11},  {'U', 390, 93, 12},  {'V', 330, 13, 13},  {'W', 341, 53, 19},  {'Y', 405, 317, 12},
};

struct Shape { std::uint32_t picture; float u, v, w; bool tail; };
Shape shape_of(char ch) {
    if (ch == 'H') return {kDrawn, 48, 1, 12, false};
    if (ch == 'Z') return {kDrawn, 64, 1, 12, false};
    const char look = ch == 'Q' ? 'O' : ch;
    for (const Letter &l : kLetters)
        if (l.name == look) return {kWords, static_cast<float>(l.u), static_cast<float>(l.v), static_cast<float>(l.w), ch == 'Q'};
    return {kWords, 0, 0, 0, false};
}
// The space between words is six columns more than between letters.
float width_of(const char *text, float gap) {
    float w = -gap;
    for (; *text; ++text) w += *text == ' ' ? 6 : shape_of(*text).w + gap;
    return w;
}

// Centred on x; the letters stand closer when they would not fit in the room. (Squeezing them
// would blur them and lose their top rows.)
void word(Packet &p, const char *text, float x, float y, float room, std::uint32_t z, Colour c) {
    const float gap = width_of(text, 2) <= room ? 2 : 1;
    x = std::round(x - width_of(text, gap) / 2);
    for (; *text; ++text) {
        if (*text == ' ') {
            x += 6;
            continue;
        }
        const Shape s = shape_of(*text);
        // (with the soft row above and below it, and the soft column at each side)
        p.piece(s.picture, s.u - 1, s.v - 1, s.w + 2, 12, x - 1, y - 1, z, c);
        if (s.tail) p.piece(kDrawn, 80, 1, 15, 12, x, y, z, c);
        x += s.w + gap;
    }
}

// GRAPHICS as the pages' titles are written: letters of RANKING, OPENING, CONTROLLER and SETTINGS.
// None of the wide titles has an H: two stems of an I and the middle bar of an E.
void title(Packet &p, float x, float y, std::uint32_t z, Colour c) {
    const auto put = [&](float u0, float u1, float v, float h, float dw) {
        p.slanted(u0, u1, v, h, x, y, dw, h, z, c);
        x += dw;
    };
    put(446.5f, 466, 168, 20, 19.5f);  // G
    put(339.5f, 358, 168, 20, 18.5f);  // R
    put(358, 379, 168, 20, 21);        // A
    put(359.5f, 377.5f, 200, 20, 18);  // P
    p.slanted(418, 426, 168, 20, x, y, 8, 20, z, c);
    p.slanted(418, 426, 168, 20, x + 11, y, 8, 20, z, c);
    p.piece(kBoxes, 386, 208, 3, 5, x + 7, y + 8, 8.5f, 5, z, c);
    x += 19;
    put(418, 426, 168, 20, 8);         // I
    put(321, 337.5f, 104, 20, 18.5f);  // C
    put(460.5f, 480, 8, 20, 19.5f);    // S
}

// --- the page ---

using settings::Values;

constexpr const char *kLabels[kRows] = {"VIEW DISTANCE", "TROOP DISTANCE", "SOLDIERS", "BATTLE SIZE", "SQUAD SIZE", "RESOLUTION", "CPU POWER", "WIDESCREEN", "FIELD OF VIEW", "CAMERA ANGLE", "CAMERA SPEED", "TURN LOCK", "SUMMON HORSE", "FSR UPSCALING", "SMOOTH FONT", "SOLDIER MODELS", "FIGHTERS", "BATTLE SOUNDS", "DEFAULT", "BACK"};
// Top to bottom. The page is round: the long names sit where it is widest.
constexpr Row option(settings::Option o) { return static_cast<Row>(kFirstOption + o); }
const std::vector<Row> kOrders[settings::kCategories] = {   // (in the order of settings::Category)
    {kFov, kAngle, option(settings::kOptStick), kSpeed, option(settings::kOptAttackCamera), kDefault, kBack},
    {kView, kTroops, kModels, option(settings::kOptGround), kDefault, kBack},
    {},   // (the effects have a list of their own)
    {kResolution, option(settings::kOptScreen), kFsr, option(settings::kOptRate), option(settings::kOptSkip), option(settings::kOptVsync), option(settings::kOptRenderer), kCpu, kDefault, kBack},
    {kWide, kSmooth, option(settings::kOptNames), option(settings::kOptBars), option(settings::kOptAllyBars), option(settings::kOptRateShown), kDefault, kBack},
    {kSounds, option(settings::kOptVoices), option(settings::kOptReach), kDefault, kBack},
    {kTurn, option(settings::kOptMorale), option(settings::kOptMusouPause), option(settings::kOptReward), kCall, option(settings::kOptPickup), kDefault, kBack},
    {kBattle, kSoldiersShown, kSquad, kFighting, kDefault, kBack}};
const settings::OptionRow *option_of(Row row) { return row >= kFirstOption ? &settings::kOptionRows[static_cast<std::size_t>(row - kFirstOption)] : nullptr; }
bool names_show() { return g_page == kNames; }
bool effects_show() { return g_page == settings::kInEffects; }
Row row_at(int i) { return kOrders[g_page][static_cast<std::size_t>(i)]; }

constexpr bool on_off(Row row) { return row == kWide || row == kFsr || row == kSmooth || row == kTurn || (row >= kFirstOption && settings::on_off(settings::kOptionRows[static_cast<std::size_t>(row - kFirstOption)])); }

// The effects: a preset, each of them, and the same two last rows. The names: BACK alone comes after them.
constexpr int kShown = 8;  // settings that fit
int rows() { return names_show() ? settings::kCategories + 1 : effects_show() ? settings::kEffects + 3 : static_cast<int>(kOrders[g_page].size()); }
int settings_rows() { return rows() - (names_show() ? 1 : 2); }
bool is_default(int i) { return !names_show() && i == rows() - 2; }
bool is_back(int i) { return i == rows() - 1; }
const char *label_of(int i) {
    if (names_show()) return is_back(i) ? "BACK" : settings::kCategoryRows[static_cast<std::size_t>(i)].label;
    if (!effects_show()) return option_of(row_at(i)) ? option_of(row_at(i))->label : kLabels[row_at(i)];
    return is_back(i) ? "BACK" : is_default(i) ? "DEFAULT" : i ? settings::kEffectRows[i - 1].label : "PRESET";
}
// Where a row is on the page, from the top; -1: not in sight.
int place_of(int i) {
    if (i >= settings_rows()) return kShown + 2 + i - rows();
    return i >= g_top && i < g_top + kShown ? i - g_top : -1;
}
// The chosen row in sight, with one more beyond it where there is one.
void scroll_to(int at) {
    const int n = settings_rows();
    if (at >= n) return;
    g_top = std::clamp(g_top, std::max(0, std::min(at + 2, n) - kShown), std::max(0, at - 1));
}

float row_y(int place) { return 70.0f + 32.0f * static_cast<float>(place) + (place >= 8 ? 4.0f : 0.0f); }

// Where a setting stands among its steps, and how many there are.
struct Step { int at, count; };
Step step_of(Row row, const Values &v) {
    using namespace settings;
    if (const OptionRow *o = option_of(row)) {
        const int at = v.options[static_cast<std::size_t>(row - kFirstOption)];
        return {on_off(*o) ? 1 - at : at, o->count};   // (ON stands on the left)
    }
    switch (row) {
    case kView: return {nearest(kViews, v.view_distance), static_cast<int>(kViews.size())};
    case kTroops: return {nearest(kSoldiers, v.soldier_range <= 0.0f ? 0.0f : v.soldier_range), static_cast<int>(kSoldiers.size())};
    case kSoldiersShown: return {nearest(kUnits, v.unit_limit), static_cast<int>(kUnits.size())};
    case kBattle: return {nearest(kBattleSizes, v.battle_size), static_cast<int>(kBattleSizes.size())};
    case kSquad: return {static_cast<int>(v.squad_size) - 1, static_cast<int>(settings::kMostSquad)};
    case kResolution: return {nearest(kScales, v.scale), static_cast<int>(kScales.size())};
    case kCpu: return {nearest(kCpuSpeeds, v.ee_rate), static_cast<int>(kCpuSpeeds.size())};
    case kWide: return {v.widescreen ? 0 : 1, 2};
    case kFsr: return {v.fsr ? 0 : 1, 2};
    case kSmooth: return {v.smooth_text ? 0 : 1, 2};
    case kModels: return {v.soldier_models == 0 ? 0 : v.soldier_models == 2 ? 1 : 2, 3};
    case kFighting: return {nearest(kFighters, v.soldier_fighters), static_cast<int>(kFighters.size())};
    case kSounds: return {v.battle_sounds == 1 ? 0 : v.battle_sounds ? 1 : 2, 3};
    case kFov: return {nearest(kFovs, v.fov), static_cast<int>(kFovs.size())};
    case kAngle: return {nearest(kCameraAngles, v.camera_angle), static_cast<int>(kCameraAngles.size())};
    case kTurn: return {v.turn_lock ? 0 : 1, 2};
    case kCall: return {static_cast<int>(v.horse_call), 3};
    case kSpeed: return {nearest(kCameraSpeeds, v.camera_speed), static_cast<int>(kCameraSpeeds.size())};
    default: return {0, 0};
    }
}

void set_step(Row row, Values &v, int at) {
    using namespace settings;
    if (const OptionRow *o = option_of(row)) {
        v.options[static_cast<std::size_t>(row - kFirstOption)] = static_cast<std::uint8_t>(on_off(*o) ? 1 - at : at);
        return;
    }
    switch (row) {
    case kView: v.view_distance = kViews[at]; break;
    case kTroops: v.soldier_range = kSoldiers[at]; break;
    case kSoldiersShown: v.unit_limit = kUnits[at]; break;
    case kBattle: v.battle_size = kBattleSizes[at]; break;
    case kSquad: v.squad_size = static_cast<std::uint32_t>(at + 1); break;
    case kResolution: v.scale = kScales[at]; break;
    case kCpu: v.ee_rate = kCpuSpeeds[at]; break;
    case kWide: v.widescreen = at == 0 ? 1u : 0u; break;
    case kFsr: v.fsr = at == 0 ? 1u : 0u; break;
    case kSmooth: v.smooth_text = at == 0 ? 1u : 0u; break;
    case kModels: v.soldier_models = at == 0 ? 0u : at == 1 ? 2u : 1u; break;
    case kFighting: v.soldier_fighters = kFighters[at]; break;
    case kSounds: v.battle_sounds = at == 0 ? 1u : at == 1 ? 2u : 0u; break;
    case kFov: v.fov = kFovs[at]; break;
    case kAngle: v.camera_angle = kCameraAngles[at]; break;
    case kTurn: v.turn_lock = at == 0 ? 1u : 0u; break;
    case kCall: v.horse_call = static_cast<std::uint32_t>(at); break;
    case kSpeed: v.camera_speed = kCameraSpeeds[at]; break;
    default: break;
    }
}

// A change counts at once, and goes to the file when the changing is over: writing it at every step is felt.
void keep(const Values &v) {
    settings::set(v);
    g_unsaved = 45;
}
void write_down() {
    if (!g_unsaved) return;
    g_unsaved = 0;
    if (!settings::save()) std::fprintf(stderr, "[menu] settings not saved (no --settings file)\n");
}

std::string say(const char *format, auto... values) {
    char text[160];
    std::snprintf(text, sizeof text, format, values...);
    return text;
}

Step step_at(int i, const Values &v) {
    if (names_show()) return {0, 0};
    if (!effects_show()) return step_of(row_at(i), v);
    if (i == 0) return {settings::nearest_preset(v.effects), static_cast<int>(settings::kPresets.size())};
    return i < settings_rows() ? Step{v.effects[i - 1], settings::kEffectRows[i - 1].count} : Step{0, 0};
}
void step_to(int i, Values &v, int at) {
    if (!effects_show()) set_step(row_at(i), v, at);
    else if (i == 0) v.effects = settings::preset_on(v.effects, at);
    else v.effects[i - 1] = static_cast<std::uint8_t>(at);
}

// "1920 x 672": what is really drawn, in 4:3 and in 16:9 (the game draws 224 rows and shows each twice: gs.cpp, halved).
std::string picture_size(std::uint32_t scale) { return say("%u x %u", 640 * scale, 224 * scale); }

std::string value_of(Row row, const Values &v) {
    if (const settings::OptionRow *o = option_of(row)) return on_off(row) ? "" : o->names[v.options[static_cast<std::size_t>(row - kFirstOption)]];
    switch (row) {
    case kView: return say("%gx", static_cast<double>(v.view_distance));
    case kTroops: return v.soldier_range <= 0.0f ? "As view" : say("%gx", static_cast<double>(v.soldier_range));
    case kSoldiersShown: return v.unit_limit ? say("%u", v.unit_limit) : "Auto";
    case kBattle: return say("%u", v.battle_size);
    case kSquad: return settings::kSquadNames[v.squad_size];
    case kResolution: return picture_size(v.scale);
    case kCpu: return say("%u%%", v.ee_rate);
    case kModels: return v.soldier_models == 0 ? "Normal" : v.soldier_models == 2 ? "Mixed" : "Light";
    case kFighting: return v.soldier_fighters ? say("%u", v.soldier_fighters) : "No limit";
    case kSounds: return v.battle_sounds == 1 ? "Calm" : v.battle_sounds ? "Livelier" : "All";
    case kFov: return say("%.0f", static_cast<double>(v.fov));
    case kAngle: return v.camera_angle ? say("%u", v.camera_angle) : "Original";
    case kSpeed: return say("%u", v.camera_speed);
    case kCall: return v.horse_call == 0 ? "Off" : v.horse_call == 1 ? "L3" : "D-pad Up";
    default: return "";
    }
}

std::string value_at(int i, const Values &v) {
    if (names_show()) return "";
    if (!effects_show()) return value_of(row_at(i), v);
    if (i == 0) return settings::preset_of(v.effects) < 0 ? "Custom" : settings::kPresetNames[settings::preset_of(v.effects)];
    return settings::kEffectRows[i - 1].names[v.effects[i - 1]];
}

struct About { std::string text, note; };
About about(Row row, const Values &v) {
    const std::uint32_t battle = settings::battle_squad_size();
    if (const settings::OptionRow *o = option_of(row)) {
        const int at = v.options[static_cast<std::size_t>(row - kFirstOption)];
        About a{o->about, o->note};
        if (row == option(settings::kOptGround) && at >= 3) a.note = "For fast graphics cards.";
        const bool one_line = a.text.find('\n') == std::string::npos;
        if (row == option(settings::kOptScreen)) a.text += at == 0 ? "\nIn a window. F11 switches." : at == 1 ? "\nF11 switches." : "\nIt sets the screen itself.";
        else if (row == option(settings::kOptVsync)) a.text += at ? "\nEven, without tearing." : "\nOff: at once, but they may tear.";
        else if (row == option(settings::kOptRate)) a.note = !at ? "" : v.options[settings::kOptVsync] ? "VSYNC limits it to your screen." : at == 4 ? "As many as your PC can." : "";
        else if (row == option(settings::kOptRenderer)) a.text += v.effects[settings::kFxDlss] ? "\nDLSS always uses DirectX." : "\nTry another if the game runs badly.";
        else if (row == option(settings::kOptStick)) a.text += at == 2 ? "\nUp and down the other way round." : at ? "\nUp and down too." : "\nOff, as in the original game.";
        else if (row == option(settings::kOptMorale)) a.text += at == 0 ? "\n1 in 4: yours alone, by half a star." : at == 1 ? "\n1 in 4: every officer's, by a star." : at == 2 ? "\n1 in 4: one officer's, by a star." : "\n1 in 4: every officer's, all the way.";
        else if (row == option(settings::kOptBars)) a.text += at == 0 ? "\nAs in the original game." : at == 1 ? "\nOne for a squad, with a block for each." : "\nEach in a metal frame.";
        else if (one_line) a.text += at == o->usual ? "\nAs in the original game." : say("\n%s the original.", at == 1 ? "2 times" : at == 2 ? (row == option(settings::kOptGround) ? "4 times" : "3 times") : at == 3 ? (row == option(settings::kOptGround) ? "8 times" : "4 times") : "16 times");
        return a;
    }
    switch (row) {
    case kView:
        return {v.view_distance == 1.0f ? "How far you can see.\nAs in the original game." : say("How far you can see.\n%g times as far as the original.", static_cast<double>(v.view_distance)), ""};
    case kTroops:
        if (v.soldier_range <= 0.0f) return {"How far away soldiers show.\nThe same as the view distance.", ""};
        return {v.soldier_range == 1.0f ? "How far away soldiers show.\nAs in the original game." : say("How far away soldiers show.\n%g times as far as the original.", static_cast<double>(v.soldier_range)), ""};
    case kSoldiersShown:
        if (!v.unit_limit) return {"The most soldiers in view.\nAs many as run smoothly.", ""};
        return {v.unit_limit == 22 ? "The most soldiers in view.\n22, as in the original game." : say("The most soldiers in view.\n%u, originally 22.", v.unit_limit), ""};
    case kBattle:
        return {v.battle_size == 128 ? "Soldiers on the field at once.\n128, as in the original game." : say("Soldiers on the field at once.\n%u, originally 128.", v.battle_size), "From the next battle."};
    case kSquad: {
        About a{v.squad_size == 1 ? "Soldiers in each squad.\nAs in the original game." : say("Soldiers in each squad.\n%u, originally 5.", settings::kSquadMen[v.squad_size]), ""};
        a.note = battle && v.squad_size != battle ? "From the next battle." : "";
        return a;
    }
    case kResolution:
        return {v.scale == 1 ? "Sharpness of the picture.\nAs in the original game." : "Sharpness of the picture.", v.scale != settings::startup_scale() ? "After restarting the game." : ""};
    case kCpu:
        return {v.ee_rate == 100 ? "Speed of the console.\nBig battles slow down, as on a PS2." : say("Speed of the console.\n%u%%, so big battles run smoothly.", v.ee_rate), ""};
    case kWide:
        return {v.widescreen ? "Shape of the picture.\n16:9, with a wider view." : "Shape of the picture.\n4:3, as in the original game.", (v.widescreen != 0) != g_options.widescreen ? "After restarting the game." : ""};
    case kSmooth:
        return {v.smooth_text ? "Letters and menu pictures.\nWith smooth edges." : "Letters and menu pictures.\nAs in the original game.", ""};
    case kFsr:
        return {"A clearer picture when RESOLUTION\nis lower than your screen's.", ""};
    case kModels:
        return {v.soldier_models == 0 ? "How detailed soldiers are.\nAs in the original game." : v.soldier_models == 2 ? "How detailed soldiers are.\nLighter ones far away." : "How detailed soldiers are.\nLighter ones, the fastest.", "From the next battle."};
    case kFighting:
        return {v.soldier_fighters == 5 ? "Soldiers who fight one enemy soldier\nat once. 5, as in the original game." : v.soldier_fighters ? say("Soldiers who fight one enemy soldier\nat once. %u, originally 5.", v.soldier_fighters) : "Soldiers who fight one enemy soldier\nat once. As many as there are.", ""};
    case kSounds:
        return {v.battle_sounds == 1 ? "How much of a big battle is heard.\nWhat is close to you." : v.battle_sounds ? "How much of a big battle is heard.\nMore of what is around you." : "How much of a big battle is heard.\nEverything.", ""};
    case kFov:
        return {v.fov < 41.6f ? "How wide the view is in battle.\nAs in the original game." : say("How wide the view is in battle.\n%.0f degrees, originally 41.", static_cast<double>(v.fov)), ""};
    case kAngle:
        return {v.camera_angle ? "Height of the camera in battle.\nRaised, looking down." : "Height of the camera in battle.\nAs in the original game.", ""};
    case kTurn:
        return {v.turn_lock ? "Attacks hold you to one direction.\nAs in the original game." : "Attacks do not hold your direction.\nThe left stick turns you.", ""};
    case kCall:
        return {v.horse_call == 0 ? "A button brings your horse to you.\nOff, as in the original game." : v.horse_call == 1 ? "L3 or key 3 brings your horse.\nHold it to get on as well." : "Up on the D-pad brings your horse.\nHold it to get on as well.", ""};
    case kSpeed:
        return {"How fast the right stick turns\nthe camera in battle.", ""};
    case kDefault: return {g_page != settings::kInSystem ? "Sets this page as in the original\ngame." : "Sets this page as in the original\ngame, with CPU power at 200%.", ""};
    default: return {"Returns to the categories.", ""};
    }
}

About about_at(int i, const Values &v) {
    if (names_show()) return {is_back(i) ? "Returns to the options." : settings::kCategoryRows[static_cast<std::size_t>(i)].about, ""};
    if (!effects_show()) return about(row_at(i), v);
    if (is_back(i)) return {"Returns to the categories.", ""};
    if (is_default(i)) return {"Sets this page as in the original\ngame: every effect off.", ""};
    About a;
    if (i == 0) {
        const int preset = settings::preset_of(v.effects);
        a.text = std::string("All effects of this page at once.\n") + (preset < 0 ? "Your own choice." : preset == 0 ? "Off, as in the original game." : say("%s.", settings::kPresetNames[preset]));
        if (preset >= 3) a.note = "For fast graphics cards.";
    } else {
        const auto &row = settings::kEffectRows[i - 1];
        const int step = v.effects[i - 1];
        a.text = std::string(row.about) + "\n" + (step == 0 ? "As in the original game." : say("%s.", row.names[step]));
        if (i - 1 == settings::kFxDlss) {
            if (!step) a.text = std::string(row.about) + "\nOff: FSR 2 does them.";
#ifdef PS2_GPU
            else if (gs::gpu::dlss_state() == 0) a.note = "After restarting the game.";
            else if (gs::gpu::dlss_state() < 0) a.note = "Not on this PC.";
#endif
        }
        else if (i - 1 == settings::kFxWeatherKind && !step) a.text = std::string(row.about) + "\nEach battlefield's own.";
        else if (i - 1 == settings::kFxWeatherKind && !v.effects[settings::kFxWeather]) a.note = "Best with WEATHER on.";
        else if (i - 1 == settings::kFxSun && !v.effects[settings::kFxShadows]) a.note = "Needs SHADOWS.";
        else if ((i - 1 == settings::kFxShadows || i - 1 == settings::kFxShade) && step >= 3) a.note = "For fast graphics cards.";
    }
#ifdef PS2_GPU
    if (!gs::gpu::effects_possible()) a.note = "Not on this graphics card.";
#endif
    return a;
}

// Hands a text to the game's text routine, as the menu's other pages do.
void write_text(const Cpu &c, std::uint32_t run, const std::string &text, int x, int y, int width, int height, int colour) {
    const std::uint32_t at = kTexts + run * 0x100u;
    for (std::size_t i = 0; i <= text.size() && i < 0xFF; ++i) st8(at + static_cast<std::uint32_t>(i), i < text.size() ? static_cast<std::uint8_t>(text[i]) : 0);
    g_guest.call(c, kText, {at, run, static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y), 0xA0u, 0x0Cu, 0x15u, 0x2Au},
                 {colour, -1, static_cast<std::int32_t>(kPage), 0, width, height});
}

// The menu's own table entry of a sprite, placed as 0x5BA4A0 does it.
void place(std::uint32_t n, std::uint32_t alpha) {
    const std::uint32_t t = kSpriteTable + n * 0x24u, s = sprite(n);
    const std::int32_t x = static_cast<std::int32_t>(ld32(t + 0x10)), y = static_cast<std::int32_t>(ld32(t + 0x14)), w = static_cast<std::int32_t>(ld32(t + 8)), h = static_cast<std::int32_t>(ld32(t + 0xC));
    st32(mark_of(n), kPage);
    st32(s + 0x90, static_cast<std::uint32_t>((x * 16 + 0x6C00) & 0xFFFF) | static_cast<std::uint32_t>(y * 8 + 0x7900) << 16);
    st32(s + 0x94, ld32(t + 0x1C));
    st32(s + 0xA0, static_cast<std::uint32_t>(((x + w) * 16 + 0x6C00) & 0xFFFF) | static_cast<std::uint32_t>((y + h) * 8 + 0x7900) << 16);
    st32(s + 0xA4, ld32(t + 0x1C));
    st32(s + 0x80, 0x00808080u | alpha << 24);
}

// The ring shows: the tables the game reads get their entries for the new ball and page.
void set_tables() {
    const auto put = [](std::uint32_t at, std::uint32_t v) { if (ld32(at) != v) st32(at, v); };
    put(kInputTable + 4 * kRing, kCave);
    put(kInputTable + 4 * kPage, kCave);
    put(kEnterTable + 4 * kPage, kEnterPage);
    // The place of ball 10 and its angle: straight down, half-way between its neighbours'.
    put(kRingOrder + 4 * kRingRow, (kFreeWord - kRingAngles) / 4);
    put(kFreeWord, std::bit_cast<std::uint32_t>(kRingAngle));
}

// The resolution is chosen from a list.
bool lists(int i) { return !names_show() && !effects_show() && i < settings_rows() && row_at(i) == kResolution; }

void placed(const Cpu &c, std::uint32_t page) {
    if (page == kRing) set_tables();
    if (page != kPage) return;
    if (g_unsaved == 1) write_down();
    else if (g_unsaved) --g_unsaved;
    const std::uint32_t g = area();
    for (const std::uint32_t n : {0u, 2u, 3u}) place(n, 0x60);
    place(kFade, 0x80);
    place(kRowLit, 0x80);
    // The bottom bar: Select, Change, Exit on a setting; Select, Enter, Exit on the last two rows.
    const int at = static_cast<int>(std::min<std::uint32_t>(ld32(g + 0x110) == kPage ? ld32(g + 0x118) : g_row, static_cast<std::uint32_t>(rows() - 1)));
    for (std::uint32_t i = 0; i < 6; ++i) st32(kBarTable + kPage * 24 + 4 * i, !names_show() && at < settings_rows() && !lists(at) ? 46 : 47);
    scroll_to(at);

    const Values v = settings::get();
    std::uint32_t run = 0;
    if (g_list) {
        for (int i = 0; i < static_cast<int>(settings::kScales.size()); ++i)
            write_text(c, run++, picture_size(settings::kScales[i]), 292, static_cast<int>(row_y(i)) + 8, 200, 24, i == g_pick ? 4 : 7);
    } else for (int i = 0; i < settings_rows(); ++i)
        if (const int spot = place_of(i); spot >= 0)
            if (const std::string text = value_at(i, v); !text.empty()) write_text(c, run++, text, lists(i) ? 256 : 482, static_cast<int>(row_y(spot)) + 8, lists(i) ? 200 : 110, 24, i == at ? 4 : 7);
    if (!names_show()) write_text(c, run++, say("%s: %s  %d/%d", buttons::xbox() ? "LB/RB" : "L1/R1", settings::kCategoryRows[static_cast<std::size_t>(g_page)].name, g_page + 1, static_cast<int>(settings::kCategories)), 380, 34, 220, 24, 7);
    const About a = about_at(at, v);
    write_text(c, run++, a.text, 238, 334, 360, 44, 7);
    if (!a.note.empty()) write_text(c, run++, a.note, 238, 376, 360, 22, 4);
}

// --- drawing ---

Colour shade_of(std::uint32_t n) {
    const std::uint32_t c = ld32(sprite(n) + 0x80);
    return {c & 0xFF, (c >> 8) & 0xFF, (c >> 16) & 0xFF, c >> 24};
}
Colour times(Colour c, float light, float alpha = 1.0f) {
    const auto part = [](std::uint32_t v, float f) { return static_cast<std::uint32_t>(std::clamp(static_cast<float>(v) * f, 0.0f, 255.0f)); };
    return {part(c.r, light), part(c.g, light), part(c.b, light), part(c.a, alpha)};
}

void draw_ring(Packet &p) {
    const Colour c = shade_of(kRingLabel);
    // The ball: where the fifth one is, turned on to the bottom of the ring around its middle.
    if (ld32(mark_of(kBall + 4)) == kRing) {
        const std::uint32_t s = sprite(kBall + 4), a = ld32(s + 0x90), b = ld32(s + 0xA0);
        const auto px = [](std::uint32_t v) { return (static_cast<float>(v & 0xFFFF) - 0x6C00) / 16; };
        const auto py = [](std::uint32_t v) { return (static_cast<float>(v >> 16) - 0x7900) / 8; };
        const float half = (px(b) - px(a)) / 2, dx = (px(a) + px(b)) / 2 - 326, dy = (py(a) + py(b)) / 2 - 230;
        const float turn = kRingAngle - kNeighbourAngle, x = 326 + dx * std::cos(turn) - dy * std::sin(turn), y = 230 + dx * std::sin(turn) + dy * std::cos(turn);
        p.piece(kWidgets, 56, 0, 56, 56, x - half, y - half, 2 * half, 2 * half, 0x27, shade_of(kBall + 4));
    }
    // The label: the left end of MOVIE GALLERY's, the plain part and the right end of SOUND's.
    constexpr float kX = 240, kY = 350, kLeft = 28, kPlain = 32, kRight = 15;
    constexpr int kTiles = 4;
    const auto frame = [&](std::uint32_t picture, float left_u, float left_v, float plain_u, float right_u, float v, Colour shade) {
        p.piece(picture, left_u, left_v, kLeft, 35, kX, kY, 32, shade);
        for (int i = 0; i < kTiles; ++i) p.piece(picture, plain_u, v, kPlain, 35, kX + kLeft + kPlain * static_cast<float>(i), kY, 32, shade);
        p.piece(picture, right_u, v, kRight, 35, kX + kLeft + kPlain * kTiles, kY, 32, shade);
    };
    frame(kBoxes, 68, 240, 3, 184, 80, c);
    p.piece(kDrawn, 0, 0, 40, 30, kX + 14, kY + 4, 34, 26, 32, times(c, 0.9f));
    word(p, "GRAPHICS", kX + 107, kY + 13, 120, 32, times(c, 0.8f));
    if (ld32(mark_of(kRingLit)) == kRing) {
        frame(kRingLight, 60, 241, 112, 184, 81, shade_of(kRingLit));
        st32(mark_of(kRingLit), 0);
    }
}

void draw_page(Packet &p) {
    const Colour c = shade_of(kFade);
    const std::uint32_t g = area();
    const Values v = settings::get();
    const std::uint32_t at = ld32(g + 0x110) == kPage ? ld32(g + 0x118) : g_row;
    p.piece(kDrawn, 0, 0, 40, 30, 66, 24, 38, c);
    title(p, 114, 30, 38, c);
    for (int i = 0; i < rows(); ++i) {
        const int spot = place_of(i);
        if (spot < 0) continue;
        const float y = row_y(spot), middle = y + 16;
        // The red box, and the yellow frame over the chosen one: the game's, 40 high, less four plain rows.
        const auto box = [&](std::uint32_t picture, float u, float v0, Colour shade, std::uint32_t z, float x = 18) {
            p.piece(picture, u, v0, 192, 16, x, y, z, shade);
            p.piece(picture, u, v0 + 20, 192, 20, x, y + 16, z, shade);
        };
        box(kBoxes, 272, 288, c, 32);
        // The page's round edge covers the left of the box: centre the name in what is left.
        const float edge = 320 - std::sqrt(295.0f * 295.0f - (middle - 224) * (middle - 224)) + 7, right = 199;
        word(p, label_of(i), (edge + right) / 2, middle - 5, right - edge, 32, c);
        if (static_cast<std::uint32_t>(i) == at) box(kRingLight, 0, 320, shade_of(kRowLit), 36);
        if (g_list || names_show()) continue;
        if (lists(i)) {
            box(kBoxes, 272, 288, c, 32, 236);
            word(p, "V", 414, middle - 5, 20, 32, c);
        } else if (!effects_show() && i < settings_rows() && on_off(row_at(i))) {
            const Step s = step_at(i, v);
            for (int k = 0; k < 2; ++k) {
                const float x = k ? 370.0f : 240.0f;
                p.piece(kWidgets, 112, 64, 32, 32, x, middle - 16, 39, c);
                if (k == s.at) p.piece(kWidgets, 112, 32, 32, 32, x, middle - 16, 40, c);
                p.piece(k == s.at ? kWordsLit : kWords, 0, k ? 96.0f : 72.0f, 96, 24, x + 38, middle - 12, 32, c);
            }
        } else if (i < settings_rows()) {
            const Step s = step_at(i, v);
            p.piece(kWidgets, 24, 268, 232, 12, 236, middle - 6, 32, c);
            p.piece(kWidgets, 112, 0, 16, 27, 233 + 226 * static_cast<float>(s.at) / static_cast<float>(s.count - 1), middle - 12, 34, c);
        }
    }
    if (g_list) {  // the sizes there are; a light by the one in use
        for (int i = 0; i < static_cast<int>(settings::kScales.size()); ++i) {
            const float y = row_y(i);
            const auto box = [&](std::uint32_t picture, float u, float v0, Colour shade, std::uint32_t z) {
                p.piece(picture, u, v0, 192, 16, 274, y, z, shade);
                p.piece(picture, u, v0 + 20, 192, 20, 274, y + 16, z, shade);
            };
            box(kBoxes, 272, 288, c, 32);
            if (i == g_pick) box(kRingLight, 0, 320, shade_of(kRowLit), 36);
            p.piece(kWidgets, 112, 64, 32, 32, 236, y, 39, c);
            if (settings::kScales[i] == v.scale) p.piece(kWidgets, 112, 32, 32, 32, 236, y, 40, c);
        }
    }
    if (settings_rows() > kShown) {  // how far down the page this is
        const float n = static_cast<float>(settings_rows()), tall = 32.0f * kShown - 12;
        p.piece(kWidgets, 369, 233, 6, 6, 584, 76, 4, tall, 32, times({0x20, 0x14, 0x08, 0x50}, 1, static_cast<float>(c.a) / 128));
        p.piece(kWidgets, 369, 233, 6, 6, 584, 76 + tall * static_cast<float>(g_top) / n, 4, tall * kShown / n, 34, times({0x70, 0x3A, 0x08, 0x70}, 1, static_cast<float>(c.a) / 128));
    }
    // The green box of the explanation (SOUND's: a white texel, tinted).
    p.piece(kWidgets, 369, 233, 6, 6, 228, 331, 328, 68, 32, times({0x00, 0x22, 0x02, 0x20}, 1, static_cast<float>(c.a) / 128));
    st32(mark_of(kFade), 0);
    st32(mark_of(kRowLit), 0);
}

// The background has just been added to the frame's list: this file's packet comes next.
void send(const Cpu &c) {
    const bool ring = ld32(mark_of(kRingLabel)) == kRing, page = ld32(mark_of(kFade)) == kPage;
    if (!ring && !page) return;
    const std::uint32_t frame = ld32(0x70003FFCu) & 1u;
    Packet p(kPackets + frame * kPacketRoom);
    // The drawn letters.
    p.begin();
    p.reg(0x50, static_cast<std::uint64_t>(kArtBlock) << 32 | static_cast<std::uint64_t>(kArtW / 64) << 48);
    p.reg(0x51, 0);
    p.reg(0x52, kArtW | static_cast<std::uint64_t>(kArtH) << 32);
    p.reg(0x53, 0);
    p.reg(0x3F, 0);
    const std::uint32_t image = p.at + 16;
    p.end(kArtW * kArtH * 4);
    const auto &pixels = art();
    for (std::uint32_t i = 0; i < kArtW * kArtH; i += 2) st64(image + 4 * i, pixels[i] | static_cast<std::uint64_t>(pixels[i + 1]) << 32);
    p.begin();
    p.reg(0x3F, 0);
    p.reg(0x43, 0x8000000044ull);
    p.reg(0x48, 0x5000D);
    if (ring) draw_ring(p);
    if (page) draw_page(p);
    p.end();
    g_guest.call(c, kAddToList, {c.r[16].w[0], p.start, (p.at - p.start) / 16, 0, 0, 0});
}

// --- input ---

constexpr std::uint64_t kUp = 0x10, kRight = 0x20, kDown = 0x40, kLeft = 0x80, kL1 = 0x400, kR1 = 0x800, kTriangle = 0x1000, kCross = 0x4000;

void go_to(const Cpu &c, std::uint32_t page) {
    const std::uint32_t g = area();
    // Page 22's row would be kept in g+0x178, which belongs to the controller page.
    const std::uint32_t kept = ld32(g + 0x178);
    g_list = false;
    write_down();
    if (page != kPage) g_row = std::min<std::uint32_t>(ld32(g + 0x118), static_cast<std::uint32_t>(rows() - 1));
    else if (g_page != kNames) g_row = static_cast<std::uint32_t>(g_page), g_page = kNames;   // (left with a reset)
    else if (g_row >= settings::kCategories) g_row = 0;
    g_guest.call(c, kGoTo, {page, 0x84u});
    st32(g + 0x178, kept);
    if (page == kPage) st32(g + 0x118, g_row);
}

// The answer in v0; v1 stays 0 when the frame is dealt with.
void ring_input(Cpu &c) {
    const std::uint64_t pressed = ld64(g_gp - 0x7838u), held = ld64(g_gp - 0x7840u);
    const std::uint32_t row = area() + 0x118u, at = ld32(row);
    const auto move = [&](std::uint32_t to) {
        st32(row, to);
        sound(c, 1);
    };
    set32(c.r[2], 0);
    if (at == kRingRow) {
        if (held & kUp) return move(g_from_right ? 9 : 4);
        if (held & kDown) return move(g_from_right ? 5 : 0);
        if (held & kLeft) return move(4);
        if (held & kRight) return move(9);
        if (pressed & kCross) {
            sound(c, 3);
            go_to(c, kPage);
            set32(c.r[2], 1);
            return;
        }
        if (!(pressed & kTriangle)) return;
    } else if (((at == 4 || at == 9) && (held & kDown)) || ((at == 0 || at == 5) && (held & kUp))) {
        g_from_right = at >= 5;
        return move(kRingRow);
    }
    set32(c.r[3], kRingInput);
}

// Everything of a row's as it is in the original game.
void reset(Row row, Values &v) {
    const Values original;
    if (option_of(row)) {
        const auto o = static_cast<std::size_t>(row - kFirstOption);
        if (o != settings::kOptScreen) v.options[o] = settings::kUsualOptions[o];
        return;
    }
    switch (row) {
    case kView: v.view_distance = 1.0f; break;
    case kTroops: v.soldier_range = 1.0f; break;
    case kSoldiersShown: v.unit_limit = 22; break;
    case kBattle: v.battle_size = 128; break;
    case kSquad: v.squad_size = 1; break;
    case kResolution: v.scale = original.scale; break;
    case kCpu: v.ee_rate = original.ee_rate; break;
    case kWide: v.widescreen = original.widescreen; break;
    case kFov: v.fov = original.fov; break;
    case kAngle: v.camera_angle = original.camera_angle; break;
    case kSpeed: v.camera_speed = original.camera_speed; break;
    case kTurn: v.turn_lock = original.turn_lock; break;
    case kCall: v.horse_call = original.horse_call; break;
    case kFsr: v.fsr = original.fsr; break;
    case kSmooth: v.smooth_text = 0; break;
    case kModels: v.soldier_models = 0; break;
    case kFighting: v.soldier_fighters = 5; break;
    case kSounds: v.battle_sounds = 0; break;
    default: break;
    }
}

// To another category, or to their names.
void turn_to(int page) {
    const std::uint32_t row = area() + 0x118u;
    if (!names_show()) g_left_at[g_page] = ld32(row);
    const std::uint32_t at = page == kNames ? static_cast<std::uint32_t>(g_page) : g_left_at[page];
    g_page = page;
    g_top = 0;
    st32(row, std::min<std::uint32_t>(at, static_cast<std::uint32_t>(rows() - 1)));
}

void page_input(Cpu &c) {
    const std::uint64_t pressed = ld64(g_gp - 0x7838u), held = ld64(g_gp - 0x7840u);
    const std::uint32_t g = area(), n = static_cast<std::uint32_t>(rows()), at = std::min<std::uint32_t>(ld32(g + 0x118), n - 1);
    const int row = static_cast<int>(at);
    set32(c.r[2], 0);
    if (g_list && !lists(row)) g_list = false;
    if (g_list) {
        const int n_sizes = static_cast<int>(settings::kScales.size());
        if (pressed & kCross) {
            Values v = settings::get();
            v.scale = settings::kScales[g_pick];
            keep(v);
            g_list = false;
            sound(c, 3);
        } else if (pressed & kTriangle) {
            g_list = false;
            sound(c, 4);
        } else if (held & (kUp | kDown)) {
            g_pick = (g_pick + (held & kUp ? n_sizes - 1 : 1)) % n_sizes;
            sound(c, 1);
        }
        return;
    }
    if (!names_show() && ((pressed & kTriangle) || ((pressed & kCross) && is_back(row)))) {
        sound(c, 4);
        write_down();
        turn_to(kNames);
    } else if ((pressed & kTriangle) || ((pressed & kCross) && is_back(row))) {
        sound(c, 4);
        for (std::uint32_t i = 0; i < 64; ++i) st32(g + 0x1CE0u + 4 * i, 0);
        go_to(c, kRing);
        set32(c.r[2], 1);
    } else if (held & kUp) {
        st32(g + 0x118, (at + n - 1) % n);
        sound(c, 1);
    } else if (held & kDown) {
        st32(g + 0x118, (at + 1) % n);
        sound(c, 1);
    } else if (names_show()) {
        if (!(pressed & kCross)) return;
        turn_to(row);
        sound(c, 3);
    } else if (pressed & (kL1 | kR1)) {
        turn_to((g_page + (pressed & kR1 ? 1 : settings::kCategories - 1)) % settings::kCategories);
        sound(c, 3);
    } else if ((pressed & kCross) && is_default(row) && effects_show()) {
        Values v = settings::get();
        v.effects = {};
        keep(v);
        sound(c, 3);
    } else if ((pressed & kCross) && is_default(row)) {
        Values v = settings::get();
        for (const Row r : kOrders[g_page]) reset(r, v);
        keep(v);
        sound(c, 3);
    } else if (lists(row)) {
        if (!(pressed & (kCross | kLeft | kRight))) return;
        g_list = true;
        g_pick = settings::nearest(settings::kScales, settings::get().scale);
        sound(c, 3);
    } else if ((held & (kLeft | kRight)) && row < settings_rows()) {
        Values v = settings::get();
        const Step s = step_at(row, v);
        const bool own = effects_show() && row == 0 && settings::preset_of(v.effects) < 0;  // (from a choice of one's own to the presets on either side of it)
        const int to = std::clamp(s.at + (held & kRight ? 1 : own ? 0 : -1), 0, s.count - 1);
        if (to == s.at && !own) return;
        step_to(row, v, to);
        keep(v);
        sound(c, !effects_show() && on_off(row_at(row)) ? 1 : 0xE);
    }
}

}  // namespace

bool on_break(Cpu &c, std::uint32_t pc) {
    if (pc != kPlacedBreak && pc != kSendBreak && pc != kInputBreak) return false;
    if (!enabled() || &c != &g_cpu) return true;
    g_gp = c.r[28].w[0];
    if (pc == kPlacedBreak) placed(c, c.r[4].w[0]);
    else if (pc == kSendBreak) {
        if (c.r[19].w[0] == 3) send(c);
    } else if (ld32(area() + 0x110) == kPage) page_input(c);
    else ring_input(c);
    return true;
}

}  // namespace ps2::menu
