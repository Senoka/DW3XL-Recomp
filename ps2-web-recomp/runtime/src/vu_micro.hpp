#pragma once

#include "ps2/cpu.hpp"

#include <cstdint>

namespace ps2::state {
class Stream;
}

namespace ps2::vu {

// Test aid PS2_VU_ISOLATE: a second VU1 memory image that receives the uploads only (null when off).
std::uint8_t *isolate_memory();

void state(ps2::state::Stream &s);

// A worker thread's own VU1 (vu_units.cpp): while one is set for the thread, programs take TOP and
// ITOP from it and their XGKICK packets go to its sink instead of the GIF.
struct WorkerVu1 {
    std::uint32_t top = 0, itop = 0;
    std::uint8_t *mem = nullptr;
    std::uint32_t skip_kicks = 0;
    bool escaped = false;  // the program ran into code outside its translation
    void (*kick)(void *ctx, const std::uint8_t *packet, std::uint32_t qwc) = nullptr;
    void *ctx = nullptr;
};
void set_worker(WorkerVu1 *worker);
// The translated program VU1 would run at this address (null: none), and its key. VIF1's thread only.
void (*program_at(std::uint32_t address, std::uint64_t &key))(Vu0Regs &, std::uint8_t *);
// No VU1 debugging mode is on (checks, captures, the interpreter, the JIT).
bool plain_programs();

void reset();
void run(int unit, std::uint32_t address);
std::uint32_t tpc(int unit);
void set_tops(int unit, std::uint32_t top, std::uint32_t itop);
void code_changed(int unit);
Vu0Regs &regs(int unit);
std::uint64_t interpreted_calls();
void dump();   // how much was not translated ahead

}
