#pragma once

#include "discs.hpp"

#include <functional>
#include <map>
#include <string>
#include <vector>

// The package: where its files are, what is made from the player's disc, the settings file, and
// starting the game.
namespace setup {

namespace fs = std::filesystem;

struct Places {
    fs::path root;       // the folder this program is in
    fs::path game;       // root\game: the compiled game and its libraries
    fs::path programs;   // the game, made on this PC: its own program, patched, and what was compiled from it
    fs::path settings;   // settings.ini
    fs::path saves, logs;
    fs::path choices;    // setup.txt: where the discs are, full screen or not
    bool launcher = false;  // started by RecompLauncher (or another launcher that speaks its language)
};

// Everything the game writes goes into `data` when there is one (--data, or RECOMPLAUNCHER_DATA),
// otherwise into the package's own folder.
Places find_places(const fs::path &data);

// What the player chose: the disc images and the window.
struct Choices {
    fs::path game, original;
    bool fullscreen = false;
};
Choices load_choices(const Places &places);
bool save_choices(const Places &places, const Choices &choices);

// '' when the package is complete, otherwise what is wrong with it.
std::string package_problem(const Places &places);
// The SHA-256 the program on the disc must have.
std::string wanted_program(const Places &places);
// Are the patched programs there, and made by this version of the package?
bool ready(const Places &places);
// Makes the game from what is on the disc (minutes the first time, moments when most of it is there
// already), and the settings file and folders when they are missing. '' or what went wrong.
std::string prepare(const Places &places, const discs::Disc &disc, const std::function<void(double, const std::string &)> &progress);
// Settings file and folders only.
std::string prepare_folders(const Places &places);

// settings.ini, line by line: comments and unknown lines stay as they are.
using Values = std::map<std::string, std::string>;
Values load_values(const fs::path &file);
bool save_values(const fs::path &file, const Values &changed);

// What the game loads as it starts, kept beside it (wgpu_native.dll needs libunwind.dll).
inline constexpr const wchar_t *kLibraries[] = {L"SDL2.dll", L"wgpu_native.dll", L"libunwind.dll"};

// What to tell when the game ended with this code.
std::string stopped(unsigned long code);

// Starts the game and waits for it to end. `started` is called once it runs. Returns its exit code;
// `problem` is set when it could not be started at all.
struct Run {
    std::vector<std::wstring> more;  // further arguments for the game program
    std::function<void()> started;
};
unsigned long play(const Places &places, const Choices &choices, const Run &run, std::string &problem);

std::wstring wide(const std::string &utf8);
std::string narrow(const std::wstring &text);

}
