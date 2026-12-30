#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The window's look: the game's own pictures and letters, read from the player's disc image each time
// the window opens. Nothing of them is in this program.
namespace art {

// Red, green, blue, how solid: 4 bytes a dot.
struct Picture {
    int w = 0, h = 0;
    std::vector<std::uint8_t> dots;
    Picture cut(int x, int y, int width, int height) const;
};

struct Letter {
    int x = 0, y = 0, w = 0, h = 0;  // on the font's big sheet
    float left = 0, top = 0;         // of the line, in the game's dots
    float wide = 0, high = 0, step = 0;
};
// Letters drawn four times as large, with smooth edges.
struct Font {
    int w = 0, h = 0;
    std::vector<std::uint8_t> solid;
    std::vector<std::pair<wchar_t, Letter>> letters;
    const Letter *find(wchar_t c) const;
};

struct Art {
    Picture title;        // the title screen
    Picture wall;         // behind OPTIONS
    Picture guard, sage;  // two officers
    Picture pad, discs;   // the controller of the SETUP page, the discs of LOAD ORIGINAL
    Picture plate, lit;   // a button, and the light over it
    Picture panel;        // the DATA BASE's window
    Picture choice;       // the frame round a choice, with its two arrows
    Picture back;         // an arrow to the left
    Picture bar;          // the volume's bar
    Picture emblem;       // the X of the title
    Font text, words;     // the game's letters; the DATA BASE's wide capitals
};

// Nothing when the image is not Xtreme Legends (USA) or cannot be read.
std::shared_ptr<const Art> load(const std::filesystem::path &image);

}
