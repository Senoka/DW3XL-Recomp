#pragma once

#include <cstdint>
#include <cstring>

// The I/O processor's modules (sound, controllers, memory card) translated ahead of time by ioprecomp:
// what that code needs, and how the runtime (runtime/src/iop/cpu.cpp) finds it.
namespace ps2::iop {

inline constexpr std::uint32_t kRamSize = 2u << 20;

extern std::uint8_t g_ram[];

struct Cpu {
    std::uint32_t r[32];
    std::uint32_t hi, lo;
    std::uint32_t pc, npc;
    std::uint32_t status, cause, epc;
};

inline std::uint32_t phys(std::uint32_t a) { return a & 0x1FFFFFFFu; }

std::uint8_t read8(std::uint32_t a);
std::uint16_t read16(std::uint32_t a);
std::uint32_t read32(std::uint32_t a);
void write8(std::uint32_t a, std::uint8_t v);
void write16(std::uint32_t a, std::uint16_t v);
void write32(std::uint32_t a, std::uint32_t v);

// Loads and stores with main RAM handled here (what read32 and the rest do first, hw.cpp) and
// anything else passed on to them: the sound modules' loops touch RAM nearly every time.
inline bool in_ram(std::uint32_t a) { return phys(a) < 0x00800000u; }
inline std::uint8_t *at_ram(std::uint32_t a) { return g_ram + (phys(a) & (kRamSize - 1)); }
inline std::uint32_t load32(std::uint32_t a) {
    if (in_ram(a)) [[likely]] {
        std::uint32_t v;
        std::memcpy(&v, at_ram(a), 4);
        return v;
    }
    return read32(a);
}
inline std::uint16_t load16(std::uint32_t a) {
    if (in_ram(a)) [[likely]] {
        std::uint16_t v;
        std::memcpy(&v, at_ram(a), 2);
        return v;
    }
    return read16(a);
}
inline std::uint8_t load8(std::uint32_t a) { return in_ram(a) ? *at_ram(a) : read8(a); }
inline void store32(std::uint32_t a, std::uint32_t v) {
    if (in_ram(a)) [[likely]] std::memcpy(at_ram(a), &v, 4);
    else write32(a, v);
}
inline void store16(std::uint32_t a, std::uint16_t v) {
    if (in_ram(a)) [[likely]] std::memcpy(at_ram(a), &v, 2);
    else write16(a, v);
}
inline void store8(std::uint32_t a, std::uint8_t v) {
    if (in_ram(a)) [[likely]] *at_ram(a) = v;
    else write8(a, v);
}

inline std::uint32_t load_left(std::uint32_t a, std::uint32_t old) {
    const std::uint32_t shift = (3u - (a & 3u)) * 8u, mem = load32(a & ~3u);
    return (mem << shift) | (shift ? (old & ((1u << shift) - 1u)) : 0u);
}
inline std::uint32_t load_right(std::uint32_t a, std::uint32_t old) {
    const std::uint32_t shift = (a & 3u) * 8u, mem = load32(a & ~3u);
    return (mem >> shift) | (shift ? (old & ~(0xFFFFFFFFu >> shift)) : 0u);
}
inline void store_left(std::uint32_t a, std::uint32_t v) {
    const std::uint32_t shift = (3u - (a & 3u)) * 8u, mem = load32(a & ~3u);
    store32(a & ~3u, (v >> shift) | (shift ? (mem & ~(0xFFFFFFFFu >> shift)) : 0u));
}
inline void store_right(std::uint32_t a, std::uint32_t v) {
    const std::uint32_t shift = (a & 3u) * 8u, mem = load32(a & ~3u);
    store32(a & ~3u, (v << shift) | (shift ? (mem & ((1u << shift) - 1u)) : 0u));
}

inline void multiply(Cpu &c, std::uint32_t a, std::uint32_t b) {
    const std::int64_t p = static_cast<std::int64_t>(static_cast<std::int32_t>(a)) * static_cast<std::int32_t>(b);
    c.lo = static_cast<std::uint32_t>(p);
    c.hi = static_cast<std::uint32_t>(static_cast<std::uint64_t>(p) >> 32);
}
inline void multiply_unsigned(Cpu &c, std::uint32_t a, std::uint32_t b) {
    const std::uint64_t p = static_cast<std::uint64_t>(a) * b;
    c.lo = static_cast<std::uint32_t>(p);
    c.hi = static_cast<std::uint32_t>(p >> 32);
}
inline void divide(Cpu &c, std::uint32_t a, std::uint32_t b) {
    const auto n = static_cast<std::int32_t>(a), d = static_cast<std::int32_t>(b);
    if (d == 0) c.lo = n < 0 ? 1u : 0xFFFFFFFFu, c.hi = a;
    else if (n == INT32_MIN && d == -1) c.lo = a, c.hi = 0;
    else c.lo = static_cast<std::uint32_t>(n / d), c.hi = static_cast<std::uint32_t>(n % d);
}
inline void divide_unsigned(Cpu &c, std::uint32_t a, std::uint32_t b) {
    if (b == 0) c.lo = 0xFFFFFFFFu, c.hi = a;
    else c.lo = a / b, c.hi = a % b;
}

// A piece of translated code. It starts at c.pc, which is the start of one of its blocks, and goes on
// from block to block until `budget` (instructions) is used up or it leaves the piece; c.pc and c.npc
// then say where to go on.
using CodeFn = void (*)(Cpu &c, std::int64_t &budget);

struct CodeEntry {
    std::uint32_t offset;
    CodeFn function;
};

// One module: it is recognised in memory, wherever it was loaded, by the hash of its code without
// what loading changes (`changed`: offset * 4 + how, see code_word()).
struct CodeModule {
    const char *name;
    std::uint32_t text_size;
    std::uint64_t hash;
    const std::uint32_t *changed;
    std::uint32_t changed_count;
    const CodeEntry *entries;
    std::uint32_t entry_count;
    void (*bind)(std::uint32_t base);
};

enum Changed : std::uint32_t { kAllChanged, kTargetChanged, kHalfChanged };
inline std::uint32_t code_word(std::uint32_t w, std::uint32_t how) { return how == kAllChanged ? 0u : how == kTargetChanged ? w & 0xFC000000u : w & 0xFFFF0000u; }
inline std::uint64_t code_hash(std::uint64_t h, std::uint32_t w) { return (h ^ w) * 0x100000001B3ull; }
inline constexpr std::uint64_t kCodeHashStart = 0xCBF29CE484222325ull;

void register_code(const CodeModule *const *modules, std::uint32_t count);

// Whether a thread switch is due, or a guest call made from inside an interrupt (nesting) has returned.
namespace kernel {
extern bool g_switch;
extern int g_nesting;
extern bool g_nested_done;
inline bool switch_pending() { return g_switch || (g_nesting && g_nested_done); }
}

}
