#include "ps2/diagnostics.hpp"

#include "ps2/memory.hpp"
#include "ps2/settings.hpp"
#include "ps2/system.hpp"

#include <atomic>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <map>
#include <mutex>

namespace ps2::diagnostics {

namespace {

std::string g_dir;
std::mutex g_report_mutex;

struct Syscall {
    std::uint32_t number, pc;
    int thread;
    std::uint64_t frame;
};
constexpr unsigned kRing = 64;
Syscall g_syscalls[kRing];
std::atomic<std::uint64_t> g_syscall_count{0};
std::uint32_t g_loops[256];
std::atomic<std::uint64_t> g_loop_count{0};

std::string stamp() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y%m%d-%H%M%S", &tm);
    return buf;
}

}

void set_log_dir(const std::string &dir) {
    g_dir = dir;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
}

const std::string &log_dir() { return g_dir; }

void note_syscall(std::uint32_t number, std::uint32_t pc, int thread) {
    const std::uint64_t k = g_syscall_count.fetch_add(1, std::memory_order_relaxed);
    g_syscalls[k % kRing] = {number, pc, thread, frame_count()};
}

void note_loop(std::uint32_t pc) {
    const std::uint64_t k = g_loop_count.fetch_add(1, std::memory_order_relaxed);
    g_loops[k % 256] = pc;
}

std::uint64_t syscall_count() { return g_syscall_count.load(std::memory_order_relaxed); }

void write_state(std::FILE *f) {
    const Cpu &c = g_cpu;
    std::fprintf(f, "frame %llu, guest cycles %llu\n", static_cast<unsigned long long>(frame_count()), static_cast<unsigned long long>(now()));
    std::fprintf(f, "EE pc %08X  ra %08X  sp %08X  gp %08X\n", c.pc, c.r[31].w[0], c.r[29].w[0], c.r[28].w[0]);
    static const char *const kNames[32] = {"zr", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
                                          "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra"};
    for (int i = 0; i < 32; i += 4)
        std::fprintf(f, "  %s %08X  %s %08X  %s %08X  %s %08X\n", kNames[i], c.r[i].w[0], kNames[i + 1], c.r[i + 1].w[0], kNames[i + 2], c.r[i + 2].w[0],
                     kNames[i + 3], c.r[i + 3].w[0]);
    const auto &s = settings::get();
    std::fprintf(f, "settings: scale %ux, unit limit %u, view distance %.2fx\n", s.scale, s.unit_limit, static_cast<double>(s.view_distance));

    const std::uint64_t loops = g_loop_count.load();
    std::map<std::uint32_t, unsigned> hits;
    for (unsigned k = 0; k < 256 && k < loops; ++k) ++hits[g_loops[k]];
    std::fprintf(f, "loop branches, last %llu (address x count):", static_cast<unsigned long long>(std::min<std::uint64_t>(loops, 256)));
    for (const auto &[pc, n] : hits) std::fprintf(f, " %08X x%u", pc, n);
    std::fprintf(f, "\n");

    const std::uint64_t calls = g_syscall_count.load();
    std::fprintf(f, "last system calls (of %llu), oldest first:\n", static_cast<unsigned long long>(calls));
    for (std::uint64_t k = calls > kRing ? calls - kRing : 0; k < calls; ++k) {
        const Syscall &e = g_syscalls[k % kRing];
        std::fprintf(f, "  frame %llu  syscall 0x%02X from %08X thread %d\n", static_cast<unsigned long long>(e.frame), e.number, e.pc, e.thread);
    }
}

std::string report(const char *kind, const std::string &reason, const std::string &extra) {
    std::lock_guard<std::mutex> lock(g_report_mutex);
    std::string path;
    std::FILE *f = nullptr;
    if (!g_dir.empty()) {
        path = (std::filesystem::path(g_dir) / (std::string(kind) + "-" + stamp() + ".txt")).string();
        f = std::fopen(path.c_str(), "w");
    }
    for (std::FILE *out : {f, stderr}) {
        if (!out) continue;
        std::fprintf(out, "==== DW3 XL recomp %s report ====\nreason: %s\n", kind, reason.c_str());
        if (!extra.empty()) std::fprintf(out, "%s\n", extra.c_str());
        write_state(out);
        std::fprintf(out, "==== end of %s report ====\n", kind);
        std::fflush(out);
    }
    if (f) std::fclose(f);
    if (!path.empty()) std::fprintf(stderr, "[diagnostics] wrote %s\n", path.c_str());
    return path;
}

}
