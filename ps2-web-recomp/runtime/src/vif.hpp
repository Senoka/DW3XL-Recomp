#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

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
// The same with the quadword ahead of it (the DMA tag's), in one message; false: nothing was sent.
bool transfer_tag_ref(const std::uint8_t *tag, std::uint32_t address, std::uint32_t qwc);
void end_refs();
// On the VIF1 thread: a referenced block, and the end of a batch of them.
void take_ref(std::uint32_t address, std::uint32_t qwc, const std::uint8_t *copy);
void batch_done(std::uint32_t batch);

// ---- People in one message
// What draws the people (dw3_drawlist.cpp) goes to the VIF1 thread as a whole, not tag by tag through the DMA: the threads that
// write the pieces also look at what is in them (look_through), the emulation thread settles each model block they use once, and
// the VIF1 thread goes through the list by itself. The game's packet holds the same as ever, for what is not taken and for saved states.
struct Effect {  // what a stretch of VIF code does to the registers
    std::uint32_t runs = 0, code = 0, cycle = 0, itops = 0, itop = 0;
    bool any = false, sets_cycle = false, sets_itops = false, knows_itop = false, unpacks = false;  // knows_itop: the last run's, set in here
};
struct PeopleList {
    static constexpr unsigned kThreads = 17;
    struct Use {  // a block the pieces point at
        std::uint32_t address = 0, qwc = 0;
        std::uint32_t copy = ~0u;  // where in `copies`, when its memory was not one that is read in place
        bool plain = false;  // VIF code from its first word to its last
        Effect effect;
    };
    struct Own {  // one thread's
        std::vector<std::uint8_t> out;
        std::vector<Use> uses;
        std::vector<std::uint8_t> copies;
        std::vector<std::uint32_t> table;  // 1 + index in uses
    };
    struct Piece {
        const std::uint8_t *data = nullptr;
        std::uint32_t size = 0, last_tag = 0;
        Effect effect;
    };
    struct Segment {
        std::uint32_t from = 0, size = 0, first = 0, count = 0;  // where it is in the game's packet; its pieces
    };
    struct Block {
        std::uint64_t key = 0;
        std::uint32_t version = 0;
        std::uint32_t at = 0;                // 1 + where in `copies`, until they are all there
        const std::uint8_t *copy = nullptr;  // if it is not read in place
    };
    Own own[kThreads];
    std::vector<Piece> pieces;
    std::vector<Segment> segments;
    std::vector<Block> blocks;
    std::vector<std::uint8_t> copies;
    std::uint32_t batch = 0;
    bool listed = false, settled = false;
    std::atomic<std::uint32_t> reading{0};
};
bool people_on();
PeopleList *people_list();                      // an empty one
bool look_through(PeopleList &list, unsigned thread, const std::uint8_t *data, std::uint32_t size, Effect &effect, std::uint32_t &last_tag);
void people_ready(PeopleList *list);            // its segments are in the game's packet
extern std::uint32_t g_people_waiting;          // segments in all lists: nothing to ask below while 0
bool send_people(std::uint32_t tadr, std::uint32_t &size, std::uint32_t &last_tag);  // the DMA is at this address
void take_people(PeopleList *list, std::uint32_t segment);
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
