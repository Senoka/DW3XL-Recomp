#pragma once

#include "setup.hpp"

#include <string>
#include <vector>

// The window: add the discs, change a few options, play.
namespace window {

struct Start {
    std::vector<std::filesystem::path> dropped;  // disc images dropped on the program
    std::vector<std::wstring> more;              // further arguments for the game
    std::string problem;                         // shown first: why the game could not be played
};

int run(const setup::Places &places, const Start &start);

// Draws one page into a PNG file without opening a window (for the read-me, and to check the look).
int picture(const setup::Places &places, const std::wstring &page, const std::filesystem::path &file, float scale);

}
