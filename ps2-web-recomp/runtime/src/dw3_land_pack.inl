// The land's packets and the land's things. Part of dw3_land.cpp.
//
// 0x179100 turns a list of stretches (0x17F140) into packets for VIF1: a strip of corners for up to 32 squares, one or two
// textures each, the squares' picture places and colours looked up in tables. Here the same words are put together in memory of
// our own and then copied to where the game would have written them.
// 0x17DC10, 0x17E300 and 0x17E5C0 go through the things that stand on the land and put the eight corners of each one's box through
// the two matrices (0x17F100, 0x17EE20, 0x17ED40, 0x17EF00: patch_elf.py LAND_BOX_*); here in one go.

namespace {
std::uint32_t g_gp = 0;  // the game's global pointer

struct Wrap {
    std::uint32_t u = 0, v = 0, du = 0, dv = 0;
    std::int32_t most = 0;
};
struct Strip {  // to be filled in: most of that is waiting for tables in memory, so the helpers take part
    std::uint32_t at, over, under, textures;
    std::int32_t n;
    Wrap w[2];
};

struct Packer {
    std::vector<Strip> jobs;
    std::vector<std::uint32_t> room;  // `used` words of it are written
    std::uint32_t used = 0;
    std::uint32_t base = 0;  // where out[0] goes
    std::uint32_t count = 0, at = 0, tag = 0, head = 0, strips = 0, pad = 0, open = 0;  // 0x365200, 04, 08 (an address), 10 (an address), 14, 18, 1C
    std::uint32_t squares = 0;

    std::uint32_t here() const { return base + used * 4u; }
    std::uint32_t &word(std::uint32_t a) { return room[(a - base) / 4u]; }
    void put(std::uint32_t v) { room[used++] = v; }
    void need(std::uint32_t words) {
        if (used + words > room.size()) room.resize(room.size() + std::max<std::size_t>(words, 65536));
    }

    // 0x1795C0: the end of what goes to the vector unit at once.
    void close() {
        const std::int32_t words = 4 - static_cast<std::int32_t>(pad);
        for (std::int32_t i = 1; i < words; ++i) put(0);
        const bool two = open & 2u;
        put(two ? 0x14000000u : 0x14000450u);
        word(head) |= 0x8000u;
        std::int32_t bytes = static_cast<std::int32_t>(here() - tag);
        if (bytes < 0) bytes += 15;
        word(tag) = (static_cast<std::uint32_t>(bytes >> 4) - 1u) | 0x10000000u;
        word(tag + 4) = 0;
        word(tag + 8) = 0;
        word(tag + 12) = (two ? 10u : 5u) | 0x6C018000u;
        word(tag + 16) = strips;
        word(tag + 20) = kSide;
        word(tag + 24) = count >> 1;
        word(tag + 28) = 0;
        count = at = open = 0;
    }

    // 0x179760: a texture.
    void texture(std::uint32_t number) {
        const std::uint32_t t = ld32(0x002D05B4u) + number * 0x50u;
        put(0x10000006u), put(0), put(0), put(0), put(0), put(0), put(0);
        put(at | 0x6C058000u);
        for (const std::uint32_t row : {0u, 2u, 4u, 1u, 3u})
            for (std::uint32_t k = 0; k < 4; ++k) put(ld32(t + row * 16u + k * 4u) & (row || k ? ~0u : 0x7FFFu));
        at += 5, count += 5;
    }
};

// 0x17A3F0: where in its texture a square begins. False: a number this does not expect.
bool wrap(std::int32_t x, std::int32_t z, std::uint32_t kind, bool none, Wrap &w) {
    const auto word = [&](std::uint32_t k) { return static_cast<std::int32_t>(ld32(kind + k)); };
    w.most = word(0x18);
    if (none) {
        w.u = w.v = w.du = w.dv = 0;
        return true;
    }
    const auto place = [](std::int32_t at, std::int32_t every, std::int32_t room) {
        at -= every * (at / every);
        if (at < 0) at += every;
        if (room < 0) ++room;
        room >>= 1;
        return at - (every <= room ? every * (room / every) : every);
    };
    x -= word(8);
    z -= word(0xC);
    const bool turned = word(4) & 2;
    const std::int32_t a = word(0x10), b = word(0x14);
    if (a <= 0 || b <= 0) return false;
    w.du = ld32(kind + 0x20), w.dv = ld32(kind + 0x24);
    const auto times = [](std::int32_t n, std::uint32_t f) { return fp::mul(fp::cvt_s_w(static_cast<std::uint32_t>(n)), f); };
    if (!turned) {
        w.u = times(place(x, a, word(0x18)), w.du), w.v = times(place(z, b, word(0x1C)), w.dv);
        w.dv = 0;
    } else {
        w.u = times(place(z, a, word(0x1C)), w.du), w.v = times(place(x, b, word(0x18)), w.dv);
        w.du = 0;
    }
    return true;
}

void fill(std::uint32_t *words, const Strip &job) {
    const std::uint32_t places = ld32(g_gp - 31688u), colours = ld32(g_gp - 31692u), textures = job.textures;
    const std::int32_t n = job.n;
    const Wrap *const w = job.w;
    std::uint32_t over = job.over, under = job.under;
    const auto at = [](std::uint32_t a) { return reinterpret_cast<const __m128i *>(g_ram + a); };  // (pack() has looked at where the tables are)
    const auto pair = [](std::uint32_t u, std::uint32_t v) { return _mm_setr_epi32(static_cast<int>(u), static_cast<int>(v), static_cast<int>(u), static_cast<int>(v)); };
    __m128i uv[2] = {pair(w[0].u, w[0].v), pair(w[1].u, w[1].v)};
    const __m128i step[2] = {pair(w[0].du, w[0].dv), pair(w[1].du, w[1].dv)}, nought = _mm_setzero_si128(), low = _mm_setr_epi32(-1, 0, 0, 0), high = _mm_setr_epi32(0, 0, -1, 0);
    std::uint32_t tile[2] = {}, colour = 0, half = 0;
    auto *to = reinterpret_cast<__m128i *>(words + job.at);
    for (std::int32_t i = 0; i <= n; ++i, over += 24u, under += 24u) {
        if (i == n) {
            half = 2;
        } else {
            const std::uint32_t number = ld32(over + 8u);
            tile[0] = places + (number & 0x3FFFu) * 32u;
            tile[1] = places + (number >> 16 & 0x3FFFu) * 32u;
            colour = over + 16u;
        }
        // Both ends of the line across the strip: where in the texture, the height between, the colour.
        const __m128i first = op<fp4::Op::add>(nought, uv[0], _mm_loadu_si128(at(tile[0] + half * 8u))), last = _mm_srli_si128(first, 8);
        const std::uint32_t colour_a = colours + ld16(colour + half * 2u) * 16u, colour_b = colours + ld16(colour + half * 2u + 2u) * 16u;
        const auto line = [&](__m128i place, std::uint32_t height) {
            return _mm_or_si128(_mm_or_si128(_mm_and_si128(place, low), _mm_slli_si128(_mm_cvtsi32_si128(static_cast<int>(height)), 4)), _mm_and_si128(_mm_slli_si128(place, 4), high));
        };
        __m128i second = nought;
        if (textures == 2) second = op<fp4::Op::add>(nought, uv[1], _mm_loadu_si128(at(tile[1] + half * 8u)));
        _mm_storeu_si128(to++, line(first, ld32(over)));
        if (textures == 2) _mm_storeu_si128(to++, _mm_move_epi64(second));
        _mm_storeu_si128(to++, _mm_loadu_si128(at(colour_a)));
        _mm_storeu_si128(to++, line(last, ld32(under)));
        if (textures == 2) _mm_storeu_si128(to++, _mm_srli_si128(second, 8));
        _mm_storeu_si128(to++, _mm_loadu_si128(at(colour_b)));
        if (i < n - 1)
            for (std::uint32_t k = 0; k < textures; ++k) uv[k] = op<fp4::Op::add>(nought, uv[k], step[k]);
    }
}

// 0x179830 (one texture) and 0x178D70 (two): a strip of n squares. Returns where the next one begins.
std::uint32_t strip(Packer &p, std::uint32_t over, std::uint32_t under, std::uint32_t x, std::uint32_t z, std::int32_t n, const Wrap *w, std::uint32_t textures) {
    const std::uint32_t corners = static_cast<std::uint32_t>((n - 1) * 2 + 4), rows = corners * (textures + 1) + textures + 1;
    p.put(p.at | 0x8000u | rows << 16 | 0x6C000000u);
    for (std::uint32_t k = 0; k < textures; ++k) {
        const std::uint32_t from = textures == 2 ? 0x002C96F0u + k * 16u : 0x002C96D0u;
        if (k + 1 == textures) p.head = p.here();
        p.put(ld32(from) + corners);
        for (std::uint32_t i = 1; i < 4; ++i) p.put(ld32(from + i * 4u));
    }
    p.put(x), p.put(kSide), p.put(z), p.put(0x3F800000u);
    p.jobs.push_back({p.used, over, under, textures, n, {w[0], w[1]}});
    p.used += static_cast<std::uint32_t>(n + 1) * (textures + 1) * 8u;
    for (std::int32_t i = 0; i <= n; ++i) x = fp::add(x, kSide);
    p.at += rows;
    p.count += textures == 2 ? (corners * 3u + 1u) * 2u : corners * 3u + 1u;
    ++p.strips;
    p.pad = (p.pad + 1u) & 3u;
    p.squares += static_cast<std::uint32_t>(n);
    return fp::sub(x, kSide);
}

bool pack(Packer &p, std::uint32_t packet, std::uint32_t list, std::int32_t one, std::int32_t two) {
    const Rounding rounding;
    p.used = 0;
    p.jobs.clear();
    for (const std::uint32_t table : {ld32(g_gp - 31688u), ld32(g_gp - 31692u), ld32(0x002D05BCu)})  // (the biggest, colours, has 65,536 of 16 bytes)
        if (table < 0x00100000u || table > kRamSize - 0x00200000u) return false;
    p.base = ld32(packet);
    p.count = p.at = p.open = p.squares = 0;
    p.tag = ld32(0x00365208u), p.head = ld32(0x00365210u), p.strips = ld32(0x00365214u), p.pad = ld32(0x00365218u);
    if (p.base & 15u) return false;
    std::uint32_t had = ~0u;
    std::int32_t room = one;
    for (std::uint32_t steps = 0; list; list = ld32(list + 12u)) {
        std::uint32_t x = ld32(list + 24u), over = ld32(list), under = ld32(list + 4u);
        const std::uint32_t z = ld32(list + 28u);
        std::int32_t column = static_cast<std::int32_t>(ld32(list + 16u)), left = static_cast<std::int32_t>(ld32(list + 8u));
        const auto row = static_cast<std::int32_t>(ld32(list + 20u));
        for (;;) {
            if (++steps > 20000u || p.used > (4u << 20)) return false;
            p.need(4096);
            const std::uint32_t make = ld32(over + 4u), kinds = ld32(0x002D05ACu);
            const bool double_ = (make & 0x0FFF0000u) || (ld32(over + 8u) & 0xFFFF0000u);
            const std::uint32_t a = kinds + (make & 0x7Fu) * 40u, b = kinds + (make >> 16 & 0x7Fu) * 40u;
            const std::uint32_t name = double_ ? ld32(a) + (ld32(b) << 16) : ld32(a);
            if (had != name || !(p.open & (double_ ? 2u : 1u))) {
                if (p.open) p.close();
                p.texture(ld32(a));
                if (double_) p.texture(ld32(b));
                had = name;
                room = double_ ? two : one;
            }
            Wrap w[2];
            if (!wrap(column, row, a, make & 0x800u, w[0]) || (double_ && !wrap(column, row, b, make & 0x08000000u, w[1]))) return false;
            std::int32_t most = double_ ? std::min(w[0].most, w[1].most) : w[0].most;
            most = std::min(most, room);
            const std::int32_t n = std::min(left, most - 1);
            if (n < 1 || n > 64) return false;
            if (!p.open) {
                p.tag = p.here();
                for (int k = 0; k < 8; ++k) p.put(0);
                p.open = double_ ? 2u : 1u;
                p.pad = p.strips = 0;
                ++p.at;
            }
            x = strip(p, over, under, x, z, n, w, double_ ? 2u : 1u);
            // How many more squares the vector unit has room for.
            room = double_ ? (198 - static_cast<std::int32_t>(p.count)) / 6 : (199 - static_cast<std::int32_t>(p.count)) / 3;
            room = room < 4 ? -1 : ((room - 4) >> 1) + 2;
            if (room < 1) p.close(), room = double_ ? two : one;
            left -= n;
            if (left < 1) break;
            column += n;
            over += static_cast<std::uint32_t>(n) * 24u, under += static_cast<std::uint32_t>(n) * 24u;
        }
    }
    p.need(16);
    if (p.open) p.close();
    if (p.squares > 400 && parallel::thread_count() > 1) {
        static Packer *now;
        now = &p;
        static parallel::Batch b;
        parallel::start_batch(b, g_cpu);
        b.count = static_cast<std::uint32_t>(p.jobs.size());
        b.each = [](std::uint32_t k) {
            const Rounding its_own;
            fill(now->room.data(), now->jobs[k]);
        };
        parallel::run_on_all(b);
    } else {
        for (const Strip &job : p.jobs) fill(p.room.data(), job);
    }
    return true;
}

// The game's own code from the hook `at`, on a Cpu of its own; its v0.
Cpu &original(const Cpu &c, std::uint32_t at) {
    static Cpu w;
    w = c;
    w.budget = 0x40000000;
    set32(w.r[31], kSentinel);
    w.pc = at;
    g_original = true;
    while (w.pc != kSentinel) {
        if (w.pc & kUnwind) halt("the land's check left the translated code");
        dispatch(w, 0, 0);
    }
    g_original = false;
    return w;
}

bool packets(Cpu &c, bool checking) {
    static Packer p;
    const std::uint32_t packet = c.r[4].w[0], list = c.r[5].w[0];
    g_gp = c.r[28].w[0];
    const std::uint32_t kind = ld32(packet) >> 28;
    if ((kind != 0 && kind != 2 && kind != 3) || !pack(p, packet, list, static_cast<std::int32_t>(c.r[6].w[0]), static_cast<std::int32_t>(c.r[7].w[0]))) return false;
    const std::uint32_t last[7] = {p.count, p.at, p.tag, p.head, p.strips, p.pad, p.open};
    static constexpr std::uint32_t kLast[7] = {0x00365200u, 0x00365204u, 0x00365208u, 0x00365210u, 0x00365214u, 0x00365218u, 0x0036521Cu};
    const std::uint32_t to = p.base & 0x0FFFFFFFu, size = p.used * 4u;
    const std::uint32_t takes = p.used * 45u / 8u;  // (measured against the game's own)
    if (checking) {
        static std::uint64_t passes = 0, wrong = 0, words = 0, theirs = 0, mine = 0;
        const Cpu &w = original(c, kPackBreak);
        std::uint64_t off = ld32(packet) != p.here();
        for (std::uint32_t k = 0; k < 7; ++k) off += ld32(kLast[k]) != last[k];
        std::uint32_t first = ~0u;
        for (std::uint32_t i = 0; i < p.used; ++i)
            if (ld32(to + i * 4u) != p.room[i]) ++off, first = std::min(first, i);
        if (off && ++wrong <= 6)
            std::fprintf(stderr, "[land-check] packets: %llu of %u words differ, the first at %u: %08X, here %08X; end %08X, here %08X\n", static_cast<unsigned long long>(off), p.used, first, first == ~0u ? 0u : ld32(to + first * 4u),
                         first == ~0u ? 0u : p.room[first], ld32(packet), p.here());
        words += p.used, theirs += static_cast<std::uint64_t>(0x40000000 - w.budget), mine += takes;
        if (++passes % 100 == 0) std::fprintf(stderr, "[land-check] packets: %llu passes, %llu differ, %llu words; the game's %llu cycles, here %llu\n", static_cast<unsigned long long>(passes), static_cast<unsigned long long>(wrong), static_cast<unsigned long long>(words), static_cast<unsigned long long>(theirs / passes), static_cast<unsigned long long>(mine / passes));
    }
    for (std::uint32_t a = to & ~((1u << kRefPageShift) - 1u); a < to + size; a += 1u << kRefPageShift)
        if (g_ref_epoch[a >> kRefPageShift] > g_ref_done_seen) ref_write_wait(a);
    std::memcpy(g_ram + to, p.room.data(), size);
    st32(packet, p.here());
    for (std::uint32_t k = 0; k < 7; ++k) st32(kLast[k], last[k]);
    c.budget -= static_cast<std::int32_t>(takes);
    return true;
}

// ---- The boxes

// The eight corners of a box, which of them are outside which edge (6 bits each, as the game packs them), by either matrix.
struct Spread {
    std::uint32_t from[16] = {};
    __m128i m[16];
};
void corners_of(std::uint32_t low, std::uint32_t high, std::uint64_t (&out)[2], bool both) {
    const Rounding rounding;
    static Spread spread[2];
    const __m128i one = all(0x3F800000u), nought = _mm_setzero_si128();
    const __m128i a = op<fp4::Op::mul>(nought, _mm_loadu_si128(reinterpret_cast<const __m128i *>(g_ram + (low & (kRamSize - 16)))), one);
    const __m128i b = op<fp4::Op::mul>(nought, _mm_loadu_si128(reinterpret_cast<const __m128i *>(g_ram + (high & (kRamSize - 16)))), one);
    const auto blend = [](__m128i p, __m128i q, __m128i mask) { return _mm_or_si128(_mm_andnot_si128(mask, p), _mm_and_si128(mask, q)); };
    const __m128i x = blend(_mm_shuffle_epi32(a, 0x00), _mm_shuffle_epi32(b, 0x00), _mm_setr_epi32(0, -1, -1, 0)), z = blend(_mm_shuffle_epi32(a, 0xAA), _mm_shuffle_epi32(b, 0xAA), _mm_setr_epi32(0, 0, -1, -1));
    const __m128i y[2] = {_mm_shuffle_epi32(a, 0x55), _mm_shuffle_epi32(b, 0x55)};
    out[0] = out[1] = 0;
    for (std::uint32_t k = 0; k < 2; ++k) {
        if (k && !both && !out[0]) return;
        Spread &s = spread[k];
        const std::uint8_t *const now = g_ram + (k ? 0x003693C0u : 0x00369400u);
        if (std::memcmp(now, s.from, 64) != 0) {
            std::memcpy(s.from, now, 64);
            for (std::uint32_t i = 0; i < 16; ++i) s.m[i] = all(s.from[i]);
        }
        __m128i flat[4];  // (x and z are the same for the upper four and the lower)
        for (std::uint32_t n = 0; n < 4; ++n) flat[n] = op<fp4::Op::mul>(nought, s.m[n], x);
        for (std::uint32_t half = 0; half < 2; ++half) {
            __m128i v[4];
            for (std::uint32_t n = 0; n < 4; ++n) {
                __m128i acc = op<fp4::Op::madd>(flat[n], s.m[4 + n], y[half]);
                acc = op<fp4::Op::madd>(acc, s.m[8 + n], z);
                v[n] = op<fp4::Op::madd>(acc, s.m[12 + n], one);
            }
            const __m128i w = _mm_and_si128(v[3], _mm_set1_epi32(0x7FFFFFFF)), less = _mm_sub_epi32(nought, w);
            __m128i sides = nought;
            for (std::uint32_t n = 0; n < 3; ++n) {
                const __m128i at = key(v[n]);
                sides = _mm_or_si128(sides, _mm_and_si128(_mm_cmpgt_epi32(at, w), _mm_set1_epi32(1 << (n * 2))));
                sides = _mm_or_si128(sides, _mm_and_si128(_mm_cmplt_epi32(at, less), _mm_set1_epi32(2 << (n * 2))));
            }
            alignas(16) std::uint32_t o[4];
            _mm_store_si128(reinterpret_cast<__m128i *>(o), sides);
            out[k] = out[k] << 24 | (o[0] << 18 | o[1] << 12 | o[2] << 6 | o[3]);
        }
    }
}

// 0x17EF00: 0 not in view, 0x8000 in view, 0x4000 in view and to be cut.
std::uint32_t box_seen(std::uint64_t edges, std::uint64_t wide, std::uint32_t flags) {
    constexpr std::uint64_t kEach = 0x041041041041ull;  // one edge, all eight corners
    for (std::uint32_t k = 0; k < 6; ++k)
        if ((edges & kEach << k) == kEach << k) return 0;
    bool cut = false;
    for (const std::uint32_t k : {5u, 0u, 1u, 2u, 3u}) cut = cut || ((edges & kEach << k) && (wide & kEach << k));
    return cut && !(flags & 4u) ? 0x4000u : 0x8000u;
}

void box(Cpu &c, bool first, std::uint32_t pc, bool checking) {
    std::uint64_t out[2];
    corners_of(c.r[4].w[0], c.r[5].w[0], out, checking);
    const std::uint32_t flags = first ? ld32(c.r[19].w[0] + 0x90u) : 0u, seen_ = box_seen(out[0], out[1], flags);
    if (checking) {
        static std::uint64_t asked = 0, wrong = 0;
        static Cpu w;
        w = c;
        w.budget = 0x40000000;
        std::uint64_t theirs[2];
        const auto call = [](std::uint32_t fn) {
            set32(w.r[31], kSentinel);
            w.pc = fn;
            while (w.pc != kSentinel) {
                if (w.pc & kUnwind) halt("the land's check left the translated code");
                dispatch(w, 0, 0);
            }
            return w.r[2].d[0];
        };
        call(0x0017F100u);
        theirs[0] = call(0x0017EE20u), theirs[1] = call(0x0017ED40u);
        w.r[4].d[0] = theirs[0], w.r[5].d[0] = theirs[1];
        w.r[6].sd[0] = static_cast<std::int32_t>(flags);
        const auto said = static_cast<std::uint32_t>(call(0x0017EF00u));
        if ((said != seen_ || theirs[0] != out[0] || theirs[1] != out[1]) && ++wrong <= 6)
            std::fprintf(stderr, "[land-check] a box: %llX %llX %X, here %llX %llX %X (flags %X)\n", static_cast<unsigned long long>(theirs[0]), static_cast<unsigned long long>(theirs[1]), said, static_cast<unsigned long long>(out[0]), static_cast<unsigned long long>(out[1]), seen_, flags);
        if (++asked % 10000 == 0) std::fprintf(stderr, "[land-check] boxes: %llu, %llu differ; %lld cycles each\n", static_cast<unsigned long long>(asked), static_cast<unsigned long long>(wrong), static_cast<long long>(0x40000000 - w.budget));
    }
    (void)pc;
    c.r[2].d[0] = seen_;
    c.budget -= 180;
}
}
