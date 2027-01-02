// DW3 XL: which squares of the land are in view (dw3xl/patch_elf.py LAND_*).
//
// The land is a grid of heights, 500 units a square. Once for each view 0x17F140 puts the corners of all
// squares between the view's edges through two matrices (the picture's edges, and a wider one inside which
// nothing needs cutting), and makes two lists of stretches of squares in a row that are in view and of the
// same make: those to be cut at the edges and those that are not. With the view distance at its longest that
// is thousands of corners, each through a call of its own; here four at a time, with the same arithmetic
// (fpu4.hpp): the lists come out the same to the bit.
//
// PS2_LAND=0: the game's own. PS2_LAND_CHECK=1: both, and compared (the game's counts). PS2_LAND_LOG=1: sizes and time.
//
//   0x365220 first column, 0x365224 last, 0x365228 first row, 0x36522C last; *0x2D05B8 columns in all;
//   *0x2D05BC the corners, 0x18 bytes each: +0 height, +4 the make, +0xC bit 0: there is a square.
//   0x369400 the matrix of the edges, 0x3693C0 the wider one.
//   Lists: 0x2D08CC / 0x2D08D8 first and last whole stretch, 0x2D08D0 / 0x2D08D4 of those to be cut,
//   0x2D08DC where the next would go. A stretch: corner, corner in the row below, squares, next, column, row, x, z.
#include "dw3_parallel.hpp"
#include "ps2/fpu.hpp"
#include "ps2/fpu4.hpp"
#include "ps2/generated.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <emmintrin.h>
#include <vector>

namespace ps2::land {

namespace {
constexpr std::uint32_t kBreak = 0x0606C000u, kPackBreak = 0x0606C020u, kBoxBreaks = 0x0606C040u, kBoxCave = 0x24u;  // (three box hooks)
constexpr std::uint32_t kWork = 0x70080000u;      // the game's scratchpad, as patch_elf.py enlarges it: lui s2,0x7008 at 0x17F174
constexpr std::uint32_t kSentinel = 0x0A7FFFF0u;
constexpr std::uint32_t kSide = 0x43FA0000u;      // 500.0
constexpr std::uint32_t kMost = 1024;             // columns

bool g_original = false;

using Rounding = parallel::GameRounding;

struct Stretch {
    std::uint32_t word[8];
};
struct Result {
    std::vector<Stretch> all;
    std::uint32_t whole_first = 0, whole_last = 0, cut_first = 0, cut_last = 0, base = 0;
    std::uint32_t corners = 0;
};

template <fp4::Op K>
inline __m128i op(__m128i acc, __m128i a, __m128i b) {
    __m128i r;
    if (fp::t_chop && fp4::quick<K>(acc, a, b, r)) [[likely]] return r;
    return fp4::exact<K>(acc, a, b, 15);
}
inline __m128i all(std::uint32_t x) { return _mm_set1_epi32(static_cast<int>(x)); }
inline __m128i load(const std::uint32_t *p) { return _mm_loadu_si128(reinterpret_cast<const __m128i *>(p)); }
// A float's bits as a number that compares like it (fp::key).
inline __m128i key(__m128i x) {
    const __m128i size = _mm_and_si128(x, _mm_set1_epi32(0x7FFFFFFF)), sign = _mm_srai_epi32(x, 31);
    return _mm_sub_epi32(_mm_xor_si128(size, sign), sign);
}

// One row's corners: bits 0-5 outside which edges, 6-11 outside which of the wider ones, 15: no square here.
struct Row {
    std::uint16_t out[kMost + 8];
};
std::vector<Row> g_rows;
struct Job {
    std::uint32_t m[2][4][4];
    std::uint32_t corner, across, count;
    std::vector<std::uint32_t> z;
} g_job;
std::uint32_t g_x[kMost + 8], g_start[2][4][kMost + 8];  // g_start: x times the first column of a matrix

void row(std::uint32_t line) {
    const Rounding rounding;
    const auto &m = g_job.m;
    const std::uint32_t corner = g_job.corner + line * g_job.across * 24u, z = g_job.z[line], count = g_job.count;
    Row &to = g_rows[line];
    for (std::uint32_t i = 0; i < count; i += 4) {
        const std::uint32_t at = corner + i * 24u;
        const __m128i h = _mm_setr_epi32(static_cast<int>(ld32(at)), static_cast<int>(ld32(at + 24)), static_cast<int>(ld32(at + 48)), static_cast<int>(ld32(at + 72)));
        __m128i out = _mm_setzero_si128();
        for (std::uint32_t k = 0; k < 2; ++k) {
            __m128i v[4];
            for (std::uint32_t n = 0; n < 4; ++n) {
                __m128i acc = load(g_start[k][n] + i);
                acc = op<fp4::Op::madd>(acc, all(m[k][1][n]), h);
                acc = op<fp4::Op::madd>(acc, all(m[k][2][n]), all(z));
                v[n] = op<fp4::Op::madd>(acc, all(m[k][3][n]), all(0x3F800000u));
            }
            const __m128i w = _mm_and_si128(v[3], _mm_set1_epi32(0x7FFFFFFF)), less = _mm_sub_epi32(_mm_setzero_si128(), w);
            for (std::uint32_t n = 0; n < 3; ++n) {
                const __m128i x = key(v[n]);
                out = _mm_or_si128(out, _mm_and_si128(_mm_cmpgt_epi32(x, w), _mm_set1_epi32(1 << (k * 6 + n * 2))));
                out = _mm_or_si128(out, _mm_and_si128(_mm_cmplt_epi32(x, less), _mm_set1_epi32(2 << (k * 6 + n * 2))));
            }
        }
        alignas(16) std::uint32_t o[4];
        _mm_store_si128(reinterpret_cast<__m128i *>(o), out);
        for (std::uint32_t n = 0; n < 4; ++n) to.out[i + n] = static_cast<std::uint16_t>(o[n]);
    }
    for (std::uint32_t i = 0; i < count; ++i)
        if (!(ld32(corner + i * 24 + 12) & 1u)) to.out[i] |= 0x8000u;
}

// 0x17F7E0: 0 not in view, 1 in view, 2 in view and to be cut.
std::uint32_t seen(const Row &above, const Row &below, std::uint32_t i) {
    const std::uint32_t a = above.out[i], b = below.out[i], c = above.out[i + 1], d = below.out[i + 1];
    if ((a & 0x8000u) || (a & b & c & d & 0x3Fu)) return 0;
    return ((a | b | c | d) >> 6) & 0x2Fu ? 2u : 1u;
}

bool work_out(Result &r) {
    const auto first = static_cast<std::int32_t>(ld32(0x00365220u)), last = static_cast<std::int32_t>(ld32(0x00365224u));
    const auto top = static_cast<std::int32_t>(ld32(0x00365228u)), bottom = static_cast<std::int32_t>(ld32(0x0036522Cu));
    const std::uint32_t across = ld32(ld32(0x002D05B8u)) + 1u, corners = ld32(0x002D05BCu);
    if (first < 0 || last < first || last - first + 2 > static_cast<std::int32_t>(kMost) || top < 0 || bottom > 4096 || across > 4097 || ld32(0x0017F174u) != 0x3C127008u) return false;
    const auto count = static_cast<std::uint32_t>(last - first + 2);
    r.all.clear();
    r.whole_first = r.whole_last = r.cut_first = r.cut_last = r.corners = 0;
    r.base = kWork + 2 * (static_cast<std::uint32_t>(last - first) * 16 + 32);
    const Rounding rounding;
    auto &m = g_job.m;
    for (std::uint32_t k = 0; k < 2; ++k)
        for (std::uint32_t i = 0; i < 16; ++i) m[k][i / 4][i % 4] = ld32((k ? 0x003693C0u : 0x00369400u) + i * 4);
    g_x[0] = fp::mul(kSide, fp::cvt_s_w(static_cast<std::uint32_t>(first)));
    for (std::uint32_t i = 1; i < count + 3; ++i) g_x[i] = fp::add(g_x[i - 1], kSide);
    for (std::uint32_t k = 0; k < 2; ++k)
        for (std::uint32_t n = 0; n < 4; ++n)
            for (std::uint32_t i = 0; i < count; i += 4)
                _mm_storeu_si128(reinterpret_cast<__m128i *>(g_start[k][n] + i), op<fp4::Op::mul>(_mm_setzero_si128(), all(m[k][0][n]), load(g_x + i)));
    std::uint32_t z = fp::mul(kSide, fp::cvt_s_w(static_cast<std::uint32_t>(top))), corner = corners + (static_cast<std::uint32_t>(first) + static_cast<std::uint32_t>(top) * across) * 24u;
    const std::uint32_t lines = bottom + 1 < top ? 0u : static_cast<std::uint32_t>(bottom + 2 - top);
    g_job.corner = corner, g_job.across = across, g_job.count = count;
    g_job.z.resize(lines);
    for (std::uint32_t i = 0, at = z; i < lines; ++i, at = fp::add(at, kSide)) g_job.z[i] = at;
    if (g_rows.size() < lines) g_rows.resize(lines);
    if (lines * count > 1500 && parallel::thread_count() > 1) {
        static parallel::Batch b;
        parallel::start_batch(b, g_cpu);
        b.count = lines;
        b.each = [](std::uint32_t line) { row(line); };
        parallel::run_on_all(b);
    } else {
        for (std::uint32_t i = 0; i < lines; ++i) row(i);
    }
    r.corners = lines * count;
    for (std::int32_t line = top; line <= bottom + 1; ++line, corner += across * 24u) {
        if (line > top) {
            const Row &below = g_rows[static_cast<std::size_t>(line - top)], &above = g_rows[static_cast<std::size_t>(line - top) - 1];
            const std::uint32_t over = corner - across * 24u, z_over = fp::sub(z, kSide);
            std::uint32_t kind = 0, begin = 0, make = 0;
            const auto end = [&](std::uint32_t at) {
                const std::uint32_t here = r.base + static_cast<std::uint32_t>(r.all.size()) * 32u;
                std::uint32_t &head = kind == 2 ? r.cut_first : r.whole_first, &tail = kind == 2 ? r.cut_last : r.whole_last;
                if (tail) r.all[(tail - r.base) / 32u].word[3] = here;
                else head = here;
                tail = here;
                r.all.push_back({{over + begin * 24u, corner + begin * 24u, at - begin, 0u, static_cast<std::uint32_t>(first) + begin, static_cast<std::uint32_t>(line) - 1u, g_x[begin], z_over}});
                kind = 0;
            };
            for (std::uint32_t i = 0; i + 1 < count; ++i) {
                const std::uint32_t now = seen(above, below, i), made = now ? ld32(over + i * 24u + 4u) & 0x0FFF0FFFu : 0u;
                if (kind && (now != kind || made != make)) end(i);
                if (now && !kind) kind = now, begin = i, make = made;
            }
            if (kind) end(count - 1);
        }
        z = fp::add(z, kSide);
    }
    return true;
}

void hand_over(const Result &r) {
    for (std::size_t i = 0; i < r.all.size(); ++i)
        for (std::uint32_t k = 0; k < 8; ++k) st32(r.base + static_cast<std::uint32_t>(i) * 32u + k * 4u, r.all[i].word[k]);
    st32(0x002D08CCu, r.whole_first);
    st32(0x002D08D8u, r.whole_last);
    st32(0x002D08D0u, r.cut_first);
    st32(0x002D08D4u, r.cut_last);
    st32(0x002D08DCu, r.base + static_cast<std::uint32_t>(r.all.size()) * 32u);
}

// The game's own, on a Cpu of its own, and whether it says the same.
void check(const Cpu &c, const Result &r) {
    static Cpu w;
    static std::uint64_t passes = 0, wrong = 0;
    w = c;
    w.budget = 0x40000000;
    set32(w.r[31], kSentinel);
    w.pc = kBreak;  // (the hook once more: g_original lets it through)
    g_original = true;
    while (w.pc != kSentinel) {
        if (w.pc & kUnwind) {
            std::fprintf(stderr, "[land-check] the game's own did not come back\n");
            return;
        }
        dispatch(w, 0, 0);
    }
    g_original = false;
    std::uint64_t off = 0;
    const std::uint32_t now[5] = {ld32(0x002D08CCu), ld32(0x002D08D8u), ld32(0x002D08D0u), ld32(0x002D08D4u), ld32(0x002D08DCu)},
                        mine[5] = {r.whole_first, r.whole_last, r.cut_first, r.cut_last, r.base + static_cast<std::uint32_t>(r.all.size()) * 32u};
    for (int k = 0; k < 5; ++k) off += now[k] != mine[k];
    for (std::size_t i = 0; i < r.all.size(); ++i)
        for (std::uint32_t k = 0; k < 8; ++k) off += ld32(r.base + static_cast<std::uint32_t>(i) * 32u + k * 4u) != r.all[i].word[k];
    if (off && ++wrong <= 5) std::fprintf(stderr, "[land-check] %llu words differ: lists %X %X %X %X end %X, here %X %X %X %X end %X\n", static_cast<unsigned long long>(off), now[0], now[1], now[2], now[3], now[4], mine[0], mine[1], mine[2], mine[3], mine[4]);
    if (++passes % 50 == 0) std::fprintf(stderr, "[land-check] %llu passes, %llu differ\n", static_cast<unsigned long long>(passes), static_cast<unsigned long long>(wrong));
}
}

#include "dw3_land_pack.inl"

bool on_break(Cpu &c, std::uint32_t pc) {
    if (pc < kBreak || pc >= kBoxBreaks + 3 * kBoxCave) return false;
    static const bool on = [] { const char *e = std::getenv("PS2_LAND"); return !e || std::atoi(e) != 0; }();
    static const bool checking = std::getenv("PS2_LAND_CHECK") != nullptr, log = std::getenv("PS2_LAND_LOG") != nullptr;
    static Result r;
    if (pc >= kBoxBreaks) {
        c.r[1].d[0] = on ? 1 : 0;
        if (on) box(c, pc == kBoxBreaks, pc, checking);
        return true;
    }
    c.r[2].d[0] = 0;
    if (!on || g_original) return true;
    if (pc == kPackBreak) {
        if (packets(c, checking)) c.r[2].d[0] = 1;
        return true;
    }
    const auto started = log ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    if (!work_out(r)) return true;
    if (checking) check(c, r);
    hand_over(r);
    c.r[2].d[0] = 1;
    c.budget -= static_cast<std::int32_t>(r.corners * 75u);  // (about what the game's own takes: a picture's time stays what it was)
    if (log) {
        static std::uint64_t micro = 0, corners = 0, stretches = 0, n = 0;
        micro += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count());
        corners += r.corners, stretches += r.all.size();
        if (++n % 100 == 0) std::fprintf(stderr, "[land] a pass: %.0f corners, %.0f stretches, %.0f us\n", corners / 100.0, stretches / 100.0, micro / 100000.0), micro = corners = stretches = 0;
    }
    return true;
}

}
