#pragma once

#include "cpu.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ps2 {

inline constexpr std::uint64_t kEeClock = 294912000ull;
inline constexpr std::uint32_t kHandlerReturn = 0x00001000u;
inline constexpr std::uint32_t kIdle = 0x00001010u;

extern Cpu g_cpu;

struct Press {
    std::uint64_t frame;
    std::uint32_t frames;
    std::uint16_t buttons;
    std::uint8_t stick = 0;
};

struct Patch {
    std::uint8_t place;
    std::uint8_t bytes;
    std::uint32_t address;
    std::uint64_t value;
};

struct AxisPress {
    std::uint64_t frame;
    std::uint32_t frames;
    int axis;
    std::uint8_t value;
};

struct Options {
    bool trace_syscalls = false;
    bool trace_io = false;
    bool trace_threads = false;
    bool pal = true;
    bool widescreen = false;
    bool rate_forced = false;
    std::uint64_t max_frames = 0;
    std::string misses_path;
    std::string disc_path;
    std::string original_disc_path;  // a second disc shown together with the first (disc::add)
    bool trace_iop_modules = false;
    bool trace_iop_hle = false;
    std::string frames_dir;
    std::uint32_t frame_every = 60;
    std::vector<Press> presses;
    std::vector<AxisPress> axis_presses;
    std::vector<Patch> patches;
    std::function<void()> on_vblank;
    std::function<void(const std::string &name, const std::uint8_t *code, std::size_t size)> on_vu_program;
    std::string memcard_path;
    std::function<void(int done, int all)> on_shaders;   // shaders are being made (only when it takes a while); done < 0: ready
    std::function<void()> on_no_card;  // Windows has no working driver for a graphics card: all there is draws with the processor
    std::function<void()> on_memcard_saved;
    std::function<void(int)> on_ask_exit;   // whether to leave the game: 0 NO is chosen, 1 YES, -1 it is not asked any more
    std::string save_state_path;
    std::uint64_t save_state_frame = 0;
};

extern Options g_options;

struct ThreadContext {
    Reg128 r[32];
    Reg128 hi, lo;
    std::uint32_t sa, pc;
    std::uint32_t f[32];
    std::uint32_t facc, fcr31;
};

void save_context(const Cpu &c, ThreadContext &t);
void load_context(Cpu &c, const ThreadContext &t);

std::uint64_t now();
// PS2_VU_REPLAY: compare and time native VU1 replacements on captured calls (see vu_micro.cpp).
int vu_replay(const char *path);
// EE cycle rate in percent (100 = PS2 speed); higher gives the game more EE time per frame.
void set_ee_rate(std::uint32_t percent);
std::uint64_t hblank_cycles();
void set_budget(Cpu &c, std::int64_t cycles);
void schedule(int event, std::uint64_t at, std::function<void()> action);
std::uint64_t scheduled_at(int event);
bool preempt(Cpu &c);

bool has_code(std::uint32_t pc);
void raise_intc(unsigned cause);
void request_reschedule();
void request_iop_sync();
void sync_iop();

bool load_elf(const std::string &path, std::uint32_t &entry);
void boot(std::uint32_t entry, const std::vector<std::string> &args);
int run();
void halt(const std::string &reason);
bool save_state(const std::string &path);
bool load_state(const std::string &path);
bool load_state(const std::uint8_t *data, std::size_t size);
bool halted();
const std::string &halt_reason();
std::uint64_t frame_count();

bool display_frame(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);

struct WindowTarget {
    enum Kind { X11, Wayland, Canvas, Metal, Win32 } kind = X11;  // Win32: display = HINSTANCE, surface = HWND
    void *display = nullptr;
    std::uint64_t window = 0;
    void *surface = nullptr;
    const char *selector = nullptr;
    std::uint32_t width = 0, height = 0;
    // Pictures wait for the screen's refresh (present mode fifo), each shown exactly once; false:
    // a newer picture replaces one still waiting (mailbox), for a screen slower than the game.
    bool wait_for_refresh = true;
};

// Lets the WebGPU renderer present straight to a window or canvas instead of handing frames back.
bool attach_window(const WindowTarget &target);
// Opens and, after a moment, closes the disc tray (a disc swap onto the same image).
void cycle_disc_tray();
// Host overlay over the game picture: 640x448 RGBA, or nullptr to hide (GPU presentation only).
void set_overlay(const std::uint32_t *rgba, std::uint32_t times = 1);  // times: that many times as fine
void resize_window(std::uint32_t width, std::uint32_t height);
void set_wait_for_refresh(bool wait);   // whether pictures wait for the screen
// Waits (at most a couple of seconds) until no frame is on its way to the window any more. Call
// before destroying the window: presents run on the GPU thread.
void detach_window();
bool present_frame();
void init_graphics();
void start_render_thread();
void start_vu_thread();
void run_vu_thread();
// PS2_HITCH_LOG=<ms>: the threshold (0: off), and a note for the log of something that took time
// once (a new buffer, a first use); printed when it took at least a quarter of a millisecond.
double hitch_log_ms();
void hitch_note(const char *what, double ms, double amount = 0.0);
// Which cores the calling thread should have (thread_class.cpp).
// (spare: as urgent as critical, but on the slow cores of a processor that has both kinds.)
enum class ThreadClass { critical, background, spare };
void set_thread_class(ThreadClass kind);
// How many slow cores there are beside the fast ones (0: all alike).
unsigned slow_processors();
// Logical processors the process may use (its affinity mask when narrowed): sizes the thread pools.
unsigned logical_processors();
// How much waits spin before they sleep, in percent of the full spins (fewer on a PC with few
// processors; PS2_SPIN=<percent>), and a full spin count scaled by it.
unsigned spin_percent();
int spins(int full);
// PS2_SAMPLE=<file>: a sampling profile of the whole process, from start_sampler() to stop_sampler() (Windows).
// The thread that calls mark_guest_thread() (the one running the game's code) also gets the game's
// own callers noted with each sample.
void start_sampler();
void stop_sampler();
void mark_guest_thread();
// PS2_FRAME_TIMES=<file> (thread_class.cpp): kind 0 = an emulated vblank (a = vblank number, b = the
// game's frame counter), kind 1 = a picture presented (a = its vblank number), kind 2 = a refresh of
// the screen at at_ns (steady_clock nanoseconds; a = the refresh period in ns); one thread per kind.
// Written by write_frame_times() when the window closes.
bool frame_times_on();
void note_frame_time(int kind, std::uint32_t a, std::uint32_t b, std::int64_t at_ns = -1);
void write_frame_times();
double vu_thread_idle_ms();
// Time the thread that runs VIF1 spent waiting on its workers' pipeline (vu_units.cpp): idle time too.
void add_vu_idle_ms(double ms);
void add_emu_paced_ms(double ms);
double emu_thread_idle_ms();
unsigned long game_thread_id();  // the thread the game's code runs on, for the profiler
double thread_waited_ms(int role);
std::uint64_t vu1_interpreted_calls();
// Native VU programs that had to rerun on their exact path (dw3_native_vu.cpp).
std::uint64_t native_vu_reruns();
std::uint64_t native_vu_calls();
void post_present();
enum class Rendered { idle, presented, busy };
Rendered render_pending(bool surface, const std::function<void(const std::uint32_t *rgba, std::uint32_t width, std::uint32_t height)> &copy,
                        const std::function<void()> &before_present, double budget_ms);
void wait_render_work(int timeout_ms);
void wake_render_thread();
bool copy_frame(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
bool parse_press(const std::string &spec, Press &press);
bool parse_axis(const std::string &spec, AxisPress &press);
bool load_patches(const std::string &path);
double gpu_busy_ms();
// Of the drawing: how long its thread waited for the jobs before to be handed over, and how long handing them
// over took (without the wait for the screen).
double drawing_room_ms();
double drawing_handing_ms();
void browser_yield();
std::uint64_t frames_run();
std::uint64_t primitives_drawn();
// The game's own frame counter, or 0 when it is not known for this game. It steps once per game
// frame: when the emulated CPU cannot finish a game frame within one screen refresh the game takes
// two or more and plays in slow motion while the refresh rate stays at 60.
std::uint32_t game_frame_counter();
// pad 0 is the first controller port, pad 1 the second, which starts unplugged
void set_pad_buttons(std::uint16_t pressed, int pad = 0);
void set_pad_axis(int axis, std::uint8_t value, int pad = 0);
void set_pad_pressure(int button, std::uint8_t value, int pad = 0);
void set_pad_connected(int pad, bool connected);
std::uint16_t pad_rumble(int pad = 0);
void set_audio_sink(std::function<void(const std::int16_t *samples, std::size_t frames)> sink);

}
