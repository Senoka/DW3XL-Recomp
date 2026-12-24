#include "ps2/image.hpp"

#include "chd/codecs.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <unordered_map>
#include <vector>

// The CHD part follows recomp/chdunpack of ps2-native-recomp (MIT, Copyright (c) 2026 exoteric33),
// which unpacks a whole file; this one reads any part of it. The decoders in chd/ are that
// project's as they are.

namespace ps2 {

namespace {

namespace fs = std::filesystem;
constexpr std::size_t kSector = 2048, kCdRaw = 2352, kCdFrame = kCdRaw + 96, kCdPad = 4;

struct File {
    std::FILE *f = nullptr;
    ~File() {
        if (f) std::fclose(f);
    }
    bool open(const fs::path &path) {
#if defined(_WIN32)
        f = _wfopen(path.c_str(), L"rb");
#else
        f = std::fopen(path.c_str(), "rb");
#endif
        return f != nullptr;
    }
    std::uint64_t size() {
#if defined(_WIN32)
        _fseeki64(f, 0, SEEK_END);
        return static_cast<std::uint64_t>(_ftelli64(f));
#else
        fseeko(f, 0, SEEK_END);
        return static_cast<std::uint64_t>(ftello(f));
#endif
    }
    std::size_t read_at(std::uint64_t offset, void *out, std::size_t bytes) {
#if defined(_WIN32)
        if (_fseeki64(f, static_cast<long long>(offset), SEEK_SET) != 0) return 0;
#else
        if (fseeko(f, static_cast<off_t>(offset), SEEK_SET) != 0) return 0;
#endif
        return std::fread(out, 1, bytes, f);
    }
};

class Iso : public Image {
public:
    explicit Iso(std::FILE *f) {
        file_.f = f;
        size_ = file_.size();
    }
    std::uint64_t size() const override { return size_; }
    std::size_t read(std::uint64_t offset, void *out, std::size_t bytes) override {
        std::lock_guard<std::mutex> lock(mutex_);
        return file_.read_at(offset, out, bytes);
    }

private:
    File file_;
    std::uint64_t size_ = 0;
    std::mutex mutex_;
};

std::uint64_t be(const std::uint8_t *p, int n) {
    std::uint64_t v = 0;
    for (int i = 0; i < n; ++i) v = (v << 8) | p[i];
    return v;
}
bool all_zero(const std::uint8_t *p, std::size_t n) {
    return std::all_of(p, p + n, [](std::uint8_t b) { return b == 0; });
}
bool is(const std::uint8_t *tag, const char *name) { return std::memcmp(tag, name, 4) == 0; }

enum : std::uint8_t { kPlain = 4, kSame = 5, kParent = 6 };

class Chd : public Image {
public:
    explicit Chd(std::FILE *f) {
        file_.f = f;
        std::uint8_t head[124];
        if (file_.read_at(0, head, 124) < 124) throw ChdError("it is cut off");
        const std::uint64_t version = be(head + 12, 4);
        if (version != 5) throw ChdError("it is an old kind of .chd (version " + std::to_string(version) + "); make it again with a current chdman, or use the .iso");
        if (be(head + 8, 4) != 124) throw ChdError("its header is damaged");
        for (int i = 0; i < 4; ++i) std::memcpy(codecs_[i], head + 16 + 4 * i, 4);
        logical_ = be(head + 32, 8);
        map_offset_ = be(head + 40, 8);
        hunk_bytes_ = static_cast<std::uint32_t>(be(head + 56, 4));
        const std::uint32_t unit = static_cast<std::uint32_t>(be(head + 60, 4));
        if (!all_zero(head + 104, 20)) throw ChdError("it only holds the differences to another .chd");
        if (!hunk_bytes_ || !unit || hunk_bytes_ % unit || hunk_bytes_ > (64u << 20)) throw ChdError("its header is damaged");
        hunks_ = (logical_ + hunk_bytes_ - 1) / hunk_bytes_;
        if (hunks_ > (1u << 28)) throw ChdError("its header is damaged");
        for (const auto &codec : codecs_) {
            static const char *const known[] = {"zlib", "lzma", "huff", "flac", "zstd", "cdzl", "cdlz", "cdfl", "cdzs"};
            if (!all_zero(codec, 4) && std::none_of(std::begin(known), std::end(known), [&](const char *n) { return is(codec, n); }))
                throw ChdError("it is packed in a way that is not known here; use the .iso");
        }
        read_tracks(be(head + 48, 8));
        read_map(!all_zero(codecs_[0], 4));
        if (cd_) {
            if (unit != kCdFrame) throw ChdError("its layout is not known here; use the .iso");
            frames_ = hunk_bytes_ / kCdFrame;
            if (!track_frames_ || (track_start_ + track_frames_ - 1) / frames_ >= hunks_) throw ChdError("its track list is damaged");
        }
        // Pieces kept unpacked: about 4 MB.
        slots_.resize(std::clamp<std::size_t>((4u << 20) / out_bytes(), 8, 2048));
    }

    std::uint64_t size() const override { return cd_ ? track_frames_ * kSector : logical_; }

    std::size_t read(std::uint64_t offset, void *out, std::size_t bytes) override {
        std::lock_guard<std::mutex> lock(mutex_);
        auto *to = static_cast<std::uint8_t *>(out);
        std::size_t done = 0;
        try {
            while (done < bytes && offset + done < size()) {
                const std::uint64_t at = offset + done;
                std::uint64_t hunk;
                std::size_t from, length;
                if (!cd_) {
                    hunk = at / hunk_bytes_;
                    from = static_cast<std::size_t>(at % hunk_bytes_);
                    length = static_cast<std::size_t>(std::min<std::uint64_t>(hunk_bytes_ - from, logical_ - at));
                } else {
                    const std::uint64_t frame = track_start_ + at / kSector;
                    hunk = frame / frames_;
                    const std::size_t sector = static_cast<std::size_t>(at % kSector);
                    from = static_cast<std::size_t>(frame % frames_) * kSector + sector;
                    length = kSector - sector;
                }
                const std::uint8_t *data = unpacked(static_cast<std::size_t>(hunk));
                length = std::min(length, bytes - done);
                std::memcpy(to + done, data + from, length);
                done += length;
            }
        } catch (const std::exception &e) {
            if (!told_) std::fprintf(stderr, "[disc] the .chd is damaged at %llu: %s\n", static_cast<unsigned long long>(offset + done), e.what());
            told_ = true;
        }
        return done;
    }

private:
    struct Slot {
        std::size_t hunk = SIZE_MAX;
        std::uint64_t used = 0;
        std::vector<std::uint8_t> data;
    };

    File file_;
    std::uint8_t codecs_[4][4];
    std::uint64_t logical_ = 0, map_offset_ = 0, hunks_ = 0;
    std::uint32_t hunk_bytes_ = 0;
    // A CD layout (chdman createcd): the first data track, `frames_` raw sectors to a hunk.
    bool cd_ = false;
    std::size_t frames_ = 0;
    std::uint64_t track_start_ = 0, track_frames_ = 0;
    std::string track_kind_;
    std::vector<std::uint8_t> types_;
    std::vector<std::uint32_t> lengths_;
    std::vector<std::uint64_t> offsets_;
    std::vector<Slot> slots_;
    std::unordered_map<std::size_t, std::size_t> kept_;  // hunk -> slot
    std::uint64_t clock_ = 0;
    std::vector<std::uint8_t> packed_, raw_;
    std::mutex mutex_;
    bool told_ = false;

    // What a hunk gives: its bytes, or the 2048-byte sectors of a CD's frames.
    std::size_t out_bytes() const { return cd_ ? frames_ * kSector : hunk_bytes_; }

    void read_tracks(std::uint64_t offset) {
        std::uint64_t start = 0;
        for (int seen = 0; offset && seen < 1000; ++seen) {
            std::uint8_t h[16];
            if (file_.read_at(offset, h, 16) < 16) break;
            const std::size_t length = static_cast<std::size_t>(be(h + 5, 3));
            if (is(h, "CHT2") || is(h, "CHTR")) {
                std::string text(length, '\0');
                text.resize(file_.read_at(offset + 16, text.data(), length));
                std::map<std::string, std::string> fields;
                std::size_t i = 0;
                while (i < text.size()) {
                    std::size_t j = i;
                    while (j < text.size() && text[j] != ' ' && text[j] != '\0') ++j;
                    const std::string word = text.substr(i, j - i);
                    if (const auto colon = word.find(':'); colon != std::string::npos) fields[word.substr(0, colon)] = word.substr(colon + 1);
                    i = j + 1;
                }
                const std::uint64_t frames = std::strtoull(fields["FRAMES"].c_str(), nullptr, 10);
                if (!cd_ && fields["TYPE"] != "AUDIO") {
                    if (std::strtoull(fields["PREGAP"].c_str(), nullptr, 10) && fields["PGTYPE"].substr(0, 1) == "V") throw ChdError("its layout is not known here; use the .iso");
                    cd_ = true;
                    track_kind_ = fields["TYPE"];
                    track_start_ = start;
                    track_frames_ = frames;
                }
                start += (frames + kCdPad - 1) / kCdPad * kCdPad;
            } else if (is(h, "CHCD") || is(h, "CHGT") || is(h, "CHGD")) {
                throw ChdError("its layout is not known here; use the .iso");
            }
            offset = be(h + 8, 8);
        }
    }

    void read_map(bool compressed) {
        const std::size_t n = static_cast<std::size_t>(hunks_);
        types_.assign(n, 0);
        lengths_.assign(n, 0);
        offsets_.assign(n, 0);
        if (!compressed) {
            std::vector<std::uint8_t> raw(4 * n);
            if (file_.read_at(map_offset_, raw.data(), raw.size()) < raw.size()) throw ChdError("it is cut off");
            for (std::size_t i = 0; i < n; ++i) {
                types_[i] = kPlain;
                lengths_[i] = hunk_bytes_;
                offsets_[i] = be(raw.data() + 4 * i, 4) * hunk_bytes_;
            }
            return;
        }
        std::uint8_t head[16];
        if (file_.read_at(map_offset_, head, 16) < 16) throw ChdError("it is cut off");
        const std::size_t bytes = static_cast<std::size_t>(be(head, 4));
        const int length_bits = head[12], self_bits = head[13];
        if (length_bits > 32 || self_bits > 32) throw ChdError("its list of pieces is damaged");
        std::vector<std::uint8_t> blob(bytes);
        if (file_.read_at(map_offset_ + 16, blob.data(), bytes) < bytes) throw ChdError("it is cut off");
        BitsMsb bits(blob.data(), blob.size());
        HuffTree tree(16, 8);
        tree.import_rle(bits);
        std::uint8_t last = 0;
        std::size_t repeat = 0;
        for (std::size_t h = 0; h < n; ++h) {
            if (repeat) {
                types_[h] = last;
                --repeat;
                continue;
            }
            const int v = tree.decode(bits);
            if (v == 7) {
                types_[h] = last;
                repeat = 2 + static_cast<std::size_t>(tree.decode(bits));
            } else if (v == 8) {
                types_[h] = last;
                repeat = 2 + 16 + (static_cast<std::size_t>(tree.decode(bits)) << 4);
                repeat += static_cast<std::size_t>(tree.decode(bits));
            } else {
                types_[h] = last = static_cast<std::uint8_t>(v);
            }
        }
        std::uint64_t at = be(head + 4, 6), same = 0;
        for (std::size_t h = 0; h < n; ++h) {
            const std::uint8_t t = types_[h];
            if (t <= kPlain) {
                lengths_[h] = t == kPlain ? hunk_bytes_ : bits.read(length_bits);
                offsets_[h] = at;
                at += lengths_[h];
                bits.pos += 16;
            } else if (t == kSame) {
                offsets_[h] = same = bits.read(self_bits);
            } else if (t == 9 || t == 10) {
                if (t == 10) ++same;
                types_[h] = kSame;
                offsets_[h] = same;
            } else {
                throw ChdError("it only holds the differences to another .chd");
            }
        }
        if (bits.overflow()) throw ChdError("its list of pieces is damaged");
    }

    std::size_t decode(const std::uint8_t *tag, const std::uint8_t *in, std::size_t n, std::uint8_t *out, std::size_t size) {
        if (is(tag, "zlib")) return inflate_raw(in, n, out, size);
        if (is(tag, "lzma")) return lzma_raw(in, n, out, size);
        if (is(tag, "zstd")) return zstd_decode(in, n, out, size);
        if (is(tag, "huff")) {
            BitsMsb bits(in, n);
            HuffTree tree(256, 16);
            tree.import_huffman(bits);
            tree.decode_bytes(in, n, bits.pos, out, size);
            return size;
        }
        if (is(tag, "flac")) {
            if (!n || (in[0] != 'L' && in[0] != 'B')) throw ChdError("a sound piece is damaged");
            return flac_decode(in + 1, n - 1, size / 4, in[0] == 'B', out, size);
        }
        throw ChdError("a piece is packed in an unknown way");
    }

    // A CD hunk's frames, 2352 bytes each (the sub-channel data is left out), into raw_.
    void decode_cd(const std::uint8_t *tag, const std::uint8_t *in, std::size_t n) {
        const std::size_t size = frames_ * kCdRaw;
        raw_.resize(std::max<std::size_t>(hunk_bytes_, size));
        if (is(tag, "cdfl")) {
            flac_decode(in, n, size / 4, true, raw_.data(), size);
            return;
        }
        const bool cd_codec = is(tag, "cdzl") || is(tag, "cdlz") || is(tag, "cdzs");
        if (!cd_codec) {  // a plain codec over whole 2448-byte frames
            if (decode(tag, in, n, raw_.data(), hunk_bytes_) != hunk_bytes_) throw ChdError("a piece has the wrong size");
            for (std::size_t f = 1; f < frames_; ++f) std::memmove(raw_.data() + f * kCdRaw, raw_.data() + f * kCdFrame, kCdRaw);
            return;
        }
        const std::size_t flags = (frames_ + 7) / 8, word = hunk_bytes_ < 65536 ? 2 : 3;
        if (n < flags + word) throw ChdError("a piece is cut off");
        const std::size_t length = std::min<std::size_t>(static_cast<std::size_t>(be(in + flags, static_cast<int>(word))), n - flags - word);
        const char *name = is(tag, "cdzl") ? "zlib" : is(tag, "cdlz") ? "lzma" : "zstd";
        if (decode(reinterpret_cast<const std::uint8_t *>(name), in + flags + word, length, raw_.data(), size) != size) throw ChdError("a piece has the wrong size");
        static const std::uint8_t sync[12] = {0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0};
        for (std::size_t f = 0; f < frames_; ++f)
            if (in[f >> 3] & (1u << (f & 7))) std::memcpy(raw_.data() + f * kCdRaw, sync, 12);
    }

    // The 2048 bytes of each frame's sector, out of raw_.
    void sectors(std::uint8_t *out) const {
        for (std::size_t f = 0; f < frames_; ++f) {
            const std::uint8_t *raw = raw_.data() + f * kCdRaw;
            const std::uint8_t *data = track_kind_ == "MODE1" || track_kind_ == "MODE2_FORM1" ? raw
                : track_kind_ == "MODE2" || track_kind_ == "MODE2_FORM_MIX"                   ? raw + 8
                : raw[15] == 1                                                                ? raw + 16
                                                                                              : raw + 24;
            std::memcpy(out + f * kSector, data, kSector);
        }
    }

    const std::uint8_t *unpacked(std::size_t hunk) {
        for (int hops = 0; types_[hunk] == kSame; ++hops) {
            hunk = static_cast<std::size_t>(offsets_[hunk]);
            if (hunk >= hunks_ || hops > 64) throw ChdError("a repeated piece points nowhere");
        }
        if (const auto it = kept_.find(hunk); it != kept_.end()) {
            slots_[it->second].used = ++clock_;
            return slots_[it->second].data.data();
        }
        std::size_t slot = 0;
        for (std::size_t i = 1; i < slots_.size() && slots_[slot].used; ++i)
            if (slots_[i].used < slots_[slot].used) slot = i;
        Slot &s = slots_[slot];
        if (s.hunk != SIZE_MAX) kept_.erase(s.hunk);
        s.hunk = SIZE_MAX;
        s.used = 0;
        s.data.resize(out_bytes());
        const std::uint8_t type = types_[hunk];
        const std::size_t length = lengths_[hunk];
        if (type == kPlain && !offsets_[hunk]) {
            std::memset(s.data.data(), 0, s.data.size());
        } else {
            packed_.resize(length);
            if (file_.read_at(offsets_[hunk], packed_.data(), length) < length) throw ChdError("the file is cut off");
            if (!cd_) {
                if (type == kPlain) std::memcpy(s.data.data(), packed_.data(), length);
                else if (decode(codecs_[type], packed_.data(), length, s.data.data(), hunk_bytes_) != hunk_bytes_) throw ChdError("a piece has the wrong size");
            } else {
                if (type == kPlain) {
                    raw_.resize(hunk_bytes_);
                    for (std::size_t f = 0; f < frames_; ++f) std::memcpy(raw_.data() + f * kCdRaw, packed_.data() + f * kCdFrame, kCdRaw);
                } else {
                    decode_cd(codecs_[type], packed_.data(), length);
                }
                sectors(s.data.data());
            }
        }
        s.hunk = hunk;
        s.used = ++clock_;
        kept_[hunk] = slot;
        return s.data.data();
    }
};

}

std::unique_ptr<Image> Image::open(const fs::path &path, std::string &problem) {
    problem.clear();
    File file;
    if (!file.open(path)) {
        problem = "The file could not be opened.";
        return nullptr;
    }
    char magic[8] = {};
    file.read_at(0, magic, 8);
    std::FILE *f = file.f;
    file.f = nullptr;
    if (std::memcmp(magic, "MComprHD", 8) != 0) return std::make_unique<Iso>(f);
    try {
        return std::make_unique<Chd>(f);
    } catch (const ChdError &e) {
        problem = std::string("This .chd file cannot be read: ") + e.what() + ".";
    } catch (const std::exception &) {
        problem = "This .chd file cannot be read: it is damaged.";
    }
    return nullptr;
}

}
