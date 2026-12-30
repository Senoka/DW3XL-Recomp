#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace ps2 {
class Image;
}

// The player's disc images: what is in a file, and where on this PC they might be.
namespace discs {

namespace fs = std::filesystem;

enum class Kind {
    None,     // neither of the two; `problem` says why
    Xl,       // Dynasty Warriors 3: Xtreme Legends (USA, SLUS-20617, version 1.01)
    Dw3,      // Dynasty Warriors 3 (USA, SLUS-20277), for ORIGINAL
    Both,     // one image that holds both
};

struct Disc {
    Kind kind = Kind::None;
    std::string problem;                // a sentence for the player
    std::vector<std::uint8_t> program;  // Xtreme Legends' program, as it is on the disc
    std::vector<std::uint8_t> overlays;  // and LINKOVL.BNS, the parts of it that are loaded one at a time
    std::map<std::string, std::vector<std::uint8_t>> modules;  // the programs of its I/O processor (MODULES\*.IRX), by name
};

// Reads the image's list of files and, for Xtreme Legends, its program. `wanted`: the SHA-256 the
// program must have (from the package's patches).
Disc read(const fs::path &image, const std::string &wanted);

// The files in the disc's first folder: where they lie in the image, in bytes.
struct Place {
    std::uint64_t at;
    std::size_t size;
};
std::map<std::string, Place> files(ps2::Image &image);

std::string sha256(const std::vector<std::uint8_t> &data);

// Looks for disc images in the usual places: next to this program, in the player's own folders and
// in the upper folders of the PC's drives. Calls `found` for each .iso or .chd big enough to be one,
// likely names first. Stops when `stop` is set or after about 20 seconds.
void search(const fs::path &beside, const std::atomic<bool> &stop, const std::function<void(const fs::path &)> &found);

}
