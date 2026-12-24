#include "ps2/disc.hpp"
#include "ps2/image.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>

namespace ps2::disc {

namespace {

std::unique_ptr<Image> g_first;
Reader g_reader;
Probe g_probe;
std::uint64_t g_size = 0;
std::uint32_t g_layer1 = 0;
std::map<std::string, Entry> g_index;

// A second image (add()): its files that the first image does not have join the index at sectors
// past the first image's end, so the game sees one disc that holds both, as a merged image would.
std::unique_ptr<Image> g_second;
std::uint32_t g_second_base = 0;  // the sector the second image starts at (0: none)
std::uint64_t g_second_size = 0;

// Opens an image file (.iso or .chd); the reason is in the log when it cannot be used.
std::unique_ptr<Image> open_image(const std::string &path) {
    std::string problem;
    auto image = Image::open(path, problem);
    if (!image) std::fprintf(stderr, "[disc] %s\n", problem.c_str());
    return image;
}

std::uint32_t u32(const std::uint8_t *p) {
    std::uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

std::string upper(std::string s) {
    for (char &c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

// keep: a path already in the index keeps its entry (the second image's copy of a file both have).
void walk(std::uint32_t base, std::uint32_t lba, std::uint32_t size, const std::string &prefix, int depth, bool keep) {
    if (depth > 16) return;
    std::vector<std::uint8_t> data((size + kSector - 1) / kSector * kSector);
    if (!read(base + lba, static_cast<std::uint32_t>(data.size() / kSector), data.data())) return;
    std::size_t off = 0;
    while (off < size) {
        const std::uint8_t length = data[off];
        if (!length) {
            off = (off / kSector + 1) * kSector;
            continue;
        }
        const std::uint8_t *rec = &data[off];
        off += length;
        const std::uint8_t name_len = rec[32];
        std::string name(reinterpret_cast<const char *>(rec + 33), name_len);
        if (name_len == 1 && (name[0] == 0 || name[0] == 1)) continue;
        const auto semi = name.find(';');
        if (semi != std::string::npos) name = name.substr(0, semi);
        const std::string path = prefix + upper(name);
        const bool dir = rec[25] & 2;
        const Entry entry{base + u32(rec + 2), u32(rec + 10), dir};
        if (!keep || !g_index.count(path)) g_index[path] = entry;
        if (dir) walk(base, u32(rec + 2), u32(rec + 10), path + "/", depth + 1, keep);
    }
}

void index_layer(std::uint32_t pvd_sector, std::uint32_t base, bool keep) {
    std::uint8_t pvd[kSector];
    if (!read(pvd_sector, 1, pvd) || std::memcmp(pvd, "\x01" "CD001", 6) != 0) return;
    walk(base, u32(pvd + 158), u32(pvd + 166), "", 0, keep);
}

// Indexes the image that starts at sector `start`, `sectors` long: layer 0, and layer 1 when the
// image is a dual-layer one (its second volume descriptor follows layer 0's volume). Returns layer
// 1's base (0: one layer).
std::uint32_t index_image(std::uint32_t start, std::uint64_t sectors, bool keep) {
    index_layer(start + 16, start, keep);
    std::uint8_t pvd[kSector];
    if (!read(start + 16, 1, pvd)) return 0;
    const std::uint32_t layer0 = u32(pvd + 80);
    for (std::uint32_t s = layer0; s < layer0 + 64 && s < sectors; ++s) {
        std::uint8_t probe[kSector];
        if (read(start + s, 1, probe) && std::memcmp(probe, "\x01" "CD001", 6) == 0) {
            index_layer(start + s, start + s - 16, keep);
            return s - 16;
        }
    }
    return 0;
}

}

bool open(const std::string &path) {
    g_first = open_image(path);
    if (!g_first) return false;
    return open(path, g_first->size(), [](std::uint64_t offset, void *out, std::size_t bytes) { return g_first->read(offset, out, bytes); });
}

bool open(const std::string &name, std::uint64_t size, Reader reader, Probe probe) {
    g_reader = std::move(reader);
    g_probe = std::move(probe);
    g_size = size;
    g_index.clear();
    g_layer1 = index_image(0, g_size / kSector, false);
    // PS2_DISC_HIDE=NAME,NAME...: the first image's files of those paths are not there (tests: a
    // merged image standing in for one disc of the two).
    if (const char *hide = std::getenv("PS2_DISC_HIDE"))
        for (const char *p = hide; *p;) {
            const char *end = std::strchr(p, ',');
            const std::string path = upper(std::string(p, end ? end - p : std::strlen(p)));
            if (g_index.erase(path)) std::fprintf(stderr, "[disc] %s hidden\n", path.c_str());
            p = end ? end + 1 : p + std::strlen(p);
        }
    std::fprintf(stderr, "[disc] %s: %zu files, %llu sectors, layer 1 at %u\n", name.c_str(), g_index.size(),
                 static_cast<unsigned long long>(g_size / kSector), g_layer1);
    return true;
}

bool add(const std::string &path) {
    if (!g_reader || g_second) return false;
    g_second = open_image(path);
    if (!g_second) return false;
    g_second_size = g_second->size();
    // Past the first image, on a round number so its sectors are easy to tell apart in a trace.
    g_second_base = static_cast<std::uint32_t>((g_size / kSector + 0xFFFFu) & ~0xFFFFull);
    const std::size_t before = g_index.size();
    index_image(g_second_base, g_second_size / kSector, true);
    std::fprintf(stderr, "[disc] %s: %zu more files, from sector %u\n", path.c_str(), g_index.size() - before, g_second_base);
    return true;
}

bool is_open() { return static_cast<bool>(g_reader); }

bool read(std::uint32_t sector, std::uint32_t count, void *out) {
    if (!g_reader) return false;
    auto *to = static_cast<std::uint8_t *>(out);
    // Sectors from the first image (and the unused stretch after it), then from the second.
    std::uint32_t first = count;
    if (g_second_base && static_cast<std::uint64_t>(sector) + count > g_second_base) first = sector >= g_second_base ? 0 : g_second_base - sector;
    bool got_any = !count;
    if (first) {
        const std::size_t want = static_cast<std::size_t>(first) * kSector;
        const std::size_t got = g_reader(static_cast<std::uint64_t>(sector) * kSector, to, want);
        if (got < want) std::memset(to + got, 0, want - got);
        got_any = got_any || got > 0;
    }
    if (first < count) {
        const std::size_t skip = static_cast<std::size_t>(first) * kSector, want = static_cast<std::size_t>(count - first) * kSector;
        const std::size_t got = g_second->read(static_cast<std::uint64_t>(sector + first - g_second_base) * kSector, to + skip, want);
        if (got < want) std::memset(to + skip + got, 0, want - got);
        got_any = got_any || got > 0;
    }
    return got_any;
}

bool ready(std::uint32_t sector, std::uint32_t count) {
    if (g_second_base && sector >= g_second_base) return true;
    return !g_probe || g_probe(static_cast<std::uint64_t>(sector) * kSector, static_cast<std::size_t>(count) * kSector);
}

std::optional<Entry> find(const std::string &raw) {
    std::string path = raw;
    const auto colon = path.find(':');
    if (colon != std::string::npos) path = path.substr(colon + 1);
    std::replace(path.begin(), path.end(), '\\', '/');
    const auto semi = path.find(';');
    if (semi != std::string::npos) path = path.substr(0, semi);
    while (!path.empty() && path.front() == '/') path.erase(path.begin());
    auto it = g_index.find(upper(path));
    if (it == g_index.end()) return std::nullopt;
    return it->second;
}

std::uint32_t layer1_start() { return g_layer1; }
std::uint64_t sector_count() { return g_second_base ? g_second_base + g_second_size / kSector : g_size / kSector; }

}
