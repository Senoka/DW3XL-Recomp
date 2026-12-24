#pragma once

#include <cstdint>

namespace ps2::state {
class Stream;
}

namespace ps2::vif {

void state(ps2::state::Stream &s);

void reset();
void reset_vu_side();
void stats();
void transfer(int unit, const std::uint8_t *data, std::uint32_t qwc);
// VIF1 data in main memory, by reference (emulation thread, when VIF1 runs on its own thread):
// true when taken, and then end_refs() must follow before guest code runs again.
bool transfer_ref(std::uint32_t address, std::uint32_t qwc);
void end_refs();
// On the VIF1 thread: a referenced block, and the end of a batch of them.
void take_ref(std::uint32_t address, std::uint32_t qwc, const std::uint8_t *copy);
void batch_done(std::uint32_t batch);
bool stalled(int unit);
std::uint32_t read(int unit, std::uint32_t reg);
void write(int unit, std::uint32_t reg, std::uint32_t value);

// What an UNPACK depends on besides its own words, and the same UNPACK done on another VU1 memory
// image (vu_units.cpp).
struct UnpackState {
    std::uint32_t cycle, mode, mask, tops, row[4], col[4];
};
void unpack_into(std::uint8_t *mem, const UnpackState &state, std::uint32_t cmd, const std::uint32_t *data);

}
