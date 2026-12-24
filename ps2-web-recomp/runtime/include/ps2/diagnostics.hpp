#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

// Crash and freeze logging. Reports go to <log dir>/<kind>-<date>-<time>.txt and to stderr.
//  - halts: the runtime writes a "halt" report when the guest stops for any reason other than
//    a normal exit (missing translated code, bad entry, deadlock, ...)
//  - crashes: the host installs an unhandled-exception handler that writes a "crash" report
//  - freezes: the host's watchdog writes a "freeze" report when frames stop advancing
// Every report holds the guest state: frame, EE pc/ra/sp and registers, the last system calls
// and the most recent loop branches (where a busy-wait sits).
namespace ps2::diagnostics {

void set_log_dir(const std::string &dir);
const std::string &log_dir();
// Note a system call (kept in a small ring for reports).
void note_syscall(std::uint32_t number, std::uint32_t pc, int thread);
// Note a loop branch the translated code preempted at (ring, for reports).
void note_loop(std::uint32_t pc);
// Writes a full report; returns the file it wrote (empty when no log dir is set).
std::string report(const char *kind, const std::string &reason, const std::string &extra = {});
// Writes the guest state section of a report.
void write_state(std::FILE *f);
// Counters for the heartbeat.
std::uint64_t syscall_count();

}
