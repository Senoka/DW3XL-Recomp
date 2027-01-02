#pragma once
// The helper threads that run the game's own per-soldier code (dw3_parallel.cpp), for the other
// parts that hand work to them (dw3_drawlist.cpp). Emulation thread only, one batch at a time.
#include "ps2/fpu.hpp"
#include "ps2/fpu4.hpp"
#include "ps2/generated.hpp"

#include <atomic>
#include <cstdint>

namespace ps2::parallel {

// The rounding the four-lane arithmetic is quickest with (fpu.hpp t_chop), around game code that is called from code of ours
// with float arithmetic of its own (fp::HostFloat). The results are the same without it, at three times the work.
struct GameRounding {
    const bool was = fp::t_chop;  // (then it is set already: reading and setting it costs more than a small piece of work)
    unsigned csr = 0;
    GameRounding() {
        if (!was) csr = _mm_getcsr(), _mm_setcsr(fp4::kCsr), fp::t_chop = true;
    }
    ~GameRounding() {
        if (!was) _mm_setcsr(csr), fp::t_chop = false;
    }
    GameRounding(const GameRounding &) = delete;
    GameRounding &operator=(const GameRounding &) = delete;
};

struct Item {
    std::uint32_t slot, index;
};

struct Batch {
    std::uint32_t body = 0;
    const Item *items = nullptr;
    std::uint32_t count = 0, last = 0;  // last: the item the game's loop would do last
    std::atomic<std::uint32_t> next{0};
    void (*each)(std::uint32_t) = nullptr;  // instead of the body: this, for 0 to count - 1
    // Instead of the pose loops' own registers: `before` sets the Cpu up for an item and its pc (false:
    // nothing to do for it), `done` looks at what came of it.
    bool (*before)(Cpu &w, const Item &item, unsigned thread) = nullptr;
    void (*done)(Cpu &w, const Item &item, unsigned thread) = nullptr;
    const Cpu *base = nullptr;
    unsigned csr = 0;
    std::uint32_t chunk = 2;  // items a thread takes at a time
    bool chop = false;  // the calling thread's fp::t_chop: MXCSR set for the fast COP2 arithmetic
    std::atomic<std::int64_t> spent{0};
    std::atomic<bool> failed{false};
    Cpu after;  // the Cpu after item `last`
    std::uint8_t memory_after[4096];  // and that thread's VU0 data memory
};

unsigned thread_count();                    // in all, the calling one with them; 0 or 1: no helpers
void start_batch(Batch &b, const Cpu &c);   // base, rounding and counters as they are now
void run_on_all(Batch &b);
void run_here(Batch &b);
constexpr unsigned kMaxThreads = 16;

}
