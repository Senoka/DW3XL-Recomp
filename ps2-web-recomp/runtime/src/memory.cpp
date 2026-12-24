#include "hw.hpp"
#include "vu_micro.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ps2 {

alignas(64) std::uint8_t g_ram[kRamSize + 64];
std::uint32_t g_ref_epoch[kRamSize >> kRefPageShift];
std::uint32_t g_ref_done_seen = 0;
alignas(64) std::uint8_t g_spr[kScratchpadRoom];
alignas(64) std::uint8_t g_vu0_code[4096];
alignas(64) std::uint8_t g_vu0_mem[4096];
alignas(64) std::uint8_t g_vu1_code[16384];
alignas(64) std::uint8_t g_vu1_mem[16384];

namespace {

enum class Region { Ram, Scratchpad, Io, Vu, Rom, None };

}

// A watchpoint for porting work: PS2_WATCH=base,len makes every write into
// that range of main memory print itself, guest store or bulk copy, with the
// cpu state at the time.
bool g_watch_on = false;
std::uint32_t g_watch_base = 0, g_watch_end = 0;

void init_watch() {
    if (const char *spec = std::getenv("PS2_WATCH")) {
        std::uint32_t base = 0, len = 0;
        if (std::sscanf(spec, "%x,%x", &base, &len) == 2 && len) {
            g_watch_base = base & (kRamSize - 1);
            g_watch_end = g_watch_base + len;
            g_watch_on = true;
            std::fprintf(stderr, "[watch] writes to 0x%08X..0x%08X will print\n", g_watch_base, g_watch_end);
        }
    }
}

namespace {

// The return addresses found on the stack (words that follow a jal or jalr in the program), nearest
// first, to see who called the routine that wrote; ends the line.
void print_callers() {
    const std::uint32_t sp = g_cpu.r[29].w[0] & (kRamSize - 1);
    int found = 0;
    for (std::uint32_t at = sp; at < sp + 0x600u && at + 4 <= kRamSize && found < 6; at += 8) {
        std::uint32_t r;
        std::memcpy(&r, g_ram + at, 4);
        if (r < 0x00100008u || r >= 0x00280000u || (r & 3u)) continue;
        std::uint32_t call;
        std::memcpy(&call, g_ram + r - 8, 4);
        if ((call >> 26) != 3u && (call & 0xFC00003Fu) != 0x00000009u) continue;
        std::fprintf(stderr, " %08X", r);
        ++found;
    }
    std::fprintf(stderr, "\n");
}

// PS2_WATCH_JUMPS=<stride>,<least change>,<offset>[,<offset>...] (stride and offsets in hex): of the
// writes into the watched range, only those to the given offsets of each stride-sized record whose
// value, read as a float, changes by at least the least change; each printed with the game's frame
// counter, the record's number and the callers. For finding what moves characters in jumps (the
// whole soldier pool watched, stride 0x290, offsets 0x50 and 0x58).
struct JumpFilter {
    bool on = false;
    std::uint32_t stride = 0;
    float least = 0.0f;
    std::uint32_t offsets[8] = {};
    int count = 0;
};

JumpFilter read_jump_filter() {
    JumpFilter f;
    const char *spec = std::getenv("PS2_WATCH_JUMPS");
    if (!spec) return f;
    char *end = nullptr;
    f.stride = static_cast<std::uint32_t>(std::strtoul(spec, &end, 16));
    if (!f.stride || *end != ',') return f;
    f.least = std::strtof(end + 1, &end);
    while (*end == ',' && f.count < 8) f.offsets[f.count++] = static_cast<std::uint32_t>(std::strtoul(end + 1, &end, 16));
    f.on = f.count > 0;
    return f;
}

}  // namespace

void watch_hit(std::uint32_t a, std::uint32_t v, const char *via) {
    const std::uint8_t *at = (a < kRamSize) ? g_ram + a : ((a >> 20) == (kScratchpadBase >> 20) ? g_spr + (a & (kScratchpadRoom - 1)) : nullptr);
    std::uint32_t was = 0;
    if (at) std::memcpy(&was, at, 4);
    static const JumpFilter jumps = read_jump_filter();
    if (jumps.on) {
        const std::uint32_t rel = (a - g_watch_base) % jumps.stride;
        bool wanted = false;
        for (int i = 0; i < jumps.count; ++i) wanted |= rel == jumps.offsets[i];
        if (!wanted) return;
        float before, after;
        std::memcpy(&before, &was, 4);
        std::memcpy(&after, &v, 4);
        if (!(std::fabs(after - before) >= jumps.least)) return;
        std::fprintf(stderr, "[jump] game %u rec %u +%X %.1f -> %.1f ra %08X stack:", game_frame_counter(), (a - g_watch_base) / jumps.stride, rel,
                     before, after, g_cpu.r[31].w[0]);
        print_callers();
        return;
    }
    // PS2_WATCH_STACK=1: also the callers, nearest first.
    static const bool stack = std::getenv("PS2_WATCH_STACK") != nullptr;
    if (!stack) {
        std::fprintf(stderr, "[watch] write %08X = %08X (was %08X) via %s, pc 0x%08X ra 0x%08X\n", a, v, was, via, g_cpu.pc, g_cpu.r[31].w[0]);
        return;
    }
    std::fprintf(stderr, "[watch] write %08X = %08X pc 0x%08X ra 0x%08X stack:", a, v, g_cpu.pc, g_cpu.r[31].w[0]);
    print_callers();
}

void store_hook(std::uint32_t a, std::uint32_t v) {
    if (g_watch_on && a >= g_watch_base && a < g_watch_end) watch_hit(a, v, "store");
    if (g_ref_epoch[a >> kRefPageShift] > g_ref_done_seen) ref_write_wait(a);
}

void watch_span(std::uint32_t a, std::uint32_t n, const char *via) {
    ref_written_span(a, n);
    if (!g_watch_on) return;
    const std::uint32_t s = a & (kRamSize - 1), e = s + n;
    if (e <= g_watch_base || s >= g_watch_end) return;
    for (std::uint32_t k = s & ~3u; k < e; k += 4) {
        if (k < g_watch_base || k + 4 > g_watch_end) continue;
        std::uint32_t v;
        std::memcpy(&v, g_ram + k, 4);
        std::fprintf(stderr, "[watch] span from %08X: word %08X = %08X via %s, pc 0x%08X\n", a, k, v, via, g_cpu.pc);
    }
}

namespace {

struct Target {
    Region region;
    std::uint8_t *host;
    std::uint32_t address;
};

std::uint8_t *vu_memory(std::uint32_t p) {
    switch ((p >> 12) & 0xFu) {
    case 0x0: return g_vu0_code + (p & 0xFFFu);
    case 0x4: return g_vu0_mem + (p & 0xFFFu);
    case 0x8: case 0x9: case 0xA: case 0xB: return g_vu1_code + (p & 0x3FFFu);
    case 0xC: case 0xD: case 0xE: case 0xF: return g_vu1_mem + (p & 0x3FFFu);
    default: return nullptr;
    }
}

Target resolve(std::uint32_t a) {
    if ((a >> 20) == (kScratchpadBase >> 20)) return {Region::Scratchpad, g_spr + (a & (kScratchpadRoom - 1)), a};
    const std::uint32_t p = physical(a);
    if (p < 0x10000000u) return {Region::Ram, g_ram + (p & (kRamSize - 1)), p};
    if (p >= 0x11000000u && p < 0x11010000u) {
        if (std::uint8_t *host = vu_memory(p)) return {Region::Vu, host, p};
    }
    if (p >= 0x10000000u && p < 0x13000000u) return {Region::Io, nullptr, p};
    if (p >= 0x1FC00000u && p < 0x20000000u) return {Region::Rom, nullptr, p};
    return {Region::None, nullptr, p};
}

void unmapped(const char *what, std::uint32_t a) {
    // The first ones print in full; a game gone wrong makes millions a second, and a line for each
    // fills the disk and slows it to a crawl.
    static std::uint64_t count = 0;
    ++count;
    if (count <= 200)
        std::fprintf(stderr, "[mem] %s at unmapped 0x%08X (pc 0x%08X ra 0x%08X a0 0x%08X a1 0x%08X v0 0x%08X v1 0x%08X s0 0x%08X s3 0x%08X s4 0x%08X)\n", what, a, g_cpu.pc,
                     g_cpu.r[31].w[0], g_cpu.r[4].w[0], g_cpu.r[5].w[0], g_cpu.r[2].w[0], g_cpu.r[3].w[0], g_cpu.r[16].w[0], g_cpu.r[19].w[0], g_cpu.r[20].w[0]);
    else if (count % 1000000 == 0)
        std::fprintf(stderr, "[mem] %llu accesses to unmapped memory so far; latest: %s at 0x%08X (pc 0x%08X)\n", static_cast<unsigned long long>(count), what, a, g_cpu.pc);
}

template <typename T>
T read_slow(std::uint32_t a) {
    const Target t = resolve(a);
    if (t.host) {
        T v;
        std::memcpy(&v, t.host, sizeof v);
        return v;
    }
    if (t.region == Region::Io) {
        if constexpr (sizeof(T) == 8) return hw::read64(t.address);
        else {
            const std::uint32_t word = hw::read32(t.address & ~3u);
            return static_cast<T>(word >> ((t.address & 3u) * 8u));
        }
    }
    if (t.region != Region::Rom) unmapped("read", a);
    return 0;
}

template <typename T>
void write_slow(std::uint32_t a, T v) {
    // Main memory through its uncached mirrors (0x20000000, 0x30000000): DW3 builds every DMA
    // packet through one, so this is by far the commonest way in here. As a plain store does it.
    if ((a >> 29) == 1u) {
        const std::uint32_t base = a & 0x0FFFFFFFu;
        if (store_hooked(base)) [[unlikely]] store_hook(base, static_cast<std::uint32_t>(v));
        std::memcpy(g_ram + base, &v, sizeof v);
        return;
    }
    const Target t = resolve(a);
    if (t.host) {
        if (t.region == Region::Ram) {
            const std::uint32_t base = t.address & (kRamSize - 1);
            if (g_ref_epoch[base >> kRefPageShift] > g_ref_done_seen) [[unlikely]] ref_write_wait(base);
        }
        if (g_watch_on && t.region == Region::Ram) {
            const std::uint32_t base = t.address & (kRamSize - 1);
            if (base >= g_watch_base && base < g_watch_end) watch_hit(base, static_cast<std::uint32_t>(v), "store-slow");
        }
        std::memcpy(t.host, &v, sizeof v);
        if (t.region == Region::Vu && (t.address & 0x4000u) == 0) vu::code_changed((t.address >> 15) & 1u);
        return;
    }
    if (t.region == Region::Io) {
        if constexpr (sizeof(T) == 8) hw::write64(t.address, v);
        else hw::write32(t.address, static_cast<std::uint32_t>(v));
        return;
    }
    unmapped("write", a);
}

}

std::uint32_t physical(std::uint32_t a) {
    if (a >= 0x80000000u && a < 0xC0000000u) return a & 0x1FFFFFFFu;
    const std::uint32_t top = a >> 28;
    if (top == 2u || top == 3u) return a & 0x0FFFFFFFu;
    return a;
}

std::uint8_t slow_ld8(std::uint32_t a) { return read_slow<std::uint8_t>(a); }
std::uint16_t slow_ld16(std::uint32_t a) { return read_slow<std::uint16_t>(a); }
std::uint32_t slow_ld32(std::uint32_t a) { return read_slow<std::uint32_t>(a); }
std::uint64_t slow_ld64(std::uint32_t a) { return read_slow<std::uint64_t>(a); }

void slow_ld128(std::uint32_t a, Reg128 &out) {
    const Target t = resolve(a);
    if (t.host) std::memcpy(&out, t.host, 16);
    else if (t.region == Region::Io) hw::read128(t.address, out);
    else std::memset(&out, 0, 16);
}

void slow_st8(std::uint32_t a, std::uint8_t v) { write_slow(a, v); }
void slow_st16(std::uint32_t a, std::uint16_t v) { write_slow(a, v); }
void slow_st32(std::uint32_t a, std::uint32_t v) { write_slow(a, v); }
void slow_st64(std::uint32_t a, std::uint64_t v) { write_slow(a, v); }

void slow_st128(std::uint32_t a, const Reg128 &v) {
    const Target t = resolve(a);
    if (t.host && t.region == Region::Ram) {
        const std::uint32_t base = t.address & (kRamSize - 1);
        if (g_ref_epoch[base >> kRefPageShift] > g_ref_done_seen) [[unlikely]] ref_write_wait(base);
    }
    if (t.host) std::memcpy(t.host, &v, 16);
    else if (t.region == Region::Io) hw::write128(t.address, v);
    else unmapped("write128", a);
}

}
