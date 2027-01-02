#include "watchdog.hpp"
#include "window.hpp"
#include "settings_page.hpp"

#include "ps2/buttons.hpp"
#include "ps2/settings.hpp"
#include "ps2/system.hpp"
#include "ps2/tween.hpp"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN  // before SDL_syswm.h pulls in windows.h
#define NOMINMAX
#endif
#define SDL_MAIN_HANDLED  // the runner has its own main()
#include <SDL.h>
#include <SDL_syswm.h>
#ifdef _WIN32
#include <windows.h>
#include <dwmapi.h>
#include <psapi.h>
#pragma comment(lib, "dwmapi.lib")
#else
#include <sys/resource.h>
#include <unistd.h>
#endif
#ifdef __APPLE__
#include <SDL_metal.h>
#include <mach/mach.h>
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <utility>
#include <vector>

#if defined(__LLVM_INSTR_PROFILE_GENERATE)
extern "C" int __llvm_profile_write_file(void);  // (the profile runtime of a profile-guided build's training build)
#endif

namespace {

enum Button : std::uint16_t {
    kSelect = 1u << 0, kL3 = 1u << 1, kR3 = 1u << 2, kStart = 1u << 3,
    kUp = 1u << 4, kRight = 1u << 5, kDown = 1u << 6, kLeft = 1u << 7,
    kL2 = 1u << 8, kR2 = 1u << 9, kL1 = 1u << 10, kR1 = 1u << 11,
    kTriangle = 1u << 12, kCircle = 1u << 13, kCross = 1u << 14, kSquare = 1u << 15,
};

struct KeyBinding {
    SDL_Scancode key;
    std::uint16_t button;
};

constexpr KeyBinding kKeys[] = {
    {SDL_SCANCODE_UP, kUp},         {SDL_SCANCODE_DOWN, kDown},     {SDL_SCANCODE_LEFT, kLeft},
    {SDL_SCANCODE_RIGHT, kRight},   {SDL_SCANCODE_Z, kCross},       {SDL_SCANCODE_X, kCircle},
    {SDL_SCANCODE_A, kSquare},      {SDL_SCANCODE_S, kTriangle},    {SDL_SCANCODE_Q, kL1},
    {SDL_SCANCODE_W, kR1},          {SDL_SCANCODE_1, kL2},          {SDL_SCANCODE_2, kR2},
    {SDL_SCANCODE_3, kL3},
    {SDL_SCANCODE_RETURN, kStart},  {SDL_SCANCODE_BACKSPACE, kSelect},
};

struct PadBinding {
    SDL_GameControllerButton button;
    std::uint16_t mask;
};

constexpr PadBinding kPadButtons[] = {
    {SDL_CONTROLLER_BUTTON_A, kCross},          {SDL_CONTROLLER_BUTTON_B, kCircle},
    {SDL_CONTROLLER_BUTTON_X, kSquare},         {SDL_CONTROLLER_BUTTON_Y, kTriangle},
    {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, kL1},  {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, kR1},
    {SDL_CONTROLLER_BUTTON_LEFTSTICK, kL3},     {SDL_CONTROLLER_BUTTON_RIGHTSTICK, kR3},
    {SDL_CONTROLLER_BUTTON_BACK, kSelect},      {SDL_CONTROLLER_BUTTON_START, kStart},
    {SDL_CONTROLLER_BUTTON_DPAD_UP, kUp},       {SDL_CONTROLLER_BUTTON_DPAD_DOWN, kDown},
    {SDL_CONTROLLER_BUTTON_DPAD_LEFT, kLeft},   {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, kRight},
};

SDL_Window *g_window = nullptr;
SDL_Renderer *g_renderer = nullptr;
SDL_Texture *g_texture = nullptr;
SDL_AudioDeviceID g_audio = 0;
// the keyboard drives the first controller port along with the first game controller, a second one is player 2
SDL_GameController *g_pads[2] = {};
std::uint32_t g_tex_w = 0, g_tex_h = 0;
std::uint64_t g_last = 0;
std::vector<std::uint32_t> g_pixels;
bool g_gpu_present = false;

// Following the screen's refresh. On its own the game times its frames by the PC's clock at the
// console's 60 a second, while a screen refreshes by its own clock, never at exactly the same rate
// (a 60 Hz TV here: 59.9992 Hz). Pictures that replace each other (mailbox) then slowly slide
// against the refreshes, and around each crossing small differences in when a picture is ready
// decide whether it is shown twice or not at all: stutter for a minute or two at a time, even on a
// fast PC. So pictures wait for the refresh (present mode fifo, gpu.cpp), each shown exactly once,
// and when the screen runs at 60 Hz or a clean multiple (120, 180, 240) the game's frames are timed
// by the screen: its refresh period, each frame steered to start just after a refresh (pace). At
// other rates (75, 144 Hz) the game keeps its own 60 a second (smooth with G-Sync or FreeSync). A
// screen slower than the game (30 or 50 Hz) gets mailbox instead, so the game keeps its speed. The
// sound stays in step either way (AudioStretch). Nothing to set: PS2_DISPLAY_SYNC=0 brings back the
// old timing (own timer, mailbox) for comparisons.
std::atomic<std::uint64_t> g_frame_period{0};  // counter ticks per game frame while following the screen, 0 = own timer
double g_screen_hz = 0.0;                       // the window's screen, 0 = unknown (window thread)

bool display_sync_enabled() {
    static const bool enabled = [] { const char *e = std::getenv("PS2_DISPLAY_SYNC"); return !e || std::atoi(e) != 0; }();
    return enabled && ps2::settings::get().options[ps2::settings::kOptVsync] != 0;
}

double game_rate() { return ps2::g_options.pal ? 50.0 : 60.0; }

#ifdef _WIN32
// The desktop compositor's timing: the counter at a recent refresh, and the refresh period, both in
// performance counter ticks (SDL_GetPerformanceCounter's on Windows).
bool compositor_timing(std::uint64_t &vblank, std::uint64_t &period) {
    DWM_TIMING_INFO info{};
    info.cbSize = sizeof info;
    if (FAILED(DwmGetCompositionTimingInfo(nullptr, &info)) || !info.qpcRefreshPeriod) return false;
    vblank = info.qpcVBlank;
    period = info.qpcRefreshPeriod;
    return true;
}
#endif

// On the window's thread at start and about once a second (the window may move to another screen,
// or the screen change mode).
void update_display_clock() {
    double hz = 0.0;
    std::uint64_t period = 0;
    SDL_DisplayMode mode{};
    const int display = g_window ? SDL_GetWindowDisplayIndex(g_window) : -1;
    const int mode_hz = display >= 0 && SDL_GetCurrentDisplayMode(display, &mode) == 0 ? mode.refresh_rate : 0;
#ifdef _WIN32
    std::uint64_t vblank = 0, refresh = 0;
    if (compositor_timing(vblank, refresh)) {
        const double measured = static_cast<double>(SDL_GetPerformanceFrequency()) / static_cast<double>(refresh);
        // The compositor times the main screen: it speaks for the window's screen only if that runs
        // at the same rate (SDL gives whole hertz, 59 for 59.94).
        if (mode_hz <= 0 || std::fabs(mode_hz - measured) < 1.5) {
            hz = measured;
            // Within 0.3% (59.94 Hz is 0.1% off), which the sound can follow (AudioStretch: at most 0.5%).
            for (std::uint64_t n = 1; display_sync_enabled() && n <= 4 && !period; ++n)
                if (std::fabs(hz / static_cast<double>(n) - game_rate()) < 0.003 * game_rate()) period = refresh * n;
        }
    }
#endif
    if (hz == 0.0) hz = mode_hz;
    g_screen_hz = hz;
    const std::uint64_t before = g_frame_period.exchange(period, std::memory_order_relaxed);
    static double logged = -1.0;
    // (the compositor's measured period wanders by a counter tick from one reading to the next)
    if ((before != 0) == (period != 0) && std::fabs(logged - hz) < 0.05) return;
#ifdef _WIN32
    static bool measured = false;
    if (!measured && period) {  // what reading the timing costs (pace reads it every frame)
        measured = true;
        const std::uint64_t from = SDL_GetPerformanceCounter();
        for (int i = 0; i < 100; ++i) compositor_timing(vblank, refresh);
        std::fprintf(stderr, "[display] reading the compositor's timing takes %.1f us\n",
                     static_cast<double>(SDL_GetPerformanceCounter() - from) * 1e4 / static_cast<double>(SDL_GetPerformanceFrequency()));
    }
#endif
    logged = hz;
    if (period)
        std::fprintf(stderr, "[display] the screen refreshes at %.5f Hz: the game's frames follow it (%.4f ms each)\n", hz,
                     static_cast<double>(period) * 1000.0 / static_cast<double>(SDL_GetPerformanceFrequency()));
    else if (hz > 0.0)
        std::fprintf(stderr, "[display] the screen refreshes at %.3f Hz: the game keeps its own %.0f frames a second\n", hz, game_rate());
    else
        std::fprintf(stderr, "[display] the screen's refresh rate is unknown: the game keeps its own %.0f frames a second\n", game_rate());
}

std::uint64_t steady_ns(std::uint64_t t) {  // a moment of the performance counter, as the steady clock has it
    const std::uint64_t f = SDL_GetPerformanceFrequency();
    return t / f * 1000000000ull + t % f * 1000000000ull / f;
}
bool wait_for_refresh();
// FRAME RATE (ps2/tween.hpp) goes by the screen, too. PS2_TWEEN_HZ=<n> (test aid): as on a screen of that rate, without waiting for it.
void tell_screen() {
    static const double pretended = [] { const char *e = std::getenv("PS2_TWEEN_HZ"); return e ? std::atof(e) : 0.0; }();
    ps2::tween::Screen s;
    s.hz = pretended > 0 ? pretended : g_screen_hz;
    s.waits = pretended > 0 ? false : wait_for_refresh();
    s.follows = pretended > 0 ? 0 : steady_ns(g_frame_period.load(std::memory_order_relaxed));
#ifdef _WIN32
    s.timing = [](std::uint64_t &refresh, std::uint64_t &period) {
        if (!compositor_timing(refresh, period)) return false;
        refresh = steady_ns(refresh), period = steady_ns(period);
        return true;
    };
#endif
    ps2::tween::screen(s);
}

// PS2_FRAME_TIMES: the screen's latest refresh, once a frame (emulation thread), to see where the
// pictures fall against the refreshes.
void note_refresh() {
#ifdef _WIN32
    static const bool on = ps2::frame_times_on();
    std::uint64_t vblank = 0, period = 0;
    if (!on || !compositor_timing(vblank, period) || !vblank) return;
    const std::uint64_t f = SDL_GetPerformanceFrequency();
    const auto ns = [f](std::uint64_t t) { return static_cast<std::int64_t>(t / f * 1000000000ull + t % f * 1000000000ull / f); };  // as steady_clock
    ps2::note_frame_time(2, static_cast<std::uint32_t>(ns(period)), 0, ns(vblank));
#endif
}

// Pictures wait for the refresh unless the screen is slower than the game (or the old timing was
// asked for). Decided when the window opens, before the game has picked NTSC or PAL: against 60.
bool wait_for_refresh() { return display_sync_enabled() && !(g_screen_hz > 0.0 && g_screen_hz < 0.99 * 60.0); }

// Where moment `t` falls against the screen's refreshes: how far it is past the aimed moment, a
// sixteenth of a refresh (about a millisecond) after a refresh, in counter ticks within half a
// refresh either way. False when the compositor's timing is not to be had, or stale.
bool refresh_phase(std::uint64_t t, std::uint64_t now, std::int64_t &error, std::int64_t &refresh) {
#ifdef _WIN32
    std::uint64_t vblank = 0, period = 0;
    if (!compositor_timing(vblank, period) || !vblank || (now > vblank && now - vblank > SDL_GetPerformanceFrequency())) return false;
    refresh = static_cast<std::int64_t>(period);
    error = (static_cast<std::int64_t>(t) - static_cast<std::int64_t>(vblank) - refresh / 16) % refresh;
    if (error < 0) error += refresh;
    if (error > refresh / 2) error -= refresh;
    return true;
#else
    (void)t, (void)now, (void)error, (void)refresh;
    return false;
#endif
}

bool create_renderer() {
    g_renderer = SDL_CreateRenderer(g_window, -1, SDL_RENDERER_ACCELERATED);
    if (!g_renderer) g_renderer = SDL_CreateRenderer(g_window, -1, SDL_RENDERER_SOFTWARE);
    if (!g_renderer) {
        std::fprintf(stderr, "SDL: %s\n", SDL_GetError());
        return false;
    }
    return true;
}

bool attach_gpu() {
    if (std::getenv("PS2_SDL_RENDERER")) return false;
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (!SDL_GetWindowWMInfo(g_window, &info)) return false;
    ps2::WindowTarget target;
    target.wait_for_refresh = wait_for_refresh();
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(g_window, &w, &h);
    target.width = static_cast<std::uint32_t>(w);
    target.height = static_cast<std::uint32_t>(h);
#ifdef __APPLE__
    if (info.subsystem == SDL_SYSWM_COCOA) {
        SDL_MetalView view = SDL_Metal_CreateView(g_window);
        if (!view) return false;
        target.kind = ps2::WindowTarget::Metal;
        target.surface = SDL_Metal_GetLayer(view);
        SDL_Metal_GetDrawableSize(g_window, &w, &h);
        target.width = static_cast<std::uint32_t>(w);
        target.height = static_cast<std::uint32_t>(h);
        return target.surface && ps2::attach_window(target);
    }
#endif
    switch (info.subsystem) {
#if defined(SDL_VIDEO_DRIVER_WINDOWS)
    case SDL_SYSWM_WINDOWS:
        target.kind = ps2::WindowTarget::Win32;
        target.display = info.info.win.hinstance;
        target.surface = info.info.win.window;
        break;
#endif
#if defined(SDL_VIDEO_DRIVER_X11)
    case SDL_SYSWM_X11:
        target.kind = ps2::WindowTarget::X11;
        target.display = info.info.x11.display;
        target.window = static_cast<std::uint64_t>(info.info.x11.window);
        break;
#endif
#if defined(SDL_VIDEO_DRIVER_WAYLAND)
    case SDL_SYSWM_WAYLAND:
        target.kind = ps2::WindowTarget::Wayland;
        target.display = info.info.wl.display;
        target.surface = info.info.wl.surface;
        break;
#endif
    default:
        std::fprintf(stderr, "[window] no GPU surface for SDL window subsystem %d\n", static_cast<int>(info.subsystem));
        return false;
    }
    const bool attached = ps2::attach_window(target);
    std::fprintf(stderr, "[window] GPU surface %s (subsystem %d)\n", attached ? "attached" : "failed", static_cast<int>(info.subsystem));
    return attached;
}

std::uint8_t axis(SDL_GameController *pad, SDL_GameControllerAxis a) {
    const int v = SDL_GameControllerGetAxis(pad, a);
    return static_cast<std::uint8_t>(std::clamp((v + 32768) >> 8, 0, 255));
}

void rumble(int port) {
    static double last_strong[2] = {};
    static bool last_weak[2] = {};
    static Uint32 sent[2] = {};
    SDL_GameController *pad = g_pads[port];
    if (!pad) return;
    const std::uint16_t motors = ps2::pad_rumble(port);
    const double strong = (motors >> 8) < 16 ? 0.0 : std::sqrt((motors >> 8) / 255.0);
    const bool weak = motors & 1u;
    const Uint32 now = SDL_GetTicks();
    if (std::fabs(strong - last_strong[port]) <= 0.08 && weak == last_weak[port] && (!(strong > 0.0 || weak) || now - sent[port] < 100)) return;
    last_strong[port] = strong;
    last_weak[port] = weak;
    sent[port] = now;
    SDL_GameControllerRumble(pad, static_cast<Uint16>(strong * 65535.0), weak ? 0xFFFF : 0, strong > 0.0 || weak ? 200 : 0);
}

// Which button pictures suit the first controller (dw3_buttons.cpp).
void note_pad() {
    SDL_GameController *pad = g_pads[0] ? g_pads[0] : g_pads[1];
    const SDL_GameControllerType type = pad ? SDL_GameControllerGetType(pad) : SDL_CONTROLLER_TYPE_UNKNOWN;
    const bool sony = type == SDL_CONTROLLER_TYPE_PS3 || type == SDL_CONTROLLER_TYPE_PS4 || type == SDL_CONTROLLER_TYPE_PS5;
    ps2::buttons::pad_is_xbox(pad && !sony);
}

// a new controller takes the first free port, the second one plugs in player 2
void open_pad(int device) {
    const SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(device);
    for (SDL_GameController *pad : g_pads)
        if (pad && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pad)) == id) return;
    for (int port = 0; port < 2; ++port)
        if (!g_pads[port]) {
            g_pads[port] = SDL_GameControllerOpen(device);
            note_pad();
            return;
        }
}

void poll_port(int port) {
    static bool plugged[2] = {};
    SDL_GameController *pad = g_pads[port];
    if (port > 0 && plugged[port] != (pad != nullptr)) {
        plugged[port] = pad != nullptr;
        ps2::set_pad_connected(port, plugged[port]);
    }
    std::uint16_t pressed = 0;
    std::uint8_t l2 = 0xFF, r2 = 0xFF;
    std::uint8_t lx = 0x80, ly = 0x80, rx = 0x80, ry = 0x80;
    if (port == 0) {
        const Uint8 *keys = SDL_GetKeyboardState(nullptr);
        for (const KeyBinding &b : kKeys)
            if (keys[b.key]) pressed |= b.button;
        if (keys[SDL_SCANCODE_LEFT]) lx = 0x00;
        if (keys[SDL_SCANCODE_RIGHT]) lx = 0xFF;
        if (keys[SDL_SCANCODE_UP]) ly = 0x00;
        if (keys[SDL_SCANCODE_DOWN]) ly = 0xFF;
    }
    if (pad) {
        for (const PadBinding &b : kPadButtons)
            if (SDL_GameControllerGetButton(pad, b.button)) pressed |= b.mask;
        const auto trigger = [&](SDL_GameControllerAxis a, std::uint16_t bit, std::uint8_t &pressure) {
            const int v = SDL_GameControllerGetAxis(pad, a);
            if (v <= 2000 || (pressed & bit)) return;
            pressed |= bit;
            pressure = static_cast<std::uint8_t>(std::max(1, v * 255 / 32767));
        };
        trigger(SDL_CONTROLLER_AXIS_TRIGGERLEFT, kL2, l2);
        trigger(SDL_CONTROLLER_AXIS_TRIGGERRIGHT, kR2, r2);
        if (lx == 0x80) lx = axis(pad, SDL_CONTROLLER_AXIS_LEFTX);
        if (ly == 0x80) ly = axis(pad, SDL_CONTROLLER_AXIS_LEFTY);
        rx = axis(pad, SDL_CONTROLLER_AXIS_RIGHTX);
        ry = axis(pad, SDL_CONTROLLER_AXIS_RIGHTY);
    }
    if (settings_page::open()) {  // the game sees a released pad while the settings page is up
        pressed = 0;
        lx = ly = rx = ry = 0x80;
        l2 = r2 = 0xFF;
    }
    rumble(port);
    static std::uint64_t last[2] = {~0ull, ~0ull};
    const std::uint64_t state = pressed | (static_cast<std::uint64_t>(rx) << 16) | (static_cast<std::uint64_t>(ry) << 24) | (static_cast<std::uint64_t>(lx) << 32) |
                                (static_cast<std::uint64_t>(ly) << 40) | (static_cast<std::uint64_t>(l2) << 48) | (static_cast<std::uint64_t>(r2) << 56);
    if (state == last[port]) return;
    last[port] = state;
    ps2::set_pad_pressure(8, l2, port);
    ps2::set_pad_pressure(9, r2, port);
    ps2::set_pad_buttons(pressed, port);
    ps2::set_pad_axis(0, rx, port);
    ps2::set_pad_axis(1, ry, port);
    ps2::set_pad_axis(2, lx, port);
    ps2::set_pad_axis(3, ly, port);
}

// The window, the whole screen as the desktop has it (1), or a screen set for the game (2): the desktop's size and the
// highest refresh rate there is that goes into 60 pictures a second.
int g_screen_kind = 0;
int g_screen_asked = -1;   // what the settings had when this was last looked at
void set_screen(int kind) {
    if (SDL_GetWindowFlags(g_window) & SDL_WINDOW_FULLSCREEN) SDL_SetWindowFullscreen(g_window, 0);
    g_screen_kind = 0;
    if (kind == 2) {
        const int display = std::max(0, SDL_GetWindowDisplayIndex(g_window));
        SDL_DisplayMode desk{}, best{};
        SDL_GetDesktopDisplayMode(display, &desk);
        for (int i = 0; i < SDL_GetNumDisplayModes(display); ++i) {
            SDL_DisplayMode m{};
            if (SDL_GetDisplayMode(display, i, &m) != 0 || m.w != desk.w || m.h != desk.h) continue;
            const int times = (m.refresh_rate + 1) / 60;
            if (times >= 1 && std::abs(m.refresh_rate - 60 * times) <= 1 && m.refresh_rate > best.refresh_rate) best = m;
        }
        if (!best.w) best = desk;
        if (SDL_SetWindowDisplayMode(g_window, &best) == 0 && SDL_SetWindowFullscreen(g_window, SDL_WINDOW_FULLSCREEN) == 0) {
            g_screen_kind = 2;
            std::fprintf(stderr, "[window] exclusive full screen: %d x %d at %d Hz\n", best.w, best.h, best.refresh_rate);
        } else {
            std::fprintf(stderr, "[window] no exclusive full screen (%s)\n", SDL_GetError());
        }
    }
    if (kind && !g_screen_kind && SDL_SetWindowFullscreen(g_window, SDL_WINDOW_FULLSCREEN_DESKTOP) == 0) g_screen_kind = 1;
    SDL_ShowCursor(g_screen_kind ? SDL_DISABLE : SDL_ENABLE);
}
// What the menus have chosen since.
void follow_settings() {
    static const bool still = std::getenv("PS2_WINDOW_BACK") != nullptr;   // (test runs stay a window)
    const ps2::settings::Options o = ps2::settings::get().options;
    if (const int kind = o[ps2::settings::kOptScreen]; !still && kind != g_screen_asked) {
        const bool first = std::exchange(g_screen_asked, kind) < 0;
        if (kind != g_screen_kind && !(first && kind == 0)) set_screen(kind);   // (--fullscreen counts for this time only)
    }
    static int vsync = 1;
    if (const int on = o[ps2::settings::kOptVsync]; on != vsync) {
        vsync = on;
        update_display_clock();
        ps2::set_wait_for_refresh(wait_for_refresh());
        tell_screen();
    }
}

void poll() {
    follow_settings();
    static std::uint64_t display_checked = SDL_GetPerformanceCounter();
    if (SDL_GetPerformanceCounter() - display_checked > SDL_GetPerformanceFrequency()) {
        display_checked = SDL_GetPerformanceCounter();
        update_display_clock();
        tell_screen();
    }
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_QUIT) ps2::halt("window closed");
        // F10 opens the graphics settings page; while it is open it takes the keyboard.
        if (e.type == SDL_KEYDOWN && settings_page::key(e.key.keysym.scancode)) continue;
        // PS2_TEST_KEYS=<folder>: F5 switches the effects off and on, F6 keeps this moment as <folder>/mark-<n>.state.
        static const char *test_keys = std::getenv("PS2_TEST_KEYS");
        if (test_keys && e.type == SDL_KEYDOWN && !e.key.repeat && (e.key.keysym.scancode == SDL_SCANCODE_F5 || e.key.keysym.scancode == SDL_SCANCODE_F6)) {
            if (e.key.keysym.scancode == SDL_SCANCODE_F5) {
                static ps2::settings::Effects other{};
                ps2::settings::Values v = ps2::settings::get();
                std::swap(v.effects, other);
                ps2::settings::set(v);
                const bool on = v.effects != ps2::settings::Effects{};
                SDL_SetWindowTitle(g_window, on ? "Effects ON (F5 switches, F6 marks)" : "Effects OFF (F5 switches, F6 marks)");
                std::fprintf(stderr, "[test] frame %llu: effects %s\n", static_cast<unsigned long long>(ps2::frame_count()), on ? "on" : "off");
            } else {
                static int marks = 0;
                ps2::g_options.save_state_path = std::string(test_keys) + "/mark-" + std::to_string(++marks) + ".state";
                ps2::g_options.save_state_frame = ps2::frame_count() + 2;
                std::fprintf(stderr, "[test] frame %llu: marked (%d)\n", static_cast<unsigned long long>(ps2::frame_count()), marks);
            }
            continue;
        }
        // F9 opens and closes the disc tray, for prompts that ask for a disc swap.
        if (e.type == SDL_KEYDOWN && e.key.keysym.scancode == SDL_SCANCODE_F9 && !e.key.repeat) ps2::cycle_disc_tray();
        if (e.type == SDL_KEYDOWN && e.key.keysym.scancode == SDL_SCANCODE_F11 && !e.key.repeat) {
            static int last = 1;
            if (g_screen_kind) last = g_screen_kind;
            ps2::settings::Values v = ps2::settings::get();
            v.options[ps2::settings::kOptScreen] = static_cast<std::uint8_t>(g_screen_kind ? 0 : last);
            g_screen_asked = v.options[ps2::settings::kOptScreen];
            set_screen(g_screen_asked);
            ps2::settings::set(v);
            ps2::settings::save();
        }
        // For reports: some drivers and Windows itself hold a game back that is not the window in use.
        if (e.type == SDL_WINDOWEVENT && (e.window.event == SDL_WINDOWEVENT_FOCUS_GAINED || e.window.event == SDL_WINDOWEVENT_FOCUS_LOST))
            std::fprintf(stderr, "[window] %s use, frame %llu, screen %d of %d at %.1f Hz, vsync %d\n", e.window.event == SDL_WINDOWEVENT_FOCUS_GAINED ? "in" : "not in", static_cast<unsigned long long>(ps2::frame_count()), SDL_GetWindowDisplayIndex(g_window) + 1,
                         SDL_GetNumVideoDisplays(), g_screen_hz, ps2::settings::get().options[ps2::settings::kOptVsync]);
        if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_SIZE_CHANGED && g_gpu_present) {
            int w = 0, h = 0;
#ifdef __APPLE__
            SDL_Metal_GetDrawableSize(g_window, &w, &h);
#else
            SDL_GetWindowSizeInPixels(g_window, &w, &h);
#endif
            ps2::resize_window(static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h));
        }
        if (e.type == SDL_CONTROLLERDEVICEADDED) open_pad(e.cdevice.which);
        if (e.type == SDL_CONTROLLERDEVICEREMOVED)
            for (SDL_GameController *&pad : g_pads)
                if (pad && e.cdevice.which == SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pad))) {
                    SDL_GameControllerClose(pad);
                    pad = nullptr;
                    note_pad();
                }
    }
    poll_port(0);
    poll_port(1);
}

void show_pixels(const std::uint32_t *rgba, std::uint32_t w, std::uint32_t h) {
    if (w != g_tex_w || h != g_tex_h) {
        if (g_texture) SDL_DestroyTexture(g_texture);
        g_texture = SDL_CreateTexture(g_renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, static_cast<int>(w), static_cast<int>(h));
        SDL_RenderSetLogicalSize(g_renderer, static_cast<int>(w), static_cast<int>(w) * (ps2::g_options.widescreen ? 9 : 3) / (ps2::g_options.widescreen ? 16 : 4));
        g_tex_w = w;
        g_tex_h = h;
    }
    SDL_UpdateTexture(g_texture, nullptr, rgba, static_cast<int>(w * 4));
    SDL_RenderClear(g_renderer);
    SDL_RenderCopy(g_renderer, g_texture, nullptr, nullptr);
    SDL_RenderPresent(g_renderer);
}

void present() {
    if (g_gpu_present) {
        ps2::present_frame();
        return;
    }
    std::uint32_t w = 0, h = 0;
    if (ps2::display_frame(g_pixels, w, h)) show_pixels(g_pixels.data(), w, h);
}

constexpr Uint32 kAudioBytesPerMs = 48 * 4;
std::atomic<double> g_audio_speed{1.0};  // the sound's playback speed (queue_audio), for the title

std::atomic<double> g_paced_ms{0.0};

struct PaceTimer {
    std::uint64_t start = SDL_GetPerformanceCounter();
    ~PaceTimer() {
        const double ms = static_cast<double>(SDL_GetPerformanceCounter() - start) * 1000.0 / static_cast<double>(SDL_GetPerformanceFrequency());
        g_paced_ms.store(g_paced_ms.load() + ms);
        ps2::add_emu_paced_ms(ms);
    }
};

// Waits until `target` (performance counter ticks): asleep for most of it, then a spin for the last
// stretch. A high-resolution waitable timer (Windows 10 1803 on) wakes within a few tenths of a
// millisecond where Sleep can take a whole one more, so only that last stretch is spun: a tenth of
// a millisecond on a PC with few processors, where the spin takes one from the drawing threads.
void precise_wait(std::uint64_t target, std::uint64_t frequency) {
#ifdef _WIN32
    static const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (timer) {
        const std::uint64_t margin = frequency * (ps2::spin_percent() >= 100 ? 300 : 100) / 1000000;
        const std::uint64_t now = SDL_GetPerformanceCounter();
        if (target > now + margin) {
            LARGE_INTEGER due;
            due.QuadPart = -static_cast<LONGLONG>((target - now - margin) * 10000000 / frequency);  // relative, in 100 ns
            if (SetWaitableTimerEx(timer, &due, 0, nullptr, nullptr, nullptr, 0)) WaitForSingleObject(timer, INFINITE);
        }
        while (SDL_GetPerformanceCounter() < target) {
        }
        return;
    }
#endif
    const std::uint64_t sleep_ms = (target - SDL_GetPerformanceCounter()) * 1000 / frequency;
    if (sleep_ms > 1) SDL_Delay(static_cast<Uint32>(sleep_ms - 1));
    while (SDL_GetPerformanceCounter() < target) {
    }
}

void pace() {
    // PS2_UNCAP=1 (benchmarks): no audio or frame-rate pacing, the pipeline runs as fast as it can.
    static const bool uncapped = std::getenv("PS2_UNCAP") && std::atoi(std::getenv("PS2_UNCAP")) != 0;
    if (uncapped) return;
    const PaceTimer timer;
    if (g_audio) {
        // A safety net: wait while more than 120 ms of sound is queued. The queue is held near
        // kAudioTargetMs by the sound's speed (queue_audio); only a burst gets this far.
        while (SDL_GetQueuedAudioSize(g_audio) > 120 * kAudioBytesPerMs) SDL_Delay(1);
    }
    // The game's frame rate: the console's (60 NTSC / 50 PAL) by the PC's clock, or the screen's
    // refresh when the game follows it (update_display_clock). Precise wait: sleep most of the gap,
    // spin the rest.
    const std::uint64_t frequency = SDL_GetPerformanceFrequency();
    const std::uint64_t follow = g_frame_period.load(std::memory_order_relaxed);
    const std::uint64_t period = follow ? follow : frequency / (ps2::g_options.pal ? 50 : 60);
    std::uint64_t now = SDL_GetPerformanceCounter();
    std::uint64_t target = g_last + period;
    std::int64_t error = 0, refresh = 0;
    // Following the screen: each frame starts a moment after a refresh, held there by nudges of at
    // most a quarter of a percent of a frame (the clocks of the PC and the screen drift apart).
    if (follow && g_last && refresh_phase(target, now, error, refresh)) target -= std::clamp<std::int64_t>(error / 16, -refresh / 400, refresh / 400);
    if (g_last && now < target) {
        precise_wait(target, frequency);
        g_last = target;
    } else if (g_last && now - target < 2 * period) {
        // Late. Keep the schedule so the next frames make the time up: a frame that runs long must
        // not slow the game (and starve the audio queue) when the frames around it are fast. At
        // most two frames of lost time are made up; more than that is dropped, not replayed fast.
        g_last = target;
    } else {
        g_last = now;
        // After a long stall the schedule starts again on the screen's beat.
        if (follow && refresh_phase(now, now, error, refresh)) g_last += static_cast<std::uint64_t>(error <= 0 ? -error : refresh - error);
    }
    ps2::tween::frame_started(steady_ns(g_last));
}

double process_cpu_seconds() {
#ifdef _WIN32
    FILETIME created, exited, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) return 0.0;
    const auto ticks = [](const FILETIME &t) { return (static_cast<std::uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
    return static_cast<double>(ticks(kernel) + ticks(user)) / 1e7;
#else
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    return static_cast<double>(usage.ru_utime.tv_sec + usage.ru_stime.tv_sec) + static_cast<double>(usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) / 1e6;
#endif
}

double resident_mb() {
#ifdef __APPLE__
    mach_task_basic_info_data_t task{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&task), &count) != KERN_SUCCESS) return 0.0;
    return static_cast<double>(task.resident_size) / (1024.0 * 1024.0);
#endif
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pmc{};
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc)) return 0.0;
    return static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
#else
    long pages = 0, resident = 0;
    if (std::FILE *f = std::fopen("/proc/self/statm", "r")) {
        if (std::fscanf(f, "%ld %ld", &pages, &resident) != 2) resident = 0;
        std::fclose(f);
    }
    return static_cast<double>(resident) * static_cast<double>(sysconf(_SC_PAGESIZE)) / (1024.0 * 1024.0);
#endif
}

void show_speed() {
    static std::uint64_t start = 0, frames = 0;
    static double cpu_start = 0.0, gpu_start = 0.0, emu_start = 0.0, vu_start = 0.0, gs_start = 0.0;
    static std::uint64_t interpreted_start = 0;
    static double paced_start = 0.0;
    // "fps" is screen refreshes; "game" is the game's own frames. When the emulated CPU cannot
    // finish a game frame within one refresh the game takes two or more and plays in slow motion,
    // as on the console, while the refresh rate stays at 60: ee_rate in settings.ini gives it room.
    static std::uint32_t game_start = ps2::game_frame_counter();
    const auto emu_idle = [] { return ps2::thread_waited_ms(0) + g_paced_ms.load(); };
    const std::uint64_t now = SDL_GetPerformanceCounter();
    if (!start) {
        start = now;
        cpu_start = process_cpu_seconds();
        gpu_start = ps2::gpu_busy_ms();
        emu_start = emu_idle();
        vu_start = ps2::vu_thread_idle_ms();
        gs_start = ps2::thread_waited_ms(2) + ps2::drawing_room_ms();
        interpreted_start = ps2::vu1_interpreted_calls();
        paced_start = g_paced_ms.load();
    }
    ++frames;
    const double seconds = static_cast<double>(now - start) / static_cast<double>(SDL_GetPerformanceFrequency());
    if (seconds < 1.0) return;
    const double cpu = process_cpu_seconds(), gpu = ps2::gpu_busy_ms(), emu = emu_idle(), vu = ps2::vu_thread_idle_ms(), gs = ps2::thread_waited_ms(2) + ps2::drawing_room_ms();
    const std::uint64_t interpreted = ps2::vu1_interpreted_calls();
    const std::uint32_t game = ps2::game_frame_counter();
    char title[256];
    const double queued = g_audio ? SDL_GetQueuedAudioSize(g_audio) / static_cast<double>(kAudioBytesPerMs) : 0.0;
    char game_rate[32] = "";
    if (game != game_start) std::snprintf(game_rate, sizeof game_rate, " (game %.1f)", static_cast<double>(game - game_start) / seconds);
    std::snprintf(title, sizeof title, "ps2-web-recomp  %.1f fps%s  CPU %.0f%%  GPU %.0f%%  idle emu %.0f%% vu %.0f%% gs %.0f%%  RAM %.0f MB  audio %.0f ms (x%.5f)",
                  static_cast<double>(frames) / seconds, game_rate, (cpu - cpu_start) / seconds * 100.0, (gpu - gpu_start) / (seconds * 10.0),
                  (emu - emu_start) / (seconds * 10.0), (vu - vu_start) / (seconds * 10.0), (gs - gs_start) / (seconds * 10.0), resident_mb(), queued,
                  g_audio_speed.load(std::memory_order_relaxed));
    static double shown_start = 0;
    const double shown = ps2::tween::shown();
    if (shown > shown_start) {
        const std::size_t used = std::strlen(title);
        std::snprintf(title + used, sizeof title - used, "  shown %.1f", (shown - shown_start) / seconds);
    }
    const double pictures = (shown - shown_start) / seconds;
    shown_start = shown;
    if (interpreted > interpreted_start) {
        const std::size_t used = std::strlen(title);
        std::snprintf(title + used, sizeof title - used, "  vu1 interpreted %.0f/s", static_cast<double>(interpreted - interpreted_start) / seconds);
    }
    if (const std::uint64_t reruns = ps2::native_vu_reruns()) {
        const std::size_t used = std::strlen(title);
        std::snprintf(title + used, sizeof title - used, "  native vu reruns %llu/%llu", static_cast<unsigned long long>(reruns), static_cast<unsigned long long>(ps2::native_vu_calls()));
    }
    {
        const std::size_t used = std::strlen(title);
        std::snprintf(title + used, sizeof title - used, "  (emu paced %.0f%%)", (g_paced_ms.load() - paced_start) / (seconds * 10.0));
    }
    // What is seen each second: with FRAME RATE above 60 every picture, else the game's own.
    const double made = game != game_start ? static_cast<double>(game - game_start) / seconds : static_cast<double>(frames) / seconds;
    const double rate = pictures > 1 ? pictures : std::min(made, static_cast<double>(frames) / seconds);
    // PS2_WINDOW_TITLE=<name> (the ready-to-play package): the game's name and its speed; the numbers stay in the log.
    if (const char *name = std::getenv("PS2_WINDOW_TITLE")) {
        char plain[256];
        std::snprintf(plain, sizeof plain, "%s   %.0f FPS", name, rate);
        SDL_SetWindowTitle(g_window, plain);
    } else {
        char first[320];  // (the game's own speed, 60 at best, comes after what is really shown)
        std::snprintf(first, sizeof first, "%.0f FPS   game speed%s", rate, title + 15);
        SDL_SetWindowTitle(g_window, first);
    }
    settings_page::show_rate(rate);
    static int updates = 0;
    static const int every = std::getenv("PS2_SPEED_EVERY") ? std::max(1, std::atoi(std::getenv("PS2_SPEED_EVERY"))) : 10;
    // A slow second is told at once, and the one after it.
    static int slow = 0;
    if (static_cast<double>(frames) / seconds < 0.9 * (ps2::g_options.pal ? 50.0 : 60.0)) slow = 2;
    if (++updates % every == 0 || slow > 0) {
        slow = std::max(slow - 1, 0);  // the same numbers in the log every ~10 s (PS2_SPEED_EVERY=n: every n s)
        std::fprintf(stderr, "[speed] frame %llu %s\n", static_cast<unsigned long long>(ps2::frame_count()), title + 15);
        std::fflush(stderr);
    }
    start = now;
    frames = 0;
    game_start = game;
    emu_start = emu;
    vu_start = vu;
    gs_start = gs;
    interpreted_start = interpreted;
    paced_start = g_paced_ms.load();
    cpu_start = cpu;
    gpu_start = gpu;
}

void on_vblank() {
    show_speed();
    poll();
    present();
    pace();
}

// The sound, played a hair faster or slower so the queue the sound card plays from stays near
// kAudioTargetMs whatever clock the game's frames follow: the screen's refresh (a 59.94 Hz TV
// wants 0.1% more sound than the game makes) or the PC's clock, which the sound card's clock never
// quite matches either. Left alone the queue slowly runs dry (crackles) or grows (delay). A 32-tap
// windowed sinc: flat to about 20 kHz, and where no speed change is needed it gives back the very
// samples it was given.
class AudioStretch {
public:
    AudioStretch() {
        const auto i0 = [](double x) {  // modified Bessel function of the first kind, order 0 (Kaiser window)
            double sum = 1.0, term = 1.0;
            for (int k = 1; k < 32; ++k) {
                term *= (x / (2.0 * k)) * (x / (2.0 * k));
                sum += term;
            }
            return sum;
        };
        constexpr double kBeta = 7.0, kPi = 3.14159265358979323846;
        for (int p = 0; p <= kPhases; ++p) {
            double sum = 0.0, taps[kTaps];
            for (int k = 0; k < kTaps; ++k) {
                const double t = static_cast<double>(k - kBefore) - static_cast<double>(p) / kPhases;  // tap k reads input i + k - kBefore
                const double x = t / (kTaps / 2);
                const double window = std::fabs(x) >= 1.0 ? 0.0 : i0(kBeta * std::sqrt(1.0 - x * x)) / i0(kBeta);
                taps[k] = (t == 0.0 ? 1.0 : std::sin(kPi * t) / (kPi * t)) * window;
                sum += taps[k];
            }
            for (int k = 0; k < kTaps; ++k) m_table[p][k] = static_cast<float>(taps[k] / sum);
        }
        m_in.assign(kBefore * 2, 0.0f);  // silence before the first sample
        m_pos = kBefore;
    }

    // Appends to `out` what `frames` stereo frames become at `ratio` output frames per input frame.
    void run(const std::int16_t *samples, std::size_t frames, double ratio, std::vector<std::int16_t> &out) {
        m_in.insert(m_in.end(), samples, samples + frames * 2);
        const std::size_t have = m_in.size() / 2;
        const double step = 1.0 / ratio;
        for (std::size_t i = static_cast<std::size_t>(m_pos); i + (kTaps - kBefore) <= have; i = static_cast<std::size_t>(m_pos)) {
            const double at = (m_pos - static_cast<double>(i)) * kPhases;
            const int p = std::min(static_cast<int>(at), kPhases - 1);
            const float mix = static_cast<float>(at - p);
            const float *a = m_table[p], *b = m_table[p + 1], *x = &m_in[(i - kBefore) * 2];
            float l = 0.0f, r = 0.0f;
            for (int k = 0; k < kTaps; ++k) {
                const float c = a[k] + (b[k] - a[k]) * mix;
                l += c * x[2 * k];
                r += c * x[2 * k + 1];
            }
            out.push_back(static_cast<std::int16_t>(std::clamp(std::lrint(l), -32768L, 32767L)));
            out.push_back(static_cast<std::int16_t>(std::clamp(std::lrint(r), -32768L, 32767L)));
            m_pos += step;
        }
        const std::size_t done = static_cast<std::size_t>(m_pos) - kBefore;  // input no longer needed
        m_in.erase(m_in.begin(), m_in.begin() + static_cast<std::ptrdiff_t>(done * 2));
        m_pos -= static_cast<double>(done);
    }

private:
    static constexpr int kTaps = 32, kBefore = kTaps / 2 - 1, kPhases = 128;
    float m_table[kPhases + 1][kTaps];
    std::vector<float> m_in;  // stereo input from kBefore frames before the next output on
    double m_pos;             // where the next output frame falls in m_in, in frames
};

constexpr double kAudioTargetMs = 36.0;

void queue_audio(const std::int16_t *samples, std::size_t frames) {
    const Uint32 queued = SDL_GetQueuedAudioSize(g_audio);
    if (queued > 500 * kAudioBytesPerMs) return;
    // PS2_MUTE=1 (test runs): silence of the same length goes out instead, so the audio clock still
    // paces the game exactly as in play.
    static const bool mute = [] { const char *e = std::getenv("PS2_MUTE"); return e && std::atoi(e) != 0; }();
    if (mute) {
        static std::vector<std::int16_t> silence;
        if (silence.size() < frames * 2) silence.assign(frames * 2, 0);
        samples = silence.data();
    }
    // The queue starts at the target, with silence, so the speed starts right too.
    static bool primed = false;
    if (!primed) {
        primed = true;
        static const std::vector<std::int16_t> start(static_cast<std::size_t>(kAudioTargetMs * 48) * 2, 0);
        SDL_QueueAudio(g_audio, start.data(), static_cast<Uint32>(start.size() * sizeof(std::int16_t)));
    }
    // The queue's level averaged over about a second and a half (the card takes sound in blocks of
    // ~20 ms, the game makes it a frame at a time), and the speed that steers it back to the target:
    // 0.02% per millisecond off, at most 0.5% (well under any audible change of pitch).
    static double level = kAudioTargetMs;
    const double ms = static_cast<double>(queued) / kAudioBytesPerMs;
    level += (ms - level) / 2048.0;
    const double ratio = 1.0 + std::clamp((kAudioTargetMs - level) * 2e-4, -0.005, 0.005);
    g_audio_speed.store(1.0 / ratio, std::memory_order_relaxed);
    static AudioStretch stretch;
    static std::vector<std::int16_t> out;
    out.clear();
    stretch.run(samples, frames, ratio, out);
    if (!out.empty()) SDL_QueueAudio(g_audio, out.data(), static_cast<Uint32>(out.size() * sizeof(std::int16_t)));
}

}

bool open_window(bool fullscreen) {
    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) != 0) {
        std::fprintf(stderr, "SDL: %s\n", SDL_GetError());
        return false;
    }
#ifdef __APPLE__
    const Uint32 metal = std::getenv("PS2_SDL_RENDERER") ? 0u : SDL_WINDOW_METAL;
#else
    const Uint32 metal = 0u;
#endif
    const Uint32 flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI | metal | (fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0u);
    // PS2_WINDOW_BACK=1 (test runs): the window opens behind the others and does not take the
    // keyboard, so it does not interrupt whoever is at the desktop.
    const bool back = std::getenv("PS2_WINDOW_BACK") != nullptr && !fullscreen;
    if (back) SDL_SetHint("SDL_WINDOW_NO_ACTIVATION_WHEN_SHOWN", "1");
    const char *name = std::getenv("PS2_WINDOW_TITLE");
    g_window = SDL_CreateWindow(name ? name : "ps2-web-recomp", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, ps2::g_options.widescreen ? 1280 : 960, 720, flags);
#ifdef _WIN32
    if (back && g_window) {
        SDL_SysWMinfo info;
        SDL_VERSION(&info.version);
        if (SDL_GetWindowWMInfo(g_window, &info)) SetWindowPos(info.info.win.window, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
#endif
    if (!g_window) {
        std::fprintf(stderr, "SDL: %s\n", SDL_GetError());
        return false;
    }
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
    SDL_AudioSpec want{}, have{};
    want.freq = 48000;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024;
    g_audio = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
    if (g_audio) {
        SDL_PauseAudioDevice(g_audio, 0);
        ps2::set_audio_sink(queue_audio);
    }
    for (int i = 0; i < SDL_NumJoysticks(); ++i)
        if (SDL_IsGameController(i)) open_pad(i);
    if (fullscreen) {   // (the launcher says so, whatever the settings have)
        SDL_ShowCursor(SDL_DISABLE);
        g_screen_kind = 1;
    }
    return true;
}

int run_window(const std::function<int()> &emulate) {
    // The first start on a PC, or after a new graphics driver: the shaders take a moment, and the title says so.
    ps2::g_options.on_shaders = [plain = std::string(SDL_GetWindowTitle(g_window))](int done, int all) {
        SDL_PumpEvents();
        static int shown = -1;
        if (done < 0 ? shown < 0 : shown == done) return;
        shown = done;
        SDL_SetWindowTitle(g_window, done < 0 ? plain.c_str() : (plain + " - Preparing shaders, " + std::to_string(done * 100 / std::max(all, 1)) + "%").c_str());
    };
    ps2::g_options.on_no_card = [] {
        if (std::getenv("PS2_WINDOW_BACK") && !std::getenv("PS2_ASK_NO_CARD")) return;  // (test runs)
        const SDL_MessageBoxButtonData buttons[2] = {{0, 1, "Start anyway"}, {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Close"}};
        const SDL_MessageBoxData box = {SDL_MESSAGEBOX_WARNING, g_window, "No graphics driver found", "Windows is drawing without your graphics card. The game will be very slow and may crash.\n\nInstall the driver from NVIDIA, AMD or Intel.", 2, buttons, nullptr};
        int pressed = 0;
        watchdog::asking(true);
        const int shown = SDL_ShowMessageBox(&box, &pressed);
        watchdog::asking(false);
        if (shown != 0 || pressed == 1) return;  // (cannot be shown: on with it)
        std::fprintf(stderr, "[window] closed: no graphics card\n");
        std::fflush(stderr);
        SDL_Quit();
        std::_Exit(0);
    };
    ps2::init_graphics();
    update_display_clock();
    tell_screen();
    g_gpu_present = attach_gpu();
    std::fprintf(stderr, "[window] %s\n", g_gpu_present ? "presenting through WebGPU" : "presenting through SDL");
    if (!g_gpu_present && !create_renderer()) return 1;
    const bool threads = !std::getenv("PS2_ONE_THREAD") && !std::getenv("PS2_TIME") && ps2::g_options.frames_dir.empty();
    // (whatever was hooked to the vertical blank before the window, such as PS2_PAGE_KEYS, still runs)
    static const std::function<void()> before = ps2::g_options.on_vblank;
    if (!threads) {
        ps2::g_options.on_vblank = [] {
            if (before) before();
            on_vblank();
        };
        return emulate();
    }
    ps2::g_options.on_vblank = [] {
        if (before) before();
        static std::uint64_t worked_from = SDL_GetPerformanceCounter();
        const double frequency = static_cast<double>(SDL_GetPerformanceFrequency());
        const std::uint64_t at = SDL_GetPerformanceCounter();
        ps2::post_present();
        const std::uint64_t posted = SDL_GetPerformanceCounter();
        if (ps2::hitch_log_ms() > 0.0 && static_cast<double>(posted - worked_from) * 1000.0 / frequency > ps2::hitch_log_ms())
            std::fprintf(stderr, "[hitch-emu] frame %llu: the game's frame took %.1f ms, then %.1f ms waiting for the drawing side\n", static_cast<unsigned long long>(ps2::frame_count()),
                         static_cast<double>(at - worked_from) * 1000.0 / frequency, static_cast<double>(posted - at) * 1000.0 / frequency);
        pace();
        ps2::note_frame_time(0, static_cast<std::uint32_t>(ps2::frame_count()), ps2::game_frame_counter());
        note_refresh();
        worked_from = SDL_GetPerformanceCounter();
    };
    ps2::start_sampler();
    ps2::start_render_thread();
    if (!std::getenv("PS2_NO_VU_THREAD")) {
        ps2::start_vu_thread();
        std::thread(ps2::run_vu_thread).detach();
    }
    std::atomic<bool> done{false};
    int result = 0;
    std::thread emulation([&] {
        ps2::set_thread_class(ps2::ThreadClass::critical);
        ps2::mark_guest_thread();
        result = emulate();
        done.store(true);
        ps2::wake_render_thread();
    });
    const std::function<void(const std::uint32_t *, std::uint32_t, std::uint32_t)> copy = show_pixels, none;
    ps2::set_thread_class(ps2::ThreadClass::critical);  // this thread draws (the GS)
    while (!done.load()) {
        poll();
        if (ps2::render_pending(g_gpu_present, g_gpu_present ? none : copy, show_speed, 8.0) == ps2::Rendered::idle) ps2::wait_render_work(4);
    }
    emulation.join();
    ps2::stop_sampler();
    ps2::write_frame_times();
    ps2::detach_window();
    SDL_Quit();
    std::fflush(nullptr);
#if defined(__LLVM_INSTR_PROFILE_GENERATE)
    __llvm_profile_write_file();  // a training run of a profile-guided build: _Exit skips the runtime's own write
#endif
    std::_Exit(result);
}
