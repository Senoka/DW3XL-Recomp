// Crash and freeze logger for the native runner (see runtime/include/ps2/diagnostics.hpp).
#include "watchdog.hpp"
#include "ps2/cpu.hpp"

#include "ps2/diagnostics.hpp"
#include "ps2/system.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <exception>
#include <string>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dbghelp.h>
#include <tlhelp32.h>
#include <timeapi.h>
#pragma comment(lib, "dbghelp.lib")
#pragma comment(lib, "winmm.lib")
#endif
#include <algorithm>
#include <map>
#include <unordered_map>
#include <vector>
#include <ctime>

namespace watchdog {

namespace {

std::atomic<bool> g_running{false}, g_asking{false};
std::string g_log_dir;

// Writes logs\freeze-<time>.dmp with every thread's stack (open with WinDbg; resolve ps2run offsets
// with a link map) so a freeze can be diagnosed after the window is closed.
void write_minidump() {
#ifdef _WIN32
    char name[64];
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_s(&tm, &now);
    std::strftime(name, sizeof name, "\\freeze-%Y%m%d-%H%M%S.dmp", &tm);
    const std::string path = g_log_dir + name;
    const HANDLE file = CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    // Thread stacks and modules only: data segments would include the 256 MB EE RAM array.
    const auto type = static_cast<MINIDUMP_TYPE>(MiniDumpNormal | MiniDumpWithThreadInfo);
    const bool ok = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file, type, nullptr, nullptr, nullptr);
    CloseHandle(file);
    std::fprintf(stderr, "[diagnostics] %s %s\n", ok ? "wrote" : "failed to write", path.c_str());
#endif
}

#ifdef _WIN32
std::string host_stack(CONTEXT *context) {
    (void)context;
    void *frames[48];
    const USHORT n = CaptureStackBackTrace(0, 48, frames, nullptr);
    const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    std::string out = "host stack (offsets into ps2run.exe; others absolute):\n";
    char line[96];
    for (USHORT i = 0; i < n; ++i) {
        const auto a = reinterpret_cast<std::uintptr_t>(frames[i]);
        HMODULE module = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(frames[i]), &module);
        if (reinterpret_cast<std::uintptr_t>(module) == base) std::snprintf(line, sizeof line, "  ps2run+0x%llX\n", static_cast<unsigned long long>(a - base));
        else std::snprintf(line, sizeof line, "  0x%llX\n", static_cast<unsigned long long>(a));
        out += line;
    }
    return out;
}

LONG WINAPI on_crash(EXCEPTION_POINTERS *info) {
    char reason[400];
    const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    const auto at = reinterpret_cast<std::uintptr_t>(info->ExceptionRecord->ExceptionAddress);
    // Whose code it was in (a graphics driver's, say), and the address it asked for.
    HMODULE module = nullptr;
    char name[MAX_PATH] = "no file";
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(at), &module)) GetModuleFileNameA(module, name, MAX_PATH);
    const char *const slash = std::strrchr(name, '\\');
    const auto from = module ? reinterpret_cast<std::uintptr_t>(module) : base;
    char asked[64] = "";
    if (info->ExceptionRecord->NumberParameters >= 2)
        std::snprintf(asked, sizeof asked, ", %s 0x%llX", info->ExceptionRecord->ExceptionInformation[0] == 1 ? "writing to" : "reading from", static_cast<unsigned long long>(info->ExceptionRecord->ExceptionInformation[1]));
    std::snprintf(reason, sizeof reason, "host exception 0x%08lX at %s+0x%llX%s", info->ExceptionRecord->ExceptionCode, slash ? slash + 1 : name, static_cast<unsigned long long>(at - from), asked);
    ps2::diagnostics::report("crash", reason, host_stack(info->ContextRecord));
    return EXCEPTION_EXECUTE_HANDLER;
}
#endif

#ifdef _WIN32
// PS2_PROFILE_WIN=<file>: sampling profiler. About every millisecond every other thread of the
// process is suspended and its instruction pointer counted (per thread); every 10 s the counts
// are written to <file> as "thread <id> samples <n>" blocks of "<count> ps2run+0x<offset>" lines,
// most frequent first. Resolve the offsets with build\...\ps2run.map.
void profile(std::string path) {
    const DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
    const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    std::map<DWORD, std::unordered_map<std::uintptr_t, std::uint32_t>> hits;
    std::map<DWORD, std::uint64_t> totals;
    std::map<DWORD, HANDLE> handles;
    std::unordered_map<std::uint32_t, std::uint32_t> guest, guest_ra;
    std::uint64_t guest_total = 0;
    auto last_write = std::chrono::steady_clock::now(), last_scan = last_write - std::chrono::seconds(10);
    timeBeginPeriod(1);
    // PS2_PROFILE_FROM / PS2_PROFILE_TO: sample only between these frame counts (the heavy part of a run).
    const std::uint64_t from = std::getenv("PS2_PROFILE_FROM") ? std::strtoull(std::getenv("PS2_PROFILE_FROM"), nullptr, 10) : 0;
    const std::uint64_t to = std::getenv("PS2_PROFILE_TO") ? std::strtoull(std::getenv("PS2_PROFILE_TO"), nullptr, 10) : ~0ull;
    // PS2_PROFILE_STACKS=<file>: also who called whom in the game thread, a line a sample: offsets, innermost first.
    static std::FILE *stacks = std::getenv("PS2_PROFILE_STACKS") ? std::fopen(std::getenv("PS2_PROFILE_STACKS"), "w") : nullptr;
    while (g_running.load()) {
        const auto now = std::chrono::steady_clock::now();
        const std::uint64_t frame = ps2::frame_count();
        static bool final_written = false;
        const bool sampling = frame >= from && frame < to;
        if (!sampling && (frame < from || final_written)) {
            Sleep(1);
            continue;
        }
        if (now - last_scan > std::chrono::seconds(2)) {  // pick up new threads
            last_scan = now;
            const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
            THREADENTRY32 te{sizeof te};
            for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
                if (te.th32OwnerProcessID == pid && te.th32ThreadID != self && !handles.count(te.th32ThreadID))
                    if (HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID)) handles[te.th32ThreadID] = h;
            CloseHandle(snap);
        }
        // The game's own program counter as well (it moves at calls and returns, so it names the
        // game routine running, or the call it is in): counted per 256 bytes of game code and
        // written to <file>.guest, to see which part of the game the emulation thread's time goes to.
        if (sampling) ++guest[ps2::g_cpu.pc & ~0xFFu], ++guest_ra[ps2::g_cpu.r[31].w[0] & ~0xFFu], ++guest_total;
        // PS2_PROFILE_PC=<hex>: only while the game's program counter is in that 256-byte stretch.
        static const std::uint32_t only_pc = std::getenv("PS2_PROFILE_PC") ? static_cast<std::uint32_t>(std::strtoul(std::getenv("PS2_PROFILE_PC"), nullptr, 16)) : 0u;
        const bool wanted = !only_pc || (ps2::g_cpu.pc & ~0xFFu) == only_pc;
        for (auto &[id, h] : handles) {
            if (!sampling || !wanted) break;
            if (SuspendThread(h) == static_cast<DWORD>(-1)) continue;
            CONTEXT c{};
            std::uintptr_t chain[96];
            int deep = 0;
            const bool walk = stacks && id == ps2::game_thread_id();
            c.ContextFlags = walk ? CONTEXT_CONTROL | CONTEXT_INTEGER : CONTEXT_CONTROL;
            if (GetThreadContext(h, &c)) {
                for (CONTEXT w = c; walk && deep < 96 && w.Rip;) {
                    chain[deep++] = w.Rip;
                    DWORD64 image = 0;
                    PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(w.Rip, &image, nullptr);
                    if (fn) {
                        void *data = nullptr;
                        DWORD64 frame_at = 0;
                        RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, w.Rip, fn, &w, &data, &frame_at, nullptr);
                    } else if (deep == 1) {
                        w.Rip = *reinterpret_cast<DWORD64 *>(w.Rsp), w.Rsp += 8;
                    } else {
                        break;
                    }
                }
                ++totals[id];
                const std::uintptr_t ip = c.Rip;
                const bool inside = ip >= base && ip - base < 0x10000000;
                ++hits[id][inside ? ip - base : ip | (std::uintptr_t{1} << 63)];
                // Outside the exe (memcpy and friends are usually leaves): also count the return
                // address on top of the stack, as "caller" rows, to see who calls them.
                if (!inside) {
                    std::uintptr_t ret = 0;
                    SIZE_T got = 0;
                    if (ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void *>(c.Rsp), &ret, sizeof ret, &got) && ret >= base && ret - base < 0x10000000)
                        ++hits[id][(ret - base) | (std::uintptr_t{1} << 62)];
                }
            }
            const std::uint32_t game_at = ps2::g_cpu.pc, game_back = ps2::g_cpu.r[31].w[0];
            ResumeThread(h);
            if (deep) std::fprintf(stacks, "@%X,%X ", game_at, game_back);  // (where the game is, and where it returns to)
            for (int k = 0; k < deep; ++k) std::fprintf(stacks, "%llX%c", static_cast<unsigned long long>(chain[k] >= base && chain[k] - base < 0x10000000 ? chain[k] - base : 0), k + 1 < deep ? ' ' : '\n');
        }
        if (now - last_write > std::chrono::seconds(10) || !sampling) {
            last_write = now;
            if (!sampling && stacks) std::fclose(stacks), stacks = nullptr;
            if (!sampling) final_written = true;  // window over: write once, then stop
            if (std::FILE *f = std::fopen(path.c_str(), "w")) {
                for (auto &[id, table] : hits) {
                    std::vector<std::pair<std::uint32_t, std::uintptr_t>> rows;
                    for (auto &[ip, n] : table) rows.push_back({n, ip});
                    std::sort(rows.rbegin(), rows.rend());
                    std::fprintf(f, "thread %lu samples %llu\n", id, static_cast<unsigned long long>(totals[id]));
                    for (std::size_t i = 0; i < rows.size() && i < 20000; ++i) {
                        if ((rows[i].second >> 62) == 1) {
                            std::fprintf(f, "%u caller+0x%llX\n", rows[i].first, static_cast<unsigned long long>(rows[i].second & ((std::uintptr_t{1} << 62) - 1)));
                        } else if (rows[i].second >> 63) {
                            const std::uintptr_t at = rows[i].second & ~(std::uintptr_t{1} << 63);
                            HMODULE module = nullptr;
                            char name[MAX_PATH] = "?";
                            if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(at), &module)) {
                                GetModuleFileNameA(module, name, MAX_PATH);
                                const char *slash = std::strrchr(name, '\\');
                                if (slash) std::memmove(name, slash + 1, std::strlen(slash));
                            }
                            std::fprintf(f, "%u ext:%s+0x%llX\n", rows[i].first, name,
                                         static_cast<unsigned long long>(at - reinterpret_cast<std::uintptr_t>(module)));
                        }
                        else std::fprintf(f, "%u ps2run+0x%llX\n", rows[i].first, static_cast<unsigned long long>(rows[i].second));
                    }
                }
                std::fclose(f);
            }
            if (std::FILE *f = std::fopen((path + ".guest").c_str(), "w")) {
                for (const auto *table : {&guest, &guest_ra}) {
                    std::vector<std::pair<std::uint32_t, std::uint32_t>> rows;
                    for (const auto &[pc, n] : *table) rows.push_back({n, pc});
                    std::sort(rows.rbegin(), rows.rend());
                    std::fprintf(f, "%s, %llu samples\n", table == &guest ? "pc" : "ra", static_cast<unsigned long long>(guest_total));
                    for (std::size_t i = 0; i < rows.size() && i < 60; ++i) std::fprintf(f, "%5.1f%%  %08X\n", 100.0 * rows[i].first / static_cast<double>(std::max<std::uint64_t>(1, guest_total)), rows[i].second);
                }
                std::fclose(f);
            }
        }
        Sleep(1);
    }
    timeEndPeriod(1);
}
#endif

void watch(double freeze_seconds) {
    using clock = std::chrono::steady_clock;
    std::uint64_t last_frame = ps2::frame_count(), beat_frame = last_frame, beat_calls = ps2::diagnostics::syscall_count();
    auto last_change = clock::now(), beat = clock::now();
    bool reported = false;
    while (g_running.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(std::getenv("PS2_HEARTBEAT") ? 50 : 500));
        if (ps2::halted()) return;
        const auto t = clock::now();
        const std::uint64_t frame = ps2::frame_count();
        if (g_asking.load()) {
            last_change = t;
        } else if (frame != last_frame) {
            if (frame > last_frame + 600) {  // a save state was loaded: restart the fps window
                beat = t;
                beat_frame = frame;
                beat_calls = ps2::diagnostics::syscall_count();
            }
            last_frame = frame;
            last_change = t;
            reported = false;
        } else if (!reported && std::chrono::duration<double>(t - last_change).count() >= freeze_seconds) {
            reported = true;
            char reason[96];
            std::snprintf(reason, sizeof reason, "no new frame for %.0f seconds (frame %llu)", freeze_seconds, static_cast<unsigned long long>(frame));
            ps2::diagnostics::report("freeze", reason);
            write_minidump();
        }
        const double since = std::chrono::duration<double>(t - beat).count();
        // PS2_HEARTBEAT=n: every n seconds instead of 60 (headless benchmarks; same format as [speed]).
        static const double every = std::getenv("PS2_HEARTBEAT") ? std::max(0.5, std::atof(std::getenv("PS2_HEARTBEAT"))) : 60.0;
        if (since >= every && every < 60.0) {
            std::fprintf(stderr, "[speed] frame %llu %.1f fps (heartbeat)\n", static_cast<unsigned long long>(frame), static_cast<double>(frame - beat_frame) / since);
            std::fflush(stderr);
            beat = t;
            beat_frame = frame;
            beat_calls = ps2::diagnostics::syscall_count();
        } else if (since >= 60.0) {
            const std::uint64_t calls = ps2::diagnostics::syscall_count();
            std::fprintf(stderr, "[heartbeat] frame %llu, %.1f fps, %.0f syscalls/s\n", static_cast<unsigned long long>(frame),
                         static_cast<double>(frame - beat_frame) / since, static_cast<double>(calls - beat_calls) / since);
            std::fflush(stderr);
            beat = t;
            beat_frame = frame;
            beat_calls = calls;
        }
    }
}

}

void start(const std::string &log_dir) {
    ps2::diagnostics::set_log_dir(log_dir);
    g_log_dir = log_dir;
#ifdef _WIN32
    SetUnhandledExceptionFilter(on_crash);
#endif
    std::set_terminate([] {
        std::string what = "std::terminate";
        if (const auto e = std::current_exception()) {
            try {
                std::rethrow_exception(e);
            } catch (const std::exception &x) {
                what += std::string(": ") + x.what();
            } catch (...) {
            }
        }
        ps2::diagnostics::report("crash", what);
        std::abort();
    });
    g_running = true;
    std::thread(watch, 5.0).detach();
#ifdef _WIN32
    if (const char *path = std::getenv("PS2_PROFILE_WIN")) std::thread(profile, std::string(path)).detach();
#endif
    std::fprintf(stderr, "[diagnostics] crash/freeze reports go to %s\n", log_dir.c_str());
}

void asking(bool on) { g_asking = on; }

void prefer_performance() {
#ifdef _WIN32
    if (const char *e = std::getenv("PS2_SCHED"); e && std::atoi(e) == 0) return;
    const HANDLE process = GetCurrentProcess();
    SetPriorityClass(process, ABOVE_NORMAL_PRIORITY_CLASS);
    // Opt out of power throttling (EcoQoS) and of coarse timers for background windows.
    PROCESS_POWER_THROTTLING_STATE throttling{};
    throttling.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    throttling.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | 0x4u /* IGNORE_TIMER_RESOLUTION */;
    throttling.StateMask = 0;
    if (!SetProcessInformation(process, ProcessPowerThrottling, &throttling, sizeof throttling)) {
        throttling.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
        SetProcessInformation(process, ProcessPowerThrottling, &throttling, sizeof throttling);
    }
    timeBeginPeriod(1);
    // Hybrid CPUs. The whole process used to keep to the cores of the highest efficiency class (the
    // performance cores): right while three threads did all the work. In a big battle some
    // twenty-five are busy now (posing, drawing and tile binning helpers), and on eight
    // performance cores they queued for a processor while sixteen efficiency cores stood idle:
    // 130 -> 153 frames in the first two seconds of a 300-soldier scene with the restriction
    // gone. The threads the frame waits for keep to the fast cores one by one instead
    // (runtime/src/thread_class.cpp). PS2_SCHED=1: the old restriction.
    ULONG bytes = 0;
    GetSystemCpuSetInformation(nullptr, 0, &bytes, process, 0);
    std::vector<unsigned char> buffer(bytes);
    unsigned performance = 0, all = 0;
    if (bytes && GetSystemCpuSetInformation(reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(buffer.data()), bytes, &bytes, process, 0)) {
        BYTE best = 0;
        for (ULONG at = 0; at < bytes;) {
            const auto *info = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION *>(buffer.data() + at);
            if (info->Type == CpuSetInformation) best = std::max(best, info->CpuSet.EfficiencyClass);
            at += info->Size;
        }
        std::vector<ULONG> ids;
        for (ULONG at = 0; at < bytes;) {
            const auto *info = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION *>(buffer.data() + at);
            if (info->Type == CpuSetInformation) {
                ++all;
                if (info->CpuSet.EfficiencyClass == best) ids.push_back(info->CpuSet.Id);
            }
            at += info->Size;
        }
        performance = static_cast<unsigned>(ids.size());
        // Only when there are two kinds of core and enough of the fast kind for the busy threads.
        static const bool fast_only = [] { const char *e = std::getenv("PS2_SCHED"); return e && std::atoi(e) == 1; }();
        if (performance < all && performance >= 8 && fast_only) SetProcessDefaultCpuSets(process, ids.data(), static_cast<ULONG>(ids.size()));
        else performance = 0;
    }
    std::fprintf(stderr, "[sched] above-normal priority, no power throttling, 1 ms timers%s\n", performance ? ", performance cores only" : "");
#endif
}

void stop() { g_running = false; }

}
