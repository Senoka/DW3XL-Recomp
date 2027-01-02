#pragma once

#include "ps2/cpu.hpp"
#include "ps2/system.hpp"

#include <cstdint>
#include <functional>
#include <vector>

namespace ps2::state {
class Stream;
}

namespace ps2::soldier {
struct Mesh;
struct Pose;
}

namespace ps2::gs {

inline constexpr std::uint32_t kMemorySize = 4u << 20;

enum Psm : std::uint32_t {
    PSMCT32 = 0x00, PSMCT24 = 0x01, PSMCT16 = 0x02, PSMCT16S = 0x0A,
    PSMT8 = 0x13, PSMT4 = 0x14, PSMT8H = 0x1B, PSMT4HL = 0x24, PSMT4HH = 0x2C,
    PSMZ32 = 0x30, PSMZ24 = 0x31, PSMZ16 = 0x32, PSMZ16S = 0x3A,
};

struct Vertex {
    std::uint32_t x, y, z;
    std::uint8_t r, g, b, a;
    float q, s, t;
    std::uint32_t u, v;
    std::uint8_t f;
    std::uint8_t zf;  // the four bits of z below the whole ones, which PACKED XYZF2 leaves behind, and 0x80 where there are some (gpu.cpp "Finer depth")
};

struct Context {
    std::uint64_t tex0, clamp, tex1, tex2, xyoffset, miptbp1, miptbp2, scissor, alpha, test, fba, frame, zbuf;
};

struct State {
    std::uint64_t prim, prmode, prmodecont, rgbaq, st, uv, fog, texclut, scanmsk, texa, fogcol, dimx, dthe, colclamp, pabe;
    std::uint64_t bitbltbuf, trxpos, trxreg, trxdir;
    Context ctx[2];
    float q;
    Vertex queue[3];
    int count;
    std::uint32_t clut[512];
};

extern State g_state;
extern std::uint32_t g_setup_generation;
extern std::uint32_t g_register_changes;  // of those, the ones made by a register: the rest are the memory's
std::uint8_t *memory();

void init();
void state(ps2::state::Stream &s);
void reset();
void write(std::uint32_t reg, std::uint64_t value);
void signal(std::uint32_t reg, std::uint64_t value);
void note_transfer(std::uint32_t reg, std::uint64_t value);
void write_packed(std::uint32_t reg, const Reg128 &q);
// `count` PACKED vertices laid out ST, RGBAQ, XYZF2 (three quadwords each), as write_packed would
// take them one register at a time. False (nothing done) when it has to go the general way.
bool write_vertices_st_rgbaq_xyzf2(const std::uint8_t *data, std::uint32_t count);
// Records a worker thread made for the vertex run at `vertices` of the packet about to be drawn
// (vu_units.cpp); null when there are none. The render thread's.
// One strip of several joined ones: its packet's vertices, and which records of the whole are its own.
struct BakedPart {
    const std::uint8_t *vertices = nullptr;
    const std::uint16_t *first = nullptr;
    std::uint32_t from = 0;  // its first record
};
struct BakedRun {
    // Strips the graphics card makes itself (soldier_mesh.hpp): a look of a mesh in a person's pose. Then
    // only runs, count, tried, box (1/16 pixels before XYOFFSET), prim, registers and the hold are used.
    const soldier::Mesh *mesh = nullptr;
    soldier::Pose *pose = nullptr;
    std::uint32_t look = 0;
    const std::uint8_t *vertices = nullptr;
    std::uint32_t count = 0, records = 0, tried = 0, held = 0;
    const std::uint32_t *recs = nullptr;
    const std::uint32_t *verts = nullptr;  // the records' vertices, one for each of the run's `count`
    const std::uint16_t *first = nullptr;
    std::uint64_t xyoffset = 0, scissor = 0;
    std::uint32_t scale = 0, prim = 0;
    int box[4] = {};
    // The run's hold on the memory all this is in, and how to let go of it (`holds` of them at once:
    // the binning thread lets go of a run of strips from one owner together).
    void *owner = nullptr;
    void (*release)(void *owner, std::uint32_t holds) = nullptr;
    // Several strips with the same register writes, one after another, joined by the worker
    // (vu_units.cpp): records, vertices, counts and box are those of all of them, the rest is what the
    // last one leaves behind. A strip of its own has none of these.
    std::uint32_t runs = 1, last_count = 0, vcount = 0;  // strips (a hold each); vertices of the last; at `verts`
    const BakedPart *parts = nullptr;
    // The rest of what the packet does, so that the render thread need not read the packet (which
    // sits in another core's cache): the register writes ahead of the strip, how many GIF tags it
    // has, and what its vertices leave behind (ST, Q, RGBAQ and the vertex queue).
    bool fast = false;
    std::uint32_t reg_count = 0, tags = 0, tail_count = 0;
    std::uint32_t regs[4] = {};
    std::uint64_t values[4] = {};
    std::uint64_t st = 0, rgbaq = 0;
    float q = 0.0f;
    Vertex tail[2] = {};
};
// Draws such a packet from the note alone. False: nothing done, draw the packet the usual way.
// only_ask: just say whether it would.
bool draw_strip(const BakedRun &run, bool only_ask = false);
// Strips the graphics card makes itself (BakedRun::mesh): 0 not in this state (draw them from packets), 1 drawn,
// 2 drawn, and the run's holds have gone with it.
int draw_mesh(const BakedRun &run);
void people_begin(const BakedRun &first);  // around the looks of one mesh in one pose, one after another
void people_end();
void set_baked(const BakedRun *run);
// After drawing the packet: the run's hold was passed on with its records (gpu::draw_baked), so
// the packet's memory may be gone already.
bool baked_hold_taken();
void write_image(const std::uint8_t *data, std::uint32_t qwords);
void read_image(std::uint8_t *data, std::uint32_t qwords);
void render_read_image(std::uint8_t *data, std::uint32_t qwords);
void render_reset();

std::uint64_t read_privileged(std::uint32_t address);
void write_privileged(std::uint32_t address, std::uint64_t value);
void vblank(bool start);
// The EE is entering its vblank-start interrupt handlers (holds CSR.FIELD until then, see gs.cpp).
void vblank_start_delivered();
bool interlaced_odd_field();

std::uint32_t address32(std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y);
std::uint32_t read_pixel(std::uint32_t psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y);
void write_pixel(std::uint32_t psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y, std::uint32_t value);

struct DisplayRegs {
    std::uint64_t pmode, smode2, dispfb[2], display[2];
    std::uint64_t started = 0;  // when the game's frame began (ps2/tween.hpp)
};
DisplayRegs display_regs();

bool display(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
bool display(const DisplayRegs &regs, std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
// Frame for hosts that draw it themselves, with interlaced fields blended like present(); may lag a frame.
bool copy_frame(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
bool copy_frame(const DisplayRegs &regs, std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
bool attach_window(int kind, void *display, std::uint64_t window, void *surface, const char *selector, std::uint32_t width, std::uint32_t height, bool wait_for_refresh);
void resize_window(std::uint32_t width, std::uint32_t height);
void set_wait_for_refresh(bool wait);
void detach_window();
bool present();
bool present(const DisplayRegs &regs);
void start_thread();
void flush_and_wait();
void post_present();
Rendered render_pending(const std::function<void(const DisplayRegs &)> &on_present, double budget_ms);
double gpu_busy_ms();
double drawing_room_ms();
double drawing_handing_ms();
std::uint64_t primitives_drawn();
void stats();

}
