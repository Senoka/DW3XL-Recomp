#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

// The button pictures the game shows (dw3_buttons.cpp).
namespace ps2::buttons {

// From the window: whether the first controller is an Xbox one, or calls its buttons as those do.
void pad_is_xbox(bool yes);
// Whether the buttons are to be shown, and named, as an Xbox controller's.
bool xbox();

// For the drawing thread. The game has loaded something: where to (BITBLTBUF).
void uploaded(std::uint64_t bitbltbuf);

struct Upload {
    std::uint64_t bitbltbuf, trxpos, trxreg;
    const std::uint8_t *data;
    std::size_t bytes;
};
// What has to be loaded before a texture (TEX0) is used; mostly nothing.
const std::vector<Upload> &due(std::uint64_t tex0);

}
