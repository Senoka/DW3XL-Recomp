#pragma once

#include <filesystem>
#include <functional>
#include <string>

// The one-file download: this program with the package's zip behind it (packaging/make_single.py).
// It unpacks itself into a folder of the player's own; no administrator rights, nothing downloaded.
namespace install {

bool has_package();
// <the player's programs folder>\Dynasty Warriors 3 Xtreme Legends
std::filesystem::path usual_folder();
// Unpacks into the folder, over an older version if there is one (saves and settings stay).
// Returns '' or what went wrong.
std::string unpack(const std::filesystem::path &folder, const std::function<void(double)> &progress);

}
