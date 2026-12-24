#pragma once

#include "cpu.hpp"

#include <cstdint>
#include <cstring>

namespace ps2 {

// Physical EE RAM. The console has 32 MB; this build maps 256 MB, everything below the
// hardware registers at 0x10000000 (PCSX2's 128 MB "EE RAM" mode is a subset, which the
// DW3 XL 128-slot patch code uses). Retail code sees kGameRamSize (GetMemorySize, default
// stack); the area above it is free memory for patches and gameplay expansions.
inline constexpr std::uint32_t kRamSize = 256u << 20;
inline constexpr std::uint32_t kGameRamSize = 32u << 20;
// What GetMemorySize reports: PCSX2's 128 MB mode. Patches written for it test for exactly
// this value before moving the heap into expanded RAM (DW3 XL's 128-slot code does).
// 128-256 MB stays unused by the game and its patches: room for further expansions.
inline constexpr std::uint32_t kReportedRamSize = 128u << 20;
inline constexpr std::uint32_t kScratchpadBase = 0x70000000u;
inline constexpr std::uint32_t kScratchpadSize = 16u << 10;
// Mapped from the scratchpad's base: the PS2's 16 KB, then room for work lists that outgrow it
// (DW3's terrain strips with a long view distance on an open map). DMA and save states keep to
// the first 16 KB.
inline constexpr std::uint32_t kScratchpadRoom = 1u << 20;

extern std::uint8_t g_ram[];
extern std::uint8_t g_spr[];

extern bool g_watch_on;
extern std::uint32_t g_watch_base, g_watch_end;
void watch_hit(std::uint32_t a, std::uint32_t v, const char *via);
void watch_span(std::uint32_t a, std::uint32_t n, const char *via);
void init_watch();

// Guest memory the VIF1 thread has still to read where it lies (vif.cpp transfer_ref): per 4 KB
// page, the number of the last batch of referenced blocks that covers it. A store to a page whose
// batch the VIF1 thread has not finished waits for it first (ref_write_wait); g_ref_done_seen is
// how far that thread was when last looked at, so the usual store costs one load and a compare.
inline constexpr std::uint32_t kRefPageShift = 12;
extern std::uint32_t g_ref_epoch[kRamSize >> kRefPageShift];
extern std::uint32_t g_ref_done_seen;
void ref_write_wait(std::uint32_t a);
// The same for a block written without the store functions (DMA from the scratchpad, SIF, disc
// reads: every such place reports through watch_span): its pages count as written from now on.
void ref_written_span(std::uint32_t a, std::uint32_t n);

// A store to main memory at `a` that the watch or the VIF1 thread's reading has something to say
// about (out of line: the stores themselves stay small enough to be inlined everywhere).
void store_hook(std::uint32_t a, std::uint32_t v);
inline bool store_hooked(std::uint32_t a) { return (g_ref_epoch[a >> kRefPageShift] > g_ref_done_seen) | g_watch_on; }

std::uint8_t slow_ld8(std::uint32_t a);
std::uint16_t slow_ld16(std::uint32_t a);
std::uint32_t slow_ld32(std::uint32_t a);
std::uint64_t slow_ld64(std::uint32_t a);
void slow_ld128(std::uint32_t a, Reg128 &out);
void slow_st8(std::uint32_t a, std::uint8_t v);
void slow_st16(std::uint32_t a, std::uint16_t v);
void slow_st32(std::uint32_t a, std::uint32_t v);
void slow_st64(std::uint32_t a, std::uint64_t v);
void slow_st128(std::uint32_t a, const Reg128 &v);

template <typename T>
inline T *fast(std::uint32_t a) {
    if (a < kRamSize) [[likely]] return reinterpret_cast<T *>(g_ram + a);
    if ((a >> 20) == (kScratchpadBase >> 20)) return reinterpret_cast<T *>(g_spr + (a & (kScratchpadRoom - 1)));
    return nullptr;
}

template <typename T>
inline T load(const void *p) {
    T v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

template <typename T>
inline void store(void *p, T v) { std::memcpy(p, &v, sizeof v); }

inline std::uint8_t ld8(std::uint32_t a) {
    if (auto *p = fast<std::uint8_t>(a)) return *p;
    return slow_ld8(a);
}

inline std::uint16_t ld16(std::uint32_t a) {
    if (auto *p = fast<std::uint8_t>(a)) return load<std::uint16_t>(p);
    return slow_ld16(a);
}

inline std::uint32_t ld32(std::uint32_t a) {
    if (auto *p = fast<std::uint8_t>(a)) return load<std::uint32_t>(p);
    return slow_ld32(a);
}

inline std::uint64_t ld64(std::uint32_t a) {
    if (auto *p = fast<std::uint8_t>(a)) return load<std::uint64_t>(p);
    return slow_ld64(a);
}

inline void ld128(std::uint32_t a, Reg128 &out) {
    if (auto *p = fast<std::uint8_t>(a)) { std::memcpy(&out, p, 16); return; }
    slow_ld128(a, out);
}

inline void st8(std::uint32_t a, std::uint8_t v) {
    if (a < kRamSize) [[likely]] {
        if (store_hooked(a)) [[unlikely]] store_hook(a, v);
        std::uint8_t *p = g_ram + a;
        *p = v;
        return;
    }
    if ((a >> 20) == (kScratchpadBase >> 20)) {
        std::uint8_t *p = g_spr + (a & (kScratchpadRoom - 1));
        *p = v;
        return;
    }
    slow_st8(a, v);
}

inline void st16(std::uint32_t a, std::uint16_t v) {
    if (a < kRamSize) [[likely]] {
        if (store_hooked(a)) [[unlikely]] store_hook(a, v);
        std::uint8_t *p = g_ram + a;
        store(p, v);
        return;
    }
    if ((a >> 20) == (kScratchpadBase >> 20)) {
        std::uint8_t *p = g_spr + (a & (kScratchpadRoom - 1));
        store(p, v);
        return;
    }
    slow_st16(a, v);
}

inline void st32(std::uint32_t a, std::uint32_t v) {
    if (a < kRamSize) [[likely]] {
        if (store_hooked(a)) [[unlikely]] store_hook(a, v);
        std::uint8_t *p = g_ram + a;
        store(p, v);
        return;
    }
    if ((a >> 20) == (kScratchpadBase >> 20)) {
        std::uint8_t *p = g_spr + (a & (kScratchpadRoom - 1));
        store(p, v);
        return;
    }
    slow_st32(a, v);
}

inline void st64(std::uint32_t a, std::uint64_t v) {
    if (a < kRamSize) [[likely]] {
        if (store_hooked(a)) [[unlikely]] store_hook(a, static_cast<std::uint32_t>(v));
        std::uint8_t *p = g_ram + a;
        store(p, v);
        return;
    }
    if ((a >> 20) == (kScratchpadBase >> 20)) {
        std::uint8_t *p = g_spr + (a & (kScratchpadRoom - 1));
        store(p, v);
        return;
    }
    slow_st64(a, v);
}

inline void st128(std::uint32_t a, const Reg128 &v) {
    if (a < kRamSize) [[likely]] {
        if (store_hooked(a)) [[unlikely]] store_hook(a, v.w[0]);
        std::memcpy(g_ram + a, &v, 16);
        return;
    }
    if ((a >> 20) == (kScratchpadBase >> 20)) {
        std::memcpy(g_spr + (a & (kScratchpadRoom - 1)), &v, 16);
        return;
    }
    slow_st128(a, v);
}

inline std::uint64_t mask_below(std::uint32_t bits) { return bits >= 64 ? ~0ull : (1ull << bits) - 1; }

inline void lwl(Reg128 &rt, std::uint32_t a) {
    const std::uint32_t shift = (3u - (a & 3u)) * 8u;
    const std::uint32_t mem = ld32(a & ~3u);
    const std::uint32_t v = (mem << shift) | (rt.w[0] & static_cast<std::uint32_t>(mask_below(shift)));
    rt.sd[0] = static_cast<std::int32_t>(v);
}

inline void lwr(Reg128 &rt, std::uint32_t a) {
    const std::uint32_t shift = (a & 3u) * 8u;
    const std::uint32_t mem = ld32(a & ~3u);
    const std::uint32_t v = (mem >> shift) | (rt.w[0] & ~static_cast<std::uint32_t>(mask_below(32 - shift)));
    if (shift == 0) rt.sd[0] = static_cast<std::int32_t>(v);
    else rt.w[0] = v;
}

inline void ldl(Reg128 &rt, std::uint32_t a) {
    const std::uint32_t shift = (7u - (a & 7u)) * 8u;
    const std::uint64_t mem = ld64(a & ~7u);
    rt.d[0] = (mem << shift) | (rt.d[0] & mask_below(shift));
}

inline void ldr(Reg128 &rt, std::uint32_t a) {
    const std::uint32_t shift = (a & 7u) * 8u;
    const std::uint64_t mem = ld64(a & ~7u);
    rt.d[0] = (mem >> shift) | (rt.d[0] & ~mask_below(64 - shift));
}

inline void swl(const Reg128 &rt, std::uint32_t a) {
    const std::uint32_t shift = (3u - (a & 3u)) * 8u;
    const std::uint32_t mem = ld32(a & ~3u);
    st32(a & ~3u, (rt.w[0] >> shift) | (mem & ~static_cast<std::uint32_t>(mask_below(32 - shift))));
}

inline void swr(const Reg128 &rt, std::uint32_t a) {
    const std::uint32_t shift = (a & 3u) * 8u;
    const std::uint32_t mem = ld32(a & ~3u);
    st32(a & ~3u, (rt.w[0] << shift) | (mem & static_cast<std::uint32_t>(mask_below(shift))));
}

inline void sdl(const Reg128 &rt, std::uint32_t a) {
    const std::uint32_t shift = (7u - (a & 7u)) * 8u;
    const std::uint64_t mem = ld64(a & ~7u);
    st64(a & ~7u, (rt.d[0] >> shift) | (mem & ~mask_below(64 - shift)));
}

inline void sdr(const Reg128 &rt, std::uint32_t a) {
    const std::uint32_t shift = (a & 7u) * 8u;
    const std::uint64_t mem = ld64(a & ~7u);
    st64(a & ~7u, (rt.d[0] << shift) | (mem & mask_below(shift)));
}

}
