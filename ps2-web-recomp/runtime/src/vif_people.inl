// People in one message (vif.hpp PeopleList). Part of vif.cpp.
//
// PS2_PEOPLE=0: tag by tag through the DMA, as everything else. PS2_PEOPLE_CHECK=1: the emulation thread goes through every
// segment the old way as well and compares VIF1's registers, and the game's packet with the pieces. PS2_PEOPLE_LOG=1: how much is taken.

std::uint32_t g_people_waiting = 0;

namespace {
std::vector<std::unique_ptr<PeopleList>> g_lists;
constexpr std::uint32_t kUseTable = 2048;  // a thread's (a power of two)

bool people_log() {
    static const bool log = std::getenv("PS2_PEOPLE_LOG") != nullptr;
    return log;
}
std::atomic<std::uint32_t> g_people_odd{0};  // the command, or the kind of tag, that kept the last piece from it

// Writing more than it skips, an UNPACK's length depends on the cycle register: not in here.
bool plain_cycle(std::uint32_t cycle) { return ((cycle >> 8) & 0xFFu) <= (cycle & 0xFFu); }

void then(Effect &a, const Effect &b) {
    if (!b.any) return;
    if (b.runs) {
        a.knows_itop = b.knows_itop || a.sets_itops;
        a.itop = b.knows_itop ? b.itop : a.itops;
        a.runs += b.runs;
    }
    if (b.sets_itops) a.sets_itops = true, a.itops = b.itops;
    if (b.sets_cycle) a.sets_cycle = true, a.cycle = b.cycle;
    a.unpacks = a.unpacks || b.unpacks;
    a.code = b.code;
    a.any = true;
}

// Packets straight to the drawing (DIRECT): nothing in them may be for the emulation thread (gif::scan_signals).
struct Quiet {
    std::uint32_t skip = 0, left = 0, reg = 0, nreg = 0;  // quadwords to pass over; or values of a tag with A+D among its registers
    std::uint64_t regs = 0;
    bool idle() const { return !skip && !left; }
    bool feed(const std::uint32_t *words, std::uint32_t qwc) {
        for (std::uint32_t i = 0; i < qwc;) {
            const std::uint32_t *q = words + static_cast<std::size_t>(i) * 4;
            if (skip) {
                const std::uint32_t n = std::min(skip, qwc - i);
                skip -= n, i += n;
            } else if (left) {
                const std::uint32_t to = q[2] & 0xFFu;
                if (((regs >> (reg * 4)) & 0xFu) == 0xEu && to >= 0x50 && to <= 0x62) return false;
                if (++reg >= nreg) reg = 0;
                --left, ++i;
            } else {
                const std::uint32_t loops = q[0] & 0x7FFFu, flg = (q[1] >> 26) & 3u;
                nreg = q[1] >> 28 ? q[1] >> 28 : 16u;
                regs = q[2] | static_cast<std::uint64_t>(q[3]) << 32;
                reg = 0;
                bool address = false;
                for (std::uint32_t r = 0; r < nreg; ++r) address = address || ((regs >> (r * 4)) & 0xFu) == 0xEu;
                if (flg == 0) (address ? left : skip) = loops * nreg;
                else skip = flg == 1 ? (loops * nreg + 1) / 2 : loops;
                ++i;
            }
        }
        return true;
    }
};

// VIF code, as it comes in pieces: `need` words of the last command's data are still to come.
struct Need {
    std::uint32_t words = 0;
    bool direct = false;
    Quiet quiet;
};
bool look_words(Effect &e, Need &to_come, const std::uint32_t *words, std::uint32_t count) {
    std::uint32_t &need = to_come.words;
    Unit u;
    u.cycle = 0x0101u;  // (plain_cycle: all of them give the same lengths)
    for (std::uint32_t i = 0; i < count;) {
        if (need) {
            const std::uint32_t n = std::min(need, count - i);
            if (to_come.direct && ((n & 3u) || !to_come.quiet.feed(words + i, n / 4))) return false;
            i += n;
            need -= n;
            if (to_come.direct && !need) {
                to_come.direct = false;
                if (!to_come.quiet.idle()) return false;
            }
            continue;
        }
        const std::uint32_t cmd = words[i++], op = (cmd >> 24) & 0x7Fu, imm = cmd & 0xFFFFu;
        bool known = !(cmd & 0x80000000u);
        switch (op) {
        case 0x00: case 0x10: case 0x11: case 0x13: break;
        case 0x01:
            known = known && plain_cycle(imm);
            e.sets_cycle = true, e.cycle = imm;
            break;
        case 0x04: e.sets_itops = true, e.itops = imm & 0x3FFu; break;
        case 0x14: case 0x15:
            ++e.runs;
            e.knows_itop = e.sets_itops, e.itop = e.itops;
            break;
        case 0x50: case 0x51:
            need = data_words(u, cmd);
            to_come.direct = true, to_come.quiet = Quiet{};
            break;
        default:
            if ((op & 0x60u) != 0x60u) known = false;
            else need = data_words(u, cmd), e.unpacks = true;
        }
        if (!known) {
            g_people_odd.store(cmd, std::memory_order_relaxed);
            return false;
        }
        e.any = true;
        e.code = cmd;
    }
    return true;
}

// What the thread knows of the block already, or finds out.
const PeopleList::Use &use_of(PeopleList::Own &own, std::uint32_t address, std::uint32_t qwc) {
    if (own.table.size() != kUseTable) own.table.assign(kUseTable, 0);
    for (std::uint32_t at = ((address >> 4) * 0x9E3779B1u ^ qwc * 0x85EBCA6Bu) >> 21;; at = (at + 1) & (kUseTable - 1)) {
        std::uint32_t &entry = own.table[at];
        if (entry) {
            const PeopleList::Use &u = own.uses[entry - 1];
            if (u.address == address && u.qwc == qwc) return u;
            continue;
        }
        PeopleList::Use u;
        u.address = address, u.qwc = qwc;
        Need need;
        u.plain = qwc >= 8 && look_words(u.effect, need, reinterpret_cast<const std::uint32_t *>(g_ram + address), qwc * 4) && !need.words;
        // What the game writes anew for each picture (matrices) is copied here, by the thread that has just had it in hand; it is
        // finished by now (PS2_PEOPLE_CHECK compares it with what it is when it is sent).
        if (qwc < 8 || g_ref_page[address >> kRefPageShift] != kTrusted || g_ref_page[(address + qwc * 16 - 1) >> kRefPageShift] != kTrusted) {
            u.copy = static_cast<std::uint32_t>(own.copies.size());
            own.copies.insert(own.copies.end(), g_ram + address, g_ram + address + static_cast<std::size_t>(qwc) * 16);
        }
        own.uses.push_back(u);
        entry = static_cast<std::uint32_t>(own.uses.size());
        return own.uses.back();
    }
}

void forget_list(PeopleList &l) {
    if (l.listed) g_people_waiting -= static_cast<std::uint32_t>(l.segments.size());
    l.listed = false;
    l.segments.clear();
}
void people_forget() {
    for (auto &l : g_lists) forget_list(*l);
}

std::uint32_t block_place(std::uint64_t key, std::size_t size) { return static_cast<std::uint32_t>((key * 0x9E3779B97F4A7C15ull) >> 32) & static_cast<std::uint32_t>(size - 1); }

// Every block its pieces use, once: read in place where that is allowed (transfer_ref), else copied now.
void settle_blocks(PeopleList &l) {
    std::size_t uses = 0;
    for (const PeopleList::Own &o : l.own) uses += o.uses.size();
    std::size_t size = 64;
    while (size < uses * 2) size *= 2;
    l.blocks.assign(size, PeopleList::Block{});
    l.copies.clear();
    static const bool check = std::getenv("PS2_PEOPLE_CHECK") != nullptr;
    for (const PeopleList::Own &o : l.own)
        for (const PeopleList::Use &u : o.uses) {
            const std::uint64_t key = block_key(u.address, u.qwc) | 1ull << 63;
            std::uint32_t at = block_place(key, size);
            while (l.blocks[at].key && l.blocks[at].key != key) at = (at + 1) & static_cast<std::uint32_t>(size - 1);
            PeopleList::Block &b = l.blocks[at];
            if (b.key) continue;
            b.key = key;
            bool written = false;
            if (u.qwc >= 8 && pages_trusted(u.address, u.qwc, b.version, written)) {
                for (std::uint32_t page = u.address >> kRefPageShift; page <= (u.address + u.qwc * 16 - 1) >> kRefPageShift; ++page) g_ref_epoch[page] = g_batch;
                b.version &= 0xFFFFu;
            } else if (u.copy != ~0u) {
                b.copy = o.copies.data() + u.copy;
                if (check) {
                    static std::uint64_t looked = 0, other = 0;
                    if (std::memcmp(b.copy, g_ram + u.address, static_cast<std::size_t>(u.qwc) * 16) != 0 && ++other <= 10)
                        std::fprintf(stderr, "[people-check] block %08X (%u) is not what it was\n", u.address, u.qwc);
                    if (++looked % 50000 == 0)
                        std::fprintf(stderr, "[people-check] %llu copies, %llu not what they were\n", static_cast<unsigned long long>(looked), static_cast<unsigned long long>(other));
                }
            } else {
                b.at = static_cast<std::uint32_t>(l.copies.size()) + 1;
                l.copies.insert(l.copies.end(), g_ram + u.address, g_ram + u.address + static_cast<std::size_t>(u.qwc) * 16);
            }
        }
    for (PeopleList::Block &b : l.blocks)
        if (b.at) b.copy = l.copies.data() + b.at - 1;
    l.batch = g_batch;
    l.settled = true;
}

void check_segment(const PeopleList &l, const PeopleList::Segment &s, const Unit &before) {
    static std::uint64_t looked = 0, registers = 0, bytes = 0;
    const std::uint8_t *at = g_ram + s.from;
    for (std::uint32_t k = s.first; k < s.first + s.count; at += l.pieces[k++].size)
        if (std::memcmp(at, l.pieces[k].data, l.pieces[k].size) != 0) ++bytes;
    const Unit mine = g_units[1];
    g_units[1] = before;
    for (std::uint32_t p = s.from; p < s.from + s.size;) {
        std::uint8_t q[16];
        std::memcpy(q, g_ram + p, 16);
        std::uint64_t tag;
        std::memcpy(&tag, q, 8);
        std::memset(q, 0, 8);
        transfer_words(1, q, 1);
        const std::uint32_t qwc = static_cast<std::uint32_t>(tag) & 0xFFFFu, id = static_cast<std::uint32_t>(tag >> 28) & 7u;
        if (qwc) transfer_words(1, g_ram + (id == 1 ? p + 16 : static_cast<std::uint32_t>(tag >> 32) & 0x7FFFFFF0u), qwc);
        p += 16 + (id == 1 ? qwc * 16 : 0);
    }
    const Unit &old = g_units[1];
    if (old.cycle != mine.cycle || old.num != mine.num || old.code != mine.code || old.itops != mine.itops || old.itop != mine.itop || old.top != mine.top || old.tops != mine.tops || old.dbf != mine.dbf ||
        old.base != mine.base || old.ofst != mine.ofst || old.pending.size() != mine.pending.size() || old.stat != mine.stat) {
        if (++registers <= 10)
            std::fprintf(stderr, "[people-check] registers differ: cycle %X/%X num %X/%X code %X/%X itops %X/%X itop %X/%X top %X/%X tops %X/%X dbf %d/%d pending %zu/%zu\n", old.cycle, mine.cycle, old.num, mine.num, old.code, mine.code, old.itops,
                         mine.itops, old.itop, mine.itop, old.top, mine.top, old.tops, mine.tops, old.dbf, mine.dbf, old.pending.size(), mine.pending.size());
    }
    if (++looked % 200 == 0) std::fprintf(stderr, "[people-check] %llu segments: registers differ in %llu, %llu pieces differ from the game's packet\n", static_cast<unsigned long long>(looked), static_cast<unsigned long long>(registers), static_cast<unsigned long long>(bytes));
}
}

bool people_on() {
    static const bool on = [] {
        const char *e = std::getenv("PS2_PEOPLE"), *r = std::getenv("PS2_VIF_REF");
        return (!e || std::atoi(e) != 0) && (!r || std::atoi(r) != 0) && !std::getenv("PS2_VIF_REF_CHECK");
    }();
    return on && shadow(1);
}

PeopleList *people_list() {
    PeopleList *l = nullptr;
    for (auto &have : g_lists)
        if (!have->listed && !have->reading.load(std::memory_order_acquire)) {
            l = have.get();
            break;
        }
    if (!l) {
        if (g_lists.size() >= 8) return nullptr;
        g_lists.push_back(std::make_unique<PeopleList>());
        l = g_lists.back().get();
    }
    for (PeopleList::Own &o : l->own) {
        o.out.clear();
        o.uses.clear();
        o.copies.clear();
        std::fill(o.table.begin(), o.table.end(), 0u);
    }
    l->pieces.clear();
    l->segments.clear();
    l->settled = false;
    return l;
}

// On the thread that wrote the piece. False: it goes the old way.
bool look_through(PeopleList &list, unsigned thread, const std::uint8_t *data, std::uint32_t size, Effect &effect, std::uint32_t &last_tag) {
    PeopleList::Own &own = list.own[thread];
    Need need;
    for (std::uint32_t at = 0; at < size;) {
        std::uint64_t tag;
        std::memcpy(&tag, data + at, 8);
        std::uint32_t head[4] = {};
        std::memcpy(head + 2, data + at + 8, 8);
        const std::uint32_t qwc = static_cast<std::uint32_t>(tag) & 0xFFFFu, id = static_cast<std::uint32_t>(tag >> 28) & 7u, address = static_cast<std::uint32_t>(tag >> 32) & 0xFFFFFFF0u;
        if ((id != 1 && id != 3 && id != 4) || ((tag >> 31) & 1u)) {
            g_people_odd.store(id, std::memory_order_relaxed);
            return false;
        }
        if (!look_words(effect, need, head, 4)) return false;
        last_tag = at;
        at += 16;
        if (!qwc) continue;
        if (id == 1) {
            if (at + qwc * 16 > size || !look_words(effect, need, reinterpret_cast<const std::uint32_t *>(data + at), qwc * 4)) return false;
            at += qwc * 16;
            continue;
        }
        if (address >= kRamSize || static_cast<std::uint64_t>(address) + static_cast<std::uint64_t>(qwc) * 16 > kRamSize || own.uses.size() >= kUseTable / 2) return false;
        const PeopleList::Use &u = use_of(own, address, qwc);
        if (!need.words && u.plain) then(effect, u.effect);
        else if (!look_words(effect, need, reinterpret_cast<const std::uint32_t *>(g_ram + address), qwc * 4)) return false;
    }
    return !need.words;
}

void people_ready(PeopleList *list) {
    if (people_log()) {
        static std::uint64_t lists = 0, pieces = 0, segments = 0, uses = 0;
        ++lists, pieces += list->pieces.size(), segments += list->segments.size();
        for (const PeopleList::Own &o : list->own) uses += o.uses.size();
        if (lists % 200 == 0) {
            std::fprintf(stderr, "[people] a list has %.1f pieces that are known in %.1f segments, %.0f blocks noted; lists made %zu; the last thing not known %08X\n", static_cast<double>(pieces) / 200.0, static_cast<double>(segments) / 200.0,
                         static_cast<double>(uses) / 200.0, g_lists.size(), g_people_odd.load());
            pieces = segments = uses = 0;
        }
    }
    if (list->segments.empty()) return;
    const std::uint32_t from = list->segments.front().from, to = list->segments.back().from + list->segments.back().size;
    for (auto &l : g_lists)  // what was there before is overwritten
        if (l->listed && l->segments.front().from < to && from < l->segments.back().from + l->segments.back().size) forget_list(*l);
    list->listed = true;
    g_people_waiting += static_cast<std::uint32_t>(list->segments.size());
}

bool send_people(std::uint32_t tadr, std::uint32_t &size, std::uint32_t &last_tag) {
    static const bool check = std::getenv("PS2_PEOPLE_CHECK") != nullptr;
    const std::uint32_t at = tadr & 0x0FFFFFFFu;
    if (tadr & 0x80000000u) return false;
    for (auto &have : g_lists) {
        PeopleList &l = *have;
        if (!l.listed || at < l.segments.front().from || at > l.segments.back().from) continue;
        for (std::uint32_t k = 0; k < l.segments.size(); ++k) {
            const PeopleList::Segment s = l.segments[k];
            if (s.from != at || !s.size) continue;
            Unit &u = g_units[1];
            const PeopleList::Piece &first = l.pieces[s.first], &last = l.pieces[s.first + s.count - 1];
            // (the ends: that the packet is still the one the pieces were written into)
            if (!shadow(1) || !u.pending.empty() || u.stalled || u.mode || gif::scanning(2) || !plain_cycle(u.cycle) || (l.settled && l.batch != g_batch) || std::memcmp(g_ram + at, first.data, 16) != 0 ||
                std::memcmp(g_ram + at + s.size - 16, last.data + last.size - 16, 16) != 0)
                return false;
            if (!l.settled) settle_blocks(l);
            g_batch_open = true;
            l.reading.fetch_add(1, std::memory_order_relaxed);
            const Unit before = check ? u : Unit{};
            Effect e;
            for (std::uint32_t p = s.first; p < s.first + s.count; ++p) then(e, l.pieces[p].effect);
            if (e.runs) {
                const std::uint32_t other = u.base + (u.dbf ? 0u : u.ofst);
                u.top = e.runs & 1u ? u.tops : other;
                u.itop = e.knows_itop ? e.itop : u.itops;
                if (e.runs & 1u) u.dbf = !u.dbf, u.tops = other;
            }
            if (e.sets_itops) u.itops = e.itops;
            if (e.sets_cycle) u.cycle = e.cycle;
            if (e.unpacks) u.num = 0;
            u.code = e.code;
            if (check) check_segment(l, s, before);  // (before the VIF1 thread may change the pieces)
            size = s.size;
            last_tag = s.size - last.size + last.last_tag;
            PeopleList *const p = &l;
            gs::queue::vu().post(gs::queue::kPeople, k, 0, &p, sizeof p);
            l.segments[k].size = 0;  // once only: take_people writes on the pieces
            bool done = true;
            for (const PeopleList::Segment &o : l.segments) done = done && !o.size;
            if (done) l.listed = false, g_people_waiting -= static_cast<std::uint32_t>(l.segments.size());  // (the segments stay: the VIF1 thread reads them)
            return true;
        }
    }
    return false;
}

// The VIF1 thread.
void take_people(PeopleList *list, std::uint32_t segment) {
    PeopleList &l = *list;
    const std::uint32_t first = l.segments[segment].first, end = first + l.segments[segment].count;
    for (std::uint32_t k = first; k < end; ++k) {
        auto *data = const_cast<std::uint8_t *>(l.pieces[k].data);
        for (std::uint32_t at = 0, size = l.pieces[k].size; at < size;) {
            std::uint64_t tag;
            std::memcpy(&tag, data + at, 8);
            std::memset(data + at, 0, 8);  // (the tag itself is two commands that do nothing)
            const std::uint32_t qwc = static_cast<std::uint32_t>(tag) & 0xFFFFu;
            if (((tag >> 28) & 7u) == 1u) {
                transfer(1, data + at, 1 + qwc);
                at += 16 + qwc * 16;
                continue;
            }
            transfer(1, data + at, 1);
            at += 16;
            if (!qwc) continue;
            const std::uint32_t address = static_cast<std::uint32_t>(tag >> 32) & 0x7FFFFFF0u;
            const std::uint64_t key = block_key(address, qwc) | 1ull << 63;
            std::uint32_t place = block_place(key, l.blocks.size());
            while (l.blocks[place].key != key) place = (place + 1) & static_cast<std::uint32_t>(l.blocks.size() - 1);
            const PeopleList::Block &b = l.blocks[place];
            if (!b.copy) take_ref(address, qwc | b.version << 16, nullptr);
            else transfer(1, b.copy, qwc);
        }
    }
    l.reading.fetch_sub(1, std::memory_order_release);
}
