// Hand-written replacements for the hottest VU1 programs (registered over the generated ones by
// vu::register_programs; PS2_VU_NO_NATIVE=1 turns them off). Each must leave registers, VU memory
// and XGKICKs exactly as the generated program does: check with PS2_VU_CAPTURE / PS2_VU_REPLAY.
#include "ps2/system.hpp"
#include "ps2/vu_ops.hpp"

#include <cstdlib>
#include <immintrin.h>

namespace ps2::native_vu {

using namespace ps2;
using namespace ps2::vuops;

namespace {

// 7967228480FB6869: DW3's skinned character mesh program (~8000 calls a frame in big battles).
// All it writes to VU memory is its output packet: 4 header quadwords and 3 per vertex, from
// quadword 798 or 911. The fast path's caller saves that stretch first, so the writes can be taken
// back if the call has to run exactly.
constexpr std::uint32_t kMaxVertices = 75;  // 4 + 3 x 75 quadwords still fit after quadword 798
struct Undo {
    std::uint8_t saved[(4 + 3 * kMaxVertices) * 16];
    std::uint32_t first = 0, bytes = 0;
    void save(const std::uint8_t *mem, std::uint32_t quadword, std::uint32_t quadwords) {
        first = quadword * 16;
        bytes = quadwords * 16;
        std::memcpy(saved, mem + first, bytes);
    }
    void restore(std::uint8_t *mem) const { std::memcpy(mem + first, saved, bytes); }
};

template <bool kFast> PS2_VU_INLINE v4u op_mul(v4u a, v4u b) {
    if constexpr (kFast) return (v4u)((v4f)a * (v4f)b);
    else return vmuln(a, b);
}
template <bool kFast> PS2_VU_INLINE v4u op_madd(v4u acc, v4u a, v4u b) {
    if constexpr (kFast) return (v4u)((v4f)acc + (v4f)a * (v4f)b);
    else return vmaddn(acc, a, b);
}
template <bool kFast> PS2_VU_INLINE v4u op_add(v4u a, v4u b) {
    if constexpr (kFast) return (v4u)((v4f)a + (v4f)b);
    else return vaddn(a, b);
}
template <bool kFast> PS2_VU_INLINE v4u op_sub(v4u a, v4u b) {
    if constexpr (kFast) return (v4u)((v4f)a - (v4f)b);
    else return vsubn(a, b);
}

std::uint64_t g_skin_exact_reruns = 0, g_skin_calls = 0;

// A float register as the program keeps it: the raw bits (f) and the normalised value (n) the
// arithmetic uses. The fast path normalises nothing, so there the two are the same bits and share
// their storage: updating one after the other, as the code below does everywhere, then costs
// nothing, and half as many vectors are live.
template <bool kFast> struct Slot {
    Reg128 f;
    v4u n;
};
template <> struct Slot<true> {
    union {
        Reg128 f;
        v4u n;
    };
};

template <bool kFast>
std::uint32_t skin_impl(Vu0Regs &r, std::uint8_t *mem, v4u &abnormal, unsigned &raised) {
    // Same operations, operands and order as the generated vu1_7967228480FB6869, without its
    // per-instruction bookkeeping: the clip flags are read 4+ instructions after they are set (so
    // they are the latest value), and each DIV's Q is read only after its latency, so both are direct.
    constexpr v4u kXYZ{0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0u}, kW{0u, 0u, 0u, 0xFFFFFFFFu}, kZW{0u, 0u, 0xFFFFFFFFu, 0xFFFFFFFFu},
                   kXY{0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0u}, kOne{0u, 0u, 0u, 0x3F800000u};
    // fix(): the exact path normalises like the generated code; the fast path keeps the value and
    // notes any infinity/NaN (abnormal) so the caller can redo the call exactly.
    const auto fix = [&](v4u x) __attribute__((always_inline)) -> v4u {
        if constexpr (kFast) {
            abnormal |= (v4u)((x & 0x7F800000u) == 0x7F800000u);
            return x;
        } else {
            return vfix(x);
        }
    };
    // After a float-to-fixed conversion the register holds integers. The exact path normalises its
    // copy as the generated code does; the fast path has nothing to check: that copy is dead (the
    // next vertex overwrites it before anything reads it), and integers are not floats to vet.
    const auto fix_fixed = [&](v4u x) __attribute__((always_inline)) -> v4u {
        if constexpr (kFast) return x;
        else return vfix(x);
    };
    const auto wq = [&](std::uint32_t at) __attribute__((always_inline)) -> std::uint8_t * { return qword(mem, at); };
    Slot<kFast> s1, s3, s16, s17, s18, s19, s20, s21, s22, s23, s25, s26, s27, s28, s31, sacc;
    Reg128 &f1 = s1.f, &f3 = s3.f, &f16 = s16.f, &f17 = s17.f, &f18 = s18.f, &f19 = s19.f, &f20 = s20.f, &f21 = s21.f, &f22 = s22.f, &f23 = s23.f,
           &f25 = s25.f, &f26 = s26.f, &f27 = s27.f, &f28 = s28.f, &f31 = s31.f, &facc = sacc.f;
    v4u &n1 = s1.n, &n3 = s3.n, &n16 = s16.n, &n17 = s17.n, &n18 = s18.n, &n19 = s19.n, &n20 = s20.n, &n21 = s21.n, &n22 = s22.n, &n23 = s23.n,
        &n25 = s25.n, &n26 = s26.n, &n27 = s27.n, &n28 = s28.n, &n31 = s31.n, &nacc = sacc.n;
    Reg128 f2 = r.vf[2];
    const Reg128 f29 = r.vf[29];
    f1 = r.vf[1], f3 = r.vf[3], f16 = r.vf[16], f17 = r.vf[17], f18 = r.vf[18], f19 = r.vf[19], f20 = r.vf[20], f21 = r.vf[21], f22 = r.vf[22], f23 = r.vf[23];
    f25 = r.vf[25], f26 = r.vf[26], f27 = r.vf[27], f28 = r.vf[28], f31 = r.vf[31], facc = r.acc;
    if constexpr (kFast) {
        // The raw and normalised forms share their storage here, so there is nothing to derive;
        // what is left of these lines is the vetting for infinity/NaN. Of the registers above the
        // program reads only vf25 (its z and w) before writing it: vf1, vf3, vf16, vf17, vf20-23,
        // vf26-28 and vf31 are loaded from VU memory first, vf18, vf19 (x, y, z) and ACC are
        // computed first, and vf19's w is only ever copied. What the previous call left in them
        // (fixed-point coordinates, data from past the end of its vertices) does not matter.
        (void)fix(vload(f25));
    } else {
        n1 = fix(vload(f1)), n3 = fix(vload(f3)), n16 = fix(vload(f16)), n17 = fix(vload(f17)), n18 = fix(vload(f18)), n19 = fix(vload(f19));
        n20 = fix(vload(f20)), n21 = fix(vload(f21)), n22 = fix(vload(f22)), n23 = fix(vload(f23)), n25 = fix(vload(f25)), n26 = fix(vload(f26));
        n27 = fix(vload(f27)), n28 = fix(vload(f28)), n31 = fix(vload(f31)), nacc = fix(vload(facc));
    }
    const v4u n12 = fix(vload(r.vf[12])), n13 = fix(vload(r.vf[13])), n14 = fix(vload(r.vf[14])), n15 = fix(vload(r.vf[15]));
    std::uint16_t i1 = r.vi[1], i2 = r.vi[2], i3 = r.vi[3], i4 = r.vi[4], i5 = r.vi[5], i6 = r.vi[6], i7 = r.vi[7], i9 = r.vi[9];
    std::uint16_t i11 = r.vi[11], i12 = r.vi[12], i13 = r.vi[13], i14 = r.vi[14];
    const std::uint16_t i8 = r.vi[8], i10 = r.vi[10], i15 = r.vi[15];
    std::uint32_t clip = r.clip;
    const auto load = [&](Reg128 &f, v4u &n, std::uint32_t at) __attribute__((always_inline)) {
        std::memcpy(&f, qword(mem, at), 16);
        n = fix(vload(f));
    };
    // Look-ahead: the next vertex's data, loaded while the current vertex is finished. The fast
    // path vets it later, once it knows there is a next vertex (finish_vertex).
    const auto odd = [](v4u x) __attribute__((always_inline)) -> v4u { return (v4u)((x & 0x7F800000u) == 0x7F800000u); };
    const auto fix_ahead = [&](v4u x) __attribute__((always_inline)) -> v4u {
        if constexpr (kFast) return x;
        else return vfix(x);
    };
    const auto load_ahead = [&](Reg128 &f, v4u &n, std::uint32_t at) __attribute__((always_inline)) {
        std::memcpy(&f, qword(mem, at), 16);
        n = fix_ahead(vload(f));
    };
    // After the last vertex (fast path): the three look-ahead operations done as the exact path does them.
    bool tail = false;
    const auto ahead_mul = [&](v4u a, v4u m, int lane) __attribute__((always_inline)) -> v4u {
        if constexpr (kFast) {
            if (tail) return vmuln(vfix(a), vsplat(vfix(m)[lane]));
        }
        return op_mul<kFast>(a, vsplat(m[lane]));
    };
    const auto ahead_madd = [&](v4u acc, v4u a, v4u m, int lane) __attribute__((always_inline)) -> v4u {
        if constexpr (kFast) {
            if (tail) return vmaddn(vfix(acc), vfix(a), vsplat(vfix(m)[lane]));
        }
        return op_madd<kFast>(acc, a, vsplat(m[lane]));
    };
    const auto load_xyz = [&](Reg128 &f, std::uint32_t at) __attribute__((always_inline)) { std::memcpy(&f.w[0], qword(mem, at), 12); };
    const auto half = [&](std::uint32_t at, int byte) __attribute__((always_inline)) {
        std::uint16_t v;
        std::memcpy(&v, qword(mem, at) + byte, 2);
        return v;
    };
    const auto store_xyz = [&](std::uint32_t at, const Reg128 &f) __attribute__((always_inline)) { std::memcpy(wq(at), &f.w[0], 12); };
    const auto clip_of = [&](const Reg128 &s, std::uint32_t w) __attribute__((always_inline)) {
        std::uint32_t f = 0;
        if constexpr (kFast) {
            // fp::key orders finite values as float compares do (denormals are zero under DAZ, and
            // -0 equals +0 in both); a NaN makes the compare raise the invalid flag, which reruns
            // the call. One compare for all three lanes, then bit i of each mask goes to bit 2i.
            static constexpr std::uint8_t kSpread[8] = {0, 1, 4, 5, 16, 17, 20, 21};
            const __m128 v = (__m128)vload(s), lim = (__m128)vsplat(w & fp::kAbs);
            const int above = _mm_movemask_ps(_mm_cmpgt_ps(v, lim)) & 7;
            const int below = _mm_movemask_ps(_mm_cmplt_ps(v, _mm_xor_ps(lim, (__m128)vsplat(0x80000000u)))) & 7;
            f = kSpread[above] | (static_cast<std::uint32_t>(kSpread[below]) << 1);
        } else {
            const std::int32_t lim = fp::key(w & fp::kAbs);
            for (int i = 0; i < 3; ++i) {
                const std::int32_t x = fp::key(s.w[i]);
                if (x > lim) f |= 1u << (i * 2);
                if (x < -lim) f |= 2u << (i * 2);
            }
        }
        clip = ((clip << 6) | f) & 0xFFFFFFu;
    };
    // max(x, +0) and min(a, b) as the emulation orders them (fp::key): for finite values, x unless
    // it is below zero, and a unless it is above b.
    const auto max_zero = [&](v4u x) __attribute__((always_inline)) -> v4u {
        if constexpr (kFast) return (v4u)_mm_andnot_ps(_mm_cmplt_ps((__m128)x, _mm_setzero_ps()), (__m128)x);
        else return vmax(x, vsplat(0u));
    };
    const auto min_of = [&](v4u a, v4u b) __attribute__((always_inline)) -> v4u {
        if constexpr (kFast) {
            const __m128 keep = _mm_cmple_ps((__m128)a, (__m128)b);
            return (v4u)_mm_or_ps(_mm_and_ps(keep, (__m128)a), _mm_andnot_ps(keep, (__m128)b));
        } else {
            return vmin(a, b);
        }
    };
    // x, y, z to fixed point with `fraction` fraction bits (the w lane's result is never kept, so it is
    // zeroed first: whatever sits there must not trip the flag). In range the CPU's truncating
    // convert gives what vftoi gives; out of range it raises the invalid flag and the call reruns.
    const auto to_fixed_xyz = [&](v4u x, int fraction) __attribute__((always_inline)) -> v4u {
        if constexpr (kFast) {
            __m128 f = (__m128)(x & kXYZ);
            if (fraction) f = _mm_mul_ps(f, _mm_set1_ps(static_cast<float>(1u << fraction)));
            return (v4u)_mm_cvttps_epi32(f);
        } else {
            return vftoi(x, fraction);
        }
    };
    // Q = 1 / w. The emulation cuts the quotient off at 24 bits (fp::div: a double division, then
    // the extra bits dropped). The same from a float division rounded to nearest: step one unit
    // back when the rounding went up, which is when q * w overshoots 1 (that product is exact in a
    // double); a result under the smallest normal number is zero. Zero, denormal and non-number
    // divisors, and anything but 1.0 on top, take the emulation's routine.
    const bool one_on_top = r.vf[0].w[3] == 0x3F800000u;
    const auto divide = [&](std::uint32_t w) __attribute__((always_inline)) {
        if constexpr (kFast) {
            const std::uint32_t exponent = w & 0x7F800000u;
            if (one_on_top && exponent != 0 && exponent != 0x7F800000u) [[likely]] {
                float b;
                std::memcpy(&b, &w, 4);
                const float q = 1.0f / b;
                std::uint32_t bits;
                std::memcpy(&bits, &q, 4);
                if (static_cast<double>(q) * static_cast<double>(b) > 1.0) --bits;
                if (!(bits & 0x7F800000u)) bits &= 0x80000000u;
                r.q = bits;
                r.status &= ~0x30u;
                return;
            }
        }
        vu::div(r, r.vf[0].w[3], w);
    };
    const auto acc_xyz = [&](v4u uv) __attribute__((always_inline)) {
        vstore(facc, vsel(vload(facc), uv, kXYZ));
        nacc = vsel(nacc, uv, kXYZ);
    };
    const auto acc_all = [&](v4u uv) __attribute__((always_inline)) {
        vstore(facc, uv);
        nacc = uv;
    };
    const auto to19_xyz = [&](v4u uv) __attribute__((always_inline)) {
        vstore(f19, vsel(vload(f19), uv, kXYZ));
        n19 = vsel(n19, uv, kXYZ);
    };

    // 0488-0588: header and the first vertex's first bone.
    i5 = static_cast<std::uint16_t>(vu::top(1));
    load(f31, n31, i5 + 2u);
    i13 = i14 == 0 ? 798 : 911;
    i2 = half(i5 + 3u, 0);
    load(f28, n28, i5 + 0u);
    load(f1, n1, i5 + 1u);
    i7 = static_cast<std::uint16_t>(i5 + 4u);
    i11 = static_cast<std::uint16_t>(i2 & i8);
    load(f3, n3, i5 + 3u);
    i12 = i13;
    std::memcpy(wq(i13), &f28, 16);
    ++i13;
    std::memcpy(wq(i13), &f1, 16);
    ++i13;
    std::memcpy(wq(i13), &f31, 16);
    ++i13;
    std::memcpy(wq(i13), &f3, 16);
    ++i13;
    i9 = 32767;
    clip = 0;
    i5 = 1;
    i6 = half(i7, 8);
    i3 = half(i7, 12);
    std::memcpy(&f2.w[0], qword(mem, i7), 8);
    ++i7;
    i4 = half(i7, 12);
    load_xyz(f3, i7);
    ++i7;
    n3 = fix(vload(f3));
    load(f1, n1, i7);
    ++i7;
    --i3;
    load(f26, n26, i4 + 16u);
    load(f27, n27, i4 + 17u);
    load(f28, n28, i4 + 18u);
    load(f20, n20, i4 + 228u);
    { const v4u uv = op_mul<kFast>(n26, vsplat(n3[0])); load(f21, n21, i4 + 229u); acc_xyz(uv); }
    { const v4u uv = op_madd<kFast>(nacc, n27, vsplat(n3[1])); load(f22, n22, i4 + 230u); acc_xyz(uv); }
    { const v4u uv = op_madd<kFast>(nacc, n28, vsplat(n3[2])); load(f23, n23, i4 + 231u); to19_xyz(uv); }

    // Position transform, projection and output: the same on all three paths (0650/0790/0870 to
    // 0718/0858/0938). `first`: ACC starts with MUL (0870) instead of MADD; `src` is vf1 or vf17.
    const auto finish_vertex = [&](bool first, v4u src) __attribute__((always_inline)) -> bool {
        { const v4u uv = first ? op_mul<kFast>(n20, vsplat(src[0])) : op_madd<kFast>(nacc, n20, vsplat(src[0])); store_xyz(i13, f2); ++i13; acc_all(uv); }
        { const v4u uv = op_madd<kFast>(nacc, n21, vsplat(src[1])); i9 = static_cast<std::uint16_t>(i6 + i10); acc_all(uv); }
        { const v4u uv = max_zero(vload(f19)); { const std::uint32_t v = i9; std::memcpy(wq(i13 + 1u) + 12, &v, 4); } to19_xyz(uv); n19 = fix(vload(f19)); }
        { const v4u uv = op_madd<kFast>(nacc, n22, vsplat(src[2])); i9 = static_cast<std::uint16_t>(i15 + i10); acc_all(uv); }
        { const v4u uv = op_madd<kFast>(nacc, n23, vsplat(src[3])); i3 = half(i7, 12); vstore(f18, uv); n18 = uv; }
        i6 = half(i7, 8);
        { const v4u uv = op_mul<kFast>(n12, vsplat(n19[0])); std::memcpy(&f2.w[0], qword(mem, i7), 8); ++i7; acc_xyz(uv); }
        { const v4u uv = op_madd<kFast>(nacc, n13, vsplat(n19[1])); i4 = half(i7, 12); acc_xyz(uv); }
        { const v4u uv = op_mul<kFast>(n25, vsplat(n18[3])); divide(f18.w[3]); vstore(f31, vsel(vload(f31), uv, kZW)); n31 = vsel(n31, uv, kZW); }
        { const v4u uv = op_madd<kFast>(nacc, n14, vsplat(n19[2])); --i3; acc_xyz(uv); }
        { const v4u uv = op_madd<kFast>(nacc, n15, vsplat(0x3F800000u)); load_xyz(f3, i7); ++i7; to19_xyz(uv); n3 = fix_ahead(vload(f3)); }
        clip_of(f18, f2.w[3]);
        load_ahead(f26, n26, i4 + 16u);
        { const v4u uv = op_sub<kFast>(n18, vsplat(n31[2])); load_ahead(f27, n27, i4 + 17u); vstore(f25, vsel(vload(f25), uv, kXY)); n25 = vsel(n25, uv, kXY); }
        load_ahead(f28, n28, i4 + 18u);
        { const v4u uv = min_of(vload(f19), vload(f29)); load_ahead(f1, n1, i7); ++i7; to19_xyz(uv); n19 = fix(vload(f19)); }
        { const v4u uv = op_mul<kFast>(n18, fix(vsplat(r.q))); load_ahead(f20, n20, i4 + 228u); vstore(f18, vsel(vload(f18), uv, kXYZ)); n18 = vsel(n18, uv, kXYZ); }
        clip_of(f25, f31.w[3]);
        load_ahead(f21, n21, i4 + 229u);
        load_ahead(f22, n22, i4 + 230u);
        { const v4u uv = to_fixed_xyz(vload(f19), 0); load_ahead(f23, n23, i4 + 231u); to19_xyz(uv); n19 = fix_fixed(vload(f19)); }
        { const v4u uv = to_fixed_xyz(vload(f18), 4); --i11; vstore(f18, vsel(vload(f18), uv, kXYZ)); n18 = fix_fixed(vload(f18)); }
        if constexpr (kFast) {
            if (i11 != 0) {
                // There is a next vertex: what was loaded for it has to be clean, like any input.
                abnormal |= odd(n3) | odd(n1) | odd(n26) | odd(n27) | odd(n28) | odd(n20) | odd(n21) | odd(n22) | odd(n23);
            } else {
                // The last vertex is done. What is left only fills registers from data past the end
                // of the stream; the flags that count are the ones raised up to here.
                raised = _mm_getcsr() & 0x09u;  // invalid | overflow
                tail = true;
            }
        }
        { const v4u uv = ahead_mul(n26, n3, 0); i1 = (clip & 4256783u) ? 1u : 0u; acc_xyz(uv); }
        const bool skip_adc = i1 == 0;
        { const v4u uv = ahead_madd(nacc, n27, n3, 1); acc_xyz(uv); }
        { const v4u uv = ahead_madd(nacc, n28, n3, 2); std::memcpy(wq(i13), &f19, 16); ++i13; to19_xyz(uv); }
        if (!skip_adc) {
            const std::uint32_t v = i9;
            std::memcpy(wq(i13) + 12, &v, 4);
        }
        const bool more = i11 != 0;
        store_xyz(i13, f18);
        ++i13;
        return more;
    };

    for (;;) {
        bool more;
        if (i3 == 0) {
            more = finish_vertex(true, n1);  // 0870
        } else if (i3 == i5) {
            // 0730-07B0: second bone of a vertex group's last vertex
            { const v4u uv = op_mul<kFast>(n20, vsplat(n1[0])); i9 = half(i7, 12); acc_all(uv); }
            { const v4u uv = op_madd<kFast>(nacc, n21, vsplat(n1[1])); acc_all(uv); }
            { const v4u uv = op_madd<kFast>(nacc, n22, vsplat(n1[2])); load_xyz(f16, i7); ++i7; acc_all(uv); n16 = fix(vload(f16)); }
            { const v4u uv = op_madd<kFast>(nacc, n23, vsplat(n1[3])); load(f17, n17, i7); ++i7; vstore(f1, uv); n1 = uv; }
            { const v4u uv = op_mul<kFast>(kOne, n1); load(f26, n26, i9 + 16u); vstore(facc, vsel(vload(facc), uv, kW)); nacc = vsel(nacc, uv, kW); }
            load(f27, n27, i9 + 17u);
            load(f28, n28, i9 + 18u);
            { const v4u uv = op_add<kFast>(kOne, n19); load(f20, n20, i9 + 228u); acc_xyz(uv); }
            { const v4u uv = op_madd<kFast>(nacc, n26, vsplat(n16[0])); load(f21, n21, i9 + 229u); acc_xyz(uv); }
            { const v4u uv = op_madd<kFast>(nacc, n27, vsplat(n16[1])); load(f22, n22, i9 + 230u); acc_xyz(uv); }
            { const v4u uv = op_madd<kFast>(nacc, n28, vsplat(n16[2])); load(f23, n23, i9 + 231u); to19_xyz(uv); }
            { const v4u uv = op_add<kFast>(kOne, n1); acc_xyz(uv); }
            more = finish_vertex(false, n17);  // 0790
        } else {
            // 05B0-0648: second bone, then the next vertex's first bone
            { const v4u uv = op_mul<kFast>(n20, vsplat(n1[0])); i9 = half(i7, 12); acc_all(uv); }
            { const v4u uv = op_madd<kFast>(nacc, n21, vsplat(n1[1])); load_xyz(f16, i7); ++i7; acc_all(uv); n16 = fix(vload(f16)); }
            { const v4u uv = op_madd<kFast>(nacc, n22, vsplat(n1[2])); load(f17, n17, i7); ++i7; acc_all(uv); }
            { const v4u uv = op_madd<kFast>(nacc, n23, vsplat(n1[3])); i2 = half(i7, 12); vstore(f1, uv); n1 = uv; }
            { const v4u uv = op_mul<kFast>(kOne, n1); load(f26, n26, i9 + 16u); vstore(facc, vsel(vload(facc), uv, kW)); nacc = vsel(nacc, uv, kW); }
            load(f27, n27, i9 + 17u);
            load(f28, n28, i9 + 18u);
            { const v4u uv = op_add<kFast>(kOne, n19); load_xyz(f3, i7); ++i7; acc_xyz(uv); n3 = fix(vload(f3)); }
            { const v4u uv = op_madd<kFast>(nacc, n26, vsplat(n16[0])); load(f26, n26, i2 + 16u); acc_xyz(uv); }
            { const v4u uv = op_madd<kFast>(nacc, n27, vsplat(n16[1])); load(f27, n27, i2 + 17u); acc_xyz(uv); }
            { const v4u uv = op_madd<kFast>(nacc, n28, vsplat(n16[2])); load(f28, n28, i2 + 18u); acc_xyz(uv); }
            load(f20, n20, i9 + 228u);
            { const v4u uv = op_madd<kFast>(nacc, n26, vsplat(n3[0])); load(f21, n21, i9 + 229u); acc_xyz(uv); }
            { const v4u uv = op_madd<kFast>(nacc, n27, vsplat(n3[1])); load(f22, n22, i9 + 230u); acc_xyz(uv); }
            { const v4u uv = op_madd<kFast>(nacc, n28, vsplat(n3[2])); load(f23, n23, i9 + 231u); to19_xyz(uv); }
            { const v4u uv = op_add<kFast>(kOne, n1); load(f1, n1, i7); ++i7; acc_xyz(uv); }
            { const v4u uv = op_madd<kFast>(nacc, n20, vsplat(n17[0])); load(f20, n20, i2 + 228u); acc_all(uv); }
            { const v4u uv = op_madd<kFast>(nacc, n21, vsplat(n17[1])); load(f21, n21, i2 + 229u); acc_all(uv); }
            { const v4u uv = op_madd<kFast>(nacc, n22, vsplat(n17[2])); load(f22, n22, i2 + 230u); acc_all(uv); }
            { const v4u uv = op_madd<kFast>(nacc, n23, vsplat(n17[3])); load(f23, n23, i2 + 231u); acc_all(uv); }
            more = finish_vertex(false, n1);  // 0650
        }
        if (!more) break;
    }
    // 0940-0960
    i1 = 1;
    i14 = static_cast<std::uint16_t>(i1 - i14);
    r.clip = clip;
    r.vf[1] = f1;
    r.vf[2] = f2;
    r.vf[3] = f3;
    r.vf[16] = f16;
    r.vf[17] = f17;
    r.vf[18] = f18;
    r.vf[19] = f19;
    r.vf[20] = f20;
    r.vf[21] = f21;
    r.vf[22] = f22;
    r.vf[23] = f23;
    r.vf[25] = f25;
    r.vf[26] = f26;
    r.vf[27] = f27;
    r.vf[28] = f28;
    r.vf[31] = f31;
    r.acc = facc;
    r.vi[1] = i1;
    r.vi[2] = i2;
    r.vi[3] = i3;
    r.vi[4] = i4;
    r.vi[5] = i5;
    r.vi[6] = i6;
    r.vi[7] = i7;
    r.vi[9] = i9;
    r.vi[11] = i11;
    r.vi[12] = i12;
    r.vi[13] = i13;
    r.vi[14] = i14;
    r.tpc = 2408u;
    return i12;
}


// Fast path first: plain float arithmetic (with flush-to-zero) gives the same bits as the VU
// emulation unless a value overflows, an operation is invalid, or an input is an infinity/NaN. The
// x86 sticky flags and the loaded-value check say whether that held; if not, the VU memory writes
// are undone and the call runs again on the exact path. The XGKICK waits for the decision.
void skin_7967(Vu0Regs &r, std::uint8_t *mem) {
    static const bool exact_only = std::getenv("PS2_SKIN_EXACT") != nullptr;
    // What the program is about to do, read as it reads it (skin_impl 0488): vertex count from the
    // header at TOP, output at quadword 798 or 911 by turns. A count of zero would run the loop
    // 65,536 times and a very large one runs off the end of VU memory: those go the exact way.
    std::uint16_t header;
    std::memcpy(&header, qword(mem, (vu::top(1) & 0xFFFFu) + 3u), 2);
    const std::uint32_t vertices = header & r.vi[8], first = r.vi[14] == 0 ? 798u : 911u;
    if (exact_only || vertices == 0 || vertices > kMaxVertices || first + 4 + 3 * vertices > 1024) {
        v4u unused{};
        unsigned none = 0;
        vu::kick(1, skin_impl<false>(r, mem, unused, none));
        return;
    }
    ++g_skin_calls;
    const Vu0Regs saved = r;
    Undo undo;
    undo.save(mem, first, 4 + 3 * vertices);
    v4u abnormal{};
    // Flush-to-zero and denormals-are-zero make tiny results and inputs signed zeros, exactly as
    // vfix does; what plain arithmetic cannot match is overflow (vfix clamps to the largest float)
    // and invalid operations, so those flags (and infinity/NaN inputs) send the call to the exact path.
    const unsigned csr = _mm_getcsr();
    _mm_setcsr((csr & ~0x3Fu) | 0x8040u);
    unsigned raised = 0x09u;  // the fast path reads the flags itself, when it is done with the last vertex
    std::uint32_t kick = skin_impl<true>(r, mem, abnormal, raised);
    _mm_setcsr(csr);
    if (raised || __builtin_reduce_or(abnormal)) {
        undo.restore(mem);
        r = saved;
        v4u unused{};
        unsigned none = 0;
        kick = skin_impl<false>(r, mem, unused, none);
        ++g_skin_exact_reruns;
    }
    vu::kick(1, kick);
}

}

struct Entry {
    std::uint64_t key;
    ps2::vu::ProgramFn function;
};

const Entry kNative[] = {
    {0x7967228480FB6869ull, skin_7967},
};

const Entry *programs(std::size_t &count) {
    count = sizeof kNative / sizeof kNative[0];
    return kNative;
}

}

std::uint64_t ps2::native_vu_reruns() { return native_vu::g_skin_exact_reruns; }
std::uint64_t ps2::native_vu_calls() { return native_vu::g_skin_calls; }
