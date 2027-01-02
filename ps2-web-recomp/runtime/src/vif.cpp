#include "vif.hpp"

#include "dmac.hpp"
#include "gs/gif.hpp"
#include "gs/queue.hpp"
#include "hw.hpp"
#include "vu_micro.hpp"
#include "soldier_mesh.hpp"
#include "vu_units.hpp"

#include "ps2/memory.hpp"
#include "ps2/state.hpp"
#include "ps2/system.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <bitset>
#include <memory>
#include <thread>
#include <unordered_map>
#include <vector>

namespace ps2::vif {

namespace {

struct Unit {
    std::uint32_t stat = 0, err = 0, mark = 0, cycle = 0, mode = 0, num = 0, mask = 0, code = 0;
    std::uint32_t itops = 0, base = 0, ofst = 0, tops = 0, itop = 0, top = 0;
    std::uint32_t row[4] = {}, col[4] = {};
    bool dbf = false, stalled = false;
    std::vector<std::uint32_t> pending;
};

Unit g_units[2];
Unit g_vu_side;
std::uint64_t g_commands[2][128];
std::uint8_t g_dry_run[16384];

// Asked for every VIF command, a hundred thousand a frame in a big battle: which thread this is
// is settled once per thread, and the VIF1 thread, once started, stays.
thread_local signed char t_on_vu = -1;
bool g_vu_started = false;
inline bool on_vu_thread() {
    if (t_on_vu < 0) [[unlikely]] t_on_vu = gs::queue::role() == gs::queue::Role::Vu ? 1 : 0;
    return t_on_vu != 0;
}
inline bool vu_started() {
    if (!g_vu_started) [[unlikely]] g_vu_started = gs::queue::vu_active();
    return g_vu_started;
}
inline bool shadow(int unit) { return unit == 1 && !on_vu_thread() && vu_started(); }
inline Unit &state(int unit) { return unit == 1 && on_vu_thread() ? g_vu_side : g_units[unit]; }

// The same three answers settled once for a run of commands: asked at every check they were a few
// thread-local reads per command, several percent of the emulation thread in a battle.
struct View {
    int unit;
    bool vu_thread;  // on_vu_thread()
    bool shadow;     // shadow(unit)
    Unit &u;         // state(unit)
};
inline View view(int unit) {
    const bool vu_thread = on_vu_thread();
    return View{unit, vu_thread, unit == 1 && !vu_thread && vu_started(), unit == 1 && vu_thread ? g_vu_side : g_units[unit]};
}

std::uint8_t *vu_data(int unit) { return unit ? g_vu1_mem : g_vu0_mem; }
std::uint32_t vu_qwords(int unit) { return unit ? 1024u : 256u; }

std::uint32_t element_bits(std::uint32_t vl) {
    switch (vl) {
    case 0: return 32;
    case 1: return 16;
    case 2: return 8;
    default: return 16;
    }
}

std::uint32_t unpack_words(std::uint32_t cmd, const Unit &u, std::uint32_t num) {
    const std::uint32_t vn = (cmd >> 26) & 3u, vl = (cmd >> 24) & 3u;
    const std::uint32_t cl = u.cycle & 0xFFu, wl = (u.cycle >> 8) & 0xFFu;
    std::uint32_t data = num;
    if (wl > cl && wl) data = (num / wl) * cl + std::min(num % wl, cl);
    const std::uint32_t bits = (vn == 3 && vl == 3) ? 16u : (vn + 1) * element_bits(vl);
    return (data * bits + 31) / 32;
}

void run_vu(const View &v, std::uint32_t address) {
    Unit &u = v.u;
    if (v.unit == 1) {
        u.top = u.tops;
        u.itop = u.itops;
        u.dbf = !u.dbf;
        u.tops = u.base + (u.dbf ? u.ofst : 0);
        if (v.shadow) return;
        vu::set_tops(1, u.top, u.itop);
        if (vu::units::run(address, u.top, u.itop)) return;  // a soldier's program: a worker runs it
    } else {
        u.itop = u.itops;
        vu::set_tops(0, 0, u.itop);
    }
    vu::run(v.unit, address);
}

template <std::uint32_t Bits, std::uint32_t Components, bool Usn>
void unpack_fast(std::uint8_t *mem, std::uint32_t mask, std::uint32_t addr, std::uint32_t wl, std::uint32_t skip, const std::uint8_t *bytes, std::uint32_t num) {
    if constexpr (Bits == 32 && Components == 4) {
        // Whole quadwords (nine in ten of a crowd's uploads): block by block.
        const std::uint32_t block = skip ? std::max(wl, 1u) : num;
        for (std::uint32_t n = 0; n < num;) {
            const std::uint32_t at = addr & mask, count = std::min({block, num - n, mask + 1 - at});
            std::memcpy(mem + at * 16, bytes + static_cast<std::size_t>(n) * 16, static_cast<std::size_t>(count) * 16);
            n += count;
            addr += count;
            if (!skip) continue;
            if (count == block) {
                addr += skip;
                continue;
            }
            for (std::uint32_t left = std::min(block - count, num - n); left; --left, ++n, ++addr)   // a block across the end of the memory
                std::memcpy(mem + (addr & mask) * 16, bytes + static_cast<std::size_t>(n) * 16, 16);
            addr += skip;
        }
        return;
    }
    std::uint32_t cycle = 0;
    for (std::uint32_t n = 0; n < num; ++n) {
        std::uint32_t value[4];
        for (std::uint32_t j = 0; j < Components; ++j) {
            const std::size_t at = static_cast<std::size_t>(n) * Components + j;
            if constexpr (Bits == 32) {
                std::memcpy(&value[j], bytes + at * 4, 4);
            } else if constexpr (Bits == 16) {
                std::uint16_t h;
                std::memcpy(&h, bytes + at * 2, 2);
                value[j] = Usn ? h : static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(h)));
            } else {
                value[j] = Usn ? bytes[at] : static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(bytes[at])));
            }
        }
        if constexpr (Components == 1) {
            value[1] = value[2] = value[3] = value[0];
        } else if constexpr (Components == 2) {
            value[2] = value[0];
            value[3] = value[1];
        } else if constexpr (Components == 3) {
            value[3] = 0;
        }
        std::memcpy(mem + (addr & mask) * 16, value, 16);
        ++addr;
        if (++cycle >= wl) {
            addr += skip;
            cycle = 0;
        }
    }
}

using FastUnpack = void (*)(std::uint8_t *, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, const std::uint8_t *, std::uint32_t);

template <std::uint32_t Bits>
constexpr FastUnpack fast_pair(std::uint32_t components, bool usn) {
    switch (components) {
    case 1: return usn ? unpack_fast<Bits, 1, true> : unpack_fast<Bits, 1, false>;
    case 2: return usn ? unpack_fast<Bits, 2, true> : unpack_fast<Bits, 2, false>;
    case 3: return usn ? unpack_fast<Bits, 3, true> : unpack_fast<Bits, 3, false>;
    default: return usn ? unpack_fast<Bits, 4, true> : unpack_fast<Bits, 4, false>;
    }
}

constexpr FastUnpack kFastUnpack[4][4][2] = {
    {{fast_pair<32>(1, false), fast_pair<32>(1, true)}, {fast_pair<32>(2, false), fast_pair<32>(2, true)}, {fast_pair<32>(3, false), fast_pair<32>(3, true)}, {fast_pair<32>(4, false), fast_pair<32>(4, true)}},
    {{fast_pair<16>(1, false), fast_pair<16>(1, true)}, {fast_pair<16>(2, false), fast_pair<16>(2, true)}, {fast_pair<16>(3, false), fast_pair<16>(3, true)}, {fast_pair<16>(4, false), fast_pair<16>(4, true)}},
    {{fast_pair<8>(1, false), fast_pair<8>(1, true)}, {fast_pair<8>(2, false), fast_pair<8>(2, true)}, {fast_pair<8>(3, false), fast_pair<8>(3, true)}, {fast_pair<8>(4, false), fast_pair<8>(4, true)}},
    {{fast_pair<16>(1, false), fast_pair<16>(1, true)}, {fast_pair<16>(2, false), fast_pair<16>(2, true)}, {fast_pair<16>(3, false), fast_pair<16>(3, true)}, {fast_pair<16>(4, false), fast_pair<16>(4, true)}},
};

// u: the registers it fills by; dry: this thread only keeps the registers (shadow); into: another
// memory image than the unit's own (unpack_into, and the test aid PS2_VU_ISOLATE).
void unpack(int unit, Unit &u, bool dry, std::uint32_t cmd, const std::uint32_t *data, std::uint8_t *into = nullptr) {
    dry = dry && !into;
    if (dry && u.mode != 2) {
        u.num = 0;
        return;
    }
    const std::uint32_t vn = (cmd >> 26) & 3u, vl = (cmd >> 24) & 3u;
    const bool masked = (cmd >> 28) & 1u;
    const bool usn = (cmd >> 14) & 1u;
    std::uint32_t num = (cmd >> 16) & 0xFFu;
    if (!num) num = 256;
    std::uint32_t addr = cmd & 0x3FFu;
    if (unit == 1 && ((cmd >> 15) & 1u)) addr += u.tops;
    const std::uint32_t cl = u.cycle & 0xFFu, wl = (u.cycle >> 8) & 0xFFu;
    const std::uint32_t components = vn + 1;
    const std::uint32_t bits = element_bits(vl);
    std::size_t bit_pos = 0;
    auto read_element = [&]() -> std::uint32_t {
        const std::size_t word = bit_pos / 32, shift = bit_pos % 32;
        std::uint32_t raw = data[word] >> shift;
        if (bits < 32) raw &= (1u << bits) - 1u;
        bit_pos += bits;
        if (bits == 16) return usn ? raw : static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(raw)));
        if (bits == 8) return usn ? raw : static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(raw)));
        return raw;
    };
    std::uint32_t cycle = 0;
    std::uint8_t *mem = into ? into : dry ? g_dry_run : vu_data(unit);
    const std::uint32_t wrap = vu_qwords(unit);
    if (!masked && u.mode == 0 && !(wl > cl) && !(vn == 3 && vl == 3)) {
        kFastUnpack[vl][vn][usn ? 1 : 0](mem, wrap - 1, addr, wl, cl - wl, reinterpret_cast<const std::uint8_t *>(data), num);
        u.num = 0;
        return;
    }
    for (std::uint32_t n = 0; n < num; ++n) {
        const bool fill = wl > cl && cycle >= cl;
        std::uint32_t value[4] = {0, 0, 0, 0};
        if (!fill) {
            if (vn == 3 && vl == 3) {
                const std::uint32_t c = read_element() & 0xFFFFu;
                value[0] = (c & 0x1Fu) << 3;
                value[1] = ((c >> 5) & 0x1Fu) << 3;
                value[2] = ((c >> 10) & 0x1Fu) << 3;
                value[3] = ((c >> 15) & 1u) << 7;
            } else {
                for (std::uint32_t j = 0; j < components; ++j) value[j] = read_element();
                if (components == 1) value[1] = value[2] = value[3] = value[0];
                else if (components == 2) { value[2] = value[0]; value[3] = value[1]; }
            }
        }
        std::uint8_t *q = mem + (addr % wrap) * 16;
        const std::uint32_t mrow = std::min<std::uint32_t>(cycle, 3u);
        for (std::uint32_t j = 0; j < 4; ++j) {
            std::uint32_t m = masked ? (u.mask >> ((mrow * 4 + j) * 2)) & 3u : 0u;
            if (fill && m == 0) m = 1;
            std::uint32_t out;
            if (m == 3) continue;
            if (m == 1) out = u.row[j];
            else if (m == 2) out = u.col[mrow];
            else if (u.mode == 1) out = value[j] + u.row[j];
            else if (u.mode == 2) { out = value[j] + u.row[j]; u.row[j] = out; }
            else out = value[j];
            std::memcpy(q + j * 4, &out, 4);
        }
        ++addr;
        ++cycle;
        if (cl >= wl) {
            if (cycle >= wl) {
                addr += cl - wl;
                cycle = 0;
            }
        } else if (cycle >= wl) {
            cycle = 0;
        }
    }
    u.num = 0;
}

std::uint32_t data_words(const Unit &u, std::uint32_t cmd) {
    const std::uint32_t op = (cmd >> 24) & 0x7Fu;
    const std::uint32_t num = (cmd >> 16) & 0xFFu;
    switch (op) {
    case 0x20: return 1;
    case 0x30: case 0x31: return 4;
    case 0x4A: return (num ? num : 256u) * 2u;
    case 0x50: case 0x51: return ((cmd & 0xFFFFu) ? (cmd & 0xFFFFu) : 0x10000u) * 4u;
    default:
        if ((op & 0x60u) == 0x60u) return unpack_words(cmd, u, num ? num : 256u);
        return 0;
    }
}

void execute(const View &v, std::uint32_t cmd, const std::uint32_t *data) {
    const int unit = v.unit;
    Unit &u = v.u;
    const std::uint32_t op = (cmd >> 24) & 0x7Fu, imm = cmd & 0xFFFFu, num = (cmd >> 16) & 0xFFu;
    u.code = cmd;
    if (!v.vu_thread) ++g_commands[unit][op];
    switch (op) {
    case 0x00: break;
    case 0x01: u.cycle = imm; break;
    case 0x02: u.ofst = imm & 0x3FFu; u.dbf = false; u.tops = u.base; break;
    case 0x03: u.base = imm & 0x3FFu; break;
    case 0x04: u.itops = imm & 0x3FFu; break;
    case 0x05: u.mode = imm & 3u; break;
    case 0x06: gif::set_path3_masked((imm >> 15) & 1u); break;
    case 0x07: u.mark = imm; break;
    case 0x10: case 0x11: case 0x13: break;
    case 0x14: case 0x15: run_vu(v, imm * 8u); break;
    case 0x17:
        if (unit == 1 && !v.shadow) vu::units::sync();  // where VU1 stopped is with the workers
        run_vu(v, v.shadow ? 0u : vu::tpc(unit));
        break;
    case 0x20: u.mask = data[0]; break;
    case 0x30: std::memcpy(u.row, data, 16); break;
    case 0x31: std::memcpy(u.col, data, 16); break;
    case 0x4A: {
        if (v.shadow) break;
        if (unit == 1) vu::units::sync();
        std::uint8_t *code = unit ? g_vu1_code : g_vu0_code;
        const std::uint32_t size = unit ? 16384u : 4096u;
        const std::uint32_t count = num ? num : 256u;
        bool changed = false;
        for (std::uint32_t i = 0; i < count; ++i) {
            std::uint8_t *at = code + ((imm * 8u + i * 8u) & (size - 1));
            if (std::memcmp(at, data + i * 2, 8) == 0) continue;
            std::memcpy(at, data + i * 2, 8);
            changed = true;
        }
        if (changed) vu::code_changed(unit);
        break;
    }
    case 0x50: case 0x51:
        if (v.shadow) gif::scan_signals(2, reinterpret_cast<const std::uint8_t *>(data), imm ? imm : 0x10000u);
        else gif::transfer(2, reinterpret_cast<const std::uint8_t *>(data), imm ? imm : 0x10000u);
        break;
    default:
        if ((op & 0x60u) == 0x60u) {
            std::uint8_t *also = unit == 1 && !v.shadow ? vu::isolate_memory() : nullptr;
            if (also) {
                Unit copy = u;
                unpack(unit, copy, false, cmd, data, also);
            }
            if (unit == 1 && !v.shadow) {
                UnpackState s{u.cycle, u.mode, u.mask, u.tops, {u.row[0], u.row[1], u.row[2], u.row[3]}, {u.col[0], u.col[1], u.col[2], u.col[3]}};
                vu::units::unpack(cmd, data, unpack_words(cmd, u, num ? num : 256u), s);
            }
            unpack(unit, u, v.shadow, cmd, data);
        } else std::fprintf(stderr, "[vif%d] unknown command 0x%08X\n", unit, cmd);
        break;
    }
    if ((cmd & 0x80000000u) && !(u.err & 1u)) {
        static const bool trace = std::getenv("PS2_TRACE_VIFIRQ") != nullptr;
        if (trace) std::fprintf(stderr, "[vif%d] irq stall on cmd %08X (frame %llu)%s\n", unit, cmd, static_cast<unsigned long long>(ps2::frame_count()), v.vu_thread ? " vu-side" : "");
        u.stat |= 0xC00u;
        u.stalled = true;
        if (!v.vu_thread) hw::intc_raise(4u + static_cast<unsigned>(unit));
    }
}

std::size_t run(const View &v, const std::uint32_t *words, std::size_t count) {
    Unit &u = v.u;
    std::size_t pos = 0;
    while (pos < count && !u.stalled) {
        const std::uint32_t cmd = words[pos];
        const std::size_t start = pos + 1;
        const std::uint32_t need = data_words(u, cmd);
        if (start + need > count) break;
        execute(v, cmd, words + start);
        pos = start + need;
    }
    return pos;
}

void process(int unit) {
    const View v = view(unit);
    Unit &u = v.u;
    const std::size_t pos = run(v, u.pending.data(), u.pending.size());
    u.pending.erase(u.pending.begin(), u.pending.begin() + static_cast<std::ptrdiff_t>(pos));
}

}

void reset() {
    for (Unit &u : g_units) u = Unit{};
}

void unpack_into(std::uint8_t *mem, const UnpackState &state, std::uint32_t cmd, const std::uint32_t *data) {
    Unit u;
    u.cycle = state.cycle;
    u.mode = state.mode;
    u.mask = state.mask;
    u.tops = state.tops;
    std::memcpy(u.row, state.row, sizeof u.row);
    std::memcpy(u.col, state.col, sizeof u.col);
    unpack(1, u, false, cmd, data, mem);
}

void reset_vu_side() { g_vu_side = Unit{}; }

void stats() {
    for (int u = 0; u < 2; ++u) {
        std::fprintf(stderr, "[vif%d]", u);
        for (int op = 0; op < 128; ++op)
            if (g_commands[u][op]) std::fprintf(stderr, " %02X:%llu", op, static_cast<unsigned long long>(g_commands[u][op]));
        std::fprintf(stderr, "\n");
    }
}

namespace {
void transfer_words(int unit, const std::uint8_t *data, std::uint32_t qwc) {
    const View v = view(unit);
    Unit &u = v.u;
    if (u.pending.empty() && !u.stalled) {
        const auto *words = reinterpret_cast<const std::uint32_t *>(data);
        const std::size_t count = static_cast<std::size_t>(qwc) * 4;
        const std::size_t pos = run(v, words, count);
        if (pos < count) u.pending.assign(words + pos, words + count);
        return;
    }
    const std::size_t old = u.pending.size();
    u.pending.resize(old + static_cast<std::size_t>(qwc) * 4);
    std::memcpy(u.pending.data() + old, data, static_cast<std::size_t>(qwc) * 16);
    process(unit);
}
}

void transfer(int unit, const std::uint8_t *data, std::uint32_t qwc) {
    if (shadow(unit)) gs::queue::vu().post(gs::queue::kVif1, qwc, 0, data, qwc * 16);
    transfer_words(unit, data, qwc);
    // Without a render thread this thread draws: whatever waits behind a worker's packet goes out
    // before anything else can reach the GS.
    if (unit == 1 && !gs::queue::active()) gif::drain_inline();
}

// ---- VIF1 data by reference
// The DMA chain of a battle frame points at model data (REF tags): 38 MB a frame with 300 soldiers
// on screen, which the emulation thread used to copy into the VIF1 thread's ring. Now it posts the
// address; the VIF1 thread reads the block where it lies. What keeps that right is the store check
// in memory.hpp: the pages of every referenced block carry the number of the batch the block was
// sent in, a batch ends (kVifBatch) before guest code runs again, and a store to a page whose
// batch the VIF1 thread has not finished waits until it has.
// PS2_VIF_REF=0 turns it off; PS2_VIF_REF_CHECK=1 sends the copy as well and compares.
namespace {
std::atomic<std::uint32_t> g_batches_done{0}, g_batch_waiters{0};
std::uint32_t g_batch = 1;       // emulation thread: the batch being sent
bool g_batch_open = false;
std::atomic<std::uint64_t> g_ref_waits{0};
// Which pages may be read in place. The game also sends memory it writes (bone matrices, packet
// buffers, lists that move on a little every frame), and a store that has to wait for the VIF1
// thread costs most of a frame. So a page earns it: from the first time a block covers it the page
// is watched (kWatched in g_ref_epoch makes every store to it come by ref_write_wait); a store
// marks it written for good; a page still unwritten kTrial refreshes later is trusted, and only
// (kTrial was 60 until 2026-12-30: for the first second or two of a big battle every soldier was copied, and drawn without the
// graphics card's help, which slowed the game to 40 with FRAME RATE above 60. No page of a model is written in its first frames.)
// blocks lying wholly on trusted pages go by reference. Everything else is copied as before.
// A trusted page that is written after all makes that one store wait, and is then written too.
// Not for good: kAgain refreshes later it goes on trial once more. (The models of the next battle
// are loaded over those of the last; for good meant every battle but the first had all of it copied.)
constexpr std::uint32_t kWatched = 0xFFFFFFFFu;
const std::uint32_t kTrial = [] { const char *e = std::getenv("PS2_VIF_REF_TRIAL"); return e ? static_cast<std::uint32_t>(std::atoi(e)) : 10u; }();  // vblanks
constexpr std::uint32_t kAgain = 900;
enum : std::uint8_t { kUnknown, kOnTrial, kTrusted, kWritten };
std::uint32_t g_ref_version[kRamSize >> kRefPageShift];  // goes up whenever the page becomes trusted: what was decoded from it before is void
std::uint32_t g_ref_loads = 0;                            // and with every loaded state
std::uint8_t g_ref_page[kRamSize >> kRefPageShift];
std::uint32_t g_ref_since[kRamSize >> kRefPageShift];
}

// ---- Blocks decoded once
// A trusted block's words are the same every time it is sent. For the emulation thread, which only
// keeps VIF1's registers, it comes down to what the registers are afterwards; for the VIF1 thread, when
// it holds nothing but a soldier's strips, to one step for the worker (vu_units.hpp). PS2_VIF_BLOCKS=0
// has every command looked at each time; =1 only the emulation thread's side, =2 (default) both.
namespace {
int blocks_mode() {
    static const int mode = [] { const char *e = std::getenv("PS2_VIF_BLOCKS"); return e ? std::atoi(e) : 2; }();
    return mode;
}
constexpr std::uint64_t block_key(std::uint32_t address, std::uint32_t qwc) { return (static_cast<std::uint64_t>(address) << 16) | qwc; }

struct Outcome {  // for the emulation thread
    bool known = false;
    std::uint32_t version = 0, cycle = 0, cycle_after = 0, runs = 0, last_command = 0;
    bool unpacks = false;
    std::vector<std::pair<std::uint8_t, std::uint32_t>> counts;
};
std::unordered_map<std::uint64_t, Outcome> g_outcomes;

Outcome work_out(const std::uint32_t *words, std::uint32_t count, std::uint32_t version, std::uint32_t cycle) {
    Outcome o;
    o.version = version;
    o.cycle = cycle;
    Unit u;
    u.cycle = cycle;
    std::uint32_t seen[128] = {};
    std::uint32_t p = 0;
    while (p < count) {
        const std::uint32_t cmd = words[p], op = (cmd >> 24) & 0x7Fu;
        if (cmd & 0x80000000u) return o;
        const bool unpacks = (op & 0x60u) == 0x60u;
        if (!unpacks && op != 0x00 && op != 0x01 && op != 0x14 && op != 0x15) return o;
        const std::uint32_t need = data_words(u, cmd);
        if (p + 1 + need > count) return o;
        if (op == 0x01) u.cycle = cmd & 0xFFFFu;
        if (op == 0x14 || op == 0x15) ++o.runs;
        o.unpacks = o.unpacks || unpacks;
        ++seen[op];
        o.last_command = cmd;
        p += 1 + need;
    }
    o.cycle_after = u.cycle;
    for (std::uint32_t k = 0; k < 128; ++k)
        if (seen[k]) o.counts.push_back({static_cast<std::uint8_t>(k), seen[k]});
    o.known = true;
    return o;
}

// VIF1's registers after the block, without going through it. False: go through it.
bool skip_through(std::uint32_t address, std::uint32_t qwc, std::uint32_t version) {
    Unit &u = g_units[1];
    if (!blocks_mode() || !u.pending.empty() || u.stalled || u.mode == 2) return false;
    const std::uint64_t key = block_key(address, qwc) ^ (static_cast<std::uint64_t>(u.cycle & 0xFFFFu) << 48);  // (its length depends on the cycle register)
    static struct Near {
        std::uint64_t key = ~0ull;
        Outcome *outcome = nullptr;  // (an unordered_map's entries stay where they are)
    } near_by[8192];
    Near &n = near_by[(key * 0x9E3779B97F4A7C15ull) >> 51];
    if (n.key != key) n = {key, &g_outcomes[key]};
    Outcome &o = *n.outcome;
    if (o.version != version || o.cycle != u.cycle || !o.last_command) {
        o = work_out(reinterpret_cast<const std::uint32_t *>(g_ram + address), qwc * 4, version, u.cycle);
        if (!o.known) o.last_command = 1;  // (looked at, and not to be skipped)
    }
    if (!o.known) return false;
    if (o.runs) {
        const std::uint32_t other = u.base + (u.dbf ? 0u : u.ofst);
        u.top = o.runs & 1u ? u.tops : other;
        u.itop = u.itops;
        if (o.runs & 1u) {
            u.dbf = !u.dbf;
            u.tops = other;
        }
    }
    u.cycle = o.cycle_after;
    if (o.unpacks) u.num = 0;
    u.code = o.last_command;
    for (const auto &[op, n] : o.counts) g_commands[1][op] += n;
    return true;
}

// For the VIF1 thread. A block is never freed while a worker may use it: replaced ones wait in g_retired.
std::unordered_map<std::uint64_t, std::unique_ptr<vu::units::Block>> g_blocks;
std::vector<std::unique_ptr<vu::units::Block>> g_retired;
std::uint32_t g_reading_batch = 1;

std::unique_ptr<vu::units::Block> decode_block(const std::uint32_t *words, std::uint32_t count, std::uint32_t version) {
    auto b = std::make_unique<vu::units::Block>();
    b->version = version;
    for (std::uint32_t p = 0; p < count;) {
        const std::uint32_t cmd = words[p], op = (cmd >> 24) & 0x7Fu, imm = cmd & 0xFFFFu;
        if (cmd & 0x80000000u) return b;
        ++p;
        if (op == 0x6C) {  // V4-32, no mask: whole quadwords
            const std::uint32_t num = (cmd >> 16) & 0xFFu ? (cmd >> 16) & 0xFFu : 256u, at = imm & 0x3FFu;
            if (!(imm & 0x8000u) || p + num * 4 > count) return b;
            b->steps.push_back({nullptr, p * 4, static_cast<std::uint16_t>(num), static_cast<std::uint16_t>(at)});
            b->reach = std::max(b->reach, at + num);
            p += num * 4;
        } else if (op == 0x14 || op == 0x15) {
            const auto fn = vu::units::mesh_program(imm * 8u);
            if (!fn) return b;
            if (b->steps.empty() || b->steps.back().fn) b->steps.push_back({});
            b->steps.back().fn = fn;
            ++b->runs;
            const auto known = std::find_if(b->programs.begin(), b->programs.end(), [&](const auto &q) { return q.address == imm * 8u; });
            if (known == b->programs.end()) b->programs.push_back({imm * 8u, fn});
        } else if (op != 0x00) {
            return b;
        }
        b->last_command = cmd;
    }
    if (!b->runs || b->runs > 256 || b->reach > 1024) return b;
    // What is left in VU1 memory: of all uploads to one quadword, the last.
    std::bitset<1024> have[2];
    std::uint32_t half = b->runs & 1u;
    for (std::size_t k = b->steps.size(); k-- > 0;) {
        const vu::units::BlockStep &s = b->steps[k];
        if (s.fn) half ^= 1u;  // (its upload came before the call that changed over)
        for (std::uint32_t q = 0; q < s.qwords;) {
            if (have[half][s.at + q]) {
                ++q;
                continue;
            }
            std::uint32_t n = 0;
            while (q + n < s.qwords && !have[half][s.at + q + n]) have[half][s.at + q + n++] = true;
            b->left.push_back({s.from + q * 16, static_cast<std::uint16_t>(half), static_cast<std::uint16_t>(s.at + q), static_cast<std::uint16_t>(n)});
            q += n;
        }
    }
    b->usable = true;
    if (std::all_of(b->programs.begin(), b->programs.end(), [](const auto &q) { return vu::units::skin_program(q.address); }))
        b->mesh = soldier::mesh_of(*b, reinterpret_cast<const std::uint8_t *>(words));
    return b;
}

bool take_block(std::uint32_t address, std::uint32_t qwc, std::uint32_t version) {
    Unit &u = g_vu_side;
    const std::uint32_t cl = u.cycle & 0xFFu;
    if (blocks_mode() < 2 || !vu::units::recording() || !u.pending.empty() || u.stalled || u.mode != 0 || !cl || cl != ((u.cycle >> 8) & 0xFFu)) return false;
    std::unique_ptr<vu::units::Block> &b = g_blocks[block_key(address, qwc)];
    const std::uint8_t *data = g_ram + address;
    if (!b || b->version != version) {
        if (b) g_retired.push_back(std::move(b));
        if (g_retired.size() > 2000) {
            vu::units::sync();
            g_retired.clear();
        }
        b = decode_block(reinterpret_cast<const std::uint32_t *>(data), qwc * 4, version);
        if (!vu::units::recording()) return false;
    }
    if (!b->usable) return false;
    const std::uint32_t tops = u.tops, other = u.base + (u.dbf ? 0u : u.ofst);
    if (!vu::units::run_block(*b, data, tops, other, u.itops, g_reading_batch)) return false;
    u.top = b->runs & 1u ? tops : other;
    u.itop = u.itops;
    if (b->runs & 1u) {
        u.dbf = !u.dbf;
        u.tops = other;
    }
    u.num = 0;
    u.code = b->last_command;
    vu::set_tops(1, u.top, u.itop);
    std::uint8_t *mem = vu_data(1);
    for (const auto &piece : b->left) std::memcpy(mem + ((piece.half ? other : tops) + piece.at) * 16u, data + piece.from, static_cast<std::size_t>(piece.qwords) * 16);
    return true;
}
}

namespace {
// Whether a block may be read where it lies, and which state of it that is.
bool pages_trusted(std::uint32_t address, std::uint32_t qwc, std::uint32_t &version, bool &written) {
    const std::uint32_t last = (address + qwc * 16 - 1) >> kRefPageShift;
    bool trusted = true;
    version = g_ref_loads;
    for (std::uint32_t page = address >> kRefPageShift; page <= last; ++page) {
        std::uint8_t &state = g_ref_page[page];
        const std::uint32_t now = static_cast<std::uint32_t>(ps2::frame_count());
        if (state == kUnknown) {
            state = kOnTrial;
            g_ref_since[page] = now;
            g_ref_epoch[page] = kWatched;
        } else if (state == kOnTrial && now - g_ref_since[page] >= kTrial) {
            state = kTrusted;
            g_ref_epoch[page] = 0;
            ++g_ref_version[page];
        } else if (state == kWritten && now - g_ref_since[page] >= kAgain) {
            state = kOnTrial;
            g_ref_since[page] = now;
            g_ref_epoch[page] = kWatched;
        }
        version += g_ref_version[page];
        trusted = trusted && state == kTrusted;
        written = written || state == kWritten;
    }
    return trusted;
}
}

bool transfer_ref(std::uint32_t address, std::uint32_t qwc) { return transfer_tag_ref(nullptr, address, qwc); }

bool transfer_tag_ref(const std::uint8_t *tag, std::uint32_t address, std::uint32_t qwc) {
    static const bool on = [] { const char *e = std::getenv("PS2_VIF_REF"); return !e || std::atoi(e) != 0; }();
    static const bool check = std::getenv("PS2_VIF_REF_CHECK") != nullptr;
    if (!on || !shadow(1) || qwc < 8 || address >= kRamSize || static_cast<std::uint64_t>(address) + static_cast<std::uint64_t>(qwc) * 16 > kRamSize) return false;
    std::uint32_t version = 0;
    bool written = false;
    const bool trusted = pages_trusted(address, qwc, version, written);
    if (hitch_log_ms() > 0.0) {  // (the log: how much goes by reference, and why the rest is copied)
        static std::uint64_t by_ref = 0, on_trial = 0, was_written = 0, since = 0;
        (trusted ? by_ref : written ? was_written : on_trial) += qwc * 16ull;
        if (ps2::frame_count() >= since + 60) {
            std::uint32_t pages_written = 0, pages_trusted = 0, pages_trial = 0;
            for (std::uint8_t w : g_ref_page) pages_written += w == kWritten, pages_trusted += w == kTrusted, pages_trial += w == kOnTrial;
            std::fprintf(stderr, "[vif-ref] frame %llu: in 60 frames %.0f MB read in place, %.0f MB copied for pages on trial, %.0f MB copied for pages that were written; pages trusted %u, on trial %u, written %u\n",
                         static_cast<unsigned long long>(ps2::frame_count()), by_ref / 1048576.0, on_trial / 1048576.0, was_written / 1048576.0, pages_trusted, pages_trial, pages_written);
            by_ref = on_trial = was_written = 0;
            since = ps2::frame_count();
        }
    }
    if (!trusted) return false;
    for (std::uint32_t page = address >> kRefPageShift; page <= (address + qwc * 16 - 1) >> kRefPageShift; ++page) g_ref_epoch[page] = g_batch;
    g_batch_open = true;
    if (tag && check) gs::queue::vu().post(gs::queue::kVif1, 1, 0, tag, 16);
    if (check) gs::queue::vu().post(gs::queue::kVif1Ref, qwc, address, g_ram + address, qwc * 16);
    else gs::queue::vu().post(tag ? gs::queue::kVif1TagRef : gs::queue::kVif1Ref, qwc | (version << 16), address, tag, tag ? 16 : 0);
    if (tag) transfer_words(1, tag, 1);
    if (check || !skip_through(address, qwc, version & 0xFFFFu)) transfer_words(1, g_ram + address, qwc);  // this thread's own run through the commands (no VU1 work)
    return true;
}

// The last batch that nobody reads any more: the VIF1 thread is past it, and the workers that take
// their uploads from its blocks have finished. (The emulation thread, and the helpers that work for
// it: a store of theirs may have to wait too. Each step is taken by whoever checked that batch.)
std::uint32_t batches_read() {
    static std::atomic<std::uint32_t> read{0};
    const std::uint32_t passed = g_batches_done.load(std::memory_order_acquire);
    std::uint32_t at = read.load(std::memory_order_acquire);
    while (at < passed && vu::units::batch_users(at + 1) == 0)
        if (read.compare_exchange_weak(at, at + 1, std::memory_order_acq_rel)) ++at;
    return at;
}

#include "vif_people.inl"

void end_refs() {
    if (!g_batch_open) return;
    g_batch_open = false;
    gs::queue::vu().post(gs::queue::kVifBatch, g_batch, 0, nullptr, 0);
    ++g_batch;
    g_ref_done_seen = batches_read();
    static const bool log = std::getenv("PS2_DW3_DRAW_LOG") != nullptr;
    if (log && g_batch % 200 == 0) {
        std::uint32_t written = 0, trusted = 0;
        for (std::uint8_t w : g_ref_page) written += w == kWritten, trusted += w == kTrusted;
        std::fprintf(stderr, "[vif-ref] batch %u: %llu stores have waited so far, %u pages written, %u trusted, VIF1 thread at batch %u\n", g_batch, static_cast<unsigned long long>(g_ref_waits.load()), written, trusted, g_batches_done.load());
    }
}

// PS2_VIF_SHAPE=<frame>: test aid, writes what one frame's referenced blocks hold (vif_shape.txt).
void note_shape(std::uint32_t address, std::uint32_t qwc) {
    static const std::uint64_t at = [] { const char *e = std::getenv("PS2_VIF_SHAPE"); return e ? static_cast<std::uint64_t>(std::atoll(e)) : 0u; }();
    if (!at || ps2::frame_count() != at) return;
    static std::FILE *f = std::fopen("vif_shape.txt", "w");
    if (!f) return;
    const auto *w = reinterpret_cast<const std::uint32_t *>(g_ram + address);
    std::fprintf(f, "%08X %u:", address, qwc);
    Unit u = g_vu_side;
    for (std::size_t p = u.pending.size() ? qwc * 4u : 0u; p < qwc * 4u;) {
        const std::uint32_t cmd = w[p], op = (cmd >> 24) & 0x7Fu;
        std::fprintf(f, " %02X", op);
        if (op == 1) u.cycle = cmd & 0xFFFFu;
        if ((op & 0x60u) == 0x60u) std::fprintf(f, "(%X,%u)", cmd & 0xFFFFu, (cmd >> 16) & 0xFFu);
        if (op == 0x14 || op == 0x01 || op == 0x04 || op == 0x05) std::fprintf(f, "[%X]", cmd & 0xFFFFu);
        p += 1 + data_words(u, cmd);
    }
    std::fprintf(f, "\n");
}

void take_ref(std::uint32_t address, std::uint32_t qwc, const std::uint8_t *copy) {
    note_shape(address, qwc & 0xFFFFu);
    if (copy) {  // PS2_VIF_REF_CHECK: was the block still what was sent?
        static std::uint64_t blocks = 0, changed = 0;
        ++blocks;
        if (std::memcmp(copy, g_ram + address, static_cast<std::size_t>(qwc) * 16) != 0 && ++changed <= 20)
            std::fprintf(stderr, "[vif-ref] block %08X (%u qwords) changed before it was read (frame %llu)\n", address, qwc, static_cast<unsigned long long>(ps2::frame_count()));
        if (blocks % 2000000 == 0) std::fprintf(stderr, "[vif-ref] %llu blocks by reference, %llu changed before they were read\n", static_cast<unsigned long long>(blocks), static_cast<unsigned long long>(changed));
        transfer(1, copy, qwc);
        return;
    }
    const std::uint32_t version = qwc >> 16;
    qwc &= 0xFFFFu;
    if (!take_block(address, qwc, version)) transfer(1, g_ram + address, qwc);
}

void batch_done(std::uint32_t batch) {
    vu::units::end_batch();
    g_reading_batch = batch + 1;
    g_batches_done.store(batch, std::memory_order_seq_cst);
    if (g_batch_waiters.load(std::memory_order_seq_cst)) gs::queue::notify(g_batches_done);
}

bool stalled(int unit) { return state(unit).stalled; }

std::uint32_t read(int unit, std::uint32_t reg) {
    const Unit &u = state(unit);
    switch (reg) {
    case 0x00: {
        std::uint32_t stat = u.stat | (u.dbf ? 0x80u : 0u);
        // With FDR set the FIFO runs from the GS, and a download keeps it as full as the
        // game drains it: sceGsExecStoreImage polls FQC before each qword it reads.
        if (unit == 1 && (u.stat & 0x800000u)) stat |= 16u << 24;
        return stat;
    }
    case 0x20: return u.err;
    case 0x30: return u.mark;
    case 0x40: return u.cycle;
    case 0x50: return u.mode;
    case 0x60: return u.num;
    case 0x70: return u.mask;
    case 0x80: return u.code;
    case 0x90: return u.itops;
    case 0xA0: return u.base;
    case 0xB0: return u.ofst;
    case 0xC0: return u.tops;
    case 0xD0: return u.itop;
    case 0xE0: return u.top;
    default:
        if (reg >= 0x100 && reg < 0x140) return u.row[(reg - 0x100) >> 4];
        if (reg >= 0x140 && reg < 0x180) return u.col[(reg - 0x140) >> 4];
        return 0;
    }
}

void write(int unit, std::uint32_t reg, std::uint32_t value) {
    if (shadow(unit)) gs::queue::vu().post(gs::queue::kVif1Write, reg, value, nullptr, 0);
    Unit &u = state(unit);
    switch (reg) {
    case 0x00:
        if (unit == 1) u.stat = (u.stat & ~0x800000u) | (value & 0x800000u);
        break;
    case 0x10:
        if (value & 1u) {
            // A reset leaves the filling registers alone, as in PCSX2: Downhill
            // Domination sets ROW once and resets the VIF before every frame.
            Unit fresh{};
            std::memcpy(fresh.row, u.row, sizeof fresh.row);
            std::memcpy(fresh.col, u.col, sizeof fresh.col);
            u = fresh;
        }
        if (value & 8u) {
            static const bool trace = std::getenv("PS2_TRACE_VIFIRQ") != nullptr;
            if (trace) std::fprintf(stderr, "[vif%d] STC (was stalled %d, frame %llu)\n", unit, u.stalled ? 1 : 0, static_cast<unsigned long long>(ps2::frame_count()));
            u.stat &= ~0x3F00u;
            if (u.stalled) {
                u.stalled = false;
                process(unit);
                if (!u.stalled && !on_vu_thread()) dmac::resume(unit);
            }
        }
        break;
    case 0x20: u.err = value; break;
    case 0x30: u.mark = value; break;
    default:
        if (reg >= 0x100 && reg < 0x140) u.row[(reg - 0x100) >> 4] = value;
        else if (reg >= 0x140 && reg < 0x180) u.col[(reg - 0x140) >> 4] = value;
        break;
    }
}

}

namespace ps2::vif {

void state(ps2::state::Stream &s) {
    s.tag("vif");
    if (s.loading()) people_forget();
    if (s.loading()) ++g_ref_loads;  // other memory: nothing decoded before holds
    for (Unit *u : {&g_units[0], &g_units[1], &g_vu_side}) {
        s.pod(u->stat);
        s.pod(u->err);
        s.pod(u->mark);
        s.pod(u->cycle);
        s.pod(u->mode);
        s.pod(u->num);
        s.pod(u->mask);
        s.pod(u->code);
        s.pod(u->itops);
        s.pod(u->base);
        s.pod(u->ofst);
        s.pod(u->tops);
        s.pod(u->itop);
        s.pod(u->top);
        s.pod(u->row);
        s.pod(u->col);
        s.pod(u->dbf);
        s.pod(u->stalled);
        s.vec(u->pending);
    }
}

}

namespace ps2 {

void ref_written_span(std::uint32_t a, std::uint32_t n) {
    if (!n) return;
    const std::uint32_t first = (a & (kRamSize - 1)) >> kRefPageShift, last = std::min<std::uint32_t>(((a & (kRamSize - 1)) + n - 1) >> kRefPageShift, (kRamSize >> kRefPageShift) - 1);
    for (std::uint32_t page = first; page <= last; ++page) {
        if (vif::g_ref_page[page] == vif::kUnknown && !g_ref_epoch[page]) continue;  // never sent: nothing to note
        vif::g_ref_page[page] = vif::kWritten;
        vif::g_ref_since[page] = static_cast<std::uint32_t>(frame_count());
        if (g_ref_epoch[page] == vif::kWatched) g_ref_epoch[page] = 0;
    }
}

// A store to memory the VIF1 thread has still to read: wait until it has (memory.hpp).
void ref_write_wait(std::uint32_t a) {
    const std::uint32_t need = g_ref_epoch[a >> kRefPageShift];
    vif::g_ref_page[a >> kRefPageShift] = vif::kWritten;  // blocks on this page are copied from now on
    vif::g_ref_since[a >> kRefPageShift] = static_cast<std::uint32_t>(frame_count());
    if (need == vif::kWatched) {  // on trial: nothing was sent by reference from it
        g_ref_epoch[a >> kRefPageShift] = 0;
        return;
    }
    std::uint32_t done = vif::batches_read();
    if (done < need) {
        vif::g_ref_waits.fetch_add(1, std::memory_order_relaxed);
        vif::g_batch_waiters.fetch_add(1, std::memory_order_seq_cst);
        while ((done = vif::batches_read()) < need) {
            const std::uint32_t passed = vif::g_batches_done.load(std::memory_order_seq_cst);
            if (passed < need) gs::queue::wait_briefly(vif::g_batches_done, passed, 1);
            else std::this_thread::yield();  // the workers are at the last of it
        }
        vif::g_batch_waiters.fetch_sub(1, std::memory_order_seq_cst);
    }
    g_ref_done_seen = done;
}

}
