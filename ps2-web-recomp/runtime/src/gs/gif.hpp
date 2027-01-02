#pragma once

#include <cstdint>

namespace ps2::state {
class Stream;
}

namespace ps2::vu::units {
struct Unit;
}

namespace ps2::gif {

// A placeholder for a PATH1 packet a worker thread is still making (vu_units.cpp): it takes the
// packet's place in the order things reach the GS.
void defer(int path, vu::units::Unit *unit, std::uint32_t run);
// The same for `count` packets of PATH1 in a row, run `first` on (with a render thread only).
void defer_all(vu::units::Unit *unit, std::uint32_t first, std::uint32_t count);
// Without a render thread: draw what is queued behind such placeholders (waits for the workers).
void drain_inline();
// For a packet the render thread draws without walking it (gs::draw_strip): its tags in the
// statistics, and (PS2_RING_HASH) its bytes in the running hash of everything drawn.
void note_packed_tags(int path, std::uint32_t tags);
void hash_drawn(int path, const std::uint8_t *data, std::uint32_t qwc);

void state(ps2::state::Stream &s);

void reset();
void stats();
void transfer(int path, const std::uint8_t *data, std::uint32_t qwc);
void render(int path, const std::uint8_t *data, std::uint32_t qwc);
void render_reset();
void scan_signals(int path, const std::uint8_t *data, std::uint32_t qwc);
bool busy(int path);
bool scanning(int path);  // scan_signals is inside a packet
std::uint32_t read(std::uint32_t a);
void write(std::uint32_t a, std::uint32_t v);
// MSKPATH3 from VIF1, reported back to the EE in GIF_STAT.M3P
void set_path3_masked(bool masked);
// Forgets PATH3 data held back by the mask, on the thread that holds it
void drop_held();
// VIF1 has run out of work (its DMA ended), so an unmasked PATH3 has the GIF to itself
void vif1_idle();

}
