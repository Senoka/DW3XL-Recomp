// Part of gpu.cpp: the native way to draw. It is the usual one; PS2_NATIVE=0, soldier_drawing=1 or a card that cannot: the old way.
//
// The console's graphics chip is not imitated on the card. What the game asks for (ten scenes were looked through on 2027-01-02:
// two pictures, one depth buffer, textures with a palette, three ways of blending) is what a graphics card does by itself:
//   - each picture the game draws to is a texture of the card's, and stays there; so is the depth buffer
//   - each of the game's textures is made into an ordinary one the first time it is used, with its palette applied, and kept
//   - everything is triangles in one pass, in the game's order (native.wgsl)
// What the game sends to graphics memory goes to gs.cpp's 4 MB in the computer's own memory. They are only looked at to make a
// texture the card does not have yet.
//
// The effects, the upscalers and FRAME RATE above 60 (the same jobs, drawn again for other moments) work on those pictures directly.

// ---- The game's textures

struct NatClass {
    std::uint32_t width, height;
};
constexpr NatClass kNatClasses[] = {{64, 64}, {128, 128}, {256, 128}, {256, 256}, {256, 512}, {512, 512}, {1024, 256}, {1024, 1024}};  // (native.wgsl page_size)
constexpr std::uint32_t kNatPages = static_cast<std::uint32_t>(std::size(kNatClasses));
constexpr std::size_t kNatLayersMost = 256;  // what every graphics card has
constexpr std::uint32_t kNatRest = 8;  // a texture not used for so many jobs may make room for another

struct NatLayer {
    std::uint64_t name = 0, used = 0;
};
std::vector<NatLayer> g_nat_layers[kNatPages];
std::unordered_map<std::uint64_t, std::uint32_t> g_nat_names;  // what is in it: page | layer << 8
std::uint64_t g_nat_serial = 1;                                 // the job being built
std::uint64_t g_nat_writes = 1;                                 // goes up when the console's graphics memory changes
std::uint32_t g_nat_blocks[kMemorySize / 256] = {};             // g_nat_writes when it changed, for each 256 bytes
std::uint32_t g_nat_pages[kMemorySize / 8192] = {};             // the same for each page of 8 KB
std::vector<std::uint32_t> g_nat_tables;                        // gs.cpp swizzle_tables
std::uint64_t g_nat_made = 0, g_nat_strange = 0;

// PS2_NAT_TIME=1: where the drawing thread's time goes in here, every 600 jobs.
enum NatPart { kNatTexture, kNatMade, kNatUpload, kNatClut, kNatSetup, kNatAdd, kNatParts };
bool nat_timing() { static const bool on = std::getenv("PS2_NAT_TIME") != nullptr; return on; }
std::uint64_t g_nat_ticks[kNatParts] = {}, g_nat_calls[kNatParts] = {};
struct NatTime {
    NatPart part;
    std::uint64_t from = nat_timing() ? __rdtsc() : 0;
    explicit NatTime(NatPart p) : part(p) {}
    ~NatTime() { if (from) g_nat_ticks[part] += __rdtsc() - from, ++g_nat_calls[part]; }
};

std::uint64_t nat_mix(std::uint64_t h, std::uint64_t v) {
    h = (h ^ v) * 0x9FB21C651E98DF25ull;
    return h ^ (h >> 32);
}
// Every byte counts here (content_key() looks at samples only).
std::uint64_t nat_hash(const void *data, std::size_t bytes, std::uint64_t h) {
    const auto *p = static_cast<const std::uint8_t *>(data);
    if (bytes >= 64) {  // (four at a time: they do not wait for each other)
        std::uint64_t lane[4] = {h, h ^ 0x9E3779B97F4A7C15ull, h + 0xC2B2AE3D27D4EB4Full, ~h};
        for (; bytes >= 32; p += 32, bytes -= 32)
            for (int i = 0; i < 4; ++i) {
                std::uint64_t v;
                std::memcpy(&v, p + i * 8, 8);
                lane[i] = nat_mix(lane[i], v);
            }
        h = nat_mix(nat_mix(nat_mix(lane[0], lane[1]), lane[2]), lane[3]);
    }
    for (; bytes >= 8; p += 8, bytes -= 8) {
        std::uint64_t v;
        std::memcpy(&v, p, 8);
        h = nat_mix(h, v);
    }
    std::uint64_t v = 0;
    std::memcpy(&v, p, bytes);
    return nat_mix(h, v + bytes);
}

// Says once what the game asks for that this way does not know.
void nat_strange(const char *what, std::uint64_t which) {
    static std::unordered_map<std::uint64_t, bool> said;
    ++g_nat_strange;
    bool &once = said[nat_hash(what, std::strlen(what), which)];
    if (!once) std::fprintf(stderr, "[native] not known: %s %llX (frame %llu)\n", what, static_cast<unsigned long long>(which), static_cast<unsigned long long>(frame_count()));
    once = true;
}

// How a format lies in the console's memory: pages of pw x ph, and a table of the places in one.
struct NatFormat {
    std::uint32_t pw, ph, table, bits, shift;  // shift: of the value in its word (PSMT8H and the like)
    std::uint32_t bw, bh;                      // texels in one block of 256 bytes
};
NatFormat nat_format(std::uint32_t psm) {
    switch (psm) {
    case PSMZ32: return {64, 32, 2048, 32, 0, 8, 8};
    case PSMZ24: return {64, 32, 2048, 24, 0, 8, 8};
    case PSMCT24: return {64, 32, 0, 24, 0, 8, 8};
    case PSMCT16: return {64, 64, 4096, 16, 0, 16, 8};
    case PSMCT16S: return {64, 64, 8192, 16, 0, 16, 8};
    case PSMZ16: return {64, 64, 12288, 16, 0, 16, 8};
    case PSMZ16S: return {64, 64, 16384, 16, 0, 16, 8};
    case PSMT8: return {128, 64, 20480, 8, 0, 16, 16};
    case PSMT4: return {128, 128, 28672, 4, 0, 32, 16};
    case PSMT8H: return {64, 32, 0, 8, 24, 8, 8};
    case PSMT4HL: return {64, 32, 0, 4, 24, 8, 8};
    case PSMT4HH: return {64, 32, 0, 4, 28, 8, 8};
    default: return {64, 32, 0, 32, 0, 8, 8};
    }
}
inline std::uint32_t nat_place(const NatFormat &f, std::uint32_t bp, std::uint32_t per_row, std::uint32_t x, std::uint32_t y, std::uint32_t &n) {
    n = g_nat_tables[f.table + (y & (f.ph - 1)) * f.pw + (x & (f.pw - 1))];
    return bp * 256 + (x / f.pw + y / f.ph * per_row) * 8192;
}
inline std::uint32_t nat_rows(const NatFormat &f, std::uint32_t bw) { return std::max<std::uint32_t>(1, bw * 64 / f.pw); }

// A row of values as they lie in the console's memory.
void nat_read(const NatFormat &f, std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y, std::uint32_t count, std::uint32_t *out) {
    const std::uint8_t *const m = memory();
    const std::uint32_t per_row = nat_rows(f, bw);
    while (count) {
        const std::uint32_t in = x & (f.pw - 1), n = std::min(count, f.pw - in);
        const std::uint32_t page = bp * 256 + (x / f.pw + y / f.ph * per_row) * 8192;
        const std::uint32_t *at = g_nat_tables.data() + f.table + (y & (f.ph - 1)) * f.pw + in;
        if (f.shift || f.bits >= 24) {
            const std::uint32_t mask = f.bits == 32 ? 0xFFFFFFFFu : (1u << f.bits) - 1;
            for (std::uint32_t i = 0; i < n; ++i) {
                std::uint32_t v;
                std::memcpy(&v, m + ((page + at[i]) & (kMemorySize - 4)), 4);
                out[i] = (v >> f.shift) & mask;
            }
        } else if (f.bits == 16) {
            for (std::uint32_t i = 0; i < n; ++i) {
                std::uint16_t v;
                std::memcpy(&v, m + ((page + at[i]) & (kMemorySize - 2)), 2);
                out[i] = v;
            }
        } else if (f.bits == 8) {
            for (std::uint32_t i = 0; i < n; ++i) out[i] = m[(page + at[i]) & (kMemorySize - 1)];
        } else {
            for (std::uint32_t i = 0; i < n; ++i) out[i] = (m[(page + at[i] / 2) & (kMemorySize - 1)] >> ((at[i] & 1u) * 4)) & 15u;
        }
        x += n, out += n, count -= n;
    }
}

// ---- What the game sends, as it was sent
// A texture goes into the console's memory in an order of its own, and would only be put straight again to make the card's texture
// of it. So it is kept as it comes, and is put into that memory only if somebody reads it there in another way. Each block of 256
// bytes knows who has its contents: a parcel, or (0) the memory.
struct NatParcel {
    std::uint32_t bp = 0, bw = 0, psm = 0, x = 0, y = 0, w = 0, h = 0, blocks = 0;  // blocks: that are still its own
    std::vector<std::uint8_t> data;
    struct Part {
        std::uint32_t x, y, w, h;
        std::uint64_t hash;
    };
    std::vector<Part> parts;  // whose contents have been looked at
};
NatParcel g_nat_parcels[192];
std::uint8_t g_nat_holder[kMemorySize / 256] = {};
std::uint32_t g_nat_next_parcel = 0;

template <typename Each>
void nat_each_block(const NatFormat &f, std::uint32_t bp, std::uint32_t bw, std::uint32_t x0, std::uint32_t y0, std::uint32_t w, std::uint32_t h, Each &&each) {
    const std::uint32_t per_row = nat_rows(f, bw);
    for (std::uint32_t y = y0 & ~(f.bh - 1); y < y0 + h; y += f.bh)
        for (std::uint32_t x = x0 & ~(f.bw - 1); x < x0 + w; x += f.bw) {
            std::uint32_t n;
            const std::uint32_t base = nat_place(f, bp, per_row, x, y, n);
            each(((base + (f.bits == 4 && !f.shift ? n / 2 : n)) & (kMemorySize - 1)) / 256, x, y);
        }
}

// Parcel `i` into the console's memory, as far as nothing else has taken its place.
void nat_unpack(std::uint32_t i) {
    NatParcel &p = g_nat_parcels[i];
    const NatFormat f = nat_format(p.psm);
    const std::uint32_t per_row = nat_rows(f, p.bw), pitch = p.w * f.bits / 8;
    std::uint8_t *const m = memory();
    nat_each_block(f, p.bp, p.bw, p.x, p.y, p.w, p.h, [&](std::uint32_t b, std::uint32_t bx, std::uint32_t by) {
        if (g_nat_holder[b] != i + 1) return;
        g_nat_holder[b] = 0;
        for (std::uint32_t y = by; y < by + f.bh; ++y) {
            const std::uint8_t *from = p.data.data() + static_cast<std::size_t>(y - p.y) * pitch;
            const std::uint32_t *const row = g_nat_tables.data() + f.table + (y & (f.ph - 1)) * f.pw;
            for (std::uint32_t x = bx; x < bx + f.bw; ++x) {
                const std::uint32_t place = row[x & (f.pw - 1)], base = p.bp * 256 + (x / f.pw + y / f.ph * per_row) * 8192, k = x - p.x;
                if (f.bits == 8) m[(base + place) & (kMemorySize - 1)] = from[k];
                else if (f.bits == 32) std::memcpy(m + ((base + place) & (kMemorySize - 4)), from + k * 4, 4);
                else if (f.bits == 16) std::memcpy(m + ((base + place) & (kMemorySize - 2)), from + k * 2, 2);
                else {
                    std::uint8_t &to = m[(base + place / 2) & (kMemorySize - 1)];
                    const std::uint32_t v = (from[k / 2] >> ((k & 1u) * 4)) & 15u;
                    to = static_cast<std::uint8_t>(place & 1u ? (to & 0x0Fu) | v << 4 : (to & 0xF0u) | v);
                }
            }
        }
    });
    p.blocks = 0;
}
inline void nat_need(std::uint32_t block) {
    if (const std::uint32_t i = g_nat_holder[block]) nat_unpack(i - 1);
}
void nat_need_all() {
    for (std::uint32_t i = 0; i < std::size(g_nat_parcels); ++i)
        if (g_nat_parcels[i].blocks) nat_unpack(i);
}
// Block `b` has other contents now, and parcel `holder` - 1 has them (0: the memory).
inline void nat_taken(std::uint32_t b, std::uint32_t holder) {
    if (const std::uint32_t was = g_nat_holder[b]) --g_nat_parcels[was - 1].blocks;
    g_nat_holder[b] = static_cast<std::uint8_t>(holder);
}

// A whole image into a parcel. False: it is small, or lies across blocks.
bool nat_parcel(const Image &im, const std::uint8_t *bytes) {
    const NatFormat f = nat_format(im.dpsm);
    const std::uint32_t h = im.total / im.rrw;
    const std::size_t n = static_cast<std::size_t>(im.total) * f.bits / 8;
    if (f.shift || f.bits == 24 || n < 4096 || im.dbp < 0x1180u || im.total % im.rrw || (im.dsax | im.rrw) & (f.bw - 1) || (im.dsay | h) & (f.bh - 1) || im.dsax + im.rrw > 2048 || im.dsay + h > 2048) return false;
    std::uint32_t i = 0;  // (the first that is free: its memory has been used before)
    while (i < std::size(g_nat_parcels) && g_nat_parcels[i].blocks) ++i;
    if (i == std::size(g_nat_parcels)) nat_unpack(i = g_nat_next_parcel), g_nat_next_parcel = (g_nat_next_parcel + 1) % std::size(g_nat_parcels);
    NatParcel &p = g_nat_parcels[i];
    p.bp = im.dbp, p.bw = im.dbw, p.psm = im.dpsm, p.x = im.dsax, p.y = im.dsay, p.w = im.rrw, p.h = h;
    p.data.assign(bytes, bytes + n);
    p.parts.clear();
    const auto stamp = static_cast<std::uint32_t>(++g_nat_writes);
    nat_each_block(f, p.bp, p.bw, p.x, p.y, p.w, p.h, [&](std::uint32_t b, std::uint32_t, std::uint32_t) {
        nat_taken(b, i + 1);
        ++p.blocks;
        g_nat_blocks[b] = stamp, g_nat_pages[b / 32] = stamp;
    });
    return true;
}

// The contents of a texture that one parcel has all of, in the same order. 0: it has not.
std::uint64_t nat_in_parcel(const NatFormat &f, std::uint32_t bp, std::uint32_t bw, std::uint32_t psm, std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h) {
    std::uint32_t holder = 0;
    bool whole = true, first = true;
    nat_each_block(f, bp, bw, x, y, w, h, [&](std::uint32_t b, std::uint32_t, std::uint32_t) {
        if (first) holder = g_nat_holder[b], first = false;
        whole = whole && g_nat_holder[b] == holder;
    });
    if (!whole || !holder || (f.bits == 4 && (w | x) & 1u)) return 0;
    NatParcel &p = g_nat_parcels[holder - 1];
    if (p.psm != psm || p.bw != bw || bp < p.bp) return 0;
    // (several textures one below the other come in one image: this one begins so many rows of pages down)
    const std::uint32_t pages = (bp - p.bp) / 32, row = nat_rows(f, bw);
    if ((bp - p.bp) % 32 || pages % row) return 0;
    y += pages / row * f.ph;
    if (x < p.x || y < p.y || x + w > p.x + p.w || y + h > p.y + p.h) return 0;
    for (const NatParcel::Part &q : p.parts)
        if (q.x == x && q.y == y && q.w == w && q.h == h) return q.hash;
    const std::size_t pitch = p.w * f.bits / 8, from = (x - p.x) * f.bits / 8, n = w * f.bits / 8;
    std::uint64_t hash = nat_mix(static_cast<std::uint64_t>(psm) << 32 | w, h);
    if (n == pitch) hash = nat_hash(p.data.data() + (y - p.y) * pitch, n * h, hash);
    else for (std::uint32_t r = 0; r < h; ++r) hash = nat_hash(p.data.data() + (y - p.y + r) * pitch + from, n, hash);
    p.parts.push_back({x, y, w, h, hash |= 1});
    return hash;
}

std::uint32_t nat_expand16(std::uint32_t v, std::uint32_t texa, bool aem) {
    const std::uint32_t rgb = ((v & 0x1Fu) << 3) | ((v & 0x3E0u) << 6) | ((v & 0x7C00u) << 9);
    const std::uint32_t a = (v & 0x8000u) ? texa >> 8 : aem && !(v & 0x7FFFu) ? 0u : texa & 0xFFu;
    return rgb | a << 24;
}

// ---- Palettes: the chip's own memory for them, 32 rows of 16
std::uint32_t g_nat_clut[512] = {};
std::uint64_t g_nat_clut_rows[32] = {};  // what is in each row
std::uint64_t g_nat_clut_all = 0;       // and in all of them

void nat_load_clut(std::uint64_t tex0, std::uint64_t texclut);
struct NatPalette {
    std::uint64_t key = 0, writes = 0;
    std::uint32_t entry[256];
    std::uint64_t row[16];
};

void nat_load_clut(std::uint64_t tex0, std::uint64_t texclut) {
    const NatTime time(kNatClut);
    flush_image();
    constexpr std::uint64_t kBits = 0xFFFFFFE003F00000ull;
    static std::uint64_t last_tex0 = 0, last_texclut = 0, last_writes = 0;
    if (last_writes == g_nat_writes && last_tex0 == (tex0 & kBits) && last_texclut == texclut) return;
    last_writes = g_nat_writes, last_tex0 = tex0 & kBits, last_texclut = texclut;
    const std::uint32_t psm = static_cast<std::uint32_t>(tex0 >> 20) & 0x3Fu, cpsm = static_cast<std::uint32_t>(tex0 >> 51) & 0xFu, csa = static_cast<std::uint32_t>(tex0 >> 56) & 0x1Fu;
    const std::uint32_t cbp = static_cast<std::uint32_t>(tex0 >> 37) & 0x3FFFu, csm = static_cast<std::uint32_t>(tex0 >> 55) & 1u, tc = static_cast<std::uint32_t>(texclut);
    const bool eight = psm == PSMT8 || psm == PSMT8H;
    static NatPalette kept[64];
    const std::uint64_t key = nat_mix(nat_mix(cbp | cpsm << 14 | csm << 18 | (eight ? 1u << 19 : 0u), csm ? tc : 0u), 1) | 1;
    NatPalette &p = kept[key >> 58];
    const NatFormat f = nat_format(cpsm);
    const Range pages = csm ? region(cbp, tc & 0x3Fu, cpsm, 0, 0, static_cast<int>(((tc >> 6) & 0x3Fu) * 16 + 255), static_cast<int>((tc >> 12) & 0x3FFu)) : Range{cbp * 256ull, cbp * 256ull + 1024};
    std::uint64_t newest = 1;
    for (std::uint64_t at = pages.lo >> 13; at <= (pages.hi - 1) >> 13; ++at) newest = std::max<std::uint64_t>(newest, g_nat_pages[at % std::size(g_nat_pages)]);
    if (p.key != key || p.writes != newest) {
        nat_each_block(f, cbp, csm ? tc & 0x3Fu : 1u, csm ? ((tc >> 6) & 0x3Fu) * 16 : 0u, csm ? (tc >> 12) & 0x3FFu : 0u, csm ? 256u : 16u, csm ? 1u : 16u, [](std::uint32_t b, std::uint32_t, std::uint32_t) { nat_need(b); });
        for (std::uint32_t i = 0; i < (eight ? 256u : 16u); ++i) {
            std::uint32_t x, y;
            if (csm) x = ((tc >> 6) & 0x3Fu) * 16 + i, y = (tc >> 12) & 0x3FFu;
            else if (eight) x = (i & 7u) | (i & 0x10u) >> 1, y = (i & 0xE0u) >> 4 | (i & 8u) >> 3;
            else x = i & 7u, y = i >> 3;
            nat_read(f, cbp, csm ? tc & 0x3Fu : 1u, x, y, 1, &p.entry[i]);
        }
        for (std::uint32_t r = 0; r < (eight ? 16u : 1u); ++r) p.row[r] = nat_hash(p.entry + r * 16, 64, cpsm);
        p.key = key, p.writes = newest;
    }
    const std::uint32_t first = csm ? csa : eight ? 0u : csa & 15u;
    bool changed = false;
    for (std::uint32_t r = 0; r < (eight ? 16u : 1u); ++r) {
        const std::uint32_t to = (first + r) & 31u;
        if (g_nat_clut_rows[to] == p.row[r]) continue;
        g_nat_clut_all ^= nat_mix(g_nat_clut_rows[to], to + 1) ^ nat_mix(p.row[r], to + 1);
        g_nat_clut_rows[to] = p.row[r];
        std::memcpy(g_nat_clut + to * 16, p.entry + r * 16, 64);
        changed = true;
    }
    if (!changed) return;
    g_clut_slot = static_cast<std::uint32_t>(g_nat_clut_all);  // (the setup cache goes by it)
}

// ---- Textures

// A place for w x h texels: the smallest page they fill evenly.
std::uint32_t nat_page(std::uint32_t w, std::uint32_t h, bool repeats_x, bool repeats_y) {
    for (std::uint32_t i = 0; i < kNatPages; ++i) {
        const NatClass &c = kNatClasses[i];
        if (w <= c.width && h <= c.height && (!repeats_x || c.width % w == 0) && (!repeats_y || c.height % h == 0)) return i;
    }
    return kNatPages;
}

// A layer for it, with its pixels (w x h, filled out to the page) to be sent along with this job.
std::uint32_t nat_put(std::uint64_t name, std::uint32_t page, std::uint32_t w, std::uint32_t h, const std::uint32_t *pixels) {
    std::vector<NatLayer> &layers = g_nat_layers[page];
    std::size_t at = layers.size();
    // (A page's layers may take 24 MB before what has only just been put away makes room; and there are no more than 256.)
    const bool full = layers.size() >= kNatLayersMost || layers.size() * kNatClasses[page].width * kNatClasses[page].height >= (6u << 20);
    const std::uint64_t rest = full ? kNatRest : 600;
    std::uint64_t oldest = g_nat_serial > rest ? g_nat_serial - rest : 0;
    for (std::size_t i = 0; i < layers.size(); ++i)
        if (layers[i].used < oldest) oldest = layers[i].used, at = i;
    if (at == layers.size()) {
        if (layers.size() >= kNatLayersMost) {
            nat_strange("more textures of one size than there is room for, page", page);
            at = 0;  // (the one that was needed longest ago)
            for (std::size_t i = 1; i < layers.size(); ++i)
                if (layers[i].used < layers[at].used) at = i;
        } else {
            layers.push_back({});
        }
    }
    if (layers[at].name) g_nat_names.erase(layers[at].name);
    layers[at] = {name, g_nat_serial};
    const auto slot = page | static_cast<std::uint32_t>(at) << 8;
    g_nat_names[name] = slot;
    const NatClass &c = kNatClasses[page];
    const std::size_t from = g_nat_pixels.size();
    g_nat_pixels.resize(from + static_cast<std::size_t>(c.width) * c.height);
    std::uint32_t *const to = g_nat_pixels.data() + from;
    for (std::uint32_t y = 0; y < c.height; ++y) {
        std::uint32_t *row = to + static_cast<std::size_t>(y) * c.width;
        if (y >= h) {
            std::memcpy(row, row - static_cast<std::size_t>(h) * c.width, c.width * 4);
            continue;
        }
        for (std::uint32_t x = 0; x < c.width; x += w) std::memcpy(row + x, pixels + static_cast<std::size_t>(y) * w, std::min(w, c.width - x) * 4);
    }
    g_nat_puts.push_back({page, static_cast<std::uint32_t>(at), from});
    ++g_nat_made;
    return slot;
}

// The texture of a setup row (make_setup): its place on the card. Words 12, 13, 18, 19 and 22 of the row are put the way native.wgsl has them.
void nat_texture(std::uint32_t *w) {
    const NatTime time(kNatTexture);
    const std::uint32_t tbp = w[12], tbw = w[13], psm = w[14], wms = (w[7] >> 24) & 3u, wmt = (w[7] >> 26) & 3u;
    const std::uint32_t tw = 1u << (w[15] & 0xFFu), th = 1u << (w[15] >> 8);
    std::uint32_t from[2] = {}, size[2] = {tw, th}, limits[2] = {}, clamped = 0;
    for (int i = 0; i < 2; ++i) {
        const std::uint32_t how = i ? wmt : wms, lo = w[18 + i] & 0xFFFFu, hi = w[18 + i] >> 16;
        if (how == 1) {
            limits[i] = (size[i] - 1) << 16, clamped |= 1u << i;
        } else if (how == 2) {  // (a part of it, held at its edges)
            limits[i] = lo | std::max(lo, hi) << 16, clamped |= 1u << i;
            size[i] = std::max(size[i], std::max(lo, hi) + 1);
        } else if (how == 3) {  // (a part of it, over and over)
            size[i] = (lo & (lo + 1)) ? size[i] : lo + 1;
            if (lo & (lo + 1)) nat_strange("a part of a texture that is repeated in an odd way", lo);
            from[i] = hi;
        }
    }
    const std::uint32_t page = nat_page(size[0], size[1], !(clamped & 1u), !(clamped & 2u));
    w[13] = size[0] | size[1] << 16, w[18] = limits[0], w[19] = limits[1], w[22] = clamped;
    if (page == kNatPages) {
        nat_strange("a texture of this size", static_cast<std::uint64_t>(size[0]) << 32 | size[1]);
        w[0] &= ~2u;
        return;
    }
    const NatFormat f = nat_format(psm);
    const bool eight = psm == PSMT8 || psm == PSMT8H, four = psm == PSMT4 || psm == PSMT4HL || psm == PSMT4HH;
    const std::uint32_t cpsm = w[16], csa = w[17], texa = w[20];
    const bool aem = w[0] & 32768u;
    // What is in it: its blocks. They are only gone through again when one of them has changed.
    struct Known {
        std::uint64_t key = 0, newest = 0, content = 0, pages = 0;
    };
    static Known known[1024];
    const std::uint64_t place = nat_mix(nat_mix(tbp | static_cast<std::uint64_t>(tbw) << 14 | static_cast<std::uint64_t>(psm) << 20, static_cast<std::uint64_t>(size[0]) | static_cast<std::uint64_t>(size[1]) << 16),
                                        static_cast<std::uint64_t>(from[0]) | static_cast<std::uint64_t>(from[1]) << 16) | 1;
    Known &k = known[place >> 54];
    const auto blocks = [&](auto &&each) { nat_each_block(f, tbp, tbw, from[0], from[1], size[0], size[1], [&](std::uint32_t b, std::uint32_t, std::uint32_t) { each(b); }); };
    // The same texture with the same palette as a moment ago, and nothing was written on its pages: most are asked for dozens of times.
    struct Quick {
        std::uint64_t key = 0, extra = 0, clut = 0, pages = 0, name = 0;
        std::uint32_t slot = 0;
    };
    static Quick quick[1024];
    const std::uint64_t extra = static_cast<std::uint64_t>(texa) << 16 | csa << 8 | cpsm << 1 | (aem ? 1u : 0u), clut = eight || four ? g_nat_clut_all : 0;
    std::uint64_t pages = 1;
    const Range all = region(tbp, tbw, psm, static_cast<int>(from[0]), static_cast<int>(from[1]), static_cast<int>(from[0] + size[0]) - 1, static_cast<int>(from[1] + size[1]) - 1);
    for (std::uint64_t at = all.lo >> 13; at <= (all.hi - 1) >> 13; ++at) pages = std::max<std::uint64_t>(pages, g_nat_pages[at % std::size(g_nat_pages)]);
    Quick &q = quick[nat_mix(place, clut ^ page) >> 54];
    const std::uint64_t quick_key = nat_mix(place, page) | 1;
    if (q.key == quick_key && q.extra == extra && q.clut == clut && q.pages == pages) {
        NatLayer &l = g_nat_layers[q.slot & 0xFFu][q.slot >> 8];
        if (l.name == q.name) {  // (and nobody else has its layer: the same texture with another palette neither)
            l.used = g_nat_serial;
            w[12] = q.slot;
            return;
        }
    }
    if (k.key != place || k.pages != pages) {
        std::uint64_t newest = 0;
        blocks([&](std::uint32_t b) { newest = std::max<std::uint64_t>(newest, g_nat_blocks[b]); });
        if (k.key != place || k.newest != newest) {
            std::uint64_t h = nat_in_parcel(f, tbp, tbw, psm, from[0], from[1], size[0], size[1]);
            if (!h) {
                blocks([](std::uint32_t b) { nat_need(b); });
                h = nat_mix(static_cast<std::uint64_t>(psm) << 32 | size[0], static_cast<std::uint64_t>(from[0] & (f.bw - 1)) << 32 | (from[1] & (f.bh - 1)) << 16 | size[1]);
                blocks([&](std::uint32_t b) { h = nat_hash(memory() + b * 256, 256, h); });
            }
            k = {place, newest, h, pages};
        }
        k.pages = pages;
    }
    std::uint64_t name = nat_mix(k.content, page);
    if (eight) for (std::uint32_t r = 0; r < 16; ++r) name = nat_mix(name, g_nat_clut_rows[r]);
    else if (four) name = nat_mix(name, g_nat_clut_rows[csa & 15u]);
    if ((eight || four) ? cpsm != 0 : f.bits != 32) name = nat_mix(name, static_cast<std::uint64_t>(texa) << 8 | cpsm << 1 | (aem ? 1u : 0u));
    name |= 1;
    std::uint32_t slot;
    if (const auto it = g_nat_names.find(name); it != g_nat_names.end()) {
        slot = it->second;
        g_nat_layers[slot & 0xFFu][slot >> 8].used = g_nat_serial;
    } else {
        const NatTime making(kNatMade);
        static std::vector<std::uint32_t> pixels;
        pixels.resize(static_cast<std::size_t>(size[0]) * size[1]);
        blocks([](std::uint32_t b) { nat_need(b); });
        std::uint32_t palette[256];
        if (eight || four)
            for (std::uint32_t i = 0; i < (eight ? 256u : 16u); ++i) {
                const std::uint32_t e = g_nat_clut[eight ? i : (csa & 15u) * 16 + i];
                palette[i] = cpsm == PSMCT32 || cpsm == PSMCT24 ? e : nat_expand16(e, texa, aem);
            }
        for (std::uint32_t y = 0; y < size[1]; ++y) {
            std::uint32_t *row = pixels.data() + static_cast<std::size_t>(y) * size[0];
            nat_read(f, tbp, tbw, from[0], from[1] + y, size[0], row);
            if (eight || four) for (std::uint32_t x = 0; x < size[0]; ++x) row[x] = palette[row[x]];
            else if (f.bits == 16) for (std::uint32_t x = 0; x < size[0]; ++x) row[x] = nat_expand16(row[x], texa, aem);
            else if (f.bits == 24) for (std::uint32_t x = 0; x < size[0]; ++x) row[x] |= (aem && !row[x] ? 0u : texa & 0xFFu) << 24;
        }
        slot = nat_put(name, page, size[0], size[1], pixels.data());
    }
    q = {quick_key, extra, clut, pages, name, slot};
    w[12] = slot;
}

// ---- What is drawn

// What of the state decides about the order things are drawn in, for the draws that follow (HwDraw).
struct NatNow {
    std::uint32_t state = 0, group = 0;
    std::uint64_t key = ~0ull;
    bool people = false;
} g_nat_now;
bool g_nat_sprite = false;  // what is being added is one (native.wgsl SPRITE)
constexpr std::uint32_t kNatZWrite = 4, kNatSmooth = 8, kNatInOrder = 16, kNatDarker = 32;  // (below: the depth test; darker: taken away from what is there)

// Called with each new setup row: what the game's state means here, and the changes to the row.
void nat_setup(SetupCache &cache) {
    const NatTime time(kNatSetup);
    std::uint32_t *const w = cache.setup;
    std::uint32_t &f = w[0];
    cache.people = (f & 512u) && ((w[7] >> 8) & 3u) && (!(f & 8u) || ((w[7] >> 12) & 0xFFu) == 0x44u) && (!(f & 64u) || (w[7] & 7u) == 1u || ((w[7] >> 4) & 3u) < 2u);  // (hw_look)
    if (w[3] > 1 || (w[4] & 0xFFFFFFu) || (w[4] && w[4] != 0xFF000000u)) nat_strange("a picture's format or a mask", static_cast<std::uint64_t>(w[3]) << 32 | w[4]);
    if (f & (128u | 1024u | 4096u)) nat_strange("a test of the picture's alpha", f);
    if ((w[7] >> 28) & 3u) nat_strange("every other line", w[7]);
    if ((f & 2u) && cache.tex.lo < 0x1180u * 256u) nat_strange("a texture that is a picture", w[12]);
    if ((f & 2u) && nat_format(w[14]).bits >= 16) w[7] |= 1u << 31;  // (colours, no palette: native.wgsl whole_dots)
    if (f & 2u) nat_texture(w);
    const std::uint32_t pass = w[7] & 7u, fail = (w[7] >> 4) & 3u;
    if ((f & 64u) && pass == 1) f &= ~64u;
    if ((f & 64u) && fail > 1) nat_strange("what becomes of a failed alpha test", w[7] & 0x37u);
    if ((f & 64u) && pass == 0 && fail == 1) f = (f & ~64u) | 32u;  // (nothing passes, and all of it is drawn without depth)
    if (!(f & 64u)) w[7] &= ~0x30u;
    if (f & 8u) {
        const std::uint32_t how = (w[7] >> 12) & 0xFFu;
        if ((how & 0xCFu) == 0x44u || (how & 0xCFu) == 0x48u || (how & 0xCFu) == 0x42u) {
            if ((how & 0x30u) == 0x10u || (how & 0x30u) == 0x30u) nat_strange("blending", how);
        } else if (((how & 3u) == ((how >> 2) & 3u)) && !(how >> 6)) {
            f &= ~8u;  // (itself less itself, and itself: as it is)
        } else {
            nat_strange("blending", how);
        }
    }
    cache.flags = f;
}

HwLook nat_look(const SetupCache &cache) {
    const std::uint32_t f = cache.flags, *w = cache.setup;
    return (f & 64u) && ((w[7] >> 4) & 3u) == 1u ? kHwSoftEdge : kHwPlain;
}

// person: one of many in a crowd, whose order among the others matters little (hw_spans). Everything else is drawn as it comes.
HwLook nat_begin(SetupCache &cache, bool person, bool flat) {
    const std::uint32_t f = cache.flags, *w = cache.setup;
    HwLook look = nat_look(cache);
    const bool sprite = flat && g_nat_sprite;
    std::uint32_t state = (f & 512u) ? (w[7] >> 8) & 3u : 1u;
    if ((f & 512u) && !(f & 32u)) state |= kNatZWrite;
    if (flat && g_scale > 1 && (f & 2u) && ((f & 65536u) || sprite)) {
        state |= kNatSmooth;
        if ((f & 8u) && (f & 65536u)) look = kHwSoftEdge;
    }
    if ((f & 8u) && ((w[7] >> 12) & 0xCFu) == 0x42u) state |= kNatDarker;
    const bool any_order = person && !(state & kNatSmooth) && (!(f & 8u) || ((w[7] >> 12) & 0xFFu) == 0x44u);
    if (!any_order) state |= kNatInOrder;
    const std::uint64_t key = nat_mix(nat_mix(state, w[10]), w[11]);
    if (key != g_nat_now.key || !any_order) ++g_nat_now.group;
    g_nat_now.key = key, g_nat_now.state = state, g_nat_people = g_nat_now.people = person && cache.people;
    return look;
}

// ---- People without the registers (gpu.cpp draw_look)

// The look was drawn the long way: what it needs to be drawn again in this batch.
void nat_remember(const State &st, const SetupCache &cache, const soldier::Mesh::Look &l, HwLook look, std::uint32_t row) {
    (void)cache;
    if (!g_worn.on) return;
    const std::uint32_t context = (l.prim >> 9) & 1u;
    bool texture = false, clamp = false, others = false;
    for (std::uint32_t i = 0; i < l.reg_count; ++i) {
        if (l.regs[i] == 6 + context || l.regs[i] == 0x16 + context) texture = true;
        else if (l.regs[i] == 8 + context) clamp = true;
        else others = true;  // (it sets something more: always the long way)
    }
    if (!texture || !clamp || others) return;
    // Which palette it has must not depend on what came before: all of one is loaded with the texture.
    const std::uint64_t tex0 = st.ctx[context].tex0;
    const std::uint32_t load = static_cast<std::uint32_t>(tex0 >> 61) & 7u, psm = static_cast<std::uint32_t>(tex0 >> 20) & 0x3Fu, cpsm = static_cast<std::uint32_t>(tex0 >> 51) & 0xFu;
    if (load != 1 || (psm != PSMT8 && psm != PSMT8H) || cpsm || ((tex0 >> 55) & 0x3Fu)) return;
    l.seen = {g_setup_generation - g_register_changes, g_batch.serial, g_worn.base, g_nat_now.key, row, g_nat_now.state, static_cast<std::uint32_t>(look), g_nat_now.people};
}

// Everything else the settings of a look are made of (make_setup, nat_setup).
constexpr std::uint64_t kNatTex2 = 0xFFFFFFE003F00000ull;  // the part of TEX0 that TEX2 writes
std::uint64_t nat_base(const State &st, std::uint32_t context) {
    const Context &c = st.ctx[context];
    std::uint64_t h = nat_mix(c.tex0 & ~kNatTex2, c.tex1);
    for (const std::uint64_t v : {c.scissor, c.alpha, c.test, c.fba, c.frame, c.zbuf, st.texa, st.fogcol, st.colclamp, st.pabe, st.scanmsk, st.dimx, st.dthe, st.texclut, st.prmodecont}) h = nat_mix(h, v);
    return h;
}

// The registers as the look's packets leave them.
void nat_registers(State &st, const soldier::Mesh::Look &l) {
    Context &c = st.ctx[(l.prim >> 9) & 1u];
    std::uint64_t tex0 = c.tex0, clamp = c.clamp;
    for (std::uint32_t i = 0; i < l.reg_count; ++i) {
        const std::uint64_t v = l.values[i];
        if (l.regs[i] >= 0x16) tex0 = (tex0 & ~kNatTex2) | (v & kNatTex2), c.tex2 = v;
        else if (l.regs[i] >= 8) clamp = v;
        else tex0 = v;
    }
    if (tex0 != c.tex0 || clamp != c.clamp || st.prim != l.prim) ++g_setup_generation, ++g_register_changes;
    c.tex0 = tex0, c.clamp = clamp, st.prim = l.prim;
    st.count = 0;
    nat_load_clut(tex0, st.texclut);
}

// nat_begin() for it.
void nat_again(const soldier::Mesh::Look::Seen &k) {
    if (k.order != g_nat_now.key || (k.state & kNatInOrder)) ++g_nat_now.group;
    g_nat_now.key = k.order, g_nat_now.state = k.state, g_nat_people = g_nat_now.people = k.people;
}

// A draw's state, and whether the next one may go on in it.
void nat_state(HwDraw &d, const std::uint32_t *row) {
    d.people = g_nat_now.people, d.state = g_nat_now.state, d.group = g_nat_now.group, d.scissor[0] = row[10], d.scissor[1] = row[11];
}
bool nat_goes_on(const HwDraw &d, const std::uint32_t *row) {
    if (d.people != g_nat_now.people || d.state != g_nat_now.state || d.scissor[0] != row[10] || d.scissor[1] != row[11]) return false;
    return d.group == g_nat_now.group || ((d.state & kNatInOrder) && d.look == kHwPlain);
}

// Triangles made here: `tris` are first vertices, counted from the first of `verts`.
void nat_add(SetupCache &cache, const std::uint32_t *verts, std::uint32_t vcount, const std::uint32_t *tris, std::uint32_t count, const int *box, bool flat) {
    const NatTime time(kNatAdd);
    const HwLook look = nat_begin(cache, false, flat);
    if (!hw_open(cache, box, count, vcount, nullptr)) return;
    Batch &b = g_batch;
    const std::uint32_t row = hw_row(cache);
    hw_draw(look, nullptr, look == kHwSoftEdge, false, b.words, count, row);
    std::uint32_t *v = b.verts + static_cast<std::size_t>(b.vcount) * kVertexWords;
    std::memcpy(v, verts, static_cast<std::size_t>(vcount) * kVertexWords * 4);
    for (std::uint32_t k = 0; k < vcount; ++k) v[k * kVertexWords + 7] = (v[k * kVertexWords + 7] & 0x800000FFu) | row << 8;
    for (std::uint32_t k = 0; k < count; ++k) b.recs[b.words + k] = tris[k] + b.vcount;
    if (g_tween && cache.look) tween_part(cache, b.vcount, vcount, nullptr, b.words, count, true);  // (nat_fill's have none)
    b.vcount += vcount;
    b.words += count;
    hw_added(row, count, box);
}

// One primitive of the game's, whatever its kind.
void nat_draw(const State &st, SetupCache &cache, const View &view, std::uint32_t prim, const Vertex *v, int count) {
    const bool fst = cache.flags & 16u, iip = cache.flags & 1u;
    std::uint32_t words[4 * kVertexWords], tris[2] = {0, 1};
    int box[4] = {view.scax0, view.scay0, std::min(view.scax1, 2047), std::min(view.scay1, 2047)};
    const auto at = [&](int n) { return words + n * kVertexWords; };
    (void)st;
    switch (prim) {
    case 3: case 4: case 5: {
        if (count < 3) return;
        for (int i = 0; i < 3; ++i) vertex_words(view, v[i], fst, at(i));
        std::uint32_t rec[kPrimWords];
        if (!triangle_prim(view, words, iip, rec)) return;
        nat_add(cache, words, 3, tris, 1, box, !(cache.flags & 16384u));
        return;
    }
    case 6: {
        vertex_words(view, v[0], fst, at(0));
        vertex_words(view, v[1], fst, at(3));
        for (const int i : {2, 3, 6, 7}) at(0)[i] = at(3)[i];  // (colour, depth and fog are the second one's)
        if (at(0)[0] == at(3)[0] || at(0)[1] == at(3)[1]) return;
        std::memcpy(at(1), at(3), kVertexWords * 4), std::memcpy(at(2), at(3), kVertexWords * 4);
        at(1)[1] = at(0)[1], at(1)[5] = at(0)[5];
        at(2)[0] = at(0)[0], at(2)[4] = at(0)[4];
        for (int i = 0; i < 4; ++i) at(i)[7] |= 1u << 31;
        g_nat_sprite = true;
        nat_add(cache, words, 4, tris, 2, box, true);
        g_nat_sprite = false;
        return;
    }
    case 1: case 2: {  // a dot wide
        vertex_words(view, v[0], fst, at(0));
        vertex_words(view, v[1], fst, at(2));
        if (!iip) at(0)[3] = at(2)[3];
        const float x0 = u2f(at(0)[0]), y0 = u2f(at(0)[1]), x1 = u2f(at(2)[0]), y1 = u2f(at(2)[1]);
        const bool across = std::fabs(x1 - x0) >= std::fabs(y1 - y0);
        for (const int i : {0, 2}) {
            std::memcpy(at(i + 1), at(i), kVertexWords * 4);
            at(i)[across ? 1 : 0] = f2u(u2f(at(i)[across ? 1 : 0]) - 0.5f), at(i + 1)[across ? 1 : 0] = f2u(u2f(at(i + 1)[across ? 1 : 0]) + 0.5f);
        }
        nat_add(cache, words, 4, tris, 2, box, false);
        return;
    }
    case 0: {
        vertex_words(view, v[0], fst, at(0));
        for (int i = 1; i < 4; ++i) std::memcpy(at(i), at(0), kVertexWords * 4);
        for (const int i : {1, 3}) at(i)[0] = f2u(u2f(at(i)[0]) + 1.0f);
        for (const int i : {2, 3}) at(i)[1] = f2u(u2f(at(i)[1]) + 1.0f);
        nat_add(cache, words, 4, tris, 2, box, false);
        return;
    }
    default: return;
    }
}

// A job has gone out: what the next one uses is noted anew.
void nat_next_job() {
    ++g_nat_serial;
    ++g_setup_generation;
    if (nat_timing() && g_nat_serial % 600 == 0) {
        static auto then = std::chrono::steady_clock::now();
        static std::uint64_t ticks = __rdtsc();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - then).count(), per = ms / static_cast<double>(__rdtsc() - ticks);
        constexpr const char *kNames[kNatParts] = {"textures", "(of that: made)", "uploads", "palettes", "setups (with textures)", "own triangles"};
        std::fprintf(stderr, "[nat-time] a job, of %.2f ms:", ms / 600);
        for (int i = 0; i < kNatParts; ++i) std::fprintf(stderr, " %s %.3f ms (%.0f)", kNames[i], g_nat_ticks[i] * per / 600, g_nat_calls[i] / 600.0), g_nat_ticks[i] = g_nat_calls[i] = 0;
        std::fprintf(stderr, "\n");
        then = std::chrono::steady_clock::now(), ticks = __rdtsc();
        std::size_t parcels = 0, layers = 0;
        for (const NatParcel &p : g_nat_parcels) parcels += p.data.capacity();
        for (std::uint32_t i = 0; i < kNatPages; ++i) layers += g_nat_layers[i].size() * kNatClasses[i].width * kNatClasses[i].height * 4;
        std::fprintf(stderr, "[nat-time] kept: parcels %.1f MB, pixels to send %.1f MB, textures on the card %.1f MB\n", parcels / 1048576.0, g_nat_pixels.capacity() / 262144.0, layers / 1048576.0);
    }
}

// ---- What the game sends

// Pixels that were sent straight to a picture (a film, a loaded state): drawn over it.
void nat_fill(std::uint32_t fbp, std::uint32_t fbw, std::uint32_t psm, std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h) {
    const NatFormat f = nat_format(psm);
    for (std::uint32_t done = 0; done < h; done += 256) {
        const std::uint32_t rows = std::min(h - done, 256u);
        static std::vector<std::uint32_t> pixels;
        pixels.resize(static_cast<std::size_t>(w) * rows);
        for (std::uint32_t r = 0; r < rows; ++r) {
            std::uint32_t *row = pixels.data() + static_cast<std::size_t>(r) * w;
            nat_read(f, fbp, fbw, x, y + done + r, w, row);
            if (f.bits == 16) for (std::uint32_t i = 0; i < w; ++i) row[i] = nat_expand16(row[i], 0x8000u, false);
            if (f.bits == 24) for (std::uint32_t i = 0; i < w; ++i) row[i] |= 0x80000000u;
        }
        const std::uint32_t page = nat_page(w, rows, false, false);
        if (page == kNatPages) return nat_strange("so wide a picture", w);
        const std::uint32_t slot = nat_put(nat_hash(pixels.data(), pixels.size() * 4, nat_mix(w, 0xF111)) | 1, page, w, rows, pixels.data());
        SetupCache c;
        std::uint32_t *s = c.setup;
        s[0] = c.flags = 1u | 2u | 16u | 8192u;
        s[1] = fbp, s[2] = fbw, s[5] = 0x1180u, s[6] = PSMZ16S;
        s[7] = 1u << 20;  // (the texture's colour as it is)
        s[10] = (fbw * 64 - 1) << 16, s[11] = 511u << 16;
        s[12] = slot, s[13] = w | rows << 16;
        s[18] = (w - 1) << 16, s[19] = (rows - 1) << 16, s[22] = 3;
        c.key = s[1] | static_cast<std::uint64_t>(s[2]) << 14 | static_cast<std::uint64_t>(s[5]) << 26 | static_cast<std::uint64_t>(s[6]) << 40;
        c.serial = ~0ull - ++g_nat_strange_serial;
        std::uint32_t v[4 * kVertexWords] = {}, tris[2] = {0, 1};
        for (std::uint32_t i = 0; i < 4; ++i) {
            std::uint32_t *o = v + i * kVertexWords;
            const std::uint32_t dx = i & 1u ? w : 0, dy = i & 2u ? rows : 0;
            o[0] = f2u(static_cast<float>(x + dx)), o[1] = f2u(static_cast<float>(y + done + dy));
            o[3] = 0x80808080u, o[4] = f2u(static_cast<float>(dx * 16)), o[5] = f2u(static_cast<float>(dy * 16)), o[6] = f2u(1.0f);
        }
        const int box[4] = {0, 0, static_cast<int>(fbw * 64) - 1, y + h > 256 ? 511 : 255};
        nat_add(c, v, 4, tris, 2, box, false);
    }
}

// A film's picture comes in hundreds of small squares. They are put on the card as one, when something else is drawn or it is shown.
struct NatSent {
    struct Part {
        std::uint32_t x, y, w, h;
    };
    std::uint32_t bw = 0, psm = 0;
    std::vector<Part> parts;
} g_nat_sent[2];
void nat_sent() {
    g_nat_sent_any = false;
    for (int i = 0; i < 2; ++i) {
        NatSent &t = g_nat_sent[i];
        if (t.parts.empty()) continue;
        std::vector<NatSent::Part> parts;
        parts.swap(t.parts);
        std::uint32_t x0 = ~0u, y0 = ~0u, x1 = 0, y1 = 0;
        for (const NatSent::Part &p : parts) x0 = std::min(x0, p.x), y0 = std::min(y0, p.y), x1 = std::max(x1, p.x + p.w), y1 = std::max(y1, p.y + p.h);
        // Every dot of the box was sent: the box. (Otherwise what was drawn between them would be lost.)
        std::vector<bool> there(static_cast<std::size_t>(x1 - x0) * (y1 - y0));
        std::size_t covered = 0;
        for (const NatSent::Part &p : parts)
            for (std::uint32_t y = p.y - y0; y < p.y - y0 + p.h; ++y)
                for (std::uint32_t x = p.x - x0; x < p.x - x0 + p.w; ++x)
                    if (const std::size_t at = static_cast<std::size_t>(y) * (x1 - x0) + x; !there[at]) there[at] = true, ++covered;
        const std::uint32_t block = i ? 0x8C0u : 0u;
        if (covered == there.size()) nat_fill(block, t.bw, t.psm, x0, y0, x1 - x0, y1 - y0);
        else for (const NatSent::Part &p : parts) nat_fill(block, t.bw, t.psm, p.x, p.y, p.w, p.h);
    }
}

// The next `count` pixels of the image under way, to their places in the console's memory. Whether any of it is new there.
template <typename T>
bool nat_store(std::uint32_t at, T v) {
    T old;
    std::uint8_t *const m = memory() + (at & (kMemorySize - static_cast<std::uint32_t>(sizeof v)));
    std::memcpy(&old, m, sizeof v);
    if (old == v) return false;
    std::memcpy(m, &v, sizeof v);
    return true;
}
std::uint64_t nat_upload(const std::uint8_t *bytes, std::size_t size, std::uint32_t lead_bits) {
    const NatTime time(kNatUpload);
    Image &im = g_image;
    const std::uint64_t bits = static_cast<std::uint64_t>(size) * 8;
    if (bits <= lead_bits) return 0;
    const auto pixels = static_cast<std::uint32_t>(std::min<std::uint64_t>((bits - lead_bits) / im.bpp, im.total - im.done));
    if (!pixels) return 0;
    if (!lead_bits && !im.done && pixels == im.total && nat_parcel(im, bytes)) {
        im.done += pixels;
        ++g_setup_generation;
        return static_cast<std::uint64_t>(pixels) * im.bpp;
    }
    const NatFormat f = nat_format(im.dpsm);
    if (im.dbp + 0u >= 0x1180u) {  // (what lies there in a parcel: into the memory first, this may be a part of a block only)
        const std::uint32_t top = im.dsay + im.done / im.rrw, last = im.dsay + (im.done + pixels - 1) / im.rrw;
        nat_each_block(f, im.dbp, im.dbw, im.dsax, top, im.rrw, last - top + 1, [](std::uint32_t b, std::uint32_t, std::uint32_t) { nat_need(b); });
    }
    const std::uint32_t per_row = nat_rows(f, im.dbw), stamp = static_cast<std::uint32_t>(g_nat_writes + 1);
    bool any = false;
    std::uint64_t bit = lead_bits;
    for (std::uint32_t i = 0; i < pixels;) {
        const std::uint32_t ox = (im.done + i) % im.rrw, y = (im.dsay + (im.done + i) / im.rrw) & 0x7FFu;
        const std::uint32_t n = std::min(im.rrw - ox, pixels - i);
        const std::uint32_t *const row = g_nat_tables.data() + f.table + (y & (f.ph - 1)) * f.pw;
        for (std::uint32_t k = 0; k < n; ++k, bit += im.bpp) {
            const std::uint32_t x = (im.dsax + ox + k) & 0x7FFu, place = row[x & (f.pw - 1)], base = im.dbp * 256 + (x / f.pw + y / f.ph * per_row) * 8192;
            const std::uint8_t *const p = bytes + bit / 8;
            bool now = false;
            std::uint32_t at = base + place;
            if (f.shift) {
                const std::uint32_t mask = ((1u << f.bits) - 1) << f.shift, v = (f.bits == 8 ? *p : (*p >> (bit & 4)) & 15u) << f.shift;
                std::uint32_t old;
                std::memcpy(&old, memory() + (at & (kMemorySize - 4)), 4);
                now = nat_store<std::uint32_t>(at, (old & ~mask) | v);
            } else if (f.bits == 32) {
                std::uint32_t v;
                std::memcpy(&v, p, 4);
                now = nat_store(at, v);
            } else if (f.bits == 24) {
                std::uint32_t old;
                std::memcpy(&old, memory() + (at & (kMemorySize - 4)), 4);
                now = nat_store<std::uint32_t>(at, (old & 0xFF000000u) | p[0] | p[1] << 8 | p[2] << 16);
            } else if (f.bits == 16) {
                std::uint16_t v;
                std::memcpy(&v, p, 2);
                now = nat_store(at, v);
            } else if (f.bits == 8) {
                now = nat_store(at, *p);
            } else {
                at = base + place / 2;
                const std::uint8_t old = memory()[at & (kMemorySize - 1)], v = (*p >> (bit & 4)) & 15u;
                now = nat_store<std::uint8_t>(at, place & 1u ? static_cast<std::uint8_t>((old & 0x0Fu) | v << 4) : static_cast<std::uint8_t>((old & 0xF0u) | v));
            }
            if (now) g_nat_blocks[(at & (kMemorySize - 1)) / 256] = stamp, g_nat_pages[(at & (kMemorySize - 1)) / 8192] = stamp, any = true;
        }
        i += n;
    }
    const std::uint32_t first = im.done / im.rrw, last = (im.done + pixels - 1) / im.rrw;
    im.done += pixels;
    if (any) ++g_nat_writes, ++g_setup_generation;
    if (im.dbp < 0x1180u) {  // straight to a picture
        const std::uint32_t frame = im.dbp < 0x8C0u ? 0u : 0x8C0u;
        if (im.dbp == frame) {
            NatSent &t = g_nat_sent[frame ? 1 : 0];
            if (!t.parts.empty() && (t.bw != im.dbw || t.psm != im.dpsm)) nat_sent();
            t.bw = im.dbw, t.psm = im.dpsm;
            t.parts.push_back({im.dsax, im.dsay + first, im.rrw, last - first + 1});
            g_nat_sent_any = true;
        }
        else nat_strange("an image into the middle of a picture", im.dbp);
    }
    return bit;
}

// A copy within the console's graphics memory: of a picture to the other, or of what is no picture.
void nat_copy(const State &s) {
    const std::uint64_t buf = s.bitbltbuf, pos = s.trxpos, reg = s.trxreg;
    const auto bits = [](std::uint64_t v, int at, std::uint32_t mask) { return static_cast<std::uint32_t>(v >> at) & mask; };
    const std::uint32_t sbp = bits(buf, 0, 0x3FFF), sbw = bits(buf, 16, 63), spsm = bits(buf, 24, 63), dbp = bits(buf, 32, 0x3FFF), dbw = bits(buf, 48, 63), dpsm = bits(buf, 56, 63);
    const std::uint32_t sx = bits(pos, 0, 2047), sy = bits(pos, 16, 2047), dx = bits(pos, 32, 2047), dy = bits(pos, 48, 2047), w = bits(reg, 0, 4095), h = bits(reg, 32, 4095);
    if (!w || !h) return;
    flush_all();
    nat_need_all();
    const bool from_picture = sbp < 0x1180u, to_picture = dbp < 0x1180u;
    if (from_picture && to_picture) {
        if (frame_of(sbp) < 0 || frame_of(dbp) < 0 || sbp == dbp || sbw != dbw || spsm != 0 || dpsm != 0 || bits(pos, 59, 3)) return nat_strange("a copy between pictures", buf);
        g_commands.push_back({kNatCopy, 0, 0, push_params({sbp, dbp, sx, sy, dx, dy, w, h})});
        return;
    }
    if (from_picture) return nat_strange("a copy of a picture into other memory", buf);
    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(w) * h);
    for (std::uint32_t y = 0; y < h; ++y)
        for (std::uint32_t x = 0; x < w; ++x) pixels[static_cast<std::size_t>(y) * w + x] = read_pixel(spsm, sbp, sbw, (sx + x) & 2047u, (sy + y) & 2047u);
    for (std::uint32_t y = 0; y < h; ++y)
        for (std::uint32_t x = 0; x < w; ++x)
            write_pixel(dpsm, dbp, dbw, (dx + x) & 2047u, (dy + y) & 2047u, pixels[static_cast<std::size_t>(bits(pos, 60, 1) ? h - 1 - y : y) * w + (bits(pos, 59, 1) ? w - 1 - x : x)]);
    ++g_nat_writes, ++g_setup_generation;
    const Range r = region(dbp, dbw, dpsm, static_cast<int>(dx), static_cast<int>(dy), static_cast<int>(dx + w) - 1, static_cast<int>(dy + h) - 1);
    for (std::uint64_t at = r.lo; at < r.hi; at += 256) g_nat_blocks[(at & (kMemorySize - 1)) / 256] = g_nat_pages[(at & (kMemorySize - 1)) / 8192] = static_cast<std::uint32_t>(g_nat_writes);
    if (to_picture) nat_fill(dbp, dbw, dpsm, dx, dy, w, h);
}

// ---- On the card (the thread that hands jobs to the driver)

struct NatTarget {
    std::uint32_t block = ~0u, width = 0, height = 0;
    WGPUTexture texture = nullptr;
    WGPUTextureView view = nullptr;
    bool fresh = true;
} g_nat_colors[4], g_nat_depths[2], g_nat_small_depth;
WGPUTexture g_nat_textures[kNatPages] = {};
WGPUTextureView g_nat_views[kNatPages] = {};
std::uint32_t g_nat_depth_of[kNatPages] = {};  // layers there are
WGPUBindGroupLayout g_nat_layout = nullptr;
WGPUPipelineLayout g_nat_pipeline_layout = nullptr;
WGPUShaderModule g_nat_module = nullptr;
WGPURenderPipeline g_nat_pipelines[128] = {};  // by state (without kNatInOrder), and 64: what leaves no depth
constexpr std::uint32_t nat_pipe(std::uint32_t state, bool soft) { return (state & 47u) + (soft ? 64u : 0u); }
WGPUBindGroup g_nat_group = nullptr;
WGPURenderPipeline g_nat_stretch = nullptr;     // after the upscaler: the depth at the picture's whole size
WGPUBuffer g_nat_ratio = nullptr;
WGPURenderPipeline g_nat_mend = nullptr;        // FRAME RATE: the strip beyond the picture the game drew
WGPUSampler g_nat_samplers[2] = {};
WGPUTextureView g_nat_blit_view = nullptr;     // what the blit's bind group shows (nat_show)

WGPURenderPipeline nat_make_pipeline(std::uint32_t state, bool soft) {
    WGPUConstantEntry constants[3] = {WGPU_CONSTANT_ENTRY_INIT, WGPU_CONSTANT_ENTRY_INIT, WGPU_CONSTANT_ENTRY_INIT};
    constants[0].key = view("SCALE"), constants[0].value = g_scale;
    constants[1].key = view("SOFT"), constants[1].value = soft;
    constants[2].key = view("SMOOTH"), constants[2].value = (state & kNatSmooth) != 0;
    WGPUBlendState blend = WGPU_BLEND_STATE_INIT;
    blend.color.operation = blend.alpha.operation = WGPUBlendOperation_Add;
    blend.color.srcFactor = WGPUBlendFactor_One;
    blend.color.dstFactor = WGPUBlendFactor_OneMinusSrc1;
    if (state & kNatDarker) blend.color.operation = WGPUBlendOperation_ReverseSubtract;
    blend.alpha.srcFactor = WGPUBlendFactor_One;
    blend.alpha.dstFactor = WGPUBlendFactor_Zero;
    WGPUColorTargetState color = WGPU_COLOR_TARGET_STATE_INIT;
    color.format = WGPUTextureFormat_RGBA8Unorm;
    color.blend = &blend;
    WGPUDepthStencilState depth = WGPU_DEPTH_STENCIL_STATE_INIT;
    depth.format = WGPUTextureFormat_Depth32Float;
    depth.depthWriteEnabled = !soft && (state & kNatZWrite) ? WGPUOptionalBool_True : WGPUOptionalBool_False;
    const std::uint32_t test = state & 3u;
    depth.depthCompare = test == 0 ? WGPUCompareFunction_Never : test == 1 ? WGPUCompareFunction_Always : test == 2 ? WGPUCompareFunction_GreaterEqual : WGPUCompareFunction_Greater;
    WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
    fragment.module = g_nat_module;
    fragment.entryPoint = view("fs_tri");
    fragment.constantCount = 3;
    fragment.constants = constants;
    fragment.targetCount = 1;
    fragment.targets = &color;
    WGPURenderPipelineDescriptor rd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    rd.layout = g_nat_pipeline_layout;
    rd.vertex.module = g_nat_module;
    rd.vertex.entryPoint = view("vs_tri");
    rd.vertex.constantCount = 1;
    rd.vertex.constants = constants;
    rd.depthStencil = &depth;
    rd.fragment = &fragment;
    return new_render(rd);
}

bool nat_init() {
    swizzle_tables(g_nat_tables);
    WGPUBindGroupLayoutEntry e[13] = {};
    for (std::uint32_t i = 0; i < 13; ++i) {
        e[i] = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
        e[i].binding = i;
        e[i].visibility = i < 2 ? WGPUShaderStage_Vertex | WGPUShaderStage_Fragment : i == 2 ? WGPUShaderStage_Vertex : WGPUShaderStage_Fragment;
        if (i == 0) e[i].buffer.type = WGPUBufferBindingType_Uniform, e[i].buffer.hasDynamicOffset = true, e[i].buffer.minBindingSize = kParamStride;
        else if (i < 3) e[i].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
        else if (i < 11) e[i].texture.sampleType = WGPUTextureSampleType_Float, e[i].texture.viewDimension = WGPUTextureViewDimension_2DArray;
        else e[i].sampler.type = WGPUSamplerBindingType_Filtering;
    }
    WGPUBindGroupLayoutDescriptor ld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    ld.entryCount = 13;
    ld.entries = e;
    g_nat_layout = wgpuDeviceCreateBindGroupLayout(g_device, &ld);
    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = 1;
    pld.bindGroupLayouts = &g_nat_layout;
    g_nat_pipeline_layout = wgpuDeviceCreatePipelineLayout(g_device, &pld);
    for (int i = 0; i < 2; ++i) {
        WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;
        sd.addressModeU = sd.addressModeV = WGPUAddressMode_Repeat;
        sd.magFilter = sd.minFilter = i ? WGPUFilterMode_Nearest : WGPUFilterMode_Linear;
        g_nat_samplers[i] = wgpuDeviceCreateSampler(g_device, &sd);
    }
    WGPUShaderSourceWGSL source = WGPU_SHADER_SOURCE_WGSL_INIT;
    source.code = view(kNativeShader);
    WGPUShaderModuleDescriptor md = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    md.nextInChain = &source.chain;
    g_nat_module = new_module(md);
    if (!g_nat_module) return false;
    init_skin();
    for (std::uint32_t state = 1; state < 48; ++state)
        for (const bool soft : {false, true})
            if ((state & 3u) && !(state & kNatInOrder)) shader_later(g_nat_pipelines[nat_pipe(state, soft)], [state, soft] { return nat_make_pipeline(state, soft); });
    shaders_after([] { g_skin_on = g_skin_pipeline && g_mesh; });
    shader_later(g_nat_mend, [] {
        WGPUColorTargetState color = WGPU_COLOR_TARGET_STATE_INIT;
        color.format = WGPUTextureFormat_RGBA8Unorm;
        WGPUConstantEntry scale = WGPU_CONSTANT_ENTRY_INIT;
        scale.key = view("SCALE"), scale.value = g_scale;
        WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
        fragment.module = g_nat_module;
        fragment.entryPoint = view("fs_mend");
        fragment.constantCount = 1;
        fragment.constants = &scale;
        fragment.targetCount = 1;
        fragment.targets = &color;
        WGPURenderPipelineDescriptor rd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        rd.vertex.module = g_nat_module;
        rd.vertex.entryPoint = view("vs_stretch");
        rd.fragment = &fragment;
        return new_render(rd);
    });
    shader_later(g_nat_stretch, [] {
        WGPUDepthStencilState depth = WGPU_DEPTH_STENCIL_STATE_INIT;
        depth.format = WGPUTextureFormat_Depth32Float;
        depth.depthWriteEnabled = WGPUOptionalBool_True;
        depth.depthCompare = WGPUCompareFunction_Always;
        WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
        fragment.module = g_nat_module;
        fragment.entryPoint = view("fs_stretch");
        WGPURenderPipelineDescriptor rd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;  // (its layout is made from the shader)
        rd.vertex.module = g_nat_module;
        rd.vertex.entryPoint = view("vs_stretch");
        rd.depthStencil = &depth;
        rd.fragment = &fragment;
        return new_render(rd);
    });
    std::fprintf(stderr, "[native] the graphics card draws by itself: no graphics memory of the console's on it\n");
    return true;
}

// Whether all of its shaders could be made.
bool nat_complete() {
    bool all = g_nat_mend && g_nat_stretch;
    for (std::uint32_t state = 1; state < 48; ++state)
        if ((state & 3u) && !(state & kNatInOrder)) all = all && g_nat_pipelines[nat_pipe(state, false)] && g_nat_pipelines[nat_pipe(state, true)];
    return all;
}

WGPUTexture nat_texture_of(std::uint32_t width, std::uint32_t height, std::uint32_t layers, WGPUTextureFormat format, WGPUTextureUsage usage) {
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.size = {width, height, layers};
    td.usage = usage;
    td.format = format;
    static const bool log = std::getenv("PS2_GPU_MEMLOG") != nullptr;
    if (log) std::fprintf(stderr, "[native-mem] texture %u x %u x %u: %.1f MB\n", width, height, layers, width * height * layers / 262144.0);
    return wgpuDeviceCreateTexture(g_device, &td);
}

// height: what is about to be drawn needs (a film's picture is twice as high as the game's own); 0: as it is. What is there stays.
NatTarget &nat_target(NatTarget *all, std::size_t n, std::uint32_t block, std::uint32_t width, bool depth, std::uint32_t height = 0) {
    NatTarget *t = nullptr;
    for (std::size_t i = 0; i < n && !t; ++i)
        if (all[i].block == block || all[i].block == ~0u) t = &all[i];
    if (!t) nat_strange("one more picture to draw to", block), t = &all[n - 1];
    if (!height) height = t->block == block && t->height ? t->height : 256 * g_scale;
    if (t->block != block || t->width < width || t->height != height) {
        const WGPUTexture before = t->block == block && !t->fresh && !depth ? t->texture : nullptr;
        const WGPUExtent3D common{std::min(t->width, width), std::min(t->height, height), 1};
        if (t->texture) wgpuTextureViewRelease(t->view);
        g_nat_blit_view = nullptr;
        if (t->texture && !before) wgpuTextureRelease(t->texture);
        t->block = block, t->width = width, t->height = height, t->fresh = true;
        t->texture = nat_texture_of(width, height, 1, depth ? WGPUTextureFormat_Depth32Float : WGPUTextureFormat_RGBA8Unorm,
                                    WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopySrc | WGPUTextureUsage_CopyDst);
        t->view = wgpuTextureCreateView(t->texture, nullptr);
        if (before) {
            WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(g_device, nullptr);
            WGPUTexelCopyTextureInfo from = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT, to = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
            from.texture = before, to.texture = t->texture;
            wgpuCommandEncoderCopyTextureToTexture(enc, &from, &to, &common);
            WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
            wgpuQueueSubmit(g_queue, 1, &cmd);
            wgpuCommandBufferRelease(cmd);
            wgpuCommandEncoderRelease(enc);
            wgpuTextureRelease(before);
            t->fresh = false;
        }
    }
    return *t;
}

// The textures that came with a job, to their layers. Ahead of its passes: none of them is in use by a job before (kNatRest).
void nat_send(Job &job) {
    std::uint32_t want[kNatPages];
    for (std::uint32_t i = 0; i < kNatPages; ++i) want[i] = std::max(g_nat_depth_of[i], 1u);
    for (const NatPut &p : job.nat_puts) want[p.page] = std::max(want[p.page], p.layer + 1);
    for (std::uint32_t i = 0; i < kNatPages; ++i) {
        if (want[i] <= g_nat_depth_of[i]) continue;
        const NatClass &c = kNatClasses[i];
        const std::uint32_t step = std::clamp((1u << 20) / (c.width * c.height), 1u, 16u), layers = want[i] == 1 ? 1 : std::min((want[i] + want[i] / 4 + step - 1) / step * step, 256u);
        WGPUTexture bigger = nat_texture_of(c.width, c.height, layers, WGPUTextureFormat_RGBA8Unorm, WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopySrc | WGPUTextureUsage_CopyDst);
        if (g_nat_textures[i]) {
            WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(g_device, nullptr);
            WGPUTexelCopyTextureInfo from = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT, to = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
            from.texture = g_nat_textures[i], to.texture = bigger;
            const WGPUExtent3D size{c.width, c.height, g_nat_depth_of[i]};
            wgpuCommandEncoderCopyTextureToTexture(enc, &from, &to, &size);
            WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
            wgpuQueueSubmit(g_queue, 1, &cmd);
            wgpuCommandBufferRelease(cmd);
            wgpuCommandEncoderRelease(enc);
            wgpuTextureViewRelease(g_nat_views[i]);
            wgpuTextureRelease(g_nat_textures[i]);
        }
        g_nat_textures[i] = bigger;
        WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
        vd.dimension = WGPUTextureViewDimension_2DArray;
        g_nat_views[i] = wgpuTextureCreateView(bigger, &vd);
        g_nat_depth_of[i] = layers;
        g_hw_group_old = true;
    }
    for (const NatPut &p : job.nat_puts) {
        const NatClass &c = kNatClasses[p.page];
        WGPUTexelCopyTextureInfo to = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
        to.texture = g_nat_textures[p.page];
        to.origin = {0, 0, p.layer};
        WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
        layout.bytesPerRow = c.width * 4;
        layout.rowsPerImage = c.height;
        const WGPUExtent3D size{c.width, c.height, 1};
        wgpuQueueWriteTexture(g_queue, &to, job.nat_pixels.data() + p.from, static_cast<std::size_t>(c.width) * c.height * 4, &layout, &size);
    }
    job.nat_puts.clear();  // (FRAME RATE draws the same job several times)
}

void nat_group() {
    if (!g_hw_group_old && g_nat_group) return;
    if (g_nat_group) wgpuBindGroupRelease(g_nat_group);
    WGPUBindGroupEntry e[13] = {};
    const WGPUBuffer buffers[3] = {g_params, g_data, g_skinned};
    for (std::uint32_t i = 0; i < 13; ++i) {
        e[i] = WGPU_BIND_GROUP_ENTRY_INIT;
        e[i].binding = i;
        if (i < 3) e[i].buffer = buffers[i], e[i].size = i == 0 ? kParamStride : WGPU_WHOLE_SIZE;
        else if (i < 11) e[i].textureView = g_nat_views[i - 3];
        else e[i].sampler = g_nat_samplers[i - 11];
    }
    WGPUBindGroupDescriptor d = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    d.layout = g_nat_layout;
    d.entryCount = 13;
    d.entries = e;
    g_nat_group = wgpuDeviceCreateBindGroup(g_device, &d);
    skin_group();
    g_hw_group_old = false;
}

// A batch: one pass over the picture, its draws in the game's order.
void nat_encode(WGPUCommandEncoder enc, const HwJob &h) {
    NatTarget &c = nat_target(g_nat_colors, std::size(g_nat_colors), h.fbp, h.width, false, h.height), &z = nat_target(g_nat_depths, std::size(g_nat_depths), h.zbp, h.width, true, h.height);
    nat_group();
    WGPURenderPassColorAttachment color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    color.view = c.view;
    color.loadOp = std::exchange(c.fresh, false) ? WGPULoadOp_Clear : WGPULoadOp_Load;
    color.storeOp = WGPUStoreOp_Store;
    WGPURenderPassDepthStencilAttachment depth = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
    depth.view = z.view;
    depth.depthLoadOp = std::exchange(z.fresh, false) ? WGPULoadOp_Clear : WGPULoadOp_Load;
    depth.depthStoreOp = WGPUStoreOp_Store;
    depth.depthClearValue = 0.0f;
    WGPURenderPassDescriptor rd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rd.colorAttachmentCount = 1;
    rd.colorAttachments = &color;
    rd.depthStencilAttachment = &depth;
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc, &rd);
    const std::uint32_t offset = h.param * kParamStride;
    wgpuRenderPassEncoderSetBindGroup(pass, 0, g_nat_group, 1, &offset);
    wgpuRenderPassEncoderSetViewport(pass, 0.0f, 0.0f, static_cast<float>(h.width), static_cast<float>(h.height), 0.0f, 1.0f);
    if (g_corners) wgpuRenderPassEncoderSetIndexBuffer(pass, g_corners, WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
    WGPURenderPipeline current = nullptr;
    std::uint32_t scissor[2] = {~0u, ~0u};
    const auto span = [&](std::uint32_t state, bool soft, std::uint32_t first, std::uint32_t end, bool skinned) {
        const WGPURenderPipeline p = g_nat_pipelines[nat_pipe(state, soft)];
        if (!p) return;
        if (p != current) wgpuRenderPassEncoderSetPipeline(pass, current = p);
        if (skinned) wgpuRenderPassEncoderDrawIndexed(pass, (end - first) * 3, 1, first * 3, 0, 0);
        else wgpuRenderPassEncoderDraw(pass, (end - first) * 3, 1, first * 3, 0);
        ++g_hw_calls;
    };
    static std::vector<HwSpan> spans;
    static std::vector<HwDraw> group;
    for (std::size_t i = 0; i < h.draws.size();) {
        const HwDraw &d = h.draws[i];
        if (d.scissor[0] != scissor[0] || d.scissor[1] != scissor[1]) {
            std::memcpy(scissor, d.scissor, sizeof scissor);
            const float by = h.samples > 0 ? h.samples : static_cast<float>(g_scale);
            const auto from = [&](std::uint32_t v, std::uint32_t most) { return std::min(static_cast<std::uint32_t>(static_cast<float>(v) * by), most); };
            const auto to = [&](std::uint32_t v, std::uint32_t most) { return std::min(static_cast<std::uint32_t>(std::ceil(static_cast<float>(v + 1) * by)), most); };
            const std::uint32_t x0 = from(scissor[0] & 0xFFFFu, h.width), x1 = to(scissor[0] >> 16, h.width), y0 = from(scissor[1] & 0xFFFFu, h.height), y1 = to(scissor[1] >> 16, h.height);
            wgpuRenderPassEncoderSetScissorRect(pass, x0, y0, x1 > x0 ? x1 - x0 : 0, y1 > y0 ? y1 - y0 : 0);
        }
        if (d.state & kNatInOrder) {
            // As it comes: what can follow in one call does.
            std::uint32_t end = d.first + d.count;
            std::size_t next = i + 1;
            if (d.look == kHwPlain)
                while (next < h.draws.size() && h.draws[next].look == kHwPlain && h.draws[next].state == d.state && h.draws[next].skinned == d.skinned && h.draws[next].first == end && !std::memcmp(h.draws[next].scissor, scissor, sizeof scissor)) end += h.draws[next++].count;
            span(d.state, false, d.first, end, d.skinned);
            if (d.look == kHwSoftEdge) span(d.state, true, d.first, end, d.skinned);
            i = next;
            continue;
        }
        group.clear();
        for (; i < h.draws.size() && h.draws[i].group == d.group; ++i) group.push_back(h.draws[i]);
        const std::uint32_t state = group.front().state;
        for (const bool soft : {false, true}) {
            hw_spans(group, soft, spans);
            for (const HwSpan &s : spans) span(state, soft, s.first, s.end, s.skinned);
        }
    }
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
}

void nat_encode_copy(WGPUCommandEncoder enc, const std::uint32_t *p) {
    const std::uint32_t width = 640 * g_scale;
    NatTarget &a = nat_target(g_nat_colors, std::size(g_nat_colors), p[0], width, false), &b = nat_target(g_nat_colors, std::size(g_nat_colors), p[1], width, false);
    WGPUTexelCopyTextureInfo from = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT, to = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    from.texture = a.texture, to.texture = b.texture;
    from.origin = {p[2] * g_scale, p[3] * g_scale, 0}, to.origin = {p[4] * g_scale, p[5] * g_scale, 0};
    const auto most = [&](std::uint32_t want, std::uint32_t at, std::uint32_t other, std::uint32_t side) { const std::uint32_t o = std::max(at, other) * g_scale; return o < side ? std::min(want * g_scale, side - o) : 0u; };
    const WGPUExtent3D size{most(p[6], p[2], p[4], std::min(a.width, b.width)), most(p[7], p[3], p[5], std::min(a.height, b.height)), 1};
    b.fresh = false;
    if (size.width && size.height) wgpuCommandEncoderCopyTextureToTexture(enc, &from, &to, &size);
}

// ---- The effects (fx.inl) work on the picture and the depth as they are

void nat_view(const FxJob &f) {
    NatTarget &c = nat_target(g_nat_colors, std::size(g_nat_colors), f.fbp, f.width, false), &z = nat_target(g_nat_depths, std::size(g_nat_depths), f.zbp, f.width, true);
    g_hw_color_view = c.view, g_hw_depth_view = z.view;
    g_hw_width = c.width, g_hw_height = c.height;
}

// What the effects made of it, back into the picture.
void nat_put_back(WGPUCommandEncoder enc, const FxJob &f, WGPUTexture done) {
    NatTarget &c = nat_target(g_nat_colors, std::size(g_nat_colors), f.fbp, f.width, false);
    WGPUTexelCopyTextureInfo from = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT, to = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    from.texture = done, to.texture = c.texture;
    from.origin = to.origin = {f.x, f.y, 0};
    const WGPUExtent3D size{std::min(f.large_w ? f.large_w : f.w, c.width - f.x), std::min(f.large_w ? f.large_h : f.h, c.height - f.y), 1};
    wgpuCommandEncoderCopyTextureToTexture(enc, &from, &to, &size);
    c.fresh = false;
    if (!f.large_w || !g_nat_stretch) return;
    // The depth has the small picture's samples: each goes to those of the large one it stands for.
    NatTarget &z = nat_target(g_nat_depths, std::size(g_nat_depths), f.zbp, f.width, true);
    nat_target(&g_nat_small_depth, 1, 0, z.width, true, z.height);
    from = to = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    from.texture = z.texture, to.texture = g_nat_small_depth.texture;
    const WGPUExtent3D all{z.width, z.height, 1};  // (of a depth texture only the whole can be copied)
    wgpuCommandEncoderCopyTextureToTexture(enc, &from, &to, &all);
    if (!g_nat_ratio) g_nat_ratio = make_buffer(16, WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    const float ratio[4] = {f.v[9][0] / static_cast<float>(g_scale)};
    wgpuQueueWriteBuffer(g_queue, g_nat_ratio, 0, ratio, sizeof ratio);
    WGPUBindGroupEntry e[2] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
    e[0].binding = 0, e[0].textureView = g_nat_small_depth.view;
    e[1].binding = 1, e[1].buffer = g_nat_ratio, e[1].size = 16;
    WGPUBindGroupLayout layout = wgpuRenderPipelineGetBindGroupLayout(g_nat_stretch, 1);
    WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bd.layout = layout;
    bd.entryCount = 2;
    bd.entries = e;
    WGPUBindGroup group = wgpuDeviceCreateBindGroup(g_device, &bd);
    wgpuBindGroupLayoutRelease(layout);
    WGPURenderPassDepthStencilAttachment depth = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
    depth.view = z.view;
    depth.depthLoadOp = WGPULoadOp_Load;
    depth.depthStoreOp = WGPUStoreOp_Store;
    WGPURenderPassDescriptor rd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rd.depthStencilAttachment = &depth;
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc, &rd);
    wgpuRenderPassEncoderSetPipeline(pass, g_nat_stretch);
    wgpuRenderPassEncoderSetBindGroup(pass, 1, group, 0, nullptr);
    wgpuRenderPassEncoderSetScissorRect(pass, f.x, f.y, size.width, size.height);
    wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
    wgpuBindGroupRelease(group);
}

// gs.wgsl mend() on the card's own pictures (tween_mend has the numbers). p: 0 the picture, 1 its depth, 10 the other picture.
void nat_encode_mend(WGPUCommandEncoder enc, const std::uint32_t *p, std::uint32_t param) {
    if (!g_nat_mend) return;
    const std::uint32_t width = 640 * g_scale;
    NatTarget &c = nat_target(g_nat_colors, std::size(g_nat_colors), p[0], width, false), &o = nat_target(g_nat_colors, std::size(g_nat_colors), p[10], width, false), &z = nat_target(g_nat_depths, std::size(g_nat_depths), p[1], width, true);
    WGPUBindGroupEntry e[3] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
    e[0].binding = 0, e[0].textureView = z.view;
    e[1].binding = 2, e[1].textureView = o.view;
    e[2].binding = 3, e[2].buffer = g_params, e[2].offset = static_cast<std::uint64_t>(param) * kParamStride, e[2].size = kParamStride;
    WGPUBindGroupLayout layout = wgpuRenderPipelineGetBindGroupLayout(g_nat_mend, 1);
    WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bd.layout = layout;
    bd.entryCount = 3;
    bd.entries = e;
    WGPUBindGroup group = wgpuDeviceCreateBindGroup(g_device, &bd);
    wgpuBindGroupLayoutRelease(layout);
    WGPURenderPassColorAttachment color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    color.view = c.view;
    color.loadOp = WGPULoadOp_Load;
    color.storeOp = WGPUStoreOp_Store;
    WGPURenderPassDescriptor rd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rd.colorAttachmentCount = 1;
    rd.colorAttachments = &color;
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc, &rd);
    wgpuRenderPassEncoderSetPipeline(pass, g_nat_mend);
    wgpuRenderPassEncoderSetBindGroup(pass, 1, group, 0, nullptr);
    const std::uint32_t x = std::min(p[6] & 0xFFFFu, c.width), y = std::min(p[6] >> 16, c.height);
    wgpuRenderPassEncoderSetScissorRect(pass, x, y, std::min(p[7] & 0xFFFFu, c.width - x), std::min(p[7] >> 16, c.height - y));
    wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
    wgpuBindGroupRelease(group);
}

// ---- To the screen, and back into the computer's memory

WGPUBindGroupLayout g_nat_blit_layout = nullptr;
WGPUBindGroup g_nat_blit_group = nullptr;
WGPUTextureView g_nat_blit_before = nullptr;
NatTarget g_nat_before;  // the picture shown last, for the console's way of showing two at once

// The blit's parameters 2 and 3 say where in a picture (blit.wgsl, native): x | y << 12, and bit 31: each row twice.
std::uint32_t nat_shown(const DisplaySource &src) { return src.dbx * g_scale | src.dby * g_scale << 12 | (src.halved ? 1u << 31 : 0u); }

void nat_show(const Job &job) {
    if (!g_nat_blit_layout) return;
    NatTarget &t = nat_target(g_nat_colors, std::size(g_nat_colors), job.nat_shown, 640 * g_scale, false);
    nat_target(&g_nat_before, 1, 0, t.width, false, t.height);
    if (g_nat_blit_view == t.view && g_nat_blit_before == g_nat_before.view && g_nat_blit_group) return void(g_blit_group = g_nat_blit_group);
    if (g_nat_blit_group) wgpuBindGroupRelease(g_nat_blit_group);
    WGPUBindGroupEntry e[4] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
    e[0].binding = 0, e[0].textureView = t.view;
    e[1].binding = 1, e[1].buffer = g_blit_params, e[1].size = 32;
    e[2].binding = 2, e[2].buffer = g_overlay, e[2].size = WGPU_WHOLE_SIZE;
    e[3].binding = 4, e[3].textureView = g_nat_before.view;
    WGPUBindGroupDescriptor d = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    d.layout = g_nat_blit_layout;
    d.entryCount = 4;
    d.entries = e;
    g_blit_group = g_nat_blit_group = wgpuDeviceCreateBindGroup(g_device, &d);
    g_nat_blit_view = t.view, g_nat_blit_before = g_nat_before.view;
}

void nat_keep(WGPUCommandEncoder enc, const Job &job) {
    NatTarget &t = nat_target(g_nat_colors, std::size(g_nat_colors), job.nat_shown, 640 * g_scale, false);
    if (g_nat_before.width != t.width || g_nat_before.height != t.height) return;
    WGPUTexelCopyTextureInfo from = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT, to = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    from.texture = t.texture, to.texture = g_nat_before.texture;
    const WGPUExtent3D size{t.width, t.height, 1};
    g_nat_before.fresh = false;
    wgpuCommandEncoderCopyTextureToTexture(enc, &from, &to, &size);
}

// blit.wgsl with the picture as a texture in the place of numbers in a buffer.
std::string nat_blit_source() {
    std::string s = kBlitShader;
    const auto put = [&](const std::string &from, const std::string &to) {
        const std::size_t at = s.find(from);
        if (at != std::string::npos) s.replace(at, from.size(), to);
        else std::fprintf(stderr, "[native] blit.wgsl has changed: %s\n", from.c_str());
    };
    put("var<storage, read> pixels: array<u32>;", "var picture: texture_2d<f32>;\n@group(0) @binding(4) var before: texture_2d<f32>;");
    put("return unpack4x8unorm(pixels[base + cy * blit.width + cx]);",
        "let at = vec2<i32>(i32(cx + (base & 0xFFFu)), i32((cy >> (base >> 31u)) + ((base >> 12u) & 0xFFFu)));\n"
        "    if ((base & 0x40000000u) != 0u) { return textureLoad(before, at, 0); }\n"
        "    return textureLoad(picture, at, 0);");
    return s;
}

// A whole picture, as it is on the card.
void nat_fetch(std::uint32_t block, std::vector<std::uint32_t> &out, std::uint32_t &width) {
    drain();
    NatTarget &t = nat_target(g_nat_colors, std::size(g_nat_colors), block, 640 * g_scale, false);
    width = t.width;
    const std::uint32_t row = (width * 4 + 255u) & ~255u, rows = t.height;
    WGPUBuffer buffer = make_buffer(static_cast<std::uint64_t>(row) * rows, WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst);
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(g_device, nullptr);
    WGPUTexelCopyTextureInfo from = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    from.texture = t.texture;
    WGPUTexelCopyBufferInfo to = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    to.buffer = buffer;
    to.layout.bytesPerRow = row;
    to.layout.rowsPerImage = rows;
    const WGPUExtent3D size{width, rows, 1};
    wgpuCommandEncoderCopyTextureToBuffer(enc, &from, &to, &size);
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
    wgpuQueueSubmit(g_queue, 1, &cmd);
    wgpuCommandBufferRelease(cmd);
    wgpuCommandEncoderRelease(enc);
    std::vector<std::uint32_t> wide(static_cast<std::size_t>(row / 4) * rows);
    read_back(buffer, wide.size() * 4, wide.data());
    wgpuBufferRelease(buffer);
    out.resize(static_cast<std::size_t>(width) * rows);
    for (std::uint32_t y = 0; y < rows; ++y) std::memcpy(out.data() + static_cast<std::size_t>(y) * width, wide.data() + static_cast<std::size_t>(y) * (row / 4), width * 4);
}

// A film's second picture lies behind the game's two: nothing is ever drawn there, it is only sent and shown.
void nat_before_shown(const DisplaySource &src) {
    static std::uint64_t writes = 0;
    if (src.fbp < 0x1180u || writes == g_nat_writes) return;
    writes = g_nat_writes;
    nat_need_all();
    nat_fill(src.fbp, src.fbw, src.psm, src.dbx, src.dby, src.width, src.halved ? src.height / 2 : src.height);
}

bool nat_display(const DisplaySource &src, std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height) {
    nat_before_shown(src);
    flush_all();
    if (g_tween) tween_close();
    submit();
    std::vector<std::uint32_t> whole;
    std::uint32_t w = 0;
    nat_fetch(src.fbp, whole, w);
    width = src.width * g_scale, height = src.height * g_scale;
    rgba.assign(static_cast<std::size_t>(width) * height, 0xFF000000u);
    for (std::uint32_t y = 0; y < height; ++y) {
        const std::uint32_t from = (src.halved ? y / 2 : y) + src.dby * g_scale;
        if (from >= whole.size() / w) break;
        for (std::uint32_t x = 0; x < width && x + src.dbx * g_scale < w; ++x) rgba[static_cast<std::size_t>(y) * width + x] = whole[static_cast<std::size_t>(from) * w + x + src.dbx * g_scale] | 0xFF000000u;
    }
    return true;
}

// The pictures back into the console's memory: for a saved state, or if the game asks.
void nat_download() {
    flush_all();
    nat_need_all();
    submit();
    for (const std::uint32_t block : {0u, 0x8C0u}) {
        std::vector<std::uint32_t> whole;
        std::uint32_t w = 0;
        nat_fetch(block, whole, w);
        for (std::uint32_t y = 0; y < 224; ++y)
            for (std::uint32_t x = 0; x < 640; ++x) write_pixel(PSMCT32, block, 10, x, y, whole[static_cast<std::size_t>(y * g_scale) * w + x * g_scale]);
    }
}

// All of the console's memory has new contents: what was sent before is no longer there.
void nat_forget() {
    for (NatParcel &p : g_nat_parcels) p.blocks = 0;
    std::memset(g_nat_holder, 0, sizeof g_nat_holder);
    for (std::uint32_t &p : g_nat_pages) p = static_cast<std::uint32_t>(g_nat_writes);
}

// The console's memory is another (a loaded state, a reset).
void nat_memory_new() {
    flush_all();
    ++g_nat_writes;
    ++g_setup_generation;
    nat_forget();
    for (std::uint32_t &b : g_nat_blocks) b = static_cast<std::uint32_t>(g_nat_writes);
    for (const std::uint32_t block : {0u, 0x8C0u}) nat_fill(block, 10, PSMCT32, 0, 0, 640, 224);
    flush_all();
    submit();
}
