#include "install.hpp"

#include "chd/inflate.hpp"

#include <windows.h>
#include <shlobj.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace install {

namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;

struct Entry {
    std::wstring name;
    std::uint64_t at;
    std::uint32_t packed, size, crc;
    bool plain;
};

std::uint32_t u16(const std::uint8_t *p) { return static_cast<std::uint32_t>(p[0]) | static_cast<std::uint32_t>(p[1]) << 8; }
std::uint32_t u32(const std::uint8_t *p) { return u16(p) | u16(p + 2) << 16; }

std::uint32_t crc32(const Bytes &data) {
    static const auto table = [] {
        std::vector<std::uint32_t> t(256);
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    std::uint32_t crc = ~0u;
    for (const std::uint8_t b : data) crc = table[(crc ^ b) & 255] ^ (crc >> 8);
    return ~crc;
}

struct Package {
    std::FILE *f = nullptr;
    std::vector<Entry> entries;
    std::uint64_t total = 0;
    ~Package() {
        if (f) std::fclose(f);
    }
    bool read(std::uint64_t at, void *to, std::size_t n) { return _fseeki64(f, static_cast<long long>(at), SEEK_SET) == 0 && std::fread(to, 1, n, f) == n; }

    bool open() {
        std::vector<wchar_t> self(32768);
        GetModuleFileNameW(nullptr, self.data(), 32768);
        f = _wfopen(self.data(), L"rb");
        if (!f) return false;
        _fseeki64(f, 0, SEEK_END);
        const std::uint64_t size = static_cast<std::uint64_t>(_ftelli64(f));
        std::uint8_t end[22];  // the zip ends the file, without a comment
        if (size < 22 || !read(size - 22, end, 22) || std::memcmp(end, "PK\5\6", 4) != 0) return false;
        const std::uint64_t list_size = u32(end + 12), list_offset = u32(end + 16);
        if (list_size + list_offset + 22 > size) return false;
        const std::uint64_t list_at = size - 22 - list_size, base = list_at - list_offset;
        Bytes list(static_cast<std::size_t>(list_size));
        if (!read(list_at, list.data(), list.size())) return false;
        std::size_t p = 0;
        for (std::uint32_t i = 0; i < u16(end + 10); ++i) {
            if (p + 46 > list.size() || std::memcmp(&list[p], "PK\1\2", 4) != 0) return false;
            const std::uint8_t *e = &list[p];
            const std::size_t length = u16(e + 28);
            if (p + 46 + length > list.size()) return false;
            const fs::path name(std::u8string(reinterpret_cast<const char8_t *>(e + 46), length));
            for (const auto &part : name)
                if (part == L"..") return false;
            if (name.has_root_path()) return false;
            entries.push_back({fs::path(name).make_preferred().wstring(), base + u32(e + 42), u32(e + 20), u32(e + 24), u32(e + 16), u16(e + 10) == 0});
            total += u32(e + 24);
            p += 46 + length + u16(e + 30) + u16(e + 32);
        }
        return !entries.empty();
    }

    bool take(const Entry &e, Bytes &out) {
        std::uint8_t head[30];
        if (!read(e.at, head, 30) || std::memcmp(head, "PK\3\4", 4) != 0) return false;
        Bytes in(e.packed);
        if (!read(e.at + 30 + u16(head + 26) + u16(head + 28), in.data(), in.size())) return false;
        out.resize(e.size);
        if (e.plain) {
            if (e.packed != e.size) return false;
            out = in;
        } else {
            std::size_t made = 0;
            const char *why = nullptr;
            if (!ps2::inflate_raw(in.data(), in.size(), out.data(), out.size(), &made, &why) || made != e.size) return false;
        }
        return crc32(out) == e.crc;
    }
};

}

bool has_package() {
    Package p;
    return p.open();
}

fs::path usual_folder() {
    PWSTR text = nullptr;
    fs::path base;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_UserProgramFiles, KF_FLAG_CREATE, nullptr, &text)) && text) base = text;
    CoTaskMemFree(text);
    return base / L"Dynasty Warriors 3 Xtreme Legends";
}

std::string unpack(const fs::path &folder, const std::function<void(double)> &progress) {
    const std::string damaged = "This download is damaged or not complete. Download it again.";
    const std::string unwritable = "The game could not be written to that folder. Choose another one.";
    Package p;
    if (!p.open()) return damaged;
    std::error_code error;
    fs::create_directories(folder, error);
    ULARGE_INTEGER room{};
    if (GetDiskFreeSpaceExW(folder.c_str(), &room, nullptr, nullptr) && room.QuadPart < p.total + (1ull << 30)) return "There is not enough room on that drive. The game needs about 1.5 GB while it is set up.";

    // Everything is written beside the old files first: a stop half way leaves an old version whole.
    const auto fresh = [&](const Entry &e) { return folder / (e.name + L".new"); };
    std::string problem;
    std::uint64_t done = 0;
    Bytes data;
    for (const Entry &e : p.entries) {
        if (!p.take(e, data)) {
            problem = damaged;
            break;
        }
        fs::create_directories(fresh(e).parent_path(), error);
        std::FILE *f = _wfopen(fresh(e).c_str(), L"wb");
        const bool written = f && std::fwrite(data.data(), 1, data.size(), f) == data.size();
        const bool closed = f && std::fclose(f) == 0;
        if (!written || !closed) {
            problem = unwritable;
            break;
        }
        done += e.size;
        progress(0.95 * static_cast<double>(done) / static_cast<double>(p.total));
    }
    // A file that is in use shows before anything is replaced.
    if (problem.empty())
        for (const Entry &e : p.entries) {
            const HANDLE h = CreateFileW((folder / e.name).c_str(), GENERIC_WRITE | DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
            else if (const DWORD why = GetLastError(); why != ERROR_FILE_NOT_FOUND && why != ERROR_PATH_NOT_FOUND) problem = "The game is still open, or its files are in use. Close it, then try again.";
        }
    if (problem.empty())
        for (const Entry &e : p.entries)
            if (!MoveFileExW(fresh(e).c_str(), (folder / e.name).c_str(), MOVEFILE_REPLACE_EXISTING)) problem = unwritable;
    if (!problem.empty())
        for (const Entry &e : p.entries) fs::remove(fresh(e), error);
    else progress(1);
    return problem;
}

}
