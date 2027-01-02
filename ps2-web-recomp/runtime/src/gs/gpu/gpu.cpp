#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <unknwn.h>  // (shader_cache.inl)
#undef small
#undef near
#undef far
#undef interface
#undef near
#undef far
#endif
#include "ps2/settings.hpp"
#include "ps2/tween.hpp"
#include "gpu.hpp"
#include "../../soldier_mesh.hpp"
#include "../queue.hpp"
#include "ps2/system.hpp"
#include "ps2/video.hpp"

#include <immintrin.h>
#include <emmintrin.h>
#include <mutex>
#include <webgpu/webgpu.h>
#ifndef __EMSCRIPTEN__
#include <map>
#include <array>
#include <webgpu/wgpu.h>
#endif

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <functional>
#include <condition_variable>
#include <thread>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <filesystem>
#include <fstream>
#include <vector>

extern const char kGsShader[];
extern const char kBlitShader[];
extern const char kHwShader[];
extern const char kNativeShader[];
extern const char kSkinShader[];
extern const char kFxShader[];
extern const char kFsrShader[];
namespace ps2::gs::gpu {
std::wstring upscaler_file(const wchar_t *name);
std::string utf8(const std::wstring &wide);
}
bool g_on_direct3d = false;  // (dlss.inl)

namespace ps2::gs {
void swizzle_tables(std::vector<std::uint32_t> &out);
}

namespace ps2::gs::gpu {

namespace {

enum Pipeline { kUpload, kCopyRead, kCopyWrite, kLoadClut, kDisplay, kRaster, kResolve, kSnapshot, kDecode, kMend, kPipelines, kHwBatch, kHwSkin, kFx, kNatCopy, kCommands };  // kHwBatch: no compute pipeline (x: which of the job's hw)
const char *const kEntryPoints[kPipelines] = {"upload", "copy_read", "copy_write", "load_clut", "display", "raster", "resolve", "snapshot", "decode", "mend"};

constexpr std::uint32_t kParamStride = 256;
constexpr std::uint32_t kClutSlots = 8192;  // 16 MB: a DW3 battle needs 200 to 400 a frame, each palette once (load_clut); a full ring forces a submit
constexpr std::uint32_t kClutEntries = 512;
constexpr std::uint32_t kClutRecordWords = 28;  // a CLUT load: 12 words of parameters and 32 16-bit block writers
// A primitive is a record and its vertices; the vertices are kept apart, in the batch's vertex list,
// so a strip's triangles share theirs. (Each triangle carried its own three in 28 words: in a big
// battle that was 112 bytes a primitive, 86 now, and four cores ran 5% faster; copying the records
// was a third of the binning thread's time.) gs.wgsl reads both.
//   record: 0 setup row (bits 0-15), kind (16-17: triangle, sprite, line, point), the triangle's
//           inclusive edges (18-20), flat colour (21: the last vertex's colour for all of them)
//           1, 2 bounding box (min x | min y << 16, max x | max y << 16)
//           3 a triangle's 1 / area
//           4 first vertex (its index in the batch's vertices; the others follow it)
//           5, 6 per kind: a triangle's z1 - z0 and z2 - z0, a sprite's width and height, a line's
//           steps and z1 - z0, a point's x and y (integers)
//   vertex: x, y (pixels, from the offset), z, RGBA, S or U, T or V, Q (1 for UV), fog
constexpr std::uint32_t kPrimWords = 7;
constexpr std::uint32_t kVertexWords = 8;
constexpr std::uint32_t kPrimFlat = 1u << 21;
constexpr std::uint32_t kSetupWords = 25;
static_assert(kPrimWords == kBakeRecordWords && kVertexWords == kBakeVertexWords);
inline std::uint32_t prim_kind(const std::uint32_t *rec) { return (rec[0] >> 16) & 3u; }
inline std::uint32_t prim_setup(const std::uint32_t *rec) { return rec[0] & 0xFFFFu; }
// Decoded (linear, CLUT-applied) textures for one submit. A 120-person crowd decodes hundreds of
// character textures a frame and there is about one submit a frame: a full buffer sends every later
// texture down the slow path (swizzled atomic VRAM reads + CLUT lookups per texel), so it is big.
constexpr std::uint32_t kDecodedWords = 8u << 20;  // 32 MB: a submit decoded 1.3 MB at scale 2 and 11 MB in a 480-person battle
constexpr std::uint32_t kDecodePrims = 64;

Mode g_mode = Mode::off;
std::uint64_t g_dispatches[kCommands] = {}, g_submits = 0;

WGPUInstance g_instance = nullptr;
WGPUAdapter g_adapter = nullptr;
WGPUSurface g_surface = nullptr;
WGPUTextureFormat g_surface_format = WGPUTextureFormat_Undefined;
WGPUPresentMode g_present_mode = WGPUPresentMode_Fifo;
std::uint32_t g_surface_width = 0, g_surface_height = 0;
std::atomic<bool> g_surface_lost{false};  // set when a swapchain acquire fails; the next present reconfigures
WGPURenderPipeline g_blit = nullptr;
// FSR 1 (blit.wgsl): the upscale pass draws into g_fsr_texture (the picture at the window's size),
// the sharpen pass reads it. The texture follows the picture's size on screen (execute thread).
WGPURenderPipeline g_fsr_easu = nullptr, g_fsr_rcas = nullptr;
WGPUBindGroupLayout g_fsr_layout = nullptr;
WGPUTexture g_fsr_texture = nullptr;
WGPUTextureView g_fsr_view = nullptr;
WGPUBindGroup g_fsr_group = nullptr;
std::uint32_t g_fsr_width = 0, g_fsr_height = 0;
WGPUBindGroup g_blit_group = nullptr;
WGPUBuffer g_blit_params = nullptr;
// Host overlay (settings page): uploaded when it changes, blended by the blit shader.
constexpr std::uint32_t kOverlayPixels = 640 * 448, kOverlayMost = 3;  // (up to three times as fine)
std::uint32_t g_overlay_times = 1;
WGPUBuffer g_overlay = nullptr;
std::mutex g_overlay_mutex;
std::vector<std::uint32_t> g_overlay_pixels;
bool g_overlay_dirty = false, g_overlay_on = false;
std::uint32_t g_field = 0, g_last_width = 0, g_last_height = 0;
bool g_have_previous = false;
std::uint32_t g_scale = 1, g_copy_words = 1u << 20, g_field_words = 1u << 19;

std::uint32_t field_base(std::uint32_t field) { return g_copy_words + (field & 1u) * g_field_words; }

bool g_timestamps = false;
WGPUQuerySet g_queries = nullptr;
WGPUBuffer g_query_resolve = nullptr, g_query_read = nullptr;
std::atomic<bool> g_query_pending{false}, g_query_ready{false};
std::atomic<std::uint64_t> g_measured_ns{0}, g_measured{0}, g_total_passes{0};
std::atomic<std::uint64_t> g_gpu_ns{0};                          // the card's time, every job counted like the last one measured
// How the last two stages of a picture spend their time (settings.cpp held_limit): the drawing thread waiting for
// room among the jobs, the thread that hands them to the driver at it, and of that what it waited for the screen.
std::atomic<std::uint64_t> g_room_ns{0}, g_handing_ns{0}, g_screen_ns{0};
struct TimeInto {
    std::atomic<std::uint64_t> &into;
    std::chrono::steady_clock::time_point from = std::chrono::steady_clock::now();
    ~TimeInto() { into += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - from).count()); }
};
std::atomic<std::uint64_t> g_pass_ns_window{0}, g_pass_window{0};  // [gs-stats]: timestamped compute passes this second
WGPUDevice g_device = nullptr;
WGPUQueue g_queue = nullptr;
WGPUBuffer g_vram = nullptr, g_tables = nullptr, g_params = nullptr, g_data = nullptr, g_clut = nullptr, g_scratch = nullptr, g_readback = nullptr, g_decoded = nullptr;
std::uint32_t g_decoded_used = 0;
std::uint64_t g_decode_full = 0, g_decode_words = 0, g_decode_skipped = 0;  // [gs-stats]
// PS2_DECODE_TEXELS=n: decode a texture only if its primitives x n >= its texel count (0 = always).
// A texture is decoded for a batch when its primitives times this cover its texels. 256 at
// first; measured in a 300-soldier scene at five times the resolution, decoding every texture a
// big batch uses takes 2 to 4% off the raster pass (the decode pass itself is 0.05 ms a frame),
// in-between values gain nothing. PS2_DECODE_TEXELS sets it.
std::uint64_t g_decode_texels_per_prim = 1u << 20;
bool g_rendered[512] = {};
std::uint64_t g_render_marks = 0;   // goes up whenever a page may have become a drawn one
bool g_decode = true;
std::uint64_t g_params_size = 0, g_data_size = 0;
WGPUBindGroupLayout g_layout = nullptr;
WGPUPipelineLayout g_pipeline_layout = nullptr;
WGPUBindGroup g_group = nullptr;
WGPUComputePipeline g_pipelines[kPipelines] = {};
WGPUComputePipeline g_lean[5] = {};  // raster without what a batch has no use for (gs.wgsl LEAN); 0: g_pipelines[kRaster]

#include "shader_cache.inl"

struct Command {
    Pipeline pipeline;
    std::uint32_t x, y;
    std::uint32_t param;
    bool leave = false;   // of a picture that is left out (FRAME SKIP)
    std::uint8_t lean = 0;  // a raster dispatch: which of g_lean
};

struct CommandInfo {
    std::size_t index;
    std::uint32_t values[8];
};
std::vector<CommandInfo> g_command_info;
std::FILE *g_profile_out = nullptr;
std::uint64_t g_profile_from = 0, g_profile_to = 0;
WGPUQuerySet g_profile_queries = nullptr;
WGPUBuffer g_profile_resolve = nullptr, g_profile_read = nullptr;

std::vector<Command> g_commands;
std::vector<std::array<std::uint32_t, kParamStride / 4>> g_param_records;
struct Arena {
    std::unique_ptr<std::uint32_t[]> words;
    std::size_t used = 0, capacity = 0;

    std::uint32_t *grow(std::size_t count) {
        if (used + count > capacity) {
            std::size_t next = std::max<std::size_t>(capacity * 2, 1u << 20);
            while (next < used + count) next *= 2;
            auto bigger = std::make_unique_for_overwrite<std::uint32_t[]>(next);
            if (used) std::memcpy(bigger.get(), words.get(), used * 4);
            words = std::move(bigger);
            capacity = next;
        }
        std::uint32_t *at = words.get() + used;
        used += count;
        return at;
    }
    std::size_t size() const { return used; }
    bool empty() const { return !used; }
    void clear() { used = 0; }
    std::uint32_t *data() { return words.get(); }
    std::uint32_t &operator[](std::size_t i) { return words[i]; }
} g_arena;

// Primitive records, and their vertices, of the batches in the pending submit. A chunk never moves
// or grows, so a batch can be binned and uploaded from it while the GS thread appends the next
// batches behind it.
// 32 MB: room for a full batch's records (0.46M words) or vertices (2.1M words) several times over;
// a submit takes one of each kind at least, and a 480-person battle at scale 6 filled 1.3 MB of
// records and 2.5 MB of vertices a submit.
constexpr std::size_t kChunkWords = 8u << 20;
struct PrimChunk {
    std::unique_ptr<std::uint32_t[]> words{std::make_unique_for_overwrite<std::uint32_t[]>(kChunkWords)};
    std::size_t used = 0;
};
std::vector<PrimChunk *> g_chunks;   // of the submit being built: primitive records
std::vector<PrimChunk *> g_vchunks;  // and their vertices
std::mutex g_pool_mutex;             // free chunks and jobs: taken by the GS thread, returned by the GPU thread
std::vector<PrimChunk *> g_free_chunks;

PrimChunk *take_chunk() {
    {
        std::lock_guard<std::mutex> lock(g_pool_mutex);
        if (!g_free_chunks.empty()) {
            PrimChunk *chunk = g_free_chunks.back();
            g_free_chunks.pop_back();
            return chunk;
        }
    }
    const auto t0 = std::chrono::steady_clock::now();
    auto *chunk = new PrimChunk;
    hitch_note("new 32 MB chunk for primitive records or vertices", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    return chunk;
}

// A baked strip's records (draw_baked) have a place in their batch but are not copied there by the
// GS thread: whoever bins the batch copies them in as it bins them (bin_batch), or the GS thread
// itself in the rare cases where it reads a batch's records (materialize). `release` then lets go
// of the hold on the memory the records come from (let_go).
struct BinJob;
class SpanList;
void tween_match(const BinJob &bin);
bool tween_spans(const BinJob &bin, const std::uint32_t *rec, SpanList &out);
struct LazyRecords {
    std::uint32_t at, count, setup_index;  // records [at, at + count) of the batch; their setup row
    const std::uint32_t *src;
    std::uint32_t vat, vcount;  // vertices [vat, vat + vcount) of the batch (the records' first-vertex indices count from vat)
    const std::uint32_t *vsrc;
    void *owner;
    void (*release)(void *, std::uint32_t);
    std::uint32_t holds;     // strips joined into this one, each with a hold of its own
    bool raw = false;        // a pose (soldier_mesh.hpp) in the place of vertices: words to copy as they are
};
std::mutex g_lazy_mutex;
std::vector<std::vector<LazyRecords> *> g_lazy_free;
std::uint64_t g_record_hash = 0xCBF29CE484222325ull, g_records = 0;  // PS2_RING_HASH (bin_batch)

// One batch to bin into tiles. Its raster dispatch is already queued with a placeholder size and
// offsets (flush_batch_body); upload_job fills them in.
// ---- The upscaler's view (fsr.inl)
//
// From the mark where a battle's view begins (dw3_effects.cpp) to the one where the HUD does, everything is drawn
// into the frame's corner at `samples` a pixel, fewer than the frame has, and `x`, `y` (pixels) aside. Both ways
// of drawing do it where a sample asks what lies there, so the primitives and their boxes stay the game's.
struct ViewMap {
    float samples = 0, x = 0, y = 0;  // 0: no such view now
    bool dlss = false;                // DLSS makes the whole picture of it (dlss.inl), with `ngx` for how far aside
    float ngx[2] = {};
    bool on() const { return samples > 0; }
};
ViewMap g_view_map;
// Each look of a person the card has made this view, to find where it was the frame before (moved_people): what it is
// of, its vertices in g_skinned, and the first bone's place on the screen.
struct SeenLook {
    const void *mesh;
    std::uint32_t look, at, count;
    float place[4];
};
std::vector<SeenLook> g_seen;
std::uint32_t g_view_ways = 8;  // how many different ways aside

// ---- FRAME RATE (tween.inl): what a batch tells the thread that finds its parts again in the picture before
struct TweenPart {
    std::uint64_t key = 0;               // the same for the same thing in two pictures: its texture and kind (a person: mesh and look)
    std::uint32_t vat = 0, vcount = 0;   // its vertices in the batch; a pose: its words
    std::uint32_t offset = 0;            // XYOFFSET, x | y << 16
    const void *owner = nullptr;         // of people: the unit it came in (vu_units.cpp)
    std::int16_t camera = -1;            // which of the picture's cameras saw it, -1: none (texts, gauges)
    bool people = false, pose = false, textured = false, depth = false;  // depth: Q is one over the distance
    std::uint32_t tri = 0, tris = 0;     // (native.inl) its triangles in the batch
    bool hem = false;                    // (native.inl) it may be cut off at the picture's end (tween_hem)
};
struct TweenCamera {
    float m[16] = {};
    std::uint32_t view = 0;
};
struct TweenNotes {
    std::vector<TweenPart> parts;
    std::vector<TweenCamera> cameras;    // that come before them
    int box[4] = {};                     // what is drawn to
};
struct TweenMove {
    std::uint32_t chunk, at, from, head;  // the vertex chunk and the word in it; where it came from; how many, what kind
};
struct TweenMend {
    std::uint32_t command, param;        // of its job
    std::uint32_t view = 0;
    float m[16] = {};                    // the camera
    float samples = 1, x = 0, y = 0, w = 0, h = 0;  // a dot's; the view, with XYOFFSET, in dots
    float offset[2] = {};
};
std::vector<TweenMend> g_tween_mends;     // of the submit being built
struct TweenRecords {
    std::uint32_t chunk, at, vchunk, vat, setup, count;
};
bool g_tween = false;                    // the thread that builds batches: this picture is for several moments
int g_tween_cameras = 0;                 // cameras of this picture so far
bool g_tween_whole = false, g_tween_open = false;  // it was followed from its first command on; there is one under way
std::uint64_t g_tween_picture = 0;       // its number
std::uint32_t g_tween_offset = 0;        // XYOFFSET of what is being drawn
constexpr int kTweenMargin = 64;
float g_tween_shown = 1;                 // which moment is on its way to the screen
bool g_tween_view = false;               // between the marks of a battle's view
std::atomic<int> g_tween_margin{0};      // pixels round the picture in which triangles are kept, for the moments they are in it

struct BinJob {
    TweenNotes *tween = nullptr;                            // (owned)
    std::uint32_t setup = 0;                                // where the batch's setups are in the job's arena
    float samples = 0;                                      // ViewMap's, if one was on
    bool hw = false;                                        // a hardware batch's strips, or some of them: only to copy (copy_hw)
    const std::uint32_t *recs = nullptr;                    // prims x kPrimWords words in a PrimChunk
    std::uint32_t prims = 0, chunk = 0, chunk_offset = 0;  // which chunk of the submit, and where in it
    const std::uint32_t *verts = nullptr;                   // vcount x kVertexWords words in a vertex chunk
    std::uint32_t vcount = 0, vchunk = 0, vchunk_offset = 0;
    std::uint32_t param = 0, command = 0, info = ~0u;       // the dispatch's parameter record, command and profile note
    std::vector<LazyRecords> *lazy = nullptr;               // records to copy in before binning (owned)
};
// ---- Hardware batches
// The soldiers' strips drawn by the graphics card's triangle hardware (hw.wgsl) instead of the tile
// lists: nothing to bin, no records to upload (a triangle is one word: its first vertex), and no
// limit of 65,536 triangles, so a crowd is one or two batches. Only what draw_baked() is given goes
// this way, and only in the few modes hw_look() knows; everything else is as before. The copy of the
// strips' vertices is a job for the binning threads, posted every kHwOwners people while the batch
// goes on, so the units (vu_units.cpp) are free again early.
// PS2_HW=0 (or soldier_drawing=1 in settings.ini): off. It needs a card that can blend with a second colour (dual-source blending).
bool g_hw_on = false;           // the card can (init), and it is wanted
constexpr std::uint32_t kHwOwners = 48;
constexpr std::uint32_t kHwTriangleRoom = 1u << 20, kHwVertexRoom = 1u << 18;  // what a batch opens with at least
enum HwLook : std::uint32_t { kHwNo, kHwPlain, kHwSoftEdge };  // soft edge: pixels that fail the alpha test are drawn without z

// The native way to draw (native.inl, PS2_NATIVE=1): none of the console's graphics memory on the card.
bool g_native = false;
struct NatPut {  // a texture's pixels for a layer of a page
    std::uint32_t page, layer;
    std::size_t from;
};
std::vector<NatPut> g_nat_puts;  // of the job being built
std::vector<std::uint32_t> g_nat_pixels;
std::uint64_t g_nat_strange_serial = 0;
bool g_nat_people = false;       // what is being drawn is people (nat_begin)
bool g_nat_sent_any = false;     // pixels for a picture wait (nat_sent)

struct HwDraw {  // triangles in a row that belong to one person and one look
    std::uint32_t first, count;
    HwLook look;
    const void *owner;
    bool alone;  // big enough to look at closely: not drawn together with others
    bool skinned;  // `first` and `count` are triangles in g_corners (skin.wgsl)
    std::uint32_t state = 0, group = 0, scissor[2] = {};  // (native.inl)
    bool people = false;                                   // (native.inl) what the old way would have given to the triangle hardware: the effects look at these
};
constexpr std::size_t kItemWords = 5;  // (skin.wgsl ITEM_WORDS)
struct HwJob {
    std::uint32_t param = 0, chunk = 0, chunk_offset = 0, vchunk = 0, vchunk_offset = 0, setup_offset = 0;
    std::uint32_t width = 0, height = 0;          // the target, in samples
    std::uint32_t fbp = 0, zbp = 0;               // (native.inl) which
    float samples = 0;                            // (native.inl) under the upscaler: how many a dot
    std::uint32_t x = 0, y = 0, w = 0, h = 0;     // the batch's box in it
    std::uint32_t ztst = 0;
    bool zwrite = false, lean = false;
    std::uint32_t items = 0, skin_param = 0;      // meshes to work out first (skin.wgsl)
    bool leave = false;                           // of a picture that is left out (FRAME SKIP)
    // Batches that follow each other with nothing but uploads, palettes, textures and poses between them stay in the textures:
    // the first takes out of the emulated memory what all of them lie on, and the last puts it back.
    bool joins = false, joined = false;           // the one before; by the next
    std::uint32_t first = 0;                      // of those it joins: its number in the job
    std::uint32_t whole[4] = {}, whole_height = 0;  // the first's: the box of all of them, and the height for it
    std::vector<HwDraw> draws;
};
// FRAME SKIP. The game draws one of its two frames while the other is shown, and its pictures begin and end at no fixed
// moment of a refresh: so what is left out is decided where a picture begins (the first drawing on the other frame).
bool g_leave_next = false, g_left_out[2] = {};
int g_picture = -1;
int frame_of(std::uint32_t block) { return block == 0 ? 0 : block == 0x8C0u ? 1 : -1; }
bool left_out_frame(std::uint32_t block) { return frame_of(block) >= 0 && g_left_out[frame_of(block)]; }
// Soldiers' strips the graphics card makes itself (skin.wgsl) from meshes kept in its memory
// (soldier_mesh.hpp) and a pose a person. They go into hardware batches with the others.
// PS2_HW_SKIN=0 (or soldier_drawing=2): off.
bool g_skin_on = false;
constexpr std::uint32_t kSkinBase = 3u << 28;                 // hw.wgsl SKIN_BASE
constexpr std::uint32_t kMeshWords = 6u << 20;                // 24 MB: a battle's hundred or so blocks are 2 to 4
constexpr std::uint32_t kSkinnedMost = 3u << 20;              // vertices a submit: 96 MB
struct MeshWrite {
    std::uint32_t at, from, words;
};
WGPUBuffer g_mesh = nullptr, g_skinned = nullptr, g_normals = nullptr, g_corners = nullptr, g_places = nullptr;  // (g_corners: three words a triangle; for the effects, fx.inl, g_normals: a word a vertex, g_places: three)
void ensure_skinned(std::uint32_t vertices, bool facing = false);
std::vector<MeshWrite> g_mesh_writes;      // of the submit being built
std::vector<std::uint32_t> g_mesh_data;
std::uint32_t g_mesh_used = 4, g_mesh_epoch = 1, g_skinned_used = 0, g_corners_used = 0;  // (vertices, and triangles in g_corners)
std::uint64_t g_hw_serial = 0;
std::atomic<std::uint64_t> g_mesh_refused{0};  // the frame up to which the workers keep to the old way: a state came that this one does not take
std::vector<HwJob> g_hw_jobs;   // of the submit being built
std::atomic<std::uint64_t> g_hw_calls{0};  // draw calls for them
std::uint64_t g_hw_ends[8] = {};  // PS2_GS_STATS: what ended hardware batches: an upload, a CLUT load, another kind of batch, other state, no room, a texture that is drawn to, the submit
std::uint32_t g_clut_slot = 0, g_clut_loads = 0, g_texflushes = 0;
// For dropping repeated CLUT loads (load_clut): which load last wrote each 16-entry row of the
// CLUT, and how many writes to GS memory (uploads, copies, state loads) there had been then.
struct ClutRow {
    std::uint64_t key = 0, writes = 0;
};
ClutRow g_clut_rows[32];
// A load whose outcome a slot of this submit holds already takes that slot again (load_clut). A crowd
// goes round and round the same few dozen palettes, person by person: that was 47,000 slots a frame
// with 700 people, more than there are, and the submit this forced in the middle of the people left
// those before it without shadows (fx.inl draws the shadows of its own submit's people).
// What a slot holds has a name: of each half of the CLUT the load that wrote all of it, and of single
// rows written since the load that did.
struct ClutHalf {
    std::uint64_t whole = 0, rows = 0, row[16] = {};
};
struct ClutKept {
    std::uint64_t name = 0, serial = ~0ull;
    std::uint32_t slot = 0;
};
ClutHalf g_clut_halves[2];
std::vector<ClutKept> g_clut_kept(4096);
std::uint64_t g_clut_reused = 0;
std::uint32_t g_clut_top = 0, g_clut_floor = 0;  // the slot given out last; the one this submit started from
std::uint64_t g_clut_odd = 0;                    // loads from drawn palettes: each has a name of its own
// (`b` is mixed by itself first. Until 1.17 it was not: a palette's address and a count one step on made the same name as the
// address beside it and the count before, for most of them, and people and letters were given another's palette.)
std::uint64_t clut_mix(std::uint64_t a, std::uint64_t b) {
    b += 0x9E3779B97F4A7C15ull;
    b = (b ^ (b >> 30)) * 0xBF58476D1CE4E5B9ull;
    b = (b ^ (b >> 27)) * 0x94D049BB133111EBull;
    b ^= b >> 31;
    a ^= b + 0x9E3779B97F4A7C15ull + (a << 6) + (a >> 2);
    a = (a ^ (a >> 30)) * 0xBF58476D1CE4E5B9ull;
    a = (a ^ (a >> 27)) * 0x94D049BB133111EBull;
    return a ^ (a >> 31);
}
std::uint64_t g_vram_writes = 1;

struct Image {
    bool active = false;
    std::uint32_t dbp = 0, dbw = 0, dpsm = 0, dsax = 0, dsay = 0, rrw = 0, total = 0, done = 0, bpp = 32, lead_bits = 0, id = 0;
    std::vector<std::uint8_t> pending;
} g_image;
std::uint32_t g_image_ids = 0;

struct Range {
    std::uint64_t lo = ~0ull, hi = 0;
    bool overlaps(std::uint64_t a, std::uint64_t b) const { return lo < b && a < hi; }
    void add(std::uint64_t a, std::uint64_t b) {
        lo = std::min(lo, a);
        hi = std::max(hi, b);
    }
};

// Memory that is written after it was read in the same picture is not what it was when the picture is drawn once more. The
// blocks of 256 bytes read so far, and written.
std::uint64_t g_tween_read[256] = {}, g_tween_written[256] = {};
std::vector<Range> g_tween_spoilt;
std::uint64_t g_tween_spoils = 0;
template <class Each> void tween_blocks(const Range &r, Each &&each) {
    if (r.lo >= r.hi) return;
    for (std::uint64_t i = r.lo >> 8, end = std::min<std::uint64_t>((r.hi + 255) >> 8, 16384); i < end; ++i) each(i >> 6, 1ull << (i & 63));
}
void tween_reads(const Range &r) {
    tween_blocks(r, [](std::uint64_t at, std::uint64_t bit) { if (!(g_tween_written[at] & bit)) g_tween_read[at] |= bit; });
}
void tween_writes(const Range &r) {
    bool spoils = false;
    tween_blocks(r, [&](std::uint64_t at, std::uint64_t bit) { spoils = spoils || (g_tween_read[at] & bit); g_tween_written[at] |= bit; });
    if (spoils) g_tween_spoilt.push_back(r), ++g_tween_spoils;
}

// ---- Finer depth
// The battle's z buffer has 65,536 steps, and far off one is several units wide. The scenery's builders put
// layers closer together than that: a roof's dark inner side behind its thatch, shutters in front of a wall.
// Where two of them came to the same step the one drawn last showed, in stripes that ran along the eaves as
// the camera moved (Chang Ban's huts). The game works out four more bits of every vertex's depth; the GS's
// PACKED XYZF2 leaves them behind. The raster keeps them (gs.wgsl plot()): beside the z buffer, in g_scratch,
// is a word a sample with the depth in sixteenths of a step. It counts only while its whole steps are what
// the z buffer holds, so whatever else writes that (people, clears, uploads) needs to know nothing of it.
// PS2_Z_FINE=0: off, every tie as on the console.
constexpr std::uint32_t kFineW = 640, kFineH = 256;
bool z_fine() {
    static const bool on = [] { const char *e = std::getenv("PS2_Z_FINE"); return !e || e[0] != '0'; }();
    return on;
}
std::uint32_t fine_base() { return g_copy_words + 2 * g_field_words; }

constexpr std::uint32_t kBatchPrims = 65536;  // tile lists hold 16-bit primitive indices
// Vertices a batch has room for: at most three a primitive from draw(), and a baked strip's count
// (held vertices included); a strip that would not fit starts a new batch.
constexpr std::uint32_t kBatchVertices = 4 * kBatchPrims;
struct Batch {
    // The primitive records: count x kPrimWords words at the end of the last chunk of g_chunks,
    // written there by draw() and handed over where they are when the batch is flushed. Their
    // vertices likewise, vcount x kVertexWords words at the end of the last of g_vchunks.
    std::uint32_t *recs = nullptr;
    std::uint32_t count = 0;
    std::uint32_t *verts = nullptr;
    std::uint32_t vcount = 0;
    bool last_verts_here = false;   // the last vertices are written (not a strip still to be copied in): a triangle may share them
    std::vector<LazyRecords> lazy;  // baked strips still to be copied in
    std::uint32_t owners = 0;       // the units (people) they belong to
    std::vector<std::uint32_t> setups;
    std::vector<std::uint32_t> setup_prims;  // primitives drawn with each setups row
    std::uint64_t key = ~0ull;
    int minx = 1 << 30, miny = 1 << 30, maxx = -1, maxy = -1;
    std::uint32_t fbp = 0, fbw = 0, fpsm = 0, zbp = 0, zpsm = 0;
    bool zte = false, zwrite = false;
    std::uint32_t texflushes = 0;
    bool fine = false;  // triangles with finer depth among them
    bool sprites = false, odd = false;  // sprites; lines or points
    int rx0 = 0, ry0 = 0, rx1 = -2, ry1 = -2;
    Range fb_range, z_range;
    // Serial of the setup cache entry the last setups row came from: equal serial, equal row.
    std::uint64_t last_setup_serial = ~0ull;
    // A hardware batch: recs holds a word a triangle, and these.
    bool hw = false;
    std::uint32_t max_prims = kBatchPrims, max_vertices = kBatchVertices, scissor[2] = {}, ztst = 0;
    std::vector<HwDraw> draws;
    bool split = false;  // the next strip starts a draw of its own
    std::uint32_t words = 0;           // the triangle words in recs (count: all triangles, those the graphics card makes with them)
    std::vector<std::uint32_t> items;  // meshes, kItemWords each (skin.wgsl)
    std::uint32_t offset[2] = {};      // XYOFFSET for them
    std::uint64_t serial = 0;
    TweenNotes *tween = nullptr;
} g_batch;

constexpr std::uint32_t kBatchOwners = 96;   // well below what the recorder waits for (200)

inline void put_lazy(std::uint32_t *recs, std::uint32_t *verts, const LazyRecords &l) {
    std::uint32_t *to = recs + static_cast<std::size_t>(l.at) * kPrimWords;
    std::memcpy(to, l.src, static_cast<std::size_t>(l.count) * kPrimWords * 4);
    for (std::uint32_t i = 0; i < l.count; ++i, to += kPrimWords) {
        to[0] |= l.setup_index;  // (a baked record's setup row is 0)
        to[4] += l.vat;
    }
    std::memcpy(verts + static_cast<std::size_t>(l.vat) * kVertexWords, l.vsrc, static_cast<std::size_t>(l.vcount) * kVertexWords * 4);
}

// Lets go of the holds of strips [first, last) once they are copied: one call per run of strips
// from the same owner. A unit's strips come one after another, and each call is an atomic on a line
// the drawing thread writes too: one a strip was 9% of the binning thread's time on four cores.
inline void let_go(const LazyRecords *lazy, std::size_t first, std::size_t last) {
    while (first < last) {
        const LazyRecords &run = lazy[first];
        std::uint32_t holds = 0;
        for (; first < last && lazy[first].owner == run.owner && lazy[first].release == run.release; ++first) holds += lazy[first].holds;
        run.release(run.owner, holds);
    }
}

// The GS thread needs the batch's records itself.
void materialize(Batch &b) {
    for (const LazyRecords &l : b.lazy) put_lazy(b.recs, b.verts, l);
    let_go(b.lazy.data(), 0, b.lazy.size());
    b.lazy.clear();
    b.owners = 0;
}

struct SetupCache {
    std::uint32_t generation = ~0u, clut = ~0u;
    std::uint64_t attr = ~0ull;
    std::uint32_t setup[kSetupWords] = {};
    std::uint32_t flags = 0;
    std::uint64_t key = 0;
    Range tex;
    std::uint64_t serial = 0;  // bumped whenever setup[] is rebuilt
    std::uint64_t look = 0;    // TweenPart::key
    bool people = false;       // HwDraw::people
} g_setup_cache;

struct PreOp {
    bool clut = false;
    std::uint32_t rec[12] = {};
    Range range;
    std::uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0, image = 0;
};

bool uploads_overlap(const PreOp &a, const PreOp &b) {
    if (a.image && a.image == b.image) return false;
    if (!a.range.overlaps(b.range.lo, b.range.hi)) return false;
    if (a.rec[0] != b.rec[0] || a.rec[1] != b.rec[1] || a.rec[2] != b.rec[2]) return true;
    return a.x0 <= b.x1 && b.x0 <= a.x1 && a.y0 <= b.y1 && b.y0 <= a.y1;
}

// The uploads of the submit being built. The game sends one soldier's texture after the other to the same place. At six times
// the resolution each texel is written 36 times over, read once, and the next one goes on top. So a texture is unpacked from what
// was sent (dispatch_decodes), and an upload that another covers before anything has read it in the emulated memory is taken out again.
struct SentUpload {
    PreOp op;
    std::size_t command;     // its step, and where that step's records are
    std::uint32_t records;
    bool read = false, gone = false;
};
std::vector<SentUpload> g_sent;
void sent_read(const Range &r) {
    for (SentUpload &u : g_sent)
        if (u.op.range.overlaps(r.lo, r.hi)) u.read = true;
}
void sent_read_all() {
    for (SentUpload &u : g_sent) u.read = true;
}

// Uploads and CLUT loads run before the pending primitive batch unless they touch memory it reads or writes.
std::vector<PreOp> g_pre;
std::vector<Range> g_batch_reads;

int g_tiles_per_row = 128;
std::vector<std::uint32_t> g_tile_count(128 * 128), g_tile_fill(128 * 128);
// The tiles a batch touches, in order of first touch. Room for every tile is made once and the
// binning loop writes through a pointer (a std::vector push_back cost a call and a reload of the
// vector's end each time).
struct TouchList {
    std::unique_ptr<std::uint32_t[]> data;
    std::size_t count = 0, capacity = 0;
    void reset(std::size_t room) {
        if (capacity < room) {
            data = std::make_unique_for_overwrite<std::uint32_t[]>(room);
            capacity = room;
        }
        count = 0;
    }
    void push_back(std::uint32_t t) { data[count++] = t; }
    std::size_t size() const { return count; }
    std::uint32_t operator[](std::size_t i) const { return data[i]; }
    const std::uint32_t *begin() const { return data.get(); }
    const std::uint32_t *end() const { return data.get() + count; }
} g_touched;

WGPUStringView view(const char *s) { return WGPUStringView{s, WGPU_STRLEN}; }

std::uint32_t bits_per_pixel(std::uint32_t psm) {
    switch (psm) {
    case PSMCT24: case PSMZ24: return 24;
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: return 16;
    case PSMT8: case PSMT8H: return 8;
    case PSMT4: case PSMT4HL: case PSMT4HH: return 4;
    default: return 32;
    }
}

void page_size(std::uint32_t psm, std::uint32_t &pw, std::uint32_t &ph) {
    switch (psm) {
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: pw = 64; ph = 64; break;
    case PSMT8: pw = 128; ph = 64; break;
    case PSMT4: pw = 128; ph = 128; break;
    default: pw = 64; ph = 32; break;
    }
}

Range region(std::uint32_t bp, std::uint32_t bw, std::uint32_t psm, int x0, int y0, int x1, int y1) {
    std::uint32_t pw, ph;
    page_size(psm, pw, ph);
    const std::uint64_t per_row = std::max<std::uint32_t>(1, bw * 64 / pw);
    const auto page = [&](int x, int y) {
        return static_cast<std::uint64_t>(bp) * 256 + (static_cast<std::uint64_t>(std::max(x, 0)) / pw + static_cast<std::uint64_t>(std::max(y, 0)) / ph * per_row) * 8192;
    };
    Range r;
    r.add(std::min(page(x0, y0), static_cast<std::uint64_t>(bp) * 256), page(x1, y1) + 8192);
    return r;
}

std::uint32_t z_max(std::uint32_t psm) {
    switch (psm) {
    case PSMZ24: return 0xFFFFFFu;
    case PSMZ16: case PSMZ16S: return 0xFFFFu;
    default: return 0xFFFFFFFFu;
    }
}

// floor and ceil to int for values that fit one (coordinates), without the library call that
// std::floor / std::ceil are on a plain SSE2 build.
inline int ifloor(float x) {
    const int i = static_cast<int>(x);
    return i - (static_cast<float>(i) > x ? 1 : 0);
}
inline int iceil(float x) {
    const int i = static_cast<int>(x);
    return i + (static_cast<float>(i) < x ? 1 : 0);
}

std::uint32_t f2u(float f) {
    std::uint32_t v;
    std::memcpy(&v, &f, 4);
    return v;
}

std::uint32_t push_params(const std::initializer_list<std::uint32_t> values) {
    std::array<std::uint32_t, kParamStride / 4> record{};
    std::size_t i = 0;
    for (std::uint32_t v : values) record[i++] = v;
    g_param_records.push_back(record);
    return static_cast<std::uint32_t>(g_param_records.size() - 1);
}

void sent_read_all();
void dispatch_linear(Pipeline p, std::uint32_t items, std::uint32_t param) {
    if (p != kUpload && p != kDecode) sent_read_all();  // (copies, a snapshot, what is shown or read back)
    const std::uint32_t groups = (items + 63) / 64;
    if (!groups) return;
    g_commands.push_back({p, std::min(groups, 1024u), (groups + 1023) / 1024, param});
}

void dispatch_decodes(std::uint32_t setups);
constexpr std::uint32_t kCacheWords = 4u << 20;
constexpr std::size_t kCacheMinBytes = 256;

struct CacheEntry {
    std::uint64_t key;
    std::uint32_t offset, words;
    std::size_t bytes;
    std::uint64_t used;
};

WGPUBuffer g_cache = nullptr;
std::vector<std::uint32_t> g_cache_copy;
std::deque<CacheEntry> g_cache_ring;
std::unordered_multimap<std::uint64_t, CacheEntry *> g_cache_index;
std::unordered_map<std::uint64_t, std::uint32_t> g_cache_seen;
std::uint32_t g_cache_head = 0;
// Cache contents written since the last submit; the job built by that submit uploads them
// (g_cache_copy may be overwritten by later inserts before the job runs).
struct CacheWrite {
    std::uint32_t offset, words;
    std::size_t at;  // index into g_cache_data
};
std::vector<CacheWrite> g_cache_writes;
std::vector<std::uint32_t> g_cache_data;
std::uint64_t g_serial = 1;
std::uint64_t g_picture_serial = 1;  // the first submit of the picture under way: with FRAME RATE it is drawn again from there

std::uint64_t content_key(const std::uint8_t *p, std::size_t n) {
    std::uint64_t h = static_cast<std::uint64_t>(n) * 0x9E3779B97F4A7C15ull;
    const auto mix = [&h](std::uint64_t v) {
        h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
        h *= 0xBF58476D1CE4E5B9ull;
    };
    const std::size_t step = std::max<std::size_t>(8, (n / 64) & ~static_cast<std::size_t>(7));
    std::uint64_t v;
    for (std::size_t i = 0; i + 8 <= n; i += step) {
        std::memcpy(&v, p + i, 8);
        mix(v);
    }
    v = 0;
    std::memcpy(&v, p + n - std::min<std::size_t>(n, 8), std::min<std::size_t>(n, 8));
    mix(v);
    return h;
}

bool cache_find(std::uint64_t key, const std::uint8_t *bytes, std::size_t n, std::uint32_t &offset) {
    const auto [first, last] = g_cache_index.equal_range(key);
    for (auto it = first; it != last; ++it) {
        CacheEntry &e = *it->second;
        if (e.bytes != n || std::memcmp(g_cache_copy.data() + e.offset, bytes, n) != 0) continue;
        e.used = g_serial;
        offset = e.offset;
        return true;
    }
    return false;
}

// Room in the ring for a new entry. What this picture has used stays: with FRAME RATE above 60 its uploads are done again for
// every moment, from here. (Until 1.15 only what the submit under way used was kept: once the ring was full, after some battles,
// palettes were written over others of the same picture, and in the pictures in between people wore each other's colours.) An
// entry that must stay is stepped over, and is then one of this lap's.
bool cache_insert(std::uint64_t key, const std::uint8_t *bytes, std::size_t n, std::uint32_t &offset) {
    static const std::uint32_t most = [] { const char *e = std::getenv("PS2_CACHE_WORDS"); return e ? std::min(static_cast<std::uint32_t>(std::atoi(e)), kCacheWords) : kCacheWords; }();  // (test aid: a ring that is soon full)
    const auto words = static_cast<std::uint32_t>((n + 3) / 4 + 1);
    if (words > most / 4) return false;
    const auto index_of = [](const CacheEntry &entry) {
        const auto [first, last] = g_cache_index.equal_range(entry.key);
        auto it = first;
        while (it != last && it->second != &entry) ++it;
        return it == last ? g_cache_index.end() : it;
    };
    const auto evict_front = [&] {
        const CacheEntry &front = g_cache_ring.front();
        if (front.used >= g_picture_serial) return false;
        if (const auto it = index_of(front); it != g_cache_index.end()) g_cache_index.erase(it);
        g_cache_ring.pop_front();
        return true;
    };
    const auto step_over = [&] {
        const auto it = index_of(g_cache_ring.front());
        g_cache_ring.push_back(g_cache_ring.front());
        if (it != g_cache_index.end()) it->second = &g_cache_ring.back();
        g_cache_ring.pop_front();
    };
    // The entries in front are those of the lap before that lie at or past the head, in the order they lie there.
    for (std::size_t left = g_cache_ring.size() + 1;;) {
        if (g_cache_head + words > most) {
            while (!g_cache_ring.empty() && g_cache_ring.front().offset >= g_cache_head) {
                if (!left--) return false;
                if (!evict_front()) step_over();
            }
            g_cache_head = 0;
        }
        bool room = true;
        while (room && !g_cache_ring.empty() && g_cache_ring.front().offset >= g_cache_head && g_cache_ring.front().offset < g_cache_head + words) {
            if (!left--) return false;  // (all of it is in use: this one goes with the submit's own data)
            if (evict_front()) continue;
            g_cache_head = g_cache_ring.front().offset + g_cache_ring.front().words;
            step_over();
            room = false;
        }
        if (room) break;
    }
    offset = g_cache_head;
    std::uint32_t *to = g_cache_copy.data() + offset;
    to[words - 1] = 0;
    to[words - 2] = 0;
    std::memcpy(to, bytes, n);
    if (!g_cache_writes.empty() && g_cache_writes.back().offset + g_cache_writes.back().words == offset) g_cache_writes.back().words += words;
    else g_cache_writes.push_back({offset, words, g_cache_data.size()});
    g_cache_data.insert(g_cache_data.end(), to, to + words);
    g_cache_ring.push_back({key, offset, words, n, g_serial});
    g_cache_index.emplace(key, &g_cache_ring.back());
    g_cache_head += words;
    return true;
}

std::uint32_t arena_append(const void *bytes, std::size_t size) {
    const std::uint32_t offset = static_cast<std::uint32_t>(g_arena.size());
    const std::size_t words = (size + 3) / 4 + 1;
    std::uint32_t *to = g_arena.grow(words);
    to[words - 2] = 0;
    to[words - 1] = 0;
    std::memcpy(to, bytes, size);
    return offset;
}

float u2f(std::uint32_t u) {
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}

struct Span {
    std::int16_t ty, tx0, tx1;
};
// Spans, appended a primitive at a time: room is made for a primitive's rows at once and filled
// through a pointer (a std::vector push_back a span, a call each, was 8% of the binning thread's
// time on four cores, and resize, which zeroes what it adds, no better).
class SpanList {
public:
    void clear() { size_ = 0; }
    std::size_t size() const { return size_; }
    const Span &operator[](std::size_t i) const { return data_[i]; }
    Span *room(std::size_t n) {
        if (size_ + n > capacity_) grow(size_ + n);
        return data_.get() + size_;
    }
    void commit(const Span *end) { size_ = static_cast<std::size_t>(end - data_.get()); }

private:
    void grow(std::size_t need) {
        const std::size_t capacity = std::max<std::size_t>(need, std::max<std::size_t>(capacity_ * 2, 1u << 16));
        auto data = std::make_unique_for_overwrite<Span[]>(capacity);
        if (size_) std::memcpy(data.get(), data_.get(), size_ * sizeof(Span));
        data_ = std::move(data);
        capacity_ = capacity;
    }
    std::unique_ptr<Span[]> data_;
    std::size_t size_ = 0, capacity_ = 0;
};
SpanList g_spans;
std::vector<std::uint32_t> g_span_start;

void add_spans(const std::uint32_t *rec, const std::uint32_t *verts, std::uint32_t lo, std::uint32_t hi, SpanList &out, float samples) {
    const int sc = static_cast<int>(g_scale);
    int tx0 = static_cast<int>(lo & 0xFFFFu) * sc / 16, ty0 = static_cast<int>(lo >> 16) * sc / 16;
    int tx1 = (static_cast<int>(hi & 0xFFFFu) * sc + sc - 1) / 16, ty1 = (static_cast<int>(hi >> 16) * sc + sc - 1) / 16;
    if (samples > 0) {  // (a sample more on each side, for what is drawn aside)
        const auto first = [&](std::uint32_t v) { return std::max(0, static_cast<int>(static_cast<float>(v) * samples) - 1) / 16; };
        const auto last = [&](std::uint32_t v) { return (static_cast<int>(static_cast<float>(v + 1) * samples) + 1) / 16; };
        tx0 = first(lo & 0xFFFFu), ty0 = first(lo >> 16), tx1 = last(hi & 0xFFFFu), ty1 = last(hi >> 16);
    }
    if ((lo & 0xFFFFu) > (hi & 0xFFFFu)) return;  // (beside the picture: tween.inl)
    Span *to = out.room(static_cast<std::size_t>(ty1 - ty0 + 1));  // at most a span a row
    const auto done = [&] { out.commit(to); };
    const auto whole = [&] {
        for (int ty = ty0; ty <= ty1; ++ty) *to++ = {static_cast<std::int16_t>(ty), static_cast<std::int16_t>(tx0), static_cast<std::int16_t>(tx1)};
        done();
    };
    if (prim_kind(rec) != 0 || tx1 - tx0 < 2) {
        whole();
        return;
    }
    const std::uint32_t *v = verts + static_cast<std::size_t>(rec[4]) * kVertexWords;
    const double x[3] = {u2f(v[0]), u2f(v[kVertexWords]), u2f(v[2 * kVertexWords])}, y[3] = {u2f(v[1]), u2f(v[kVertexWords + 1]), u2f(v[2 * kVertexWords + 1])};
    const double inv = u2f(rec[3]);
    static const int kEdges[3][2] = {{1, 2}, {2, 0}, {0, 1}};
    double m[3], q[3];
    int kind[3];
    for (int e = 0; e < 3; ++e) {
        const int a = kEdges[e][0], b = kEdges[e][1];
        const double ca = (y[a] - y[b]) * inv, cb = (x[b] - x[a]) * inv, cc = (x[a] * y[b] - x[b] * y[a]) * inv;
        if (!std::isfinite(ca) || !std::isfinite(cb) || !std::isfinite(cc)) {
            whole();
            return;
        }
        kind[e] = ca > 0.0 ? 1 : ca < 0.0 ? -1 : 0;
        m[e] = kind[e] ? -cb / ca : cb;
        q[e] = kind[e] ? -cc / ca : cc;
    }
    const double span = 16.0 / (samples > 0 ? static_cast<double>(samples) : static_cast<double>(sc));
    for (int ty = ty0; ty <= ty1; ++ty) {
        const double y0 = ty * span - 1.0, y1 = (ty + 1) * span + 1.0;
        double left = -1e30, right = 1e30;
        bool empty = false;
        for (int e = 0; e < 3; ++e) {
            const double a0 = m[e] * y0, a1 = m[e] * y1;
            if (kind[e] == 0) empty = empty || std::max(a0, a1) + q[e] < 0.0;
            else if (kind[e] > 0) left = std::max(left, std::min(a0, a1) + q[e]);
            else right = std::min(right, std::max(a0, a1) + q[e]);
        }
        left -= 1.0;
        right += 1.0;
        if (empty || left > right) continue;
        const int rx0 = std::max(tx0, static_cast<int>(std::floor(std::max(left, -1.0) / span)));
        const int rx1 = std::min(tx1, static_cast<int>(std::floor(std::min(right, 4096.0) / span)));
        if (rx0 <= rx1) *to++ = {static_cast<std::int16_t>(ty), static_cast<std::int16_t>(rx0), static_cast<std::int16_t>(rx1)};
    }
    done();
}

// A sprite's position and size (x0, y0, width, height) and its two vertices' S, T, Q (U, V, 1).
void sprite_values(const std::uint32_t *rec, const std::uint32_t *verts, float f[4], float uv[6]) {
    const std::uint32_t *v = verts + static_cast<std::size_t>(rec[4]) * kVertexWords;
    f[0] = u2f(v[0]);
    f[1] = u2f(v[1]);
    f[2] = u2f(rec[5]);
    f[3] = u2f(rec[6]);
    for (int i = 0; i < 3; ++i) {
        uv[i] = u2f(v[4 + i]);
        uv[3 + i] = u2f(v[kVertexWords + 4 + i]);
    }
}

bool reads_own_word(const std::uint32_t *rec, const std::uint32_t *verts, const std::uint32_t *setup) {
    const std::uint32_t fpsm = setup[3], tpsm = setup[14];
    if (prim_kind(rec) != 1 || (setup[0] & (16u | 16384u)) != 16u || setup[12] != setup[1] || setup[13] != setup[2]) return false;
    float f[4], uv[6];
    sprite_values(rec, verts, f, uv);
    const float du = (uv[3] - uv[0]) / 16.0f, dv = (uv[4] - uv[1]) / 16.0f;
    if (f[2] == 0.0f || f[3] == 0.0f || std::fabs(du - f[2]) > 0.0005f * std::fabs(f[2]) || std::fabs(dv - f[3]) > 0.0005f * std::fabs(f[3])) return false;
    const int x0 = static_cast<int>(rec[1] & 0xFFFFu), y0 = static_cast<int>(rec[1] >> 16), x1 = static_cast<int>(rec[2] & 0xFFFFu), y1 = static_cast<int>(rec[2] >> 16);
    const auto texel = [](float a, float b, float origin, float span, int p) {
        return static_cast<int>(std::floor((a + (b - a) * ((static_cast<float>(p) - origin) / span)) / 16.0f));
    };
    for (const int y : {y0, y1})
        if (texel(uv[1], uv[4], f[1], f[3], y) != y) return false;
    const int ox = texel(uv[0], uv[3], f[0], f[2], x0) - x0;
    if (texel(uv[0], uv[3], f[0], f[2], x1) - x1 != ox) return false;
    const auto wide = [](std::uint32_t psm) { return psm == PSMCT32 || psm == PSMCT24 || psm == PSMT8H || psm == PSMT4HL || psm == PSMT4HH; };
    // A 16-bit sprite reading the other half of its word (x ^ 8, a channel shuffle) reads the copy like any other: nothing
    // makes the pixel holding that half read before this one writes, and PCSX2 too reads a draw's texture as it was before it.
    return ox == 0 && (tpsm == fpsm || (wide(fpsm) && wide(tpsm)));
}

bool read_rect(const std::uint32_t *rec, const std::uint32_t *verts, const std::uint32_t *setup, int &u0, int &v0, int &u1, int &v1) {
    const int tw = std::max(1 << (setup[15] & 0xFFu), static_cast<int>(setup[18] >> 16) + 1), th = std::max(1 << (setup[15] >> 8), static_cast<int>(setup[19] >> 16) + 1);
    u0 = v0 = 0;
    u1 = tw - 1;
    v1 = th - 1;
    if (prim_kind(rec) != 1 || !(setup[0] & 16u)) return false;
    float f[4], uv[6];
    sprite_values(rec, verts, f, uv);
    int a0 = static_cast<int>(std::floor(std::min(uv[0], uv[3]) / 16.0f)) - 1, a1 = static_cast<int>(std::ceil(std::max(uv[0], uv[3]) / 16.0f)) + 1;
    int b0 = static_cast<int>(std::floor(std::min(uv[1], uv[4]) / 16.0f)) - 1, b1 = static_cast<int>(std::ceil(std::max(uv[1], uv[4]) / 16.0f)) + 1;
    const auto clamped = [](std::uint32_t mode, int &lo, int &hi, int size) {
        if (lo >= 0 && hi < size) return true;
        if (mode != 1 || lo + 1 < 0 || hi - 1 >= size) return false;
        lo = std::max(lo, 0);
        hi = std::min(hi, size - 1);
        return true;
    };
    if (!clamped((setup[7] >> 24) & 3u, a0, a1, tw) || !clamped((setup[7] >> 26) & 3u, b0, b1, th)) return false;
    u0 = a0;
    v0 = b0;
    u1 = a1;
    v1 = b1;
    return true;
}

Range pages(std::uint32_t bp, std::uint32_t bw, std::uint32_t psm, int x0, int y0, int x1, int y1) {
    std::uint32_t pw, ph;
    page_size(psm, pw, ph);
    const std::uint64_t per_row = std::max<std::uint32_t>(1, bw * 64 / pw);
    const auto page = [&](int x, int y) {
        return static_cast<std::uint64_t>(bp) * 256 + (static_cast<std::uint64_t>(std::max(x, 0)) / pw + static_cast<std::uint64_t>(std::max(y, 0)) / ph * per_row) * 8192;
    };
    Range r;
    r.add(page(x0, y0), page(x1, y1) + 8192);
    return r;
}

void mark_rendered(const Range &r) {
    ++g_render_marks;
    for (std::uint64_t at = r.lo; at < r.hi; at += 8192) g_rendered[(at >> 13) & 511u] = true;
}

bool rendered(const Range &r) {
    for (std::uint64_t at = r.lo; at < r.hi; at += 8192)
        if (g_rendered[(at >> 13) & 511u]) return true;
    return false;
}

struct Decode {
    std::uint32_t setup, offset, words;
    bool raw = false;  // CLUT indices, shared by every setup that samples the texture with any palette
};
std::vector<Decode> g_decodes;

void plan_decodes(std::uint32_t prims) {
    Batch &b = g_batch;
    g_decodes.clear();
    if (!g_decode) return;
    const std::uint32_t setups = static_cast<std::uint32_t>(b.setups.size() / kSetupWords);
    // How much of the picture is drawn with each setup, in samples. A menu is a few dozen large pictures: few primitives, but
    // every sample of them reads up to sixteen texels (SMOOTH TEXT), and out of the emulated memory that took 9 ms at 3840 x 1344.
    static const bool by_area = [] { const char *e = std::getenv("PS2_DECODE_AREA"); return !e || e[0] != '0'; }();   // (=0: by the number of primitives alone, to compare)
    static std::vector<std::uint64_t> area;
    area.assign(setups, 0);
    const bool counted = by_area && !b.hw && b.lazy.empty() && prims <= 1024;
    if (!counted && prims <= kDecodePrims) return;
    if (counted) {
        const std::uint64_t samples = static_cast<std::uint64_t>(g_scale) * g_scale;
        for (std::uint32_t i = 0; i < prims; ++i) {
            const std::uint32_t *r = b.recs + static_cast<std::size_t>(i) * kPrimWords, lo = r[1], hi = r[2], k = prim_setup(r);
            if ((hi & 0xFFFFu) >= (lo & 0xFFFFu) && (hi >> 16) >= (lo >> 16) && k < setups) area[k] += samples * ((hi & 0xFFFFu) - (lo & 0xFFFFu) + 1) * ((hi >> 16) - (lo >> 16) + 1);
        }
    }
    static const int kKey[] = {12, 13, 14, 15, 16, 17, 20, 22};
    // Paletted textures decode to CLUT indices keyed by the texture alone, so a crowd that reloads its
    // CLUT per body part (a new setup each time) shares one decode per texture; the palette lookup
    // stays in the sampler. Primitives are counted per texture for the decode threshold.
    static const bool raw_decodes = !std::getenv("PS2_RAW_DECODE") || std::atoi(std::getenv("PS2_RAW_DECODE")) != 0;
    const auto indexed = [](std::uint32_t psm) { return psm == 0x13u || psm == 0x1Bu || psm == 0x14u || psm == 0x24u || psm == 0x2Cu; };
    const auto raw_key = [](const std::uint32_t *w) {
        return static_cast<std::uint64_t>(w[12]) | (static_cast<std::uint64_t>(w[13]) << 14) | (static_cast<std::uint64_t>(w[14]) << 20) | (static_cast<std::uint64_t>(w[15]) << 32);
    };
    static std::unordered_map<std::uint64_t, std::uint32_t> raw_prims;
    static std::unordered_map<std::uint64_t, std::uint64_t> raw_area;
    raw_prims.clear(), raw_area.clear();
    if (raw_decodes)
        for (std::uint32_t i = 0; i < setups; ++i) {
            const std::uint32_t *w = b.setups.data() + i * kSetupWords;
            if ((w[0] & 2u) && indexed(w[14])) raw_prims[raw_key(w)] += b.setup_prims[i], raw_area[raw_key(w)] += area[i];
        }
    for (std::uint32_t i = 0; i < setups; ++i) {
        std::uint32_t *w = b.setups.data() + i * kSetupWords;
        if (!(w[0] & 2u)) continue;
        const bool raw = raw_decodes && indexed(w[14]);
        if (raw) {
            const std::uint32_t rtw = w[15] & 0xFFu, rth = w[15] >> 8, rmu = (w[7] >> 24) & 3u, rmv = (w[7] >> 26) & 3u;
            const auto fits = [](std::uint32_t mode, std::uint32_t region, std::uint32_t size) { return mode < 2 || ((region & 0x3FFu) < (1u << size) && (region >> 16) < (1u << size)); };
            if (!fits(rmu, w[18], rtw) || !fits(rmv, w[19], rth)) continue;
            bool found = false;
            for (const Decode &d : g_decodes) {
                if (!d.raw) continue;
                const std::uint32_t *o = b.setups.data() + d.setup * kSetupWords;
                if (raw_key(o) == raw_key(w)) {
                    w[24] = d.offset | 0x80000000u;
                    found = true;
                    break;
                }
            }
            if (found) continue;
        }
        bool shared = false;
        for (const Decode &d : g_decodes) {
            if (raw || d.raw) continue;
            const std::uint32_t *o = b.setups.data() + d.setup * kSetupWords;
            bool same = (o[0] & 32768u) == (w[0] & 32768u);
            for (int k : kKey) same = same && o[k] == w[k];
            if (same) {
                w[24] = d.offset;
                shared = true;
                break;
            }
        }
        if (shared) continue;
        const std::uint32_t tw = w[15] & 0xFFu, th = w[15] >> 8;
        const std::uint32_t mu = (w[7] >> 24) & 3u, mv = (w[7] >> 26) & 3u;
        const auto inside = [](std::uint32_t mode, std::uint32_t region, std::uint32_t size) { return mode < 2 || ((region & 0x3FFu) < (1u << size) && (region >> 16) < (1u << size)); };
        if (!inside(mu, w[18], tw) || !inside(mv, w[19], th)) continue;
        const std::uint32_t words = 1u << (tw + th);
        // Decoding converts the whole texture: worth it only when enough primitives sample it. A crowd
        // reloads its CLUTs per body part (each reload is a new setup), so most setups draw a handful
        // of primitives from a large texture page; those read it directly instead.
        const std::uint64_t uses = raw ? raw_prims[raw_key(w)] : b.setup_prims[i];
        const std::uint64_t covers = raw ? raw_area[raw_key(w)] : area[i];
        if (uses * g_decode_texels_per_prim < words && covers * 4 < words) {
            ++g_decode_skipped;
            continue;
        }
        // CLUT indices are a byte at most and go four to a word (gs.wgsl decode and fetch): a quarter
        // of the memory, which keeps a crowd's textures in a small GPU's cache.
        const std::uint32_t room = raw ? (words + 3) / 4 : words;
        if (g_decoded_used + room > kDecodedWords) {
            ++g_decode_full;
            continue;
        }
        if (g_scale > 1 && rendered(pages(w[12], w[13], w[14], 0, 0, (1 << tw) - 1, (1 << th) - 1))) continue;
        w[24] = g_decoded_used | (raw ? 0x80000000u : 0u);
        g_decodes.push_back({i, g_decoded_used, words, raw});
        g_decoded_used += room;
        g_decode_words += room;
    }
}

std::uint32_t snapshot_batch(std::uint32_t prims, std::uint32_t &lo, std::uint32_t &hi, std::uint32_t &stride, std::uint32_t &run) {
    Batch &b = g_batch;
    lo = hi = stride = run = 0;
    if (g_batch_reads.empty()) return 0;
    const Range fb = pages(b.fbp, b.fbw, b.fpsm, b.minx, b.miny, b.maxx, b.maxy);
    const Range z = pages(b.zbp, b.fbw, b.zpsm, b.minx, b.miny, b.maxx, b.maxy);
    const auto written = [&](const Range &t) { return t.overlaps(fb.lo, fb.hi) || (b.zwrite && t.overlaps(z.lo, z.hi)); };
    bool any = false;
    for (const Range &t : g_batch_reads) any = any || written(t);
    if (!any) return 0;
    std::uint32_t pw, ph;
    page_size(b.fpsm, pw, ph);
    const int per_row = static_cast<int>(std::max<std::uint32_t>(1, b.fbw * 64 / pw));
    const int fx0 = std::max(b.minx, 0) / static_cast<int>(pw), fy0 = std::max(b.miny, 0) / static_cast<int>(ph);
    const int fx1 = b.maxx / static_cast<int>(pw), fy1 = b.maxy / static_cast<int>(ph);
    int px0 = 1 << 30, py0 = 1 << 30, px1 = -1, py1 = -1;
    bool rect = fx1 < per_row;
    Range shared;
    for (std::uint32_t i = 0; i < prims; ++i) {
        const std::uint32_t *rec = b.recs + static_cast<std::size_t>(i) * kPrimWords;
        const std::uint32_t *setup = b.setups.data() + prim_setup(rec) * kSetupWords;
        if (!(setup[0] & 2u) || reads_own_word(rec, b.verts, setup)) continue;
        int u0, v0, u1, v1;
        read_rect(rec, b.verts, setup, u0, v0, u1, v1);
        const Range t = region(setup[12], setup[13], setup[14], u0, v0, u1, v1);
        if (b.zwrite && t.overlaps(z.lo, z.hi)) {
            shared.add(std::max(t.lo, z.lo), std::min(t.hi, z.hi));
            rect = false;
        }
        if (!t.overlaps(fb.lo, fb.hi)) continue;
        shared.add(std::max(t.lo, fb.lo), std::min(t.hi, fb.hi));
        std::uint32_t tpw, tph;
        page_size(setup[14], tpw, tph);
        if (setup[12] != b.fbp || setup[13] != b.fbw || tpw != pw || tph != ph || u1 / static_cast<int>(pw) >= per_row) {
            rect = false;
            continue;
        }
        const int x0 = std::max(u0 / static_cast<int>(pw), fx0), y0 = std::max(v0 / static_cast<int>(ph), fy0);
        const int x1 = std::min(u1 / static_cast<int>(pw), fx1), y1 = std::min(v1 / static_cast<int>(ph), fy1);
        if (x0 > x1 || y0 > y1) continue;
        px0 = std::min(px0, x0);
        py0 = std::min(py0, y0);
        px1 = std::max(px1, x1);
        py1 = std::max(py1, y1);
    }
    if (shared.lo >= shared.hi) return 0;
    if (rect && px1 >= 0) {
        const std::uint64_t base = static_cast<std::uint64_t>(b.fbp) * 256 + (static_cast<std::uint64_t>(px0) + static_cast<std::uint64_t>(py0) * per_row) * 8192;
        if (base + static_cast<std::uint64_t>(py1 - py0 + 1) * per_row * 8192 <= kMemorySize) {
            lo = static_cast<std::uint32_t>(base / 4);
            run = static_cast<std::uint32_t>(px1 - px0 + 1) * 2048u;
            stride = static_cast<std::uint32_t>(per_row) * 2048u;
            const std::uint32_t rows = static_cast<std::uint32_t>(py1 - py0 + 1);
            hi = lo + (rows - 1) * stride + run;
            const std::uint32_t words = rows * run * g_scale * g_scale;
            dispatch_linear(kSnapshot, words, push_params({lo, words, stride, run}));
            return words;
        }
    }
    lo = static_cast<std::uint32_t>(std::min<std::uint64_t>(shared.lo, kMemorySize) / 4);
    hi = static_cast<std::uint32_t>(std::min<std::uint64_t>(shared.hi, kMemorySize) / 4);
    if (hi <= lo) return 0;
    stride = run = hi - lo;
    const std::uint32_t words = (hi - lo) * g_scale * g_scale;
    dispatch_linear(kSnapshot, words, push_params({lo, words, stride, run}));
    return words;
}

// PS2_GPU_PROFILE: notes the raster dispatch about to be queued. Returns the note's index (~0 when
// profiling is off); its tile and list-entry counts are filled in after binning.
std::uint32_t note_raster(std::uint32_t prims, std::uint32_t snapshot) {
    if (!g_profile_out) return ~0u;
    const Batch &b = g_batch;
    const std::uint32_t *first = b.setups.data();
    std::uint32_t textured = 0;
    for (std::uint32_t i = 0; i < prims; ++i) textured += (b.setups[prim_setup(b.recs + static_cast<std::size_t>(i) * kPrimWords) * kSetupWords] & 2u) ? 1u : 0u;
    if (std::getenv("PS2_RASTER_MIX")) {   // (with PS2_GPU_PROFILE: what kinds of surfaces each batch is made of, and how large)
        std::map<std::array<std::uint32_t, 8>, std::pair<int, double>> mix;
        for (std::uint32_t i = 0; i < prims; ++i) {
            const std::uint32_t *r = b.recs + static_cast<std::size_t>(i) * kPrimWords, *s = b.setups.data() + prim_setup(r) * kSetupWords;
            auto &m = mix[{s[0], s[7], s[8], s[4], s[1], s[5], prim_kind(r), s[14]}];
            ++m.first, m.second += double((r[2] & 0xFFFF) - (r[1] & 0xFFFF) + 1) * ((r[2] >> 16) - (r[1] >> 16) + 1);
        }
        std::fprintf(stderr, "[mix] batch of %u\n", prims);
        for (const auto &[k, m] : mix) std::fprintf(stderr, "[mix] flags %05X modes %08X aref %u fbmsk %X fb %X z %X kind %u tpsm %X: %d, boxes %.0f\n", k[0], k[1], k[2], k[3], k[4], k[5], k[6], k[7], m.first, m.second);
    }
    g_command_info.push_back({g_commands.size(), {prims, 0, 0, snapshot, prim_kind(b.recs), first[3] | (first[14] << 8) | (first[6] << 16), first[0], textured}});
    return static_cast<std::uint32_t>(g_command_info.size() - 1);
}

// Worker threads for binning big batches into tiles (flush_batch_body). The render thread runs
// part 0 itself; the others wake on a generation counter. PS2_GS_WORKERS=n sets the count
// (1 = the original single-threaded path); default min(8, cores / 4).
// PS2_GS_STATS: time the GS thread spends in each kind of wait, printed with [gs-stats].
// kWaitSubmit, kWaitAcquire, kWaitPresent and kWaitBinWork run on the GPU thread when it is on;
// kWaitQueue is the GS thread waiting for room in its queue, kWaitDrain for it to empty.
enum WaitSite { kWaitGpu, kWaitDownload, kWaitBinJoin, kWaitSubmit, kWaitAcquire, kWaitPresent, kWaitQueue, kWaitDrain, kWaitBinWork, kWaitSites };
std::atomic<std::uint64_t> g_wait_ns[kWaitSites] = {};
// PS2_GS_STATS: wall time from each present submit to the GPU finishing it (true GPU frame latency).
struct GpuDone {
    std::chrono::steady_clock::time_point submitted;
};
std::atomic<std::uint64_t> g_gpu_done_ns{0};
// [gs-stats]: prim-tile pairs, tiles, and the sum over batches of the longest tile list (the raster
// dispatch for a batch takes at least as long as its longest list: one workgroup walks it).
std::uint64_t g_pixel_cached = 0, g_pixel_uncached = 0;  // [gs-stats] raster batches with / without the pixel cache
std::atomic<std::uint64_t> g_tile_pairs{0}, g_tiles_used{0}, g_longest_sum{0}, g_longest{0};
std::atomic<std::uint64_t> g_gpu_done{0};
// Who called submit (return address minus the address of draw, see ps2run.map) and how many bytes it uploaded.
std::unordered_map<std::uintptr_t, std::uint32_t> g_submit_callers;
std::atomic<std::uint64_t> g_submit_bytes{0};
void note_submit(std::uintptr_t ret) { ++g_submit_callers[ret - reinterpret_cast<std::uintptr_t>(&ps2::gs::gpu::draw)]; }
std::atomic<std::uint64_t> g_wait_calls[kWaitSites] = {};
bool gs_stats_on() {
    static const bool on = std::getenv("PS2_GS_STATS") != nullptr;
    return on;
}
struct WaitTimer {
    WaitSite site;
    std::chrono::steady_clock::time_point t0;
    bool on;
    explicit WaitTimer(WaitSite s) : site(s), on(gs_stats_on()) {
        if (on) t0 = std::chrono::steady_clock::now();
    }
    ~WaitTimer() {
        if (!on) return;
        g_wait_ns[site] += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        ++g_wait_calls[site];
    }
};

class BinPool {
public:
    // env: the variable that sets the number of threads; otherwise a quarter of the logical
    // processors, at most `most`.
    BinPool(const char *env, int most, const char *what) : env_(env), most_(most), what_(what) {}
    int size() {
        start();
        return count_;
    }
    // Runs job(part) for part 0..size()-1 and returns when all are done.
    void run(const std::function<void(int)> &job) {
        start();
        if (count_ == 1) {
            job(0);
            return;
        }
        job_.store(&job);
        pending_.store(static_cast<std::uint32_t>(count_ - 1));
        generation_.fetch_add(1);
        if (sleepers_.load()) queue::notify(generation_);
        const auto t0 = std::chrono::steady_clock::now();
        job(0);
        if (gs_stats_on()) part_ns_[0] = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        {
            // The helpers are about as far as this thread: watch for them a moment, then sleep.
            WaitTimer timer(kWaitBinJoin);
            watch([&] { return pending_.load(std::memory_order_acquire) == 0; });
            for (std::uint32_t left; (left = pending_.load()) != 0;) {
                joiner_sleeps_.store(1);
                if (pending_.load() == left) queue::wait_briefly(pending_, left, 1);
                joiner_sleeps_.store(0);
            }
        }
        if (gs_stats_on()) {  // how even the parts were, and how long the others took to start
            std::uint64_t sum = 0, most = 0, late = 0;
            const std::uint64_t began = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(t0.time_since_epoch()).count());
            for (int i = 0; i < count_; ++i) sum += part_ns_[i], most = std::max(most, part_ns_[i]);
            for (int i = 1; i < count_; ++i) late = std::max(late, part_start_[i] > began ? part_start_[i] - began : 0);
            stat_sum_ += sum, stat_most_ += most, stat_late_ += late, ++stat_runs_;
            ++stat_hist_[late < 20000 ? 0 : late < 100000 ? 1 : late < 300000 ? 2 : late < 1000000 ? 3 : late < 3000000 ? 4 : 5];
            if (stat_runs_ % 2000 == 0) {
                std::fprintf(stderr, "[bin-pool] last start after the call: under 20 us %llu, 100 us %llu, 300 us %llu, 1 ms %llu, 3 ms %llu, more %llu;", stat_hist_[0], stat_hist_[1], stat_hist_[2], stat_hist_[3], stat_hist_[4], stat_hist_[5]);
                for (auto &h : stat_hist_) h = 0;
            }
            if (stat_runs_ % 2000 == 0) {
                std::fprintf(stderr, "[bin-pool] %llu runs: all parts %.0f ms, the slowest part of each %.0f ms (even would be %.0f), the last to start began %.0f ms after the call\n", static_cast<unsigned long long>(stat_runs_), stat_sum_ / 1e6, stat_most_ / 1e6, stat_sum_ / 1e6 / count_, stat_late_ / 1e6);
                stat_sum_ = stat_most_ = stat_late_ = 0;
            }
        }
    }

private:
    void start() {
        if (count_) return;
        const char *env = std::getenv(env_);
        const int cores = static_cast<int>(logical_processors());
        count_ = env ? std::clamp(std::atoi(env), 1, 32) : std::clamp(cores / 4, 1, most_);
        for (int part = 1; part < count_; ++part) std::thread([this, part] { loop(part); }).detach();
        std::fprintf(stderr, "[gpu] %s on %d thread%s\n", what_, count_, count_ == 1 ? "" : "s");
    }
    void loop(int part) {
        set_thread_class(ThreadClass::background);
        queue::role() = queue::Role::Worker;  // (its waits are not the emulation thread's)
        std::uint32_t seen = 0;
        for (;;) {
            // The next round usually follows within a fraction of a millisecond (three rounds a
            // batch, a dozen batches a frame): watch for it before sleeping. A sleeping helper
            // took a third of a millisecond to start, twice the work of a round.
            // (Tried 2026-11, before the threads the frame waits for kept to the fast cores:
            // watching without a limit made a heavy scene slower. So did uploading the primitive
            // chunks in parts on these threads: the parts contend inside wgpu.)
            watch([&] { return generation_.load(std::memory_order_acquire) != seen; });
            if (generation_.load() == seen) {
                sleepers_.fetch_add(1);
                while (generation_.load() == seen) queue::wait_briefly(generation_, seen, 5);
                sleepers_.fetch_sub(1);
            }
            seen = generation_.load();
            const std::function<void(int)> *job = job_.load();
            const auto t0 = std::chrono::steady_clock::now();
            (*job)(part);
            if (gs_stats_on()) {
                part_start_[part] = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(t0.time_since_epoch()).count());
                part_ns_[part] = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
            }
            if (pending_.fetch_sub(1) == 1 && joiner_sleeps_.load()) queue::notify(pending_);
        }
    }
    // Looks for up to spin_us_ microseconds whether ready() has come true.
    template <typename Ready>
    void watch(Ready &&ready) {
        if (!spin_us_) return;
        const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(spin_us_);
        do {
            for (int i = 0; i < 32; ++i) {
                if (ready()) return;
                _mm_pause();
            }
        } while (std::chrono::steady_clock::now() < until);
    }
    int count_ = 0;
    std::uint64_t part_ns_[32] = {}, part_start_[32] = {}, stat_sum_ = 0, stat_most_ = 0, stat_late_ = 0, stat_runs_ = 0;  // (PS2_GS_STATS)
    unsigned long long stat_hist_[6] = {};
    // PS2_BIN_SPIN=<microseconds>: how long a thread watches before it sleeps (0, the default:
    // sleeps at once; watching 150 us measured no better, and 600 us much worse while the process
    // kept to eight cores).
    int spin_us_ = [] { const char *e = std::getenv("PS2_BIN_SPIN"); return e ? std::clamp(std::atoi(e), 0, 5000) : 0; }();
    std::atomic<std::uint32_t> pending_{0}, generation_{0}, sleepers_{0}, joiner_sleeps_{0};
    std::atomic<const std::function<void(int)> *> job_{nullptr};
    const char *env_, *what_;
    int most_;
};
BinPool g_bin_pool("PS2_GS_WORKERS", 8, "tile binning");
BinPool g_copy_pool("PS2_GPU_COPY_THREADS", 4, "upload copies");

// One worker's share of a batch: spans of its primitives and its own per-tile counts/cursors.
struct BinPart {
    std::uint32_t first = 0, last = 0;  // primitives [first, last)
    std::size_t lazy_first = 0, lazy_last = 0;
    SpanList spans;
    std::vector<std::uint32_t> span_start, count, fill, touched;
};
std::vector<BinPart> g_bin_parts;
constexpr std::uint32_t kParallelBinPrims = 2048;

// PS2_GS_STATS=1: once a second, batches flushed, primitives in them and the time spent flushing.
std::uint64_t g_usual_calls = 0, g_usual_ctx[2] = {}, g_baked_recs = 0;  // (PS2_GS_STATS)

struct FlushStats {
    std::uint64_t batches = 0, prims = 0, small = 0;
    double ms = 0;
    std::chrono::steady_clock::time_point since = std::chrono::steady_clock::now();
} g_flush_stats;

void flush_batch_body();
int view_first(int v);

void flush_batch() {
    static const bool stats = std::getenv("PS2_GS_STATS") != nullptr;
    if (!stats) {
        flush_batch_body();
        return;
    }
    FlushStats &s = g_flush_stats;
    const std::size_t prims = g_batch.count;
    const auto t0 = std::chrono::steady_clock::now();
    flush_batch_body();
    const auto t1 = std::chrono::steady_clock::now();
    if (prims) {
        ++s.batches;
        s.prims += prims;
        s.small += prims < 64;
        s.ms += std::chrono::duration<double, std::milli>(t1 - t0).count();
    }
    if (t1 - s.since > std::chrono::seconds(1)) {
        { std::fprintf(stderr, "[gs-draws] triangles tried the usual way %llu (context 1: %llu, context 2: %llu), records ready-made %llu\n", static_cast<unsigned long long>(g_usual_calls), static_cast<unsigned long long>(g_usual_ctx[0]), static_cast<unsigned long long>(g_usual_ctx[1]), static_cast<unsigned long long>(g_baked_recs)); g_usual_calls = g_usual_ctx[0] = g_usual_ctx[1] = g_baked_recs = 0; }
        const auto wait_ms = [](WaitSite site) { return g_wait_ns[site].load() / 1e6; };
        const auto calls = [](WaitSite site) { return static_cast<unsigned long long>(g_wait_calls[site].load()); };
        std::fprintf(stderr, "[gs-stats] %llu batches (%llu under 64 prims), %llu prims, flush %.1f ms/s | waits: gpu %.1f ms (%llu), download %.1f ms (%llu), bin join %.1f ms (%llu), submit %.1f ms (%llu), acquire %.1f ms, present %.1f ms, gpu frame %.2f ms avg, compute pass %.2f ms avg (%llu timed), tile pairs %.2fM in %.2fM tiles, longest lists sum %llu (max %llu), decoded %.1f MB, %llu textures left undecoded (buffer full), %llu skipped (few prims), pixel cache %llu/%llu batches, queue %.1f ms (%llu), drain %.1f ms (%llu), binning %.1f ms\n",
                     static_cast<unsigned long long>(s.batches), static_cast<unsigned long long>(s.small), static_cast<unsigned long long>(s.prims), s.ms,
                     wait_ms(kWaitGpu), calls(kWaitGpu), wait_ms(kWaitDownload), calls(kWaitDownload), wait_ms(kWaitBinJoin), calls(kWaitBinJoin),
                     wait_ms(kWaitSubmit), calls(kWaitSubmit), wait_ms(kWaitAcquire), wait_ms(kWaitPresent), g_gpu_done ? g_gpu_done_ns.load() / 1e6 / g_gpu_done.load() : 0.0,
                     g_pass_window ? g_pass_ns_window.load() / 1e6 / g_pass_window.load() : 0.0, static_cast<unsigned long long>(g_pass_window.load()),
                     g_tile_pairs.load() / 1e6, g_tiles_used.load() / 1e6, static_cast<unsigned long long>(g_longest_sum.load()), static_cast<unsigned long long>(g_longest.load()),
                     g_decode_words * 4 / 1048576.0, static_cast<unsigned long long>(g_decode_full), static_cast<unsigned long long>(g_decode_skipped),
                     static_cast<unsigned long long>(g_pixel_cached), static_cast<unsigned long long>(g_pixel_cached + g_pixel_uncached),
                     wait_ms(kWaitQueue), calls(kWaitQueue), wait_ms(kWaitDrain), calls(kWaitDrain), wait_ms(kWaitBinWork));
        g_pixel_cached = g_pixel_uncached = 0;
        g_decode_words = g_decode_full = g_decode_skipped = 0;
        g_tile_pairs = 0;
        g_tiles_used = 0;
        g_longest_sum = 0;
        g_longest = 0;
        g_pass_ns_window = 0;
        g_pass_window = 0;
        g_gpu_done_ns = 0;
        g_gpu_done = 0;
        for (int i = 0; i < kWaitSites; ++i) g_wait_ns[i] = 0, g_wait_calls[i] = 0;
        std::fprintf(stderr, "[gs-stats] uploaded %.1f MB, submit callers (draw+offset):", g_submit_bytes.load() / 1048576.0);
        for (const auto &[at, n] : g_submit_callers) std::fprintf(stderr, " %+lld:%u", static_cast<long long>(at), n);
        std::fprintf(stderr, "\n");
        g_submit_callers.clear();
        g_submit_bytes = 0;
        s = FlushStats{};
    }
}

// Tile tables and lists of the batches binned since the last submit, in bin order, with what
// upload_job needs to point each raster dispatch at them. Owned by whoever bins (the GPU thread
// when it is on).
struct BinDone {
    BinJob bin;
    std::uint32_t tail_offset, tiles, entries;
};
Arena g_tail;
std::vector<BinDone> g_bins;

void post_bin(const BinJob &bin);

// A hardware batch's strips to their places: the vertices, each with its setup row above the fog
// value, and a word a triangle, its first vertex.
void copy_hw(const BinJob &bin) {
    WaitTimer bin_timer(kWaitBinWork);
    auto *tris = const_cast<std::uint32_t *>(bin.recs);
    auto *verts = const_cast<std::uint32_t *>(bin.verts);
    const std::vector<LazyRecords> &lazy = *bin.lazy;
    std::atomic<std::size_t> next{0};
    const auto copy = [&](int) {
        for (std::size_t at; (at = next.fetch_add(16, std::memory_order_relaxed)) < lazy.size();) {
            const std::size_t end = std::min(at + 16, lazy.size());
            for (std::size_t i = at; i < end; ++i) {
                const LazyRecords &l = lazy[i];
                std::uint32_t *v = verts + static_cast<std::size_t>(l.vat) * kVertexWords;
                std::memcpy(v, l.vsrc, static_cast<std::size_t>(l.vcount) * kVertexWords * 4);
                if (l.raw) continue;
                const std::uint32_t row = l.setup_index << 8;
                for (std::uint32_t k = 0; k < l.vcount; ++k) v[static_cast<std::size_t>(k) * kVertexWords + 7] |= row;
                std::uint32_t *t = tris + l.at;
                for (std::uint32_t k = 0; k < l.count; ++k) t[k] = l.src[static_cast<std::size_t>(k) * kPrimWords + 4] + l.vat;
            }
        }
    };
    if (lazy.size() >= 64) g_bin_pool.run(copy);
    else copy(0);
    let_go(lazy.data(), 0, lazy.size());
    if (bin.tween) tween_match(bin), delete bin.tween;
    bin.lazy->clear();
    const std::lock_guard<std::mutex> lock(g_lazy_mutex);
    g_lazy_free.push_back(bin.lazy);
}

// Bins one batch into 16x16 tiles: a table of the tiles it touches and, per tile, the list of its
// primitives (16-bit indices, in draw order) that reach the tile.
void bin_batch(const BinJob &bin) {
    WaitTimer bin_timer(kWaitBinWork);
    const std::uint32_t prims = bin.prims;
    const std::uint32_t *recs = bin.recs;  // words 1 and 2 of a record are its bounding box
    auto *to = const_cast<std::uint32_t *>(recs);
    const std::uint32_t *verts = bin.verts;
    auto *vto = const_cast<std::uint32_t *>(verts);
    // Baked strips are copied in first, and the holds on their memory let go of after the binning,
    // a run of strips at a time (let_go). (Copying each strip just before binning it, to read its
    // records while still in the cache, measured no faster: 2026-12, 110 ms per million either way.)
    if (bin.tween) {  // (tween.inl reads the corners before the tiles are found)
        if (bin.lazy) {
            const std::vector<LazyRecords> &all = *bin.lazy;
            std::atomic<std::size_t> next{0};
            const auto copy = [&](int) {
                for (std::size_t i; (i = next.fetch_add(8, std::memory_order_relaxed)) < all.size();)
                    for (std::size_t k = i, end = std::min(i + 8, all.size()); k < end; ++k) put_lazy(to, vto, all[k]);
            };
            if (all.size() >= 64) g_bin_pool.run(copy);
            else copy(0);
            let_go(all.data(), 0, all.size());
            bin.lazy->clear();
        }
        tween_match(bin);
    }
    const LazyRecords *lazy = bin.lazy ? bin.lazy->data() : nullptr;
    const std::size_t lazy_count = bin.lazy ? bin.lazy->size() : 0;
    g_touched.reset(g_tile_count.size());
    // Big batches: bin in parallel. Each part counts its own primitives per tile; tiles are then
    // ordered by first touch scanning parts in order (as the single-threaded loop does), and each
    // part fills its tile entries from its own cursor, so every tile lists primitives in draw order.
    const int parts = prims >= kParallelBinPrims ? g_bin_pool.size() : 1;
    if (parts > 1) {
        const std::size_t tile_slots = g_tile_count.size();
        if (g_bin_parts.size() < static_cast<std::size_t>(parts)) g_bin_parts.resize(static_cast<std::size_t>(parts));
        for (int p = 0; p < parts; ++p) {
            BinPart &part = g_bin_parts[static_cast<std::size_t>(p)];
            part.first = p ? g_bin_parts[p - 1].last : 0;
            part.last = static_cast<std::uint32_t>(static_cast<std::uint64_t>(prims) * (p + 1) / parts);
            // Copy each strip on the worker that bins it. Lazy ranges are appended in draw
            // order and never overlap. Move a cut inside a strip to its end so one worker
            // owns the entire copy and releases its hold exactly once.
            if (bin.lazy) {
                const auto &strips = *bin.lazy;
                part.lazy_first = p ? g_bin_parts[p - 1].lazy_last : 0;
                part.lazy_last = std::lower_bound(strips.begin(), strips.end(), part.last,
                    [](const LazyRecords &l, std::uint32_t end) { return l.at < end; }) - strips.begin();
                if (part.lazy_last) {
                    const auto &strip = strips[part.lazy_last - 1];
                    part.last = std::max(part.last, strip.at + strip.count);
                }
            } else {
                part.lazy_first = part.lazy_last = 0;
            }
            if (part.count.size() != tile_slots) part.count.assign(tile_slots, 0), part.fill.assign(tile_slots, 0);
        }
        const int per_row = g_tiles_per_row;
        g_bin_pool.run([&](int p) {
            BinPart &part = g_bin_parts[static_cast<std::size_t>(p)];
            part.spans.clear();
            part.touched.clear();
            part.span_start.resize(part.last - part.first + 1);
            for (std::size_t k = part.lazy_first; k < part.lazy_last; ++k) put_lazy(to, vto, lazy[k]);
            for (std::uint32_t i = part.first; i < part.last; ++i) {
                const std::size_t from = part.spans.size();
                part.span_start[i - part.first] = static_cast<std::uint32_t>(from);
                const std::uint32_t *rec = recs + static_cast<std::size_t>(i) * kPrimWords;
                if (!bin.tween || !tween_spans(bin, rec, part.spans)) add_spans(rec, verts, rec[1], rec[2], part.spans, bin.samples);
                for (std::size_t k = from; k < part.spans.size(); ++k) {
                    const Span &sp = part.spans[k];
                    std::uint32_t t = static_cast<std::uint32_t>(sp.ty * per_row + sp.tx0);
                    for (int tx = sp.tx0; tx <= sp.tx1; ++tx, ++t)
                        if (!part.count[t]++) part.touched.push_back(t);
                }
            }
            part.span_start[part.last - part.first] = static_cast<std::uint32_t>(part.spans.size());
            if (lazy) let_go(lazy, part.lazy_first, part.lazy_last);
        });
        for (int p = 0; p < parts; ++p)
            for (const std::uint32_t t : g_bin_parts[static_cast<std::size_t>(p)].touched) {
                if (!g_tile_count[t]) g_touched.push_back(t);
                g_tile_count[t] += g_bin_parts[static_cast<std::size_t>(p)].count[t];
            }
    } else {
        g_spans.clear();
        g_span_start.resize(prims + 1);
    }
    if (parts == 1) {
        // One thread (always, on four cores). What the loop uses lives in locals: its stores go
        // through pointers the compiler cannot tell apart from the globals, which it then reloaded
        // after every one.
        for (std::size_t k = 0; k < lazy_count; ++k) put_lazy(to, vto, lazy[k]);
        const std::uint32_t per_row = static_cast<std::uint32_t>(g_tiles_per_row);
        std::uint32_t *const count = g_tile_count.data();
        std::uint32_t *const start = g_span_start.data();
        std::uint32_t *const touched = g_touched.data.get();
        std::size_t touches = 0;
        SpanList &spans = g_spans;
        for (std::uint32_t i = 0; i < prims; ++i) {
            const std::size_t from = spans.size();
            start[i] = static_cast<std::uint32_t>(from);
            const std::uint32_t *rec = recs + static_cast<std::size_t>(i) * kPrimWords;
            if (!bin.tween || !tween_spans(bin, rec, spans)) add_spans(rec, verts, rec[1], rec[2], spans, bin.samples);
            const std::size_t until = spans.size();
            for (std::size_t k = from; k < until; ++k) {
                const Span sp = spans[k];
                std::uint32_t t = static_cast<std::uint32_t>(sp.ty) * per_row + static_cast<std::uint32_t>(sp.tx0);
                for (int tx = sp.tx0; tx <= sp.tx1; ++tx, ++t)
                    if (!count[t]++) touched[touches++] = t;
            }
        }
        start[prims] = static_cast<std::uint32_t>(spans.size());
        g_touched.count = touches;
        if (lazy) let_go(lazy, 0, lazy_count);
    }
    if (bin.lazy) {
        bin.lazy->clear();
        const std::lock_guard<std::mutex> lock(g_lazy_mutex);
        g_lazy_free.push_back(bin.lazy);
    }
    static const bool hash = std::getenv("PS2_RING_HASH") != nullptr;
    if (hash) [[unlikely]] {  // every strip is copied in by now
        for (std::uint32_t i = 0; i < bin.vcount * kVertexWords; ++i) g_record_hash = (g_record_hash ^ verts[i]) * 0x100000001B3ull;
        for (std::uint32_t i = 0; i < prims * kPrimWords; ++i) {
            g_record_hash = (g_record_hash ^ recs[i]) * 0x100000001B3ull;
            if (i % kPrimWords == kPrimWords - 1 && ++g_records % 2000000 == 0)
                std::fprintf(stderr, "[recs] %llu records, hash %016llX\n", static_cast<unsigned long long>(g_records), static_cast<unsigned long long>(g_record_hash));
        }
    }
    const std::uint32_t per_row = static_cast<std::uint32_t>(g_tiles_per_row);
    std::uint32_t *const count = g_tile_count.data();
    std::uint32_t *const fill = g_tile_fill.data();
    const std::uint32_t *const touched = g_touched.data.get();
    const std::uint32_t tiles = static_cast<std::uint32_t>(g_touched.size());
    std::uint32_t total = 0, longest = 0;
    for (std::uint32_t i = 0; i < tiles; ++i) total += count[touched[i]], longest = std::max(longest, count[touched[i]]);
    g_tile_pairs += total;
    g_tiles_used += tiles;
    g_longest_sum += longest;
    if (longest > g_longest) g_longest = longest;
    const std::uint32_t tail_offset = static_cast<std::uint32_t>(g_tail.size());
    const std::uint32_t list_words = (total + 1) / 2;
    std::uint32_t *grown = g_tail.grow(tiles * 2 + 2 + list_words);
    if (list_words) grown[tiles * 2 + 2 + list_words - 1] = 0;
    std::uint32_t cursor = 0;
    for (std::uint32_t i = 0; i < tiles; ++i) {
        const std::uint32_t t = touched[i];
        grown[i * 2] = (t % per_row) | ((t / per_row) << 16);
        grown[i * 2 + 1] = cursor;
        fill[t] = cursor;
        cursor += count[t];
    }
    grown[tiles * 2] = 0;
    grown[tiles * 2 + 1] = cursor;
    auto *halves = reinterpret_cast<unsigned char *>(grown + tiles * 2 + 2);
    if (parts > 1) {
        for (int p = 0; p < parts; ++p) {
            BinPart &part = g_bin_parts[static_cast<std::size_t>(p)];
            for (const std::uint32_t t : part.touched) {
                part.fill[t] = g_tile_fill[t];
                g_tile_fill[t] += part.count[t];
            }
        }
        const int per_row = g_tiles_per_row;
        g_bin_pool.run([&](int p) {
            BinPart &part = g_bin_parts[static_cast<std::size_t>(p)];
            for (std::uint32_t i = part.first; i < part.last; ++i) {
                const auto index = static_cast<std::uint16_t>(i);
                for (std::uint32_t k = part.span_start[i - part.first]; k < part.span_start[i - part.first + 1]; ++k) {
                    const Span &sp = part.spans[k];
                    std::uint32_t t = static_cast<std::uint32_t>(sp.ty * per_row + sp.tx0);
                    for (int tx = sp.tx0; tx <= sp.tx1; ++tx, ++t) std::memcpy(halves + 2u * part.fill[t]++, &index, 2);
                }
            }
            for (const std::uint32_t t : part.touched) part.count[t] = 0;
        });
    }
    if (parts == 1 && prims) {
        const std::uint32_t *const start = g_span_start.data();
        const Span *const all = &g_spans[0];
        for (std::uint32_t i = 0; i < prims; ++i) {
            const auto index = static_cast<std::uint16_t>(i);
            const std::uint32_t k0 = start[i], k1 = start[i + 1];
            for (std::uint32_t k = k0; k < k1; ++k) {
                const Span sp = all[k];
                std::uint32_t t = static_cast<std::uint32_t>(sp.ty) * per_row + static_cast<std::uint32_t>(sp.tx0);
                for (int tx = sp.tx0; tx <= sp.tx1; ++tx, ++t) std::memcpy(halves + 2u * fill[t]++, &index, 2);
            }
        }
    }
    for (std::uint32_t i = 0; i < tiles; ++i) count[touched[i]] = 0;
    delete bin.tween;
    g_bins.push_back({bin, tail_offset, tiles, total});
    g_bins.back().bin.tween = nullptr;
}

void flush_hw();

// The GS thread's share of a batch: decide the texture decodes, hand the primitive records over
// for binning, and queue the batch's dispatches (decodes, snapshot, raster) in order.
// GROUND DETAIL: how many places of a texture are taken together at most.
std::uint32_t ground_places() {
    static constexpr std::uint32_t kPlaces[5] = {0, 2, 4, 8, 16};
    return kPlaces[ps2::settings::get().options[ps2::settings::kOptGround]];
}
std::uint32_t view_word(int i) { return !g_view_map.on() ? 0u : f2u(i == 0 ? g_view_map.samples : i == 1 ? g_view_map.x : g_view_map.y); }
// The leanest raster (gs.wgsl LEAN) that does all that the batch asks for.
std::uint8_t lean_of(const Batch &b) {
    static const int most = [] { const char *e = std::getenv("PS2_RASTER_LEAN"); return e ? std::atoi(e) : 4; }();  // (=0: always the whole program, to compare)
    if (!most || b.odd || b.fpsm != 0 || ground_places() > 1) return 0;
    bool smooth = false;
    std::uint32_t solid = 0;
    for (std::size_t at = 0; at < b.setups.size(); at += kSetupWords) {
        const std::uint32_t *s = b.setups.data() + at, flags = s[0];
        if ((flags & (128u | 1024u | 4096u)) || ((s[7] >> 28) & 3u)) return 0;          // DATE, PABE, FBA, SCANMSK
        if ((flags & 2u) && s[24] == 0xFFFFFFFFu) return 0;                              // a texture read as it lies in memory
        smooth = smooth || ((flags & 65536u) && (b.sprites || !(flags & 16384u)));
        // ZTE without ZMSK, every channel, and no alpha test but those that what is solid passes (not NEVER, not "all of it only").
        const std::uint32_t test = s[7] & 7u;
        if ((flags & (512u | 32u)) == 512u && s[4] == 0 && (!(flags & 64u) || (test != 0 && test != 4)) && at / kSetupWords < b.setup_prims.size()) solid += b.setup_prims[at / kSetupWords];
    }
    const std::uint32_t *s = b.setups.data();
    if (b.count == 1 && b.sprites && most >= 3 && !(s[0] & (2u | 4u | 8u | 32u | 64u)) && (s[0] & 512u) && ((s[7] >> 8) & 3u) == 1u && s[4] == 0) return 3;
    return smooth ? 2 : most >= 4 && solid >= 64 && solid * 2 >= b.count ? 4 : 1;
}

// Which upload of this submit a texture is, whole, as it was sent (-1: none).
int texture_in_upload(const std::uint32_t *w, const Range &where) {
    for (std::size_t i = g_sent.size(); i-- > 0;) {
        const PreOp &u = g_sent[i].op;
        if (!u.range.overlaps(where.lo, where.hi)) continue;
        const std::uint32_t *r = u.rec, tw = 1u << (w[15] & 0xFFu), th = 1u << (w[15] >> 8);
        if (r[0] != w[12] || r[1] != w[13] || r[2] != w[14] || r[3] || r[4] || r[5] < tw || r[6] || (th - 1) * r[5] + tw > r[7]) return -1;
        return static_cast<int>(i);
    }
    return -1;
}

// The textures a batch needs unpacked, all in one step: none of them has to do with another (gs.wgsl decode). And what else
// of the emulated memory the batch reads is noted for the uploads.
void dispatch_decodes(std::uint32_t setups) {
    static const bool direct = [] { const char *e = std::getenv("PS2_CLUT_DIRECT"); return !e || e[0] != '0'; }();
    Batch &b = g_batch;
    const auto texture = [](const std::uint32_t *w) { return region(w[12], w[13], w[14], 0, 0, (1 << (w[15] & 0xFFu)) - 1, (1 << (w[15] >> 8)) - 1); };
    if (!g_sent.empty()) {
        sent_read(pages(b.fbp, b.fbw, b.fpsm, 0, 0, std::max(b.maxx, 0), std::max(b.maxy, 0)));
        if (b.zte) sent_read(pages(b.zbp, b.fbw, b.zpsm, 0, 0, std::max(b.maxx, 0), std::max(b.maxy, 0)));
        bool all = false;
        for (std::size_t at = 0; at < b.setups.size() && !all; at += kSetupWords) {
            const std::uint32_t *w = b.setups.data() + at;
            if (!(w[0] & 2u) || w[24] != 0xFFFFFFFFu) continue;
            if (((w[7] >> 24) & 3u) >= 2 || ((w[7] >> 26) & 3u) >= 2) all = true;  // (a part of a larger texture)
            else sent_read(texture(w));
        }
        if (all)
            for (const Range &r : g_batch_reads) sent_read(r);
    }
    if (g_decodes.empty()) return;
    const auto count = static_cast<std::uint32_t>(g_decodes.size());
    constexpr std::uint32_t kWords = 5;
    static std::vector<int> from;
    from.assign(count, -1);
    std::uint32_t sent = 0;
    for (std::uint32_t k = 0; k < count; ++k) {
        const std::uint32_t *w = b.setups.data() + g_decodes[k].setup * kSetupWords;
        const Range where = texture(w);
        if (direct && !rendered(where)) from[k] = texture_in_upload(w, where);
        if (from[k] < 0) sent_read(where);
        else ++sent;
    }
    std::uint32_t *to = g_arena.grow(count * kWords + sent * 12u);
    const auto records = static_cast<std::uint32_t>(to - g_arena.data());
    std::uint32_t total = 0, at = count * kWords;
    for (std::uint32_t k = 0; k < count; ++k, to += kWords) {
        const Decode &d = g_decodes[k];
        to[0] = setups + d.setup * kSetupWords, to[1] = d.offset, to[2] = d.words | (d.raw ? 0x80000000u : 0u), to[3] = total, to[4] = 0;
        total += d.raw ? (d.words + 3) / 4 : d.words;
        if (from[k] < 0) continue;
        std::memcpy(to - k * kWords + at, g_sent[static_cast<std::size_t>(from[k])].op.rec, 12 * sizeof(std::uint32_t));
        to[4] = records + at + 1, at += 12;
    }
    dispatch_linear(kDecode, total, push_params({records, count, total}));
}

void flush_batch_body() {
    Batch &b = g_batch;
    if (!b.count) {
        b.key = ~0ull;
        return;
    }
    if (b.hw) {
        flush_hw();
        return;
    }
    const std::uint32_t prims = b.count;
    if (!b.lazy.empty()) {
        // This thread reads the batch's records below only for a texture that is also drawn to
        // (snapshot_batch) and for the profile notes: then the records have to be here now.
        bool read_here = g_profile_out != nullptr;
        if (!read_here && !g_batch_reads.empty()) {
            const Range fb = pages(b.fbp, b.fbw, b.fpsm, b.minx, b.miny, b.maxx, b.maxy);
            const Range z = pages(b.zbp, b.fbw, b.zpsm, b.minx, b.miny, b.maxx, b.maxy);
            for (const Range &t : g_batch_reads) read_here = read_here || t.overlaps(fb.lo, fb.hi) || (b.zwrite && t.overlaps(z.lo, z.hi));
        }
        if (read_here) materialize(b);
    }
    plan_decodes(prims);
    // The records are already in their chunk (draw), which stays put until the job is done, so
    // they can be binned and uploaded while this thread builds the next batches.
    PrimChunk &chunk = *g_chunks.back();
    PrimChunk &vchunk = *g_vchunks.back();
    BinJob bin;
    bin.recs = b.recs;
    bin.prims = prims;
    bin.chunk = static_cast<std::uint32_t>(g_chunks.size() - 1);
    bin.chunk_offset = static_cast<std::uint32_t>(chunk.used);
    chunk.used += static_cast<std::size_t>(prims) * kPrimWords;
    bin.verts = b.verts;
    bin.vcount = b.vcount;
    bin.vchunk = static_cast<std::uint32_t>(g_vchunks.size() - 1);
    bin.vchunk_offset = static_cast<std::uint32_t>(vchunk.used);
    vchunk.used += static_cast<std::size_t>(b.vcount) * kVertexWords;
    const std::uint32_t setup_offset = arena_append(b.setups.data(), b.setups.size() * 4);
    dispatch_decodes(setup_offset);
    std::uint32_t snapshot_lo, snapshot_hi, snapshot_stride, snapshot_run;
    const std::uint32_t snapshot = snapshot_batch(prims, snapshot_lo, snapshot_hi, snapshot_stride, snapshot_run);
    // Pixel cache (gs.wgsl raster): only when no texture of the batch reads its frame or z pages, and
    // the frame and z buffers do not overlap. PS2_PIXEL_CACHE=0 turns it off.
    static const bool pixel_cache = !std::getenv("PS2_PIXEL_CACHE") || std::atoi(std::getenv("PS2_PIXEL_CACHE")) != 0;
    bool cache_pixels = pixel_cache;
    if (cache_pixels) {
        const Range fb = pages(b.fbp, b.fbw, b.fpsm, b.minx, b.miny, b.maxx, b.maxy);
        const Range z = pages(b.zbp, b.fbw, b.zpsm, b.minx, b.miny, b.maxx, b.maxy);
        if (b.zte && fb.overlaps(z.lo, z.hi)) cache_pixels = false;
        for (const Range &t : g_batch_reads)
            if (t.overlaps(fb.lo, fb.hi) || (b.zte && t.overlaps(z.lo, z.hi))) cache_pixels = false;
    }
    ++(cache_pixels ? g_pixel_cached : g_pixel_uncached);
    // Words 0, 1, 3, 4 and 10 (tile table, records, tile count, tile lists, vertices) and the
    // dispatch size are filled in by upload_job, once the batch is binned and the upload layout is known.
    const std::uint32_t param = push_params({0, 0, setup_offset, 0, 0, snapshot_lo, snapshot_hi, snapshot_stride, snapshot_run, cache_pixels ? 1u : 0u, 0,
                                             b.fine && b.zte && (b.zpsm == 0x32u || b.zpsm == 0x3Au) && b.maxx < static_cast<int>(kFineW) && b.maxy < static_cast<int>(kFineH) ? fine_base() : 0u,
                                             view_word(0), view_word(1), view_word(2), ground_places()});
    bin.samples = g_view_map.samples;
    bin.setup = setup_offset;
    if (b.tween) {
        const int box[4] = {b.minx, b.miny, b.maxx, b.maxy};
        std::memcpy(b.tween->box, box, sizeof box);
        bin.tween = std::exchange(b.tween, nullptr);
    }
    b.fine = false;
    const std::uint8_t lean = cache_pixels ? lean_of(b) : 0;
    b.sprites = b.odd = false;
    bin.param = param;
    bin.info = note_raster(prims, snapshot);
    bin.command = static_cast<std::uint32_t>(g_commands.size());
    g_commands.push_back({kRaster, 0, 0, param, left_out_frame(b.fbp), lean});
    if (!b.lazy.empty()) {
        {
            const std::lock_guard<std::mutex> lock(g_lazy_mutex);
            if (!g_lazy_free.empty()) {
                bin.lazy = g_lazy_free.back();
                g_lazy_free.pop_back();
            }
        }
        if (!bin.lazy) bin.lazy = new std::vector<LazyRecords>;
        bin.lazy->swap(b.lazy);
        b.owners = 0;
    }
    post_bin(bin);
    mark_rendered(pages(b.fbp, b.fbw, b.fpsm, view_first(b.minx), view_first(b.miny), b.maxx, b.maxy));
    if (b.zwrite) mark_rendered(pages(b.zbp, b.fbw, b.zpsm, view_first(b.minx), view_first(b.miny), b.maxx, b.maxy));
    b.recs = nullptr;
    b.count = 0;
    b.verts = nullptr;
    b.vcount = 0;
    b.last_verts_here = false;
    b.setups.clear();
    b.setup_prims.clear();
    b.last_setup_serial = ~0ull;
    g_batch_reads.clear();
    b.key = ~0ull;
    b.minx = b.miny = 1 << 30;
    b.maxx = b.maxy = -1;
}

void post_bin(const BinJob &bin);

// Hands the strips noted so far to the binning thread to be copied to their places in the batch.
void post_hw_copy() {
    Batch &b = g_batch;
    if (b.lazy.empty() && !(g_native && b.tween)) return;
    BinJob bin;
    bin.hw = true;
    bin.recs = b.recs;
    bin.verts = b.verts;
    bin.prims = std::max(b.count, 2048u);  // (how much there is to wake up for: kWakePrims at least, or units could wait here for ever)
    {
        const std::lock_guard<std::mutex> lock(g_lazy_mutex);
        if (!g_lazy_free.empty()) {
            bin.lazy = g_lazy_free.back();
            g_lazy_free.pop_back();
        }
    }
    if (!bin.lazy) bin.lazy = new std::vector<LazyRecords>;
    bin.lazy->swap(b.lazy);
    b.owners = 0;
    if (b.tween) {
        bin.vchunk = static_cast<std::uint32_t>(g_vchunks.size() - 1);
        bin.vchunk_offset = static_cast<std::uint32_t>(b.verts - g_vchunks.back()->words.get());
        bin.vcount = b.vcount;
        bin.tween = std::exchange(b.tween, nullptr);
    }
    post_bin(bin);
}

// Whether the batch can go on in the textures the last one was drawn in (HwJob::joins).
Range g_hw_pages[2];            // the pages of the last hardware batch's frame and z buffer
int g_hw_rows = 0;           // how far down that is
bool g_hw_touched = true;    // something has gone there, or come from there, since
bool g_hw_z_back = false;    // one of those that are joined so far has written z
bool hw_joins(const Batch &b, const HwJob &h) {
    static const bool off = [] { const char *e = std::getenv("PS2_HW_JOIN"); return e && e[0] == '0'; }();   // (each on its own, to compare)
    bool fits = !off && !g_hw_touched && !g_hw_jobs.empty() && b.maxy <= g_hw_rows && g_hw_jobs.back().leave == h.leave && g_hw_jobs.back().width == h.width;
    static std::uint32_t last[5] = {};
    const std::uint32_t now[5] = {b.fbp, b.fbw, b.fpsm, b.zbp, b.zpsm};
    fits = fits && !std::memcmp(last, now, sizeof now);
    std::size_t at = g_commands.size();
    while (fits && at && (g_commands[at - 1].pipeline == kUpload || g_commands[at - 1].pipeline == kLoadClut || g_commands[at - 1].pipeline == kDecode)) --at;
    fits = fits && at && g_commands[at - 1].pipeline == kHwBatch && g_commands[at - 1].x + 1 == g_hw_jobs.size();
    if (!fits) {
        std::memcpy(last, now, sizeof now);
        g_hw_rows = std::max(b.maxy, 223);
        const int right = static_cast<int>(b.fbw) * 64 - 1;
        g_hw_pages[0] = pages(b.fbp, b.fbw, b.fpsm, 0, 0, right, g_hw_rows);
        g_hw_pages[1] = pages(b.zbp, b.fbw, b.zpsm, 0, 0, right, g_hw_rows);
    }
    for (const Range &r : g_batch_reads)
        for (const Range &on : g_hw_pages) fits = fits && !r.overlaps(on.lo, on.hi);
    g_hw_touched = false;
    return fits;
}

// The GS thread's share of a hardware batch: as flush_batch_body(), with nothing to bin.
void flush_hw() {
    Batch &b = g_batch;
    if (!g_native) plan_decodes(b.count);
    HwJob h;
    h.chunk = static_cast<std::uint32_t>(g_chunks.size() - 1);
    h.chunk_offset = static_cast<std::uint32_t>(g_chunks.back()->used);
    g_chunks.back()->used += b.words;
    h.vchunk = static_cast<std::uint32_t>(g_vchunks.size() - 1);
    h.vchunk_offset = static_cast<std::uint32_t>(g_vchunks.back()->used);
    g_vchunks.back()->used += static_cast<std::size_t>(b.vcount) * kVertexWords;
    h.setup_offset = arena_append(b.setups.data(), b.setups.size() * 4);
    if (!g_native) dispatch_decodes(h.setup_offset);
    // The strips' boxes are inside their scissor already.
    h.width = b.fbw * 64u * g_scale;
    h.height = ((static_cast<std::uint32_t>(b.maxy) + 64u) & ~63u) * g_scale;
    h.x = static_cast<std::uint32_t>(b.minx) * g_scale;
    h.y = static_cast<std::uint32_t>(b.miny) * g_scale;
    h.w = std::min(static_cast<std::uint32_t>(b.maxx + 1) * g_scale, h.width) - h.x;
    h.h = static_cast<std::uint32_t>(b.maxy + 1) * g_scale - h.y;
    if (g_view_map.on()) {
        const auto first = [&](int v) { return static_cast<std::uint32_t>(std::max(0, static_cast<int>(static_cast<float>(v) * g_view_map.samples) - 1)); };
        h.x = first(b.minx), h.y = first(b.miny);
        h.w = std::min(static_cast<std::uint32_t>(static_cast<float>(b.maxx + 1) * g_view_map.samples) + 2, h.width) - h.x;
        // (not below the picture: the rows after its last are the other frame's or the z buffer's)
        const int last = std::max(b.maxy, static_cast<int>(b.setups[11] >> 16));
        const auto end = static_cast<std::uint32_t>(std::ceil(static_cast<float>(last + 1) * g_view_map.samples));
        h.h = std::min({static_cast<std::uint32_t>(static_cast<float>(b.maxy + 1) * g_view_map.samples) + 2, h.height, end}) - h.y;
    }
    h.ztst = b.ztst;
    h.zwrite = b.zwrite;
    h.leave = left_out_frame(b.setups[1]);
    h.joins = !g_native && hw_joins(b, h);
    if (g_native) h.samples = g_view_map.on() ? g_view_map.samples : 0.0f, h.fbp = b.fbp, h.zbp = b.zbp, h.height = (b.maxy >= 256 ? 512 : 256) * g_scale;
    std::uint32_t box[4] = {h.x, h.y, h.w, h.h};
    if (h.joins) {
        HwJob &before = g_hw_jobs.back();
        before.joined = true;
        h.first = before.joins ? before.first : static_cast<std::uint32_t>(g_hw_jobs.size() - 1);
        HwJob &first = g_hw_jobs[h.first];
        const std::uint32_t right = std::max(first.whole[0] + first.whole[2], h.x + h.w), bottom = std::max(first.whole[1] + first.whole[3], h.y + h.h);
        box[0] = std::min(first.whole[0], h.x), box[1] = std::min(first.whole[1], h.y);
        box[2] = right - box[0], box[3] = bottom - box[1];
        std::memcpy(first.whole, box, sizeof box);
        first.whole_height = std::max(first.whole_height, h.height);
    } else {
        std::memcpy(h.whole, box, sizeof box);
        h.whole_height = h.height;
    }
    g_hw_z_back = b.zwrite || (h.joins && g_hw_z_back);
    h.lean = lean_of(b) != 0;
    // Words 0 and 1 (vertices, triangles) are filled in by upload_job.
    h.param = push_params({0, 0, h.setup_offset, h.width, h.height, b.zpsm == 0x31u ? 1u << 24 : 1u << 16, box[0] | (box[1] << 16), box[2] | (box[3] << 16), g_hw_z_back ? 1u : 0u, 0u, 0u, ground_places(), view_word(0), view_word(1), view_word(2)});
    if (!b.items.empty()) {
        h.items = static_cast<std::uint32_t>(b.items.size() / kItemWords);
        h.skin_param = push_params({arena_append(b.items.data(), b.items.size() * 4), h.items, 0, b.offset[0], b.offset[1], 0, g_native ? 1u : 0u, b.zpsm == 0x31u ? 1u << 24 : 1u << 16});
        g_commands.push_back({kHwSkin, static_cast<std::uint32_t>(g_hw_jobs.size()), 0, h.skin_param});
        b.items.clear();
    }
    h.draws.swap(b.draws);
    static const bool stats = std::getenv("PS2_GS_STATS") != nullptr;
    if (stats) {
        static std::uint64_t batches = 0, draws = 0, tris = 0;
        draws += h.draws.size(), tris += b.count;
        if (++batches % 200 == 0) std::fprintf(stderr, "[hw] per batch: %.0f triangles in %.0f draws, %zu setups in this one\n", tris / 200.0, draws / 200.0, b.setups.size() / kSetupWords), draws = tris = 0;
        if (batches % 200 == 0) std::fprintf(stderr, "[hw] ended so far by: upload %llu, CLUT load %llu, other primitives %llu, other state %llu, room %llu, feedback %llu\n", static_cast<unsigned long long>(g_hw_ends[0]), static_cast<unsigned long long>(g_hw_ends[1]), static_cast<unsigned long long>(g_hw_ends[2]), static_cast<unsigned long long>(g_hw_ends[3]), static_cast<unsigned long long>(g_hw_ends[4]), static_cast<unsigned long long>(g_hw_ends[5]));
    }
    g_commands.push_back({kHwBatch, static_cast<std::uint32_t>(g_hw_jobs.size()), 0, h.param});
    g_hw_jobs.push_back(std::move(h));
    post_hw_copy();
    mark_rendered(pages(b.fbp, b.fbw, b.fpsm, view_first(b.minx), view_first(b.miny), b.maxx, b.maxy));
    if (b.zwrite) mark_rendered(pages(b.zbp, b.fbw, b.zpsm, view_first(b.minx), view_first(b.miny), b.maxx, b.maxy));
    b.hw = false;
    b.draws.clear();
    b.recs = b.verts = nullptr;
    b.count = b.vcount = b.words = 0;
    b.last_verts_here = false;
    b.setups.clear();
    b.setup_prims.clear();
    b.last_setup_serial = ~0ull;
    g_batch_reads.clear();
    b.key = ~0ull;
    b.minx = b.miny = 1 << 30;
    b.maxx = b.maxy = -1;
}

int view_first(int v) { return g_view_map.on() ? 0 : v; }
void batch_ranges() {
    Batch &b = g_batch;
    if (b.rx0 == b.minx && b.ry0 == b.miny && b.rx1 == b.maxx && b.ry1 == b.maxy) return;
    b.rx0 = b.minx;  // (a view under the upscaler is drawn nearer to the corner: hence view_first)
    b.ry0 = b.miny;
    b.rx1 = b.maxx;
    b.ry1 = b.maxy;
    b.fb_range = region(b.fbp, b.fbw, b.fpsm, view_first(b.minx), view_first(b.miny), b.maxx, b.maxy);
    b.z_range = region(b.zbp, b.fbw, b.zpsm, view_first(b.minx), view_first(b.miny), b.maxx, b.maxy);
}

bool batch_conflict(const Range &r, bool clut) {
    Batch &b = g_batch;
    if (!b.count) return false;
    batch_ranges();
    if (b.fb_range.overlaps(r.lo, r.hi)) return true;
    if (b.zte && b.z_range.overlaps(r.lo, r.hi)) return true;
    if (!clut)
        for (const Range &t : g_batch_reads)
            if (t.overlaps(r.lo, r.hi)) return true;
    return false;
}

// Where a palette lies in an upload's own data, when all of it does: a palette is four blocks of 32-bit texels (or the first two
// rows of one), and the upload's image has block d of its memory at a known place. ox, oy: that place.
bool clut_in_upload(const PreOp &c, const PreOp &u, std::uint32_t &ox, std::uint32_t &oy) {
    const std::uint32_t *r = c.rec, *w = u.rec, d = r[2] - w[0];
    if (r[3] != PSMCT32 || r[4] || w[2] != PSMCT32 || (w[10] & 0xFFu) != 32 || r[2] < w[0] || d >= 32 || (r[6] && (d & 3u))) return false;
    ox = ((d & 1u) | ((d >> 1) & 2u) | ((d >> 2) & 4u)) * 8, oy = (((d >> 1) & 1u) | ((d >> 2) & 2u)) * 8;
    const std::uint32_t right = ox + (r[6] ? 15u : 7u), below = oy + (r[6] ? 15u : 1u);
    if (ox < w[3] || oy < w[4] || right >= w[3] + w[5]) return false;
    return (oy - w[4]) * w[5] + ox - w[3] >= w[6] && (below - w[4]) * w[5] + right - w[3] < w[6] + w[7];
}

// Everything `old` wrote is written again by `now`.
bool upload_covers(const PreOp &now, const PreOp &old) {
    if (std::memcmp(now.rec, old.rec, 3 * sizeof now.rec[0]) || now.rec[6] % now.rec[5] || (now.rec[6] + now.rec[7]) % now.rec[5]) return false;
    return now.x0 <= old.x0 && now.x1 >= old.x1 && now.y0 <= old.y0 && now.y1 >= old.y1;
}

// Takes those out that `now` covers and nobody has read.
void sent_over(const PreOp &now) {
    for (SentUpload &u : g_sent) {
        if (u.gone || u.read || !u.op.range.overlaps(now.range.lo, now.range.hi) || !upload_covers(now, u.op)) continue;
        u.gone = true;
        // (its step without it)
        std::uint32_t *to = g_arena.data() + u.records, total = 0, count = 0;
        for (const SentUpload &o : g_sent) {
            if (o.command != u.command || o.gone) continue;
            std::memcpy(to, o.op.rec, sizeof o.op.rec);
            to[11] = total;
            total += o.op.rec[7], to += 12, ++count;
        }
        Command &c = g_commands[u.command];
        const std::uint32_t groups = (total + 63) / 64;
        c.x = std::min(groups, 1024u), c.y = (groups + 1023) / 1024;
        g_param_records[c.param][1] = count, g_param_records[c.param][2] = total;
    }
    std::erase_if(g_sent, [](const SentUpload &u) { return u.gone; });
}

// The uploads and CLUT loads since the last batch, in as few steps as they can be: the card stops between one and the next, and
// the game sends four palettes at a time to one and the same place and loads them from there, sixty steps a picture that took
// it longer than the ground did. A palette that was sent in the same list is taken from what was sent, not from the emulated
// memory, so it does not matter what has been sent over it since; and what is sent over before anybody reads it is left out.
void emit_pre() {
    static const bool direct = [] { const char *e = std::getenv("PS2_CLUT_DIRECT"); return !e || e[0] != '0'; }();  // (=0: in the order they came, to compare)
    struct Step {
        std::vector<std::uint32_t> cluts, uploads;  // (the cluts go first)
    };
    static std::vector<Step> steps;
    static std::vector<std::uint32_t> step_of, sources;  // an upload's step; where the record of a palette's upload is in the list, plus one
    static std::vector<std::array<std::uint16_t, 32>> writers;
    static std::vector<std::uint32_t> bases, run_of(kClutSlots), index_of(kClutSlots);
    static std::uint32_t runs = 0;
    if (g_pre.empty()) return;
    std::size_t used = 1;
    if (steps.empty()) steps.emplace_back();
    steps[0].cluts.clear(), steps[0].uploads.clear();
    step_of.assign(g_pre.size(), ~0u), sources.assign(g_pre.size(), 0);
    const auto another = [&] {
        if (++used > steps.size()) steps.emplace_back();
        steps[used - 1].cluts.clear(), steps[used - 1].uploads.clear();
    };
    for (std::uint32_t i = 0; i < g_pre.size(); ++i) {
        PreOp &op = g_pre[i];
        if (op.clut) {
            for (std::uint32_t k = i; k-- > 0;) {
                if (g_pre[k].clut || !g_pre[k].range.overlaps(op.range.lo, op.range.hi)) continue;
                std::uint32_t ox, oy;
                if (direct && clut_in_upload(op, g_pre[k], ox, oy)) sources[i] = k + 1, op.rec[11] = ox | (oy << 16);
                else if (step_of[k] == used - 1) another();
                break;
            }
            steps[used - 1].cluts.push_back(i);
            continue;
        }
        std::vector<std::uint32_t> &there = steps[used - 1].uploads;
        bool clash = false;
        for (const std::uint32_t k : there) clash = clash || (uploads_overlap(g_pre[k], op) && !(direct && upload_covers(op, g_pre[k])));
        if (clash) another();
        else there.erase(std::remove_if(there.begin(), there.end(), [&](std::uint32_t k) { return uploads_overlap(g_pre[k], op); }), there.end());
        step_of[i] = static_cast<std::uint32_t>(used - 1);
        steps[used - 1].uploads.push_back(i);
    }
    for (std::size_t n = 0; n < used; ++n) {
        const Step &step = steps[n];
        if (const auto count = static_cast<std::uint32_t>(step.cluts.size())) {
            // A run of CLUT loads, one workgroup each (gs.wgsl load_clut). Every load replaces whole 16-entry blocks of the
            // 512-entry CLUT in the slot it starts from; after each record goes, per block, the index in the run of the load
            // that wrote it last (0xFFFF: none, the block is as in the slot the chain it belongs to began with).
            static_assert(kClutSlots < 0xFFFFu);
            writers.resize(count), bases.resize(count);
            ++runs;
            for (const std::uint32_t i : step.cluts)
                if (!sources[i]) sent_read(g_pre[i].range);
            std::uint32_t from = 0;
            for (const std::uint32_t i : step.cluts) from += sources[i] ? 1u : 0u;
            std::uint32_t *records = g_arena.grow(count * kClutRecordWords + from * 12u);
            const auto offset = static_cast<std::uint32_t>(records - g_arena.data());
            std::uint32_t at = count * kClutRecordWords;
            for (std::uint32_t k = 0; k < count; ++k) {
                const std::uint32_t i = step.cluts[k], *rec = g_pre[i].rec, csa = rec[5];
                std::array<std::uint16_t, 32> &writer = writers[k];
                if (run_of[rec[0]] == runs) writer = writers[index_of[rec[0]]], bases[k] = bases[index_of[rec[0]]];
                else writer.fill(0xFFFFu), bases[k] = rec[0];
                run_of[rec[1]] = runs, index_of[rec[1]] = k;
                const auto index = static_cast<std::uint16_t>(k);
                if (rec[4]) {
                    for (std::uint32_t b = 0; b < (rec[6] ? 16u : 1u); ++b) writer[(csa + b) & 31u] = index;
                } else if (rec[6]) {
                    for (std::uint32_t b = 0; b < 16; ++b) writer[b] = index;
                } else {
                    writer[csa & 15u] = index;
                }
                std::uint32_t *to = records + k * kClutRecordWords;
                std::memcpy(to, rec, sizeof g_pre[i].rec);
                to[0] = bases[k];
                to[10] = 0;
                if (sources[i]) {
                    std::memcpy(records + at, g_pre[sources[i] - 1].rec, 12 * sizeof(std::uint32_t));
                    to[10] = offset + at + 1, at += 12;
                }
                std::memcpy(to + 12, writer.data(), sizeof writer);
            }
            g_commands.push_back({kLoadClut, std::min(count, 1024u), (count + 1023) / 1024, push_params({offset, count})});
        }
        if (const auto count = static_cast<std::uint32_t>(step.uploads.size())) {
            if (direct)
                for (const std::uint32_t i : step.uploads) sent_over(g_pre[i]);
            for (const std::uint32_t i : step.uploads) g_sent.push_back({g_pre[i], g_commands.size(), static_cast<std::uint32_t>(g_arena.size())});
            std::uint32_t *records = g_arena.grow(count * 12u);
            const auto offset = static_cast<std::uint32_t>(records - g_arena.data());
            std::uint32_t total = 0;
            for (std::uint32_t k = 0; k < count; ++k) {
                const PreOp &op = g_pre[step.uploads[k]];
                std::memcpy(records + k * 12, op.rec, sizeof op.rec);
                records[k * 12 + 11] = total;
                total += op.rec[7];
            }
            dispatch_linear(kUpload, total, push_params({offset, count, total}));
        }
    }
    g_pre.clear();
}

void emit_all() {
    emit_pre();
    flush_batch();
}

void queue_pre(const PreOp &op) {
    if (op.range.overlaps(g_hw_pages[0].lo, g_hw_pages[0].hi) || op.range.overlaps(g_hw_pages[1].lo, g_hw_pages[1].hi)) g_hw_touched = true;
    if (batch_conflict(op.range, op.clut)) {
        if (g_batch.hw) ++g_hw_ends[op.clut ? 1 : 0];
        emit_all();
    }
    if (g_tween) op.clut ? tween_reads(op.range) : tween_writes(op.range);
    g_pre.push_back(op);
}

struct PresentInfo;
void submit(const PresentInfo *present = nullptr, bool ends = false);  // ends: a picture of FRAME RATE's

std::uint64_t nat_upload(const std::uint8_t *bytes, std::size_t size, std::uint32_t lead_bits);
std::uint64_t queue_upload(const std::uint8_t *bytes, std::size_t size, std::uint32_t lead_bits) {
    if (g_native) return nat_upload(bytes, size, lead_bits);
    Image &im = g_image;
    ++g_vram_writes;
    const std::uint64_t bits = static_cast<std::uint64_t>(size) * 8;
    if (bits <= lead_bits) return 0;
    const std::uint32_t pixels = static_cast<std::uint32_t>(std::min<std::uint64_t>((bits - lead_bits) / im.bpp, im.total - im.done));
    if (!pixels) return 0;
    const std::uint64_t used = lead_bits + static_cast<std::uint64_t>(pixels) * im.bpp;
    PreOp op;
    const auto n = static_cast<std::size_t>((used + 7) / 8);
    std::uint32_t offset = 0, source = 0;
    if (n >= kCacheMinBytes) {
        const std::uint64_t key = content_key(bytes, n);
        bool cached = cache_find(key, bytes, n, offset);
        if (!cached && ++g_cache_seen[key] >= 2) {
            cached = cache_insert(key, bytes, n, offset);
        }
        if (cached) source = 0x80000000u;
        if (g_cache_seen.size() > 65536) g_cache_seen.clear();
    }
    if (gs_stats_on()) {
        // Where the uploads go: [0] under the cache's minimum, [1] found in the cache or put in, [2] not (through the submit's own buffer).
        static std::uint64_t count[3], bytes_of[3], big[3], distinct_seen = 0;
        static auto since = std::chrono::steady_clock::now();
        const int kind = n < kCacheMinBytes ? 0 : source ? 1 : 2;
        ++count[kind];
        bytes_of[kind] += n;
        big[kind] += n >= 16384 ? 1 : 0;
        if (std::chrono::steady_clock::now() - since > std::chrono::seconds(1)) {
            std::fprintf(stderr, "[gs-cache] uploads a second: small %llu (%.1f MB), cached %llu (%.1f MB, %llu of 16 KB or more), uncached %llu (%.1f MB, %llu of 16 KB or more); cache ring %zu entries, seen table %zu\n",
                         static_cast<unsigned long long>(count[0]), bytes_of[0] / 1048576.0, static_cast<unsigned long long>(count[1]), bytes_of[1] / 1048576.0, static_cast<unsigned long long>(big[1]),
                         static_cast<unsigned long long>(count[2]), bytes_of[2] / 1048576.0, static_cast<unsigned long long>(big[2]), g_cache_ring.size(), g_cache_seen.size());
            for (int k = 0; k < 3; ++k) count[k] = bytes_of[k] = big[k] = 0;
            since = std::chrono::steady_clock::now();
            (void)distinct_seen;
        }
    }
    if (!source) offset = arena_append(bytes, n);
    const std::uint32_t rec[11] = {im.dbp, im.dbw, im.dpsm, im.dsax, im.dsay, im.rrw, im.done, pixels, offset, lead_bits, im.bpp | source};
    std::memcpy(op.rec, rec, sizeof rec);
    const std::uint32_t first = im.done / im.rrw, last = (im.done + pixels - 1) / im.rrw;
    op.range = region(im.dbp, im.dbw, im.dpsm, static_cast<int>(im.dsax), static_cast<int>(im.dsay + first), static_cast<int>(im.dsax + im.rrw - 1),
                      static_cast<int>(im.dsay + last));
    op.x0 = im.dsax;
    op.x1 = im.dsax + im.rrw - 1;
    op.y0 = im.dsay + first;
    op.y1 = im.dsay + last;
    op.image = im.id;
    queue_pre(op);
    im.done += pixels;
    return used;
}

void finish_image_if_done() {
    Image &im = g_image;
    if (im.done < im.total) return;
    im.active = false;
    im.pending.clear();
    const std::uint32_t psm = im.dpsm;
    if (psm != PSMCT32 && psm != PSMCT16 && psm != PSMCT16S && psm != PSMT8 && psm != PSMT4 && psm != PSMZ32 && psm != PSMZ16 && psm != PSMZ16S) return;
    std::uint32_t pw, ph;
    page_size(psm, pw, ph);
    const std::uint32_t per_row = std::max<std::uint32_t>(1, im.dbw * 64 / pw), rows = im.rrw ? im.total / im.rrw : 0;
    for (std::uint32_t py = (im.dsay + ph - 1) / ph; py < (im.dsay + rows) / ph; ++py)
        for (std::uint32_t px = (im.dsax + pw - 1) / pw; px < (im.dsax + im.rrw) / pw; ++px)
            g_rendered[((im.dbp * 256 + (px + py * per_row) * 8192) >> 13) & 511u] = false;
}

void flush_image() {
    Image &im = g_image;
    if (!im.active || im.pending.empty()) return;
    const std::uint64_t used = queue_upload(im.pending.data(), im.pending.size(), im.lead_bits);
    if (!used) return;
    im.pending.erase(im.pending.begin(), im.pending.begin() + static_cast<std::ptrdiff_t>(used / 8));
    im.lead_bits = static_cast<std::uint32_t>(used % 8);
    finish_image_if_done();
}

void nat_sent();
void flush_all() {
    flush_image();
    if (g_nat_sent_any) nat_sent();
    emit_all();
}

std::atomic<std::uint32_t> g_errors{0};
void on_error(WGPUDevice const *, WGPUErrorType type, WGPUStringView message, void *, void *) {
    ++g_errors;
    std::fprintf(stderr, "[gpu] error %d: %.*s\n", static_cast<int>(type), static_cast<int>(message.length == WGPU_STRLEN ? std::strlen(message.data) : message.length), message.data);
}

void pump() {
#ifdef __EMSCRIPTEN__
    browser_yield();
    wgpuInstanceProcessEvents(g_instance);
#else
    if (g_device) wgpuDevicePoll(g_device, true, nullptr);
    else wgpuInstanceProcessEvents(g_instance);
#endif
}

void wait_until(const std::atomic<bool> &flag) {
    WaitTimer timer(kWaitGpu);
    while (!flag) pump();
}

WGPUBuffer make_buffer(std::uint64_t size, WGPUBufferUsage usage) {
    WGPUBufferDescriptor d = WGPU_BUFFER_DESCRIPTOR_INIT;
    d.size = size;
    d.usage = usage;
    // PS2_GPU_MEMLOG=1: every buffer made, with the running total of those the card keeps for itself
    // (not mapped) and of those mapped.
    static const bool log = std::getenv("PS2_GPU_MEMLOG") != nullptr;
    if (log) {
        static std::uint64_t card = 0, mapped = 0;
        ((usage & (WGPUBufferUsage_MapRead | WGPUBufferUsage_MapWrite)) ? mapped : card) += size;
        std::fprintf(stderr, "[gpu-mem] buffer %.2f MB, usage %llX; made so far: %.1f MB for the card, %.1f MB mapped\n", size / 1048576.0, static_cast<unsigned long long>(usage), card / 1048576.0, mapped / 1048576.0);
    }
    return wgpuDeviceCreateBuffer(g_device, &d);
}

std::uint64_t g_data_edition = 0;  // goes up when g_data is another one
bool g_hw_group_old = true;  // the hardware batches' bind group holds buffers that are gone
void rebuild_group() {
    if (g_group) wgpuBindGroupRelease(g_group);
    WGPUBindGroupEntry e[8] = {};
    WGPUBuffer buffers[8] = {g_vram, g_tables, g_params, g_data, g_clut, g_scratch, g_cache, g_decoded};
    for (int i = 0; i < 8; ++i) {
        e[i] = WGPU_BIND_GROUP_ENTRY_INIT;
        e[i].binding = static_cast<std::uint32_t>(i);
        e[i].buffer = buffers[i];
        e[i].size = i == 2 ? kParamStride : WGPU_WHOLE_SIZE;
    }
    WGPUBindGroupDescriptor d = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    d.layout = g_layout;
    d.entryCount = 8;
    d.entries = e;
    g_group = wgpuDeviceCreateBindGroup(g_device, &d);
}

void ensure_capacity(std::uint64_t data_words, std::uint64_t param_count) {
    bool changed = false;
    const std::uint64_t data_bytes = std::max<std::uint64_t>(data_words * 4, 16);
    const auto t0 = std::chrono::steady_clock::now();
    if (data_bytes > g_data_size) {
        // Graphics memory comes in 256 MB blocks (wgpu-native's allocator): the new buffer made while
        // the old one is still in use could need a block of its own. So the old one goes first: let
        // go of it (and of the bind group that holds it) and wait for the graphics card to finish
        // with it. Half again what is needed (16 MB at least), not the old size doubled: at scale 2
        // a frame needs 5 to 15 MB, and doubling had grown it to 64.
        if (g_data) {
            if (g_group) wgpuBindGroupRelease(g_group);
            g_group = nullptr;
            wgpuBufferRelease(g_data);
            g_data = nullptr;
            wgpuDevicePoll(g_device, true, nullptr);
        }
        const std::uint64_t want = std::max<std::uint64_t>({16ull << 20, data_bytes + data_bytes / 2, g_data_size + g_data_size / 2});
        g_data_size = (want + (4ull << 20) - 1) & ~((4ull << 20) - 1);
        g_data = make_buffer(g_data_size, WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst);
        changed = true;
    }
    const std::uint64_t param_bytes = std::max<std::uint64_t>(param_count, 1) * kParamStride;
    if (param_bytes > g_params_size) {
        if (g_params) wgpuBufferRelease(g_params);
        g_params_size = std::max<std::uint64_t>(g_params_size * 2, std::max<std::uint64_t>(param_bytes, 64 * 1024));
        g_params = make_buffer(g_params_size, WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
        changed = true;
    }
    if (changed) ++g_data_edition;
    if (changed || !g_group) rebuild_group(), g_hw_group_old = true;
    if (changed) hitch_note("primitive buffer on the graphics card grown, MB", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), static_cast<double>(g_data_size >> 20));
}

// A frame's worth of GPU work, handed from the GS thread (which builds it) to whoever executes it
// (the GPU thread, or the GS thread itself when that is off). submit() swaps the pending command
// list, parameter records, arena and deferred cache writes into a job, so the GS thread can start
// building the next one at once.
// Effects to be put on the picture (fx.inl).
constexpr std::uint32_t kFxWords = 44, kFxSlots = 4, kFxSlotBytes = 1024;

struct FxJob {
    float v[kFxWords][4] = {};           // fx.wgsl's f()
    std::uint32_t param = 0;             // hw.wgsl's parameters, for getting the picture out and back
    std::uint32_t hw_from = 0, hw_to = 0;  // the hardware batches of this view
    std::uint32_t width = 0, height = 0, x = 0, y = 0, w = 0, h = 0;  // the frame and the view's box, in samples
    std::uint32_t shadow_size = 0;       // a cascade's side
    std::uint32_t fbp = 0, zbp = 0;      // (native.inl) which picture
    std::uint32_t large_w = 0, large_h = 0;  // under the upscaler: the whole picture's size (w, h: that of what was drawn)
    bool moved_on = false;               // the last picture was of the same place
    bool dlss = false;                   // DLSS instead of FSR 2
    float ngx[2] = {};
    std::uint32_t words[32] = {};        // the marker's, to do it over for another moment (tween.inl)
    std::uint32_t moved_count = 0, skinned = 0;  // looks whose last places are known or not (moved_people); vertices the card made
    ps2::settings::Effects on{};
};

struct PresentInfo {
    std::uint32_t blit[8];  // blit parameters; execute adds the overlay bit
    float width, height;    // surface size
    bool widescreen;
};

struct Job {
    std::vector<Command> commands;
    std::vector<std::array<std::uint32_t, kParamStride / 4>> params;
    std::vector<CommandInfo> info;
    Arena arena;
    std::vector<PrimChunk *> chunks, vchunks;  // primitive records, their vertices
    std::vector<HwJob> hw;
    std::vector<MeshWrite> mesh_writes;
    std::vector<std::uint32_t> mesh_data;
    std::vector<NatPut> nat_puts;  // textures to put on the card first (native.inl)
    std::vector<std::uint32_t> nat_pixels;
    std::uint32_t nat_shown = 0;   // of a present: which picture
    std::uint32_t skinned = 0;  // vertices the graphics card works out
    std::vector<FxJob> fx;      // effects on the picture (fx.inl)
    std::vector<CacheWrite> cache_writes;
    std::vector<std::uint32_t> cache_data;
    bool present = false, profile = false;
    // FRAME RATE (tween.inl)
    bool tween = false, ends = false, whole = false, laid = false;  // one of a picture's jobs; its last; the picture was followed from its start; its data are on the card
    std::uint64_t picture = 0, started = 0, arrived = 0;  // which; of a present: when the game's frame began, and when all of it was here
    int frame_buffer = -1;                     // which it is drawn to; of a present: which is shown
    std::atomic<int> uses{0};
    std::vector<float> from;
    std::vector<TweenMove> moves;
    std::vector<TweenRecords> remakes;
    std::vector<TweenMend> mends;
    std::vector<Range> spoilt;                 // of a picture's last: memory it reads and then writes
    struct TweenStore *store = nullptr;
    std::uint64_t words = 0;                   // of g_data
    std::uint32_t from_at = 0, moves_at = 0, move_count = 0, remakes_at = 0, remake_count = 0;
    PresentInfo shown{};
    std::uint64_t frame = 0;
    // The tile tables and lists binned for this job (moved here from g_bins / g_tail when the job's
    // turn comes, so the next job's batches can be binned while this one is uploaded).
    std::vector<BinDone> bins;
    Arena tail;
    // The staging buffer its primitive data went into (upload_job), to be copied into g_data
    // ahead of the passes; null: written with wgpuQueueWriteBuffer.
    struct Stage *stage = nullptr;
    std::uint64_t stage_bytes = 0, stage_bytes_done = 0;  // (the second: kept for the log after the stage is handed back)
};

// ---- Staging buffers for the primitive data
// wgpuQueueWriteBuffer allocates a staging buffer for every write, copies into it on the calling
// thread and frees it after the submit: for 49 MB a frame that was most of the upload thread's
// time (fresh pages every frame). These stay: mapped while free, filled by the copy pool, unmapped
// for the submit that copies them into g_data, and mapped again when the GPU is done with them.
// Off unless PS2_GPU_STAGE=1 (2026-12): with wgpu-native 29 (gpu-allocator) the write is as quick
// without them (0.43 to 2.3 ms a job either way, scale 2 and scale 6), and the four of them held
// 443 MB of graphics memory, on the card itself where it has resizable BAR.
struct Stage {
    WGPUBuffer buffer = nullptr;
    std::uint64_t size = 0;
    std::atomic<int> state{0};  // 0 none, 1 mapped (free), 2 with the GPU and to be mapped again, 3 being made
};
Stage g_stages[4];
std::uint64_t g_stage_used = 0, g_stage_missed = 0;

// All of one size (PS2_GPU_STAGE_MB, 80 by default: a full chunk of primitive records and room for
// the rest), made once when the graphics device is set up, before the game runs: making one fills
// it with zeros (12 to 76 ms measured) and holds up every other use of the device meanwhile. They
// were first made, and re-made bigger, on the upload thread when a job needed one: as a crowd came
// into view the data outgrew them and three were re-made in consecutive frames, which stalled the
// picture for up to 53 ms (the stutter on turning to face a crowd). A job that finds none free,
// or is bigger than they are, is written the old way; one that is lost is made again on a thread
// of its own.
std::atomic<bool> g_stage_maker{false};
std::atomic<int> g_stage_failures{0};

void make_stages() {
    static const std::uint64_t bytes = static_cast<std::uint64_t>([] { const char *e = std::getenv("PS2_GPU_STAGE_MB"); return e ? std::clamp(std::atoi(e), 16, 1024) : 80; }()) << 20;
    for (Stage &st : g_stages) {
        int none = 0;
        if (!st.state.compare_exchange_strong(none, 3)) continue;
        WGPUBufferDescriptor d = WGPU_BUFFER_DESCRIPTOR_INIT;
        d.size = bytes;
        d.usage = WGPUBufferUsage_MapWrite | WGPUBufferUsage_CopySrc;
        d.mappedAtCreation = true;
        const auto t0 = std::chrono::steady_clock::now();
        st.buffer = wgpuDeviceCreateBuffer(g_device, &d);
        hitch_note("staging buffer made, MB", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), static_cast<double>(bytes >> 20));
        st.size = st.buffer ? bytes : 0;
        if (!st.buffer) g_stage_failures.fetch_add(1);
        st.state.store(st.buffer ? 1 : 0);
    }
    g_stage_maker.store(false);
}

bool stages_on() {
    static const bool on = [] { const char *e = std::getenv("PS2_GPU_STAGE"); return e && std::atoi(e) != 0; }();
    return on;
}

Stage *take_stage(std::uint64_t bytes) {
    if (!stages_on()) return nullptr;
    Stage *free = nullptr;
    bool missing = false;
    for (Stage &st : g_stages) {
        const int state = st.state.load();
        if (state == 1 && st.size >= bytes && !free) free = &st;
        missing = missing || state == 0;
    }
    // (They are made when the graphics device is set up, before the game runs: making them holds
    // up every other use of the device, 180 ms measured. This is for one that was lost since.)
    if (missing && g_stage_failures.load() < 4 && !g_stage_maker.exchange(true)) std::thread(make_stages).detach();
    return bytes < (1u << 20) ? nullptr : free;  // small: not worth a buffer
}

// After the submit that reads it: mapped again as soon as the GPU is done with it.
void return_stage(Stage *st) {
    st->state.store(2);
    WGPUBufferMapCallbackInfo cb = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    cb.mode = WGPUCallbackMode_AllowProcessEvents;
    cb.callback = [](WGPUMapAsyncStatus status, WGPUStringView, void *stage, void *) {
        auto *st = static_cast<Stage *>(stage);
        if (status == WGPUMapAsyncStatus_Success) {
            st->state.store(1);
        } else {  // not to be had back: a new one next time
            wgpuBufferRelease(st->buffer);
            st->buffer = nullptr;
            st->size = 0;
            st->state.store(0);
        }
    };
    cb.userdata1 = st;
    wgpuBufferMapAsync(st->buffer, WGPUMapMode_Write, 0, st->size, cb);
}

void tween_take(Job &job);
void take_bins(Job &job) {
    if (job.tween) {
        if (job.present) return;  // (what is binned by now is a picture's)
        tween_take(job);
    }
    std::swap(job.bins, g_bins);
    std::swap(job.tail, g_tail);
}

// Uploads a job's data. g_data gets the job's arena, then its primitive chunks, its vertex chunks,
// then the tile tables and lists binned for it; each raster dispatch is pointed at its records,
// vertices and tiles here, now that the layout is known. Cache writes go first: they were made for
// this job's commands, after every earlier job was built, so they must land after the earlier jobs
// are queued and before this one.
void tween_store(Job &job, const std::vector<std::uint32_t> &chunks, const std::vector<std::uint32_t> &vchunks);
void upload_job(Job &job) {
    if (job.laid) {  // (tween.inl: its data are on the card)
        ensure_skinned(job.skinned, !job.fx.empty());
        ensure_capacity(job.words, job.params.size());
        if (job.params.size()) wgpuQueueWriteBuffer(g_queue, g_params, 0, job.params.data(), job.params.size() * kParamStride);
        return;
    }
    for (const CacheWrite &w : job.cache_writes)
        wgpuQueueWriteBuffer(g_queue, g_cache, static_cast<std::uint64_t>(w.offset) * 4, job.cache_data.data() + w.at, static_cast<std::uint64_t>(w.words) * 4);
    static std::vector<std::uint32_t> chunk_base, vchunk_base;
    chunk_base.clear();
    vchunk_base.clear();
    std::uint64_t words = job.arena.size();
    for (const PrimChunk *chunk : job.chunks) {
        chunk_base.push_back(static_cast<std::uint32_t>(words));
        words += chunk->used;
    }
    for (const PrimChunk *chunk : job.vchunks) {
        vchunk_base.push_back(static_cast<std::uint32_t>(words));
        words += chunk->used;
    }
    const std::uint32_t tail = static_cast<std::uint32_t>(words);
    words += job.tail.size();
    for (const BinDone &d : job.bins) {
        auto &record = job.params[d.bin.param];
        record[0] = tail + d.tail_offset;
        record[1] = chunk_base[d.bin.chunk] + d.bin.chunk_offset;
        record[3] = d.tiles;
        record[4] = tail + d.tail_offset + d.tiles * 2 + 2;
        record[10] = vchunk_base[d.bin.vchunk] + d.bin.vchunk_offset;
        Command &c = job.commands[d.bin.command];
        c.x = std::min(d.tiles, 1024u);
        c.y = (d.tiles + 1023) / 1024;
        if (d.bin.info != ~0u) {
            job.info[d.bin.info].values[1] = d.tiles;
            job.info[d.bin.info].values[2] = d.entries;
        }
    }
    for (const HwJob &h : job.hw) {
        auto &record = job.params[h.param];
        record[0] = vchunk_base[h.vchunk] + h.vchunk_offset;
        record[1] = chunk_base[h.chunk] + h.chunk_offset;
        if (h.items) job.params[h.skin_param][2] = record[0];
    }
    for (const MeshWrite &w : job.mesh_writes) wgpuQueueWriteBuffer(g_queue, g_mesh, static_cast<std::uint64_t>(w.at) * 4, job.mesh_data.data() + w.from, static_cast<std::uint64_t>(w.words) * 4);
    ensure_skinned(job.skinned, !job.fx.empty());
    ensure_capacity(words, job.params.size());
    if (job.tween && !job.present) {
        job.words = words;
        tween_store(job, chunk_base, vchunk_base);
        if (job.params.size()) wgpuQueueWriteBuffer(g_queue, g_params, 0, job.params.data(), job.params.size() * kParamStride);
        job.bins.clear();
        return;
    }
    std::uint64_t at = 0;
    static double up_ms[4] = {};
    static std::uint64_t up_jobs = 0;
    auto up_at = std::chrono::steady_clock::now();
    const auto up = [&](int which) {
        const auto now = std::chrono::steady_clock::now();
        up_ms[which] += std::chrono::duration<double, std::milli>(now - up_at).count();
        up_at = now;
    };
    job.stage = take_stage(words * 4);
    auto *staged = job.stage ? static_cast<std::uint8_t *>(wgpuBufferGetMappedRange(job.stage->buffer, 0, job.stage->size)) : nullptr;
    if (job.stage && !staged) job.stage = nullptr;
    if (staged) {
        // The whole of what g_data is to hold, in slices the copy pool's threads take in turn.
        struct Slice {
            std::uint8_t *to;
            const void *from;
            std::size_t bytes;
        };
        static std::vector<Slice> slices;
        slices.clear();
        const auto write = [&](const std::uint32_t *data, std::size_t count) {
            const auto *from = reinterpret_cast<const std::uint8_t *>(data);
            for (std::size_t done = 0, bytes = count * 4; done < bytes; done += 2u << 20) slices.push_back({staged + at + done, from + done, std::min<std::size_t>(2u << 20, bytes - done)});
            at += count * 4;
        };
        write(job.arena.data(), job.arena.size());
        for (const PrimChunk *chunk : job.chunks) write(chunk->words.get(), chunk->used);
        for (const PrimChunk *chunk : job.vchunks) write(chunk->words.get(), chunk->used);
        write(job.tail.data(), job.tail.size());
        up(0);
        std::atomic<std::size_t> next{0};
        const auto copy = [&](int) {
            for (std::size_t i; (i = next.fetch_add(1)) < slices.size();) std::memcpy(slices[i].to, slices[i].from, slices[i].bytes);
        };
        if (slices.size() > 2) g_copy_pool.run(copy);
        else copy(0);
        up(1);
        wgpuBufferUnmap(job.stage->buffer);
        up(2);
        job.stage->state.store(2);  // (not 0: that would have it made anew)
        job.stage_bytes = job.stage_bytes_done = at;
        ++g_stage_used;
    } else {
        if (words * 4 >= (1u << 20)) ++g_stage_missed;
        const auto write = [&at](const std::uint32_t *data, std::size_t count) {
            if (count) wgpuQueueWriteBuffer(g_queue, g_data, at, data, count * 4);
            at += count * 4;
        };
        write(job.arena.data(), job.arena.size());
        for (const PrimChunk *chunk : job.chunks) write(chunk->words.get(), chunk->used);
        for (const PrimChunk *chunk : job.vchunks) write(chunk->words.get(), chunk->used);
        write(job.tail.data(), job.tail.size());
    }
    if (job.params.size()) wgpuQueueWriteBuffer(g_queue, g_params, 0, job.params.data(), job.params.size() * kParamStride);
    up(3);
    if (gs_stats_on() && ++up_jobs % 300 == 0) {
        std::fprintf(stderr, "[gs-submit] upload per job: take and map %.2f ms, copy %.2f, unmap %.2f, params %.2f\n", up_ms[0] / 300, up_ms[1] / 300, up_ms[2] / 300, up_ms[3] / 300);
        for (double &ms : up_ms) ms = 0;
    }
    if (gs_stats_on()) g_submit_bytes += words * 4 + job.params.size() * kParamStride + job.cache_data.size() * 4;
    if (gs_stats_on() && (g_stage_used + g_stage_missed) % 300 == 299)
        std::fprintf(stderr, "[gs-stage] %llu uploads through our staging buffers, %llu with none free\n", static_cast<unsigned long long>(g_stage_used), static_cast<unsigned long long>(g_stage_missed));
    if (gs_stats_on()) {
        static std::uint64_t arena = 0, chunks = 0, tails = 0, cache = 0, params = 0, jobs = 0;
        static auto since = std::chrono::steady_clock::now();
        arena += job.arena.size() * 4;
        for (const PrimChunk *chunk : job.chunks) chunks += chunk->used * 4;
        for (const PrimChunk *chunk : job.vchunks) chunks += chunk->used * 4;
        tails += job.tail.size() * 4;
        cache += job.cache_data.size() * 4;
        params += job.params.size() * kParamStride;
        ++jobs;
        if (std::chrono::steady_clock::now() - since > std::chrono::seconds(1)) {
            std::fprintf(stderr, "[gs-upload] %llu submits: arena %.1f MB, primitives %.1f MB, tile lists %.1f MB, cache writes %.1f MB, params %.1f MB\n", static_cast<unsigned long long>(jobs),
                         arena / 1048576.0, chunks / 1048576.0, tails / 1048576.0, cache / 1048576.0, params / 1048576.0);
            arena = chunks = tails = cache = params = jobs = 0;
            since = std::chrono::steady_clock::now();
        }
    }
    job.bins.clear();
    job.tail.clear();
}

// ---- Hardware batches on the graphics card (the GPU thread's)
WGPUBindGroupLayout g_hw_layout = nullptr, g_hw_store_layout = nullptr;
WGPUPipelineLayout g_hw_pipeline_layout = nullptr;
WGPUShaderModule g_hw_module = nullptr;
WGPUBindGroup g_hw_group = nullptr, g_hw_store_group = nullptr;
WGPURenderPipeline g_hw_load = nullptr, g_hw_tri[4][2][2][2] = {};  // by z test, z write, soft edge, lean (gs.wgsl LEAN)
WGPUComputePipeline g_hw_store = nullptr, g_skin_pipeline = nullptr;
WGPUTexture g_hw_color = nullptr, g_hw_depth = nullptr;
WGPUTextureView g_hw_color_view = nullptr, g_hw_depth_view = nullptr;
std::uint32_t g_hw_width = 0, g_hw_height = 0;

bool g_early_depth = false;  // the card can drop hidden pixels of hardware batches before working them out (not with Direct3D)
// The parts of gs.wgsl between its [hw ... hw] marks, put where hw.wgsl asks for them.
std::string hw_source() {
    std::string shared;
    const std::string all = kGsShader;
    for (std::size_t at = 0; (at = all.find("// [hw", at)) != std::string::npos;) {
        at = all.find('\n', at) + 1;
        const std::size_t end = all.find("// hw]", at);
        shared.append(all, at, end - at);
        at = end;
    }
    for (std::size_t at; (at = shared.find("atomicLoad(&")) != std::string::npos;) shared.replace(at, 12, "(");
    std::string source = kHwShader;
    const std::string mark = "//@shared@";
    source.replace(source.find(mark), mark.size(), shared);
    if (g_early_depth) {
        const std::string early = "//@early@";
        source.replace(source.find(early), early.size(), "@early_depth_test(less_equal)");
    }
    return source;
}

WGPURenderPipeline make_hw_pipeline(bool load, std::uint32_t ztst, bool zwrite, bool soft, bool lean = false) {
    WGPUConstantEntry scale = WGPU_CONSTANT_ENTRY_INIT, constants[3] = {WGPU_CONSTANT_ENTRY_INIT, WGPU_CONSTANT_ENTRY_INIT, WGPU_CONSTANT_ENTRY_INIT};
    scale.key = constants[0].key = view("SCALE");
    scale.value = constants[0].value = static_cast<double>(g_scale);
    constants[1].key = view("SOFT");
    constants[1].value = soft ? 1.0 : 0.0;
    constants[2].key = view("LEAN");
    constants[2].value = lean ? 1.0 : 0.0;
    WGPUBlendState blend = WGPU_BLEND_STATE_INIT;
    blend.color.operation = WGPUBlendOperation_Add;
    blend.color.srcFactor = WGPUBlendFactor_Src1;
    blend.color.dstFactor = WGPUBlendFactor_OneMinusSrc1;
    blend.alpha.operation = WGPUBlendOperation_Add;
    blend.alpha.srcFactor = WGPUBlendFactor_One;
    blend.alpha.dstFactor = WGPUBlendFactor_Zero;
    WGPUColorTargetState color = WGPU_COLOR_TARGET_STATE_INIT;
    color.format = WGPUTextureFormat_RGBA8Unorm;
    if (!load) color.blend = &blend;
    WGPUDepthStencilState depth = WGPU_DEPTH_STENCIL_STATE_INIT;
    depth.format = WGPUTextureFormat_Depth32Float;
    depth.depthWriteEnabled = load || zwrite ? WGPUOptionalBool_True : WGPUOptionalBool_False;
    depth.depthCompare = load || ztst == 1 ? WGPUCompareFunction_Always : ztst == 2 ? WGPUCompareFunction_GreaterEqual : WGPUCompareFunction_Greater;
    WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
    fragment.module = g_hw_module;
    fragment.entryPoint = view(load ? "fs_load" : "fs_tri");
    fragment.constantCount = load ? 1 : 3;
    fragment.constants = constants;
    fragment.targetCount = 1;
    fragment.targets = &color;
    WGPURenderPipelineDescriptor rd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    rd.layout = g_hw_pipeline_layout;
    rd.vertex.module = g_hw_module;
    rd.vertex.entryPoint = view(load ? "vs_load" : "vs_tri");
    rd.vertex.constantCount = load ? 0 : 1;
    rd.vertex.constants = &scale;
    rd.depthStencil = &depth;
    rd.fragment = &fragment;
    return new_render(rd);
}

WGPURenderPipeline hw_pipeline(std::uint32_t ztst, bool zwrite, bool soft, bool lean) {
    WGPURenderPipeline &p = g_hw_tri[ztst & 3u][zwrite][soft][lean];
    if (!p) p = make_hw_pipeline(false, ztst, zwrite, soft, lean);
    return p;
}

// Once, with the compute shader's module (it holds hw_store). False: no hardware batches.
void init_skin();
bool init_hw(WGPUShaderModule gs_module) {
    WGPUBindGroupLayoutEntry e[7] = {};
    const WGPUBufferBindingType types[7] = {WGPUBufferBindingType_ReadOnlyStorage, WGPUBufferBindingType_ReadOnlyStorage, WGPUBufferBindingType_Uniform,
                                            WGPUBufferBindingType_ReadOnlyStorage, WGPUBufferBindingType_ReadOnlyStorage, WGPUBufferBindingType_ReadOnlyStorage, WGPUBufferBindingType_ReadOnlyStorage};
    for (int i = 0; i < 7; ++i) {
        e[i] = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
        e[i].binding = static_cast<std::uint32_t>(i);
        e[i].visibility = i == 2 || i == 3 ? WGPUShaderStage_Vertex | WGPUShaderStage_Fragment : i == 6 ? WGPUShaderStage_Vertex : WGPUShaderStage_Fragment;
        e[i].buffer.type = types[i];
        e[i].buffer.hasDynamicOffset = i == 2;
        e[i].buffer.minBindingSize = i == 2 ? kParamStride : 0;
    }
    WGPUBindGroupLayoutDescriptor ld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    ld.entryCount = 7;
    ld.entries = e;
    g_hw_layout = wgpuDeviceCreateBindGroupLayout(g_device, &ld);
    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = 1;
    pld.bindGroupLayouts = &g_hw_layout;
    g_hw_pipeline_layout = wgpuDeviceCreatePipelineLayout(g_device, &pld);
    WGPUBindGroupLayoutEntry t[2] = {WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT};
    for (std::uint32_t i = 0; i < 2; ++i) {
        t[i].binding = i;
        t[i].visibility = WGPUShaderStage_Compute;
        t[i].texture.sampleType = i ? WGPUTextureSampleType_Depth : WGPUTextureSampleType_UnfilterableFloat;
        t[i].texture.viewDimension = WGPUTextureViewDimension_2D;
    }
    ld.entryCount = 2;
    ld.entries = t;
    g_hw_store_layout = wgpuDeviceCreateBindGroupLayout(g_device, &ld);
    const WGPUBindGroupLayout both[2] = {g_layout, g_hw_store_layout};
    pld.bindGroupLayoutCount = 2;
    pld.bindGroupLayouts = both;
    WGPUPipelineLayout store_layout = wgpuDeviceCreatePipelineLayout(g_device, &pld);
    WGPUConstantEntry scale = WGPU_CONSTANT_ENTRY_INIT;
    scale.key = view("SCALE");
    scale.value = static_cast<double>(g_scale);
    compute_later(g_hw_store, store_layout, gs_module, "hw_store", {scale});
    shaders_after([store_layout] { wgpuPipelineLayoutRelease(store_layout); });
    const std::string code = hw_source();
    WGPUShaderSourceWGSL source = WGPU_SHADER_SOURCE_WGSL_INIT;
    source.code = view(code.c_str());
    WGPUShaderModuleDescriptor md = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    md.nextInChain = &source.chain;
    g_hw_module = new_module(md);
    if (!g_hw_module) return false;
    init_skin();
    shader_later(g_hw_load, [] { return make_hw_pipeline(true, 1, true, false); });
    for (std::uint32_t ztst = 1; ztst < 4; ++ztst)
        for (int k = 0; k < 8; ++k) shader_later(g_hw_tri[ztst][k & 1][k >> 1 & 1][k >> 2], [ztst, k] { return make_hw_pipeline(false, ztst, k & 1, k >> 1 & 1, k >> 2); });
    shaders_after([] {
        g_hw_on = g_hw_store && g_hw_load;
        for (std::uint32_t ztst = 1; ztst < 4; ++ztst)
            for (int k = 0; k < 8; ++k) g_hw_on = g_hw_on && g_hw_tri[ztst][k & 1][k >> 1 & 1][k >> 2];
        g_skin_on = g_hw_on && g_skin_pipeline && g_mesh;
        std::fprintf(stderr, "[gpu] soldiers drawn by the triangle hardware: %s\n", !g_hw_on ? "not possible" : g_skin_on ? "on, their vertices worked out by it too" : "on");
    });
    return true;
}

void hw_targets(std::uint32_t width, std::uint32_t height) {
    if (width <= g_hw_width && height <= g_hw_height) return;
    g_hw_width = std::max(g_hw_width, width);
    g_hw_height = std::max(g_hw_height, height);
    if (g_hw_color) {
        wgpuBindGroupRelease(g_hw_store_group);
        wgpuTextureViewRelease(g_hw_color_view);
        wgpuTextureViewRelease(g_hw_depth_view);
        wgpuTextureRelease(g_hw_color);
        wgpuTextureRelease(g_hw_depth);
    }
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.size = {g_hw_width, g_hw_height, 1};
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
    td.format = WGPUTextureFormat_RGBA8Unorm;
    g_hw_color = wgpuDeviceCreateTexture(g_device, &td);
    td.format = WGPUTextureFormat_Depth32Float;
    g_hw_depth = wgpuDeviceCreateTexture(g_device, &td);
    g_hw_color_view = wgpuTextureCreateView(g_hw_color, nullptr);
    g_hw_depth_view = wgpuTextureCreateView(g_hw_depth, nullptr);
    WGPUBindGroupEntry e[2] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
    e[0].binding = 0;
    e[0].textureView = g_hw_color_view;
    e[1].binding = 1;
    e[1].textureView = g_hw_depth_view;
    WGPUBindGroupDescriptor d = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    d.layout = g_hw_store_layout;
    d.entryCount = 2;
    d.entries = e;
    g_hw_store_group = wgpuDeviceCreateBindGroup(g_device, &d);
}

WGPUBindGroupLayout g_skin_layout = nullptr;
WGPUBindGroup g_skin_group = nullptr;
std::uint64_t g_skinned_size = 0, g_normals_size = 0;

void ensure_skinned(std::uint32_t vertices, bool facing) {
    if (g_hw_on && (!g_normals || (facing && static_cast<std::uint64_t>(vertices) * 4 > g_normals_size))) {
        if (g_normals) {
            if (g_skin_group) wgpuBindGroupRelease(g_skin_group);
            g_skin_group = nullptr;
            wgpuBufferRelease(g_normals);
            wgpuBufferRelease(g_places);
        }
        g_normals_size = facing ? (static_cast<std::uint64_t>(vertices) * 6 + 0xFFFFu) & ~0xFFFFull : 16;
        g_normals = make_buffer(g_normals_size, WGPUBufferUsage_Storage);
        g_places = make_buffer(g_normals_size * 3, WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst);
        g_hw_group_old = true;
    }
    const std::uint64_t bytes = static_cast<std::uint64_t>(vertices) * kVertexWords * 4;
    if (!g_hw_on || bytes <= g_skinned_size) return;
    // (no more triangles than vertices)
    if (g_corners) wgpuBufferRelease(g_corners);
    if (g_skin_group) wgpuBindGroupRelease(g_skin_group);
    g_skin_group = nullptr;
    // (as ensure_capacity: the old one goes first)
    if (g_skinned) {
        if (g_hw_group) wgpuBindGroupRelease(g_hw_group);
        if (g_skin_group) wgpuBindGroupRelease(g_skin_group);
        g_hw_group = g_skin_group = nullptr;
        wgpuBufferRelease(g_skinned);
        wgpuDevicePoll(g_device, true, nullptr);
    }
    g_skinned_size = (std::max<std::uint64_t>(bytes + bytes / 2, 4u << 20) + (1u << 20) - 1) & ~((1ull << 20) - 1);
    g_skinned = make_buffer(g_skinned_size, WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc);
    g_corners = make_buffer(g_skinned_size / (kVertexWords * 4) * 12, WGPUBufferUsage_Storage | WGPUBufferUsage_Index);
    g_hw_group_old = true;
}

void skin_group() {
    if (!g_skin_on) return;
    if (g_skin_group) wgpuBindGroupRelease(g_skin_group);
    WGPUBuffer buffers[7] = {g_params, g_data, g_mesh, g_skinned, g_normals, g_corners, g_places};
    WGPUBindGroupEntry e[7] = {};
    for (int i = 0; i < 7; ++i) {
        e[i] = WGPU_BIND_GROUP_ENTRY_INIT;
        e[i].binding = static_cast<std::uint32_t>(i);
        e[i].buffer = buffers[i];
        e[i].size = i == 0 ? kParamStride : WGPU_WHOLE_SIZE;
    }
    WGPUBindGroupDescriptor d = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    d.layout = g_skin_layout;
    d.entryCount = 7;
    d.entries = e;
    g_skin_group = wgpuDeviceCreateBindGroup(g_device, &d);
}

void init_skin() {
    ensure_skinned(1);  // (the drawing's bind group has it, used or not)
    const char *e = std::getenv("PS2_HW_SKIN");
    if (e ? std::atoi(e) == 0 : ps2::settings::soldier_drawing() == 2) return;
    WGPUBindGroupLayoutEntry le[7] = {};
    const WGPUBufferBindingType types[7] = {WGPUBufferBindingType_Uniform, WGPUBufferBindingType_ReadOnlyStorage, WGPUBufferBindingType_ReadOnlyStorage, WGPUBufferBindingType_Storage, WGPUBufferBindingType_Storage, WGPUBufferBindingType_Storage, WGPUBufferBindingType_Storage};
    for (int i = 0; i < 7; ++i) {
        le[i] = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
        le[i].binding = static_cast<std::uint32_t>(i);
        le[i].visibility = WGPUShaderStage_Compute;
        le[i].buffer.type = types[i];
        le[i].buffer.hasDynamicOffset = i == 0;
        le[i].buffer.minBindingSize = i == 0 ? kParamStride : 0;
    }
    WGPUBindGroupLayoutDescriptor ld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    ld.entryCount = 7;
    ld.entries = le;
    g_skin_layout = wgpuDeviceCreateBindGroupLayout(g_device, &ld);
    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = 1;
    pld.bindGroupLayouts = &g_skin_layout;
    WGPUPipelineLayout layout = wgpuDeviceCreatePipelineLayout(g_device, &pld);
    WGPUShaderSourceWGSL source = WGPU_SHADER_SOURCE_WGSL_INIT;
    source.code = view(kSkinShader);
    WGPUShaderModuleDescriptor md = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    md.nextInChain = &source.chain;
    WGPUShaderModule module = new_module(md);
    compute_later(g_skin_pipeline, layout, module, "skin");
    shaders_after([module, layout] { wgpuShaderModuleRelease(module), wgpuPipelineLayoutRelease(layout); });
    g_mesh = make_buffer(static_cast<std::uint64_t>(kMeshWords) * 4, WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst);
    g_skin_on = g_mesh != nullptr;
}

void hw_group();

void encode_skin(WGPUComputePassEncoder pass, const HwJob &h) {
    hw_group();
    const std::uint32_t offset = h.skin_param * kParamStride;
    wgpuComputePassEncoderSetPipeline(pass, g_skin_pipeline);
    wgpuComputePassEncoderSetBindGroup(pass, 0, g_skin_group, 1, &offset);
    wgpuComputePassEncoderDispatchWorkgroups(pass, std::min(h.items, 1024u), (h.items + 1023) / 1024, 1);
}

void nat_group();
void hw_group() {
    if (g_native) return nat_group();
    if (!g_hw_group_old && g_hw_group) return;
    if (g_hw_group) wgpuBindGroupRelease(g_hw_group);
    WGPUBuffer buffers[7] = {g_vram, g_tables, g_params, g_data, g_clut, g_decoded, g_skinned};
    WGPUBindGroupEntry e[7] = {};
    for (int i = 0; i < 7; ++i) {
        e[i] = WGPU_BIND_GROUP_ENTRY_INIT;
        e[i].binding = static_cast<std::uint32_t>(i);
        e[i].buffer = buffers[i];
        e[i].size = i == 2 ? kParamStride : WGPU_WHOLE_SIZE;
    }
    WGPUBindGroupDescriptor d = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    d.layout = g_hw_layout;
    d.entryCount = 7;
    d.entries = e;
    g_hw_group = wgpuDeviceCreateBindGroup(g_device, &d);
    skin_group();
    g_hw_group_old = false;
}

// Triangles in a row to draw with one call.
struct HwSpan {
    std::uint32_t first, end;
    bool skinned;
};
// A batch's draws in as few calls as they can be. Person by person, what writes z and then the soft edges,
// it was 4,600 calls with a change of pipeline at nearly every one, 30,000 a picture with 700 people, and
// the driver took 20 ms to note them down while the card itself was idle (December 2026). So: everything
// that writes z, what the card shapes first and the weapons after, and then all the soft edges. An edge now
// lies over whoever stands behind it, also when he was drawn later. Within each kind the order stays.
// soft: only what has soft edges, with short stretches between that have none (the shader drops those).
void hw_spans(const std::vector<HwDraw> &draws, bool soft, std::vector<HwSpan> &out) {
    constexpr std::uint32_t kBetween = 3000;
    out.clear();
    for (const bool skinned : {true, false}) {
        bool open = false;
        for (const HwDraw &d : draws) {
            if (d.skinned != skinned || !d.count || (soft && d.look != kHwSoftEdge)) continue;
            if (open && d.first >= out.back().end && d.first - out.back().end <= (soft ? kBetween : 0u)) out.back().end = d.first + d.count;
            else out.push_back({d.first, d.first + d.count, skinned}), open = true;
        }
    }
}

// PS2_GPU_PROFILE: the steps inside a command, each with a pair of times of its own behind those of the commands.
constexpr std::uint32_t kStepFirst = 1792 * 2, kStepMost = 256;  // (a set holds 4,096)
std::vector<std::pair<const char *, std::uint32_t>> g_steps;
bool g_step_on = false;
const WGPUPassTimestampWrites *step_times(const char *name) {
    static WGPUPassTimestampWrites writes[kStepMost];
    if (!g_step_on || g_steps.size() >= kStepMost) return nullptr;
    const auto n = static_cast<std::uint32_t>(g_steps.size());
    writes[n] = WGPU_PASS_TIMESTAMP_WRITES_INIT;
    writes[n].querySet = g_profile_queries;
    writes[n].beginningOfPassWriteIndex = kStepFirst + n * 2;
    writes[n].endOfPassWriteIndex = kStepFirst + n * 2 + 1;
    g_steps.push_back({name, n});
    return &writes[n];
}

// A compute pass for the next step alone, to time it (only while timing).
WGPUCommandEncoder g_step_enc = nullptr;
void step_pass(WGPUComputePassEncoder &pass, const char *name) {
    if (!g_step_on || !g_step_enc) return;
    wgpuComputePassEncoderEnd(pass);
    wgpuComputePassEncoderRelease(pass);
    WGPUComputePassDescriptor one = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
    one.timestampWrites = step_times(name);
    pass = wgpuCommandEncoderBeginComputePass(g_step_enc, &one);
}

// A hardware batch: the memory under it into the textures, the triangles over them, the textures
// back into memory. Returns the compute pass the last of that is in, for what follows. stamp: where
// its two times go in the profile's query set (-1: nowhere).
WGPUComputePassEncoder encode_hw(WGPUCommandEncoder enc, const std::vector<HwJob> &all, const HwJob &h, int stamp = -1) {
    if (!h.joins) hw_targets(h.width, h.whole_height);
    hw_group();
    WGPURenderPassColorAttachment color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    color.view = g_hw_color_view;
    color.loadOp = h.joins ? WGPULoadOp_Load : WGPULoadOp_Clear;
    color.storeOp = WGPUStoreOp_Store;
    WGPURenderPassDepthStencilAttachment depth = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
    depth.view = g_hw_depth_view;
    depth.depthLoadOp = h.joins ? WGPULoadOp_Load : WGPULoadOp_Clear;
    depth.depthStoreOp = WGPUStoreOp_Store;
    depth.depthClearValue = 0.0f;
    WGPUPassTimestampWrites begin = WGPU_PASS_TIMESTAMP_WRITES_INIT, end = WGPU_PASS_TIMESTAMP_WRITES_INIT;
    begin.querySet = end.querySet = g_profile_queries;
    if (stamp >= 0) begin.beginningOfPassWriteIndex = static_cast<std::uint32_t>(stamp), end.endOfPassWriteIndex = static_cast<std::uint32_t>(stamp) + 1;
    WGPURenderPassDescriptor rd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rd.colorAttachmentCount = 1;
    rd.colorAttachments = &color;
    rd.depthStencilAttachment = &depth;
    if (stamp >= 0) rd.timestampWrites = &begin;
    static const bool parts = std::getenv("PS2_GPU_STEPS") != nullptr;  // (the people's own drawing, without carrying the picture back)
    if (parts && stamp >= 0) begin.endOfPassWriteIndex = end.endOfPassWriteIndex, stamp = -1;
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc, &rd);
    const std::uint32_t offset = h.param * kParamStride;
    wgpuRenderPassEncoderSetBindGroup(pass, 0, g_hw_group, 1, &offset);
    if (!h.joins) {
        wgpuRenderPassEncoderSetViewport(pass, 0.0f, 0.0f, static_cast<float>(h.width), static_cast<float>(h.whole_height), 0.0f, 1.0f);
        wgpuRenderPassEncoderSetScissorRect(pass, h.whole[0], h.whole[1], h.whole[2], h.whole[3]);
        wgpuRenderPassEncoderSetPipeline(pass, g_hw_load);
        wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
    }
    wgpuRenderPassEncoderSetViewport(pass, 0.0f, 0.0f, static_cast<float>(h.width), static_cast<float>(h.height), 0.0f, 1.0f);
    wgpuRenderPassEncoderSetScissorRect(pass, h.x, h.y, h.w, h.h);
    if (g_corners) wgpuRenderPassEncoderSetIndexBuffer(pass, g_corners, WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
    WGPURenderPipeline current = nullptr;
    const auto draw = [&](WGPURenderPipeline p, const HwDraw &d) {
        if (p != current) wgpuRenderPassEncoderSetPipeline(pass, current = p);
        if (d.skinned) wgpuRenderPassEncoderDrawIndexed(pass, d.count * 3, 1, d.first * 3, 0, 0);
        else wgpuRenderPassEncoderDraw(pass, d.count * 3, 1, d.first * 3, 0);
    };
    static const bool in_order = std::getenv("PS2_HW_IN_ORDER") != nullptr;  // (person by person, as it was: to compare)
    if (in_order) {
        for (const HwDraw &d : h.draws) {
            draw(hw_pipeline(h.ztst, h.zwrite, false, h.lean), d);
            if (d.look == kHwSoftEdge) draw(hw_pipeline(h.ztst, false, true, h.lean), d);
        }
    } else {
        static std::vector<HwSpan> spans;  // (one thread carries jobs out)
        for (const bool soft : {false, true}) {
            hw_spans(h.draws, soft, spans);
            if (spans.empty()) continue;
            wgpuRenderPassEncoderSetPipeline(pass, hw_pipeline(h.ztst, !soft && h.zwrite, soft, h.lean));
            for (const HwSpan &s : spans)
                if (s.skinned) wgpuRenderPassEncoderDrawIndexed(pass, (s.end - s.first) * 3, 1, s.first * 3, 0, 0);
                else wgpuRenderPassEncoderDraw(pass, (s.end - s.first) * 3, 1, s.first * 3, 0);
            g_hw_calls += spans.size();
        }
    }
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
    WGPUComputePassDescriptor cd = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
    if (stamp >= 0) cd.timestampWrites = &end;
    WGPUComputePassEncoder store = wgpuCommandEncoderBeginComputePass(enc, &cd);
    if (h.joined) return store;
    const std::uint32_t *box = h.joins ? all[h.first].whole : h.whole;
    wgpuComputePassEncoderSetPipeline(store, g_hw_store);
    wgpuComputePassEncoderSetBindGroup(store, 0, g_group, 1, &offset);
    wgpuComputePassEncoderSetBindGroup(store, 1, g_hw_store_group, 0, nullptr);
    wgpuComputePassEncoderDispatchWorkgroups(store, (box[2] + 7) / 8, (box[3] + 7) / 8, 1);
    return store;
}

#include "fx.inl"

void execute(Job &job);
void recycle(Job *job);
void tween_effects(Job &job);
void tween_place(WGPUCommandEncoder enc, Job &job);

void profile_job(Job &job) {
    constexpr std::uint32_t kMax = kStepFirst / 2;
    if (!g_profile_queries) {
        WGPUQuerySetDescriptor qd = WGPU_QUERY_SET_DESCRIPTOR_INIT;
        qd.type = WGPUQueryType_Timestamp;
        qd.count = kMax * 2 + kStepMost * 2;
        g_profile_queries = wgpuDeviceCreateQuerySet(g_device, &qd);
        g_profile_resolve = make_buffer((kMax + kStepMost) * 16, WGPUBufferUsage_QueryResolve | WGPUBufferUsage_CopySrc);
        g_profile_read = make_buffer((kMax + kStepMost) * 16, WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst);
    }
    g_steps.clear();
    g_step_on = true;
    upload_job(job);
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(g_device, nullptr);
    if (job.stage) wgpuCommandEncoderCopyBufferToBuffer(enc, job.stage->buffer, 0, g_data, 0, job.stage_bytes);
    if (job.tween && !job.present) tween_place(enc, job);
    const std::uint32_t n = static_cast<std::uint32_t>(std::min<std::size_t>(job.commands.size(), kMax));
    for (std::uint32_t i = 0; i < job.commands.size(); ++i) {
        const Command &c = job.commands[i];
        if (c.pipeline == kHwBatch) {
            WGPUComputePassEncoder after = encode_hw(enc, job.hw, job.hw[c.x], i < n ? static_cast<int>(i * 2) : -1);
            wgpuComputePassEncoderEnd(after);
            wgpuComputePassEncoderRelease(after);
            continue;
        }
        if (c.pipeline == kFx) {
            if (!fx_ready() || (ps2::settings::upscaler() && !fsr2_ready() && job.fx[c.x].large_w)) continue;
            WGPUComputePassEncoder after = encode_fx(enc, job, job.fx[c.x], c.x, i < n ? static_cast<int>(i * 2) : -1);
            wgpuComputePassEncoderEnd(after);
            wgpuComputePassEncoderRelease(after);
            continue;
        }
        WGPUPassTimestampWrites writes = WGPU_PASS_TIMESTAMP_WRITES_INIT;
        writes.querySet = g_profile_queries;
        writes.beginningOfPassWriteIndex = i * 2;
        writes.endOfPassWriteIndex = i * 2 + 1;
        WGPUComputePassDescriptor cd = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
        if (i < n) cd.timestampWrites = &writes;
        WGPUComputePassEncoder pass = wgpuCommandEncoderBeginComputePass(enc, &cd);
        if (c.pipeline == kHwSkin) {
            encode_skin(pass, job.hw[c.x]);
        } else {
            wgpuComputePassEncoderSetPipeline(pass, c.lean ? g_lean[c.lean] : g_pipelines[c.pipeline]);
            const std::uint32_t offset = c.param * kParamStride;
            wgpuComputePassEncoderSetBindGroup(pass, 0, g_group, 1, &offset);
            wgpuComputePassEncoderDispatchWorkgroups(pass, c.x, c.y, 1);
        }
        wgpuComputePassEncoderEnd(pass);
        wgpuComputePassEncoderRelease(pass);
    }
    if (n) {
        wgpuCommandEncoderResolveQuerySet(enc, g_profile_queries, 0, n * 2, g_profile_resolve, 0);
        wgpuCommandEncoderCopyBufferToBuffer(enc, g_profile_resolve, 0, g_profile_read, 0, n * 16);
        if (const auto steps = static_cast<std::uint32_t>(g_steps.size())) {
            wgpuCommandEncoderResolveQuerySet(enc, g_profile_queries, kStepFirst, steps * 2, g_profile_resolve, kMax * 16);
            wgpuCommandEncoderCopyBufferToBuffer(enc, g_profile_resolve, kMax * 16, g_profile_read, kMax * 16, steps * 16);
        }
    }
    g_step_on = false;
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
    wgpuQueueSubmit(g_queue, 1, &cmd);
    if (job.stage) {
        return_stage(job.stage);
        job.stage = nullptr;
    }
    wgpuCommandBufferRelease(cmd);
    wgpuCommandEncoderRelease(enc);
    if (n) {
        std::atomic<bool> done{false};
        WGPUBufferMapCallbackInfo cb = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
        cb.mode = WGPUCallbackMode_AllowProcessEvents;
        cb.callback = [](WGPUMapAsyncStatus, WGPUStringView, void *flag, void *) { *static_cast<std::atomic<bool> *>(flag) = true; };
        cb.userdata1 = &done;
        wgpuBufferMapAsync(g_profile_read, WGPUMapMode_Read, 0, (kMax + kStepMost) * 16, cb);
        wait_until(done);
        const auto *t = static_cast<const std::uint64_t *>(wgpuBufferGetConstMappedRange(g_profile_read, 0, (kMax + kStepMost) * 16));
        for (const auto &[name, at] : g_steps) std::fprintf(g_profile_out, "%llu - .%s %llu | %llu %llu\n", static_cast<unsigned long long>(job.frame), name, static_cast<unsigned long long>(t[kMax * 2 + at * 2 + 1] - t[kMax * 2 + at * 2]), static_cast<unsigned long long>(t[kMax * 2 + at * 2]), static_cast<unsigned long long>(t[kMax * 2 + at * 2 + 1]));
        std::size_t info = 0;
        for (std::uint32_t i = 0; t && i < n; ++i) {
            while (info < job.info.size() && job.info[info].index < i) ++info;
            std::fprintf(g_profile_out, "%llu %u %s %llu %u %u", static_cast<unsigned long long>(job.frame), i, job.commands[i].pipeline == kHwBatch ? "hw" : job.commands[i].pipeline == kHwSkin ? "skin" : job.commands[i].pipeline == kFx ? "fx" : kEntryPoints[job.commands[i].pipeline],
                         static_cast<unsigned long long>(t[i * 2 + 1] > t[i * 2] ? t[i * 2 + 1] - t[i * 2] : 0), job.commands[i].x, job.commands[i].y);
            if (info < job.info.size() && job.info[info].index == i)
                for (std::uint32_t v : job.info[info].values) std::fprintf(g_profile_out, " %u", v);
            std::fprintf(g_profile_out, " | %llu %llu\n", static_cast<unsigned long long>(t[i * 2]), static_cast<unsigned long long>(t[i * 2 + 1]));   // (when it began and ended)
        }
        wgpuBufferUnmap(g_profile_read);
        std::fflush(g_profile_out);
    }
}

// Uploads, encodes and submits a job; a present job also acquires the swapchain image, blits the
// display buffer into it and presents it.
// The texture FSR's upscale pass draws into, at the picture's size on screen.
bool fsr_target(std::uint32_t width, std::uint32_t height) {
    if (g_fsr_view && g_fsr_width == width && g_fsr_height == height) return true;
    if (g_fsr_group) wgpuBindGroupRelease(g_fsr_group);
    if (g_fsr_view) wgpuTextureViewRelease(g_fsr_view);
    if (g_fsr_texture) wgpuTextureRelease(g_fsr_texture);
    g_fsr_group = nullptr;
    g_fsr_view = nullptr;
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
    td.dimension = WGPUTextureDimension_2D;
    td.size = {width, height, 1};
    td.format = WGPUTextureFormat_RGBA16Float;
    td.mipLevelCount = 1;
    td.sampleCount = 1;
    g_fsr_texture = wgpuDeviceCreateTexture(g_device, &td);
    if (!g_fsr_texture) return false;
    g_fsr_view = wgpuTextureCreateView(g_fsr_texture, nullptr);
    WGPUBindGroupEntry be[3] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
    be[0].binding = 1;
    be[0].buffer = g_blit_params;
    be[0].size = 32;
    be[1].binding = 2;
    be[1].buffer = g_overlay;
    be[1].size = WGPU_WHOLE_SIZE;
    be[2].binding = 3;
    be[2].textureView = g_fsr_view;
    WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bd.layout = g_fsr_layout;
    bd.entryCount = 3;
    bd.entries = be;
    g_fsr_group = wgpuDeviceCreateBindGroup(g_device, &bd);
    g_fsr_width = width;
    g_fsr_height = height;
    return g_fsr_view && g_fsr_group;
}

// Draws the picture (the blit parameters already in g_blit_params) into a width x height target,
// centred with bars where the shapes differ. With FSR on (parameter 7 bit 1) and a picture smaller
// than its place on screen in both directions: upscale into the FSR texture, then sharpen from it.
void encode_picture(WGPUCommandEncoder enc, WGPUTextureView target, float w, float h, bool widescreen, const std::uint32_t *blit) {
    const float aspect = widescreen ? 16.0f / 9.0f : 4.0f / 3.0f;
    const float vw = std::min(w, h * aspect), vh = vw / aspect;
    const bool fsr = (blit[7] & 2u) && g_fsr_easu && g_fsr_rcas && blit[5] && blit[6] && blit[0] <= blit[5] && blit[1] <= blit[6] && fsr_target(blit[5], blit[6]);
    if (fsr) {
        WGPURenderPassColorAttachment color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        color.view = g_fsr_view;
        color.loadOp = WGPULoadOp_Clear;
        color.storeOp = WGPUStoreOp_Store;
        color.clearValue = WGPUColor{0.0, 0.0, 0.0, 1.0};
        WGPURenderPassDescriptor rd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        rd.colorAttachmentCount = 1;
        rd.colorAttachments = &color;
        WGPURenderPassEncoder rp = wgpuCommandEncoderBeginRenderPass(enc, &rd);
        wgpuRenderPassEncoderSetPipeline(rp, g_fsr_easu);
        wgpuRenderPassEncoderSetBindGroup(rp, 0, g_blit_group, 0, nullptr);
        wgpuRenderPassEncoderDraw(rp, 3, 1, 0, 0);
        wgpuRenderPassEncoderEnd(rp);
        wgpuRenderPassEncoderRelease(rp);
    }
    WGPURenderPassColorAttachment color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    color.view = target;
    color.loadOp = WGPULoadOp_Clear;
    color.storeOp = WGPUStoreOp_Store;
    color.clearValue = WGPUColor{0.0, 0.0, 0.0, 1.0};
    WGPURenderPassDescriptor rd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rd.colorAttachmentCount = 1;
    rd.colorAttachments = &color;
    WGPURenderPassEncoder rp = wgpuCommandEncoderBeginRenderPass(enc, &rd);
    wgpuRenderPassEncoderSetViewport(rp, (w - vw) * 0.5f, (h - vh) * 0.5f, vw, vh, 0.0f, 1.0f);
    wgpuRenderPassEncoderSetPipeline(rp, fsr ? g_fsr_rcas : g_blit);
    wgpuRenderPassEncoderSetBindGroup(rp, 0, fsr ? g_fsr_group : g_blit_group, 0, nullptr);
    wgpuRenderPassEncoderDraw(rp, 3, 1, 0, 0);
    wgpuRenderPassEncoderEnd(rp);
    wgpuRenderPassEncoderRelease(rp);
}

// PS2_BLIT_DUMP=<frame>,<width>,<height>,<file>: once, at that frame, the picture as a window of
// that size would show it (FSR included), written as a binary PPM. A test aid: the window itself
// cannot be read back, and need not be that size.
void dump_picture(const Job &job) {
    // PS2_BLIT_DUMP_MORE=<count>,<step>[,<burst>]: that many pictures, <step> frames apart (with a burst, every
    // <burst> of them one frame apart and <step> from burst to burst); the later ones are <file>.1, .2 ...
    static const int burst = [] { const char *e = std::getenv("PS2_BLIT_DUMP_MORE"); int n = 0, step = 0, b = 1; if (e) std::sscanf(e, "%d,%d,%d", &n, &step, &b); return std::max(b, 1); }();
    static int taken = 0;
    static const int count = [] { const char *e = std::getenv("PS2_BLIT_DUMP_MORE"); return e ? std::max(std::atoi(e), 1) : 1; }();
    static const int apart = [] { const char *e = std::getenv("PS2_BLIT_DUMP_MORE"); const char *c = e ? std::strchr(e, ',') : nullptr; return c ? std::max(std::atoi(c + 1), 1) : 1; }();
    static const bool each = std::getenv("PS2_BLIT_DUMP_EACH") != nullptr;  // (one after the other: every picture shown, those in between too)
    const bool done = taken >= count;
    static const char *spec = std::getenv("PS2_BLIT_DUMP");
    unsigned long long frame = 0;
    unsigned w = 0, h = 0;
    char path[528] = {};
    if (done || !spec || std::sscanf(spec, "%llu,%u,%u,%511s", &frame, &w, &h, path) != 4 || job.frame < frame + (each ? 0ull : static_cast<unsigned long long>(taken / burst * apart + taken % burst)) || !w || !h || !g_blit) return;
    if (taken) std::snprintf(path + std::strlen(path), 12, ".%d", taken);
    ++taken;
    std::uint32_t blit[8];
    std::memcpy(blit, job.shown.blit, sizeof blit);
    const float aspect = job.shown.widescreen ? 16.0f / 9.0f : 4.0f / 3.0f;
    const float vw = std::min(static_cast<float>(w), static_cast<float>(h) * aspect), vh = vw / aspect;
    blit[5] = static_cast<std::uint32_t>(vw);
    blit[6] = static_cast<std::uint32_t>(vh);
    {
        std::lock_guard<std::mutex> lock(g_overlay_mutex);
        if (g_overlay_on) blit[7] |= 0x100u | g_overlay_times << 12;
    }
    wgpuQueueWriteBuffer(g_queue, g_blit_params, 0, blit, sizeof blit);
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc;
    td.dimension = WGPUTextureDimension_2D;
    td.size = {w, h, 1};
    td.format = g_surface_format;
    td.mipLevelCount = 1;
    td.sampleCount = 1;
    WGPUTexture texture = wgpuDeviceCreateTexture(g_device, &td);
    WGPUTextureView target = wgpuTextureCreateView(texture, nullptr);
    const std::uint32_t row = (w * 4 + 255u) & ~255u;
    WGPUBuffer buffer = make_buffer(static_cast<std::uint64_t>(row) * h, WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst);
    if (const char *times = std::getenv("PS2_BLIT_TIME")) {  // what the picture's passes cost: <n> of them in one submit, timed to completion
        const int n = std::clamp(std::atoi(times), 1, 1000);
        wgpuDevicePoll(g_device, true, nullptr);  // (what was submitted before is out of the way)
        WGPUCommandEncoder many = wgpuDeviceCreateCommandEncoder(g_device, nullptr);
        for (int i = 0; i < n; ++i) encode_picture(many, target, static_cast<float>(w), static_cast<float>(h), job.shown.widescreen, blit);
        WGPUCommandBuffer batch = wgpuCommandEncoderFinish(many, nullptr);
        const auto t0 = std::chrono::steady_clock::now();
        wgpuQueueSubmit(g_queue, 1, &batch);
        wgpuDevicePoll(g_device, true, nullptr);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        wgpuCommandBufferRelease(batch);
        wgpuCommandEncoderRelease(many);
        std::fprintf(stderr, "[gpu] the picture's passes at %ux%u: %.3f ms each (%d timed)\n", w, h, ms / n, n);
    }
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(g_device, nullptr);
    encode_picture(enc, target, static_cast<float>(w), static_cast<float>(h), job.shown.widescreen, blit);
    WGPUTexelCopyTextureInfo from = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    from.texture = texture;
    WGPUTexelCopyBufferInfo to = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    to.buffer = buffer;
    to.layout.bytesPerRow = row;
    to.layout.rowsPerImage = h;
    const WGPUExtent3D size{w, h, 1};
    wgpuCommandEncoderCopyTextureToBuffer(enc, &from, &to, &size);
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
    wgpuQueueSubmit(g_queue, 1, &cmd);
    wgpuCommandBufferRelease(cmd);
    wgpuCommandEncoderRelease(enc);
    static std::atomic<int> mapped{0};
    mapped = 0;
    WGPUBufferMapCallbackInfo cb = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    cb.mode = WGPUCallbackMode_AllowProcessEvents;
    cb.callback = [](WGPUMapAsyncStatus status, WGPUStringView, void *, void *) { mapped.store(status == WGPUMapAsyncStatus_Success ? 1 : -1); };
    wgpuBufferMapAsync(buffer, WGPUMapMode_Read, 0, static_cast<std::uint64_t>(row) * h, cb);
    while (!mapped.load()) wgpuDevicePoll(g_device, true, nullptr);
    const auto *pixels = mapped.load() == 1 ? static_cast<const std::uint8_t *>(wgpuBufferGetConstMappedRange(buffer, 0, static_cast<std::uint64_t>(row) * h)) : nullptr;
    if (std::FILE *out = pixels ? std::fopen(path, "wb") : nullptr) {
        std::fprintf(out, "P6\n%u %u\n255\n", w, h);
        const bool bgr = g_surface_format == WGPUTextureFormat_BGRA8Unorm || g_surface_format == WGPUTextureFormat_BGRA8UnormSrgb;
        std::vector<std::uint8_t> line(static_cast<std::size_t>(w) * 3);
        for (unsigned y = 0; y < h; ++y) {
            const std::uint8_t *p = pixels + static_cast<std::size_t>(y) * row;
            for (unsigned x = 0; x < w; ++x) {
                line[x * 3] = p[x * 4 + (bgr ? 2 : 0)];
                line[x * 3 + 1] = p[x * 4 + 1];
                line[x * 3 + 2] = p[x * 4 + (bgr ? 0 : 2)];
            }
            std::fwrite(line.data(), 1, line.size(), out);
        }
        std::fclose(out);
        std::fprintf(stderr, "[gpu] frame %llu as a %ux%u window shows it (%ux%u picture, FSR %s) written to %s, moment %.3f\n", static_cast<unsigned long long>(job.frame), w, h, blit[0], blit[1],
                     (blit[7] & 2u) && blit[0] <= blit[5] && blit[1] <= blit[6] ? "on" : "off", path, g_tween_shown);
    }
    if (pixels) wgpuBufferUnmap(buffer);
    wgpuBufferRelease(buffer);
    wgpuTextureViewRelease(target);
    wgpuTextureRelease(texture);
}

void nat_send(Job &job);
void nat_encode(WGPUCommandEncoder enc, const HwJob &h);
void nat_encode_copy(WGPUCommandEncoder enc, const std::uint32_t *p);
void nat_encode_mend(WGPUCommandEncoder enc, const std::uint32_t *p, std::uint32_t param);
void nat_show(const Job &job);
void nat_keep(WGPUCommandEncoder enc, const Job &job);
void execute(Job &job) {
    WaitTimer submit_timer(kWaitSubmit);
    const TimeInto handing{g_handing_ns};
    if (job.profile) {
        profile_job(job);
        return;
    }
    const auto job_began = std::chrono::steady_clock::now();
    // (PS2_GS_STATS: the phases of this function, a line every 300 jobs)
    static double phase_ms[6] = {};
    static std::uint64_t phase_jobs = 0;
    auto phase_at = std::chrono::steady_clock::now();
    const auto phase = [&](int which) {
        const auto now = std::chrono::steady_clock::now();
        phase_ms[which] += std::chrono::duration<double, std::milli>(now - phase_at).count();
        phase_at = now;
    };
    if (job.tween && !job.present) tween_effects(job);
    if (g_native) nat_send(job);
    upload_job(job);
    phase(0);
    if (g_query_ready) {
        const void *mapped = wgpuBufferGetConstMappedRange(g_query_read, 0, 16);
        if (mapped) {
            std::uint64_t t[2];
            std::memcpy(t, mapped, sizeof t);
            if (t[1] > t[0]) {
                static std::uint64_t counted = 0;
                g_gpu_ns += (t[1] - t[0]) * (g_total_passes - counted);
                counted = g_total_passes;
                g_measured_ns += t[1] - t[0];
                g_pass_ns_window += t[1] - t[0];
                ++g_pass_window;
                ++g_measured;
            }
        }
        wgpuBufferUnmap(g_query_read);
        g_query_ready = false;
        g_query_pending = false;
    }
    const bool measure = g_timestamps && !g_query_pending;
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(g_device, nullptr);
    if (job.stage) wgpuCommandEncoderCopyBufferToBuffer(enc, job.stage->buffer, 0, g_data, 0, job.stage_bytes);
    if (job.tween && !job.present) tween_place(enc, job);
    WGPUPassTimestampWrites writes = WGPU_PASS_TIMESTAMP_WRITES_INIT;
    writes.querySet = g_queries;
    writes.beginningOfPassWriteIndex = 0;
    WGPUComputePassDescriptor cd = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
    if (measure) cd.timestampWrites = &writes;
    WGPUComputePassEncoder pass = wgpuCommandEncoderBeginComputePass(enc, &cd);
    Pipeline current = kPipelines;
    ++g_submits;
    ++g_total_passes;
    // PS2_GPU_SKIP_RASTER=1: drop raster dispatches (probe: GPU raster cost vs everything else).
    static const bool skip_raster = std::getenv("PS2_GPU_SKIP_RASTER") != nullptr;
    // PS2_GPU_SKIP_CLUT=1: drop CLUT loads (probe: wrong colours, shows what the loads cost).
    static const bool skip_clut = std::getenv("PS2_GPU_SKIP_CLUT") != nullptr;
    // PS2_GPU_SPLIT_RASTER=1: every raster dispatch in its own compute pass (probe).
    static const bool split_raster = std::getenv("PS2_GPU_SPLIT_RASTER") != nullptr;
    for (const Command &c : job.commands) {
        ++g_dispatches[c.pipeline];
        if (c.pipeline == kRaster && (skip_raster || c.leave)) continue;
        if (c.pipeline == kLoadClut && skip_clut) continue;
        if (c.pipeline == kMend && c.leave) continue;
        if (c.pipeline == kRaster && split_raster) {
            wgpuComputePassEncoderEnd(pass);
            wgpuComputePassEncoderRelease(pass);
            WGPUComputePassDescriptor plain = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
            pass = wgpuCommandEncoderBeginComputePass(enc, &plain);
            current = kPipelines;
        }
        if (c.pipeline == kNatCopy || (g_native && c.pipeline == kMend)) {
            wgpuComputePassEncoderEnd(pass);
            wgpuComputePassEncoderRelease(pass);
            if (c.pipeline == kMend) nat_encode_mend(enc, job.params[c.param].data(), c.param);
            else nat_encode_copy(enc, job.params[c.param].data());
            WGPUComputePassDescriptor plain = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
            pass = wgpuCommandEncoderBeginComputePass(enc, &plain);
            current = kPipelines;
            continue;
        }
        if (c.pipeline == kHwSkin) {
            if (!job.hw[c.x].leave) encode_skin(pass, job.hw[c.x]);
            current = kPipelines;
            continue;
        }
        if (c.pipeline == kHwBatch) {
            if (skip_raster || job.hw[c.x].leave) continue;
            wgpuComputePassEncoderEnd(pass);
            wgpuComputePassEncoderRelease(pass);
            if (g_native) {
                nat_encode(enc, job.hw[c.x]);
                WGPUComputePassDescriptor plain = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
                pass = wgpuCommandEncoderBeginComputePass(enc, &plain);
            } else {
                pass = encode_hw(enc, job.hw, job.hw[c.x]);
            }
            current = kPipelines;
            continue;
        }
        if (c.pipeline == kFx) {
            if (!fx_ready() || (ps2::settings::upscaler() && !fsr2_ready() && job.fx[c.x].large_w)) continue;
            wgpuComputePassEncoderEnd(pass);
            wgpuComputePassEncoderRelease(pass);
            pass = encode_fx(enc, job, job.fx[c.x], c.x);
            current = kPipelines;
            continue;
        }
        if (c.pipeline != current || c.pipeline == kRaster) {
            wgpuComputePassEncoderSetPipeline(pass, c.lean ? g_lean[c.lean] : g_pipelines[c.pipeline]);
            current = c.pipeline;
        }
        const std::uint32_t offset = c.param * kParamStride;
        wgpuComputePassEncoderSetBindGroup(pass, 0, g_group, 1, &offset);
        wgpuComputePassEncoderDispatchWorkgroups(pass, c.x, c.y, 1);
    }
    wgpuComputePassEncoderEnd(pass);
    wgpuComputePassEncoderRelease(pass);
    if (measure) {  // (from the first pass to here: the soldiers and the effects are passes of their own)
        WGPUPassTimestampWrites last = WGPU_PASS_TIMESTAMP_WRITES_INIT;
        last.querySet = g_queries;
        last.endOfPassWriteIndex = 1;
        WGPUComputePassDescriptor none = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
        none.timestampWrites = &last;
        WGPUComputePassEncoder end = wgpuCommandEncoderBeginComputePass(enc, &none);
        wgpuComputePassEncoderEnd(end);
        wgpuComputePassEncoderRelease(end);
        wgpuCommandEncoderResolveQuerySet(enc, g_queries, 0, 2, g_query_resolve, 0);
        wgpuCommandEncoderCopyBufferToBuffer(enc, g_query_resolve, 0, g_query_read, 0, 16);
    }
    WGPUSurfaceTexture st = WGPU_SURFACE_TEXTURE_INIT;
    WGPUTextureView target = nullptr;
    if (job.present) {
        std::uint32_t overlay_on;
        {
            std::lock_guard<std::mutex> lock(g_overlay_mutex);
            if (g_overlay_dirty && g_overlay && !g_overlay_pixels.empty())
                wgpuQueueWriteBuffer(g_queue, g_overlay, 0, g_overlay_pixels.data(), g_overlay_pixels.size() * 4);
            g_overlay_dirty = false;
            overlay_on = g_overlay_on ? 0x100u | g_overlay_times << 12 : 0u;
        }
        std::uint32_t blit[8];
        std::memcpy(blit, job.shown.blit, sizeof blit);
        blit[7] |= overlay_on;
        wgpuQueueWriteBuffer(g_queue, g_blit_params, 0, blit, sizeof blit);
        {
            WaitTimer timer(kWaitAcquire);
            const TimeInto screen{g_screen_ns};
            wgpuSurfaceGetCurrentTexture(g_surface, &st);
        }
        if (st.status == WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal || st.status == WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal) {
            target = wgpuTextureCreateView(st.texture, nullptr);
        } else {
            // Submit the frame's work without the blit; the GS thread reconfigures the surface.
            if (st.texture) wgpuTextureRelease(st.texture);
            st.texture = nullptr;
            g_surface_lost = true;
        }
    }
    if (g_native && job.present) nat_show(job);
    if (target) encode_picture(enc, target, job.shown.width, job.shown.height, job.shown.widescreen, job.shown.blit);
    if (g_native && job.present && job.shown.blit[4] && g_tween_shown >= 1.0f) nat_keep(enc, job);
    phase(1);
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
    phase(2);
    wgpuQueueSubmit(g_queue, 1, &cmd);
    phase(3);
    if (job.stage) {
        return_stage(job.stage);
        job.stage = nullptr;
    }
    wgpuCommandBufferRelease(cmd);
    wgpuCommandEncoderRelease(enc);
    if (measure) {
        g_query_pending = true;
        WGPUBufferMapCallbackInfo cb = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
        cb.mode = WGPUCallbackMode_AllowProcessEvents;
        cb.callback = [](WGPUMapAsyncStatus status, WGPUStringView, void *, void *) {
            if (status == WGPUMapAsyncStatus_Success) g_query_ready = true;
            else g_query_pending = false;
        };
        wgpuBufferMapAsync(g_query_read, WGPUMapMode_Read, 0, 16, cb);
    }
    if (target) {
        if (gs_stats_on()) {
#ifndef __EMSCRIPTEN__
            wgpuDevicePoll(g_device, false, nullptr);
#endif
            auto *done = new GpuDone{std::chrono::steady_clock::now()};
            WGPUQueueWorkDoneCallbackInfo wcb = WGPU_QUEUE_WORK_DONE_CALLBACK_INFO_INIT;
            wcb.mode = WGPUCallbackMode_AllowProcessEvents;
            wcb.callback = [](WGPUQueueWorkDoneStatus, WGPUStringView, void *p, void *) {
                auto *d = static_cast<GpuDone *>(p);
                g_gpu_done_ns += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - d->submitted).count());
                ++g_gpu_done;
                delete d;
            };
            wcb.userdata1 = done;
            wgpuQueueOnSubmittedWorkDone(g_queue, wcb);
        }
#ifndef __EMSCRIPTEN__
        {
            WaitTimer timer(kWaitPresent);
            const TimeInto screen{g_screen_ns};
            wgpuSurfacePresent(g_surface);
        }
        note_frame_time(1, static_cast<std::uint32_t>(job.frame), 0);
#endif
        wgpuTextureViewRelease(target);
        wgpuTextureRelease(st.texture);
    }
    phase(4);
#ifdef __EMSCRIPTEN__
    wgpuInstanceProcessEvents(g_instance);
#else
    wgpuDevicePoll(g_device, false, nullptr);
#endif
    phase(5);
    if (job.present && hitch_log_ms() > 0.0) {
        static auto last = std::chrono::steady_clock::now();
        static auto began = last;
        const auto now = std::chrono::steady_clock::now();
        const double gap = std::chrono::duration<double, std::milli>(now - last).count();
        if (gap > hitch_log_ms() && now - began > std::chrono::seconds(2))
            std::fprintf(stderr, "[hitch] frame %llu: picture %.1f ms after the one before (this job took %.1f ms here, %.1f MB of primitive data)\n",
                         static_cast<unsigned long long>(job.frame), gap, std::chrono::duration<double, std::milli>(now - job_began).count(), static_cast<double>(job.stage_bytes_done) / 1048576.0);
        last = now;
    }
    if (job.present) dump_picture(job);
    if (job.present) fx_rest();
    if (gs_stats_on() && ++phase_jobs % 300 == 0) {
        std::fprintf(stderr, "[gs-submit] per job: upload %.2f ms, encode %.2f, finish %.2f, submit %.2f, present and the rest %.2f, poll %.2f\n",
                     phase_ms[0] / 300, phase_ms[1] / 300, phase_ms[2] / 300, phase_ms[3] / 300, phase_ms[4] / 300, phase_ms[5] / 300);
        for (double &ms : phase_ms) ms = 0;
    }
}

std::vector<Job *> g_free_jobs;
std::vector<TweenStore *> g_tween_stores;  // (tween.inl) free ones

Job *take_job() {
    {
        std::lock_guard<std::mutex> lock(g_pool_mutex);
        if (!g_free_jobs.empty()) {
            Job *job = g_free_jobs.back();
            g_free_jobs.pop_back();
            return job;
        }
    }
    return new Job;
}

void recycle(Job *job) {
    job->commands.clear();
    job->params.clear();
    job->info.clear();
    job->hw.clear();
    job->fx.clear();
    job->mesh_writes.clear();
    job->mesh_data.clear();
    job->nat_puts.clear(), job->nat_pixels.clear();
    if (job->nat_pixels.capacity() > (1u << 20)) std::vector<std::uint32_t>().swap(job->nat_pixels);  // (a battle's first picture sends a hundred textures, and no other does)
    job->arena.clear();
    job->cache_writes.clear();
    job->cache_data.clear();
    job->present = job->profile = false;
    job->tween = job->ends = job->whole = job->laid = false;
    job->from.clear(), job->moves.clear(), job->remakes.clear(), job->spoilt.clear(), job->mends.clear();
    job->move_count = job->remake_count = 0;
    TweenStore *const store = std::exchange(job->store, nullptr);
    job->bins.clear();
    job->tail.clear();
    for (PrimChunk *chunk : job->chunks) chunk->used = 0;
    for (PrimChunk *chunk : job->vchunks) chunk->used = 0;
    std::lock_guard<std::mutex> lock(g_pool_mutex);
    if (store) g_tween_stores.push_back(store);
    g_free_chunks.insert(g_free_chunks.end(), job->chunks.begin(), job->chunks.end());
    g_free_chunks.insert(g_free_chunks.end(), job->vchunks.begin(), job->vchunks.end());
    job->chunks.clear();
    job->vchunks.clear();
    g_free_jobs.push_back(job);
}

// --- GPU thread ---------------------------------------------------------------------------------
// Tile binning, uploads, command encoding, queue submit, swapchain acquire and present run on this
// thread, so the GS thread only parses GIF data and builds batches. Messages are handled in order,
// which puts a job's bins ahead of its submit. Every other wgpu call the GS thread makes (readbacks,
// state loads, surface configuration) is preceded by drain().
//   PS2_GPU_THREAD=0  run everything on the GS thread instead
//   PS2_GPU_QUEUE=n   submits the GS thread may run ahead (default 1: it builds the next frame while
//                     this thread finishes the previous one, and waits if it gets further ahead)
struct GpuThread {
    struct Message {
        BinJob bin;
        Job *job = nullptr;  // null: bin
        bool forget = false;  // no more FRAME RATE: the last picture's memory is let go (tween.inl)
    };
    std::mutex mutex;
    std::condition_variable wake, changed;  // changed: a submit finished, or the queue ran empty
    std::deque<Message> queue;
    int submits = 0, limit = 2;    // submit jobs posted and not finished / allowed
    bool busy = false;             // handling a message
    // A second thread for the uploads and submits (PS2_GPU_SPLIT=0: this thread does them too):
    // jobs whose bins are done wait here, in order, and binning carries on with the next job's.
    // (No gain while the GS thread was the limit; with that relieved, 52 -> 62 fps in the heaviest
    // second of a 300-soldier scene.)
    bool split = true, submitting = false;
    std::deque<Job *> ready;
    std::condition_variable wake_submit;
    std::atomic<bool> settle{false};  // everything is to be done now, pictures kept for later moments too (tween.inl)
    bool keeping = false;             // there are such
    bool idle() const { return queue.empty() && !busy && ready.empty() && !submitting && !keeping; }
    std::uint32_t unsignaled = 0;  // GS thread only: primitives posted since the last wake-up
};
GpuThread *g_thread = nullptr;  // never freed: the thread is detached and outlives static destruction
constexpr std::uint32_t kWakePrims = 2048;

#include "tween.inl"

void gpu_thread_main() {
    queue::role() = queue::Role::Worker;  // (its waits are not the emulation thread's)
    GpuThread &t = *g_thread;
    std::unique_lock<std::mutex> lock(t.mutex);
    for (;;) {
        t.wake.wait(lock, [&] { return !t.queue.empty(); });
        const GpuThread::Message m = t.queue.front();
        t.queue.pop_front();
        t.busy = true;
        lock.unlock();
        if (m.job) {
            take_bins(*m.job);
            if (!t.split) {
                execute(*m.job);
                recycle(m.job);
            }
        } else if (m.forget) {
            tween_forget();
        } else if (m.bin.hw) {
            copy_hw(m.bin);
        } else {
            bin_batch(m.bin);
        }
        lock.lock();
        t.busy = false;
        if (m.job && t.split) {
            if (m.job->tween) m.job->arrived = tween_now();
            t.ready.push_back(m.job);
            t.wake_submit.notify_one();
            continue;
        }
        if (m.job) --t.submits;
        if (m.job || t.queue.empty()) t.changed.notify_all();
    }
}

void submit_thread_main() {
    set_thread_class(ThreadClass::background);
    GpuThread &t = *g_thread;
    std::unique_lock<std::mutex> lock(t.mutex);
    for (;;) {
        t.wake_submit.wait(lock, [&] { return !t.ready.empty() || (t.settle.load() && t.keeping); });
        t.submitting = true;
        if (t.ready.empty()) {
            lock.unlock();
            tween_settle();
            lock.lock();
            t.submitting = t.keeping = false;
            t.changed.notify_all();
            continue;
        }
        Job *job = t.ready.front();
        t.ready.pop_front();
        const bool counts = !job->tween || job->present;
        lock.unlock();
        if (job->tween) {
            tween_job(job);
        } else {
            execute(*job);
            recycle(job);
        }
        lock.lock();
        t.submitting = false;
        t.keeping = !g_clock.kept.empty();
        if (counts) --t.submits;
        t.changed.notify_all();
    }
}

void start_gpu_thread() {
#ifndef __EMSCRIPTEN__
    if (g_thread) return;
    const char *on = std::getenv("PS2_GPU_THREAD");
    if (on && std::atoi(on) == 0) return;
    auto *t = new GpuThread;
    if (const char *n = std::getenv("PS2_GPU_QUEUE")) t->limit = std::clamp(std::atoi(n), 1, 8);
    if (const char *n = std::getenv("PS2_GPU_SPLIT")) t->split = std::atoi(n) != 0;
    g_thread = t;
    std::thread(gpu_thread_main).detach();
    if (t->split) std::thread(submit_thread_main).detach();
    std::fprintf(stderr, "[gpu] tile binning, uploads and present on their own thread (%d submit%s ahead)\n", t->limit, t->limit == 1 ? "" : "s");
#else
    (void)&gpu_thread_main;  // browsers: everything stays on the calling thread
#endif
}

void post_bin(const BinJob &bin) {
    if (!g_thread) {
        if (bin.hw) copy_hw(bin);
        else bin_batch(bin);
        return;
    }
    GpuThread &t = *g_thread;
    {
        std::lock_guard<std::mutex> lock(t.mutex);
        t.queue.push_back({bin, nullptr});
    }
    // Small batches ride along with the next big one or with the submit: the thread takes whatever
    // is queued once it is awake, and a wake-up per batch costs more than it saves.
    if ((t.unsignaled += bin.prims) >= kWakePrims) {
        t.unsignaled = 0;
        t.wake.notify_one();
    }
}

void post_submit(Job *job) {
    if (!g_thread) {
        take_bins(*job);
        execute(*job);
        recycle(job);
        return;
    }
    GpuThread &t = *g_thread;
    {
        std::unique_lock<std::mutex> lock(t.mutex);
        const bool counts = !job->tween || job->present;  // (a picture's jobs wait for the moment it is shown)
        if (counts && t.submits >= t.limit) {
            WaitTimer timer(kWaitQueue);
            const TimeInto room{g_room_ns};
            t.changed.wait(lock, [&] { return t.submits < t.limit; });
        }
        if (counts) ++t.submits;
        t.queue.push_back({BinJob{}, job});
    }
    t.unsignaled = 0;
    t.wake.notify_one();
}

// Waits until the GPU thread has handled everything posted to it (every submitted job is in the
// GPU queue). timeout_ms >= 0 gives up after that long.
void drain(int timeout_ms = -1) {
    if (!g_thread) return;
    GpuThread &t = *g_thread;
    std::unique_lock<std::mutex> lock(t.mutex);
    if (t.idle()) return;
    WaitTimer timer(kWaitDrain);
    t.settle = true;
    g_tween_whole = false;  // (what is drawn from here on is a part of a picture)
    t.wake.notify_one();
    t.wake_submit.notify_one();
    const auto idle = [&] { return t.idle(); };
    if (timeout_ms < 0) t.changed.wait(lock, idle);
    else t.changed.wait_for(lock, std::chrono::milliseconds(timeout_ms), idle);
    t.settle = false;
}

std::uint32_t g_nat_shown = 0;
void nat_next_job();
void submit(const PresentInfo *present, bool ends) {
    if (g_commands.empty() && !present && g_cache_writes.empty() && !ends) return;
    if (gs_stats_on()) note_submit(reinterpret_cast<std::uintptr_t>(__builtin_return_address(0)));
    if (g_batch.count) emit_all();  // its records live in a chunk that leaves with this job
    Job *job = take_job();
    job->frame = frame_count();
    job->profile = !g_native && g_profile_out && !present && g_timestamps && job->frame >= g_profile_from && job->frame < g_profile_to;
    job->present = present != nullptr;
    job->tween = g_tween;
    if (g_tween) job->picture = g_tween_picture, job->frame_buffer = g_picture, job->whole = g_tween_whole, job->ends = ends, job->uses = 1;
    if (ends) job->spoilt = g_tween_spoilt;
    std::swap(job->mends, g_tween_mends);
    if (present) job->shown = *present;
    std::swap(job->commands, g_commands);
    g_sent.clear();
    std::swap(job->params, g_param_records);
    std::swap(job->info, g_command_info);
    std::swap(job->arena, g_arena);
    std::swap(job->chunks, g_chunks);
    std::swap(job->vchunks, g_vchunks);
    std::swap(job->hw, g_hw_jobs);
    static const bool fx_log = std::getenv("PS2_FX_LOG") != nullptr;
    if (fx_log && job->fx.empty() && g_fx_jobs.empty() && !job->hw.empty()) std::fprintf(stderr, "[fx] frame %llu: %zu batches of people left before the end of the picture (%u palettes, %u vertices)\n", static_cast<unsigned long long>(job->frame), job->hw.size(), g_clut_loads, g_skinned_used);
    std::swap(job->fx, g_fx_jobs);
    g_fx_hw_seen = 0;
    std::swap(job->mesh_writes, g_mesh_writes);
    std::swap(job->mesh_data, g_mesh_data);
    if (g_native) std::swap(job->nat_puts, g_nat_puts), std::swap(job->nat_pixels, g_nat_pixels), job->nat_shown = g_nat_shown, nat_next_job();
    job->skinned = std::exchange(g_skinned_used, 0u);
    g_corners_used = 0;
    std::swap(job->cache_writes, g_cache_writes);
    std::swap(job->cache_data, g_cache_data);
    ++g_serial;
    if (!g_tween || ends) g_picture_serial = g_serial;
    g_decoded_used = 0;
    g_clut_loads = 0;
    g_clut_floor = g_clut_slot;
    post_submit(job);
}

void read_back(WGPUBuffer source, std::uint64_t bytes, void *out, std::uint64_t offset = 0) {
    drain();
    // Made at the first read-back, at the size it needs (most games never read the picture back;
    // made up front it held 4 MB x scale squared of memory for nothing).
    static std::uint64_t capacity = 0;
    if (bytes > capacity) {
        if (g_readback) wgpuBufferRelease(g_readback);
        capacity = std::max<std::uint64_t>(bytes, 4u << 20);
        g_readback = make_buffer(capacity, WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst);
    }
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(g_device, nullptr);
    wgpuCommandEncoderCopyBufferToBuffer(enc, source, offset, g_readback, 0, bytes);
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
    wgpuQueueSubmit(g_queue, 1, &cmd);
    wgpuCommandBufferRelease(cmd);
    wgpuCommandEncoderRelease(enc);
    std::atomic<bool> done{false};
    WGPUBufferMapCallbackInfo cb = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    cb.mode = WGPUCallbackMode_AllowProcessEvents;
    cb.callback = [](WGPUMapAsyncStatus status, WGPUStringView, void *flag, void *) {
        if (status != WGPUMapAsyncStatus_Success) std::fprintf(stderr, "[gpu] map failed %d\n", static_cast<int>(status));
        *static_cast<std::atomic<bool> *>(flag) = true;
    };
    cb.userdata1 = &done;
    wgpuBufferMapAsync(g_readback, WGPUMapMode_Read, 0, bytes, cb);
    wait_until(done);
    const void *mapped = wgpuBufferGetConstMappedRange(g_readback, 0, bytes);
    if (mapped) std::memcpy(out, mapped, bytes);
    wgpuBufferUnmap(g_readback);
}

std::uint32_t make_setup(const State &st, std::uint64_t attr, std::uint32_t *w) {
    const Context &c = st.ctx[(attr >> 9) & 1u];
    std::uint32_t flags = 0;
    if (attr & 0x8u) flags |= 1u;
    if (attr & 0x10u) flags |= 2u;
    if (attr & 0x20u) flags |= 4u;
    if (attr & 0x40u) flags |= 8u;
    if (attr & 0x100u) flags |= 16u;
    if ((c.zbuf >> 32) & 1u) flags |= 32u;
    if (c.test & 1u) flags |= 64u;
    if ((c.test >> 14) & 1u) flags |= 128u;
    if ((c.test >> 15) & 1u) flags |= 256u;
    if ((c.test >> 16) & 1u) flags |= 512u;
    if (st.pabe & 1u) flags |= 1024u;
    if (st.colclamp & 1u) flags |= 2048u;
    if (c.fba & 1u) flags |= 4096u;
    if ((c.tex0 >> 34) & 1u) flags |= 8192u;
    static const bool probe_point = std::getenv("PS2_PROBE_POINT") != nullptr;  // (cost probe, wrong picture: no bilinear filtering)
    if (((c.tex1 >> 5) & 1u) && !probe_point) flags |= 16384u;
    if ((st.texa >> 15) & 1u) flags |= 32768u;
    // Letters and pictures with a palette, drawn flat (gs.wgsl sample_smooth). With the GS's own filter only sprites: triangles
    // with that are the world and the people in it.
    const std::uint32_t texels = static_cast<std::uint32_t>(c.tex0 >> 20) & 0x3Fu;
    const bool drawn = texels == 0 && (c.tex0 & 0x3FFFu) == 0x2A20u && (c.tex0 >> 26 & 0xFFu) == 0x67u;  // (dw3_menu.cpp's own letters)
    if ((attr & 0x10u) && (drawn || texels == 0x13u || texels == 0x14u || texels == 0x1Bu || texels == 0x24u || texels == 0x2Cu) && ps2::settings::smooth_text()) flags |= 65536u;
    const std::uint32_t zpsm = 0x30u | (static_cast<std::uint32_t>(c.zbuf >> 24) & 0xFu);
    w[0] = flags;
    w[1] = (static_cast<std::uint32_t>(c.frame) & 0x1FFu) * 32u;
    w[2] = static_cast<std::uint32_t>(c.frame >> 16) & 0x3Fu;
    w[3] = static_cast<std::uint32_t>(c.frame >> 24) & 0x3Fu;
    w[4] = static_cast<std::uint32_t>(c.frame >> 32);
    w[5] = (static_cast<std::uint32_t>(c.zbuf) & 0x1FFu) * 32u;
    w[6] = zpsm;
    w[7] = (static_cast<std::uint32_t>(c.test >> 1) & 7u) | ((static_cast<std::uint32_t>(c.test >> 12) & 3u) << 4) |
           ((static_cast<std::uint32_t>(c.test >> 17) & 3u) << 8) | ((static_cast<std::uint32_t>(c.alpha) & 0xFFu) << 12) |
           ((static_cast<std::uint32_t>(c.tex0 >> 35) & 3u) << 20) | ((static_cast<std::uint32_t>(c.clamp) & 0xFu) << 24) |
           ((static_cast<std::uint32_t>(st.scanmsk) & 3u) << 28);
    w[8] = static_cast<std::uint32_t>(c.test >> 4) & 0xFFu;
    w[9] = static_cast<std::uint32_t>(c.alpha >> 32) & 0xFFu;
    w[10] = (static_cast<std::uint32_t>(c.scissor) & 0x7FFu) | ((static_cast<std::uint32_t>(c.scissor >> 16) & 0x7FFu) << 16);
    w[11] = (static_cast<std::uint32_t>(c.scissor >> 32) & 0x7FFu) | ((static_cast<std::uint32_t>(c.scissor >> 48) & 0x7FFu) << 16);
    w[12] = static_cast<std::uint32_t>(c.tex0) & 0x3FFFu;
    w[13] = static_cast<std::uint32_t>(c.tex0 >> 14) & 0x3Fu;
    w[14] = static_cast<std::uint32_t>(c.tex0 >> 20) & 0x3Fu;
    w[15] = std::min<std::uint32_t>(static_cast<std::uint32_t>(c.tex0 >> 26) & 0xFu, 10u) | (std::min<std::uint32_t>(static_cast<std::uint32_t>(c.tex0 >> 30) & 0xFu, 10u) << 8);
    w[16] = static_cast<std::uint32_t>(c.tex0 >> 51) & 0xFu;
    w[17] = static_cast<std::uint32_t>(c.tex0 >> 56) & 0x1Fu;
    w[18] = (static_cast<std::uint32_t>(c.clamp >> 4) & 0x3FFu) | ((static_cast<std::uint32_t>(c.clamp >> 14) & 0x3FFu) << 16);
    w[19] = (static_cast<std::uint32_t>(c.clamp >> 24) & 0x3FFu) | ((static_cast<std::uint32_t>(c.clamp >> 34) & 0x3FFu) << 16);
    w[20] = (static_cast<std::uint32_t>(st.texa) & 0xFFu) | ((static_cast<std::uint32_t>(st.texa >> 32) & 0xFFu) << 8);
    w[21] = static_cast<std::uint32_t>(st.fogcol) & 0xFFFFFFu;
    w[22] = g_clut_slot;
    w[23] = z_max(zpsm);
    w[24] = 0xFFFFFFFFu;
    return flags;
}

bool texel_rect(const std::uint32_t *setup, const Vertex *v, int count, std::uint32_t prim, bool fst, int rect[4]) {
    const int tw = 1 << (setup[15] & 0xFFu), th = 1 << (setup[15] >> 8);
    float u0 = 1e30f, v0 = 1e30f, u1 = -1e30f, v1 = -1e30f;
    for (int i = 0; i < count; ++i) {
        float u, t;
        if (fst) {
            u = static_cast<float>(v[i].u) / 16.0f;
            t = static_cast<float>(v[i].v) / 16.0f;
        } else {
            const float q = prim == 6 ? v[count - 1].q : v[i].q;
            if (!(q > 0.0f) || !(v[0].q > 0.0f) || !(v[count - 1].q > 0.0f)) return false;
            u = v[i].s / q * static_cast<float>(tw);
            t = v[i].t / q * static_cast<float>(th);
        }
        if (!std::isfinite(u) || !std::isfinite(t)) return false;
        u0 = std::min(u0, u);
        u1 = std::max(u1, u);
        v0 = std::min(v0, t);
        v1 = std::max(v1, t);
    }
    const auto axis = [](std::uint32_t mode, float lo, float hi, int size, std::uint32_t clamp, int &a, int &b) {
        a = static_cast<int>(std::floor(lo)) - 1;
        b = static_cast<int>(std::ceil(hi)) + 1;
        switch (mode) {
        case 0:
            if (a < 0 || b >= size) {
                a = 0;
                b = size - 1;
            }
            return true;
        case 1:
            a = std::clamp(a, 0, size - 1);
            b = std::clamp(b, 0, size - 1);
            return true;
        case 2: {
            const int minv = static_cast<int>(clamp & 0x3FFu), maxv = static_cast<int>(clamp >> 16);
            a = std::clamp(a, minv, std::max(minv, maxv));
            b = std::clamp(b, minv, std::max(minv, maxv));
            return true;
        }
        default: return false;
        }
    };
    int ua, ub, va, vb;
    if (!axis((setup[7] >> 24) & 3u, u0, u1, tw, setup[18], ua, ub) || !axis((setup[7] >> 26) & 3u, v0, v1, th, setup[19], va, vb)) return false;
    rect[0] = std::max(ua, 0);
    rect[1] = std::max(va, 0);
    rect[2] = std::max(ub, 0);
    rect[3] = std::max(vb, 0);
    return true;
}

bool shares_frame(const std::uint32_t *setup, const Batch &b) {
    const auto wide = [](std::uint32_t psm) { return psm == PSMCT32 || psm == PSMCT24 || psm == PSMT8H || psm == PSMT4HL || psm == PSMT4HH; };
    return setup[12] == b.fbp && setup[13] == b.fbw && (setup[14] == b.fpsm || (wide(setup[14]) && wide(b.fpsm)));
}

bool drawn_under(const Batch &b, const int rect[4]) {
    const auto hits = [&](int x0, int y0, int x1, int y1) { return rect[0] <= x1 && x0 <= rect[2] && rect[1] <= y1 && y0 <= rect[3]; };
    const std::size_t prims = b.count;
    if (prims > 64) return hits(b.minx, b.miny, b.maxx, b.maxy);
    for (std::size_t i = 0; i < prims; ++i) {
        const std::uint32_t lo = b.recs[i * kPrimWords + 1], hi = b.recs[i * kPrimWords + 2];  // the bounding box
        if (hits(static_cast<int>(lo & 0xFFFFu), static_cast<int>(lo >> 16), static_cast<int>(hi & 0xFFFFu), static_cast<int>(hi >> 16))) return true;
    }
    return false;
}

}

Mode mode() { return g_mode; }

// What DLSS needs lies beside the program, or in PS2_UPSCALER_DIR (play.cmd). "": it is not there.
std::wstring upscaler_file(const wchar_t *name) {
#ifdef _WIN32
    wchar_t folder[1024] = {};
    if (const DWORD n = GetModuleFileNameW(nullptr, folder, 1024); n && n < 1024) {
        const std::wstring own(folder, n), at = own.substr(0, own.find_last_of(L"\\/") + 1) + name;
        if (GetFileAttributesW(at.c_str()) != INVALID_FILE_ATTRIBUTES) return at;
    }
    if (const DWORD n = GetEnvironmentVariableW(L"PS2_UPSCALER_DIR", folder, 1024); n && n < 1024) {
        const std::wstring at = std::wstring(folder, n) + L"\\" + name;
        if (GetFileAttributesW(at.c_str()) != INVALID_FILE_ATTRIBUTES) return at;
    }
#else
    (void)name;
#endif
    return {};
}
std::string utf8(const std::wstring &wide) {
#ifdef _WIN32
    std::string out(static_cast<std::size_t>(WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), static_cast<int>(out.size()), nullptr, nullptr);
    return out;
#else
    return {wide.begin(), wide.end()};
#endif
}
bool g_no_direct3d = false;

namespace {
bool nat_init();
bool nat_complete();
}
bool init(Mode m) {
    if (m == Mode::off) return false;
#ifdef __EMSCRIPTEN__
    g_instance = wgpuCreateInstance(nullptr);
#else
    // DLSS works with Direct3D 12 only; without it wgpu takes what it likes best (PS2_GPU_BACKEND=dx12 or vulkan: that one).
    const char *const asked = std::getenv("PS2_GPU_BACKEND");
    const int chosen = ps2::settings::get().options[ps2::settings::kOptRenderer];   // 1: Direct3D, 2: Vulkan
    const bool for_dlss = ps2::settings::dlss() && !upscaler_file(L"dw3_dlss.dll").empty();
    const bool direct3d = asked ? !std::strcmp(asked, "dx12") : for_dlss || chosen == 1, vulkan = !direct3d && (asked ? !std::strcmp(asked, "vulkan") : chosen == 2);
again:
    WGPUInstanceExtras extras = {};
    extras.chain.sType = static_cast<WGPUSType>(WGPUSType_InstanceExtras);
    extras.backends = direct3d && !g_no_direct3d ? WGPUInstanceBackend_DX12 : vulkan && !g_no_direct3d ? WGPUInstanceBackend_Vulkan : WGPUInstanceBackend_Primary;
    // Microsoft's newer shader compiler, where it is; the one that comes with Windows takes far longer over ours.
    const std::wstring compiler = upscaler_file(L"dxcompiler.dll");
    const std::string dxc = compiler.empty() ? std::string() : shader_compiler_path(compiler);
    extras.dx12ShaderCompiler = dxc.empty() ? WGPUDx12Compiler_Fxc : WGPUDx12Compiler_Dxc;
    if (!dxc.empty()) extras.dxcPath = WGPUStringView{dxc.data(), dxc.size()};
    // PS2_GPU_CHECK=1: the interface's own checks of everything that is sent (Direct3D: needs Windows' "Graphics Tools"; Vulkan: its
    // validation layer), into the log; =2 also what the shaders do with memory. Slow.
    if (const char *const check = std::getenv("PS2_GPU_CHECK")) {
        extras.flags = WGPUInstanceFlag_Debug | WGPUInstanceFlag_Validation | (std::atoi(check) > 1 ? WGPUInstanceFlag_GPUBasedValidation : 0);
        wgpuSetLogCallback([](WGPULogLevel level, WGPUStringView text, void *) {
            static std::atomic<int> lines{0};
            if (++lines <= 400) std::fprintf(stderr, "[gpu-check] %d %.*s\n", static_cast<int>(level), static_cast<int>(text.length), text.data);
        }, nullptr);
        wgpuSetLogLevel(WGPULogLevel_Warn);
    }
    WGPUInstanceDescriptor id = WGPU_INSTANCE_DESCRIPTOR_INIT;
    id.nextInChain = &extras.chain;
    g_instance = wgpuCreateInstance(&id);
#endif
    if (!g_instance) return false;
    WGPUAdapter adapter = nullptr;
    bool adapter_done = false;
    WGPURequestAdapterOptions options = WGPU_REQUEST_ADAPTER_OPTIONS_INIT;
    options.powerPreference = std::getenv("PS2_GPU_LOW_POWER") ? WGPUPowerPreference_LowPower : WGPUPowerPreference_HighPerformance;
    // (test aid: Windows' own renderer, which draws with the processor; =2: only at the first try)
    const char *const fallback = std::getenv("PS2_GPU_FALLBACK");
    options.forceFallbackAdapter = fallback && !(std::atoi(fallback) == 2 && g_no_direct3d);
    WGPURequestAdapterCallbackInfo acb = WGPU_REQUEST_ADAPTER_CALLBACK_INFO_INIT;
    acb.mode = WGPUCallbackMode_AllowSpontaneous;
    acb.callback = [](WGPURequestAdapterStatus status, WGPUAdapter a, WGPUStringView, void *out, void *done) {
        if (status == WGPURequestAdapterStatus_Success) *static_cast<WGPUAdapter *>(out) = a;
        *static_cast<bool *>(done) = true;
    };
    acb.userdata1 = &adapter;
    acb.userdata2 = &adapter_done;
    wgpuInstanceRequestAdapter(g_instance, &options, acb);
    while (!adapter_done) pump();
#ifndef __EMSCRIPTEN__
    if (!adapter && (direct3d || vulkan) && !g_no_direct3d) {
        std::fprintf(stderr, "[gpu] %s did not start: without it%s\n", vulkan ? "Vulkan" : "Direct3D 12", vulkan ? "" : ", and without DLSS");
        g_no_direct3d = true;
        wgpuInstanceRelease(g_instance);
        goto again;
    }
#endif
    if (!adapter) {
        std::fprintf(stderr, "[gpu] no adapter\n");
        if (ps2::g_options.on_no_card) ps2::g_options.on_no_card();
        return false;
    }
    WGPUAdapterInfo info = WGPU_ADAPTER_INFO_INIT;
    if (wgpuAdapterGetInfo(adapter, &info) == WGPUStatus_Success) {
        std::fprintf(stderr, "[gpu] %.*s (%.*s), %s\n", static_cast<int>(info.device.length), info.device.data, static_cast<int>(info.description.length), info.description.data,
                     info.backendType == WGPUBackendType_D3D12 ? "Direct3D 12" : info.backendType == WGPUBackendType_Vulkan ? "Vulkan" : "another interface");
        g_on_direct3d = info.backendType == WGPUBackendType_D3D12;
        const bool no_card = info.adapterType == WGPUAdapterType_CPU;
        wgpuAdapterInfoFreeMembers(info);
#ifndef __EMSCRIPTEN__
        if (no_card && (direct3d || vulkan) && !g_no_direct3d && (!fallback || std::atoi(fallback) == 2)) {
            std::fprintf(stderr, "[gpu] that is not a graphics card: once more with whatever there is\n");
            g_no_direct3d = true;
            wgpuAdapterRelease(adapter);
            wgpuInstanceRelease(g_instance);
            goto again;
        }
#endif
        if (no_card) {
            std::fprintf(stderr, "[gpu] no graphics card with a working driver\n");
            if (ps2::g_options.on_no_card) ps2::g_options.on_no_card();
        }
    }
    WGPULimits supported = WGPU_LIMITS_INIT;
    wgpuAdapterGetLimits(adapter, &supported);
    WGPULimits limits = WGPU_LIMITS_INIT;
    limits.maxStorageBufferBindingSize = supported.maxStorageBufferBindingSize;
    limits.maxBufferSize = supported.maxBufferSize;
    WGPUDeviceDescriptor dd = WGPU_DEVICE_DESCRIPTOR_INIT;
    dd.requiredLimits = &limits;
    WGPUFeatureName features[4];
    g_timestamps = wgpuAdapterHasFeature(adapter, WGPUFeatureName_TimestampQuery);
    if (g_timestamps) features[dd.requiredFeatureCount++] = WGPUFeatureName_TimestampQuery;
    const char *hw = std::getenv("PS2_HW");
    g_hw_on = (hw ? std::atoi(hw) != 0 : ps2::settings::soldier_drawing() != 1) && wgpuAdapterHasFeature(adapter, WGPUFeatureName_DualSourceBlending);
    if (g_hw_on) features[dd.requiredFeatureCount++] = WGPUFeatureName_DualSourceBlending;
    const auto early = static_cast<WGPUFeatureName>(WGPUNativeFeature_ShaderEarlyDepthTest);
    const char *early_off = std::getenv("PS2_HW_EARLY");  // (=0: as before, to compare)
    g_early_depth = g_hw_on && !(early_off && early_off[0] == '0') && wgpuAdapterHasFeature(adapter, early);
    if (g_early_depth) features[dd.requiredFeatureCount++] = early;
    dd.requiredFeatures = features;
    dd.uncapturedErrorCallbackInfo.callback = on_error;
    bool device_done = false;
    WGPURequestDeviceCallbackInfo dcb = WGPU_REQUEST_DEVICE_CALLBACK_INFO_INIT;
    dcb.mode = WGPUCallbackMode_AllowSpontaneous;
    dcb.callback = [](WGPURequestDeviceStatus status, WGPUDevice d, WGPUStringView message, void *out, void *done) {
        if (status == WGPURequestDeviceStatus_Success) *static_cast<WGPUDevice *>(out) = d;
        else std::fprintf(stderr, "[gpu] device: %.*s\n", static_cast<int>(message.length), message.data);
        *static_cast<bool *>(done) = true;
    };
    dcb.userdata1 = &g_device;
    dcb.userdata2 = &device_done;
    wgpuAdapterRequestDevice(adapter, &dd, dcb);
    while (!device_done) pump();
    g_adapter = adapter;
    if (!g_device) return false;
    g_queue = wgpuDeviceGetQueue(g_device);
    dlss_ask();

    if (const char *spec = std::getenv("PS2_GPU_PROFILE")) {
        char path[512] = {};
        unsigned long long a = 0, z = 0;
        if (std::sscanf(spec, "%llu,%llu,%511s", &a, &z, path) == 3) {
            g_profile_out = std::fopen(path, "w");
            g_profile_from = a;
            g_profile_to = z;
        }
    }
    // The card draws by itself (native.inl) wherever it can. PS2_NATIVE=0: the old way; 2 (test aid): as on a card that cannot.
    const char *const native = std::getenv("PS2_NATIVE");
    g_native = m == Mode::primary && g_hw_on && (!native || std::atoi(native) != 0);
    if (stages_on() && !g_stage_maker.exchange(true)) make_stages();  // now, while nothing is being drawn
    g_scale = ps2::settings::startup_scale();  // settings.ini, or PS2_SCALE without one
    g_copy_words = (1u << 20) * g_scale * g_scale;
    g_tiles_per_row = (2048 * static_cast<int>(g_scale) + 15) / 16;
    g_tile_count.assign(static_cast<std::size_t>(g_tiles_per_row) * g_tiles_per_row, 0);
    g_tile_fill.assign(static_cast<std::size_t>(g_tiles_per_row) * g_tiles_per_row, 0);
    g_field_words = (1u << 19) * g_scale * g_scale;
    if (g_native) {
        const std::uint32_t errors = g_errors;
        g_shader_batch = true;
        bool good = nat_init();
        g_shader_batch = false;
        shaders_run();
        good = good && g_errors == errors && !(native && std::atoi(native) == 2);
        good = good && nat_complete();
        if (!good) std::fprintf(stderr, "[native] not possible on this graphics card: the older way instead\n"), g_native = false;
    }
    const auto part = [](std::uint64_t bytes) { return g_native ? std::uint64_t{16} : bytes; };  // (the native way has none of this)
    g_vram = make_buffer(part(static_cast<std::uint64_t>(kMemorySize) * g_scale * g_scale), WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst);
    std::vector<std::uint32_t> tables;
    swizzle_tables(tables);
    g_tables = make_buffer(tables.size() * 4, WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst);
    wgpuQueueWriteBuffer(g_queue, g_tables, 0, tables.data(), tables.size() * 4);
    g_clut = make_buffer(part(static_cast<std::uint64_t>(kClutSlots) * kClutEntries * 4), WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst);
    g_scratch = make_buffer(part((static_cast<std::uint64_t>(g_copy_words) + 2ull * g_field_words + (z_fine() ? static_cast<std::uint64_t>(kFineW) * kFineH * g_scale * g_scale : 0)) * 4), WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc);
    g_cache = make_buffer(part(static_cast<std::uint64_t>(kCacheWords) * 4), WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst);
    g_decoded = make_buffer(part(static_cast<std::uint64_t>(kDecodedWords) * 4), WGPUBufferUsage_Storage);
    if (const char *decode = std::getenv("PS2_DECODE")) g_decode = std::atoi(decode) != 0;
    if (const char *texels = std::getenv("PS2_DECODE_TEXELS")) g_decode_texels_per_prim = std::strtoull(texels, nullptr, 10);
    if (!g_native) g_cache_copy.assign(kCacheWords, 0);
    if (g_timestamps) {
        WGPUQuerySetDescriptor qd = WGPU_QUERY_SET_DESCRIPTOR_INIT;
        qd.type = WGPUQueryType_Timestamp;
        qd.count = 2;
        g_queries = wgpuDeviceCreateQuerySet(g_device, &qd);
        g_query_resolve = make_buffer(16, WGPUBufferUsage_QueryResolve | WGPUBufferUsage_CopySrc);
        g_query_read = make_buffer(16, WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst);
    }

    WGPUBindGroupLayoutEntry le[8] = {};
    const WGPUBufferBindingType types[8] = {WGPUBufferBindingType_Storage, WGPUBufferBindingType_ReadOnlyStorage, WGPUBufferBindingType_Uniform,
                                            WGPUBufferBindingType_ReadOnlyStorage, WGPUBufferBindingType_Storage, WGPUBufferBindingType_Storage,
                                            WGPUBufferBindingType_ReadOnlyStorage, WGPUBufferBindingType_Storage};
    for (int i = 0; i < 8; ++i) {
        le[i] = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
        le[i].binding = static_cast<std::uint32_t>(i);
        le[i].visibility = WGPUShaderStage_Compute;
        le[i].buffer.type = types[i];
        le[i].buffer.hasDynamicOffset = i == 2;
        le[i].buffer.minBindingSize = i == 2 ? kParamStride : 0;
    }
    WGPUBindGroupLayoutDescriptor ld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    ld.entryCount = 8;
    ld.entries = le;
    g_layout = wgpuDeviceCreateBindGroupLayout(g_device, &ld);
    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = 1;
    pld.bindGroupLayouts = &g_layout;
    g_pipeline_layout = wgpuDeviceCreatePipelineLayout(g_device, &pld);

    if (g_native) {
        g_shader_batch = true;
        fx_ready();
        fsr2_ready();
        tween_init();
        if (g_on_direct3d && ps2::settings::dlss()) dlss_pipeline();
        g_shader_batch = false;
        shaders_run();
        ensure_capacity(0, 0);
        g_mode = m;
        start_gpu_thread();
        return true;
    }
    WGPUShaderSourceWGSL source = WGPU_SHADER_SOURCE_WGSL_INIT;
    source.code = view(kGsShader);
    WGPUShaderModuleDescriptor md = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    md.nextInChain = &source.chain;
    WGPUShaderModule module = new_module(md);
    g_shader_batch = true;   // everything there is, in one go (shader_cache.inl)
    for (int i = 0; i < kPipelines; ++i) {
        WGPUConstantEntry constants[4] = {WGPU_CONSTANT_ENTRY_INIT, WGPU_CONSTANT_ENTRY_INIT, WGPU_CONSTANT_ENTRY_INIT, WGPU_CONSTANT_ENTRY_INIT};
        constants[0].key = view("SCALE");
        constants[0].value = static_cast<double>(g_scale);
        constants[1].key = view("RASTER_TEST");
        constants[1].value = std::getenv("PS2_RASTER_TEST") ? std::atof(std::getenv("PS2_RASTER_TEST")) : 0.0;
        constants[2].key = view("LIST_CAP");
        constants[2].value = std::getenv("PS2_LIST_CAP") ? std::atof(std::getenv("PS2_LIST_CAP")) : 0.0;
        compute_later(g_pipelines[i], g_pipeline_layout, module, kEntryPoints[i], {constants[0], constants[1], constants[2]});
        for (int lean = 1; i == kRaster && lean < 5; ++lean) {
            constants[3].key = view("LEAN");
            constants[3].value = lean;
            compute_later(g_lean[lean], g_pipeline_layout, module, kEntryPoints[i], {constants[0], constants[1], constants[2], constants[3]});
        }
    }
    if (g_hw_on && !init_hw(module)) g_hw_on = false;
    if (g_hw_on) {   // what the effects and the upscalers need, used or not: they can be turned on in the menu
        fx_ready();
        fsr2_ready();
        tween_init();
        if (g_on_direct3d && ps2::settings::dlss()) dlss_pipeline();
    }
    g_shader_batch = false;
    shaders_run();
    wgpuShaderModuleRelease(module);
    for (const WGPUComputePipeline p : g_pipelines)
        if (!p) return false;
    for (int lean = 1; lean < 5; ++lean)
        if (!g_lean[lean]) return false;
    ensure_capacity(0, 0);
    g_mode = m;
    start_gpu_thread();
    return true;
}

namespace {

// The part of the GS state a triangle's record depends on, besides its vertices.
struct View {
    int ofx, ofy, scax0, scax1, scay0, scay1;
    float samples;
    int margin = 0;  // FRAME RATE: what is this near to the picture gets a record that draws nothing, for the moments it is in it
};

// A vertex's words (the layout is at kVertexWords). Positions are 16-bit, so the difference from
// the offset is exact as an int and as a float.
inline void vertex_words(const View &p, const Vertex &v, bool fst, std::uint32_t *w) {
    w[0] = f2u(static_cast<float>(static_cast<int>(v.x) - p.ofx) * 0.0625f);
    w[1] = f2u(static_cast<float>(static_cast<int>(v.y) - p.ofy) * 0.0625f);
    w[2] = v.z;
    w[3] = v.r | (static_cast<std::uint32_t>(v.g) << 8) | (static_cast<std::uint32_t>(v.b) << 16) | (static_cast<std::uint32_t>(v.a) << 24);
    w[4] = f2u(fst ? static_cast<float>(v.u) : v.s);
    w[5] = f2u(fst ? static_cast<float>(v.v) : v.t);
    w[6] = f2u(fst ? 1.0f : v.q);
    w[7] = v.f | static_cast<std::uint32_t>(v.zf) << 8;
    if (g_native) w[2] = std::min(v.z, 0xFFFFFFu) << 4 | (v.zf & 15u), w[7] = v.f;  // (all 28 bits there are)
}

// The record of the triangle on three consecutive vertices (`v`: their words) and its bounding box
// (rec[1], rec[2]); false when there is nothing to draw (no area, or outside the scissor). The same
// for draw() and for bake_strip(). Its setup row and first vertex are left at 0, for the caller.
inline bool triangle_prim(const View &p, const std::uint32_t *v, bool iip, std::uint32_t *rec) {
    const auto first = [&](float lo) { return ifloor(static_cast<float>(iceil(lo * p.samples)) / p.samples); };
    const float x0 = u2f(v[0]), y0 = u2f(v[1]), x1 = u2f(v[kVertexWords]), y1 = u2f(v[kVertexWords + 1]), x2 = u2f(v[2 * kVertexWords]), y2 = u2f(v[2 * kVertexWords + 1]);
    const float area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
    if (area == 0.0f) return false;
    int minx = std::max(p.scax0, first(std::min(x0, std::min(x1, x2))));
    int maxx = std::min(p.scax1, iceil(std::max(x0, std::max(x1, x2))) - 1);
    int miny = std::max(p.scay0, first(std::min(y0, std::min(y1, y2))));
    int maxy = std::min(p.scay1, iceil(std::max(y0, std::max(y1, y2))) - 1);
    minx = std::max(minx, 0);
    miny = std::max(miny, 0);
    maxx = std::min(maxx, 2047);
    maxy = std::min(maxy, 2047);
    if (minx > maxx || miny > maxy) {
        const float m = static_cast<float>(p.margin);
        if (!p.margin || std::max({x0, x1, x2}) < static_cast<float>(p.scax0) - m || std::min({x0, x1, x2}) > static_cast<float>(p.scax1) + m ||
            std::max({y0, y1, y2}) < static_cast<float>(p.scay0) - m || std::min({y0, y1, y2}) > static_cast<float>(p.scay1) + m) return false;
        minx = miny = 1, maxx = maxy = 0;
    }
    const float sg = area > 0.0f ? 1.0f : -1.0f;
    const auto inclusive = [&](float ax, float ay, float bx, float by) {
        const float gx = (ay - by) * sg, gy = (bx - ax) * sg;
        return gx > 0.0f || (gx == 0.0f && gy > 0.0f);
    };
    const std::uint32_t edges = (inclusive(x1, y1, x2, y2) ? 1u : 0u) | (inclusive(x2, y2, x0, y0) ? 2u : 0u) | (inclusive(x0, y0, x1, y1) ? 4u : 0u);
    rec[0] = (edges << 18) | (iip ? 0u : kPrimFlat);  // kind 0
    rec[1] = static_cast<std::uint32_t>(minx) | (static_cast<std::uint32_t>(miny) << 16);
    rec[2] = static_cast<std::uint32_t>(maxx) | (static_cast<std::uint32_t>(maxy) << 16);
    rec[3] = f2u(1.0f / area);
    rec[4] = 0;
    const auto z = [&](int n) { return static_cast<std::int64_t>(v[n * kVertexWords + 2]); };
    rec[5] = f2u(static_cast<float>(z(1) - z(0)));
    rec[6] = f2u(static_cast<float>(z(2) - z(0)));
    return true;
}

// The whole of what may be drawn to. Without a SCISSOR (a picture as the game starts) that is no more than a frame is high: up to
// line 2047 it was all of the memory behind it, whose palettes then counted as drawn, and were loaded anew for every strip.
void tween_box(const std::uint32_t *setup, int *box) {
    box[0] = static_cast<int>(setup[10] & 0xFFFFu), box[1] = static_cast<int>(setup[11] & 0xFFFFu);
    box[2] = std::min({static_cast<int>(setup[10] >> 16), static_cast<int>(setup[2] * 64u) - 1, 2047}), box[3] = std::min(static_cast<int>(setup[11] >> 16), 511);
    box[2] = std::max(box[0], box[2]), box[3] = std::max(box[1], box[3]);
}

// A new batch: its records start where the last chunk ends, with room for a full batch, and its
// vertices likewise in the last vertex chunk.
void open_batch(const SetupCache &cache) {
    Batch &b = g_batch;
    if (g_chunks.empty() || g_chunks.back()->used + static_cast<std::size_t>(kBatchPrims) * kPrimWords > kChunkWords) g_chunks.push_back(take_chunk());
    b.recs = g_chunks.back()->words.get() + g_chunks.back()->used;
    if (g_vchunks.empty() || g_vchunks.back()->used + static_cast<std::size_t>(kBatchVertices) * kVertexWords > kChunkWords) g_vchunks.push_back(take_chunk());
    b.verts = g_vchunks.back()->words.get() + g_vchunks.back()->used;
    b.vcount = 0;
    b.last_verts_here = false;
    const std::uint32_t *setup = cache.setup;
    b.texflushes = g_texflushes;
    b.key = cache.key;
    b.fbp = setup[1];
    b.fbw = setup[2];
    b.fpsm = setup[3];
    b.zbp = setup[5];
    b.zpsm = setup[6];
    b.zte = false;
    b.zwrite = false;
    b.rx1 = -2;
}

void nat_setup(SetupCache &cache);
void nat_sent();
// The setup (and its flags, key and texture range) for what is about to be drawn.
SetupCache &current_setup(const State &st, std::uint64_t attr) {
    if (g_nat_sent_any) nat_sent();
    SetupCache &cache = g_setup_cache;
    if (cache.generation != g_setup_generation || cache.attr != attr || cache.clut != g_clut_slot) {
        cache.generation = g_setup_generation;
        cache.attr = attr;
        cache.clut = g_clut_slot;
        const std::uint32_t *w = cache.setup;
        cache.flags = make_setup(st, attr, cache.setup);
        ++cache.serial;
        cache.key = static_cast<std::uint64_t>(w[1]) | (static_cast<std::uint64_t>(w[2]) << 14) | (static_cast<std::uint64_t>(w[3]) << 20) |
                    (static_cast<std::uint64_t>(w[5]) << 26) | (static_cast<std::uint64_t>(w[6]) << 40);
        if (cache.flags & 2u) {
            const std::uint32_t tw = w[15] & 0xFFu, th = w[15] >> 8;
            const int tex_w = std::max(1 << tw, static_cast<int>(w[18] >> 16) + 1), tex_h = std::max(1 << th, static_cast<int>(w[19] >> 16) + 1);
            cache.tex = region(w[12], w[13], w[14], 0, 0, tex_w - 1, tex_h - 1);
        }
        cache.look = cache.flags & 2u ? clut_mix(static_cast<std::uint64_t>(w[12]) | static_cast<std::uint64_t>(w[13]) << 14 | static_cast<std::uint64_t>(w[14]) << 20 | static_cast<std::uint64_t>(w[15]) << 26, attr & 0x7FFu)
                                      : clut_mix(1, attr & 0x7FFu);
        if (g_tween && !g_native && (cache.flags & 2u)) tween_reads(cache.tex);
        if (g_native) nat_setup(cache);
    }
    return cache;
}

// A finished record (all but its setup row and first vertex) into the batch, with its `nv`
// vertices (`vw`: their words). `vertices()` gives the primitive's vertices, which only the rare
// texture-feedback test looks at.
template <typename Vertices>
inline void add_record(SetupCache &cache, std::uint32_t *rec, const std::uint32_t *vw, std::uint32_t nv, int count, std::uint32_t prim, Vertices &&vertices) {
    const std::uint32_t *setup = cache.setup;
    const std::uint32_t flags = cache.flags;
    const bool fst = flags & 16u;
    int minx = static_cast<int>(rec[1] & 0xFFFFu), miny = static_cast<int>(rec[1] >> 16), maxx = static_cast<int>(rec[2] & 0xFFFFu), maxy = static_cast<int>(rec[2] >> 16);
    if (g_tween) {  // (on its way it may be anywhere)
        int box[4];
        tween_box(setup, box);
        minx = box[0], miny = box[1], maxx = box[2], maxy = std::max(box[3], maxy);
    }
    Batch &b = g_batch;
    const bool zte = flags & 512u;
    const std::uint64_t key = cache.key;
    if (b.count && b.hw) ++g_hw_ends[2];
    if (b.count && (b.hw || b.vcount + nv > kBatchVertices)) emit_all();
    if (b.key != ~0ull && b.key != key) emit_all();
    const Range &tex = cache.tex;
    if (flags & 2u) {
        if (b.count) {
            batch_ranges();
            const auto written = [&](const Range &t) { return t.overlaps(b.fb_range.lo, b.fb_range.hi) || (b.zwrite && t.overlaps(b.z_range.lo, b.z_range.hi)); };
            int rect[4];
            if (written(tex)) {
                if (!b.lazy.empty()) materialize(b);  // drawn_under() reads the batch's records
                if (!texel_rect(setup, vertices(), count, prim, fst, rect)) {
                    emit_all();
                } else {
                    const Range used = region(setup[12], setup[13], setup[14], rect[0], rect[1], rect[2], rect[3]);
                    const bool small = rect[2] - rect[0] < 64 && rect[3] - rect[1] < 64;
                    const bool cached = b.texflushes == g_texflushes && small && shares_frame(setup, b);
                    const bool frame = !cached && (shares_frame(setup, b) ? drawn_under(b, rect) : used.overlaps(b.fb_range.lo, b.fb_range.hi));
                    if (frame || (b.zwrite && used.overlaps(b.z_range.lo, b.z_range.hi))) emit_all();
                }
            }
        }
    }
    if (!b.count) open_batch(cache);
    b.zte = b.zte || zte;
    b.zwrite = b.zwrite || (zte && !(flags & 32u));
    const std::size_t setups = b.setups.size() / kSetupWords;
    // Same setup cache entry as the batch's last primitive: same setups row, and its texture is
    // already in the batch's read list.
    const bool same_setup = setups && b.last_setup_serial == cache.serial;
    std::uint32_t setup_index;
    if (setups && (same_setup || std::memcmp(b.setups.data() + (setups - 1) * kSetupWords, setup, kSetupWords * 4) == 0)) {
        setup_index = static_cast<std::uint32_t>(setups - 1);
    } else {
        setup_index = static_cast<std::uint32_t>(setups);
        b.setups.insert(b.setups.end(), setup, setup + kSetupWords);
        b.setup_prims.push_back(0);
    }
    b.last_setup_serial = cache.serial;
    ++b.setup_prims[setup_index];
    if ((flags & 2u) && !same_setup) {
        if (g_batch_reads.empty() || g_batch_reads.back().lo != tex.lo || g_batch_reads.back().hi != tex.hi) {
            bool known = false;
            for (const Range &t : g_batch_reads) known = known || (t.lo <= tex.lo && tex.hi <= t.hi);
            if (!known) g_batch_reads.push_back(tex);
        }
    }
    // The vertices. A strip's triangle has two in common with the one before it: those it shares.
    std::uint32_t *vto = b.verts + static_cast<std::size_t>(b.vcount) * kVertexWords;
    std::uint32_t first_vertex = b.vcount;
    if (nv == 3 && b.last_verts_here && b.vcount >= 2 && std::memcmp(vto - 2 * kVertexWords, vw, 2 * kVertexWords * 4) == 0) {
        first_vertex -= 2;
        std::memcpy(vto, vw + 2 * kVertexWords, kVertexWords * 4);
        b.vcount += 1;
    } else {
        std::memcpy(vto, vw, static_cast<std::size_t>(nv) * kVertexWords * 4);
        b.vcount += nv;
    }
    b.last_verts_here = true;
    if (g_tween) tween_part(cache, first_vertex, nv, nullptr);
    rec[0] = (rec[0] & ~0xFFFFu) | setup_index;
    rec[4] = first_vertex;
    std::memcpy(b.recs + static_cast<std::size_t>(b.count) * kPrimWords, rec, kPrimWords * 4);
    ++b.count;
    b.minx = std::min(b.minx, minx);
    b.miny = std::min(b.miny, miny);
    b.maxx = std::max(b.maxx, maxx);
    b.maxy = std::max(b.maxy, maxy);
    if (b.count >= kBatchPrims) emit_all();
}

View view_of(const std::uint32_t *setup, const Context &c) {
    return {static_cast<int>(c.xyoffset & 0xFFFFu), static_cast<int>((c.xyoffset >> 32) & 0xFFFFu), static_cast<int>(setup[10] & 0xFFFFu), static_cast<int>(setup[10] >> 16),
            static_cast<int>(setup[11] & 0xFFFFu), static_cast<int>(setup[11] >> 16), static_cast<float>(g_scale), g_tween ? kTweenMargin : 0};
}

// One vertex of a PACKED ST / RGBAQ / XYZF2 run, as the GS makes it (gs.cpp vertex()). UV is left
// at zero: such a run is baked only when its primitive takes ST.
inline Vertex packed_vertex(const std::uint8_t *data) {
    std::uint32_t st[4], rgba[4], xyzf[4];
    std::memcpy(st, data, 16);
    std::memcpy(rgba, data + 16, 16);
    std::memcpy(xyzf, data + 32, 16);
    Vertex v{};
    v.x = xyzf[0] & 0xFFFFu;
    v.y = xyzf[1] & 0xFFFFu;
    v.z = (xyzf[2] >> 4) & 0xFFFFFFu;
    v.f = static_cast<std::uint8_t>((xyzf[3] >> 4) & 0xFFu);
    if (g_native) v.zf = static_cast<std::uint8_t>(0x80u | (xyzf[2] & 15u));
    v.r = static_cast<std::uint8_t>(rgba[0]);
    v.g = static_cast<std::uint8_t>(rgba[1]);
    v.b = static_cast<std::uint8_t>(rgba[2]);
    v.a = static_cast<std::uint8_t>(rgba[3]);
    std::memcpy(&v.q, &st[2], 4);
    std::memcpy(&v.s, &st[0], 4);
    std::memcpy(&v.t, &st[1], 4);
    return v;
}

bool g_baked_fine = false;  // the strip draw_baked() gets next has finer depth

// What workers bake with: written by the render thread, read by the workers.
std::atomic<std::uint32_t> g_bake_seq{0};
BakeParams g_bake_published{};
bool g_bake_known = false;

#include "menu_wide.inl"

}

namespace {
void nat_draw(const State &st, SetupCache &cache, const View &view, std::uint32_t prim, const Vertex *v, int count);
HwLook nat_look(const SetupCache &cache);
HwLook nat_begin(SetupCache &cache, bool person, bool flat);
bool nat_goes_on(const HwDraw &d, const std::uint32_t *row);
void nat_state(HwDraw &d, const std::uint32_t *row);
}
void draw(const State &st, const Vertex *v, int count) {
    if (!menu_piece(st, v)) draw_piece(st, v, count);
}
namespace {
void draw_piece(const State &st, const Vertex *v, int count) {
    ++g_usual_calls;
    ++g_usual_ctx[(st.prim >> 9) & 1u];
    if (g_image.active && !g_image.pending.empty()) flush_image();
    std::uint64_t attr = st.prim;
    if (!(st.prmodecont & 1u)) attr = (st.prim & 7u) | (st.prmode & ~7ull);
    const std::uint32_t prim = static_cast<std::uint32_t>(st.prim) & 7u;
    const Context &c = st.ctx[(attr >> 9) & 1u];
    SetupCache &cache = current_setup(st, attr);
    const std::uint32_t *setup = cache.setup;
    const std::uint32_t flags = cache.flags;
    const bool fst = flags & 16u, iip = flags & 1u;
    const View view = view_of(setup, c);
    g_tween_offset = static_cast<std::uint32_t>(c.xyoffset & 0xFFFFu) | static_cast<std::uint32_t>((c.xyoffset >> 32) & 0xFFFFu) << 16;
    const int ofx = view.ofx, ofy = view.ofy, scax0 = view.scax0, scax1 = view.scax1, scay0 = view.scay0, scay1 = view.scay1;
    const auto sx = [&](const Vertex &p) { return static_cast<float>(static_cast<int>(p.x) - ofx) * 0.0625f; };
    const auto sy = [&](const Vertex &p) { return static_cast<float>(static_cast<int>(p.y) - ofy) * 0.0625f; };

    if (g_native) return nat_draw(st, cache, view, prim, v, count);
    std::uint32_t rec[kPrimWords] = {};
    std::uint32_t vw[3 * kVertexWords];
    std::uint32_t nv = 0;
    int minx, miny, maxx, maxy;
    switch (prim) {
    case 3: case 4: case 5: {
        if (count < 3) return;
        for (int i = 0; i < 3; ++i) vertex_words(view, v[i], fst, vw + i * kVertexWords);
        if (!triangle_prim(view, vw, iip, rec)) return;
        add_record(cache, rec, vw, 3, count, prim, [&] { return v; });
        if (v[0].zf && z_fine()) g_batch.fine = true;
        return;
    }
    case 6: {
        const float x0 = sx(v[0]), y0 = sy(v[0]), x1 = sx(v[1]), y1 = sy(v[1]);
        minx = std::max(scax0, iceil(std::min(x0, x1)));
        maxx = std::min(scax1, iceil(std::max(x0, x1)) - 1);
        miny = std::max(scay0, iceil(std::min(y0, y1)));
        maxy = std::min(scay1, iceil(std::max(y0, y1)) - 1);
        rec[0] = 1u << 16;
        g_batch.sprites = true;
        rec[5] = f2u(x1 - x0);
        rec[6] = f2u(y1 - y0);
        nv = 2;  // (the sprite's colour, fog and z are its second vertex's)
        break;
    }
    case 1: case 2: {
        const float x0 = sx(v[0]), y0 = sy(v[0]), x1 = sx(v[1]), y1 = sy(v[1]);
        const int steps = static_cast<int>(std::max(std::fabs(x1 - x0), std::fabs(y1 - y0)));
        minx = std::max(scax0, ifloor(std::min(x0, x1)) - 1);
        maxx = std::min(scax1, iceil(std::max(x0, x1)) + 1);
        miny = std::max(scay0, ifloor(std::min(y0, y1)) - 1);
        maxy = std::min(scay1, iceil(std::max(y0, y1)) + 1);
        rec[0] = (2u << 16) | (iip ? 0u : kPrimFlat);
        g_batch.odd = true;
        rec[5] = static_cast<std::uint32_t>(steps);
        rec[6] = f2u(static_cast<float>(static_cast<std::int64_t>(v[1].z) - static_cast<std::int64_t>(v[0].z)));
        nv = 2;
        break;
    }
    case 0: {
        const int x = static_cast<int>(sx(v[0])), y = static_cast<int>(sy(v[0]));
        minx = maxx = x;
        miny = maxy = y;
        if (x < scax0 || x > scax1 || y < scay0 || y > scay1) return;
        rec[0] = 3u << 16;
        g_batch.odd = true;
        rec[5] = static_cast<std::uint32_t>(x);
        rec[6] = static_cast<std::uint32_t>(y);
        nv = 1;
        break;
    }
    default:
        return;
    }
    minx = std::max(minx, 0);
    miny = std::max(miny, 0);
    maxx = std::min(maxx, 2047);
    maxy = std::min(maxy, 2047);
    if (minx > maxx || miny > maxy) {
        if (!g_tween || prim == 0) return;
        minx = miny = 1, maxx = maxy = 0;
    }
    rec[1] = static_cast<std::uint32_t>(minx) | (static_cast<std::uint32_t>(miny) << 16);
    rec[2] = static_cast<std::uint32_t>(maxx) | (static_cast<std::uint32_t>(maxy) << 16);
    for (std::uint32_t i = 0; i < nv; ++i) vertex_words(view, v[i], fst, vw + i * kVertexWords);
    add_record(cache, rec, vw, nv, count, prim, [&] { return v; });
}
}

// ---- Triangle strips worked out ahead of time (vu_units.cpp)

bool bake_params(const State &s, BakeParams &p) {
    const std::uint32_t prim = static_cast<std::uint32_t>(s.prim) & 0x7FFu;
    if (!(s.prmodecont & 1u) || ((prim & 7u) != 4u && (prim & 7u) != 3u) || (prim & 0x100u)) return false;  // a triangle strip or list that takes ST, attributes from PRIM
    const Context &c = s.ctx[(prim >> 9) & 1u];
    p.xyoffset = c.xyoffset & 0x0000FFFF0000FFFFull;
    p.scissor = c.scissor & 0x07FF07FF07FF07FFull;
    p.scale = g_scale;
    p.prim = prim;
    return true;
}

bool bake_scale_is(std::uint32_t scale) { return g_scale == scale; }

void strip_tail(std::uint32_t prim, const std::uint8_t *vertices, std::uint32_t count, Vertex *tail, std::uint32_t &tail_count, std::uint64_t &st, std::uint64_t &rgbaq, float &q) {
    tail_count = (prim & 7u) == 3u ? count % 3u : std::min(count, 2u);  // a list leaves the vertices of an unfinished triangle
    for (std::uint32_t k = 0; k < tail_count; ++k) tail[k] = packed_vertex(vertices + static_cast<std::size_t>(count - tail_count + k) * 48);
    std::uint32_t w[8];
    std::memcpy(w, vertices + static_cast<std::size_t>(count - 1) * 48, 32);  // the last vertex's ST and RGBAQ quadwords
    st = w[0] | (static_cast<std::uint64_t>(w[1]) << 32);
    std::memcpy(&q, &w[2], 4);
    rgbaq = (w[4] & 0xFFu) | ((w[5] & 0xFFu) << 8) | ((w[6] & 0xFFu) << 16) | ((w[7] & 0xFFu) << 24) | (static_cast<std::uint64_t>(w[2]) << 32);
}

void publish_bake_params(const BakeParams &from) {
    // Of PRIM the workers take only the context from here (the rest is in each packet's own tag):
    // strips and lists alternate, and need not count as a change.
    BakeParams p = from;
    p.prim &= 0x200u;
    if (g_bake_known && g_bake_published == p) return;
    g_bake_seq.fetch_add(1, std::memory_order_acq_rel);  // odd: being written
    g_bake_published = p;
    g_bake_known = true;
    g_bake_seq.fetch_add(1, std::memory_order_release);
}

bool published_bake_params(BakeParams &p) {
    for (int tries = 0; tries < 4; ++tries) {
        const std::uint32_t seq = g_bake_seq.load(std::memory_order_acquire);
        if (seq == 0 || (seq & 1u)) continue;
        p = g_bake_published;
        if (g_bake_seq.load(std::memory_order_acquire) == seq) return true;
    }
    return false;
}

std::uint32_t bake_strip(const BakeParams &p, const std::uint8_t *vertices, std::uint32_t count, std::uint32_t *recs, std::uint32_t *verts, std::uint16_t *first, std::uint32_t &tried, std::uint32_t &held, int *box) {
    box[0] = box[1] = 0x7FFFFFFF;
    box[2] = box[3] = -1;
    const View view{static_cast<int>(p.xyoffset & 0xFFFFu), static_cast<int>((p.xyoffset >> 32) & 0xFFFFu), static_cast<int>(p.scissor & 0x7FFu), static_cast<int>((p.scissor >> 16) & 0x7FFu),
                    static_cast<int>((p.scissor >> 32) & 0x7FFu), static_cast<int>((p.scissor >> 48) & 0x7FFu), static_cast<float>(p.scale), g_tween_margin.load(std::memory_order_relaxed)};
    const bool iip = p.prim & 8u, list = (p.prim & 7u) == 3u;
    std::uint32_t n = 0;
    tried = held = 0;
    for (std::uint32_t k = 0; k < count; ++k) {
        const std::uint8_t *data = vertices + static_cast<std::size_t>(k) * 48;
        std::uint32_t flag;
        std::memcpy(&flag, data + 44, 4);
        const bool adc = (flag >> 15) & 1u;
        held += adc ? 1u : 0u;
        vertex_words(view, packed_vertex(data), false, verts + static_cast<std::size_t>(k) * kVertexWords);
        // A triangle on vertices k - 2, k - 1, k: every third vertex of a list, every vertex from the
        // third on of a strip; drawn unless that vertex is held.
        if (list ? k % 3u != 2u : k < 2) continue;
        if (adc) continue;
        ++tried;
        std::uint32_t *rec = recs + static_cast<std::size_t>(n) * kPrimWords;
        if (!triangle_prim(view, verts + static_cast<std::size_t>(k - 2) * kVertexWords, iip, rec)) continue;
        rec[4] = k - 2;
        first[n++] = static_cast<std::uint16_t>(k - 2);
        if ((rec[1] & 0xFFFFu) > (rec[2] & 0xFFFFu)) continue;
        box[0] = std::min(box[0], static_cast<int>(rec[1] & 0xFFFFu));
        box[1] = std::min(box[1], static_cast<int>(rec[1] >> 16));
        box[2] = std::max(box[2], static_cast<int>(rec[2] & 0xFFFFu));
        box[3] = std::max(box[3], static_cast<int>(rec[2] >> 16));
    }
    return n;
}

// Whether the state can be drawn by the triangle hardware (hw.wgsl), and how.
HwLook hw_look(const SetupCache &cache) {
    if (g_native) return nat_look(cache);
    const std::uint32_t f = cache.flags, *w = cache.setup;
    if (w[3] != 0 || w[4] != 0 || (w[6] != 0x31u && w[6] != 0x32u && w[6] != 0x3Au)) return kHwNo;       // frame CT32, all of it written; z in 24 bits
    if (!(f & 512u) || !((w[7] >> 8) & 3u) || !(f & 2048u) || (f & (128u | 1024u | 4096u))) return kHwNo;  // z test on; colours clamped; no DATE, PABE, FBA
    if ((w[7] >> 28) & 3u) return kHwNo;                                                                    // every line drawn
    if ((f & 8u) && ((w[7] >> 12) & 0xFFu) != 0x44u) return kHwNo;                                          // (Cs - Cd) * As + Cd
    if (!(f & 64u) || (w[7] & 7u) == 1u) return kHwPlain;
    const std::uint32_t fail = (w[7] >> 4) & 3u;
    return fail == 0 ? kHwPlain : fail == 1 ? kHwSoftEdge : kHwNo;
}

// Makes sure a hardware batch is open that takes what comes: `words` triangle words, `vertices` in the
// box; `offset`: XYOFFSET, for meshes. False: the texture is where this draws; not this way.
bool hw_open(SetupCache &cache, const int *box, std::uint32_t words, std::uint32_t vertices, const std::uint32_t *offset) {
    const std::uint32_t *setup = cache.setup;
    const bool zwrites = !(cache.flags & 32u);
    const std::uint32_t ztst = (setup[7] >> 8) & 3u;
    Batch &b = g_batch;
    // Everything in one: the same frame and z buffer (the key), scissor and z test.
    if (g_native ? b.count && (b.key != cache.key || b.words + words > b.max_prims || b.vcount + vertices > b.max_vertices || (offset && !b.items.empty() && (b.offset[0] != offset[0] || b.offset[1] != offset[1])))
                 : b.count && (!b.hw || b.key != cache.key || b.scissor[0] != setup[10] || b.scissor[1] != setup[11] || b.ztst != ztst || b.zwrite != zwrites ||
                    b.words + words > b.max_prims || b.vcount + vertices > b.max_vertices || (offset && !b.items.empty() && (b.offset[0] != offset[0] || b.offset[1] != offset[1])))) {
        if (b.hw) ++g_hw_ends[b.words + words > b.max_prims || b.vcount + vertices > b.max_vertices ? 4 : 3];
        emit_all();
    }
    if ((cache.flags & 2u) && !g_native) {
        const auto reads_itself = [&](int x0, int y0, int x1, int y1) {
            const Range fb = region(setup[1], setup[2], setup[3], x0, y0, x1, y1), z = region(setup[5], setup[2], setup[6], x0, y0, x1, y1);
            return cache.tex.overlaps(fb.lo, fb.hi) || cache.tex.overlaps(z.lo, z.hi);
        };
        if (b.count && reads_itself(std::min(b.minx, box[0]), std::min(b.miny, box[1]), std::max(b.maxx, box[2]), std::max(b.maxy, box[3]))) ++g_hw_ends[5], emit_all();
        if (!b.count && reads_itself(box[0], box[1], box[2], box[3])) return false;
    }
    if (offset) b.offset[0] = offset[0], b.offset[1] = offset[1];
    if (b.count) return true;
    if (g_chunks.empty() || g_chunks.back()->used + kHwTriangleRoom > kChunkWords) g_chunks.push_back(take_chunk());
    if (g_vchunks.empty() || g_vchunks.back()->used + static_cast<std::size_t>(kHwVertexRoom) * kVertexWords > kChunkWords) g_vchunks.push_back(take_chunk());
    b.recs = g_chunks.back()->words.get() + g_chunks.back()->used;
    b.verts = g_vchunks.back()->words.get() + g_vchunks.back()->used;
    b.max_prims = static_cast<std::uint32_t>(kChunkWords - g_chunks.back()->used);
    b.max_vertices = static_cast<std::uint32_t>((kChunkWords - g_vchunks.back()->used) / kVertexWords);
    b.hw = true;
    b.vcount = b.words = 0;
    b.last_verts_here = false;
    b.texflushes = g_texflushes;
    b.key = cache.key;
    b.fbp = setup[1];
    b.fbw = setup[2];
    b.fpsm = setup[3];
    b.zbp = setup[5];
    b.zpsm = setup[6];
    b.zte = true;
    b.zwrite = zwrites;
    b.scissor[0] = setup[10];
    b.scissor[1] = setup[11];
    b.ztst = ztst;
    b.rx1 = -2;
    b.draws.clear();
    b.serial = ++g_hw_serial;
    return true;
}

// The state's row among the batch's setups.
std::uint32_t hw_row(SetupCache &cache) {
    Batch &b = g_batch;
    const std::size_t setups = b.setups.size() / kSetupWords;
    const bool same_setup = setups && b.last_setup_serial == cache.serial;
    std::uint32_t row = static_cast<std::uint32_t>(setups);
    if (setups && (same_setup || std::memcmp(b.setups.data() + (setups - 1) * kSetupWords, cache.setup, kSetupWords * 4) == 0)) {
        --row;
    } else {
        b.setups.insert(b.setups.end(), cache.setup, cache.setup + kSetupWords);
        b.setup_prims.push_back(0);
    }
    b.last_setup_serial = cache.serial;
    if ((cache.flags & 2u) && !same_setup) {
        const Range &tex = cache.tex;
        bool known = false;
        for (const Range &t : g_batch_reads) known = known || (t.lo <= tex.lo && tex.hi <= t.hi);
        if (!known) g_batch_reads.push_back(tex);
    }
    return row;
}

// Soft edges are drawn after what writes z. To keep the game's order that is done look by look (the
// strips in a row that set the same registers, joined by the workers) where one is big enough to be
// looked at, 48 square pixels of the game's; a person's smaller ones are drawn together, those with
// soft edges twice, so only among them can an edge come after what was drawn later. (All of a person
// at once: 6 pixels in 10,000 were off by more than 8 in 255; so: 1.) People stay in order. `split`:
// the unit in `owner` may be another person's.
bool hw_alone(HwLook look, int area) {
    static const int least = [] { const char *e = std::getenv("PS2_HW_ALONE"); return e ? std::atoi(e) : 48; }();
    return look == kHwSoftEdge && area >= least;
}
void hw_draw(HwLook look, const void *owner, bool alone, bool skinned, std::uint32_t first, std::uint32_t count, std::uint32_t at_row) {
    Batch &b = g_batch;
    HwDraw *d = b.draws.empty() ? nullptr : &b.draws.back();
    const std::uint32_t *const row = b.setups.data() + static_cast<std::size_t>(at_row) * kSetupWords;
    if (d && g_native && !nat_goes_on(*d, row)) d = nullptr;
    if (!d || d->look != look || d->skinned != skinned || d->first + d->count != first || (look == kHwSoftEdge && (alone || d->alone || b.split || d->owner != owner))) {
        b.draws.push_back({first, count, look, owner, alone, skinned});
        if (g_native) nat_state(b.draws.back(), row);
    } else {
        d->count += count;
    }
    b.split = false;
}

void hw_added(std::uint32_t row, std::uint32_t triangles, const int *box) {
    Batch &b = g_batch;
    b.setup_prims[row] += triangles;
    b.count += triangles;
    b.minx = std::min(b.minx, box[0]);
    b.miny = std::min(b.miny, box[1]);
    b.maxx = std::max(b.maxx, box[2]);
    b.maxy = std::max(b.maxy, box[3]);
    if (b.owners > kHwOwners) post_hw_copy(), b.split = true;
}

HwLook cached_look(const SetupCache &cache) {
    static std::uint64_t looked = ~0ull;
    static HwLook look = kHwNo;
    if (looked != cache.serial) looked = cache.serial, look = hw_look(cache);
    return look;
}

// A baked strip into a hardware batch; the hold on its memory goes with it. False: not this way.
bool draw_hw(SetupCache &cache, const std::uint32_t *recs, std::uint32_t n, const std::uint32_t *verts, std::uint32_t vertex_count, const int *box, int area, void *owner,
             void (*release)(void *, std::uint32_t), std::uint32_t holds) {
    const HwLook look = g_native ? nat_begin(cache, owner != nullptr, !(cache.flags & 16384u)) : cached_look(cache);
    if (look == kHwNo || !hw_open(cache, box, n, vertex_count, nullptr)) return false;
    Batch &b = g_batch;
    const std::uint32_t row = hw_row(cache);
    hw_draw(look, owner, hw_alone(look, area), false, b.words, n, row);
    if (b.lazy.empty() || b.lazy.back().owner != owner) ++b.owners;
    b.lazy.push_back({b.words, n, row, recs, b.vcount, vertex_count, verts, owner, release, holds});
    if (g_tween) tween_part(cache, b.vcount, vertex_count, owner, b.words, n, g_native && !g_nat_people);
    b.vcount += vertex_count;
    b.words += n;
    hw_added(row, n, box);
    return true;
}

// Where a mesh is in the graphics card's mesh memory; it is put there if it is not.
std::uint32_t place_mesh(const soldier::Mesh &m) {
    if (m.placed == g_mesh_epoch) return m.at;
    const auto vw = static_cast<std::uint32_t>(m.vertices.size()), iw = static_cast<std::uint32_t>(m.influences.size());
    if (g_mesh_used + vw + iw > kMeshWords) {  // full (many battles' models): once more from the start
        g_tween_whole = false;  // (what this picture has drawn so far cannot be drawn again: no pictures in between, this once)
        submit();
        ++g_mesh_epoch;
        g_mesh_used = 4;
    }
    m.at = g_mesh_used;
    m.placed = g_mesh_epoch;
    g_mesh_used += (vw + iw + 3) & ~3u;
    const auto from = static_cast<std::uint32_t>(g_mesh_data.size());
    g_mesh_data.insert(g_mesh_data.end(), m.vertices.begin(), m.vertices.end());
    for (std::uint32_t k = 3; k < vw; k += soldier::kVertexWords) g_mesh_data[from + k] += m.at + vw;  // the first influence's place, in the whole memory now
    if (m.ends.empty()) {
        m.ends.reserve(vw / soldier::kVertexWords + 1);
        m.ends.push_back(0);
        for (std::uint32_t k = 2; k < vw; k += soldier::kVertexWords) m.ends.push_back(m.ends.back() + ((m.vertices[k] >> 19) & 1u));
    }
    for (const soldier::Mesh::Look &l : m.looks)  // (in the looks' 64s, as draw_mesh takes them)
        for (std::uint32_t v = 0; v < l.vertices; ++v) g_mesh_data[from + (l.first_vertex + v) * soldier::kVertexWords + 2] |= (m.ends[l.first_vertex + v] - m.ends[l.first_vertex + (v & ~63u)]) << 20;
    g_mesh_data.insert(g_mesh_data.end(), m.influences.begin(), m.influences.end());
    g_mesh_writes.push_back({m.at, from, vw + iw});
    return m.at;
}

bool mesh_on() { return g_skin_on && frame_count() >= g_mesh_refused.load(std::memory_order_relaxed); }

namespace {
void nat_remember(const State &st, const SetupCache &cache, const soldier::Mesh::Look &l, HwLook look, std::uint32_t row);
void nat_registers(State &st, const soldier::Mesh::Look &l);
std::uint64_t nat_base(const State &st, std::uint32_t context);
struct Worn {  // the mesh being drawn, look by look
    bool on = false;
    std::uint64_t base = 0;                    // everything its looks do not set themselves
    const soldier::Mesh::Look *last = nullptr;  // the last look, if it was drawn without the registers
} g_worn;
void nat_again(const soldier::Mesh::Look::Seen &k);
}
void mesh_added(const BakedRun &run, HwLook look, std::uint32_t row, const int *box, const int *whole, std::uint32_t mesh_at, std::uint32_t slots, bool taken);
Drawn draw_mesh(const State &st, const BakedRun &run) {
    if (!g_skin_on) return Drawn::no;
    static const bool refuse = std::getenv("PS2_HW_SKIN_REFUSE") != nullptr;  // (test aid: every look drawn from packets made on the spot)
    if (refuse) return Drawn::no;
    if (g_image.active && !g_image.pending.empty()) flush_image();
    SetupCache &cache = current_setup(st, st.prim);
    const HwLook look = g_native ? nat_begin(cache, true, false) : cached_look(cache);
    const soldier::Mesh &m = *run.mesh;
    const soldier::Mesh::Look &l = m.looks[run.look];
    soldier::Pose &pose = *run.pose;
    const Context &c = st.ctx[(st.prim >> 9) & 1u];
    const std::uint32_t offset[2] = {static_cast<std::uint32_t>(c.xyoffset & 0xFFFFu), static_cast<std::uint32_t>((c.xyoffset >> 32) & 0xFFFFu)};
    const std::uint32_t *setup = cache.setup;
    const int ox = static_cast<int>(offset[0]), oy = static_cast<int>(offset[1]);
    const int whole[4] = {(run.box[0] - ox) >> 4, (run.box[1] - oy) >> 4, (run.box[2] - ox + 15) >> 4, (run.box[3] - oy + 15) >> 4};
    int box[4] = {std::max(whole[0], static_cast<int>(setup[10] & 0xFFFFu)), std::max(whole[1], static_cast<int>(setup[11] & 0xFFFFu)),
                        std::min({whole[2], static_cast<int>(setup[10] >> 16), static_cast<int>(setup[2] * 64u) - 1}), std::min({whole[3], static_cast<int>(setup[11] >> 16), 2047})};
    g_tween_offset = offset[0] | offset[1] << 16;
    if (g_tween && box[0] <= box[2] + 2 * kTweenMargin && box[1] <= box[3] + 2 * kTweenMargin) tween_box(setup, box);
    if (look != kHwNo && (box[0] > box[2] || box[1] > box[3])) return Drawn::yes;  // out of the picture altogether
    if (look == kHwNo || !(setup[0] & 1u)) {  // (one colour for a whole triangle is its last vertex's: corners does not say which that is. Never seen.)
        g_mesh_refused.store(frame_count() + 60, std::memory_order_relaxed);
        return Drawn::no;
    }
    if (g_skinned_used + l.vertices > kSkinnedMost) submit(), g_seen.clear();
    const std::uint32_t mesh_at = place_mesh(m), slots = (pose.words + kVertexWords - 1) / kVertexWords;
    if (!hw_open(cache, box, 0, slots, offset)) return Drawn::no;
    Batch &b = g_batch;
    bool taken = false;
    if (pose.batch != b.serial) {  // the person's first in this batch: the pose goes along, in the place of vertices
        pose.batch = b.serial;
        pose.slot = b.vcount;
        ++b.owners;
        b.lazy.push_back({b.words, 0, 0, nullptr, b.vcount, slots, pose.data, run.owner, run.release, run.runs, true});
        if (g_tween) tween_pose(reinterpret_cast<std::uintptr_t>(run.mesh) << 8 ^ run.look, pose.slot, pose.words, run.owner);
        b.vcount += slots;
        taken = true;
    }
    const std::uint32_t row = hw_row(cache);
    if (g_native) nat_remember(st, cache, l, look, row);
    mesh_added(run, look, row, box, whole, mesh_at, slots, taken);
    return taken ? Drawn::kept : Drawn::yes;
}

// The rest of it: the look's vertices for the card to work out, and a draw.
void mesh_added(const BakedRun &run, HwLook look, std::uint32_t row, const int *box, const int *whole, std::uint32_t mesh_at, std::uint32_t slots, bool) {
    Batch &b = g_batch;
    const soldier::Mesh &m = *run.mesh;
    const soldier::Mesh::Look &l = m.looks[run.look];
    soldier::Pose &pose = *run.pose;
    (void)slots;
    const std::uint32_t out = g_skinned_used;
    if (g_view_map.on()) {
        SeenLook s{run.mesh, run.look, out, l.vertices, {}};
        std::memcpy(s.place, pose.data + 32 + pose.data[28] * 4 + 12, 16);  // (skin.wgsl: header, light rows, a bone's fourth row)
        g_seen.push_back(s);
    }
    g_skinned_used += l.vertices;
    const std::uint32_t triangles = m.ends[l.first_vertex + l.vertices] - m.ends[l.first_vertex];
    for (std::uint32_t at = 0; at < l.vertices; at += 64) {
        const std::uint32_t n = std::min(l.vertices - at, 64u);
        const std::uint32_t item[kItemWords] = {mesh_at + (l.first_vertex + at) * soldier::kVertexWords, out + at, row | ((n - 1) << 24), pose.slot, g_corners_used + m.ends[l.first_vertex + at] - m.ends[l.first_vertex]};
        b.items.insert(b.items.end(), item, item + kItemWords);
    }
    // (whole: the box with a pixel to spare on every side; made from the bones' boxes it is a good deal
    // bigger than what is drawn. A sixteenth of it for the look's size gives 750 draws a batch in the
    // biggest crowd, and pictures no further from the older way than all of it, which gives 2,400.)
    hw_draw(look, run.owner, hw_alone(look, std::min(whole[2] - whole[0] - 1, 4096) * std::min(whole[3] - whole[1] - 1, 4096) / 16), true, g_corners_used, triangles, row);
    g_corners_used += triangles;
    hw_added(row, std::max(l.triangles, 1u), box);
}

// A person in a look that somebody in this batch has worn before, with everything else as it was: its settings are there already.
// The registers are brought to where the packets would have left them at the end of the mesh (people_end).
void people_begin(const State &st, const BakedRun &first) {
    g_worn = {};
    if (!g_native || !g_skin_on) return;
    const std::uint32_t context = (first.prim >> 9) & 1u;
    for (const soldier::Mesh::Look &l : first.mesh->looks)
        if (((l.prim >> 9) & 1u) != context) return;
    g_worn.on = true;
    g_worn.base = nat_base(st, context);
}
void people_end(State &st) {
    if (g_worn.last) nat_registers(st, *g_worn.last);
    g_worn = {};
}
Drawn draw_look(State &st, const BakedRun &run) {
    const soldier::Mesh &m = *run.mesh;
    const soldier::Mesh::Look &l = m.looks[run.look];
    const soldier::Mesh::Look::Seen &k = l.seen;
    Batch &b = g_batch;
    static const bool tell = std::getenv("PS2_NAT_LOOKS") != nullptr;  // how often this way is taken, and what kept the rest from it
    if (tell) {
        static std::uint64_t why[6], n = 0;
        ++why[!g_worn.on || !b.count ? 1 : k.batch == ~0ull ? 2 : k.batch != b.serial ? 3 : k.others != g_setup_generation - g_register_changes || k.base != g_worn.base ? 4 : g_image.active || g_nat_sent_any ? 5 : 0];
        if (++n % 400000 == 0) std::fprintf(stderr, "[looks] of %llu: taken %llu, no batch %llu, never kept %llu, not in this batch %llu, something else changed %llu, pixels waiting %llu\n", static_cast<unsigned long long>(n), static_cast<unsigned long long>(why[0]), static_cast<unsigned long long>(why[1]), static_cast<unsigned long long>(why[2]), static_cast<unsigned long long>(why[3]), static_cast<unsigned long long>(why[4]), static_cast<unsigned long long>(why[5]));
    }
    g_worn.last = nullptr;  // (the long way sets the registers)
    if (!g_worn.on || !b.count || k.batch != b.serial || k.others != g_setup_generation - g_register_changes || k.base != g_worn.base || g_image.active || g_nat_sent_any) return Drawn::no;
    soldier::Pose &pose = *run.pose;
    const std::uint32_t slots = (pose.words + kVertexWords - 1) / kVertexWords;
    const Context &c = st.ctx[(run.prim >> 9) & 1u];
    const std::uint32_t offset[2] = {static_cast<std::uint32_t>(c.xyoffset & 0xFFFFu), static_cast<std::uint32_t>((c.xyoffset >> 32) & 0xFFFFu)};
    if (b.vcount + slots > b.max_vertices || g_skinned_used + l.vertices > kSkinnedMost || m.placed != g_mesh_epoch || (!b.items.empty() && (b.offset[0] != offset[0] || b.offset[1] != offset[1]))) return Drawn::no;
    const std::uint32_t *setup = b.setups.data() + static_cast<std::size_t>(k.row) * kSetupWords;
    const int ox = static_cast<int>(offset[0]), oy = static_cast<int>(offset[1]);
    const int whole[4] = {(run.box[0] - ox) >> 4, (run.box[1] - oy) >> 4, (run.box[2] - ox + 15) >> 4, (run.box[3] - oy + 15) >> 4};
    int box[4] = {std::max(whole[0], static_cast<int>(setup[10] & 0xFFFFu)), std::max(whole[1], static_cast<int>(setup[11] & 0xFFFFu)),
                  std::min({whole[2], static_cast<int>(setup[10] >> 16), static_cast<int>(setup[2] * 64u) - 1}), std::min({whole[3], static_cast<int>(setup[11] >> 16), 2047})};
    g_tween_offset = offset[0] | offset[1] << 16;
    if (g_tween && box[0] <= box[2] + 2 * kTweenMargin && box[1] <= box[3] + 2 * kTweenMargin) tween_box(setup, box);
    g_worn.last = &l;
    if (box[0] > box[2] || box[1] > box[3]) return Drawn::yes;
    nat_again(k);
    b.offset[0] = offset[0], b.offset[1] = offset[1];
    bool taken = false;
    if (pose.batch != b.serial) {
        pose.batch = b.serial;
        pose.slot = b.vcount;
        ++b.owners;
        b.lazy.push_back({b.words, 0, 0, nullptr, b.vcount, slots, pose.data, run.owner, run.release, run.runs, true});
        if (g_tween) tween_pose(reinterpret_cast<std::uintptr_t>(run.mesh) << 8 ^ run.look, pose.slot, pose.words, run.owner);
        b.vcount += slots;
        taken = true;
    }
    mesh_added(run, static_cast<HwLook>(k.kind), k.row, box, whole, m.at, slots, taken);
    return taken ? Drawn::kept : Drawn::yes;
}

void tween_close();
namespace {
#include "native.inl"
}

bool draw_baked(const State &st, const std::uint32_t *recs, const std::uint16_t *first, std::uint32_t n, const std::uint32_t *verts, std::uint32_t vertex_count, const std::uint8_t *vertices, const int *box, void *owner, void (*release)(void *, std::uint32_t), std::uint32_t holds, const BakedPart *parts) {
    g_baked_recs += n;
    std::uint32_t part = 0;
    static const bool lazy_on = [] { const char *e = std::getenv("PS2_DW3_LAZY"); return !e || std::atoi(e) != 0; }();
    bool taken = false;
    if (g_image.active && !g_image.pending.empty()) flush_image();
    SetupCache &cache = current_setup(st, st.prim);
    const std::uint32_t *setup = cache.setup;
    const bool fine = std::exchange(g_baked_fine, false);
    const int area = (box[2] - box[0] + 1) * (box[3] - box[1] + 1);
    int all[4];
    if (g_tween) {
        const Context &c = st.ctx[(st.prim >> 9) & 1u];
        g_tween_offset = static_cast<std::uint32_t>(c.xyoffset & 0xFFFFu) | static_cast<std::uint32_t>((c.xyoffset >> 32) & 0xFFFFu) << 16;
        tween_box(setup, all);
        all[3] = std::max(all[3], box[3]);
        box = all;
    }
    const std::uint32_t flags = cache.flags;
    const bool zte = flags & 512u, zwrites = zte && !(flags & 32u);
    std::uint32_t k = 0;
    if (g_hw_on && lazy_on && owner && n && draw_hw(cache, recs, n, verts, vertex_count, box, area, owner, release, holds)) return true;
    if (g_native) {  // (nobody else holds it, or there is nothing of it to be seen)
        static std::vector<std::uint32_t> tris;
        tris.resize(n);
        for (std::uint32_t i = 0; i < n; ++i) tris[i] = recs[static_cast<std::size_t>(i) * kPrimWords + 4];
        if (n) nat_add(cache, verts, vertex_count, tris.data(), n, box, !(cache.flags & 16384u));
        return false;
    }
    static const bool look_log = std::getenv("PS2_HW_LOOK") != nullptr;
    if (look_log) {
        static std::unordered_map<std::uint64_t, std::uint64_t> seen;
        const std::uint64_t look = static_cast<std::uint64_t>(flags) | (static_cast<std::uint64_t>(setup[7]) << 20) ^ (static_cast<std::uint64_t>(setup[8]) << 50) ^ (static_cast<std::uint64_t>(setup[14]) << 58);
        auto &count = seen[look];
        if (!count || (count < n * 1000ull && count + n >= n * 1000ull)) std::fprintf(stderr, "[hw-look] flags %05X modes %08X aref %u fix %u frame %X/%u/%02X mask %08X z %X/%02X tex %02X size %X cpsm %u: %llu so far, prim %X\n", flags, setup[7], setup[8], setup[9], setup[1], setup[2], setup[3], setup[4], setup[5], setup[6], setup[14], setup[15], setup[16], static_cast<unsigned long long>(count), static_cast<std::uint32_t>(st.prim));
        count += n;
    }
    while (k < n) {
        // The whole strip at once: what add_record() does record by record comes to the same when
        // nothing but a full batch can end the batch part-way, i.e. when the texture-feedback
        // test cannot fire for any of the strip's triangles. That test looks at the frame and Z
        // memory under the batch's bounding box, which only grows: if the texture is clear of the
        // box the batch will have with the whole strip in, it is clear of every box on the way.
        Batch &b = g_batch;
        if (b.count && (b.hw || b.vcount + vertex_count > kBatchVertices)) emit_all();
        if (b.key != ~0ull && b.key != cache.key) emit_all();
        if (flags & 2u) {
            const int x0 = b.count ? std::min(b.minx, box[0]) : box[0], y0 = b.count ? std::min(b.miny, box[1]) : box[1];
            const int x1 = b.count ? std::max(b.maxx, box[2]) : box[2], y1 = b.count ? std::max(b.maxy, box[3]) : box[3];
            const Range fb = region(setup[1], setup[2], setup[3], x0, y0, x1, y1);
            bool feedback = cache.tex.overlaps(fb.lo, fb.hi);
            if (!feedback && ((b.count && b.zwrite) || zwrites)) {
                const Range z = region(setup[5], setup[2], setup[6], x0, y0, x1, y1);
                feedback = cache.tex.overlaps(z.lo, z.hi);
            }
            if (feedback) break;  // record by record below
        }
        if (!b.count) open_batch(cache);
        b.zte = b.zte || zte;
        b.zwrite = b.zwrite || zwrites;
        const std::size_t setups = b.setups.size() / kSetupWords;
        const bool same_setup = setups && b.last_setup_serial == cache.serial;
        std::uint32_t setup_index;
        if (setups && (same_setup || std::memcmp(b.setups.data() + (setups - 1) * kSetupWords, setup, kSetupWords * 4) == 0)) {
            setup_index = static_cast<std::uint32_t>(setups - 1);
        } else {
            setup_index = static_cast<std::uint32_t>(setups);
            b.setups.insert(b.setups.end(), setup, setup + kSetupWords);
            b.setup_prims.push_back(0);
        }
        b.last_setup_serial = cache.serial;
        if ((flags & 2u) && !same_setup) {
            const Range &tex = cache.tex;
            if (g_batch_reads.empty() || g_batch_reads.back().lo != tex.lo || g_batch_reads.back().hi != tex.hi) {
                bool known = false;
                for (const Range &t : g_batch_reads) known = known || (t.lo <= tex.lo && tex.hi <= t.hi);
                if (!known) g_batch_reads.push_back(tex);
            }
        }
        const std::uint32_t m = std::min(n - k, kBatchPrims - b.count);
        std::uint32_t *to = b.recs + static_cast<std::size_t>(b.count) * kPrimWords;
        // The strip's vertices go in whole (a strip split over two batches: into each).
        const std::uint32_t vat = b.vcount;
        if (lazy_on && owner && k == 0 && m == n) {
            // The whole strip fits: only its place is noted, and the hold the caller has on the
            // strip's memory goes with the note. Nothing below looks at that memory again (the
            // batch may be binned, and the hold let go, any time from the emit_all() on).
            b.lazy.push_back({b.count, m, setup_index, recs, vat, vertex_count, verts, owner, release, holds});
            b.last_verts_here = false;
            taken = true;
            // People far away leave so few triangles that hundreds of them fit in one batch, and
            // the batch holds on to all their units. The recorder waits for units once 320 are out
            // (vu_units.cpp): with that many in the batch both would wait for ever. So the batch goes
            // out below, and its strips are copied by the threads that bin it.
            if (b.lazy.size() == 1 || b.lazy[b.lazy.size() - 2].owner != owner) ++b.owners;
        } else {
            std::memcpy(to, recs + static_cast<std::size_t>(k) * kPrimWords, static_cast<std::size_t>(m) * kPrimWords * 4);
            for (std::uint32_t i = 0; i < m; ++i) {
                to[static_cast<std::size_t>(i) * kPrimWords] |= setup_index;  // (a baked record's setup row is 0)
                to[static_cast<std::size_t>(i) * kPrimWords + 4] += vat;
            }
            std::memcpy(b.verts + static_cast<std::size_t>(vat) * kVertexWords, verts, static_cast<std::size_t>(vertex_count) * kVertexWords * 4);
            b.last_verts_here = true;
        }
        if (g_tween) tween_part(cache, vat, vertex_count, owner);
        if (fine) b.fine = true;
        b.vcount += vertex_count;
        b.setup_prims[setup_index] += m;
        b.count += m;
        if ((k == 0 && m == n) || g_tween) {
            b.minx = std::min(b.minx, box[0]);
            b.miny = std::min(b.miny, box[1]);
            b.maxx = std::max(b.maxx, box[2]);
            b.maxy = std::max(b.maxy, box[3]);
        } else {  // the strip is split over two batches: each gets the box of its own part
            for (std::uint32_t i = 0; i < m; ++i) {
                const std::uint32_t *r = to + static_cast<std::size_t>(i) * kPrimWords;
                b.minx = std::min(b.minx, static_cast<int>(r[1] & 0xFFFFu));
                b.miny = std::min(b.miny, static_cast<int>(r[1] >> 16));
                b.maxx = std::max(b.maxx, static_cast<int>(r[2] & 0xFFFFu));
                b.maxy = std::max(b.maxy, static_cast<int>(r[2] >> 16));
            }
        }
        k += m;
        if (b.count >= kBatchPrims || b.owners > kBatchOwners) emit_all();
        if (taken) return true;
    }
    for (; k < n; ++k) {
        std::uint32_t rec[kPrimWords];
        std::memcpy(rec, recs + static_cast<std::size_t>(k) * kPrimWords, sizeof rec);
        Vertex v[3];
        std::uint32_t own = k;  // the record within its own strip
        if (parts) {
            while (part + 1 < holds && parts[part + 1].from <= k) ++part;
            own = k - parts[part].from;
            first = parts[part].first;
            vertices = parts[part].vertices;
        }
        add_record(cache, rec, verts + static_cast<std::size_t>(rec[4]) * kVertexWords, 3, 3, static_cast<std::uint32_t>(st.prim) & 7u, [&] {
            for (int i = 0; i < 3; ++i) v[i] = packed_vertex(vertices + (static_cast<std::size_t>(first[own]) + static_cast<std::size_t>(i)) * 48);
            return static_cast<const Vertex *>(v);
        });
    }
    return false;
}

// ---- FRAME RATE: where pictures begin and end (tween.inl)
// (What is read and written after a picture's last command, and before the next is known to have begun, is the next one's.)
void tween_clean() {
    g_tween_spoilt.clear();
    std::memset(g_tween_read, 0, sizeof g_tween_read), std::memset(g_tween_written, 0, sizeof g_tween_written);
}
void tween_close() {
    if (!g_tween_open) return;
    g_tween_open = false;
    submit(nullptr, true);
    tween_clean();
    g_tween_whole = false;  // (more to the same frame, before the other's turn, is no picture of its own)
}
void tween_open() {
    ++g_tween_picture;
    ++g_setup_generation;  // (what is read is noted anew: tween_reads)
    g_tween_open = g_tween_whole = true;
    g_tween_cameras = 0, g_tween_view = false;
    g_tween_new_cameras.clear();
    if (tween_options().log && g_tween_picture % 120 == 0) {
        std::uint64_t bytes = 0;
        for (const Range &r : g_tween_spoilt) bytes += r.hi - r.lo;
        std::fprintf(stderr, "[tween] textures written after they were read: %llu in 120 pictures, %zu in the last (%llu bytes)\n", static_cast<unsigned long long>(std::exchange(g_tween_spoils, 0)), g_tween_spoilt.size(), static_cast<unsigned long long>(bytes));
    }
}
void tween_switch() {
    const bool want = tween_wanted();
    if (want == g_tween) return;
    submit();
    drain();
    if (want && g_tween_state != 1) return;
    g_tween = want;
    tween_clean();
    g_tween_margin = want ? kTweenMargin : 0;
    ++g_setup_generation;  // (the setups' names are made anew)
    if (!want) {
        g_tween_open = false;
        GpuThread &t = *g_thread;
        const std::lock_guard<std::mutex> lock(t.mutex);
        t.queue.push_back({BinJob{}, nullptr, true});
        t.wake.notify_one();
    }
    std::fprintf(stderr, "[gpu] FRAME RATE: %s\n", want ? "pictures in between are drawn" : "the game's own pictures");
}

int dlss_state() { return g_dlss_state.load(std::memory_order_relaxed); }
bool effects_possible() { return g_mode != Mode::off && g_hw_on && g_fx_state >= 0; }
bool shadows_cast() { return g_mode == Mode::primary && fx_shadows_on(); }

// A battle's view begins: with the upscaler on it is drawn smaller, and a little aside, up to the mark at its end.
void view_begins(const State &, const std::uint32_t *words) {
    g_page.battle = true;
    if (g_picture >= 0) g_page.drawn[g_picture] = g_page.view[g_picture] = true;
    static const bool tell = std::getenv("PS2_PAGE_LOG") != nullptr;   // (test aid)
    if (tell && g_options.widescreen && !(words[30] & 2u)) std::fprintf(stderr, "[page] frame %llu: a view made for 4:3\n", static_cast<unsigned long long>(frame_count()));
    flush_all();
    if (g_tween) {
        TweenCamera c;
        std::memcpy(c.m, words, sizeof c.m);
        c.view = words[19] & 3u;
        g_tween_new_cameras.push_back(c);
        ++g_tween_cameras;
        g_tween_view = true;
    }
    if (words[30] & 1u) return;  // (two players' views are drawn as ever)
    g_view_map = {};
    const std::uint32_t mode = ps2::settings::upscaler();
    if (!mode || !g_hw_on || g_mode == Mode::off || g_fx_state != 1 || g_fsr2_state != 1) return;  // (the first end mark makes them ready)
    static constexpr float kSmaller[5] = {1, 1, 1.5f, 1.7f, 2};
    const float samples = std::max(1.0f, static_cast<float>(g_scale) / kSmaller[std::min(mode, 4u)]), by = static_cast<float>(g_scale) / samples;
    static std::uint32_t turn = [] { const char *e = std::getenv("PS2_FSR2_TURN"); return e ? static_cast<std::uint32_t>(std::atoi(e)) : 0u; }();  // (test aid: where in the round it starts)
    const std::uint32_t ways = static_cast<std::uint32_t>(std::ceil(8 * by * by)), i = ++turn % ways + 1;
    static const float aside = [] { const char *e = std::getenv("PS2_FSR2_ASIDE"); return e ? static_cast<float>(std::atof(e)) : 1.0f; }();  // (test aid)
    g_view_map = {samples, aside * halton(i, 2) / samples, aside * halton(i, 3) / samples};
    if (ps2::settings::dlss() && dlss_ready()) {
        // DLSS counts from the middles of the samples, the GS from their corners: with fewer samples than the whole
        // picture has these are not the same place, and the rest of the way is added to how far aside it is drawn.
        const float corner = 0.5f * (1.0f - samples / static_cast<float>(g_scale));
        ViewMap &m = g_view_map;
        m.dlss = true;
        m.ngx[0] = aside * halton(i, 2), m.ngx[1] = aside * halton(i, 3);
        m.x = (corner - m.ngx[0]) / samples, m.y = (corner - m.ngx[1]) / samples;
    }
    g_view_ways = ways;
}

// Who was where the frame before: the same look of the same mesh, nearest in the world and not far. The table for
// fx.wgsl's vs_moved: a look's first vertex now, its first then (none: all ones), in the order they were made.
// The people of the picture before are found by their place on the ground: squares kSquare wide, so that whoever is near
// enough stands in one of four. (Going through everybody of the same look took half of this thread's time at 800 people.)
void moved_people(FxJob &f) {
    struct Was {
        std::uint64_t key;
        std::uint32_t at, next;
        float x, y, z;
        bool taken;
    };
    constexpr float kFar = 60.0f;  // a frame's way, at most
    constexpr double kSquare = 128.0;
    constexpr std::uint32_t kNone = ~0u;
    static std::vector<Was> before, now;
    static std::vector<std::uint32_t> heads, table;   // heads: where a square of one look begins in `before`
    const auto square = [](double v) { return v > -1e9 && v < 1e9 ? static_cast<std::int64_t>(std::floor(v / kSquare)) : std::int64_t{0}; };
    const auto slot = [](std::uint64_t key, std::int64_t x, std::int64_t z) {
        std::uint64_t h = key * 0x9E3779B97F4A7C15ull ^ static_cast<std::uint64_t>(x) * 0xC2B2AE3D27D4EB4Full ^ static_cast<std::uint64_t>(z) * 0x165667B19E3779F9ull;
        h ^= h >> 29, h *= 0xBF58476D1CE4E5B9ull;
        return static_cast<std::size_t>(h >> 32) & (heads.size() - 1);
    };
    const bool look = f.moved_on && !before.empty();
    if (look) {
        heads.assign(std::bit_ceil(before.size() * 2), kNone);
        for (std::uint32_t i = 0; i < before.size(); ++i) {
            std::uint32_t &head = heads[slot(before[i].key, square(before[i].x), square(before[i].z))];
            before[i].next = head, head = i;
        }
    }
    now.clear(), table.clear();
    now.reserve(g_seen.size()), table.reserve(g_seen.size() * 2);
    for (const SeenLook &s : g_seen) {
        float at[3];
        for (int i = 0; i < 3; ++i) at[i] = s.place[0] * f.v[0][i] + s.place[1] * f.v[1][i] + s.place[2] * f.v[2][i] + s.place[3] * f.v[3][i];
        const std::uint64_t key = (static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(s.mesh)) << 8) ^ s.look;
        std::uint32_t from = kNone;
        if (look) {
            std::uint32_t best = kNone;
            float least = kFar * kFar;
            const std::int64_t x0 = square(at[0] - 61.0), x1 = square(at[0] + 61.0), z0 = square(at[2] - 61.0), z1 = square(at[2] + 61.0);
            for (std::int64_t x = x0; x <= x1; ++x)
                for (std::int64_t z = z0; z <= z1; ++z)
                    for (std::uint32_t i = heads[slot(key, x, z)]; i != kNone; i = before[i].next) {
                        const Was &w = before[i];
                        if (w.taken || w.key != key) continue;
                        const float dx = w.x - at[0], dy = w.y - at[1], dz = w.z - at[2], d = dx * dx + dy * dy + dz * dz;
                        if (d < least || (d == least && best != kNone && i < best)) least = d, best = i;   // (as near: the one made first)
                    }
            if (best != kNone) before[best].taken = true, from = before[best].at;
        }
        now.push_back({key, s.at, kNone, at[0], at[1], at[2], false});
        table.push_back(s.at);
        table.push_back(from);
    }
    static const bool log = std::getenv("PS2_FX_LOG") != nullptr;
    if (log) {
        std::size_t found = 0;
        for (std::size_t i = 1; i < table.size(); i += 2) found += table[i] != ~0u;
        std::fprintf(stderr, "[fsr] %zu looks of people, %zu known from before, %u batches\n", g_seen.size(), found, f.hw_to - f.hw_from);
    }
    before.swap(now);
    f.moved_count = static_cast<std::uint32_t>(table.size() / 2);
    f.skinned = g_skinned_used;
    if (f.moved_count) f.v[37][0] = static_cast<float>(arena_append(table.data(), table.size() * 4));
    f.v[37][1] = static_cast<float>(f.moved_count);
    f.v[37][2] = f.hw_to > f.hw_from ? 1.0f : 0.0f;  // (there is a picture of it)
}

// The end of a battle's picture (dw3_effects.cpp): the effects go into the frame's work here.
void effects(const State &s, const std::uint32_t *words) {
    if (!g_hw_on || g_mode == Mode::off) return;  // (getting the picture out and back is the hardware batches' way)
    flush_all();
    g_tween_view = false;
    if (g_tween) {  // the end of the view: what a moment on the way shows beyond the picture is made up for there (gs.wgsl mend())
        std::uint32_t row[kSetupWords] = {};
        make_setup(s, s.prim, row);
        const std::uint32_t x0 = row[10] & 0xFFFFu, x1 = std::min(row[10] >> 16, row[2] * 64u - 1), y0 = row[11] & 0xFFFFu, y1 = std::min(row[11] >> 16, 511u);
        if (row[3] == 0 && row[2] && x1 > x0 && y1 > y0) {
            const Context &c = s.ctx[(s.prim >> 9) & 1u];
            TweenMend m;
            m.samples = g_view_map.on() ? g_view_map.samples : static_cast<float>(g_scale);
            m.view = words[19] & 3u;
            std::memcpy(m.m, words, sizeof m.m);
            m.x = static_cast<float>(c.xyoffset & 0xFFFFu) / 16.0f + static_cast<float>(x0), m.y = static_cast<float>((c.xyoffset >> 32) & 0xFFFFu) / 16.0f + static_cast<float>(y0);
            m.w = static_cast<float>(x1 + 1 - x0), m.h = static_cast<float>(y1 + 1 - y0);
            const auto in = [&](std::uint32_t v) { return static_cast<std::uint32_t>(static_cast<float>(v) * m.samples); };
            const std::uint32_t w = in(x1 + 1) - in(x0), h = in(y1 + 1) - in(y0), setup = arena_append(row, sizeof row);
            m.param = push_params({0, 0, setup, 0, 0, 0, in(x0) | (in(y0) << 16), w | (h << 16), 0, 0, 0x8C0u - std::min(row[1], 0x8C0u), f2u(m.samples)});
            if (g_native) g_param_records[m.param][0] = row[1], g_param_records[m.param][1] = row[5];
            m.offset[0] = static_cast<float>(c.xyoffset & 0xFFFFu) / 16.0f, m.offset[1] = static_cast<float>((c.xyoffset >> 32) & 0xFFFFu) / 16.0f;
            m.command = static_cast<std::uint32_t>(g_commands.size());
            sent_read_all(), g_commands.push_back({kMend, (w + 7) / 8, (h + 7) / 8, m.param});
            g_tween_mends.push_back(m);
        }
    }
    if (ps2::settings::upscaler() == 0 && ps2::settings::no_effects()) return void((g_fx_hw_seen = static_cast<std::uint32_t>(g_hw_jobs.size())));  // (it came for its camera only: FRAME RATE)
    const ViewMap map = std::exchange(g_view_map, {});
    if (left_out_frame((static_cast<std::uint32_t>(s.ctx[(s.prim >> 9) & 1u].frame) & 0x1FFu) * 32u)) return void(g_fx_hw_seen = static_cast<std::uint32_t>(g_hw_jobs.size()));
    const ps2::settings::Values set = ps2::settings::get();
    FxJob f;
    // The frame the people were drawn to; without any, that of the last primitive.
    std::uint32_t row[kSetupWords] = {};
    make_setup(s, s.prim, row);
    f.hw_from = g_fx_hw_seen;
    f.hw_to = static_cast<std::uint32_t>(g_hw_jobs.size());
    g_fx_hw_seen = f.hw_to;
    const std::uint32_t x0 = row[10] & 0xFFFFu, x1 = std::min(row[10] >> 16, row[2] * 64u - 1), y0 = row[11] & 0xFFFFu, y1 = std::min(row[11] >> 16, 511u);
    static const bool log = std::getenv("PS2_FX_LOG") != nullptr;
    static std::uint32_t logged = 0;
    const bool say = log && logged++ % 120 == 0;
    if (say) {
        float light[3];
        std::memcpy(light, words + 16, 12);
        std::fprintf(stderr, "[fx] frame %u view %u: frame %X w%u psm %X, z %X psm %X, scissor %u-%u %u-%u, batches %u-%u, light %.2f %.2f %.2f, fog %06X\n", words[24], words[19], row[1], row[2], row[3], row[5], row[6], x0, x1, y0, y1, f.hw_from, f.hw_to, light[0], light[1], light[2], row[21]);
    }
    if (row[3] != 0 || !row[2] || x1 <= x0 || y1 <= y0) return;
    const Context &c = s.ctx[(s.prim >> 9) & 1u];
    f.width = row[2] * 64u * g_scale;
    f.height = ((y1 + 64u) & ~63u) * g_scale;
    f.x = x0 * g_scale, f.y = y0 * g_scale, f.w = (x1 + 1 - x0) * g_scale, f.h = (y1 + 1 - y0) * g_scale;
    const std::uint32_t steps = g_native || row[6] == 0x31u || row[6] == 0x30u ? 1u << 24 : 1u << 16;
    f.fbp = row[1], f.zbp = row[5];
    std::memcpy(f.words, words, sizeof f.words);
    if (!fx_fill(f, words, set, g_fx_memory)) {
        if (say) std::fprintf(stderr, "[fx] no camera to go by\n");
        return;
    }
    if (map.on()) {
        f.large_w = f.w, f.large_h = f.h;
        f.w = static_cast<std::uint32_t>(std::ceil(static_cast<float>(x1 + 1) * map.samples)), f.h = static_cast<std::uint32_t>(std::ceil(static_cast<float>(y1 + 1) * map.samples));
        f.v[35][0] = map.x, f.v[35][1] = map.y, f.v[35][2] = static_cast<float>(g_scale);
        f.v[36][0] = static_cast<float>(x1 + 1), f.v[36][1] = static_cast<float>(y1 + 1), f.v[36][2] = static_cast<float>(g_view_ways);
        static const float sharp = [] { const char *e = std::getenv("PS2_FSR2_SHARP"); return e ? static_cast<float>(std::atof(e)) : 0.6f; }();
        f.v[36][3] = map.dlss ? sharp * 0.4f : sharp;
        f.dlss = map.dlss, f.ngx[0] = map.ngx[0], f.ngx[1] = map.ngx[1];
    }
    f.v[9][0] = map.on() ? map.samples : static_cast<float>(g_scale);
    f.v[9][1] = static_cast<float>(c.xyoffset & 0xFFFFu) / 16.0f + map.x;
    f.v[9][2] = static_cast<float>((c.xyoffset >> 32) & 0xFFFFu) / 16.0f + map.y;
    f.v[10][3] = static_cast<float>(steps);
    f.v[29][0] = static_cast<float>(f.x), f.v[29][1] = static_cast<float>(f.y), f.v[29][2] = static_cast<float>(f.x + f.w - 1), f.v[29][3] = static_cast<float>(f.y + f.h - 1);
    for (int i = 0; i < 3; ++i) f.v[27][i] = static_cast<float>((row[21] >> (8 * i)) & 0xFFu) / 255.0f;
    static const bool light_log = std::getenv("PS2_FX_LIGHT_LOG") != nullptr;
    if (light_log) std::fprintf(stderr, "[fogcol] %u %06X\n", words[24], row[21] & 0xFFFFFFu);
    const std::uint32_t setup = arena_append(row, sizeof row);
    f.param = push_params({0, 0, setup, f.width, f.height, steps, f.x | (f.y << 16), f.large_w ? f.large_w | (f.large_h << 16) : f.w | (f.h << 16), f.large_w ? 1u : 0u,
                           0u, 0u, 0u, 0u, 0u, 0u, f.large_w ? f2u(map.samples / static_cast<float>(g_scale)) : 0u});
    if (set.effects[ps2::settings::kFxShadows] || ps2::settings::lights_people(set.effects) || f.v[38][3] > 0.0f || map.on()) {
        // Which way each vertex faces, worked out with the vertices (skin.wgsl).
        for (std::uint32_t i = f.hw_from; i < f.hw_to; ++i) {
            if (!g_hw_jobs[i].items) continue;
            auto &record = g_param_records[g_hw_jobs[i].skin_param];
            record[5] = 1;
            std::memcpy(record.data() + 8, f.v, 64);
        }
    }
    if (map.on()) moved_people(f);
    g_seen.clear();
    sent_read_all();
    g_commands.push_back({kFx, static_cast<std::uint32_t>(g_fx_jobs.size()), 0, f.param});
    g_fx_jobs.push_back(f);
    mark_rendered(pages(row[1], row[2], row[3], static_cast<int>(x0), static_cast<int>(y0), static_cast<int>(x1), static_cast<int>(y1)));
}

void image_begin(const State &s) {
    flush_image();
    Image &im = g_image;
    const std::uint64_t buf = s.bitbltbuf, pos = s.trxpos, reg = s.trxreg;
    // A film's picture is sent straight to where it is shown, a strip at a time (page_wide.inl).
    if (const int film = frame_of(static_cast<std::uint32_t>(buf >> 32) & 0x3FFFu); film >= 0) {
        g_page.drawn[film] = g_page.view[film] = false;
        if (g_picture == film) g_picture = -1;   // (whatever is drawn there next begins a picture)
    }
    im = Image{};
    im.dbp = static_cast<std::uint32_t>(buf >> 32) & 0x3FFFu;
    im.dbw = static_cast<std::uint32_t>(buf >> 48) & 0x3Fu;
    im.dpsm = static_cast<std::uint32_t>(buf >> 56) & 0x3Fu;
    im.dsax = static_cast<std::uint32_t>(pos >> 32) & 0x7FFu;
    im.dsay = static_cast<std::uint32_t>(pos >> 48) & 0x7FFu;
    im.rrw = static_cast<std::uint32_t>(reg) & 0xFFFu;
    im.total = im.rrw * (static_cast<std::uint32_t>(reg >> 32) & 0xFFFu);
    im.bpp = bits_per_pixel(im.dpsm);
    im.id = ++g_image_ids ? g_image_ids : ++g_image_ids;
    im.active = im.total != 0;
}

void image_data(const std::uint8_t *data, std::size_t bytes) {
    Image &im = g_image;
    if (!im.active) return;
    if (im.pending.empty() && !im.lead_bits) {
        const std::uint64_t used = queue_upload(data, bytes, 0);
        const std::size_t whole = static_cast<std::size_t>(used / 8);
        if (im.done < im.total && whole < bytes) im.pending.assign(data + whole, data + bytes);
        im.lead_bits = static_cast<std::uint32_t>(used % 8);
        finish_image_if_done();
        return;
    }
    im.pending.insert(im.pending.end(), data, data + bytes);
}

void local_copy(const State &s) {
    if (g_native) return nat_copy(s);
    flush_all();
    ++g_vram_writes;
    const std::uint64_t buf = s.bitbltbuf, pos = s.trxpos, reg = s.trxreg;
    const std::uint32_t w = static_cast<std::uint32_t>(reg) & 0xFFFu, h = static_cast<std::uint32_t>(reg >> 32) & 0xFFFu;
    if (!w || !h) return;
    mark_rendered(pages(static_cast<std::uint32_t>(buf >> 32) & 0x3FFFu, static_cast<std::uint32_t>(buf >> 48) & 0x3Fu, static_cast<std::uint32_t>(buf >> 56) & 0x3Fu,
                        static_cast<int>(pos >> 32) & 0x7FF, static_cast<int>(pos >> 48) & 0x7FF, (static_cast<int>(pos >> 32) & 0x7FF) + static_cast<int>(w) - 1,
                        (static_cast<int>(pos >> 48) & 0x7FF) + static_cast<int>(h) - 1));
    if (g_tween) {
        const auto place = [&](unsigned at, unsigned from) {
            const int x = static_cast<int>(pos >> from) & 0x7FF, y = static_cast<int>(pos >> (from + 16)) & 0x7FF;
            return region(static_cast<std::uint32_t>(buf >> at) & 0x3FFFu, static_cast<std::uint32_t>(buf >> (at + 16)) & 0x3Fu, static_cast<std::uint32_t>(buf >> (at + 24)) & 0x3Fu, x, y, x + static_cast<int>(w) - 1, y + static_cast<int>(h) - 1);
        };
        tween_reads(place(0, 0)), tween_writes(place(32, 32));
    }
    const std::uint32_t read = push_params({static_cast<std::uint32_t>(buf) & 0x3FFFu, static_cast<std::uint32_t>(buf >> 16) & 0x3Fu, static_cast<std::uint32_t>(buf >> 24) & 0x3Fu,
                                            static_cast<std::uint32_t>(pos) & 0x7FFu, static_cast<std::uint32_t>(pos >> 16) & 0x7FFu, w, h});
    const std::uint32_t write = push_params({static_cast<std::uint32_t>(buf >> 32) & 0x3FFFu, static_cast<std::uint32_t>(buf >> 48) & 0x3Fu, static_cast<std::uint32_t>(buf >> 56) & 0x3Fu,
                                             static_cast<std::uint32_t>(pos >> 32) & 0x7FFu, static_cast<std::uint32_t>(pos >> 48) & 0x7FFu, w, h,
                                             static_cast<std::uint32_t>(pos >> 59) & 3u});
    dispatch_linear(kCopyRead, w * h * g_scale * g_scale, read);
    dispatch_linear(kCopyWrite, w * h * g_scale * g_scale, write);
    g_sent.clear();
}

void load_clut(std::uint64_t tex0, std::uint64_t texclut) {
    if (g_native) return nat_load_clut(tex0, texclut);
    flush_image();
    // The same load as the one just found to be held (see below), and nothing has touched GS memory,
    // the palettes or what counts as drawn since: held still. (A soldier's strips come a hundred in
    // a row with a handful of textures.)
    constexpr std::uint64_t kClutBits = 0xFFFFFFE003F00000ull;   // of TEX0: PSM, and from CBP up
    static struct {
        std::uint64_t tex0 = 0, texclut = 0, writes = ~0ull, marks = 0, loads = 0;
    } held_last[4];
    static std::uint64_t loads = 0;
    auto &last = held_last[(tex0 >> 37) & 3u];
    if (last.tex0 == (tex0 & kClutBits) && last.texclut == texclut && last.writes == g_vram_writes && last.marks == g_render_marks && last.loads == loads) return;
    if ((g_clut_top + kClutSlots - g_clut_floor) % kClutSlots + 2 >= kClutSlots) {
        emit_all();
        submit();
    }
    const std::uint32_t psm = static_cast<std::uint32_t>(tex0 >> 20) & 0x3Fu;
    const std::uint32_t cpsm = (static_cast<std::uint32_t>(tex0 >> 51) & 0xFu) == 0 ? PSMCT32 : static_cast<std::uint32_t>(tex0 >> 51) & 0xFu;
    const std::uint32_t next = (g_clut_top + 1) % kClutSlots;
    const std::uint32_t tc = static_cast<std::uint32_t>(texclut);
    const std::uint32_t cbp = static_cast<std::uint32_t>(tex0 >> 37) & 0x3FFFu, csm = static_cast<std::uint32_t>(tex0 >> 55) & 1u;
    const std::uint32_t cbw = tc & 0x3Fu, cou = (tc >> 6) & 0x3Fu, cov = (tc >> 12) & 0x3FFu;
    PreOp op;
    op.clut = true;
    const bool eight = psm == PSMT8 || psm == PSMT8H;
    op.range = csm ? region(cbp, cbw, cpsm, static_cast<int>(cou * 16), static_cast<int>(cov), static_cast<int>(cou * 16 + 255), static_cast<int>(cov))
                   : region(cbp, 1, cpsm, 0, 0, 15, 15);
    // A load that would write what its CLUT rows already hold is dropped. A crowd sets its texture
    // before every strip (a hundred times a soldier), each time a CLUT load of the same palette:
    // 36,000 loads a frame in a 300-soldier battle, nearly all of them repeats. A row (16 entries)
    // holds a load's data for as long as the load is the last to have written the row and GS
    // memory has not been written since: by an upload or a copy (g_vram_writes counts those), or
    // by drawing into the palette's pages (never deduplicated then). PS2_CLUT_DEDUPE=0 turns it off.
    static const bool dedupe = [] { const char *e = std::getenv("PS2_CLUT_DEDUPE"); return !e || std::atoi(e) != 0; }();
    const std::uint64_t load_key = static_cast<std::uint64_t>(cbp) | (static_cast<std::uint64_t>(cpsm) << 14) | (static_cast<std::uint64_t>(csm) << 18) |
                                   (static_cast<std::uint64_t>(eight ? 1u : 0u) << 19) | (static_cast<std::uint64_t>(cbw) << 20) | (static_cast<std::uint64_t>(cou) << 26) |
                                   (static_cast<std::uint64_t>(cov) << 32) | (static_cast<std::uint64_t>(static_cast<std::uint32_t>(tex0 >> 56) & 0x1Fu) << 42) | (1ull << 63);
    const std::uint32_t first_row = static_cast<std::uint32_t>(tex0 >> 56) & 0x1Fu, rows = eight ? 16u : 1u;
    const bool drawn = rendered(op.range);
    if (dedupe && !drawn) {
        bool held = true;
        for (std::uint32_t r = 0; r < rows && held; ++r) {
            const ClutRow &row = g_clut_rows[(first_row + r) & 31u];
            held = row.key == load_key && row.writes == g_vram_writes;
        }
        if (held) {
            last = {tex0 & kClutBits, texclut, g_vram_writes, g_render_marks, loads};
            return;
        }
    }
    ++loads;
    for (std::uint32_t r = 0; r < rows; ++r) g_clut_rows[(first_row + r) & 31u] = {load_key, g_vram_writes};
    // (which rows: as emit_pre() has it)
    const std::uint64_t made = clut_mix(load_key, drawn ? ~++g_clut_odd : g_vram_writes);
    const auto wrote = [&](std::uint32_t row) {
        ClutHalf &h = g_clut_halves[(row >> 4) & 1u];
        std::uint64_t &now = h.row[row & 15u];
        h.rows ^= now;
        now = clut_mix(made, row + 1);
        h.rows ^= now;
    };
    if (eight && (!csm || !(first_row & 15u))) {
        ClutHalf &h = g_clut_halves[csm ? (first_row >> 4) & 1u : 0u];
        h = ClutHalf{};
        h.whole = made;
    } else if (csm) {
        for (std::uint32_t r = 0; r < rows; ++r) wrote((first_row + r) & 31u);
    } else {
        wrote(first_row & 15u);
    }
    const std::uint64_t name = clut_mix(clut_mix(g_clut_halves[0].whole ^ g_clut_halves[0].rows, 1), g_clut_halves[1].whole ^ g_clut_halves[1].rows);
    ClutKept &kept = g_clut_kept[name >> 52];
    static const bool reuse = [] { const char *e = std::getenv("PS2_CLUT_REUSE"); return !e || std::atoi(e) != 0; }();
    if (reuse && dedupe && kept.name == name && kept.serial == g_serial) {
        g_clut_slot = kept.slot;
        ++g_clut_reused;
        return;
    }
    const std::uint32_t rec[10] = {g_clut_slot, next, cbp, cpsm, csm, static_cast<std::uint32_t>(tex0 >> 56) & 0x1Fu, (psm == PSMT8 || psm == PSMT8H) ? 1u : 0u, cbw, cou, cov};
    std::memcpy(op.rec, rec, sizeof rec);
    queue_pre(op);
    kept = {name, g_serial, next};
    g_clut_slot = g_clut_top = next;
    ++g_clut_loads;
}

void texflush() { ++g_texflushes; }

void memory_cleared() {
    if (!g_native) return;
    ++g_nat_writes, ++g_setup_generation;
    nat_forget();
    for (std::uint32_t &b : g_nat_blocks) b = static_cast<std::uint32_t>(g_nat_writes);
}

void flush() {
    if (g_mode == Mode::off) return;
    flush_all();
    submit();
}

void wait_idle() {
    flush_all();
    submit();
    drain();
    std::atomic<bool> done{false};
    WGPUQueueWorkDoneCallbackInfo cb = WGPU_QUEUE_WORK_DONE_CALLBACK_INFO_INIT;
    cb.mode = WGPUCallbackMode_AllowProcessEvents;
    cb.callback = [](WGPUQueueWorkDoneStatus, WGPUStringView, void *flag, void *) { *static_cast<std::atomic<bool> *>(flag) = true; };
    cb.userdata1 = &done;
    wgpuQueueOnSubmittedWorkDone(g_queue, cb);
    wait_until(done);
}

struct PendingDownload {
    WGPUBuffer buffer = nullptr;
    std::uint64_t capacity = 0;
    std::uint8_t *memory = nullptr;
    std::uint32_t offset = 0, bytes = 0, serial = 0;
    std::atomic<bool> busy{false}, ready{false};
} g_pending;

void collect_download() {
    if (!g_pending.busy || !g_pending.ready) return;
    const void *mapped = wgpuBufferGetConstMappedRange(g_pending.buffer, 0, g_pending.bytes);
    if (mapped) std::memcpy(g_pending.memory + g_pending.offset, mapped, g_pending.bytes);
    wgpuBufferUnmap(g_pending.buffer);
    g_pending.busy = g_pending.ready = false;
}

bool download_async(std::uint8_t *memory, std::uint32_t offset, std::uint32_t bytes, std::uint32_t serial) {
    collect_download();
    if (g_pending.busy) return false;
    if (g_pending.capacity < bytes) {
        if (g_pending.buffer) wgpuBufferRelease(g_pending.buffer);
        g_pending.capacity = bytes;
        g_pending.buffer = make_buffer(bytes, WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst);
    }
    flush_all();
    if (g_scale != 1) dispatch_linear(kResolve, bytes / 4, push_params({offset / 4}));
    submit();
    drain();
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(g_device, nullptr);
    wgpuCommandEncoderCopyBufferToBuffer(enc, g_scale == 1 ? g_vram : g_scratch, offset, g_pending.buffer, 0, bytes);
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
    wgpuQueueSubmit(g_queue, 1, &cmd);
    wgpuCommandBufferRelease(cmd);
    wgpuCommandEncoderRelease(enc);
    g_pending.memory = memory;
    g_pending.offset = offset;
    g_pending.bytes = bytes;
    g_pending.serial = serial;
    g_pending.busy = true;
    WGPUBufferMapCallbackInfo cb = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    cb.mode = WGPUCallbackMode_AllowProcessEvents;
    cb.callback = [](WGPUMapAsyncStatus status, WGPUStringView, void *, void *) {
        if (status == WGPUMapAsyncStatus_Success) g_pending.ready = true;
        else g_pending.busy = false;
    };
    wgpuBufferMapAsync(g_pending.buffer, WGPUMapMode_Read, 0, bytes, cb);
    return true;
}

bool finish_download(std::uint32_t serial) {
    if (!g_pending.busy || g_pending.serial != serial) return false;
    WaitTimer timer(kWaitDownload);
    while (g_pending.busy && !g_pending.ready) pump();
    const bool done = g_pending.ready;
    collect_download();
    return done;
}

void download(std::uint8_t *memory, std::uint32_t offset, std::uint32_t bytes) {
    if (g_native) return nat_download();
    flush_all();
    if (g_scale == 1) {
        submit();
        read_back(g_vram, bytes, memory + offset, offset);
        return;
    }
    dispatch_linear(kResolve, bytes / 4, push_params({offset / 4}));
    submit();
    read_back(g_scratch, bytes, memory + offset, offset);
}

void read_state(std::vector<std::uint32_t> &vram, std::uint32_t &scale, std::vector<std::uint32_t> &clut) {
    if (g_native) {  // (gs.cpp's memory has it all: download)
        scale = 1;
        vram.resize(kMemorySize / 4);
        std::memcpy(vram.data(), memory(), kMemorySize);
        clut.assign(g_nat_clut, g_nat_clut + 512);
        return;
    }
    flush_all();
    submit();
    scale = g_scale;
    vram.resize(static_cast<std::size_t>(kMemorySize / 4) * g_scale * g_scale);
    read_back(g_vram, vram.size() * 4, vram.data());
    clut.resize(kClutEntries);
    read_back(g_clut, kClutEntries * 4, clut.data(), static_cast<std::uint64_t>(g_clut_slot) * kClutEntries * 4);
}

void write_state(const std::vector<std::uint32_t> &vram, std::uint32_t scale, const std::vector<std::uint32_t> &clut) {
    if (g_native) {
        for (std::uint32_t i = 0; i < 512 && i < clut.size(); ++i) g_nat_clut[i] = clut[i];
        g_nat_clut_all = 0;
        for (std::uint32_t r = 0; r < 32; ++r) g_nat_clut_rows[r] = nat_hash(g_nat_clut + r * 16, 64, 0x57A7E), g_nat_clut_all ^= nat_mix(g_nat_clut_rows[r], r + 1);
        g_clut_slot = static_cast<std::uint32_t>(g_nat_clut_all);
        return nat_memory_new();
    }
    ++g_vram_writes;
    for (ClutRow &row : g_clut_rows) row = ClutRow{};
    for (ClutHalf &h : g_clut_halves) h = ClutHalf{}, h.whole = ~++g_clut_odd;
    ++g_render_marks;
    wait_idle();
    const std::size_t words = kMemorySize / 4;
    const std::uint32_t from = scale * scale, to = g_scale * g_scale;
    std::fill(std::begin(g_rendered), std::end(g_rendered), false);
    // A page drawn at the higher resolution holds samples that differ within a word; an uploaded
    // texture holds copies of one value in each, and decodes exactly. Marking only the pages that
    // differ leaves a loaded state drawing as the game does when it runs from the start (marking
    // every page kept a crowd's textures undecoded: 0.3 ms of GPU time a frame in a benchmark).
    if (from == to && to > 1 && vram.size() == words * to) {
        constexpr std::size_t kPageWords = 8192 / 4;
        for (std::size_t p = 0; p < std::size(g_rendered) && (p + 1) * kPageWords <= words; ++p) {
            const std::uint32_t *at = vram.data() + p * kPageWords * to;
            bool differs = false;
            for (std::size_t w = 0; w < kPageWords && !differs; ++w, at += to)
                for (std::uint32_t k = 1; k < to; ++k) differs = differs || at[k] != at[0];
            g_rendered[p] = differs;
        }
    }
    if (from == to && vram.size() == words * to) {
        wgpuQueueWriteBuffer(g_queue, g_vram, 0, vram.data(), vram.size() * 4);
    } else {
        std::vector<std::uint32_t> layers(words * to);
        for (std::size_t w = 0; w < words; ++w)
            for (std::uint32_t k = 0; k < to; ++k) layers[w * to + k] = vram[w * from];
        wgpuQueueWriteBuffer(g_queue, g_vram, 0, layers.data(), layers.size() * 4);
    }
    if (clut.size() >= kClutEntries) wgpuQueueWriteBuffer(g_queue, g_clut, static_cast<std::uint64_t>(g_clut_slot) * kClutEntries * 4, clut.data(), kClutEntries * 4);
    wait_idle();
}

void stats() {
    if (g_mode == Mode::off) return;
    drain(2000);
    std::fprintf(stderr, "[gpu] %llu submits, dispatches:", static_cast<unsigned long long>(g_submits));
    for (int i = 0; i < kPipelines; ++i) std::fprintf(stderr, " %s %llu", kEntryPoints[i], static_cast<unsigned long long>(g_dispatches[i]));
    std::fprintf(stderr, "\n");
}

WGPUPresentMode g_waiting_mode = WGPUPresentMode_Fifo, g_free_mode = WGPUPresentMode_Fifo;
bool g_mode_forced = false, g_can_tear = false;
// VSYNC off: at once, whatever the screen is doing; else (a slow screen) the newest picture at its next refresh.
WGPUPresentMode unsynced_mode() { return g_can_tear && !ps2::settings::get().options[ps2::settings::kOptVsync] ? WGPUPresentMode_Immediate : g_free_mode; }

void configure_surface() {
    WGPUSurfaceConfiguration config = WGPU_SURFACE_CONFIGURATION_INIT;
    config.device = g_device;
    config.format = g_surface_format;
    config.usage = WGPUTextureUsage_RenderAttachment;
    config.width = std::max(g_surface_width, 1u);
    config.height = std::max(g_surface_height, 1u);
    config.presentMode = g_present_mode;
    config.alphaMode = WGPUCompositeAlphaMode_Auto;
#ifndef __EMSCRIPTEN__
    // PS2_FRAME_LATENCY=n: frames the swapchain may hold in flight (wgpu default 2).
    WGPUSurfaceConfigurationExtras extras = {};
    extras.chain.sType = static_cast<WGPUSType>(WGPUSType_SurfaceConfigurationExtras);
    extras.desiredMaximumFrameLatency = std::getenv("PS2_FRAME_LATENCY") ? static_cast<std::uint32_t>(std::atoi(std::getenv("PS2_FRAME_LATENCY"))) : 2u;
    config.nextInChain = &extras.chain;
#endif
    wgpuSurfaceConfigure(g_surface, &config);
}

bool attach_surface(const SurfaceTarget &target) {
    if (g_mode != Mode::primary || !g_device) return false;
    drain();
    WGPUSurfaceDescriptor sd = WGPU_SURFACE_DESCRIPTOR_INIT;
#ifdef __EMSCRIPTEN__
    WGPUEmscriptenSurfaceSourceCanvasHTMLSelector canvas = WGPU_EMSCRIPTEN_SURFACE_SOURCE_CANVAS_HTML_SELECTOR_INIT;
    canvas.selector = view(target.selector ? target.selector : "#canvas");
    sd.nextInChain = &canvas.chain;
#else
    WGPUSurfaceSourceXlibWindow xlib = WGPU_SURFACE_SOURCE_XLIB_WINDOW_INIT;
    WGPUSurfaceSourceWaylandSurface wayland = WGPU_SURFACE_SOURCE_WAYLAND_SURFACE_INIT;
    WGPUSurfaceSourceMetalLayer metal = WGPU_SURFACE_SOURCE_METAL_LAYER_INIT;
    WGPUSurfaceSourceWindowsHWND hwnd = WGPU_SURFACE_SOURCE_WINDOWS_HWND_INIT;
    if (target.kind == SurfaceTarget::Win32) {
        hwnd.hinstance = target.display;
        hwnd.hwnd = target.surface;
        sd.nextInChain = &hwnd.chain;
    } else if (target.kind == SurfaceTarget::Metal) {
        metal.layer = target.surface;
        sd.nextInChain = &metal.chain;
    } else if (target.kind == SurfaceTarget::X11) {
        xlib.display = target.display;
        xlib.window = target.window;
        sd.nextInChain = &xlib.chain;
    } else if (target.kind == SurfaceTarget::Wayland) {
        wayland.display = target.display;
        wayland.surface = target.surface;
        sd.nextInChain = &wayland.chain;
    } else {
        return false;
    }
#endif
    g_surface = wgpuInstanceCreateSurface(g_instance, &sd);
    if (!g_surface) return false;
    WGPUSurfaceCapabilities caps = WGPU_SURFACE_CAPABILITIES_INIT;
    if (wgpuSurfaceGetCapabilities(g_surface, g_adapter, &caps) != WGPUStatus_Success || !caps.formatCount) {
        wgpuSurfaceRelease(g_surface);
        g_surface = nullptr;
        return false;
    }
    g_surface_format = caps.formats[0];
    for (std::size_t i = 0; i < caps.formatCount; ++i)
        if (caps.formats[i] == WGPUTextureFormat_BGRA8Unorm || caps.formats[i] == WGPUTextureFormat_RGBA8Unorm) {
            g_surface_format = caps.formats[i];
            break;
        }
    // Pictures wait for the screen's refresh (fifo, always available), so each is shown exactly
    // once; the host times the game's frames by the screen's refresh when it can (host/window.cpp).
    // On a screen slower than the game a newer picture replaces one still waiting (mailbox), so the
    // game keeps its speed. PS2_PRESENT_MODE=fifo|mailbox|immediate overrides.
    g_present_mode = WGPUPresentMode_Fifo;
    for (const WGPUPresentMode wanted : {WGPUPresentMode_Immediate, WGPUPresentMode_Mailbox})
        for (std::size_t i = 0; i < caps.presentModeCount; ++i)
            if (caps.presentModes[i] == wanted) g_free_mode = wanted;
    for (std::size_t i = 0; i < caps.presentModeCount; ++i) g_can_tear = g_can_tear || caps.presentModes[i] == WGPUPresentMode_Immediate;
    if (!target.wait_for_refresh) g_present_mode = unsynced_mode();
    if (const char *mode = std::getenv("PS2_PRESENT_MODE")) {  // fifo | mailbox | immediate
        const WGPUPresentMode forced = mode[0] == 'f' ? WGPUPresentMode_Fifo : mode[0] == 'm' ? WGPUPresentMode_Mailbox : WGPUPresentMode_Immediate;
        for (std::size_t i = 0; i < caps.presentModeCount; ++i)
            if (caps.presentModes[i] == forced) g_present_mode = forced, g_mode_forced = true;
    }
    std::fprintf(stderr, "[gpu] present mode %s\n", g_present_mode == WGPUPresentMode_Fifo ? "fifo" : g_present_mode == WGPUPresentMode_Mailbox ? "mailbox" : "immediate");
    wgpuSurfaceCapabilitiesFreeMembers(caps);
    g_surface_width = target.width;
    g_surface_height = target.height;
    configure_surface();

    WGPUShaderSourceWGSL source = WGPU_SHADER_SOURCE_WGSL_INIT;
    static const std::string blit_source = g_native ? nat_blit_source() : std::string(kBlitShader);
    source.code = view(blit_source.c_str());
    WGPUShaderModuleDescriptor md = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    md.nextInChain = &source.chain;
    WGPUShaderModule module = new_module(md);
    WGPUBindGroupLayoutEntry le[4] = {WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT};
    le[2].binding = 2;
    le[2].visibility = WGPUShaderStage_Fragment;
    le[2].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
    le[0].binding = 0;
    le[0].visibility = WGPUShaderStage_Fragment;
    le[0].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
    le[1].binding = 1;
    le[1].visibility = WGPUShaderStage_Fragment;
    le[1].buffer.type = WGPUBufferBindingType_Uniform;
    if (g_native) {
        le[0].buffer.type = WGPUBufferBindingType_BindingNotUsed;
        le[3].binding = 4;
        le[3].visibility = WGPUShaderStage_Fragment;
        for (const int i : {0, 3}) le[i].texture.sampleType = WGPUTextureSampleType_Float, le[i].texture.viewDimension = WGPUTextureViewDimension_2D;
    }
    WGPUBindGroupLayoutDescriptor ld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    ld.entryCount = g_native ? 4 : 3;
    ld.entries = le;
    WGPUBindGroupLayout layout = wgpuDeviceCreateBindGroupLayout(g_device, &ld);
    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = 1;
    pld.bindGroupLayouts = &layout;
    WGPUPipelineLayout pipeline_layout = wgpuDeviceCreatePipelineLayout(g_device, &pld);
    WGPUColorTargetState color = WGPU_COLOR_TARGET_STATE_INIT;
    color.format = g_surface_format;
    WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
    fragment.module = module;
    fragment.entryPoint = view("fs");
    fragment.targetCount = 1;
    fragment.targets = &color;
    WGPURenderPipelineDescriptor rd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    rd.layout = pipeline_layout;
    rd.vertex.module = module;
    rd.vertex.entryPoint = view("vs");
    rd.fragment = &fragment;
    // (rd and what it points at change on the way: each shader gets its own)
    const auto to_window = [module, vertex = rd.vertex](WGPUPipelineLayout layout, const char *entry, WGPUTextureFormat format) {
        WGPUColorTargetState own = WGPU_COLOR_TARGET_STATE_INIT;
        own.format = format;
        WGPUFragmentState f = WGPU_FRAGMENT_STATE_INIT;
        f.module = module;
        f.entryPoint = view(entry);
        f.targetCount = 1;
        f.targets = &own;
        WGPURenderPipelineDescriptor d = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        d.layout = layout;
        d.vertex = vertex;
        d.fragment = &f;
        return new_render(d);
    };
    shader_later(g_blit, [=] { return to_window(pipeline_layout, "fs", g_surface_format); });
    {
        // FSR: the upscale pass has the blit's own inputs and a 16-bit float target; the sharpen
        // pass has the parameters, the overlay and the upscaled texture, and draws to the window.
        shader_later(g_fsr_easu, [=] { return to_window(pipeline_layout, "fs_easu", WGPUTextureFormat_RGBA16Float); });
        WGPUBindGroupLayoutEntry fe[3] = {WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT};
        fe[0].binding = 1;
        fe[0].visibility = WGPUShaderStage_Fragment;
        fe[0].buffer.type = WGPUBufferBindingType_Uniform;
        fe[1].binding = 2;
        fe[1].visibility = WGPUShaderStage_Fragment;
        fe[1].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
        fe[2].binding = 3;
        fe[2].visibility = WGPUShaderStage_Fragment;
        fe[2].texture.sampleType = WGPUTextureSampleType_Float;
        fe[2].texture.viewDimension = WGPUTextureViewDimension_2D;
        WGPUBindGroupLayoutDescriptor fld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
        fld.entryCount = 3;
        fld.entries = fe;
        g_fsr_layout = wgpuDeviceCreateBindGroupLayout(g_device, &fld);
        WGPUPipelineLayoutDescriptor fpld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
        fpld.bindGroupLayoutCount = 1;
        fpld.bindGroupLayouts = &g_fsr_layout;
        WGPUPipelineLayout fsr_pipeline_layout = wgpuDeviceCreatePipelineLayout(g_device, &fpld);
        shader_later(g_fsr_rcas, [=] { return to_window(fsr_pipeline_layout, "fs_rcas", g_surface_format); });
        shaders_run();
        wgpuPipelineLayoutRelease(fsr_pipeline_layout);
    }
    wgpuShaderModuleRelease(module);
    wgpuPipelineLayoutRelease(pipeline_layout);
    g_blit_params = make_buffer(32, WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    g_overlay = make_buffer(kOverlayPixels * kOverlayMost * kOverlayMost * 4, WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst);
    if (g_native) {  // (which picture it is changes: nat_show)
        g_nat_blit_layout = layout;
        return g_blit != nullptr;
    }
    WGPUBindGroupEntry be[3] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
    be[2].binding = 2;
    be[2].buffer = g_overlay;
    be[2].size = WGPU_WHOLE_SIZE;
    be[0].binding = 0;
    be[0].buffer = g_scratch;
    be[0].size = WGPU_WHOLE_SIZE;
    be[1].binding = 1;
    be[1].buffer = g_blit_params;
    be[1].size = 32;
    WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bd.layout = layout;
    bd.entryCount = 3;
    bd.entries = be;
    g_blit_group = wgpuDeviceCreateBindGroup(g_device, &bd);
    wgpuBindGroupLayoutRelease(layout);
    return g_blit != nullptr;
}

void resize_surface(std::uint32_t width, std::uint32_t height) {
    if (!g_surface || (width == g_surface_width && height == g_surface_height)) return;
    drain();
    g_surface_width = width;
    g_surface_height = height;
    configure_surface();
}

void set_wait_for_refresh(bool wait) {
    const WGPUPresentMode mode = wait ? g_waiting_mode : unsynced_mode();
    if (!g_surface || g_mode_forced || mode == g_present_mode) return;
    drain();
    g_present_mode = mode;
    configure_surface();
    std::fprintf(stderr, "[gpu] present mode %s\n", mode == WGPUPresentMode_Fifo ? "fifo" : mode == WGPUPresentMode_Mailbox ? "mailbox" : "immediate");
}

void leave_out() { g_leave_next = true; }

bool tweens() { return g_tween; }


// A strip of PACKED ST / RGBAQ / XYZF2 vertices nobody has made ready ahead of time: made ready here, so that all of its
// corners stay together, which is how FRAME RATE knows it again.
bool bake_here(const State &s, const std::uint8_t *vertices, std::uint32_t count, BakedRun &run) {
    BakeParams p;
    if (!g_tween || count < 3 || count > 30000 || !bake_params(s, p)) return false;
    static std::vector<std::uint32_t> recs, verts;
    static std::vector<std::uint16_t> first;
    if (first.size() < count) recs.resize(static_cast<std::size_t>(count) * kPrimWords), verts.resize(static_cast<std::size_t>(count) * kVertexWords), first.resize(count);
    run = BakedRun{};
    run.records = bake_strip(p, vertices, count, recs.data(), verts.data(), first.data(), run.tried, run.held, run.box);
    if (z_fine()) {
        for (std::uint32_t k = 0; k < count; ++k) verts[static_cast<std::size_t>(k) * kVertexWords + 7] |= (0x80u | (vertices[static_cast<std::size_t>(k) * 48 + 40] & 15u)) << 8;
        g_baked_fine = run.tried && run.records;
    }
    run.vertices = vertices, run.count = count, run.recs = recs.data(), run.verts = verts.data(), run.first = first.data();
    run.xyoffset = p.xyoffset, run.scissor = p.scissor, run.scale = p.scale, run.prim = p.prim;
    return true;
}
void draws_on(std::uint32_t block) {
    const int frame = frame_of(block);
    if (frame < 0 || frame == g_picture) return;
    menu_begins(frame);
    flush_all();   // (what is still to be drawn belongs to the other one)
    if (g_tween) tween_close();
    tween_switch();
    if (g_tween) tween_open();
    g_picture = frame;
    g_left_out[frame] = std::exchange(g_leave_next, false);
}
bool left_out(std::uint32_t block) { return left_out_frame(block); }

bool has_surface() { return g_surface != nullptr; }

void park() {
    if (g_mode != Mode::off) drain(2000);
}

void set_overlay(const std::uint32_t *rgba, std::uint32_t times) {
    std::lock_guard<std::mutex> lock(g_overlay_mutex);
    g_overlay_on = rgba != nullptr;
    if (rgba) {
        g_overlay_times = std::min(times, kOverlayMost);
        g_overlay_pixels.assign(rgba, rgba + kOverlayPixels * g_overlay_times * g_overlay_times);
        g_overlay_dirty = true;
    }
}

bool present(const DisplaySource &src) {
    if (!g_surface) return false;
    if (g_surface_lost) {
        drain();
        g_surface_lost = false;
        configure_surface();
    }
    if (g_native) nat_before_shown(src);
    flush_all();
    // FRAME RATE: the picture that is shown has all its parts by now. What belongs to the next goes on waiting.
    if (g_tween && (frame_of(src.fbp) < 0 || frame_of(src.fbp) == g_picture)) tween_close();
    if (g_native && g_tween && !g_tween_open && !g_commands.empty()) submit(nullptr, true);  // (a film's picture: it belongs to none of the game's)
    const std::uint32_t current = field_base(g_field), previous = field_base(g_field + 1);
    static const bool weave_off = std::getenv("PS2_NO_DEINTERLACE") != nullptr;
    // With the game's own half-line shift between frames switched off (settings::no_interlacing) every frame is a whole
    // picture: averaging it with the one before would only smear movement.
    const bool blend = src.halved && g_have_previous && g_last_width == src.width && g_last_height == src.height && !weave_off && !settings::no_interlacing();
    std::vector<std::array<std::uint32_t, kParamStride / 4>> params;
    if (g_tween) std::swap(params, g_param_records);  // (this one has a job to itself)
    const std::uint32_t param = push_params({src.fbp, src.fbw, src.psm, src.dbx, src.dby, src.width, src.height, src.halved ? 1u : 0u, current});
    const Command show{kDisplay, (src.width * g_scale + 7) / 8, (src.height * g_scale + 7) / 8, param};
    if (!g_tween && !g_native) g_commands.push_back(show);
    const float sw = static_cast<float>(g_surface_width), sh = static_cast<float>(g_surface_height);
    // 16:9 only while the game draws a wide picture (settings::wide_scene); 4:3 pictures get bars at the sides.
    const bool widescreen = g_options.widescreen && menu_shape(frame_of(src.fbp), settings::wide_scene());
    if (static const bool tell = std::getenv("PS2_PAGE_LOG") != nullptr; tell) {   // (test aid: every change of what is shown)
        static int was = -1;
        static std::uint64_t pictures = 0;
        const int frame = frame_of(src.fbp), now = !widescreen ? 0 : frame >= 0 && g_page.view[frame] ? 2 : 1;
        if (now != was) std::fprintf(stderr, "[page] frame %llu: %s (after %llu pictures)\n", static_cast<unsigned long long>(frame_count()), now == 0 ? "4:3, a film" : now == 1 ? "a page, wide" : "a view, wide", static_cast<unsigned long long>(std::exchange(pictures, 0)));
        was = now, ++pictures;
    }
    const float aspect = widescreen ? 16.0f / 9.0f : 4.0f / 3.0f;
    const float vw = std::min(sw, sh * aspect), vh = vw / aspect;
    PresentInfo shown{{src.width * g_scale, src.height * g_scale, current, previous, blend ? 1u : 0u, static_cast<std::uint32_t>(vw), static_cast<std::uint32_t>(vh),
                             ps2::video_options() | (settings::fsr() ? 2u : 0u) | (settings::fsr_softness() << 16)},
                            sw, sh, widescreen};
    if (g_native) shown.blit[2] = nat_shown(src), shown.blit[3] = shown.blit[2] | 0x40000000u, g_nat_shown = src.fbp;
    ++g_field;
    g_have_previous = true;
    g_last_width = src.width;
    g_last_height = src.height;
    if (g_tween) {
        Job *job = take_job();
        job->frame = frame_count();
        job->tween = job->present = true;
        job->shown = shown;
        job->started = src.started;
        job->frame_buffer = frame_of(src.fbp);
        if (!g_native) job->commands.push_back(show);
        job->nat_shown = src.fbp;
        std::swap(job->params, g_param_records);
        std::swap(params, g_param_records);
        post_submit(job);
        return true;
    }
    if (g_profile_out) submit();  // PS2_GPU_PROFILE times plain submits only: keep the frame's work out of the present submit
    submit(&shown);
    return true;
}

}
namespace ps2::tween {
void screen(const Screen &s) {
    using namespace ps2::gs::gpu;
    const std::lock_guard<std::mutex> hold(g_screen_mutex);
    g_screen = s;
    g_screen_rate = s.hz, g_screen_waits = s.waits;
}
void frame_started(std::uint64_t ns) { ps2::gs::gpu::g_frame_started.store(ns, std::memory_order_relaxed); }
std::uint64_t frame_started() { return ps2::gs::gpu::g_frame_started.load(std::memory_order_relaxed); }
bool marks() { return ps2::gs::gpu::tween_options().forced || ps2::settings::frame_rate() > 60; }
double shown() { return static_cast<double>(ps2::gs::gpu::g_shown_pictures.load(std::memory_order_relaxed)); }
}
namespace ps2::gs::gpu {

double busy_ms() { return static_cast<double>(g_gpu_ns) / 1e6; }
double room_wait_ms() { return static_cast<double>(g_room_ns) / 1e6; }
double handing_ms() { return static_cast<double>(g_handing_ns - std::min(g_screen_ns.load(), g_handing_ns.load())) / 1e6; }

struct Copy {
    WGPUBuffer buffer = nullptr;
    std::uint64_t size = 0, order = 0;
    std::uint32_t width = 0, height = 0;
    std::atomic<bool> busy{false}, ready{false};
};
Copy g_copies[3];
std::uint64_t g_copy_order = 0;

bool display_async(const DisplaySource &src, std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height) {
    if (g_native) return nat_display(src, rgba, width, height);
#ifdef __EMSCRIPTEN__
    wgpuInstanceProcessEvents(g_instance);
#else
    wgpuDevicePoll(g_device, false, nullptr);
#endif
    Copy *newest = nullptr;
    for (Copy &c : g_copies)
        if (c.ready && (!newest || c.order > newest->order)) newest = &c;
    if (newest) {
        const std::uint64_t bytes = static_cast<std::uint64_t>(newest->width) * newest->height * 4;
        const void *mapped = wgpuBufferGetConstMappedRange(newest->buffer, 0, bytes);
        if (mapped) {
            rgba.resize(static_cast<std::size_t>(newest->width) * newest->height);
            std::memcpy(rgba.data(), mapped, bytes);
            width = newest->width;
            height = newest->height;
        }
        for (Copy &c : g_copies)
            if (c.ready && c.order <= newest->order) {
                wgpuBufferUnmap(c.buffer);
                c.ready = c.busy = false;
            }
        if (!mapped) newest = nullptr;
    }
    Copy *slot = nullptr;
    for (Copy &c : g_copies)
        if (!c.busy) slot = &c;
    if (slot) {
        const std::uint64_t bytes = static_cast<std::uint64_t>(src.width) * src.height * g_scale * g_scale * 4;
        if (slot->size < bytes) {
            if (slot->buffer) wgpuBufferRelease(slot->buffer);
            slot->size = bytes;
            slot->buffer = make_buffer(bytes, WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst);
        }
        flush_all();
    if (g_tween) tween_close(), drain();  // (runs without a window)
        const std::uint32_t param = push_params({src.fbp, src.fbw, src.psm, src.dbx, src.dby, src.width, src.height, src.halved ? 1u : 0u});
        sent_read_all(), g_commands.push_back({kDisplay, (src.width * g_scale + 7) / 8, (src.height * g_scale + 7) / 8, param});
        submit();
        drain();
        WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(g_device, nullptr);
        wgpuCommandEncoderCopyBufferToBuffer(enc, g_scratch, 0, slot->buffer, 0, bytes);
        WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
        wgpuQueueSubmit(g_queue, 1, &cmd);
        wgpuCommandBufferRelease(cmd);
        wgpuCommandEncoderRelease(enc);
        slot->busy = true;
        slot->order = ++g_copy_order;
        slot->width = src.width * g_scale;
        slot->height = src.height * g_scale;
        WGPUBufferMapCallbackInfo cb = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
        cb.mode = WGPUCallbackMode_AllowProcessEvents;
        cb.callback = [](WGPUMapAsyncStatus status, WGPUStringView, void *copy, void *) {
            Copy &c = *static_cast<Copy *>(copy);
            if (status == WGPUMapAsyncStatus_Success) c.ready = true;
            else c.busy = false;
        };
        cb.userdata1 = slot;
        wgpuBufferMapAsync(slot->buffer, WGPUMapMode_Read, 0, bytes, cb);
    }
    return newest != nullptr;
}

bool display(const DisplaySource &src, std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height) {
    if (g_native) return nat_display(src, rgba, width, height);
    flush_all();
    if (g_tween) tween_close(), drain();  // (runs without a window)
    const std::uint32_t param = push_params({src.fbp, src.fbw, src.psm, src.dbx, src.dby, src.width, src.height, src.halved ? 1u : 0u});
    sent_read_all(), g_commands.push_back({kDisplay, (src.width * g_scale + 7) / 8, (src.height * g_scale + 7) / 8, param});
    submit();
    width = src.width * g_scale;
    height = src.height * g_scale;
    rgba.resize(static_cast<std::size_t>(width) * height);
    read_back(g_scratch, rgba.size() * 4, rgba.data());
    return true;
}

}

#if defined(_WIN32) && !defined(__EMSCRIPTEN__)
// What the graphics library finds when it opens this program as its shader compiler (shader_cache.inl).
extern "C" __declspec(dllexport) HRESULT STDAPICALLTYPE DxcCreateInstance(REFCLSID what, REFIID iid, LPVOID *out) { return ps2::gs::gpu::create_compiler(what, iid, out); }
#endif
