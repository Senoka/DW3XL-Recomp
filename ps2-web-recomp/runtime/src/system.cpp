#include "ps2/fpu4.hpp"
#include "vu_units.hpp"
#include "ps2/diagnostics.hpp"
#include "ps2/settings.hpp"
#include "dmac.hpp"
#include "gs/gif.hpp"
#include "vif.hpp"
#include "vu_micro.hpp"
#include "gs/gs.hpp"
#include "gs/queue.hpp"
#include "hw.hpp"
#ifdef PS2_GPU
#include "gs/gpu/gpu.hpp"
#endif
#include "iop/iop.hpp"
#include "iop/kernel.hpp"
#include "iop/sif.hpp"
#include "iop/sio2.hpp"
#include "iop/spu2.hpp"
#include "ipu/ipu.hpp"
#include "ps2/disc.hpp"
#include "kernel.hpp"
#include "ps2/generated.hpp"
#include "ps2/memory.hpp"
#include "ps2/state.hpp"
#include "ps2/state_request.hpp"
#include "ps2/system.hpp"
#include "ps2/video.hpp"

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <cstdlib>
#include <iterator>
#include <mutex>
#include <stdexcept>

namespace ps2 {

namespace squads { void vblank(); }   // dw3_squads.cpp

Cpu g_cpu;
Options g_options;

namespace {

constexpr std::int64_t kMaxSlice = 20000;

struct Event {
    int id;
    std::uint64_t at;
    std::function<void()> action;
};

std::uint64_t g_base = 0;
std::int64_t g_given = 0;
std::vector<Event> g_events;
bool g_halted = false;
std::string g_halt_reason;
std::uint64_t g_frames = 0;
std::uint64_t g_iop_synced = 0;
bool g_state_request = false;
bool g_resumed = false;
std::atomic<int> g_state_operation{0};
std::mutex g_state_mutex;
std::string g_state_path;
void (*g_state_complete)(bool, bool) = nullptr;

std::atomic<std::uint32_t> g_video_options{0};

std::uint64_t next_event_time() {
    std::uint64_t t = UINT64_MAX;
    for (const Event &e : g_events) t = std::min(t, e.at);
    return t;
}

void run_due_events() {
    sync_iop();
    for (;;) {
        const std::uint64_t t = now();
        auto it = std::min_element(g_events.begin(), g_events.end(), [](const Event &a, const Event &b) { return a.at < b.at; });
        if (it == g_events.end() || it->at > t) return;
        auto action = std::move(it->action);
        g_events.erase(it);
        action();
    }
}

void refill(Cpu &c) {
    const std::uint64_t t = now(), next = next_event_time();
    std::int64_t slice = kMaxSlice;
    if (next != UINT64_MAX) slice = std::clamp<std::int64_t>(static_cast<std::int64_t>(next - std::min(next, t)), 1, kMaxSlice);
    set_budget(c, slice);
}

std::uint64_t frame_cycles() { return kEeClock / (g_options.pal ? 50u : 60u); }

std::mutex g_overlay_copy_mutex;
std::vector<std::uint32_t> g_overlay_copy;  // what shows, for frame dumps (headless screenshots)
std::uint32_t g_overlay_copy_times = 1;

void composite_overlay(std::vector<std::uint32_t> &rgba, std::uint32_t w, std::uint32_t h) {
    std::lock_guard<std::mutex> lock(g_overlay_copy_mutex);
    if (g_overlay_copy.empty() || !w || !h) return;
    for (std::uint32_t y = 0; y < h; ++y)
        for (std::uint32_t x = 0; x < w; ++x) {
            const std::uint32_t t = g_overlay_copy_times, o = g_overlay_copy[(y * 448 * t / h) * 640 * t + x * 640 * t / w], a = o >> 24;
            if (!a) continue;
            std::uint32_t &d = rgba[y * w + x];
            std::uint32_t out = 0;
            for (int s = 0; s < 24; s += 8) out |= ((((o >> s) & 0xFF) * a + ((d >> s) & 0xFF) * (255 - a)) / 255) << s;
            d = out | (d & 0xFF000000u);
        }
}


void dump_frame() {
    std::vector<std::uint32_t> rgba;
    std::uint32_t w = 0, h = 0;
    if (!gs::display(rgba, w, h)) return;
    composite_overlay(rgba, w, h);
    char name[512];
    std::snprintf(name, sizeof name, "%s/frame_%05llu.ppm", g_options.frames_dir.c_str(), static_cast<unsigned long long>(g_frames));
    std::FILE *f = std::fopen(name, "wb");
    if (!f) return;
    std::fprintf(f, "P6\n%u %u\n255\n", w, h);
    for (std::uint32_t p : rgba) {
        const std::uint8_t px[3] = {static_cast<std::uint8_t>(p), static_cast<std::uint8_t>(p >> 8), static_cast<std::uint8_t>(p >> 16)};
        std::fwrite(px, 1, 3, f);
    }
    std::fclose(f);
}

void apply_presses() {
    // PS2_PRESS2="<frame>:<button>[:<frames>] ..." (test aid): the same for a second controller, which is there from the start.
    static const std::vector<Press> second = [] {
        std::vector<Press> all;
        const char *e = std::getenv("PS2_PRESS2");
        for (std::string rest = e ? e : ""; !rest.empty();) {
            const auto end = rest.find(' ');
            if (Press p; parse_press(rest.substr(0, end), p)) all.push_back(p);
            rest = end == std::string::npos ? "" : rest.substr(end + 1);
        }
        return all;
    }();
    if (!second.empty()) {
        std::uint16_t mask = 0;
        for (const Press &p : second)
            if (g_frames >= p.frame && g_frames < p.frame + p.frames) mask |= p.buttons;
        iop::sio2::set_connected(1, true);
        iop::sio2::set_buttons(1, mask);
    }
    // Once the last press is over the pad is left alone, so the web page's live input works after a scripted start.
    std::uint64_t last = 0;
    for (const Press &p : g_options.presses) last = std::max<std::uint64_t>(last, p.frame + p.frames);
    if (!g_options.presses.empty() && g_frames <= last) {
        std::uint16_t mask = 0;
        std::uint8_t stick = 0;
        for (const Press &p : g_options.presses)
            if (g_frames >= p.frame && g_frames < p.frame + p.frames) {
                mask |= p.buttons;
                stick |= p.stick;
            }
        iop::sio2::set_buttons(0, mask);
        iop::sio2::set_axis(0, 0, (stick & 64u) ? 0x00 : (stick & 128u) ? 0xFF : 0x80);
        iop::sio2::set_axis(0, 1, (stick & 16u) ? 0x00 : (stick & 32u) ? 0xFF : 0x80);
        iop::sio2::set_axis(0, 2, (stick & 4u) ? 0x00 : (stick & 8u) ? 0xFF : 0x80);
        iop::sio2::set_axis(0, 3, (stick & 1u) ? 0x00 : (stick & 2u) ? 0xFF : 0x80);
    }
    if (!g_options.axis_presses.empty()) {
        // Outside a hold the stick rests; within one it takes the given tilt.
        std::uint8_t axes[4] = {0x80, 0x80, 0x80, 0x80};
        for (const AxisPress &p : g_options.axis_presses)
            if (g_frames >= p.frame && g_frames < p.frame + p.frames) axes[p.axis] = p.value;
        for (int a = 0; a < 4; ++a) iop::sio2::set_axis(0, a, axes[a]);
    }
}

void time_frames() {
    static const char *spec = std::getenv("PS2_TIME");
    if (!spec) return;
    static const std::uint64_t from = (spec[0] == '+' ? g_frames : 0) + std::strtoull(spec + (spec[0] == '+'), nullptr, 10);
    static const std::uint64_t count = std::strchr(spec, ',') ? std::strtoull(std::strchr(spec, ',') + 1, nullptr, 10) : 500;
    static std::chrono::steady_clock::time_point start;
    if (g_frames == from) {
        gs::flush_and_wait();
        start = std::chrono::steady_clock::now();
    } else if (g_frames == from + count) {
        gs::flush_and_wait();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        std::fprintf(stderr, "[time] frames %llu-%llu: %.2f ms per frame\n", static_cast<unsigned long long>(from), static_cast<unsigned long long>(from + count), ms / static_cast<double>(count));
    }
}

void apply_patches(bool boot) {
    settings::apply();
    if (!boot) squads::vblank();
    for (const Patch &p : g_options.patches) {
        if (boot ? p.place == 1 : p.place == 0) continue;
        switch (p.bytes) {
        case 1: st8(p.address, static_cast<std::uint8_t>(p.value)); break;
        case 2: st16(p.address, static_cast<std::uint16_t>(p.value)); break;
        case 4: st32(p.address, static_cast<std::uint32_t>(p.value)); break;
        default: st64(p.address, p.value); break;
        }
    }
}

void vblank() {
    ++g_frames;
    time_frames();
    apply_presses();
    apply_patches(false);
    if (g_options.on_vblank) g_options.on_vblank();
    iop::sio2::flush_cards();
    if (g_options.trace_iop_modules && g_frames % 25 == 0) std::fprintf(stderr, "[frame] %llu prims %llu\n", static_cast<unsigned long long>(g_frames), static_cast<unsigned long long>(gs::primitives_drawn()));
    if (!g_options.frames_dir.empty() && g_options.frame_every && g_frames % g_options.frame_every == 0) dump_frame();
    hw::vblank_start();
    iop::vblank(true);
    schedule(hw::kEventVblankEnd + 100, now() + hblank_cycles() * 22u, [] { iop::vblank(false); });
    kernel::on_vblank_start();
    if (g_options.max_frames && g_frames >= g_options.max_frames) halt("frame limit reached");
    if (g_options.save_state_frame && g_frames == g_options.save_state_frame) g_state_request = true;
    schedule(hw::kEventVblank, now() + frame_cycles(), vblank);
}

void idle(Cpu &c) {
    std::uint64_t next = next_event_time();
    if (next == UINT64_MAX && iop::idle()) {
        halt("deadlock: every thread waits and no event is pending");
        return;
    }
    next = std::min(next, now() + kEeClock / 2000);
    g_base = std::max(now(), next);
    g_given = 0;
    c.budget = 0;
    run_due_events();
}

}

void save_context(const Cpu &c, ThreadContext &t) {
    std::memcpy(t.r, c.r, sizeof t.r);
    t.hi = c.hi;
    t.lo = c.lo;
    t.sa = c.sa;
    t.pc = c.pc & ~kUnwind;
    std::memcpy(t.f, c.f, sizeof t.f);
    t.facc = c.facc;
    t.fcr31 = c.fcr31;
}

void load_context(Cpu &c, const ThreadContext &t) {
    std::memcpy(c.r, t.r, sizeof t.r);
    c.hi = t.hi;
    c.lo = t.lo;
    c.sa = t.sa;
    c.pc = t.pc;
    std::memcpy(c.f, t.f, sizeof t.f);
    c.facc = t.facc;
    c.fcr31 = t.fcr31;
}

// EE cycle rate (PCSX2's "EE Cycle Rate"): the recompiled code charges each block its instruction
// count against c.budget; at a rate of R percent, R/100 of those cycles make one guest cycle, so
// the game sees a faster EE and its frame timer has more room (settings ee_rate, default 100).
std::uint32_t g_ee_rate = 100;
// The part of a guest cycle left over when a slice of the budget ends. Without it a loop that comes
// back here after a handful of cycles (the game polls INTC_STAT for its first vertical blank) rounds
// down to no time at all at a high rate, and waits for ever: at 600% and more the game never started.
std::uint64_t g_part = 0;   // in hundredths of a charged cycle
void set_ee_rate(std::uint32_t percent) { g_ee_rate = std::clamp<std::uint32_t>(percent, 50u, 1600u); }

std::uint64_t now() { return g_base + (static_cast<std::uint64_t>(g_given - g_cpu.budget) * 100u + g_part) / g_ee_rate; }

std::uint64_t hblank_cycles() { return frame_cycles() * 2u / (g_options.pal ? 625u : 525u); }

void set_budget(Cpu &c, std::int64_t cycles) {
    const std::uint64_t spent = static_cast<std::uint64_t>(g_given - g_cpu.budget) * 100u + g_part;
    g_base += spent / g_ee_rate;
    g_part = spent % g_ee_rate;
    g_given = cycles;
    c.budget = static_cast<std::int32_t>(cycles);
}

void schedule(int event, std::uint64_t at, std::function<void()> action) {
    g_events.erase(std::remove_if(g_events.begin(), g_events.end(), [&](const Event &e) { return e.id == event; }), g_events.end());
    g_events.push_back({event, at, std::move(action)});
}

std::uint64_t scheduled_at(int event) {
    for (const Event &e : g_events)
        if (e.id == event) return e.at;
    return UINT64_MAX;
}

bool preempt(Cpu &c) {
    if (&c != &g_cpu) [[unlikely]] {  // a worker thread's Cpu (dw3_parallel.cpp): no events, no interrupts
        c.budget = 0x40000000;
        return false;
    }
    const fp::HostFloat host_float;  // the vblank work and the like have float arithmetic of their own
    run_due_events();
    refill(c);
    return g_halted || g_state_request || g_state_operation.load(std::memory_order_relaxed) || kernel::must_unwind();
}

namespace {
std::uint32_t g_preempt_ring[64];
unsigned g_preempt_at = 0;
}

bool preempt_at(Cpu &c, std::uint32_t pc) {
    g_preempt_ring[g_preempt_at++ % 64] = pc;
    diagnostics::note_loop(pc);
    return preempt(c);
}

void dump_preempts() {
    static const bool dw3_debug = [] { const char *v = std::getenv("PS2_DW3_DEBUG"); return v && *v && *v != '0'; }();
    if (!dw3_debug) return;
    std::fprintf(stderr, "[preempt] last loop branches:");
    for (unsigned k = 0; k < 64; ++k) std::fprintf(stderr, " %08X", g_preempt_ring[(g_preempt_at + k) % 64]);
    std::fprintf(stderr, " (total %u)\n", g_preempt_at);
}

void halt(const std::string &reason) {
    if (!g_halted) std::fprintf(stderr, "[ee] halted: %s\n", reason.c_str());
    if (!g_halted && reason != "frame limit reached" && reason != "window closed" && reason != "Exit") diagnostics::report("halt", reason);
    g_halted = true;
    g_halt_reason = reason;
}

bool halted() { return g_halted; }
const std::string &halt_reason() { return g_halt_reason; }

bool request_state_operation(bool loading, const char *path, void (*complete)(bool, bool)) {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    if (g_state_operation.load(std::memory_order_acquire)) return false;
    g_state_path = path;
    g_state_complete = complete;
    g_state_operation.store(loading ? 2 : 1, std::memory_order_release);
    return true;
}

void set_video_options(std::uint32_t options) { g_video_options.store(options, std::memory_order_relaxed); }
std::uint32_t video_options() { return g_video_options.load(std::memory_order_relaxed); }

namespace {

constexpr char kStateMagic[8] = {'P', 'S', '2', 'S', 'T', 'A', 'T', 'E'};
// Version 7 adds the retained INTC latch and i.Link PHY register state.
constexpr std::uint32_t kStateVersion = 8;  // 8: EE RAM above 32 MB

std::function<void()> event_action(int id, std::uint64_t at) {
    if (id == hw::kEventVblank) return vblank;
    if (id == hw::kEventVblankEnd + 100) return [] { iop::vblank(false); };
    if (id >= hw::kEventCount) return kernel::alarm_action(id - hw::kEventCount);
    return hw::event_action(id, at);
}

std::atomic<std::uint32_t> g_vu_fence{0};

void sync_vu_thread() {
    if (!gs::queue::vu_active()) return;
    const std::uint32_t seen = g_vu_fence.load();
    gs::queue::vu().post(gs::queue::kVuFence, 0, 0, nullptr, 0);
    while (g_vu_fence.load() == seen) gs::queue::wait(g_vu_fence, seen);
}

void machine_state(state::Stream &s) {
    char magic[8];
    std::memcpy(magic, kStateMagic, sizeof magic);
    s.bytes(magic, sizeof magic);
    std::uint32_t version = kStateVersion;
    s.pod(version);
    if (std::memcmp(magic, kStateMagic, sizeof magic) != 0) throw std::runtime_error("not a state file");
    if (version != kStateVersion && !(s.loading() && version >= 2 && version < kStateVersion)) throw std::runtime_error("state file from another version");
    s.set_version(version);
    s.tag("ee");
    s.pod(g_cpu);
    s.bytes(g_ram, kGameRamSize);
    if (s.version() >= 8) {
        // Expanded RAM is mostly empty: store only its non-zero 64 KB pages.
        constexpr std::uint32_t kPage = 64u << 10;
        std::uint32_t count = 0;
        if (s.saving()) {
            for (std::uint32_t at = kGameRamSize; at < kRamSize; at += kPage)
                if (std::any_of(g_ram + at, g_ram + at + kPage, [](std::uint8_t b) { return b != 0; })) ++count;
        } else {
            std::memset(g_ram + kGameRamSize, 0, kRamSize - kGameRamSize);
        }
        s.pod(count);
        std::uint32_t at = kGameRamSize;
        for (std::uint32_t k = 0; k < count; ++k) {
            if (s.saving())
                while (!std::any_of(g_ram + at, g_ram + at + kPage, [](std::uint8_t b) { return b != 0; })) at += kPage;
            s.pod(at);
            if (at < kGameRamSize || at > kRamSize - kPage) throw std::runtime_error("bad expanded RAM page in state");
            s.bytes(g_ram + at, kPage);
            at += kPage;
        }
    } else if (s.loading()) std::memset(g_ram + kGameRamSize, 0, kRamSize - kGameRamSize);
    s.bytes(g_spr, kScratchpadSize);
    s.pod(g_base);
    s.pod(g_given);
    s.pod(g_frames);
    s.pod(g_iop_synced);
    s.pod(g_options.pal);
    s.vec(g_events, [&s](Event &e) {
        s.pod(e.id);
        s.pod(e.at);
        if (s.loading()) e.action = event_action(e.id, e.at);
    });
    kernel::state(s);
    hw::state(s);
    dmac::state(s);
    sync_vu_thread();
    vif::state(s);
    vu::state(s);
    ipu::state(s);
    gs::state(s);
    gif::state(s);
    iop::state(s);
    sif::state(s);
    s.tag("end");
}

}

bool save_state(const std::string &path) {
    try {
        state::Writer w;
        machine_state(w);
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char *>(w.out.data()), static_cast<std::streamsize>(w.out.size()));
        if (!out) throw std::runtime_error("cannot write " + path);
        std::fprintf(stderr, "[state] saved frame %llu to %s (%zu KB)\n", static_cast<unsigned long long>(g_frames), path.c_str(), w.out.size() >> 10);
        return true;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "[state] cannot save: %s\n", e.what());
        return false;
    }
}

bool load_state(const std::uint8_t *data, std::size_t size) {
    try {
        state::Reader r(data, size);
        machine_state(r);
        g_resumed = true;
        std::fprintf(stderr, "[state] loaded frame %llu\n", static_cast<unsigned long long>(g_frames));
        return true;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "[state] cannot load: %s\n", e.what());
        return false;
    }
}

bool load_state(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::fprintf(stderr, "[state] cannot open %s\n", path.c_str());
        return false;
    }
    const std::vector<std::uint8_t> data{std::istreambuf_iterator<char>(in), {}};
    return load_state(data.data(), data.size());
}

std::uint64_t frame_count() { return g_frames; }

bool load_elf(const std::string &path, std::uint32_t &entry) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    const std::vector<std::uint8_t> data{std::istreambuf_iterator<char>(file), {}};
    if (data.size() < 52 || std::memcmp(data.data(), "\x7f" "ELF", 4) != 0) return false;
    const auto u32 = [&](std::size_t o) { std::uint32_t v; std::memcpy(&v, data.data() + o, 4); return v; };
    const auto u16 = [&](std::size_t o) { std::uint16_t v; std::memcpy(&v, data.data() + o, 2); return v; };
    entry = u32(24);
    const std::uint32_t phoff = u32(28);
    for (std::uint32_t i = 0; i < u16(44); ++i) {
        const std::size_t ph = phoff + i * u16(42);
        if (u32(ph) != 1) continue;
        const std::uint32_t offset = u32(ph + 4), filesz = u32(ph + 16), memsz = u32(ph + 20);
        if (offset + filesz > data.size() || filesz > memsz) return false;
        if (const std::uint32_t at = u32(ph + 8); (at >> 14) == (kScratchpadBase >> 14)) {
            const std::uint32_t start = at & (kScratchpadSize - 1);
            if (start + memsz > kScratchpadSize) return false;
            std::memcpy(g_spr + start, data.data() + offset, filesz);
            std::memset(g_spr + start + filesz, 0, memsz - filesz);
            continue;
        }
        const std::uint32_t vaddr = physical(u32(ph + 8));
        if (vaddr + memsz > kRamSize) return false;
        std::memcpy(g_ram + vaddr, data.data() + offset, filesz);
        watch_span(vaddr, filesz, "boot:load_exec");
        std::memset(g_ram + vaddr + filesz, 0, memsz - filesz);
    }
    return true;
}

void sync_iop() {
    const std::uint64_t t = now();
    if (t > g_iop_synced) {
        iop::run(t - g_iop_synced);
        g_iop_synced = t;
    }
    sif::pump();
}

void request_iop_sync() {
    if (g_cpu.budget > 64) set_budget(g_cpu, 64);
}

void boot(std::uint32_t entry, const std::vector<std::string> &args) {
    init_watch();
    hw::reset();
    kernel::reset();
    if (!g_options.disc_path.empty() && !disc::open(g_options.disc_path))
        std::fprintf(stderr, "[ee] cannot open disc image %s\n", g_options.disc_path.c_str());
    if (!g_options.original_disc_path.empty() && !disc::add(g_options.original_disc_path))
        std::fprintf(stderr, "[ee] cannot open the second disc image %s\n", g_options.original_disc_path.c_str());
    iop::set_trace(g_options.trace_iop_modules, g_options.trace_iop_hle);
    iop::reset();
    std::vector<std::string> guest_args = args;
    if (!guest_args.empty() && guest_args[0].find(':') == std::string::npos) {
        std::string name = guest_args[0].substr(guest_args[0].find_last_of("/\\") + 1);
        for (char &ch : name) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        guest_args[0] = "cdrom0:\\" + name + ";1";
    }
    std::uint32_t argv = 0x00000800u, payload = argv + 4u * static_cast<std::uint32_t>(guest_args.size() + 1);
    for (std::size_t i = 0; i < guest_args.size(); ++i) {
        store<std::uint32_t>(g_ram + argv + 4 * i, payload);
        std::memcpy(g_ram + payload, guest_args[i].c_str(), guest_args[i].size() + 1);
        payload += static_cast<std::uint32_t>(guest_args[i].size() + 1);
    }
    store<std::uint32_t>(g_ram + argv + 4 * guest_args.size(), 0);
    kernel::start_main_thread(entry, 0, static_cast<std::uint32_t>(guest_args.size()), argv);
    apply_patches(true);
    schedule(hw::kEventVblank, frame_cycles(), vblank);
}

int run() {
    Cpu &c = g_cpu;
    if (!g_resumed) set_budget(c, kMaxSlice);
    while (!g_halted) {
        if (const int operation = g_state_operation.load(std::memory_order_acquire)) {
            // Request fields stay immutable until completion; never serialize
            // from the browser thread while the emulated CPUs are running.
            const bool loading = operation == 2;
            const bool success = loading ? load_state(g_state_path) : save_state(g_state_path);
            const auto complete = g_state_complete;
            g_state_operation.store(0, std::memory_order_release);
            if (complete) complete(loading, success);
            // A malformed state may have partially replaced machine memory.
            if (loading && !success) halt("Quick load failed. Reload the player to continue safely.");
            if (g_halted) break;
        }
        if (g_state_request) {
            g_state_request = false;
            save_state(g_options.save_state_path);
        }
        c.pc &= ~kUnwind;
        run_due_events();
        kernel::service(c);
        if (g_halted) break;
        if (c.pc == kIdle) {
            idle(c);
            continue;
        }
        if (c.budget <= 0) refill(c);
        {
            // DW3XL debug: remember the last loop iterations to see where the EE sits.
            static std::uint32_t ring_pc[32], ring_after[32];
            static std::int64_t ring_budget[32];
            static unsigned ring_at = 0;
            static bool hooked = false;
            if (!hooked) {
                hooked = true;
                const char *dv = std::getenv("PS2_DW3_DEBUG");
                if (dv && *dv && *dv != '0') std::atexit([] {
                    for (unsigned k = 0; k < 32; ++k) {
                        const unsigned i = (ring_at + k) % 32;
                        std::fprintf(stderr, "[loop] pc %08X budget %lld -> %08X\n", ring_pc[i], static_cast<long long>(ring_budget[i]), ring_after[i]);
                    }
                });
            }
            const unsigned i = ring_at++ % 32;
            ring_pc[i] = c.pc;
            ring_budget[i] = c.budget;
            // While the game's code runs, MXCSR is as the four-lane COP2 arithmetic wants it
            // (fpu.hpp t_chop; PS2_EE_CHOP=0 leaves it alone).
            static const bool chop = [] { const char *e = std::getenv("PS2_EE_CHOP"); return !e || std::atoi(e) != 0; }();
            if (chop) {
                _mm_setcsr(fp4::kCsr);
                fp::t_chop = true;
            }
            dispatch(c, 0, 0);
            if (chop) {
                fp::t_chop = false;
                _mm_setcsr(0x1F80u);
            }
            ring_after[i] = c.pc;
        }
    }
    kernel::dump();
    dump_preempts();
    iop::dump();
    vu::dump();
    sif::dump();
    if (const char *peek = std::getenv("PS2_PEEK")) {
        std::uint32_t at = 0, len = 0;
        if (std::sscanf(peek, "%x,%x", &at, &len) == 2)
            for (std::uint32_t i = 0; i < len; i += 16) {
                std::fprintf(stderr, "[peek] %08X:", at + i);
                for (std::uint32_t j = 0; j < 16 && i + j < len; j += 4) std::fprintf(stderr, " %08X", ld32(at + i + j));
                std::fprintf(stderr, "\n");
            }
    }
    if (const char *path = std::getenv("PS2_DUMP")) {
        if (std::FILE *f = std::fopen(path, "wb")) {
            std::fwrite(g_ram, 1, kRamSize, f);
            std::fwrite(iop::ram_ptr(0), 1, iop::kRamSize, f);
            std::fwrite(iop::spu2::ram(), 2, 1u << 20, f);
            std::fclose(f);
        }
    }
    gs::stats();
    ipu::stats();
    if (const char *path = std::getenv("PS2_DUMP_AUDIO")) iop::spu2::dump_audio(path);
    if (std::getenv("PS2_TRACE_SPU2")) iop::spu2::dump_voices();
    dmac::stats();
    gif::stats();
    vif::stats();
    std::fprintf(stderr, "[ee] stopped after %llu frames, %llu cycles: %s\n",
                 static_cast<unsigned long long>(g_frames), static_cast<unsigned long long>(now()), g_halt_reason.c_str());
    return 0;
}

bool display_frame(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height) { return gs::display(rgba, width, height); }
void cycle_disc_tray() { iop::kernel::cycle_tray(); }
void set_overlay(const std::uint32_t *rgba, std::uint32_t times) {
    std::lock_guard<std::mutex> lock(g_overlay_copy_mutex);
    if (rgba && times == 1) g_overlay_copy.assign(rgba, rgba + 640 * 448);
    else g_overlay_copy.clear();
#ifdef PS2_GPU
    gs::gpu::set_overlay(rgba, times);
#endif
}
bool attach_window(const WindowTarget &t) { return gs::attach_window(static_cast<int>(t.kind), t.display, t.window, t.surface, t.selector, t.width, t.height, t.wait_for_refresh); }
void resize_window(std::uint32_t width, std::uint32_t height) { gs::resize_window(width, height); }
void set_wait_for_refresh(bool wait) { gs::set_wait_for_refresh(wait); }
void detach_window() { gs::detach_window(); }
bool present_frame() { return gs::present(); }
void init_graphics() { gs::init(); }
void start_render_thread() { gs::start_thread(); }
void start_vu_thread() { gs::queue::vu().start(256u << 20); }

std::atomic<double> g_vu_idle_ms{0.0};

double vu_thread_idle_ms() { return g_vu_idle_ms.load(); }
void add_vu_idle_ms(double ms) {
    if (gs::queue::role() == gs::queue::Role::Vu) g_vu_idle_ms.store(g_vu_idle_ms.load() + ms);
}
// The emulation thread's idle time: its waits on the other threads plus the time the window holds
// it back to keep 60 a second (which the window reports here).
std::atomic<double> g_emu_paced_ms{0.0};
void add_emu_paced_ms(double ms) { g_emu_paced_ms.store(g_emu_paced_ms.load() + ms); }
double emu_thread_idle_ms() { return gs::queue::waited_ms(static_cast<gs::queue::Role>(0)) + g_emu_paced_ms.load(); }
double thread_waited_ms(int role) { return gs::queue::waited_ms(static_cast<gs::queue::Role>(role)); }
std::uint64_t vu1_interpreted_calls() { return vu::interpreted_calls(); }

void run_vu_thread() {
    gs::queue::role() = gs::queue::Role::Vu;
    set_thread_class(ThreadClass::critical);
    gs::queue::Ring &in = gs::queue::vu();
    for (;;) {
        gs::queue::Header h;
        const std::uint8_t *payload = nullptr;
        while (in.peek(h, payload)) {
            switch (h.type) {
            case gs::queue::kVif1: vif::transfer(1, payload, h.arg0); break;
            case gs::queue::kVif1Ref: vif::take_ref(h.arg1, h.arg0, h.bytes ? payload : nullptr); break;
            case gs::queue::kVif1TagRef:
                vif::transfer(1, payload, 1);
                vif::take_ref(h.arg1, h.arg0, nullptr);
                break;
            case gs::queue::kPeople: {
                vif::PeopleList *list;
                std::memcpy(&list, payload, sizeof list);
                vif::take_people(list, h.arg0);
                break;
            }
            case gs::queue::kVifBatch: vif::batch_done(h.arg0); break;
            case gs::queue::kVif1Write: vif::write(1, h.arg0, h.arg1); break;
            case gs::queue::kGif: gif::transfer(static_cast<int>(h.arg0), payload, h.arg1); break;
            case gs::queue::kPath3Idle: gif::vif1_idle(); break;
            case gs::queue::kGifReset:
                gif::drop_held();
                gs::queue::render().post(gs::queue::kGifReset, h.arg0, h.arg1, payload, h.bytes);
                break;
            case gs::queue::kVuReset:
                vu::units::sync();
                vif::reset_vu_side();
                vu::reset();
                break;
            case gs::queue::kVuFence:
                vu::units::sync();  // VU1 state is about to be looked at from outside
                g_vu_fence.fetch_add(1);
                gs::queue::notify(g_vu_fence);
                break;
            default: gs::queue::render().post(static_cast<gs::queue::Type>(h.type), h.arg0, h.arg1, payload, h.bytes); break;
            }
            in.pop(h);
        }
        const auto start = std::chrono::steady_clock::now();
        in.wait_for_work(50);
        g_vu_idle_ms.store(g_vu_idle_ms.load() + std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }
}
void post_present() { gs::post_present(); }

Rendered render_pending(bool surface, const std::function<void(const std::uint32_t *, std::uint32_t, std::uint32_t)> &copy,
                        const std::function<void()> &before_present, double budget_ms) {
    static std::vector<std::uint32_t> frame;
    return gs::render_pending([&](const gs::DisplayRegs &regs) {
        if (before_present) before_present();
        if (surface) {
            gs::present(regs);
            if (!copy) return;
        }
        std::uint32_t width = 0, height = 0;
        if (copy && gs::copy_frame(regs, frame, width, height)) copy(frame.data(), width, height);
    }, budget_ms);
}

void wait_render_work(int timeout_ms) { gs::queue::render().wait_for_work(timeout_ms); }
void wake_render_thread() { gs::queue::render().wake(); }
bool copy_frame(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height) { return gs::copy_frame(rgba, width, height); }

bool parse_press(const std::string &spec, Press &press) {
    static const char *const kNames[16] = {"select", "l3", "r3", "start", "up", "right", "down", "left",
                                           "l2", "r2", "l1", "r1", "triangle", "circle", "cross", "square"};
    const auto colon = spec.find(':');
    if (colon == std::string::npos) return false;
    press.frame = std::strtoull(spec.c_str(), nullptr, 10);
    std::string rest = spec.substr(colon + 1);
    press.frames = 6;
    const auto second = rest.find(':');
    if (second != std::string::npos) {
        press.frames = static_cast<std::uint32_t>(std::strtoul(rest.c_str() + second + 1, nullptr, 10));
        rest = rest.substr(0, second);
    }
    press.buttons = 0;
    press.stick = 0;
    static const char *const kStick[8] = {"lup", "ldown", "lleft", "lright", "rup", "rdown", "rleft", "rright"};
    std::size_t start = 0;
    while (start <= rest.size()) {
        const auto plus = rest.find('+', start);
        const std::string name = rest.substr(start, plus == std::string::npos ? std::string::npos : plus - start);
        int bit = -1;
        for (int i = 0; i < 16; ++i)
            if (name == kNames[i]) bit = i;
        int axis = -1;
        for (int i = 0; i < 8; ++i)
            if (name == kStick[i]) axis = i;
        if (bit < 0 && axis < 0) return false;
        if (bit >= 0) press.buttons |= static_cast<std::uint16_t>(1u << bit);
        else press.stick |= static_cast<std::uint8_t>(1u << axis);
        if (plus == std::string::npos) break;
        start = plus + 1;
    }
    return true;
}

bool load_patches(const std::string &path) {
    std::FILE *f = std::fopen(path.c_str(), "r");
    if (!f) return false;
    unsigned place = 0, bytes = 0;
    unsigned long address = 0;
    unsigned long long value = 0;
    while (std::fscanf(f, "%u %lx %u %llx", &place, &address, &bytes, &value) == 4)
        g_options.patches.push_back({static_cast<std::uint8_t>(place), static_cast<std::uint8_t>(bytes), static_cast<std::uint32_t>(address), value});
    std::fclose(f);
    return true;
}

bool parse_axis(const std::string &spec, AxisPress &press) {
    static const char *const kNames[4] = {"rx", "ry", "lx", "ly"};
    std::size_t at = 0;
    const auto field = [&](std::string &out) {
        const auto colon = spec.find(':', at);
        if (colon == std::string::npos) return false;
        out = spec.substr(at, colon - at);
        at = colon + 1;
        return true;
    };
    std::string frame, axis, value;
    if (!field(frame) || !field(axis)) return false;
    const auto tail = spec.find(':', at);
    value = spec.substr(at, tail == std::string::npos ? std::string::npos : tail - at);
    press.frame = std::strtoull(frame.c_str(), nullptr, 10);
    press.axis = -1;
    for (int i = 0; i < 4; ++i)
        if (axis == kNames[i]) press.axis = i;
    if (press.axis < 0) return false;
    press.value = static_cast<std::uint8_t>(std::strtoul(value.c_str(), nullptr, 0));
    press.frames = 6;
    if (tail != std::string::npos) press.frames = static_cast<std::uint32_t>(std::strtoul(spec.c_str() + tail + 1, nullptr, 10));
    return press.frame || press.frames;
}

double gpu_busy_ms() { return gs::gpu_busy_ms(); }
double drawing_room_ms() { return gs::drawing_room_ms(); }
double drawing_handing_ms() { return gs::drawing_handing_ms(); }

#ifdef __EMSCRIPTEN__
EM_ASYNC_JS(void, ps2_browser_yield, (), {
    if (!Module.yieldPort) {
        const channel = new MessageChannel();
        Module.yieldWaiters = [];
        channel.port1.onmessage = () => Module.yieldWaiters.shift()();
        Module.yieldPort = channel.port2;
    }
    await new Promise((resolve) => { Module.yieldWaiters.push(resolve); Module.yieldPort.postMessage(0); });
});
void browser_yield() { ps2_browser_yield(); }
#else
void browser_yield() {}
#endif

std::uint64_t frames_run() { return g_frames; }
std::uint64_t primitives_drawn() { return gs::primitives_drawn(); }
void set_pad_buttons(std::uint16_t pressed, int pad) { iop::sio2::set_buttons(pad, pressed); }
void set_pad_axis(int axis, std::uint8_t value, int pad) { iop::sio2::set_axis(pad, axis, value); }
void set_pad_pressure(int button, std::uint8_t value, int pad) { iop::sio2::set_pressure(pad, button, value); }
void set_pad_connected(int pad, bool connected) { iop::sio2::set_connected(pad, connected); }
std::uint16_t pad_rumble(int pad) { return iop::sio2::rumble(pad); }
void set_audio_sink(std::function<void(const std::int16_t *, std::size_t)> sink) { iop::spu2::set_sink(std::move(sink)); }

}
