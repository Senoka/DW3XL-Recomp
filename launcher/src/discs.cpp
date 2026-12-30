#include "discs.hpp"

#include "ps2/image.hpp"

#include <windows.h>
#include <bcrypt.h>
#include <shlobj.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <cwctype>
#include <map>
#include <set>

namespace discs {

namespace {

constexpr std::uint32_t kSector = 2048;
constexpr std::uint64_t kDw3Data = 293441536;  // LINKDATA.BNS of the disc Xtreme Legends reads: it uses a table of its own for it

const char *const kXl = "Dynasty Warriors 3: Xtreme Legends (USA, SLUS-20617)";
const char *const kDw3 = "Dynasty Warriors 3 (USA, SLUS-20277)";

struct Entry {
    std::uint32_t sector, size;
};

std::uint32_t u32(const std::uint8_t *p) {
    std::uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

std::string upper(std::string s) {
    for (char &c : s)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 32);
    return s;
}

std::wstring lower(std::wstring s) {
    for (wchar_t &c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

// What is in a folder of the disc: its files, or the folders in it.
std::map<std::string, Entry> listed(ps2::Image &image, const Entry &where, bool folders) {
    std::map<std::string, Entry> files;
    const std::uint32_t at = where.sector, size = where.size;
    if (!size || size > (4u << 20)) return files;
    std::vector<std::uint8_t> folder(size);
    if (image.read(static_cast<std::uint64_t>(at) * kSector, folder.data(), size) < size) return files;
    for (std::size_t i = 0; i < size;) {
        const std::size_t length = folder[i];
        if (!length) {
            i = (i / kSector + 1) * kSector;
            continue;
        }
        if (length < 34 || i + length > size) break;
        const std::size_t name_length = folder[i + 32];
        if (((folder[i + 25] & 2) != 0) == folders && name_length > 1 && 33 + name_length <= length) {
            std::string name(reinterpret_cast<const char *>(&folder[i + 33]), name_length);
            files[upper(name.substr(0, name.find(';')))] = {u32(&folder[i + 2]), u32(&folder[i + 10])};
        }
        i += length;
    }
    return files;
}

// The disc's first folder. Nothing in it when it is no disc image.
Entry root_of(ps2::Image &image) {
    std::uint8_t volume[kSector];
    if (image.read(16ull * kSector, volume, kSector) < kSector || std::memcmp(volume, "\x01" "CD001", 6) != 0) return {0, 0};
    return {u32(volume + 158), u32(volume + 166)};
}

std::vector<std::uint8_t> file_bytes(ps2::Image &image, const Entry &entry) {
    std::vector<std::uint8_t> data(entry.size);
    data.resize(image.read(static_cast<std::uint64_t>(entry.sector) * kSector, data.data(), data.size()));
    return data;
}

// MODULES\*.IRX and those in the folders under it: name (KOEISND, KOEISND_2, ...) -> file.
std::map<std::string, std::vector<std::uint8_t>> modules_of(ps2::Image &image, const Entry &root) {
    std::map<std::string, std::vector<std::uint8_t>> modules;
    const auto top = listed(image, root, true);
    const auto it = top.find("MODULES");
    if (it == top.end()) return modules;
    std::vector<Entry> folders{it->second};
    for (const auto &[name, entry] : listed(image, it->second, true)) folders.push_back(entry);
    for (const Entry &folder : folders)
        for (const auto &[name, entry] : listed(image, folder, false)) {
            if (name.size() < 5 || name.substr(name.size() - 4) != ".IRX" || entry.size > (1u << 20)) continue;
            std::string id;
            for (const char c : name.substr(0, name.size() - 4)) id += (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ? c : '_';
            std::string own = id;
            for (int n = 2; modules.count(own); ++n) own = id + "_" + std::to_string(n);
            modules[own] = file_bytes(image, entry);
        }
    return modules;
}

// The disc's serial, "SLES-51234", from the program its SYSTEM.CNF starts.
std::string serial(ps2::Image &image, const std::map<std::string, Entry> &files) {
    const auto it = files.find("SYSTEM.CNF");
    if (it == files.end() || it->second.size > 4096) return "";
    const auto data = file_bytes(image, it->second);
    const std::string text = upper(std::string(data.begin(), data.end()));
    const auto boot = text.find("CDROM0:");
    if (boot == std::string::npos) return "";
    std::string name = text.substr(boot + 7, text.find_first_of("; \r\n", boot) - boot - 7);
    name.erase(std::remove_if(name.begin(), name.end(), [](char c) { return c == '\\' || c == '.' || c == '/'; }), name.end());
    std::replace(name.begin(), name.end(), '_', '-');
    return name.size() > 5 && name.size() < 14 ? name : "";
}

}

std::map<std::string, Place> files(ps2::Image &image) {
    std::map<std::string, Place> all;
    for (const auto &[name, entry] : listed(image, root_of(image), false)) all[name] = {static_cast<std::uint64_t>(entry.sector) * kSector, entry.size};
    return all;
}

std::string sha256(const std::vector<std::uint8_t> &data) {
    std::uint8_t digest[32] = {};
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return "";
    BCRYPT_HASH_HANDLE hash = nullptr;
    const bool good = BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) == 0
        && BCryptHashData(hash, const_cast<PUCHAR>(data.data()), static_cast<ULONG>(data.size()), 0) == 0 && BCryptFinishHash(hash, digest, 32, 0) == 0;
    if (hash) BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (!good) return "";
    std::string text;
    for (const std::uint8_t b : digest) {
        text += "0123456789ABCDEF"[b >> 4];
        text += "0123456789ABCDEF"[b & 15];
    }
    return text;
}

Disc read(const fs::path &path, const std::string &wanted) {
    Disc disc;
    std::error_code error;
    if (!fs::exists(path, error)) {
        disc.problem = "The file is not there any more.";
        return disc;
    }
    const std::wstring extension = lower(path.extension().wstring());
    for (const wchar_t *packed : {L".zip", L".7z", L".rar"})
        if (extension == packed) {
            disc.problem = "That is a packed file. Unpack it first, then choose the .iso or .chd that was inside.";
            return disc;
        }
    if (extension == L".cso" || extension == L".zso" || extension == L".gz") {
        disc.problem = "That kind of compressed image is not supported. An .iso or a .chd works.";
        return disc;
    }
    auto image = ps2::Image::open(path, disc.problem);
    if (!image) return disc;
    const Entry root = root_of(*image);
    const auto files = listed(*image, root, false);
    if (files.empty()) {
        disc.problem = "This file is not a PlayStation 2 disc image.";
        return disc;
    }
    const auto xl = files.find("SLUS_206.17"), dw3 = files.find("SLUS_202.77"), data = files.find("LINKDATA.BNS");
    const bool has_dw3 = dw3 != files.end() && data != files.end();
    if (xl == files.end() && !has_dw3) {
        const std::string id = serial(*image, files);
        disc.problem = id.empty() ? "This is a different disc." : "This is a different disc (" + id + ").";
        disc.problem += std::string(" The game needs ") + kXl + ".";
        return disc;
    }
    if (xl == files.end()) {
        if (data->second.size != kDw3Data) {
            disc.problem = std::string("This is another release of Dynasty Warriors 3. Only the USA one works: ") + kDw3 + ".";
            return disc;
        }
        disc.kind = Kind::Dw3;
        return disc;
    }
    if (xl->second.size > (32u << 20)) {
        disc.problem = "This disc image is damaged.";
        return disc;
    }
    disc.program = file_bytes(*image, xl->second);
    if (disc.program.size() != xl->second.size) {
        disc.problem = "This disc image is damaged or not complete.";
        disc.program.clear();
        return disc;
    }
    if (sha256(disc.program) != wanted) {
        disc.problem = "The game on this disc image was changed, or it is another release. An unchanged image of the USA disc (SLUS-20617) works.";
        disc.program.clear();
        return disc;
    }
    if (const auto more = files.find("LINKOVL.BNS"); more != files.end() && more->second.size < (32u << 20)) disc.overlays = file_bytes(*image, more->second);
    if (sha256(disc.overlays) != "D675AE0B1673830F2C57C239E1154524A9A42FD8FDF2D5458D43600F5CE62343") {
        disc.problem = "The game on this disc image was changed, or the image is damaged. An unchanged image of the USA disc (SLUS-20617) works.";
        disc.program.clear();
        disc.overlays.clear();
        return disc;
    }
    disc.modules = modules_of(*image, root);
    disc.kind = has_dw3 && data->second.size == kDw3Data ? Kind::Both : Kind::Xl;
    return disc;
}

void search(const fs::path &beside, const std::atomic<bool> &stop, const std::function<void(const fs::path &)> &found) {
    using clock = std::chrono::steady_clock;
    const auto until = clock::now() + std::chrono::seconds(20);
    std::set<std::wstring> been, told;
    std::vector<fs::path> others;

    const auto walk = [&](const fs::path &start, int depth) {
        std::vector<std::pair<fs::path, int>> next{{start, 0}};
        for (std::size_t i = 0; i < next.size(); ++i) {
            const auto [folder, level] = next[i];
            if (stop || clock::now() > until) return;
            if (!been.insert(lower(folder.wstring())).second && level) continue;
            WIN32_FIND_DATAW entry;
            const HANDLE list = FindFirstFileExW((folder / L"*").c_str(), FindExInfoBasic, &entry, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
            if (list == INVALID_HANDLE_VALUE) continue;
            do {
                const std::wstring name = entry.cFileName, low = lower(name);
                // (no links, nothing hidden or the system's, no cloud files that would have to be downloaded first)
                if (name == L"." || name == L".." || entry.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS)) continue;
                if (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    static const std::set<std::wstring> skip{L"windows", L"program files", L"program files (x86)", L"programdata", L"users", L"appdata", L"node_modules", L"perflogs", L"recovery", L"msocache", L"steamapps", L"xboxgames", L"windowsapps"};
                    if (level < depth && low[0] != L'$' && low[0] != L'.' && !skip.count(low)) next.emplace_back(folder / name, level + 1);
                    continue;
                }
                const bool image = low.size() > 4 && (low.ends_with(L".iso") || low.ends_with(L".chd"));
                const std::uint64_t size = (static_cast<std::uint64_t>(entry.nFileSizeHigh) << 32) | entry.nFileSizeLow;
                if (!image || size < 300ull << 20 || !told.insert(lower((folder / name).wstring())).second) continue;
                if (low.find(L"dynasty") != low.npos || low.find(L"warriors") != low.npos || low.find(L"dw3") != low.npos || low.find(L"slus") != low.npos) found(folder / name);
                else others.push_back(folder / name);
            } while (!stop && FindNextFileW(list, &entry));
            FindClose(list);
        }
    };

    walk(beside, 1);
    if (beside.has_parent_path() && beside.parent_path() != beside.root_path()) walk(beside.parent_path(), 1);
    for (const KNOWNFOLDERID &id : {FOLDERID_Downloads, FOLDERID_Desktop, FOLDERID_Documents, FOLDERID_Games}) {
        PWSTR text = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, nullptr, &text)) && text) walk(text, 3);
        CoTaskMemFree(text);
    }
    wchar_t drives[256] = {};
    GetLogicalDriveStringsW(255, drives);
    for (const wchar_t *drive = drives; *drive; drive += std::wcslen(drive) + 1)
        if (const UINT type = GetDriveTypeW(drive); type == DRIVE_FIXED || type == DRIVE_REMOVABLE) walk(drive, 3);
    for (const fs::path &path : others) {
        if (stop || clock::now() > until) return;
        found(path);
    }
}

}
