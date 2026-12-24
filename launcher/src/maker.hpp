#pragma once

#include "setup.hpp"

#include <functional>
#include <map>
#include <string>
#include <vector>

// Makes the game on the player's PC: translates the program from their disc to C++, compiles it with
// the small compiler in game\make and links it to the engine. (packaging/make_engine.py collects
// game\make.)
namespace maker {

struct Version {
    std::filesystem::path program;  // the patched game program
    std::string exe;                // what to make from it
};

// `from`: the disc's SLUS_206.17 and LINKOVL.BNS. Leaves the finished programs and their libraries in
// places.programs. Parts compiled before are used again. Returns '' or what went wrong.
std::string make(const setup::Places &places, const std::vector<std::uint8_t> &slus, const std::vector<std::uint8_t> &overlays,
                 const std::map<std::string, std::vector<std::uint8_t>> &modules, const std::vector<Version> &versions,
                 const std::function<void(double, const std::string &)> &progress);

}
