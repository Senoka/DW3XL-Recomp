// Which cores a thread should have. On a processor with fast and slow cores (Intel's P and E cores)
// some twenty-five threads are busy in a big battle. The process as a whole may use every core
// (host/watchdog.cpp); the threads the frame waits for (the emulation thread, its posing helpers,
// the VIF1 and render threads) are marked critical here and keep to the fast ones, so that the
// helpers with time to spare (draw workers, tile binning, uploads) land on the others.
//   critical:   the fast cores only (CPU sets of the highest efficiency class), priority above normal
//   background: any core, usual priority
// Measured in a 300-soldier scene: the posing passes twice as fast with the critical threads kept
// to the fast cores (2082 -> 1073 us and 1347 -> 671 us); putting the background threads on the
// slow cores only made the scene slower (tile binning is on the frame's path too).
// PS2_THREAD_CLASSES=0 leaves every thread as the system starts it (bits: see below).
#include "ps2/memory.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>

#include <map>
#include <tuple>
#include <unordered_map>
#endif

namespace ps2 {

namespace {

#ifdef _WIN32
// The process affinity mask when it has been narrowed (start /affinity, Task Manager's "Set
// affinity"), with the processor group it applies to; 0 when the process may use every processor.
DWORD_PTR narrowed_mask(WORD &group) {
    DWORD_PTR process = 0, system = 0;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &process, &system) || !process || process == system) return 0;
    PROCESSOR_NUMBER here{};
    GetCurrentProcessorNumberEx(&here);
    group = here.Group;
    return process;
}
#endif

}

// How many logical processors the process may use. Thread pools are sized from this (tile binning,
// upload copies, draw workers, posing helpers), so a run narrowed to four processors sets itself up
// as it would on a four-processor PC.
unsigned logical_processors() {
    static const unsigned n = [] {
        unsigned count = std::max(1u, std::thread::hardware_concurrency());
#ifdef _WIN32
        WORD group = 0;
        if (DWORD_PTR mask = narrowed_mask(group)) {
            unsigned bits = 0;
            for (; mask; mask &= mask - 1) ++bits;
            count = std::max(1u, bits);
        }
#endif
        std::fprintf(stderr, "[threads] %u logical processors\n", count);
        return count;
    }();
    return n;
}

// How long a waiting thread watches for its work before it sleeps, as a percentage of the spins
// tuned on a 32-processor PC. Spinning answers within microseconds while processors sit idle; on a
// PC with few, the spinning thread takes a processor from the threads that have the work it waits
// for. PS2_SPIN=<percent> overrides.
unsigned spin_percent() {
    static const unsigned pct = [] {
        const char *e = std::getenv("PS2_SPIN");
        const unsigned cores = logical_processors();
        const unsigned value = e ? static_cast<unsigned>(std::clamp(std::atoi(e), 0, 400)) : cores >= 12 ? 100u : cores >= 8 ? 50u : 10u;
        std::fprintf(stderr, "[threads] waits spin %u%% of the full time\n", value);
        return value;
    }();
    return pct;
}

int spins(int full) { return static_cast<int>(static_cast<long long>(full) * spin_percent() / 100); }

// PS2_SAMPLE=<file>: a sampling profile of the whole process (Windows). Every millisecond each
// thread that ran since the last look is stopped for a moment and where it is noted, if it is
// running: one stopped inside a system call that waits (just after a syscall instruction) is
// asleep. So the counts say where the threads were found working, thread by thread, about a
// millisecond each. Lines "s,<thread id>,<address>,<count>", "w,<thread id>,<count asleep>" and
// "m,<base>,<size>,<module name>"; dw3xl/samples.py names the addresses from the linker map.
// For the thread that runs the game's code (mark_guest_thread), each sample also notes the game's own
// callers at that moment: its ra register and the return addresses saved on its stack (words that
// follow a jal or jalr), nearest first: lines "g,<thread id>,<address>,<ra>;<ra>;...,<count>". The
// thread is stopped while they are read.
#ifdef _WIN32
namespace {
std::atomic<bool> g_sampling{false};
std::thread g_sampler;
std::atomic<DWORD> g_guest_thread{0};

using Callers = std::array<std::uint32_t, 10>;

Callers guest_callers() {
    Callers out{};
    int n = 0;
    out[n++] = g_cpu.r[31].w[0];
    const std::uint32_t sp = g_cpu.r[29].w[0] & (kRamSize - 1);
    for (std::uint32_t at = sp; at < sp + 0x1000u && at + 4 <= kRamSize && n < static_cast<int>(out.size()); at += 8) {
        std::uint32_t r;
        std::memcpy(&r, g_ram + at, 4);
        if (r < 0x00100008u || r >= 0x08000000u || (r & 3u)) continue;
        std::uint32_t call;
        std::memcpy(&call, g_ram + r - 8, 4);
        if ((call >> 26) != 3u && (call & 0xFC00003Fu) != 0x00000009u) continue;
        out[n++] = r;
    }
    return out;
}

void sample_loop(std::string path) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    const DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
    struct Watched {
        HANDLE handle;
        ULONG64 cycles;
    };
    std::unordered_map<DWORD, Watched> threads;
    std::map<std::pair<DWORD, DWORD64>, ULONG64> weights;
    std::map<DWORD, ULONG64> asleep;
    // PS2_SAMPLE_CALLERS=1: also the word at the top of the stack, which is the return address in a
    // function that keeps nothing there (memcpy, memset): lines "c,<thread id>,<address>,<word>,<count>".
    const bool callers = std::getenv("PS2_SAMPLE_CALLERS") != nullptr;
    std::map<std::tuple<DWORD, DWORD64, DWORD64>, ULONG64> tops;
    std::map<std::tuple<DWORD, DWORD64, Callers>, ULONG64> guest;
    auto listed = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    while (g_sampling.load(std::memory_order_relaxed)) {
        if (std::chrono::steady_clock::now() - listed > std::chrono::milliseconds(500)) {
            listed = std::chrono::steady_clock::now();
            const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
            THREADENTRY32 te{};
            te.dwSize = sizeof te;
            for (BOOL more = Thread32First(snap, &te); more; more = Thread32Next(snap, &te)) {
                if (te.th32OwnerProcessID != pid || te.th32ThreadID == self || threads.count(te.th32ThreadID)) continue;
                const HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
                ULONG64 cycles = 0;
                if (h) QueryThreadCycleTime(h, &cycles);
                if (h) threads[te.th32ThreadID] = {h, cycles};
            }
            CloseHandle(snap);
        }
        for (auto &[tid, t] : threads) {
            ULONG64 cycles = 0;
            if (!QueryThreadCycleTime(t.handle, &cycles)) continue;
            const ULONG64 used = cycles - t.cycles;
            t.cycles = cycles;
            if (used < 20000) continue;  // asleep since the last look
            // Nothing that could take a lock (the heap's) while the thread is stopped.
            if (SuspendThread(t.handle) == static_cast<DWORD>(-1)) continue;
            CONTEXT ctx{};
            ctx.ContextFlags = CONTEXT_CONTROL;
            const bool got = GetThreadContext(t.handle, &ctx) != 0;
            DWORD64 top = 0;
            if (got && callers) std::memcpy(&top, reinterpret_cast<const void *>(ctx.Rsp), sizeof top);  // its stack, while it is stopped
            const bool is_guest = got && tid == g_guest_thread.load(std::memory_order_relaxed);
            const Callers game_callers = is_guest ? guest_callers() : Callers{};
            ResumeThread(t.handle);
            if (!got) continue;
            std::uint8_t before[2] = {};
            // The two bytes before the instruction: readable code when on the same page (a thread
            // stopped at the very start of a page, as in a driver's generated code, crashed this).
            if ((ctx.Rip & 0xFFFu) >= 2) std::memcpy(before, reinterpret_cast<const void *>(ctx.Rip - 2), 2);
            if (before[0] == 0x0F && before[1] == 0x05) ++asleep[tid];
            else {
                ++weights[{tid, ctx.Rip}];
                if (callers) ++tops[{tid, ctx.Rip, top}];
                if (is_guest) ++guest[{tid, ctx.Rip, game_callers}];
            }
        }
        Sleep(1);
    }
    std::FILE *f = std::fopen(path.c_str(), "w");
    if (!f) return;
    for (const auto &[key, count] : weights) std::fprintf(f, "s,%lu,%llx,%llu\n", key.first, static_cast<unsigned long long>(key.second), static_cast<unsigned long long>(count));
    for (const auto &[tid, count] : asleep) std::fprintf(f, "w,%lu,%llu\n", tid, static_cast<unsigned long long>(count));
    for (const auto &[key, count] : tops)
        std::fprintf(f, "c,%lu,%llx,%llx,%llu\n", std::get<0>(key), static_cast<unsigned long long>(std::get<1>(key)), static_cast<unsigned long long>(std::get<2>(key)), static_cast<unsigned long long>(count));
    for (const auto &[key, count] : guest) {
        std::fprintf(f, "g,%lu,%llx,", std::get<0>(key), static_cast<unsigned long long>(std::get<1>(key)));
        for (std::uint32_t r : std::get<2>(key))
            if (r) std::fprintf(f, "%x;", r);
        std::fprintf(f, ",%llu\n", static_cast<unsigned long long>(count));
    }
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
    MODULEENTRY32W me{};
    me.dwSize = sizeof me;
    for (BOOL more = Module32FirstW(snap, &me); more; more = Module32NextW(snap, &me)) {
        char name[MAX_PATH * 3] = "";
        WideCharToMultiByte(CP_UTF8, 0, me.szModule, -1, name, sizeof name, nullptr, nullptr);
        std::fprintf(f, "m,%llx,%lx,%s\n", static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(me.modBaseAddr)), me.modBaseSize, name);
    }
    CloseHandle(snap);
    std::fclose(f);
    for (auto &[tid, t] : threads) CloseHandle(t.handle);
}
}  // namespace
#endif

void mark_guest_thread() {
#ifdef _WIN32
    g_guest_thread.store(GetCurrentThreadId());
#endif
}

unsigned long game_thread_id() {
#ifdef _WIN32
    return g_guest_thread.load();
#else
    return 0;
#endif
}

void start_sampler() {
#ifdef _WIN32
    const char *path = std::getenv("PS2_SAMPLE");
    if (!path || g_sampling.exchange(true)) return;
    g_sampler = std::thread(sample_loop, std::string(path));
#endif
}

void stop_sampler() {
#ifdef _WIN32
    if (!g_sampling.exchange(false)) return;
    g_sampler.join();
#endif
}

#ifdef _WIN32
namespace {
std::atomic<unsigned> g_slow{0};
}
#endif
unsigned slow_processors() {
#ifdef _WIN32
    return g_slow.load();
#else
    return 0;
#endif
}

void set_thread_class(ThreadClass kind) {
#ifdef _WIN32
    // Bits: 1 critical threads above normal priority, 2 critical threads on the fast cores,
    // 4 background threads below normal priority, 8 background threads on the slow cores.
    static const int mode = [] { const char *e = std::getenv("PS2_THREAD_CLASSES"); return e ? std::atoi(e) : 3; }();
    const HANDLE thread = GetCurrentThread();
    // The fast cores and the slow ones: the CPU sets with the highest efficiency class, and the
    // rest. Both empty when all cores are alike. Only the processors the process may use count (a
    // run narrowed to slow cores alone has one kind of core).
    static std::vector<ULONG> fast, slow;
    static const bool known = [] {
        ULONG bytes = 0;
        GetSystemCpuSetInformation(nullptr, 0, &bytes, GetCurrentProcess(), 0);
        std::vector<unsigned char> buffer(bytes);
        if (!bytes || !GetSystemCpuSetInformation(reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(buffer.data()), bytes, &bytes, GetCurrentProcess(), 0)) return false;
        WORD group = 0;
        const DWORD_PTR mask = narrowed_mask(group);
        const auto usable = [&](const SYSTEM_CPU_SET_INFORMATION *info) {
            if (info->Type != CpuSetInformation) return false;
            if (!mask) return true;
            return info->CpuSet.Group == group && info->CpuSet.LogicalProcessorIndex < 64 && ((mask >> info->CpuSet.LogicalProcessorIndex) & 1) != 0;
        };
        int best = 0, worst = 255;
        for (ULONG at = 0; at < bytes;) {
            const auto *info = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION *>(buffer.data() + at);
            if (usable(info)) {
                best = std::max<int>(best, info->CpuSet.EfficiencyClass);
                worst = std::min<int>(worst, info->CpuSet.EfficiencyClass);
            }
            at += info->Size;
        }
        if (best <= worst) return false;
        for (ULONG at = 0; at < bytes;) {
            const auto *info = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION *>(buffer.data() + at);
            if (usable(info)) (info->CpuSet.EfficiencyClass == best ? fast : slow).push_back(info->CpuSet.Id);
            at += info->Size;
        }
        g_slow.store(static_cast<unsigned>(slow.size()));
        std::fprintf(stderr, "[threads] %zu fast and %zu slow logical processors (thread classes %d)\n", fast.size(), slow.size(), mode);
        return true;
    }();
    if (kind == ThreadClass::background) {
        if (mode & 4) SetThreadPriority(thread, THREAD_PRIORITY_BELOW_NORMAL);
        if ((mode & 8) && known) SetThreadSelectedCpuSets(thread, slow.data(), static_cast<ULONG>(slow.size()));
        return;
    }
    if (mode & 1) SetThreadPriority(thread, THREAD_PRIORITY_ABOVE_NORMAL);
    if (kind == ThreadClass::spare) {
        if ((mode & 2) && known) SetThreadSelectedCpuSets(thread, slow.data(), static_cast<ULONG>(slow.size()));
        return;
    }
    if ((mode & 2) && known) SetThreadSelectedCpuSets(thread, fast.data(), static_cast<ULONG>(fast.size()));
#else
    (void)kind;
#endif
}


// PS2_FRAME_TIMES=<file>: a line for every emulated vertical blank (after the frame pacing) and for
// every picture handed to the screen, written when the window closes:
//   v,<microseconds>,<vblank number>,<the game's own frame counter>
//   p,<microseconds>,<vblank number the picture was started at>,0
//   r,<microseconds>,<the screen's refresh period in nanoseconds>,0  (a refresh of the screen, as the compositor saw it)
// Shows what per-second averages hide: uneven gaps between pictures, vblanks in which the game did
// not finish a frame of its own (the picture repeats), and where pictures fall against the refreshes.
namespace {
struct FrameMark {
    std::int64_t ns;
    std::uint32_t a, b;
};
constexpr std::size_t kMarks = 1u << 20;
struct MarkLog {
    FrameMark *marks = nullptr;  // written by one thread only; never freed
    std::atomic<std::size_t> count{0};
};
MarkLog g_mark_logs[3];
const char *frame_times_path() {
    static const char *path = std::getenv("PS2_FRAME_TIMES");
    return path;
}
}

bool frame_times_on() { return frame_times_path() != nullptr; }

void note_frame_time(int kind, std::uint32_t a, std::uint32_t b, std::int64_t at_ns) {
    if (!frame_times_path() || kind < 0 || kind > 2) return;
    MarkLog &log = g_mark_logs[kind];
    const std::size_t n = log.count.load(std::memory_order_relaxed);
    if (n >= kMarks) return;
    if (!log.marks) log.marks = new FrameMark[kMarks];
    if (at_ns < 0) at_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    log.marks[n] = {at_ns, a, b};
    log.count.store(n + 1, std::memory_order_release);
}

void write_frame_times() {
    const char *path = frame_times_path();
    if (!path) return;
    std::FILE *f = std::fopen(path, "w");
    if (!f) return;
    std::int64_t origin = INT64_MAX;
    for (MarkLog &log : g_mark_logs)
        if (log.count.load(std::memory_order_acquire)) origin = std::min(origin, log.marks[0].ns);
    for (int kind = 0; kind < 3; ++kind) {
        const std::size_t n = g_mark_logs[kind].count.load(std::memory_order_acquire);
        for (std::size_t i = 0; i < n; ++i) {
            const FrameMark &m = g_mark_logs[kind].marks[i];
            std::fprintf(f, "%c,%lld,%u,%u\n", "vpr"[kind], static_cast<long long>((m.ns - origin) / 1000), m.a, m.b);
        }
    }
    std::fclose(f);
}

double hitch_log_ms() {
    static const double ms = [] { const char *e = std::getenv("PS2_HITCH_LOG"); return e ? std::atof(e) : 0.0; }();
    return ms;
}

void hitch_note(const char *what, double ms, double amount) {
    if (hitch_log_ms() > 0.0 && ms >= 0.25) std::fprintf(stderr, "[hitch-cost] frame %llu: %s (%.0f): %.2f ms\n", static_cast<unsigned long long>(frame_count()), what, amount, ms);
}

}
