#pragma once

#include <cstdint>
#include <vector>

namespace ps2 {
struct Vu0Regs;
}

namespace ps2::vif {
struct UnpackState;
}
namespace ps2::soldier {
struct Mesh;
}

// Each soldier's VU1 work on a worker thread (vu_units.cpp).
namespace ps2::vu::units {

struct Unit;

// On the thread that runs VIF1 for real:
// a program call; true when it was recorded for a worker (a placeholder went down the GIF path).
bool run(std::uint32_t address, std::uint32_t top, std::uint32_t itop);
// an UNPACK about to be done (recorded when a unit is open).
void unpack(std::uint32_t cmd, const std::uint32_t *data, std::uint32_t words, const vif::UnpackState &state);
// VU1 memory and registers brought up to date (waits for the workers).
void sync();

// A block of soldier model data the DMA chain refers to, decoded once (vif.cpp). There are about a
// hundred of them on a battlefield, sent fifteen hundred times a frame: uploads to TOPS, each followed
// by a program that turns it into one strip, some 25,000 to 60,000 a frame. The thread that runs VIF1
// used to take each upload and each call in hand; now a block is one step for it, and the worker does
// the uploads straight from main memory.
struct BlockStep {
    void (*fn)(Vu0Regs &, std::uint8_t *) = nullptr;  // the program to run after the upload (null: only an upload)
    std::uint32_t from = 0;                           // the upload's data, in bytes from the block's start
    std::uint16_t qwords = 0, at = 0;                 // how much, and where to, counted from TOPS
};
struct Block {
    struct Piece {
        std::uint32_t from;
        std::uint16_t half, at, qwords;
    };
    struct Program {
        std::uint32_t address;
        void (*fn)(Vu0Regs &, std::uint8_t *);
    };
    bool usable = false;
    std::uint32_t version = 0, runs = 0, reach = 0, last_command = 0;  // reach: the farthest upload's end from TOPS
    std::vector<BlockStep> steps;
    std::vector<Program> programs;  // the ones it calls: they must still be at their addresses
    std::vector<Piece> left;        // what its uploads leave in VU1 memory (half: which of the two TOPS)
    const soldier::Mesh *mesh = nullptr;  // the same strips for the graphics card (soldier_mesh.hpp), when all of them are skinned
};
// Whether a soldier's unit is under way.
bool recording();
// The program at this address when it is one of a soldier's mesh programs, else null.
using ProgramFn = void (*)(Vu0Regs &, std::uint8_t *);
ProgramFn mesh_program(std::uint32_t address);
// Whether that one is the skinned-mesh program (7967).
bool skin_program(std::uint32_t address);
// The whole block for the unit under way; false when it has to go command by command. batch: the one
// its data was sent in (vif.cpp): batch_users() stays above 0 until no worker reads that data any more.
bool run_block(const Block &block, const std::uint8_t *data, std::uint32_t tops, std::uint32_t other_tops, std::uint32_t itop, std::uint32_t batch);
std::uint32_t batch_users(std::uint32_t batch);
// No unit may stay open with referenced data in it once its batch has ended.
void end_batch();

// On the drawing side, at a placeholder.
void render_run(Unit *unit, std::uint32_t run);
void render_runs(Unit *unit, std::uint32_t first, std::uint32_t count);

double busy_ms();
unsigned worker_count();

}
