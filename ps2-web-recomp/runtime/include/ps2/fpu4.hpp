#pragma once

// fp::add, fp::sub and fp::mul four at a time, bit for bit what they give lane by lane.
//
// The host's own float instructions do the work, with MXCSR set to cut results off (round toward
// zero), to read denormals as zero and to flush tiny results to zero (Chop below; every function
// here needs it in force). Under those settings a float multiply is fp::mul. A float add is
// fp::add once the smaller operand has lost the bits the PS2's adder never sees: everything
// below one guard bit under the larger operand's last place. What is left over is an exponent of
// 255 going in or coming out, which fp:: takes as a number like any other and the host as an
// infinity or a NaN; either way the host's result lands at the very top of the range, and those
// lanes (rare) are done again by fp::.

#include "fpu.hpp"

#include <cstdint>
#include <emmintrin.h>
#include <xmmintrin.h>

namespace ps2::fp4 {

// Exceptions masked, round toward zero, flush to zero, denormals are zero.
inline constexpr unsigned kCsr = 0xFFC0u;

// MXCSR as these functions need it, for as long as the object lives.
struct Chop {
    unsigned saved;
    Chop() : saved(_mm_getcsr()) { _mm_setcsr(kCsr); }
    ~Chop() { _mm_setcsr(saved); }
    Chop(const Chop &) = delete;
    Chop &operator=(const Chop &) = delete;
};

// The same for a caller that knows what MXCSR holds outside (the thread's usual value) and so
// need not read it: reading MXCSR waits for every float operation still in flight, which around a
// short piece of work costs more than the work.
struct ChopFrom {
    unsigned back;
    explicit ChopFrom(unsigned usual) : back(usual) { _mm_setcsr(kCsr); }
    ~ChopFrom() { _mm_setcsr(back); }
    ChopFrom(const ChopFrom &) = delete;
    ChopFrom &operator=(const ChopFrom &) = delete;
};

#define PS2_FP4_INLINE inline __attribute__((always_inline))
#define PS2_FP4_COLD inline __attribute__((noinline, cold))

PS2_FP4_COLD __m128i redo_mul(__m128i a, __m128i b, __m128i r, int lanes) {
    alignas(16) std::uint32_t x[4], y[4], z[4];
    _mm_store_si128(reinterpret_cast<__m128i *>(x), a);
    _mm_store_si128(reinterpret_cast<__m128i *>(y), b);
    _mm_store_si128(reinterpret_cast<__m128i *>(z), r);
    for (int i = 0; i < 4; ++i)
        if (lanes & (1 << i)) z[i] = fp::mul(x[i], y[i]);
    return _mm_load_si128(reinterpret_cast<const __m128i *>(z));
}

PS2_FP4_COLD __m128i redo_add(__m128i a, __m128i b, __m128i r, int lanes) {
    alignas(16) std::uint32_t x[4], y[4], z[4];
    _mm_store_si128(reinterpret_cast<__m128i *>(x), a);
    _mm_store_si128(reinterpret_cast<__m128i *>(y), b);
    _mm_store_si128(reinterpret_cast<__m128i *>(z), r);
    for (int i = 0; i < 4; ++i)
        if (lanes & (1 << i)) z[i] = fp::add(x[i], y[i]);
    return _mm_load_si128(reinterpret_cast<const __m128i *>(z));
}

// The lanes whose result sits at the top of the range (see above).
PS2_FP4_INLINE int odd(__m128i r) {
    const __m128i top = _mm_cmpgt_epi32(_mm_and_si128(r, _mm_set1_epi32(0x7FFFFFFF)), _mm_set1_epi32(0x7F7FFFFE));
    return _mm_movemask_ps(_mm_castsi128_ps(top));
}

// The lanes at the top of the range in either of two results, with one mask.
PS2_FP4_INLINE int odd2(__m128i r, __m128i s) {
    const __m128i abs = _mm_set1_epi32(0x7FFFFFFF), limit = _mm_set1_epi32(0x7F7FFFFE);
    const __m128i top = _mm_or_si128(_mm_cmpgt_epi32(_mm_and_si128(r, abs), limit), _mm_cmpgt_epi32(_mm_and_si128(s, abs), limit));
    return _mm_movemask_ps(_mm_castsi128_ps(top));
}

// mul and add below without their check of the result (the caller checks: odd, odd2).
PS2_FP4_INLINE __m128i mul_core(__m128i a, __m128i b) { return _mm_castps_si128(_mm_mul_ps(_mm_castsi128_ps(a), _mm_castsi128_ps(b))); }

PS2_FP4_INLINE __m128i add_core(__m128i a, __m128i b) {
    const __m128i exponent = _mm_set1_epi32(0x7F800000);
    const __m128i ea = _mm_and_si128(a, exponent), eb = _mm_and_si128(b, exponent);
    // The operand with the smaller exponent is the one the adder shifts down.
    const __m128i swap = _mm_and_si128(_mm_xor_si128(a, b), _mm_cmpgt_epi32(eb, ea));
    const __m128i small = _mm_xor_si128(b, swap);
    // How far apart they are (shifted left 23, as the exponents are); at least one place, so that
    // operands one place apart or none keep every bit.
    __m128i apart = _mm_sub_epi32(_mm_max_epi16(ea, eb), _mm_min_epi16(ea, eb));
    const __m128i gone = _mm_cmpgt_epi32(apart, _mm_set1_epi32(24 << 23));
    apart = _mm_max_epi16(apart, _mm_set1_epi32(1 << 23));
    // 2^(apart - 1) as a float, then as an integer: its negative is the mask that drops the
    // smaller operand's bits below the guard bit. Past 24 places nothing of it is left.
    const __m128i power = _mm_cvttps_epi32(_mm_castsi128_ps(_mm_add_epi32(apart, _mm_set1_epi32(126 << 23))));
    const __m128i keep = _mm_andnot_si128(gone, _mm_sub_epi32(_mm_setzero_si128(), power));
    const __m128i cut = _mm_and_si128(small, keep);
    return _mm_castps_si128(_mm_add_ps(_mm_castsi128_ps(_mm_xor_si128(a, swap)), _mm_castsi128_ps(cut)));
}

PS2_FP4_INLINE __m128i mul(__m128i a, __m128i b) {
    __m128i r = mul_core(a, b);
    if (const int lanes = odd(r)) [[unlikely]] r = redo_mul(a, b, r, lanes);
    return r;
}

PS2_FP4_INLINE __m128i add(__m128i a, __m128i b) {
    __m128i r = add_core(a, b);
    if (const int lanes = odd(r)) [[unlikely]] r = redo_add(a, b, r, lanes);
    return r;
}

PS2_FP4_INLINE __m128i sub(__m128i a, __m128i b) { return add(a, _mm_xor_si128(b, _mm_set1_epi32(static_cast<int>(0x80000000u)))); }
PS2_FP4_INLINE __m128i madd(__m128i acc, __m128i a, __m128i b) { return add(acc, mul(a, b)); }
PS2_FP4_INLINE __m128i msub(__m128i acc, __m128i a, __m128i b) { return sub(acc, mul(a, b)); }

// The same three with MXCSR left alone, whatever it holds (the "plain" functions, for code that
// cannot keep Chop in force: COP2 instructions among the emulated CPU's own code). The arithmetic
// is done in doubles, where it is exact, cut off there to 24 bits, and brought back to a float
// that then holds it exactly. About three times the work of the functions above.
// need: the lanes the caller will use (bit 0 = lane 0); the others may come back wrong.

// A dest field (bit 8 = lane 0 ... bit 1 = lane 3) as a need argument.
constexpr int lanes_of(unsigned dest) { return static_cast<int>(((dest & 8u) >> 3) | ((dest & 4u) >> 1) | ((dest & 2u) << 1) | ((dest & 1u) << 3)); }

// An operand as fp:: reads it: with an exponent of zero it is a zero, and keeps its sign.
PS2_FP4_INLINE __m128i flush(__m128i x) {
    const __m128i normal = _mm_cmpgt_epi32(_mm_and_si128(x, _mm_set1_epi32(0x7FFFFFFF)), _mm_set1_epi32(0x007FFFFF));
    return _mm_and_si128(x, _mm_or_si128(normal, _mm_set1_epi32(static_cast<int>(0x80000000u))));
}

// Two doubles cut off to 24 significant bits, as floats (in the low two lanes).
PS2_FP4_INLINE __m128 cut_off(__m128d x) { return _mm_cvtpd_ps(_mm_and_pd(x, _mm_castsi128_pd(_mm_set1_epi64x(~0x1FFFFFFFll)))); }

PS2_FP4_INLINE __m128i mul_plain(__m128i a, __m128i b, int need = 15) {
    const __m128 fa = _mm_castsi128_ps(flush(a)), fb = _mm_castsi128_ps(flush(b));
    const __m128 low = cut_off(_mm_mul_pd(_mm_cvtps_pd(fa), _mm_cvtps_pd(fb)));
    const __m128 high = cut_off(_mm_mul_pd(_mm_cvtps_pd(_mm_movehl_ps(fa, fa)), _mm_cvtps_pd(_mm_movehl_ps(fb, fb))));
    const __m128i raw = _mm_castps_si128(_mm_movelh_ps(low, high));
    // A product under the smallest float is zero; the conversion may have rounded one up to exactly
    // the smallest float, so that value is done again along with the lanes at the top.
    const __m128i least = _mm_cmpeq_epi32(_mm_and_si128(raw, _mm_set1_epi32(0x7FFFFFFF)), _mm_set1_epi32(0x00800000));
    __m128i r = flush(raw);
    if (const int lanes = (odd(raw) | _mm_movemask_ps(_mm_castsi128_ps(least))) & need) [[unlikely]] r = redo_mul(a, b, r, lanes);
    return r;
}

PS2_FP4_INLINE __m128i add_plain(__m128i a, __m128i b, int need = 15) {
    const __m128i fa = flush(a), fb = flush(b);
    const __m128i exponent = _mm_set1_epi32(0x7F800000);
    const __m128i ea = _mm_and_si128(fa, exponent), eb = _mm_and_si128(fb, exponent);
    const __m128i swap = _mm_and_si128(_mm_xor_si128(fa, fb), _mm_cmpgt_epi32(eb, ea));
    const __m128i small = _mm_xor_si128(fb, swap);
    __m128i apart = _mm_sub_epi32(_mm_max_epi16(ea, eb), _mm_min_epi16(ea, eb));
    const __m128i gone = _mm_cmpgt_epi32(apart, _mm_set1_epi32(24 << 23));
    apart = _mm_max_epi16(apart, _mm_set1_epi32(1 << 23));
    const __m128i power = _mm_cvttps_epi32(_mm_castsi128_ps(_mm_add_epi32(apart, _mm_set1_epi32(126 << 23))));
    const __m128i keep = _mm_andnot_si128(gone, _mm_sub_epi32(_mm_setzero_si128(), power));
    const __m128 big = _mm_castsi128_ps(_mm_xor_si128(fa, swap)), cut = _mm_castsi128_ps(_mm_and_si128(small, keep));
    const __m128 low = cut_off(_mm_add_pd(_mm_cvtps_pd(big), _mm_cvtps_pd(cut)));
    const __m128 high = cut_off(_mm_add_pd(_mm_cvtps_pd(_mm_movehl_ps(big, big)), _mm_cvtps_pd(_mm_movehl_ps(cut, cut))));
    const __m128i raw = _mm_castps_si128(_mm_movelh_ps(low, high));
    // A sum under the smallest float (two operands that all but cancel) is zero.
    __m128i r = flush(raw);
    if (const int lanes = odd(raw) & need) [[unlikely]] r = redo_add(a, b, r, lanes);
    return r;
}

PS2_FP4_INLINE __m128i sub_plain(__m128i a, __m128i b, int need = 15) { return add_plain(a, _mm_xor_si128(b, _mm_set1_epi32(static_cast<int>(0x80000000u))), need); }
PS2_FP4_INLINE __m128i madd_plain(__m128i acc, __m128i a, __m128i b, int need = 15) { return add_plain(acc, mul_plain(a, b, need), need); }
PS2_FP4_INLINE __m128i msub_plain(__m128i acc, __m128i a, __m128i b, int need = 15) { return sub_plain(acc, mul_plain(a, b, need), need); }

// The plain forms out of line: only a thread without Chop in force takes them (PS2_EE_CHOP=0), so
// the COP2 instructions inlined all through the translated code carry a call, not their bodies.
PS2_FP4_COLD __m128i add_plain_out(__m128i a, __m128i b, int need) { return add_plain(a, b, need); }
PS2_FP4_COLD __m128i sub_plain_out(__m128i a, __m128i b, int need) { return sub_plain(a, b, need); }
PS2_FP4_COLD __m128i mul_plain_out(__m128i a, __m128i b, int need) { return mul_plain(a, b, need); }
PS2_FP4_COLD __m128i madd_plain_out(__m128i acc, __m128i a, __m128i b, int need) { return madd_plain(acc, a, b, need); }
PS2_FP4_COLD __m128i msub_plain_out(__m128i acc, __m128i a, __m128i b, int need) { return msub_plain(acc, a, b, need); }

// For COP2 instructions: the fast forms when the thread keeps MXCSR as they need it (fp::t_chop),
// the plain ones otherwise. Same bits either way.
PS2_FP4_INLINE __m128i add_any(__m128i a, __m128i b, int need = 15) {
    if (fp::t_chop) [[likely]] return add(a, b);
    return add_plain_out(a, b, need);
}
PS2_FP4_INLINE __m128i sub_any(__m128i a, __m128i b, int need = 15) {
    if (fp::t_chop) [[likely]] return sub(a, b);
    return sub_plain_out(a, b, need);
}
PS2_FP4_INLINE __m128i mul_any(__m128i a, __m128i b, int need = 15) {
    if (fp::t_chop) [[likely]] return mul(a, b);
    return mul_plain_out(a, b, need);
}
PS2_FP4_INLINE __m128i madd_any(__m128i acc, __m128i a, __m128i b, int need = 15) {
    if (fp::t_chop) [[likely]] return madd(acc, a, b);
    return madd_plain_out(acc, a, b, need);
}
PS2_FP4_INLINE __m128i msub_any(__m128i acc, __m128i a, __m128i b, int need = 15) {
    if (fp::t_chop) [[likely]] return msub(acc, a, b);
    return msub_plain_out(acc, a, b, need);
}

// The MAC flags of a result (zero, sign and overflow for each lane in dest; dest's bit 8 is lane 0)
// and the status flags that follow from them, sticky bits included.
PS2_FP4_INLINE void flags(std::uint32_t &mac, std::uint32_t &status, __m128i v, unsigned dest) {
    const __m128i w = _mm_shuffle_epi32(v, 0x1B);  // lane 3 first, as the flag bits run
    const unsigned sign = static_cast<unsigned>(_mm_movemask_ps(_mm_castsi128_ps(w)));
    const unsigned zero = static_cast<unsigned>(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(_mm_and_si128(w, _mm_set1_epi32(0x7F800000)), _mm_setzero_si128()))));
    const __m128i abs = _mm_set1_epi32(0x7FFFFFFF);
    const unsigned over = static_cast<unsigned>(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(_mm_and_si128(w, abs), abs))));
    const std::uint32_t m = (zero | (sign << 4) | (over << 12)) & (dest * 0x1011u);
    mac = m;
    const std::uint32_t now = ((m & 0x000Fu) ? 1u : 0u) | ((m & 0x00F0u) ? 2u : 0u) | ((m & 0xF000u) ? 8u : 0u);
    status = (status & 0xFF0u) | now | (now << 6);
}

// The same flags for a result none of whose lanes is at the top of the range (odd: none), which
// is when no lane can be an overflow (0x7FFFFFFF in magnitude). What is left are zero and sign:
// four bits each, lane i in bit i as movemask gives them, looked up at once in a table that holds
// the MAC flags (lane i's in bit 3 - i, as the flag bits run) and the status bits that follow.
constexpr unsigned rev4(unsigned x) { return ((x & 1u) << 3) | ((x & 2u) << 1) | ((x & 4u) >> 1) | ((x & 8u) >> 3); }
struct FlagTable {
    std::uint32_t e[256];
    constexpr FlagTable() : e{} {
        for (unsigned x = 0; x < 256; ++x) {
            const unsigned zero = x & 15u, sign = x >> 4;
            const unsigned now = (zero ? 1u : 0u) | (sign ? 2u : 0u);
            e[x] = rev4(zero) | (rev4(sign) << 4) | ((now | (now << 6)) << 16);
        }
    }
};
inline constexpr FlagTable kFlagTable{};

PS2_FP4_INLINE void flags_no_overflow(std::uint32_t &mac, std::uint32_t &status, __m128i v, unsigned dest) {
    const unsigned lanes = rev4(dest & 15u);  // dest's lanes as movemask numbers them
    const unsigned sign = static_cast<unsigned>(_mm_movemask_ps(_mm_castsi128_ps(v))) & lanes;
    const unsigned zero = static_cast<unsigned>(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(_mm_and_si128(v, _mm_set1_epi32(0x7F800000)), _mm_setzero_si128())))) & lanes;
    const std::uint32_t e = kFlagTable.e[zero | (sign << 4)];
    mac = e & 0xFFFFu;
    status = (status & 0xFF0u) | (e >> 16);
}

// The COP2 arithmetic as the translated code inlines it: the host's result without the per-step
// checks, and whether it may be kept (Chop in force and no lane at the top of the range, so that
// the checks would have changed nothing). When it may not, the caller does it all again exactly
// as before, out of line.
enum class Op { add, sub, mul, madd, msub };

template <Op K>
PS2_FP4_INLINE bool quick(__m128i acc, __m128i a, __m128i b, __m128i &r) {
    const __m128i sign = _mm_set1_epi32(static_cast<int>(0x80000000u));
    if constexpr (K == Op::mul) {
        r = mul_core(a, b);
        return !odd(r);
    } else if constexpr (K == Op::add || K == Op::sub) {
        r = add_core(a, K == Op::sub ? _mm_xor_si128(b, sign) : b);
        return !odd(r);
    } else {
        const __m128i p = mul_core(a, b);
        r = add_core(acc, K == Op::msub ? _mm_xor_si128(p, sign) : p);
        return !odd2(p, r);
    }
}

// The exact result, every check made (the functions above, or the plain ones without Chop).
template <Op K>
PS2_FP4_INLINE __m128i exact(__m128i acc, __m128i a, __m128i b, int need) {
    if constexpr (K == Op::add) return add_any(a, b, need);
    else if constexpr (K == Op::sub) return sub_any(a, b, need);
    else if constexpr (K == Op::mul) return mul_any(a, b, need);
    else if constexpr (K == Op::madd) return madd_any(acc, a, b, need);
    else return msub_any(acc, a, b, need);
}

}
