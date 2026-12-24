#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

namespace ps2 {

// A disc image on this computer, read as the disc's 2048-byte sectors: a plain .iso, or a .chd
// (MAME's compressed format), which is unpacked piece by piece as the game asks for it. Which of
// the two it is comes from the file's contents, not from its name. Used by the runtime's disc
// (disc.cpp) and by the program that sets the game up (launcher/).
class Image {
public:
    virtual ~Image() = default;
    // nullptr when it cannot be used; `problem` then says why, in a sentence for the player.
    static std::unique_ptr<Image> open(const std::filesystem::path &path, std::string &problem);
    virtual std::uint64_t size() const = 0;  // in bytes
    // Bytes read (fewer at the end of the image, or where the file is damaged). From any thread.
    virtual std::size_t read(std::uint64_t offset, void *out, std::size_t bytes) = 0;
};

}
