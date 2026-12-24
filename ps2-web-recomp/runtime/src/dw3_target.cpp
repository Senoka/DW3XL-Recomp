// DW3 XL: whom soldiers fight, and what they do while they cannot (dw3xl/patch_elf.py TARGET_HOOK,
// THINK_HOOK, CIRCLE_HOOK, FORM_HOOK).
//
// The game's rules were made for squads of nine. A squad ordered onto an enemy squad puts its men in
// the chase (record +0x237 = 5); a chasing man takes the first one in that squad's list he can reach
// (mode 6), wherever nearer enemies stand, and keeps him. Squads with any other order look at nobody.
// A man in reach draws lots between striking and stepping aside, left or right by another lot, for 80
// frames. With 20 to 100 in a squad that made knots of people pacing round a few front men while
// others next to them were left alone, and whole squads standing beside a fight.
//
// With the improved fighting on (the engage word: soldier_fighters is not 5) the rules below replace
// that for ordinary soldiers. They follow the ones worked out for the DW4 Complete Edition project
// (host/dw4ce_crowd.cpp there, December 2026), fitted to this game's code and numbers:
//   whom    An enemy costs his distance, 120 more for each man already on him (50 on a player), 60
//           when he is not of the squad this one was ordered onto, and 400 and more once there are
//           enough on him (3 on a soldier, 7 on an officer, 12 on a player); less when he goes for a
//           player of this one's side, and for the first five on a player. The cheapest that the
//           game's reach test passes is taken. On a player there are only so many (20 at normal
//           difficulty) as long as others can be found: alone among enemies he has everybody after
//           him, among his own people the rest go for them.
//   keep    Every think (8 frames) a man looks again unless he is striking. For his present enemy
//           only those nearer to him count, so the nearest stay and the outer ones leave.
//   contact A soldier whose squad has another order (idle, searching, marching, following) fights an
//           enemy close by while his leader is not far; the squad's order is left alone, and he goes
//           back to it when nobody is near.
//   ranks   One of his own side stands or fights right in front of him, or he has run up against
//           somebody: he looks for somebody he has a free way to, or stands and waits behind.
//   aside   He steps aside the way he went the last time, only where there is room, else he stands.
//   turn    Nobody is striking at his enemy: he goes in. At a player they come one after another, with a
//           pause between two that the game's difficulty sets, however many there are around him. On a
//           PS2 half a dozen stood near him and he was hit two to four times a minute; with fifty of
//           them, each drawing his own lots, it was twenty to thirty.
//   lands   In a crowd that fights beside a player, those who swing at somebody else would hit him all the
//           time (12 times a minute; on a PS2 not once): most of these blows miss him. And right after
//           a soldier's blow he has a moment before another soldier's can land. Sergeants, whose think
//           routine is not a soldier's, take their turns here. An officer's blows land as ever, but
//           those of a second one not right after his: on a PS2 there was seldom more than one near.
//   settle  Every man of a squad that is not fighting has a place of his own round his leader, which turns
//           with him. For 9 men that is a step or two; for 50 the places reach 1,400 units out, and a
//           leader who only looked round, or lost his enemy for a second, had everybody run across to
//           the other side and back again. Now a man who is with his leader stays where he is while
//           the leader stands, and when he goes, a man whose place is behind him waits to be passed.
// PS2_DW3_TARGET=0/1 overrides the engage word for all of it; PS2_DW3_FIGHT_OFF=whom,keep,contact,
// ranks,aside,turn,settle gives single parts back to the game, to compare. PS2_DW3_TARGET_LOG=1: every 600
// frames, how often each happened and what it cost.
#include "ps2/generated.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace ps2::crowd { bool bumped(std::uint32_t man); }   // dw3_crowd.cpp

namespace ps2::target {

namespace {

constexpr std::uint32_t kBreak = 0x06069B48u;        // patch_elf.py TARGET_CAVE + 8: a chasing man looks for an enemy
constexpr std::uint32_t kThinkBreak = 0x06069C08u;   // THINK_CAVE + 8: a squad member's turn to think
constexpr std::uint32_t kLandsBreak = 0x0606BC60u;   // LANDS_CAVE: a blow is about to land
constexpr std::uint32_t kCircleBreak = 0x06069C44u;  // CIRCLE_CAVE + 4: somebody is about to step aside
constexpr std::uint32_t kReach = 0x001893B0u;
constexpr std::uint32_t kEngageWord = 0x7F30u, kAttackersWord = 0x7F34u;
constexpr std::uint32_t kSentinel = 0x0A7FFFE0u;
constexpr std::int32_t kBudget = 0x40000000;
constexpr std::uint32_t kSquads = 0x4A;
constexpr std::uint32_t kSquadTable = 0x002F2570u, kEntry = 0x48u, kEntriesPerSide = 255u;
constexpr std::uint32_t kPool = 0x002D0640u, kRecord = 0x290u, kRecords = 2048u;

// Test aids, read once.
float tuned(const char *name, float fallback) {
    const char *e = std::getenv(name);
    return e ? static_cast<float>(std::atof(e)) : fallback;
}
const float kNear = tuned("PS2_DW3_TARGET_NEAR", 600.0f);          // as far as the reach test goes for an ordinary soldier
const float kCrowdCost = tuned("PS2_DW3_TARGET_CROWD", 120.0f);    // each man already on him
const float kContactStanding = tuned("PS2_DW3_CONTACT", 500.0f);   // squads that stand (orders 0, 1)
const float kContactMoving = tuned("PS2_DW3_CONTACT_MOVING", 300.0f);  // squads on their way (2, 3)
const float kTurnFrames = tuned("PS2_DW3_TURN_FRAMES", 60.0f), kTurnWaits = tuned("PS2_DW3_TURN_WAITS", 1.0f);  // between two turns of a man: so many, and his level's chance to wait (0-92) times this
const int kTurnMore = static_cast<int>(tuned("PS2_DW3_TURN_MORE", 4.0f));  // one more may strike at the same enemy for every so many on him
const int kPlayerTurns = static_cast<int>(tuned("PS2_DW3_PLAYER_TURNS", 0.0f));   // soldiers who strike at a player at once (0: by difficulty)
const std::uint32_t kRest = static_cast<std::uint32_t>(tuned("PS2_DW3_REST", 60.0f));  // frames he stands at least, having run up against somebody
const float kCharge = tuned("PS2_DW3_CHARGE", 280.0f);   // from farther than this he runs in
constexpr std::uint32_t kDifficulty = 0x00334AFCu;           // 0 easy, 1 normal, 2 hard, 3 very hard (0x1BF858)
const float kPause = tuned("PS2_DW3_PLAYER_PAUSE", 0.0f);      // frames from one strike at a player to the next (0: by difficulty)
// How hard they are on a player, by the game's difficulty (easy, normal, hard, very hard). Frames, but for the numbers of men.
struct Hardness {
    int most;                   // so many go for him while there is anybody else to fight
    int first;                  // so many like him better than others
    int at_once;                // soldiers who strike at him at the same time
    std::uint64_t pause;        // from one soldier's strike to the next one's
    std::uint64_t moment;       // after a soldier's blow, before another one's can land
    std::uint64_t sergeant;     // from one sergeant's blow to the next
    std::uint64_t officer;      // after an officer's, before another officer's
    std::uint64_t stray;        // from one blow that was meant for somebody else to the next
};
constexpr Hardness kHardness[4] = {
    {12, 2, 1, 1100, 600, 2700, 420, 5400},
    {20, 3, 1, 780, 420, 1800, 300, 3600},
    {26, 5, 1, 360, 200, 720, 120, 1400},
    {32, 8, 2, 130, 70, 270, 0, 500},
};
const Hardness &hardness() { return kHardness[std::min(ld32(kDifficulty), 3u)]; }
constexpr float kCrowdCostPlayer = 50.0f, kOtherSquad = 60.0f, kTooMany = 400.0f, kHelp = 200.0f, kPlayerFirst = 300.0f;
constexpr float kLastResort = 1.0e5f;                       // rather anybody else
constexpr int kEnough = 3, kEnoughOfficer = 7, kEnoughPlayer = 12;
constexpr float kSwitch = 150.0f, kSwitchBlocked = 100.0f;  // how much better another one has to be
constexpr float kLeash = 200.0f, kLeashStart = 400.0f;      // so much less than the game's own distance from the leader, for contact
constexpr float kPlayerReach2 = 524288.0f;                  // 2^19, as PLAYER_REACH_CODE
constexpr float kLevel = 250.0f;                            // higher or lower than this is another floor
constexpr int kTries = 4;

bool good(std::uint32_t p) { return p >= 0x00100000u && p < 0x08000000u; }
float fl(std::uint32_t a) { return std::bit_cast<float>(ld32(a)); }
std::int16_t lds16(std::uint32_t a) { return static_cast<std::int16_t>(ld16(a)); }

bool enabled() {
    static const int forced = [] {
        const char *e = std::getenv("PS2_DW3_TARGET");
        return e ? (std::atoi(e) != 0 ? 1 : 0) : -1;
    }();
    if (forced >= 0) return forced == 1;
    return ld32(kEngageWord) != 0;
}

struct Parts {
    bool whom, keep, contact, ranks, aside, turn, settle;
};
const Parts &parts() {
    static const Parts p = [] {
        const char *e = std::getenv("PS2_DW3_FIGHT_OFF");
        const std::string off = e ? e : "";
        auto on = [&](const char *name) { return off.find(name) == std::string::npos; };
        return Parts{on("whom"), on("keep"), on("contact"), on("ranks"), on("aside"), on("turn"), on("settle")};
    }();
    return p;
}

// The member lists' shape, from the think routine's own lookup (0x182D6C slti at,v1,N;
// 0x182D7C/0x182D84 squad * 3, or * 7 with room for 100 a squad; 0x182D8C sll a1,a1,S: a row is 3 or 7 << S
// bytes), as patch_elf.py reads it for the engage cave.
struct Shape {
    std::uint32_t members = 0, row = 0;
    bool ok = false;
};

Shape read_shape() {
    Shape s;
    const std::uint32_t limit = ld32(0x00182D6Cu), shift = ld32(0x00182D8Cu);
    const std::uint32_t dbl = ld32(0x00182D7Cu), add = ld32(0x00182D84u);
    if ((limit & 0xFFFF0000u) != 0x28610000u || (shift & 0xFFFFF83Fu) != 0x00052800u) return s;
    if ((dbl & 0xFFFFF83Fu) != 0x00052000u || (add != 0x00852821u && add != 0x00852823u)) return s;
    const std::uint32_t times = (1u << ((dbl >> 6) & 0x1Fu)) + (add == 0x00852821u ? 1u : 0u) - (add == 0x00852823u ? 1u : 0u);
    s.members = limit & 0xFFFFu;
    s.row = times << ((shift >> 6) & 0x1Fu);
    s.ok = s.members >= 1 && s.members <= 128 && s.members * 4 <= s.row;
    return s;
}

// Where a list row keeps its leader's place (+0x2D for nine members), from the fight's own lookup.
std::uint32_t leader_offset() {
    const std::uint32_t w = ld32(0x001842BCu);   // lbu a0,N(s3)
    return (w & 0xFFFF0000u) == 0x92640000u ? w & 0xFFFFu : 0u;
}

// How far from his leader a man may fight: what patch_elf.py (LEASH_CODE) puts into 0x184210. Worked
// out again here, because a saved state may hold the code of an older build.
float leader_reach(std::uint32_t members) { return 1300.0f + 250.0f * (std::sqrt(static_cast<float>(members)) - 3.0f); }

struct Entry {
    std::uint32_t ptr = 0;
    std::uint8_t squad = 0, place = 0, army = 0, kind = 0;
    float x = 0, y = 0, z = 0;
    int goes = -1;               // the one he really goes for
    int next_on = -1;            // the next man on the same one
    int next_near = -1;          // the next one in the same bucket of the grid
    std::int32_t cx = 0, cz = 0;
};

// Everyone in the lists and whom they go for, worked out once a frame and kept up to date as men
// here take somebody else.
struct Frame {
    static constexpr float kCell = 300.0f;
    static constexpr std::uint32_t kBuckets = 2048;
    std::uint64_t key = ~0ull;
    std::vector<Entry> entries;
    std::vector<int> slot_of;   // squad * members + place -> entry, or -1
    std::vector<int> after;     // how many go for each
    std::vector<int> first_on;  // and the first of them
    int bucket[kBuckets];

    static std::int32_t cell(float v) { return v > -1.0e7f && v < 1.0e7f ? static_cast<std::int32_t>(std::floor(v / kCell)) : 0; }
    static std::uint32_t hash(std::int32_t cx, std::int32_t cz) {
        return ((static_cast<std::uint32_t>(cx) * 73856093u) ^ (static_cast<std::uint32_t>(cz) * 19349663u)) & (kBuckets - 1);
    }
    template <typename F>
    void around(float x, float z, float r, F &&f) const {
        for (std::int32_t cx = cell(x - r); cx <= cell(x + r); ++cx)
            for (std::int32_t cz = cell(z - r); cz <= cell(z + r); ++cz)
                for (int k = bucket[hash(cx, cz)]; k >= 0; k = entries[k].next_near)
                    if (entries[k].cx == cx && entries[k].cz == cz) f(k);
    }
    void leave(int a) {
        const int t = entries[a].goes;
        if (t < 0) return;
        for (int *link = &first_on[t]; *link >= 0; link = &entries[*link].next_on)
            if (*link == a) {
                *link = entries[a].next_on;
                --after[t];
                break;
            }
        entries[a].goes = -1;
        entries[a].next_on = -1;
    }
    void join(int a, int t) {
        leave(a);
        entries[a].goes = t;
        entries[a].next_on = first_on[t];
        first_on[t] = a;
        ++after[t];
    }
};

Frame g_frame;

float between(const Entry &a, const Entry &b) { return std::hypot(a.x - b.x, a.z - b.z); }

void gather(const Shape &shape, std::uint32_t lists) {
    Frame &f = g_frame;
    f.entries.clear();
    f.slot_of.assign(kSquads * shape.members, -1);
    std::fill(std::begin(f.bucket), std::end(f.bucket), -1);
    for (std::uint32_t s = 0; s < kSquads; ++s) {
        for (std::uint32_t p = 0; p < shape.members; ++p) {
            const std::uint32_t ptr = ld32(lists + s * shape.row + p * 4);
            if (!good(ptr) || ld8(ptr + 0x23A) != 0) continue;
            Entry e;
            e.ptr = ptr;
            e.squad = static_cast<std::uint8_t>(s);
            e.place = static_cast<std::uint8_t>(p);
            e.army = ld8(ptr + 0x234);
            e.kind = ld8(ptr + 0x232);
            e.x = fl(ptr + 0x150);
            e.y = fl(ptr + 0x154);
            e.z = fl(ptr + 0x158);
            e.cx = Frame::cell(e.x);
            e.cz = Frame::cell(e.z);
            const int k = static_cast<int>(f.entries.size());
            int &head = f.bucket[Frame::hash(e.cx, e.cz)];
            e.next_near = head;
            head = k;
            f.slot_of[s * shape.members + p] = k;
            f.entries.push_back(e);
        }
    }
    f.after.assign(f.entries.size(), 0);
    f.first_on.assign(f.entries.size(), -1);
    // The enemy in a record stays there when the man has gone back to his squad: his mode and the
    // distance tell whether he still goes for him.
    for (int a = 0; a < static_cast<int>(f.entries.size()); ++a) {
        const Entry &e = f.entries[a];
        const std::uint8_t mode = ld8(e.ptr + 0x237);
        if ((mode != 5 && mode != 6) || e.kind == 0) continue;
        const std::uint32_t ts = ld8(e.ptr + 0x236), tp = ld8(e.ptr + 0x235);
        if (ts >= kSquads || tp >= shape.members) continue;
        const int k = f.slot_of[ts * shape.members + tp];
        if (k < 0 || f.entries[k].army == e.army) continue;
        if (between(e, f.entries[k]) < (mode == 6 ? 1500.0f : 700.0f)) f.join(a, k);
    }
}

// The game's reach test on a Cpu of our own (the caller's registers, a huge budget).
struct Guest {
    Cpu w;
    std::int64_t spent = 0;
    bool failed = false;
    std::uint32_t reach(const Cpu &c, std::uint32_t soldier, std::uint32_t enemy) { return call(c, kReach, soldier, enemy, 0, 0); }
    // fn(a0, a1, a2) with the caller's registers; sp (when not 0) below anything the caller keeps.
    std::uint32_t call(const Cpu &c, std::uint32_t fn, std::uint32_t a0, std::uint32_t a1, std::uint32_t a2, std::uint32_t sp) {
        w = c;
        w.budget = kBudget;
        set32(w.r[4], a0);
        set32(w.r[5], a1);
        set32(w.r[6], a2);
        if (sp) set32(w.r[29], sp);
        set32(w.r[31], kSentinel);
        w.pc = fn;
        while (w.pc != kSentinel) {
            if (w.pc & kUnwind) {
                failed = true;
                break;
            }
            dispatch(w, 0, 0);
        }
        spent += kBudget - w.budget;
        return w.r[2].w[0];
    }
};

Guest g_guest;

struct Stats {
    std::uint64_t frames = 0, last = ~0ull;
    std::uint64_t chases = 0, picked = 0, other_squad = 0;
    std::uint64_t thinks = 0, contact_new = 0, contact_on = 0, changed = 0, blocked = 0, waits = 0, turns = 0, players = 0;
    std::uint64_t asides = 0, same_way = 0, steps = 0, stands = 0, settled = 0;
    std::uint64_t micro = 0, guest_cycles = 0;
};
Stats g_stats;
bool logging() {
    static const bool on = std::getenv("PS2_DW3_TARGET_LOG") != nullptr;
    return on;
}

// ---- What is known of each man from think to think, by his record in the pool ----
struct Memory {
    std::int8_t way = 0;          // which way he stepped the last time (1: +, -1: -)
    std::uint64_t way_at = 0;
    std::uint64_t went_in = 0;    // when his turn came the last time
    std::uint64_t ready_at = 0;   // since when he has meant to strike
    std::uint64_t turn_at = 0;    // when he was let go at a player
    std::uint64_t rest = 0;       // until when he stands, having run up against somebody
    bool walks = false;           // on his way to his place (settle)
};
Memory g_memory[kRecords];
// How each squad's leader has been going, by squad.
struct Leader {
    std::uint32_t ptr = 0;
    std::uint64_t at = 0;
    float x = 0, z = 0, vx = 0, vz = 0;   // units a frame
};
Leader g_leaders[kSquads];
std::uint64_t g_next_strike[2] = {};  // at each player

// How many go for a player while there is anybody else for them to fight.
int most_on_player() {
    static const int fixed = static_cast<int>(tuned("PS2_DW3_ON_PLAYER", 0.0f));
    if (fixed > 0) return fixed;
    return hardness().most;
}

std::uint64_t pause_between() {
    if (kPause > 0.0f) return static_cast<std::uint64_t>(kPause);
    return hardness().pause;
}
std::uint64_t g_memory_at = 0;

int record_of(std::uint32_t ptr) {
    const std::uint32_t pool = ld32(kPool), off = ptr - pool;
    return good(pool) && ptr >= pool && off % kRecord == 0 && off / kRecord < kRecords ? static_cast<int>(off / kRecord) : -1;
}

std::uint32_t g_dice = 0x2545F491u;
std::uint32_t dice(std::uint32_t sides) {
    g_dice ^= g_dice << 13;
    g_dice ^= g_dice >> 17;
    g_dice ^= g_dice << 5;
    return g_dice % sides;
}

// The lists of this frame; false when they cannot be read.
bool look_around(const Cpu &c, Shape &shape) {
    static const Shape read = read_shape();
    shape = read;
    if (!shape.ok) {
        static bool told = false;
        if (!told) std::fprintf(stderr, "[target] the member lists are not as expected: the game's rules run as they are\n");
        told = true;
        return false;
    }
    const std::uint32_t lists = ld32(c.r[28].w[0] - 0x7B20u);
    if (!good(lists)) return false;
    const std::uint64_t key = frame_count();
    if (g_frame.key != key) {
        if (key < g_memory_at || key > g_memory_at + 600) {   // another state, another battle
            std::fill(std::begin(g_memory), std::end(g_memory), Memory{});
            g_dice = 0x2545F491u ^ static_cast<std::uint32_t>(key);
            if (!g_dice) g_dice = 1;
        }
        g_memory_at = key;
        g_frame.key = key;
        gather(shape, lists);
        if (logging()) {
            Stats &s = g_stats;
            if (++s.frames == 600) {
                const double n = 600.0;
                std::fprintf(stderr, "[target] a frame: %.1f chases, %.0f%% find one (%.0f%% in another squad); %.1f thinks: %.2f go to one close by, %.1f are at it, %.2f change, "
                                     "%.2f are held up, %.2f of them wait, %.2f have their turn, %.2f let others at a player; %.2f step aside: %.2f go on, %.2f start, %.2f stand; %.1f stay with their leader; %.0f us and %.0f guest cycles\n",
                             s.chases / n, 100.0 * s.picked / std::max<double>(s.chases, 1), 100.0 * s.other_squad / std::max<double>(s.picked, 1), s.thinks / n, s.contact_new / n,
                             s.contact_on / n, s.changed / n, s.blocked / n, s.waits / n, s.turns / n, s.players / n, s.asides / n, s.same_way / n, s.steps / n, s.stands / n, s.settled / n, s.micro / n / 1000.0,
                             s.guest_cycles / n);
                s = Stats{};
            }
        }
    }
    return true;
}

// Times one answer and charges the guest cycles of the calls it made.
struct Timed {
    Cpu &c;
    std::chrono::steady_clock::time_point started;
    explicit Timed(Cpu &cpu) : c(cpu), started(logging() ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{}) { g_guest.spent = 0; }
    ~Timed() {
        if (g_guest.failed) halt("the soldiers' rules left the translated code");
        c.budget -= static_cast<std::int32_t>(std::min<std::int64_t>(g_guest.spent, 0x20000000));
        if (!logging()) return;
        g_stats.guest_cycles += static_cast<std::uint64_t>(g_guest.spent);
        g_stats.micro += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count());
    }
};

// ---- Formation spots on open ground (patch_elf.py FORM_HOOK) ----
constexpr std::uint32_t kFormBreak1 = 0x06069B80u, kFormBreak2 = 0x06069BA0u, kMapTest = 0x00109210u;
constexpr std::uint32_t kBlocked = 0x3Eu;   // the map test's wall bits, as BODY_ROOM_CODE reads them

bool form_check_on() {
    static const bool on = [] {
        const char *e = std::getenv("PS2_DW3_FORM");
        return !e || std::atoi(e) != 0;
    }();
    return on;
}

struct FormStats {
    std::uint64_t spots = 0, moved = 0, to_centre = 0, tests = 0, cycles = 0, frames = 0;
    std::uint64_t last = ~0ull;
};

// Is the way from (x0, z0) to (x1, z1) at height y clear for a man on foot? Vectors on the guest
// stack, below the caller's frame.
bool blocked(Guest &g, const Cpu &c, float x0, float z0, float x1, float z1, float y) {
    const std::uint32_t base = (c.r[29].w[0] - 0x200u) & ~0xFu;
    const float v[8] = {x0, y, z0, 1.0f, x1, y, z1, 1.0f};
    for (int i = 0; i < 8; ++i) st32(base + 4u * static_cast<std::uint32_t>(i), std::bit_cast<std::uint32_t>(v[i]));
    return (g.call(c, kMapTest, base, base + 16, 0, base - 0x20u) & kBlocked) != 0;
}

void form_check(Cpu &c, std::uint32_t pc) {
    std::uint32_t rec = 0;
    float cx = 0, cz = 0, y = 0;
    if (pc == kFormBreak1) {
        rec = c.r[16].w[0];
        const std::uint32_t centre = c.r[21].w[0], row = c.r[22].w[0];
        if (!good(rec) || !good(centre) || ld8(rec + 0x23A) != 0) return;
        cx = fl(centre);
        cz = fl(centre + 4);
        const std::uint32_t leader = good(row) ? ld32(row) : 0;
        y = good(leader) ? fl(leader + 0x154) : fl(rec + 0x154);
    } else {
        rec = c.r[19].w[0];
        const std::uint32_t entry = c.r[20].w[0];
        if (!good(rec) || !good(entry)) return;
        cx = fl(entry + 4);
        cz = fl(entry + 8);
        y = fl(rec + 0x154);
    }
    const float sx = fl(rec + 0x210), sz = fl(rec + 0x214);
    const float dx = sx - cx, dz = sz - cz;
    if (!std::isfinite(dx) || !std::isfinite(dz) || dx * dx + dz * dz < 60.0f * 60.0f) return;

    static const bool log = std::getenv("PS2_DW3_FORM_LOG") != nullptr;
    static FormStats s;
    g_guest.spent = 0;
    int tests = 0;
    float t = 1.0f;
    for (const float try_t : {1.0f, 0.6f, 0.3f}) {
        ++tests;
        t = try_t;
        if (!blocked(g_guest, c, cx, cz, cx + dx * t, cz + dz * t, y)) break;
        t = 0.0f;
    }
    if (g_guest.failed) halt("the formation check left the translated code");
    c.budget -= static_cast<std::int32_t>(std::min<std::int64_t>(g_guest.spent, 0x20000000));
    if (t < 1.0f) {
        st32(rec + 0x210, std::bit_cast<std::uint32_t>(cx + dx * t));
        st32(rec + 0x214, std::bit_cast<std::uint32_t>(cz + dz * t));
    }
    if (log) {
        ++s.spots;
        s.moved += t < 1.0f;
        s.to_centre += t == 0.0f;
        s.tests += static_cast<std::uint64_t>(tests);
        s.cycles += static_cast<std::uint64_t>(g_guest.spent);
        const std::uint64_t key = frame_count();
        if (s.last == ~0ull) s.last = key;   // first frame of this period
        if (key - s.last >= 600) {
            const double n = static_cast<double>(key - s.last);
            std::fprintf(stderr, "[form] per frame: %.1f spots checked, %.2f pulled in (%.2f to the centre), %.0f guest cycles\n", s.spots / n, s.moved / n,
                         s.to_centre / n, s.cycles / n);
            s = FormStats{};
            s.last = key;
        }
    }
}

// ---- Whom ----

int enough(const Entry &b) { return b.kind == 0 ? kEnoughPlayer : b.kind < 5 ? kEnoughOfficer : kEnough; }

bool attacking(std::uint32_t ptr) { return lds16(ptr + 0x3C) >= 0x96; }
bool means_to_strike(std::uint32_t ptr) { return (ld8(ptr + 0x23D) & 0x74u) != 0; }

// others: how many are on b before a.
float cost(const Entry &a, const Entry &b, int squad, int others) {
    const Frame &f = g_frame;
    if (!parts().whom) return between(a, b) + kCrowdCost * static_cast<float>(others);
    float far = between(a, b) + (b.kind == 0 ? kCrowdCostPlayer : kCrowdCost) * static_cast<float>(others) + (b.squad == squad ? 0.0f : kOtherSquad);
    const int over = others - enough(b) + 1;
    if (over > 0) far += kTooMany + kCrowdCost * static_cast<float>(over);
    if (b.kind == 0 && others < hardness().first) far -= kPlayerFirst;
    if (b.kind == 0 && others >= most_on_player()) far += kLastResort;
    if (b.goes >= 0 && f.entries[b.goes].kind == 0) far -= kHelp;   // he is after a player, who is of a's side
    return far;
}

// How many of those on b stand nearer to him than a.
int nearer(int a, int b) {
    const Frame &f = g_frame;
    const float far = between(f.entries[a], f.entries[b]);
    int n = 0;
    for (int k = f.first_on[b]; k >= 0; k = f.entries[k].next_on)
        if (k != a && between(f.entries[k], f.entries[b]) < far) ++n;
    return n;
}

// The best enemy for a within `reach` that the game's reach test passes, or -1. squad: the one his
// squad was ordered onto (-1: none); its people count from any distance the test allows.
int choose(const Cpu &c, int a, float reach, int squad) {
    const Frame &f = g_frame;
    const Entry &m = f.entries[a];
    const std::uint32_t word = ld32(kAttackersWord);
    const int cap = word == 0 ? 5 : static_cast<int>(word);
    const std::uint8_t layers = ld8(m.ptr + 0x23F);
    struct Pick {
        float score;
        int k;
    };
    Pick best[kTries];
    int count = 0;
    f.around(m.x, m.z, reach, [&](int k) {
        const Entry &b = f.entries[k];
        if (b.army == m.army || b.army > 1 || std::fabs(b.y - m.y) > kLevel || between(m, b) > reach) return;
        if (squad < 0 && !(layers & ld8(b.ptr + 0x23F))) return;
        if (b.kind == 0 && squad >= 0 && b.squad != squad && !parts().whom) return;
        const int others = f.after[k] - (m.goes == k ? 1 : 0);
        float score = cost(m, b, squad, others);
        if (b.kind != 0 && others >= cap) score += 1.0e6f;
        int at = count < kTries ? count++ : kTries;
        if (at == kTries && score >= best[kTries - 1].score) return;
        if (at == kTries) at = kTries - 1;
        while (at > 0 && best[at - 1].score > score) {
            best[at] = best[at - 1];
            --at;
        }
        best[at] = Pick{score, k};
    });
    for (int i = 0; i < count; ++i)
        if (g_guest.reach(c, m.ptr, f.entries[best[i].k].ptr)) return best[i].k;
    return -1;
}

void take(int a, int b) {
    Frame &f = g_frame;
    f.join(a, b);
    const Entry &m = f.entries[a], &e = f.entries[b];
    st8(m.ptr + 0x235, e.place);
    st8(m.ptr + 0x236, e.squad);
    // A new enemy: what he had in mind for the last one and his wait are over (as in 0x187260).
    st8(m.ptr + 0x23D, static_cast<std::uint8_t>(ld8(m.ptr + 0x23D) & 0x80u));
    st16(m.ptr + 0x224, 0);
    st8(m.ptr + 0x23C, 2);
}

// ---- Standing room ----

// Not on his way anywhere: striking, or no way to go set (the stick at +0x19C, +0x19E).
bool stands(std::uint32_t ptr) { return attacking(ptr) || (lds16(ptr + 0x19C) == 0 && lds16(ptr + 0x19E) == 0); }

// Somebody of a's side stands or fights right in front of him on the way to b, close to b or waiting
// for the same one.
bool held_up(int a, int b) {
    const Frame &f = g_frame;
    const Entry &m = f.entries[a], &e = f.entries[b];
    const float dx = e.x - m.x, dz = e.z - m.z, away = std::max(std::hypot(dx, dz), 1.0f);
    if (away < 130.0f || away > 1200.0f) return false;
    bool yes = false;
    f.around(m.x, m.z, 125.0f, [&](int k) {
        const Entry &o = f.entries[k];
        if (yes || k == a || o.army != m.army || o.kind == 0 || std::fabs(o.y - m.y) > 160.0f) return;
        const float rx = o.x - m.x, rz = o.z - m.z, along = (rx * dx + rz * dz) / away;
        if (along < 10.0f || along > 115.0f || std::fabs(rx * dz - rz * dx) / away > 45.0f) return;
        if (stands(o.ptr) && (away <= 420.0f || o.goes == b)) yes = true;
    });
    return yes;
}

// Room for a to go `reach` units in the direction (sx, sz)?
bool room(int a, float sx, float sz, float reach) {
    const Frame &f = g_frame;
    const Entry &m = f.entries[a];
    bool yes = true;
    f.around(m.x, m.z, reach + 80.0f, [&](int k) {
        const Entry &o = f.entries[k];
        if (!yes || k == a || k == m.goes || std::fabs(o.y - m.y) > 160.0f) return;
        const float rx = o.x - m.x, rz = o.z - m.z, along = rx * sx + rz * sz;
        if (along > 10.0f && along < reach && std::fabs(rx * sz - rz * sx) < 75.0f) yes = false;
    });
    return yes;
}

// He stands turned to b, as the game has somebody wait (0x186CB4), with his guard up when b is close.
void wait_for(const Entry &m, const Entry &b) {
    st16(m.ptr + 0x19C, 0);
    st16(m.ptr + 0x19E, 0);
    if (between(m, b) < 300.0f) st32(m.ptr + 0x194, ld32(m.ptr + 0x194) | 0x14000u);
    st8(m.ptr + 0x23D, static_cast<std::uint8_t>(ld8(m.ptr + 0x23D) | 0x80u));
    const float dx = b.x - m.x, dz = b.z - m.z;
    st32(m.ptr + 0x260, std::bit_cast<std::uint32_t>(dx * dx + dz * dz));
    st32(m.ptr + 0x264, std::bit_cast<std::uint32_t>(std::atan2(dx, dz)));
}

// On his way to strike from farther off he runs (the game's own way to an enemy, 0x189870) instead of
// creeping up behind his guard.
bool charge(const Cpu &c, const Entry &m, const Entry &b) {
    if (between(m, b) < kCharge) return false;
    g_guest.call(c, 0x00189870u, m.ptr, b.ptr + 0x150u, ld8(b.ptr + 0x23F), 0);
    return true;
}

// ---- With his leader, and nobody to fight ----
// True: he stays where he is.
bool settle(std::uint32_t man, std::uint32_t lead, std::uint32_t squad, Memory &mem, int men) {
    const std::uint64_t now = frame_count();
    Leader &l = g_leaders[squad];
    const float lx = fl(lead + 0x150), lz = fl(lead + 0x158);
    if (l.ptr != lead || now < l.at || now - l.at > 120) l = Leader{lead, now, lx, lz, 0, 0};
    if (now - l.at >= 12) {
        const float dt = static_cast<float>(now - l.at);
        l.vx = 0.5f * l.vx + 0.5f * (lx - l.x) / dt;
        l.vz = 0.5f * l.vz + 0.5f * (lz - l.z) / dt;
        l.x = lx, l.z = lz, l.at = now;
    }
    const float x = fl(man + 0x150), z = fl(man + 0x158), dx = fl(man + 0x210) - x, dz = fl(man + 0x214) - z;
    const float place = std::hypot(dx, dz), away = std::hypot(lx - x, lz - z), speed = std::hypot(l.vx, l.vz);
    if (!std::isfinite(place) || place < 60.0f) return mem.walks = false;   // he is there: the game has him stand
    const float round = std::max(300.0f, 200.0f * std::sqrt(static_cast<float>(men)));   // as far as the squad's places go
    bool go;
    if (speed < 1.5f) {
        go = away > (mem.walks ? round * 0.75f : round + 150.0f);
    } else {
        const float ahead = (dx * l.vx + dz * l.vz) / speed;
        go = away > round + (mem.walks ? 100.0f : 300.0f) || ahead > (mem.walks ? 60.0f : 250.0f);
    }
    mem.walks = go;
    if (go) return false;
    st16(man + 0x19C, 0);
    st16(man + 0x19E, 0);
    return true;
}

// ---- A member's turn to think (every 8 frames) ----
// a0 = his squad's map entry, a1 = the man, a2 = his squad's list row. Returns what the cave does:
// 0 the game's routine as it is, 1 straight on to his chase or fight, 2 nothing more this time.
std::uint32_t think(Cpu &c) {
    const std::uint32_t entry = c.r[4].w[0], man = c.r[5].w[0], row = c.r[6].w[0];
    if (!good(entry) || !good(man) || !good(row) || ld8(man + 0x232) != 7) return 0;
    const std::uint8_t order = ld8(entry + 0x36), mode = ld8(man + 0x237);
    // He has run up against somebody who stands: he stops for a moment, whatever he was about to do.
    Memory *const rests = parts().ranks && record_of(man) >= 0 ? &g_memory[record_of(man)] : nullptr;
    const bool hit_somebody = rests && (mode == 5 || mode == 6) && !attacking(man) && crowd::bumped(man);
    if (hit_somebody) rests->rest = frame_count() + kRest + static_cast<std::uint64_t>(dice(kRest));
    const bool resting = rests && rests->rest > frame_count() && rests->rest < frame_count() + 2 * kRest + 1 && (mode == 5 || mode == 6) && !attacking(man);
    if (resting && mode == 5) {
        st16(man + 0x19C, 0);
        st16(man + 0x19E, 0);
        return 2;
    }
    if (order == 5 && mode != 6) return 0;   // the chase looks for somebody itself (kBreak)
    if (order > 5) return 0;
    Shape shape;
    if (!look_around(c, shape)) return 0;
    const Frame &f = g_frame;
    const std::uint32_t squad = ld8(man + 0x238), place = ld8(man + 0x233);
    if (squad >= kSquads || place >= shape.members) return 0;
    const int a = f.slot_of[squad * shape.members + place];
    if (a < 0 || f.entries[a].ptr != man) return 0;
    const Timed timed(c);
    ++g_stats.thinks;
    const Entry &m = f.entries[a];
    if (lds16(man + 0x21C) <= 0) return 0;

    int ordered = -1;
    std::uint32_t answer = 0;
    float reach = kNear;
    if (order != 5) {
        // Contact: his squad is not in a fight.
        if (!parts().contact || order == 4 || (ld32(c.r[28].w[0] - 0x7A70u) & 0x24u)) return 0;
        static const std::uint32_t at = leader_offset();
        const float leash = leader_reach(shape.members);
        const std::uint32_t lead = at ? ld32(row + ld8(row + at) * 4u) : 0;
        if (!good(lead) || lead == man || ld8(lead + 0x232) == 0 || ld8(lead + 0x23A) != 0) return 0;
        const float from_leader = std::hypot(fl(lead + 0x150) - m.x, fl(lead + 0x158) - m.z);
        const float touch = order < 2 ? kContactStanding : kContactMoving;
        reach = std::min(kNear, touch * 1.5f);
        const bool at_it = mode == 6 && m.goes >= 0 && from_leader < leash - kLeash && between(m, f.entries[m.goes]) < std::min(touch * 2.2f, kNear);
        if (!at_it) {
            if (from_leader > leash - kLeashStart) return 0;
            const int b = choose(c, a, touch, -1);
            if (b < 0) {
                const int own = record_of(man);
                if (!parts().settle || own < 0 || mode >= 4) return 0;
                int men = 0;
                for (std::uint32_t p = 0; p < shape.members; ++p) men += f.slot_of[squad * shape.members + p] >= 0;
                if (!settle(man, lead, squad, g_memory[own], men)) return 0;
                ++g_stats.settled;
                return 2;
            }
            take(a, b);
            st8(man + 0x237, 6);
            ++g_stats.contact_new;
            return 1;
        }
        ++g_stats.contact_on;
        answer = 1;
    } else {
        const std::uint32_t side = ld8(entry + 0x34), index = ld8(entry + 0x38);
        if (side < 2 && index < kEntriesPerSide) ordered = ld8(kSquadTable + ((side ^ 1u) * kEntriesPerSide + index) * kEntry + 0x39);
        if (m.goes < 0) return 0;
    }

    // He is in a fight. Not while he strikes, and what he set out to do he may finish.
    if (attacking(man)) return answer;
    const std::uint8_t type = ld8(man + 0x231);
    if (type == 2 || type == 3 || type == 4) return answer;   // archers and riders have routines of their own
    const int r = record_of(man);
    if (r < 0) return answer;
    Memory &mem = g_memory[r];
    const std::uint64_t now = frame_count();
    if (parts().turn && f.entries[m.goes].kind == 0) {
        // They come at a player in turns, as many as there are after him: with everybody standing close
        // instead of pacing about, their lots alone would have him hit two or three times as often.
        const int p = m.goes;
        int at_him = 0;
        for (int k = f.first_on[p]; k >= 0; k = f.entries[k].next_on)
            at_him += k != a && f.entries[k].kind == 7 && between(f.entries[k], f.entries[p]) < 460.0f && (attacking(f.entries[k].ptr) || means_to_strike(f.entries[k].ptr));
        std::uint64_t &next = g_next_strike[ld8(f.entries[p].ptr + 0x238) == ld8(ld32(0x004B0434u) + 0x238) && ld32(0x004B0434u) == f.entries[p].ptr ? 1 : 0];
        if (next > now + 1000) next = 0;   // (another battle, or a saved state)
        const bool his_turn = mem.turn_at && now >= mem.turn_at && now - mem.turn_at < 150;
        bool wait = at_him >= (kPlayerTurns ? kPlayerTurns : hardness().at_once);
        if (!wait && !his_turn) {
            if (now < next) wait = true;
            else if (means_to_strike(man)) mem.turn_at = now, next = now + pause_between() * (75 + dice(50)) / 100;
            else next = now + 8;   // he may draw his lots; the next man after him
        }
        if (wait) {
            st8(man + 0x23D, static_cast<std::uint8_t>(ld8(man + 0x23D) & ~0x74u));
            if (lds16(man + 0x224) < 16) st16(man + 0x224, static_cast<std::uint16_t>(16u + dice(24)));   // no lots until then
            ++g_stats.players;
        }
    }
    if (resting) st8(man + 0x23D, static_cast<std::uint8_t>(ld8(man + 0x23D) & ~0x74u));   // he would only push from behind
    if (means_to_strike(man)) {
        if (!mem.ready_at || now < mem.ready_at) mem.ready_at = now;
        if (now - mem.ready_at < 120) return charge(c, m, f.entries[m.goes]) ? 2 : answer;
        st8(man + 0x23D, static_cast<std::uint8_t>(ld8(man + 0x23D) & ~0x74u));   // he never got there
    }
    mem.ready_at = 0;

    int t = m.goes;
    const int before = nearer(a, t);
    if (parts().ranks && ((resting && between(m, f.entries[t]) > 130.0f) || held_up(a, t))) {
        ++g_stats.blocked;
        const int b = parts().keep ? choose(c, a, reach, ordered) : -1;
        if (b >= 0 && b != t && !held_up(a, b) && cost(m, f.entries[b], ordered, f.after[b]) < cost(m, f.entries[t], ordered, before) + kSwitchBlocked) {
            take(a, b);
            ++g_stats.changed;
            return answer;
        }
        ++g_stats.waits;
        wait_for(m, f.entries[t]);
        return 2;
    }
    if (parts().keep && !(before < enough(f.entries[t]) && between(m, f.entries[t]) < 200.0f)) {
        const int b = choose(c, a, reach, ordered);
        if (b >= 0 && b != t && cost(m, f.entries[b], ordered, f.after[b]) + kSwitch < cost(m, f.entries[t], ordered, before)) {
            take(a, b);
            ++g_stats.changed;
            t = b;
        }
    }
    // His turn: within the fighting distance of somebody nobody strikes at. The game lets a soldier
    // of a low level wait 9 times out of 10 (0x282B13), 80 frames and more each time.
    const Entry &e = f.entries[t];
    if (parts().turn && e.kind != 0 && between(m, e) < 460.0f) {
        const std::uint8_t level = ld8(man + 0x230);
        const std::uint32_t waits = level < 24 ? ld8(0x00282B13u + level * 12u) : 50u;
        if (!mem.went_in || now < mem.went_in || now - mem.went_in > static_cast<std::uint64_t>(kTurnFrames + kTurnWaits * static_cast<float>(waits)) + static_cast<std::uint32_t>(r) % 60u) {
            int at_him = 0;
            for (int k = f.first_on[t]; k >= 0; k = f.entries[k].next_on)
                at_him += k != a && between(f.entries[k], e) < 460.0f && (attacking(f.entries[k].ptr) || means_to_strike(f.entries[k].ptr));
            if (at_him < 1 + (kTurnMore > 0 ? f.after[t] / kTurnMore : 0)) {
                mem.went_in = now;
                mem.ready_at = now;
                st8(man + 0x23D, static_cast<std::uint8_t>((ld8(man + 0x23D) & ~0x0Au) | 0x10u));   // the common strike
                st16(man + 0x224, 1);                                                              // no lots this time (0x187900)
                ++g_stats.turns;
                if (charge(c, m, e)) return 2;
            }
        }
    }
    return answer;
}

// ---- Stepping aside (0x18A520) ----
// a0 = the man, ra = who asks. Returns 1 when it is done here, 0 for the game's routine.
std::uint32_t aside(Cpu &c) {
    const std::uint32_t man = c.r[4].w[0], from = c.r[31].w[0];
    // Only while he waits in a fight on foot; walls in his way (0x189A08, 0x1883C8) stay the game's.
    if (from != 0x00186CACu && from != 0x001870D0u && from != 0x00187AC8u && from != 0x00187DA8u && from != 0x00188310u && from != 0x0018878Cu) return 0;
    if (!parts().aside || !good(man) || ld8(man + 0x232) != 7) return 0;
    Shape shape;
    if (!look_around(c, shape)) return 0;
    const Frame &f = g_frame;
    const std::uint32_t squad = ld8(man + 0x238), place = ld8(man + 0x233);
    if (squad >= kSquads || place >= shape.members) return 0;
    const int a = f.slot_of[squad * shape.members + place], r = record_of(man);
    if (a < 0 || r < 0 || f.entries[a].ptr != man) return 0;
    const Timed timed(c);
    ++g_stats.asides;
    const Entry &m = f.entries[a];
    Memory &mem = g_memory[r];
    const std::uint64_t now = frame_count();
    const float facing = fl(man + 0x44);
    constexpr float kTurn = 1.39626f;   // 80 degrees, as the game's for soldiers
    const std::int16_t action = lds16(man + 0x3C);
    const int going = action == 0x0A || action == 0x73 || action == 0x46 ? 1 : action == 0x09 || action == 0x72 || action == 0x45 ? -1 : 0;
    auto free_way = [&](int way, float reach) { return room(a, std::sin(facing + kTurn * static_cast<float>(way)), std::cos(facing + kTurn * static_cast<float>(way)), reach); };
    if (going && free_way(going, 112.0f)) {
        mem.way = static_cast<std::int8_t>(going);
        mem.way_at = now;
        ++g_stats.same_way;
        return 0;
    }
    int way = 0;
    if (!going) {
        const bool lately = mem.way && now >= mem.way_at && now - mem.way_at < 600;
        const int first = lately ? mem.way : dice(2) ? 1 : -1;
        auto open = [&](int w) {
            if (!free_way(w, 170.0f)) return false;
            const float s = std::sin(facing + kTurn * static_cast<float>(w)), k = std::cos(facing + kTurn * static_cast<float>(w));
            return !blocked(g_guest, c, m.x, m.z, m.x + 200.0f * s, m.z + 200.0f * k, m.y);
        };
        if (open(first)) way = first;
        else if (!lately && open(-first)) way = -first;
    }
    if (way) {
        mem.way = static_cast<std::int8_t>(way);
        mem.way_at = now;
        const float angle = facing + kTurn * static_cast<float>(way);
        st16(man + 0x19C, static_cast<std::uint16_t>(static_cast<std::int16_t>(127.0f * std::sin(angle))));
        st16(man + 0x19E, static_cast<std::uint16_t>(static_cast<std::int16_t>(127.0f * std::cos(angle))));
        ++g_stats.steps;
        return 1;
    }
    if (mem.way && now - mem.way_at > 240) mem.way = 0;   // hemmed in for long: either way will do the next time
    st16(man + 0x19C, 0);
    st16(man + 0x19E, 0);
    ++g_stats.stands;
    return 1;
}

// ---- A blow at a player ----
// a0 = who strikes, a1 = who is in its way.
bool lands(const Cpu &c) {
    const std::uint32_t by = c.r[4].w[0], man = c.r[5].w[0];
    if (record_of(by) < 0 || record_of(man) < 0 || ld8(man + 0x232) != 0 || ld8(by + 0x234) == ld8(man + 0x234)) return true;
    const std::uint8_t kind = ld8(by + 0x232);
    static const bool all = std::getenv("PS2_DW3_LANDS") && std::getenv("PS2_DW3_LANDS")[0] == '0';
    if (all) return true;
    struct Struck {
        std::uint64_t at = 0, stray = 0, sergeant = 0, officer = 0;
        std::uint32_t by = 0, officer_by = 0;
    };
    static Struck struck[2];
    Struck &s = struck[man == ld32(0x004B0434u) ? 1 : 0];
    const std::uint64_t now = frame_count();
    const Hardness &hard = hardness();
    if (now < s.at || now < s.officer) s = Struck{};   // (another battle, or a saved state)
    if (kind != 6 && kind != 7) {
        if (s.officer && s.officer_by != by && now - s.officer < hard.officer) return false;
        s.officer = now;
        s.officer_by = by;
        return true;
    }
    if (s.by == by && now - s.at < 60) return s.at = now, true;   // the rest of the same man's blows
    if (s.by && now - s.at < hard.moment) return false;
    if (kind == 6 && s.sergeant && now - s.sergeant < hard.sergeant) return false;
    const std::uint8_t mode = ld8(by + 0x237);
    const bool meant = (mode == 5 || mode == 6) && ld8(by + 0x236) == ld8(man + 0x238) && ld8(by + 0x235) == ld8(man + 0x233);
    if (!meant) {
        if (s.stray && now - s.stray < hard.stray) return false;
        s.stray = now;
    }
    if (kind == 6) s.sergeant = now;
    s.at = now;
    s.by = meant ? by : ~0u;   // (of a stray combination only the first)
    return true;
}

// ---- A chasing man looks for an enemy (before the walk at 0x184680) ----
// s5 = the man, s6 = the squad his was ordered onto. v0 = 1, s3 = the place and s6 = the squad of the
// one he takes; v0 = 0: the game's walk.
void chase(Cpu &c) {
    const std::uint32_t man = c.r[21].w[0], squad = c.r[22].w[0];
    if (!good(man) || squad >= kSquads || ld8(man + 0x232) != 7) return;
    Shape shape;
    if (!look_around(c, shape)) return;
    Frame &f = g_frame;
    const std::uint32_t own = ld8(man + 0x238), place = ld8(man + 0x233);
    if (own >= kSquads || place >= shape.members) return;
    const int a = f.slot_of[own * shape.members + place];
    if (a < 0 || f.entries[a].ptr != man) return;
    const Timed timed(c);
    ++g_stats.chases;
    f.leave(a);
    int b = -1;
    const std::uint8_t type = ld8(man + 0x231);
    if (type == 2 || type == 3 || type == 4) {
        // Archers and riders reach much farther: the nearest of the ordered squad that is not crowded.
        float least = 1.0e30f;
        for (std::uint32_t p = 0; p < shape.members; ++p) {
            const int k = f.slot_of[squad * shape.members + p];
            if (k < 0 || f.entries[k].army == f.entries[a].army || f.entries[k].kind == 0) continue;
            const float s = cost(f.entries[a], f.entries[k], static_cast<int>(squad), f.after[k]);
            if (s < least) {
                least = s;
                b = k;
            }
        }
        if (b >= 0 && !g_guest.reach(c, man, f.entries[b].ptr)) b = -1;
    } else {
        b = choose(c, a, kNear, static_cast<int>(squad));
    }
    if (b < 0) return;
    f.join(a, b);
    set32(c.r[19], f.entries[b].place);
    set32(c.r[22], f.entries[b].squad);
    set32(c.r[2], 1);
    ++g_stats.picked;
    if (f.entries[b].squad != squad) ++g_stats.other_squad;
}

}  // namespace

// How long the member lists are (members a squad, bytes a row), for dw3_squads.cpp.
bool lists_shape(std::uint32_t &members, std::uint32_t &row) {
    const Shape s = read_shape();
    if (!s.ok) return false;
    members = s.members;
    row = s.row;
    return true;
}

bool on_break(Cpu &c, std::uint32_t pc) {
    if (pc == kFormBreak1 || pc == kFormBreak2) {
        if (&c == &g_cpu && form_check_on()) form_check(c, pc);
        return true;
    }
    if (pc == kLandsBreak) {
        if (&c == &g_cpu && enabled() && !lands(c)) set32(c.r[2], 0);
        return true;
    }
    if (pc != kBreak && pc != kThinkBreak && pc != kCircleBreak) return false;
    if (&c != &g_cpu || !enabled()) return true;   // v0 stays 0: the game's own way
    if (pc == kBreak) chase(c);
    else set32(c.r[2], pc == kThinkBreak ? think(c) : aside(c));
    return true;
}

}  // namespace ps2::target
