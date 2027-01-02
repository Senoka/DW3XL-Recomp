#pragma once

#include "../gs.hpp"

#include <cstdint>
#include <vector>

namespace ps2::gs::gpu {

enum class Mode { off, mirror, primary };

struct DisplaySource {
    std::uint32_t fbp, fbw, psm, dbx, dby, width, height;
    bool halved;
    std::uint64_t started = 0;  // when the frame that shows it began (ps2/tween.hpp)
};

struct SurfaceTarget {
    enum Kind { X11, Wayland, Canvas, Metal, Win32 } kind;
    void *display;
    std::uint64_t window;
    void *surface;
    const char *selector;
    std::uint32_t width, height;
    bool wait_for_refresh;  // present mode fifo, else mailbox (ps2::WindowTarget)
};

Mode mode();
bool init(Mode m);
void draw(const State &s, const Vertex *v, int count);

// Triangle strips worked out ahead of time on another thread (vu_units.cpp). The records a strip
// of PACKED ST / RGBAQ / XYZF2 vertices gives depend on the GS state only through these values;
// the render thread publishes the ones in force, a worker bakes with them, and the render thread
// takes the records (draw_baked) only if they are still the ones in force when the strip's turn comes.
struct BakeParams {
    std::uint64_t xyoffset = 0, scissor = 0;
    std::uint32_t scale = 0, prim = 0;
    bool operator==(const BakeParams &) const = default;
};
// A strip's records and its vertices (gpu.cpp has the layout).
inline constexpr std::uint32_t kBakeRecordWords = 7;
inline constexpr std::uint32_t kBakeVertexWords = 8;
bool bake_params(const State &s, BakeParams &p);
bool bake_scale_is(std::uint32_t scale);
// What a strip's vertices leave in the GS: ST, Q and RGBAQ of the last one, and the last two as
// vertices (their UV not filled in).
void strip_tail(std::uint32_t prim, const std::uint8_t *vertices, std::uint32_t count, Vertex *tail, std::uint32_t &tail_count, std::uint64_t &st, std::uint64_t &rgbaq, float &q);
void publish_bake_params(const BakeParams &p);
bool published_bake_params(BakeParams &p);
// recs: room for (count - 2) records; verts: room for `count` vertices (all of the strip's, the
// records point into them); first: the strip position of each record's triangle.
// tried: triangles that reached draw(); held: vertices with the no-draw bit. Returns the records made.
// box: the records' bounding box together (min x, min y, max x, max y).
std::uint32_t bake_strip(const BakeParams &p, const std::uint8_t *vertices, std::uint32_t count, std::uint32_t *recs, std::uint32_t *verts, std::uint16_t *first, std::uint32_t &tried, std::uint32_t &held, int *box);
// owner / release: a hold the caller has on the memory `recs` and `verts` are in. True: the records
// are only noted, to be copied in when the batch is binned, and that hold has gone with the note (it
// is let go by whoever copies them); the caller must not touch the memory again without another hold.
bool draw_baked(const State &s, const std::uint32_t *recs, const std::uint16_t *first, std::uint32_t n, const std::uint32_t *verts, std::uint32_t vertex_count, const std::uint8_t *vertices, const int *box, void *owner, void (*release)(void *, std::uint32_t),
                std::uint32_t holds = 1, const BakedPart *parts = nullptr);  // (several strips joined: gs.hpp BakedRun)
// Strips the graphics card makes itself from a mesh and a pose (soldier_mesh.hpp). mesh_on: whether
// workers should hand them over that way; draw_mesh: no: draw it from packets instead; kept: drawn,
// and the hold on the pose's memory has gone with it (as draw_baked).
enum class Drawn { no, yes, kept };
bool mesh_on();
Drawn draw_mesh(const State &s, const BakedRun &run);
void people_begin(const State &s, const BakedRun &first);
void people_end(State &s);
Drawn draw_look(State &s, const BakedRun &run);  // (the same for a look this batch has had before: no: draw_mesh)
// The effects of the second GRAPHICS page on what has been drawn so far (fx.inl); `words`: dw3_effects.cpp's.
void effects(const State &s, const std::uint32_t *words);
void view_begins(const State &s, const std::uint32_t *words);
int dlss_state();  // DLSS: 0 not asked for when the game started, 1 there, -1 not on this PC (dlss.inl)
bool effects_possible();  // on this graphics card
bool shadows_cast();  // people cast their own: the game's round ones are not wanted
void image_begin(const State &s);
void image_data(const std::uint8_t *data, std::size_t bytes);
void local_copy(const State &s);
void load_clut(std::uint64_t tex0, std::uint64_t texclut);
void flush();
void texflush();
void memory_cleared();  // gs.cpp has emptied the console's graphics memory
void wait_idle();
void download(std::uint8_t *memory, std::uint32_t offset = 0, std::uint32_t bytes = kMemorySize);
bool download_async(std::uint8_t *memory, std::uint32_t offset, std::uint32_t bytes, std::uint32_t serial);
bool finish_download(std::uint32_t serial);
void read_state(std::vector<std::uint32_t> &vram, std::uint32_t &scale, std::vector<std::uint32_t> &clut);
void write_state(const std::vector<std::uint32_t> &vram, std::uint32_t scale, const std::vector<std::uint32_t> &clut);
bool display(const DisplaySource &src, std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
bool display_async(const DisplaySource &src, std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
bool attach_surface(const SurfaceTarget &target);
void resize_surface(std::uint32_t width, std::uint32_t height);
void set_wait_for_refresh(bool wait);
// FRAME SKIP: the next picture the game begins is not drawn; left_out(): whether the one in this frame was not.
void leave_out();
void draws_on(std::uint32_t block);
bool left_out(std::uint32_t block);
bool tweens();  // FRAME RATE: the picture under way is kept for several moments (tween.inl)
bool bake_here(const State &s, const std::uint8_t *vertices, std::uint32_t count, BakedRun &run);
bool has_surface();
// Waits (at most two seconds) until the GPU thread has nothing in flight, so no present is running.
void park();
// 640x448 RGBA drawn over the picture (nullptr hides it); copied, safe from any thread.
void set_overlay(const std::uint32_t *rgba, std::uint32_t times = 1);
bool present(const DisplaySource &src);
double busy_ms();       // the card's own time
double room_wait_ms();  // the drawing thread waited for the jobs before
double handing_ms();    // the thread that hands jobs to the driver was at it, without waiting for the screen
void stats();

}
