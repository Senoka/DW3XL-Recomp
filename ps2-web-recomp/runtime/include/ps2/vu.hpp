#pragma once

#include "cpu.hpp"
#include "fpu.hpp"
#include "fpu4.hpp"

#include <cstdint>

namespace ps2::vu {

// The COP2 (VU0 macro) instructions are always inlined into the translated code: there every
// operand but the data is a constant (dest, the registers), so the lane masks, the merge into the
// destination and the flag masks all fold away. Out of line each was a call with a stack frame,
// saved XMM registers and masks built at run time: about a fifth of the game thread's time.
#define PS2_VU_MACRO inline __attribute__((always_inline))

PS2_VU_MACRO bool lane(unsigned dest, int i) { return dest & (8u >> i); }

template <typename F>
PS2_VU_MACRO void apply(Vu0Regs &v, unsigned dest, unsigned fd, F f) {
    Reg128 r = v.vf[fd];
    for (int i = 0; i < 4; ++i)
        if (lane(dest, i)) r.w[i] = f(i);
    if (fd) v.vf[fd] = r;
}

inline void macro_flags(Vu0Regs &v, const Reg128 &r, unsigned dest) {
    std::uint32_t mac = 0;
    for (int i = 0; i < 4; ++i) {
        if (!lane(dest, i)) continue;
        const std::uint32_t bit = 3u - static_cast<std::uint32_t>(i);
        const std::uint32_t x = r.w[i];
        if (!(x & 0x7F800000u)) mac |= 1u << bit;
        if (x & 0x80000000u) mac |= 1u << (bit + 4);
        if ((x & 0x7FFFFFFFu) == 0x7FFFFFFFu) mac |= 1u << (bit + 12);
    }
    v.mac = mac;
    std::uint32_t status = v.status & 0xFF0u;
    if (mac & 0x000Fu) status |= 0x1u;
    if (mac & 0x00F0u) status |= 0x2u;
    if (mac & 0xF000u) status |= 0x8u;
    status |= (status & 0xFu) << 6;
    v.status = (status & ~0x30u) | (v.status & 0x30u);
}

// The arithmetic below works on all four lanes at once (fpu4.hpp: the same bits fp:: gives lane by
// lane, without touching MXCSR); dest picks the lanes that reach the register and the flags.
PS2_VU_MACRO __m128i bits(const Reg128 &r) { return _mm_loadu_si128(reinterpret_cast<const __m128i *>(&r)); }
PS2_VU_MACRO __m128i bits(std::uint32_t x) { return _mm_set1_epi32(static_cast<int>(x)); }
PS2_VU_MACRO __m128i lanes(unsigned dest) { return _mm_setr_epi32((dest & 8u) ? -1 : 0, (dest & 4u) ? -1 : 0, (dest & 2u) ? -1 : 0, (dest & 1u) ? -1 : 0); }

PS2_VU_MACRO void arith(Vu0Regs &v, unsigned dest, unsigned fd, __m128i result) {
    fp4::flags(v.mac, v.status, result, dest);
    if (!fd) return;
    const __m128i m = lanes(dest);
    _mm_storeu_si128(reinterpret_cast<__m128i *>(&v.vf[fd]), _mm_or_si128(_mm_and_si128(m, result), _mm_andnot_si128(m, bits(v.vf[fd]))));
}

PS2_VU_MACRO void arith_acc(Vu0Regs &v, unsigned dest, __m128i result) {
    fp4::flags(v.mac, v.status, result, dest);
    const __m128i m = lanes(dest);
    _mm_storeu_si128(reinterpret_cast<__m128i *>(&v.acc), _mm_or_si128(_mm_and_si128(m, result), _mm_andnot_si128(m, bits(v.acc))));
}

// Where an arithmetic result goes: the lanes in dest of ACC, or of VF fd (none for fd 0).
template <bool ToAcc>
PS2_VU_MACRO void put(Vu0Regs &v, unsigned dest, unsigned fd, __m128i result) {
    Reg128 &to = ToAcc ? v.acc : v.vf[fd];
    if (!ToAcc && !fd) return;
    const __m128i m = lanes(dest);
    _mm_storeu_si128(reinterpret_cast<__m128i *>(&to), _mm_or_si128(_mm_and_si128(m, result), _mm_andnot_si128(m, bits(to))));
}

// An arithmetic instruction as it always was (every check, all the flags), out of line: for a
// thread without Chop, and for a result with a lane at the top of the range.
template <fp4::Op K, bool ToAcc>
PS2_FP4_COLD void op_exact(Vu0Regs &v, unsigned dest, unsigned fd, __m128i acc, __m128i a, __m128i b) {
    const __m128i r = fp4::exact<K>(acc, a, b, fp4::lanes_of(dest));
    fp4::flags(v.mac, v.status, r, dest);
    put<ToAcc>(v, dest, fd, r);
}

// The usual case inlined: no checks to redo anything, and no overflow flags (none can be set).
// The same bits, flags and registers as op_exact gives (fpu4.hpp quick). (Calling functions that
// touch no memory for the other case, so that the compiler could keep registers across it,
// measured no faster: 2026-12.)
template <fp4::Op K, bool ToAcc>
PS2_VU_MACRO void op(Vu0Regs &v, unsigned dest, unsigned fd, __m128i acc, __m128i a, __m128i b) {
    __m128i r;
    if (fp::t_chop && fp4::quick<K>(acc, a, b, r)) [[likely]] {
        fp4::flags_no_overflow(v.mac, v.status, r, dest);
        put<ToAcc>(v, dest, fd, r);
    } else {
        op_exact<K, ToAcc>(v, dest, fd, acc, a, b);
    }
}

using fp4::Op;
PS2_VU_MACRO void add(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) { op<Op::add, false>(v, dest, fd, _mm_setzero_si128(), bits(v.vf[fs]), bits(v.vf[ft])); }
PS2_VU_MACRO void addbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) { op<Op::add, false>(v, dest, fd, _mm_setzero_si128(), bits(v.vf[fs]), bits(t)); }
PS2_VU_MACRO void sub(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) { op<Op::sub, false>(v, dest, fd, _mm_setzero_si128(), bits(v.vf[fs]), bits(v.vf[ft])); }
PS2_VU_MACRO void subbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) { op<Op::sub, false>(v, dest, fd, _mm_setzero_si128(), bits(v.vf[fs]), bits(t)); }
PS2_VU_MACRO void mul(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) { op<Op::mul, false>(v, dest, fd, _mm_setzero_si128(), bits(v.vf[fs]), bits(v.vf[ft])); }
PS2_VU_MACRO void mulbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) { op<Op::mul, false>(v, dest, fd, _mm_setzero_si128(), bits(v.vf[fs]), bits(t)); }
PS2_VU_MACRO void madd(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) { op<Op::madd, false>(v, dest, fd, bits(v.acc), bits(v.vf[fs]), bits(v.vf[ft])); }
PS2_VU_MACRO void maddbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) { op<Op::madd, false>(v, dest, fd, bits(v.acc), bits(v.vf[fs]), bits(t)); }
PS2_VU_MACRO void msub(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) { op<Op::msub, false>(v, dest, fd, bits(v.acc), bits(v.vf[fs]), bits(v.vf[ft])); }
PS2_VU_MACRO void msubbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) { op<Op::msub, false>(v, dest, fd, bits(v.acc), bits(v.vf[fs]), bits(t)); }
PS2_VU_MACRO void max(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {
    apply(v, dest, fd, [&](int i) { return fp::max(v.vf[fs].w[i], v.vf[ft].w[i]); });
}
PS2_VU_MACRO void maxbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) {
    apply(v, dest, fd, [&](int i) { return fp::max(v.vf[fs].w[i], t); });
}
PS2_VU_MACRO void mini(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {
    apply(v, dest, fd, [&](int i) { return fp::min(v.vf[fs].w[i], v.vf[ft].w[i]); });
}
PS2_VU_MACRO void minibc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) {
    apply(v, dest, fd, [&](int i) { return fp::min(v.vf[fs].w[i], t); });
}

PS2_VU_MACRO void adda(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) { op<Op::add, true>(v, dest, 0u, _mm_setzero_si128(), bits(v.vf[fs]), bits(v.vf[ft])); }
PS2_VU_MACRO void addabc(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t t) { op<Op::add, true>(v, dest, 0u, _mm_setzero_si128(), bits(v.vf[fs]), bits(t)); }
PS2_VU_MACRO void suba(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) { op<Op::sub, true>(v, dest, 0u, _mm_setzero_si128(), bits(v.vf[fs]), bits(v.vf[ft])); }
PS2_VU_MACRO void subabc(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t t) { op<Op::sub, true>(v, dest, 0u, _mm_setzero_si128(), bits(v.vf[fs]), bits(t)); }
PS2_VU_MACRO void mula(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) { op<Op::mul, true>(v, dest, 0u, _mm_setzero_si128(), bits(v.vf[fs]), bits(v.vf[ft])); }
PS2_VU_MACRO void mulabc(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t t) { op<Op::mul, true>(v, dest, 0u, _mm_setzero_si128(), bits(v.vf[fs]), bits(t)); }
PS2_VU_MACRO void madda(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) { op<Op::madd, true>(v, dest, 0u, bits(v.acc), bits(v.vf[fs]), bits(v.vf[ft])); }
PS2_VU_MACRO void maddabc(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t t) { op<Op::madd, true>(v, dest, 0u, bits(v.acc), bits(v.vf[fs]), bits(t)); }
PS2_VU_MACRO void msuba(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) { op<Op::msub, true>(v, dest, 0u, bits(v.acc), bits(v.vf[fs]), bits(v.vf[ft])); }
PS2_VU_MACRO void msubabc(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t t) { op<Op::msub, true>(v, dest, 0u, bits(v.acc), bits(v.vf[fs]), bits(t)); }

inline void opmula(Vu0Regs &v, unsigned fs, unsigned ft) {
    const Reg128 s = v.vf[fs], t = v.vf[ft];
    v.acc.w[0] = fp::mul(s.w[1], t.w[2]);
    v.acc.w[1] = fp::mul(s.w[2], t.w[0]);
    v.acc.w[2] = fp::mul(s.w[0], t.w[1]);
    macro_flags(v, v.acc, 14u);
}

inline void opmsub(Vu0Regs &v, unsigned fd, unsigned fs, unsigned ft) {
    const Reg128 s = v.vf[fs], t = v.vf[ft];
    Reg128 r = v.vf[fd];
    r.w[0] = fp::sub(v.acc.w[0], fp::mul(s.w[1], t.w[2]));
    r.w[1] = fp::sub(v.acc.w[1], fp::mul(s.w[2], t.w[0]));
    r.w[2] = fp::sub(v.acc.w[2], fp::mul(s.w[0], t.w[1]));
    macro_flags(v, r, 14u);
    if (fd) v.vf[fd] = r;
}

// The same instructions without the flags, for a program that never looks at them (eerecomp's
// PS2_VU0_FLAGS_UNREAD): the MAC and status registers keep what they held.
namespace quiet {
template <fp4::Op K>
PS2_FP4_COLD __m128i again(__m128i acc, __m128i a, __m128i b, unsigned dest) { return fp4::exact<K>(acc, a, b, fp4::lanes_of(dest)); }
template <fp4::Op K, bool ToAcc>
PS2_VU_MACRO void op(Vu0Regs &v, unsigned dest, unsigned fd, __m128i acc, __m128i a, __m128i b) {
    __m128i r;
    if (!(fp::t_chop && fp4::quick<K>(acc, a, b, r))) [[unlikely]] r = again<K>(acc, a, b, dest);
    put<ToAcc>(v, dest, fd, r);
}
PS2_VU_MACRO void add(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) { op<Op::add, false>(v, dest, fd, _mm_setzero_si128(), bits(v.vf[fs]), bits(v.vf[ft])); }
PS2_VU_MACRO void addbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) { op<Op::add, false>(v, dest, fd, _mm_setzero_si128(), bits(v.vf[fs]), bits(t)); }
PS2_VU_MACRO void sub(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) { op<Op::sub, false>(v, dest, fd, _mm_setzero_si128(), bits(v.vf[fs]), bits(v.vf[ft])); }
PS2_VU_MACRO void subbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) { op<Op::sub, false>(v, dest, fd, _mm_setzero_si128(), bits(v.vf[fs]), bits(t)); }
PS2_VU_MACRO void mul(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) { op<Op::mul, false>(v, dest, fd, _mm_setzero_si128(), bits(v.vf[fs]), bits(v.vf[ft])); }
PS2_VU_MACRO void mulbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) { op<Op::mul, false>(v, dest, fd, _mm_setzero_si128(), bits(v.vf[fs]), bits(t)); }
PS2_VU_MACRO void madd(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) { op<Op::madd, false>(v, dest, fd, bits(v.acc), bits(v.vf[fs]), bits(v.vf[ft])); }
PS2_VU_MACRO void maddbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) { op<Op::madd, false>(v, dest, fd, bits(v.acc), bits(v.vf[fs]), bits(t)); }
PS2_VU_MACRO void msub(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) { op<Op::msub, false>(v, dest, fd, bits(v.acc), bits(v.vf[fs]), bits(v.vf[ft])); }
PS2_VU_MACRO void msubbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) { op<Op::msub, false>(v, dest, fd, bits(v.acc), bits(v.vf[fs]), bits(t)); }
PS2_VU_MACRO void adda(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) { op<Op::add, true>(v, dest, 0u, _mm_setzero_si128(), bits(v.vf[fs]), bits(v.vf[ft])); }
PS2_VU_MACRO void addabc(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t t) { op<Op::add, true>(v, dest, 0u, _mm_setzero_si128(), bits(v.vf[fs]), bits(t)); }
PS2_VU_MACRO void suba(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) { op<Op::sub, true>(v, dest, 0u, _mm_setzero_si128(), bits(v.vf[fs]), bits(v.vf[ft])); }
PS2_VU_MACRO void subabc(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t t) { op<Op::sub, true>(v, dest, 0u, _mm_setzero_si128(), bits(v.vf[fs]), bits(t)); }
PS2_VU_MACRO void mula(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) { op<Op::mul, true>(v, dest, 0u, _mm_setzero_si128(), bits(v.vf[fs]), bits(v.vf[ft])); }
PS2_VU_MACRO void mulabc(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t t) { op<Op::mul, true>(v, dest, 0u, _mm_setzero_si128(), bits(v.vf[fs]), bits(t)); }
PS2_VU_MACRO void madda(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) { op<Op::madd, true>(v, dest, 0u, bits(v.acc), bits(v.vf[fs]), bits(v.vf[ft])); }
PS2_VU_MACRO void maddabc(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t t) { op<Op::madd, true>(v, dest, 0u, bits(v.acc), bits(v.vf[fs]), bits(t)); }
PS2_VU_MACRO void msuba(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) { op<Op::msub, true>(v, dest, 0u, bits(v.acc), bits(v.vf[fs]), bits(v.vf[ft])); }
PS2_VU_MACRO void msubabc(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t t) { op<Op::msub, true>(v, dest, 0u, bits(v.acc), bits(v.vf[fs]), bits(t)); }
using vu::max;
using vu::maxbc;
using vu::mini;
using vu::minibc;
// The outer product's halves: s.yzx * t.zxy.
PS2_VU_MACRO void opmula(Vu0Regs &v, unsigned fs, unsigned ft) {
    op<Op::mul, true>(v, 14u, 0u, _mm_setzero_si128(), _mm_shuffle_epi32(bits(v.vf[fs]), _MM_SHUFFLE(3, 0, 2, 1)), _mm_shuffle_epi32(bits(v.vf[ft]), _MM_SHUFFLE(3, 1, 0, 2)));
}
PS2_VU_MACRO void opmsub(Vu0Regs &v, unsigned fd, unsigned fs, unsigned ft) {
    op<Op::msub, false>(v, 14u, fd, bits(v.acc), _mm_shuffle_epi32(bits(v.vf[fs]), _MM_SHUFFLE(3, 0, 2, 1)), _mm_shuffle_epi32(bits(v.vf[ft]), _MM_SHUFFLE(3, 1, 0, 2)));
}
}

PS2_VU_MACRO void abs(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs) {
    apply(v, dest, ft, [&](int i) { return v.vf[fs].w[i] & fp::kAbs; });
}
PS2_VU_MACRO void move(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs) {
    apply(v, dest, ft, [&](int i) { return v.vf[fs].w[i]; });
}
PS2_VU_MACRO void mr32(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs) {
    const Reg128 s = v.vf[fs];
    apply(v, dest, ft, [&](int i) { return s.w[(i + 1) & 3]; });
}
inline void ftoi(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs, int fraction) {
    apply(v, dest, ft, [&](int i) { return fp::to_fixed(v.vf[fs].w[i], fraction); });
}
inline void itof(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs, int fraction) {
    apply(v, dest, ft, [&](int i) { return fp::from_fixed(v.vf[fs].sw[i], fraction); });
}

inline void clip(Vu0Regs &v, unsigned fs, unsigned ft) {
    const std::int32_t w = fp::key(v.vf[ft].w[3] & fp::kAbs);
    std::uint32_t flags = 0;
    for (int i = 0; i < 3; ++i) {
        const std::int32_t x = fp::key(v.vf[fs].w[i]);
        if (x > w) flags |= 1u << (i * 2);
        if (x < -w) flags |= 2u << (i * 2);
    }
    v.clip = ((v.clip << 6) | flags) & 0xFFFFFFu;
}

inline void div(Vu0Regs &v, std::uint32_t s, std::uint32_t t) {
    const fp::Result r = fp::div(s, t);
    v.q = r.value;
    v.status = (v.status & ~0x30u) | (r.invalid ? 0x20u : 0u);
}
inline void sqrt(Vu0Regs &v, std::uint32_t t) { v.q = fp::sqrt(t); }
inline void rsqrt(Vu0Regs &v, std::uint32_t s, std::uint32_t t) {
    const fp::Result r = fp::rsqrt(s, t);
    v.q = r.value;
    v.status = (v.status & ~0x30u) | (r.invalid ? 0x20u : 0u);
}

PS2_VU_MACRO void mfir(Vu0Regs &v, unsigned dest, unsigned ft, unsigned is) {
    const std::uint32_t value = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(v.vi[is])));
    apply(v, dest, ft, [&](int) { return value; });
}

PS2_VU_MACRO void set_vi(Vu0Regs &v, unsigned index, std::uint32_t value) {
    if (index) v.vi[index] = static_cast<std::uint16_t>(value);
}

inline std::uint32_t rand_next(std::uint32_t r) {
    const std::uint32_t bit = ((r >> 4) ^ (r >> 22)) & 1u;
    return ((r << 1) | bit) & 0x7FFFFFu;
}

}
