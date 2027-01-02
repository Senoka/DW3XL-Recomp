#pragma once

#include <string>

// Crash/freeze logging: unhandled exceptions and std::terminate write a crash report; a watchdog
// thread writes a freeze report when no frame completes for 5 s, and logs a heartbeat each minute.
namespace watchdog {

void start(const std::string &log_dir);
// Asks the system to run this process as a game: full speed whether or not its window is in front,
// above-normal priority, fine timers, performance cores first. PS2_SCHED=0 leaves everything alone.
void asking(bool on);  // a question is on the screen: that no picture comes is no freeze
void prefer_performance();
void stop();

}
