// DW3 XL: which squads have their soldiers on the field, and how many of them (dw3xl/patch_elf.py
// SQUADS_HOOK).
//
// A squad is a marker on the map until its people are made. The game does that within 6,000 units of
// the player and takes them away beyond, in the order of its list, while there is room. Its own
// soldiers were drawn to 5,000 units, so nobody saw it happen. With the view distance at 5 they are
// drawn to 25,000, and with 40 or 100 to a squad the room is gone after a dozen squads: the next one
// was made when somebody had died, in plain view, 3,500 to 5,500 units in front of the player.
//
// Here that is decided once a frame for all squads together:
//   who      Everybody around the player, whoever the camera looks at (and a good way to both sides
//            of the picture) as far as soldiers are drawn, then the ones further round, nearest
//            first. Who is out of the picture and no longer wanted goes back to being a marker.
//   how many A squad far away gets a part of its people, one near by all of them, as far as the
//            room (battle_size) goes; the room is shared so that every squad in reach has some. The
//            others wait in reserve and join it on their way here or while nobody looks.
//   where    Nobody appears in the picture nearer than kPop, except when a squad has waited long.
// The reserve is invisible to the game (kReserve, a word for each squad in unused memory: how many,
// and the health of each). It is added again wherever the game turns a squad back into a marker,
// which it also does for the squads in an interim save.
//
// PS2_DW3_SQUADS=0 leaves it all to the game. PS2_DW3_SQUAD_LOG=<file>: see log_squads().
#include "ps2/generated.hpp"
#include "ps2/memory.hpp"
#include "ps2/settings.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <vector>

namespace ps2::target { bool lists_shape(std::uint32_t &members, std::uint32_t &row); }   // dw3_target.cpp

namespace ps2::squads {

namespace {

constexpr std::uint32_t kAskBreak = 0x06069D04u;     // patch_elf.py SQUADS_CAVE + 4: should this squad have its people?
constexpr std::uint32_t kMarkerBreak = 0x06069D48u;  // SQUADS_BACK_CAVE + 8: a squad has just become a marker
constexpr std::uint32_t kMetBreak = 0x06069D84u;     // SQUADS_MET_CAVE + 4: a stage's script asks whether an officer is there
constexpr std::uint32_t kTroopsBreak = 0x06069DA4u;  // SQUADS_TROOPS_CAVE + 4: a squad's people are added to the TROOPS bar
constexpr std::uint32_t kSortBreak = 0x06069DC4u;    // SLOTS_CAVE + 4: the list of who is, or wants to be, on screen
constexpr std::uint32_t kAgainBreak = 0x06069E04u;   // AGAIN_CAVE + 4: no new frame at this vertical blank
constexpr std::uint32_t kSpawnAsks = 0x001BC98Cu;    // the return address in the pass that makes them
constexpr std::uint32_t kReserve = 0x060B2800u;      // a word for each entry: people | their health << 16
constexpr std::uint32_t kSquadTable = 0x002F2570u, kEntry = 0x48u, kPerSide = 255u, kEntries = 2 * kPerSide;
constexpr std::uint32_t kLists = 0x002D0650u, kPool = 0x002D0640u, kRecord = 0x290u, kPoolRecords = settings::kMaxPool;
constexpr std::uint32_t kModeFlags = 0x002D0700u, kBattleKind = 0x0033490Cu;
constexpr std::uint32_t kPeopleCount = 0x7F18u, kArmyCounts = 0x7F1Au;
constexpr std::uint32_t kFree = 0x4Au, kRows = 0x48u;
constexpr std::uint32_t kViewMatrix = 0x00369AC0u;    // player 1's world to screen matrix, rows of four floats
constexpr std::uint32_t kSoldierDepth = 0x0053A67Cu;  // how far away soldiers are drawn (5000), before the soldier distance setting
constexpr std::uint32_t kSoldierRangeWord = 0x7F08u;
constexpr std::uint32_t kMakeMan = 0x001BCE40u, kUnitMatrix = 0x0019B910u, kTurnMatrix = 0x0019BB00u, kSquadFlag = 0x0010FDF0u;
constexpr std::uint32_t kLeaveSlot = 0x00114B30u, kLeaveHorse = 0x00150B60u;
constexpr std::uint32_t kSentinel = 0x0A7FFFE0u;
constexpr std::int32_t kBudget = 0x40000000;

float tuned(const char *name, float fallback) {
    const char *e = std::getenv(name);
    return e ? static_cast<float>(std::atof(e)) : fallback;
}
const float kNear = 6500.0f, kNearStay = 8000.0f;              // around the player everybody is there, as in the game
const float kRound = tuned("PS2_DW3_SQUADS_ROUND", 12000.0f);  // further round, if there is room: the camera may turn
const float kPop = tuned("PS2_DW3_SQUADS_POP", 6500.0f);       // nobody appears in the picture nearer than this
const float kWhole = 7000.0f, kThin = 14000.0f;                // a squad has everybody within the first, a quarter beyond the second
const float kBeside = 3500.0f;                                 // these have everybody before others get more than a few
constexpr std::uint32_t kLeast = 9;                            // and never fewer than the game's own squads
constexpr std::uint64_t kLinger = 180, kWaits = 600;           // frames
constexpr int kJoinFrame = 6, kLeaveFrame = 60;                // people who join or leave squads that are there, at most, a frame

bool good(std::uint32_t p) { return p >= 0x00100000u && p < 0x08000000u; }
float fl(std::uint32_t a) { return std::bit_cast<float>(ld32(a)); }
std::int16_t lds16(std::uint32_t a) { return static_cast<std::int16_t>(ld16(a)); }

struct View {
    float m[4][4];
    float depth = 0, side = 1;
    void read() {
        for (std::uint32_t r = 0; r < 4; ++r)
            for (std::uint32_t k = 0; k < 4; ++k) m[r][k] = fl(kViewMatrix + r * 16 + k * 4);
        depth = fl(kSoldierDepth) * fl(kSoldierRangeWord);
        side = std::sqrt(m[0][0] * m[0][0] + m[1][0] * m[1][0] + m[2][0] * m[2][0]);
    }
    float across(float x, float y, float z) const { return m[0][0] * x + m[1][0] * y + m[2][0] * z + m[3][0]; }
    float ahead(float x, float y, float z) const { return m[0][3] * x + m[1][3] * y + m[2][3] * z + m[3][3]; }
    // One man, as the game's own test (0x114800) decides, without its margins.
    bool sees(float x, float y, float z) const {
        const float w = ahead(x, y, z), up = m[0][1] * x + m[1][1] * y + m[2][1] * z + m[3][1];
        return w > 100.0f && w < depth && std::fabs(across(x, y, z)) < w && std::fabs(up) < w;
    }
    // Anybody within r of the spot, whatever his height; wider: so much more to both sides.
    bool touches(float x, float y, float z, float r, float wider = 0.0f) const {
        const float w = ahead(x, y, z);
        return w > -r && w - r < depth && std::fabs(across(x, y, z)) < std::max(w, 0.0f) * (1.0f + wider) + r * side;
    }
};

// The game's routines on registers of our own.
struct Guest {
    Cpu w;
    std::int64_t spent = 0;
    std::uint32_t call(const Cpu &c, std::uint32_t fn, std::initializer_list<std::uint32_t> args, std::uint32_t sp, float f12 = 0.0f) {
        w = c;
        w.budget = kBudget;
        int r = 4;
        for (const std::uint32_t a : args) set32(w.r[r++], a);   // a0-a3, t0-t3
        set32(w.r[29], sp);
        set32(w.r[31], kSentinel);
        w.f[12] = std::bit_cast<std::uint32_t>(f12);
        w.pc = fn;
        while (w.pc != kSentinel && !(w.pc & kUnwind)) dispatch(w, 0, 0);
        spent += kBudget - w.budget;
        return w.r[2].w[0];
    }
};
Guest g_guest;

struct Shape {
    std::uint32_t members = 0, row = 0;
};

// Where the formations' places are (the game's own table, or the wider ones), from the routine that
// makes a man: 0x1BCF70 sll v0,a0,A; addu v0,v0,a0; sll v1,v0,S; lui/addiu v0. A place is 16 bytes, x at +0, z at +8.
std::uint32_t formation_place(std::uint32_t unit, std::uint32_t place) {
    const std::uint32_t kind = ld8(unit + 0x13), formation = kind == 2 || kind == 3 ? 1u : 0u;
    const std::uint32_t a = (ld32(0x001BCF70u) >> 6) & 31u, s = (ld32(0x001BCF80u) >> 6) & 31u;
    const std::uint32_t base = (ld32(0x001BCF84u) << 16) + static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(ld32(0x001BCF8Cu) & 0xFFFFu)));
    return base + ((((formation << a) + formation) << s)) + place * 16;
}

struct Squad {
    std::uint32_t at = 0, e = 0;  // its entry in the table, and which one that is
    int real = -1;                // its row in the lists, when its people are there
    std::uint32_t side = 0, alive = 0, reserve = 0, target = 0;
    float x = 0, z = 0, away = 0, cost = 0;
    bool forced = false, drawn = false, near = false, round = false;
};

struct Past {
    std::uint64_t wanted = 0, waits = 0;
};

struct State {
    std::uint64_t frame = ~0ull;
    bool active = false;
    Shape shape;
    View view, coming;   // the picture, and where it will be in a few frames
    std::vector<Squad> squads;                   // everyone who is, or may be, on the field
    std::array<int, kEntries> of{};              // entry -> squads, or -1
    std::array<std::int16_t, kEntries> want{};   // the people it should have; 0 = stays (or becomes) a marker
    std::array<Past, kEntries> past{};
    std::array<std::uint64_t, kEntries> held{};  // the frame its reserve was last taken from the marker
    std::uint32_t joined = 0, left = 0, made = 0, back = 0;
    std::uint64_t micro = 0, frames = 0;
    std::uint32_t copy = 0;   // the table in the last interim save
};
State g;

std::uint32_t reserve_of(std::uint32_t e) { return ld32(kReserve + e * 4) & 0xFFFFu; }
std::uint32_t health_of(std::uint32_t e) { return ld32(kReserve + e * 4) >> 16; }
void set_reserve(std::uint32_t e, std::uint32_t people, std::uint32_t health) { st32(kReserve + e * 4, people ? people | (health << 16) : 0u); }

// The reserve counts again as people of the marker at `at` (the squad's entry, or its copy in a save).
void give_back(std::uint32_t at, std::uint32_t e) {
    const std::uint32_t people = reserve_of(e);
    if (!people || ld8(at + 0x2A) == 0) return;   // beaten, or without its leader: gone, and so are they
    st8(at + 0x2A, static_cast<std::uint8_t>(std::min<std::uint32_t>(255u, ld8(at + 0x2A) + people)));
    const std::uint16_t all = static_cast<std::uint16_t>(std::min<std::uint32_t>(0x7FFFu, ld16(at + 0x30) + people * health_of(e)));
    st16(at + 0x30, all);
    st16(at + 0x32, all);
}

// The marker keeps `people`; the others go into reserve. Its people are then made from this.
void hold_back(std::uint32_t at, std::uint32_t e, std::uint32_t people) {
    const std::uint32_t all = ld8(at + 0x2A);
    if (people < 1 || people >= all) return;
    const int health = std::max(0, lds16(at + 0x30) - lds16(at + 0x2E)) / static_cast<int>(all - 1);
    if (health < 1) return;
    set_reserve(e, all - people, static_cast<std::uint32_t>(health));
    st8(at + 0x2A, static_cast<std::uint8_t>(people));
    const std::uint16_t now = static_cast<std::uint16_t>(lds16(at + 0x2E) + health * static_cast<int>(people - 1));
    st16(at + 0x30, now);
    st16(at + 0x32, now);
}

// Whether this one is, or may be, in the picture: he holds one of the game's draw slots, or stands where the camera looks.
bool shows(std::uint32_t man) { return ld32(man + 0x34) != 0 || g.view.touches(fl(man + 0x150), fl(man + 0x154), fl(man + 0x158), 150.0f, 0.05f); }

std::uint32_t row_of(const Squad &s) { return ld32(kLists) + static_cast<std::uint32_t>(s.real) * g.shape.row; }

void add_to(std::uint32_t at, int n) { st16(at, static_cast<std::uint16_t>(ld16(at) + n)); }

// One man of the reserve joins his squad, at his place in the formation. False when there is no
// room, or when his place is in the picture and near (unless anywhere).
bool join(const Cpu &c, Squad &s, bool anywhere) {
    const std::uint32_t row = row_of(s), first = ld8(row + g.shape.members * 4 + 9), pool = ld32(kPool);
    const std::uint32_t lead = first < g.shape.members ? ld32(row + first * 4) : 0;
    if (!good(lead) || ld8(lead + 0x23A) != 0) return false;
    std::uint32_t place = 1;
    while (place < g.shape.members && ld32(row + place * 4) != 0) ++place;
    if (place >= g.shape.members) return false;
    const float turned = fl(lead + 0x44);
    if (!anywhere) {
        const std::uint32_t spot = formation_place(ld32(s.at), place);
        const float ox = fl(spot), oz = fl(spot + 8), cs = std::cos(turned), sn = std::sin(turned);
        const float x = fl(lead + 0x150) + ox * cs + oz * sn, z = fl(lead + 0x158) - ox * sn + oz * cs;
        if (std::hypot(x - fl(pool + 0x150), z - fl(pool + 0x158)) < kPop && g.view.touches(x, fl(lead + 0x154), z, 150.0f, 0.05f)) return false;
    }
    static std::uint32_t from = 0;   // the search goes on where the last one ended
    std::uint32_t man = 0;
    for (std::uint32_t i = 0; i < kPoolRecords && !man; ++i) {
        const std::uint32_t k = (from + i) % kPoolRecords, r = pool + k * kRecord;
        if (ld8(r + 0x238) == kFree && ld8(r + 0x233) == g.shape.members) man = r, from = k + 1;
    }
    if (!man) return false;
    // The game makes him from the marker, which has stood still since the squad's people came.
    const std::uint32_t kept[] = {ld32(s.at + 4), ld32(s.at + 8), ld32(s.at + 0x1C)};
    const std::uint16_t cell = ld16(s.at + 0x22);
    st32(s.at + 4, ld32(lead + 0x150));
    st32(s.at + 8, ld32(lead + 0x158));
    st32(s.at + 0x1C, ld32(lead + 0x44));
    st8(s.at + 0x22, ld8(lead + 0x218));
    st8(s.at + 0x23, ld8(lead + 0x219));
    const std::uint32_t sp = (c.r[29].w[0] - 0x200u) & ~15u, matrix = sp + 0x100u, health = health_of(s.e);
    g_guest.call(c, kUnitMatrix, {matrix}, sp);
    g_guest.call(c, kTurnMatrix, {matrix, matrix}, sp, turned);
    const std::uint32_t flag = g_guest.call(c, kSquadFlag, {s.at}, sp) & 0xFFu;
    g_guest.call(c, kMakeMan, {s.at, man, matrix, health, place, 0u, flag}, sp);
    st32(s.at + 4, kept[0]);
    st32(s.at + 8, kept[1]);
    st32(s.at + 0x1C, kept[2]);
    st16(s.at + 0x22, cell);
    st32(row + place * 4, man);
    st8(s.at + 0x2A, static_cast<std::uint8_t>(ld8(s.at + 0x2A) + 1));
    add_to(s.at + 0x30, static_cast<int>(health));
    add_to(s.at + 0x32, static_cast<int>(health));
    add_to(kPeopleCount, 1);
    add_to(kArmyCounts + s.side * 2, 1);
    set_reserve(s.e, reserve_of(s.e) - 1, health);
    --s.reserve;
    ++s.alive;
    ++g.joined;
    return true;
}

// The last man of a squad who is not in the picture goes into reserve, as the game takes a squad's
// people away (0x1BC1C8). False when there is none.
bool leave(const Cpu &c, Squad &s) {
    const std::uint32_t row = row_of(s), lead = ld8(row + g.shape.members * 4 + 9);
    for (std::uint32_t place = g.shape.members - 1; place >= 1; --place) {
        const std::uint32_t man = ld32(row + place * 4);
        if (!good(man) || place == lead || ld8(man + 0x23A) != 0 || ld8(man + 0x23B) == 0 || ld8(man + 0x232) != 7 || shows(man)) continue;
        const int health = lds16(man + 0x21C);
        if (health <= 0) continue;
        const std::uint32_t sp = (c.r[29].w[0] - 0x200u) & ~15u;
        if (ld8(man + 0x231) == 4) g_guest.call(c, kLeaveHorse, {ld32(man + 0x38)}, sp);
        st8(man + 0x238, kFree);
        st8(man + 0x233, static_cast<std::uint8_t>(g.shape.members));
        if (ld8(man + 0x1A2) != 0) g_guest.call(c, kLeaveSlot, {man}, sp);
        st32(row + place * 4, 0);
        const std::uint32_t people = reserve_of(s.e);
        set_reserve(s.e, people + 1, (people * health_of(s.e) + static_cast<std::uint32_t>(health)) / (people + 1));
        st8(s.at + 0x2A, static_cast<std::uint8_t>(ld8(s.at + 0x2A) - 1));
        add_to(s.at + 0x30, -health);
        add_to(s.at + 0x32, -health);
        add_to(kPeopleCount, -1);
        add_to(kArmyCounts + s.side * 2, -1);
        ++s.reserve;
        --s.alive;
        ++g.left;
        return true;
    }
    return false;
}

// The nearest of the first `people` places of a marker's formation that are in the picture, as its distance
// from the player; 1e9 when none is.
float nearest_shown(const Squad &s, std::uint32_t people, float px, float py, float pz) {
    const std::uint32_t unit = ld32(s.at);
    const float turned = fl(s.at + 0x1C), cs = std::cos(turned), sn = std::sin(turned);
    float nearest = 1e9f;
    for (std::uint32_t p = 0; p < std::min(people, g.shape.members); ++p) {
        const std::uint32_t spot = formation_place(unit, p);
        const float ox = fl(spot), oz = fl(spot + 8), x = s.x + ox * cs + oz * sn, z = s.z - ox * sn + oz * cs, d = std::hypot(x - px, z - pz);
        if (d < nearest && g.view.touches(x, py, z, 150.0f, 0.05f)) nearest = d;
    }
    return nearest;
}

float reach_of(std::uint32_t people) { return 130.0f * std::sqrt(static_cast<float>(people)); }   // from the middle to the outer men

// The people a squad gets in a round of giving out the room (0: the few it must have, 3: what its distance asks for).
std::uint32_t share(const Squad &s, int round) {
    const std::uint32_t whole = s.alive + s.reserve, least = std::min(whole, kLeast);
    const float part = std::clamp(1.0f - 0.75f * (s.away - kWhole) / (kThin - kWhole), 0.25f, 1.0f);
    const std::uint32_t most = s.forced ? whole : std::max(least, static_cast<std::uint32_t>(part * static_cast<float>(whole) + 0.5f));
    static constexpr float kRounds[] = {0.0f, 0.4f, 0.7f, 1.0f};
    if (round && s.away < kBeside) return most;   // the fight around the player comes first
    return std::max(least, static_cast<std::uint32_t>(kRounds[round] * static_cast<float>(most) + 0.5f));
}

// Who is there, who should be, and with how many: once a frame, at the first question.
void decide(const Cpu &c, bool starting) {
    const std::uint64_t now = frame_count();
    if (g.frame == now) return;
    const std::uint64_t before_this = g.frame;
    if (now < g.frame || now > g.frame + 600) g.past = {};   // another battle, or another state
    g.frame = now;
    g.active = false;
    const std::uint32_t pool = ld32(kPool), lists = ld32(kLists), kind = ld8(kBattleKind);
    if (!g.shape.members && !target::lists_shape(g.shape.members, g.shape.row)) return;
    if (!good(pool) || !good(pool + kPoolRecords * kRecord) || !good(lists)) return;
    if ((ld32(kModeFlags) & 0x400u) || kind == 0x37 || kind == 0x31 || kind == 0x63 || kind == 0x64) return;   // two players, and where the game has everybody there at all times
    if (ld8(pool + 0x238) != kRows) return;   // no player yet
    g.active = true;
    const View before = g.view;
    g.view.read();
    g.coming = g.view;
    const View &view = g.view;
    // A camera on its way round gets there faster than people can be made: they are made for the
    // picture three frames on (not after a cut).
    if (view.m[0][3] * before.m[0][3] + view.m[2][3] * before.m[2][3] > 0.7f * (view.m[0][3] * view.m[0][3] + view.m[2][3] * view.m[2][3]))
        for (int i = 0; i < 4; ++i)
            for (int k = 0; k < 4; ++k) g.coming.m[i][k] += 3.0f * (view.m[i][k] - before.m[i][k]);
    const float px = fl(pool + 0x150), py = fl(pool + 0x154), pz = fl(pool + 0x158);
    const bool far_view = view.depth > kNear;
    const std::uint32_t room = std::max<std::uint32_t>(settings::field_people_all(), 32u) - 1;   // for everybody
    const std::uint32_t room_near = std::min(room, std::max<std::uint32_t>(settings::field_people(), 32u) - 1);   // and those near the player
    std::vector<Squad> &all = g.squads;
    all.clear();
    g.of.fill(-1);
    g.want.fill(0);
    int people = ld16(kPeopleCount);   // on the field, those who are dying among them
    for (std::uint32_t e = 0; e < kEntries; ++e) {
        const std::uint32_t at = kSquadTable + e * kEntry, unit = ld32(at), id = ld8(at + 0x39);
        if (id >= kFree && reserve_of(e)) {
            // Taken from it the last time, and there was no place in the lists after all: they go back.
            // Anything else is left from another battle.
            if (g.held[e] && g.held[e] == before_this) give_back(at, e);
            set_reserve(e, 0, 0);
        }
        if (ld8(at + 0x3D) != 0 || !good(unit) || ld8(at + 0x2A) == 0) continue;
        Squad s;
        s.at = at;
        s.e = e;
        s.side = e / kPerSide;
        s.forced = ld8(unit + 0x12) == 0 || ld8(unit + 0x13) == 6;
        bool leader = true;
        if (id < kFree) {
            if (id >= kRows) continue;   // a player's own
            s.real = static_cast<int>(id);
            const std::uint32_t row = lists + id * g.shape.row, lead = ld8(row + g.shape.members * 4 + 9);
            leader = lead == 0;
            s.away = 1e9f;
            for (std::uint32_t p = 0; p < g.shape.members; ++p) {
                const std::uint32_t man = ld32(row + p * 4);
                if (!good(man)) continue;
                if (!s.drawn && shows(man)) s.drawn = true;
                if (ld8(man + 0x23A) != 0) continue;
                const float x = fl(man + 0x150), z = fl(man + 0x158);
                if (!s.alive++ || p == lead) s.x = x, s.z = z;
                s.away = std::min(s.away, std::hypot(x - px, z - pz));
            }
            if (!s.alive) continue;
            if (const std::uint32_t order = ld8(at + 0x36); order == 3 || order == 4) set_reserve(e, 0, 0);   // it runs from the field, and so do they
            s.reserve = reserve_of(e);
        } else {
            s.x = fl(at + 4), s.z = fl(at + 8);
            s.away = std::hypot(s.x - px, s.z - pz);
            s.reserve = ld8(at + 0x2A);
        }
        s.near = s.away < (s.real >= 0 ? kNearStay : kNear);
        const float r = reach_of(std::min<std::uint32_t>(s.alive + s.reserve, 40u)), wider = s.real >= 0 ? 0.8f : 0.5f;
        const bool looked_at = far_view && (view.touches(s.x, py, s.z, r, wider) || g.coming.touches(s.x, py, s.z, r, wider));
        Past &past = g.past[e];
        if (s.near || looked_at) past.wanted = now;
        // In what order they get their share of the room.
        if (s.forced) s.cost = 0.0f;
        else if (s.near) s.cost = s.away;
        else if (looked_at) s.cost = s.away + (view.touches(s.x, py, s.z, r) || g.coming.touches(s.x, py, s.z, r) ? 0.0f : 3000.0f);
        else if (s.away < std::min(kRound, view.depth)) s.cost = s.away + 10000.0f, s.round = true;
        // Without its first leader a squad is gone for good once it is a marker: it stays as far as in the game.
        else if (s.real >= 0 && (s.drawn || now - past.wanted < kLinger || (!leader && s.away < 9000.0f))) s.cost = s.away + 20000.0f, s.round = true;
        else {
            if (s.real >= 0 && !s.drawn) people -= static_cast<int>(s.alive);   // it goes in this frame
            continue;
        }
        g.of[e] = static_cast<int>(all.size());
        all.push_back(s);
    }
    static std::vector<int> order;
    order.clear();
    for (int i = 0; i < static_cast<int>(all.size()); ++i) order.push_back(i);
    std::sort(order.begin(), order.end(), [&](int a, int b) { return all[a].cost != all[b].cost ? all[a].cost < all[b].cost : a < b; });
    if (order.size() > 68) order.resize(68);   // the lists have 72 rows; a few stay free for those who are dying
    // The room is given out in four rounds: first everybody gets the few a squad must have, the
    // nearest first, then more and more of what their distance asks for. For the first time no side
    // gets more than 6 in 10, then whatever is left. First those far away, who are drawn as well as
    // counted and never get more than the extra room (field_people_all); all the rest is for those
    // near the player; and those who are only further round come last, while there are fewer than
    // battle_size.
    // Less of it while the computer has trouble with the people on screen.
    const std::uint32_t held = settings::held_people();
    const std::uint32_t room_far = room > room_near ? (room - room_near) * std::min(held, 700u) / 700u : 0;
    std::uint32_t given = 0, given_far = 0, side[2] = {};
    enum { kFarFirst, kNearNext, kRoundLast };
    for (int who = kFarFirst; who <= kRoundLast; ++who)
        for (int pass = 0; pass < 2; ++pass)
            for (int round = 0; round < (who == kRoundLast ? 1 : 4); ++round)
                for (const int i : order) {
                    Squad &s = all[i];
                    if (who != (s.near || s.forced ? kNearNext : s.round ? kRoundLast : kFarFirst)) continue;
                    const std::uint32_t to = share(s, round);
                    if (to <= s.target) continue;
                    std::uint32_t more = std::min(to - s.target, room - given);
                    if (who == kFarFirst) more = std::min(more, room_far - given_far);
                    if (who == kRoundLast) more = std::min(more, given < room_near ? room_near - given : 0u);
                    if (pass == 0) more = std::min(more, side[s.side] < room * 6 / 10 ? room * 6 / 10 - side[s.side] : 0u);
                    if (s.target == 0 && more < std::min(to, kLeast)) continue;
                    s.target += more;
                    given += more;
                    if (who == kFarFirst) given_far += more;
                    side[s.side] += more;
                }
    // The markers who should have their people. Those who would appear in the picture and near wait
    // until nobody looks, but not for ever.
    static std::vector<int> coming;
    coming.clear();
    int needed = 0;
    for (const int i : order) {
        Squad &s = all[i];
        Past &past = g.past[s.e];
        if (s.real >= 0) {
            g.want[s.e] = static_cast<std::int16_t>(s.target);
            past.waits = 0;
            if (!s.target && !s.drawn) people -= static_cast<int>(s.alive);
            continue;
        }
        if (!s.target) continue;
        if (const float shown = starting ? 1e9f : nearest_shown(s, s.target, px, py, pz); shown < kPop) {
            if (!past.waits) past.waits = now;
            if (now - past.waits < (shown < 4000.0f ? 2 * kWaits : kWaits)) continue;
        } else if (shown < kThin) {
            s.target = std::min(s.target, std::max(std::min(s.reserve, kLeast), s.target / 4));   // in the picture: a few, and the others one by one
        }
        coming.push_back(i);
        needed += static_cast<int>(s.target);
    }
    // When the room is short, people whom nobody sees leave the squads that have more than their share.
    const int most = static_cast<int>(room);
    int leaving = kLeaveFrame;
    for (std::size_t k = order.size(); k-- > 0 && leaving > 0 && people + needed > most;) {
        Squad &s = all[order[k]];
        if (s.real < 0 || s.forced || !s.target) continue;
        while (s.alive > s.target && leaving > 0 && people + needed > most && leave(c, s)) --leaving, --people;
    }
    for (const int i : coming) {
        const Squad &s = all[i];
        const int n = std::min(static_cast<int>(s.target), most - people);
        if (n < static_cast<int>(std::min(s.reserve, kLeast))) continue;
        g.want[s.e] = static_cast<std::int16_t>(n);
        people += n;
    }
    // And the reserves join, the nearest squads first, while a little room is left for new squads.
    int joining = kJoinFrame;
    const int full = most - most / 20;
    for (const int i : order) {
        if (joining <= 0) break;
        Squad &s = all[i];
        if (s.real < 0 || !s.reserve || !s.target) continue;
        const bool last = s.alive <= 2;   // hardly anybody is left of those who came
        if (last ? people >= most : (s.alive >= s.target || people >= full)) continue;
        const bool slowly = s.drawn && !last;   // in the picture they come one at a time
        if (slowly && (now + s.e) % 4 != 0) continue;
        for (int n = slowly ? 1 : 3; n > 0 && joining > 0 && s.reserve && (last || s.alive < s.target); --n) {
            if (!join(c, s, last && s.away > 2500.0f)) break;
            --joining, ++people;
        }
    }
}

// PS2_DW3_RIDE=<units a frame>: test aid, carries the player across the map from one enemy squad to
// another, through everything, as fast as a horse runs (about 30).
void ride() {
    static const float speed = tuned("PS2_DW3_RIDE", 0.0f);
    if (speed <= 0.0f) return;
    const std::uint32_t pool = ld32(kPool);
    if (!good(pool) || ld8(pool + 0x238) != kRows) return;
    static std::uint32_t aim = 0;
    static float heading = 0;
    static bool first = true;
    const float x = fl(pool + 0x150), z = fl(pool + 0x158);
    if (first) heading = fl(pool + 0x44), first = false;
    float tx = 0, tz = 0;
    for (std::uint32_t tries = 0; tries < kPerSide; ++tries) {
        const std::uint32_t at = kSquadTable + (kPerSide + aim % kPerSide) * kEntry;
        tx = fl(at + 4), tz = fl(at + 8);
        if (ld8(at + 0x3D) == 0 && ld8(at + 0x2A) != 0 && good(ld32(at)) && std::hypot(tx - x, tz - z) > 1500.0f) break;
        aim += 7;
    }
    const float turn = std::remainder(std::atan2(tx - x, tz - z) - heading, 6.2831853f);
    heading = std::remainder(heading + std::clamp(turn, -0.03f, 0.03f), 6.2831853f);
    const std::uint32_t nx = std::bit_cast<std::uint32_t>(x + speed * std::sin(heading)), nz = std::bit_cast<std::uint32_t>(z + speed * std::cos(heading));
    st32(pool + 0x44, std::bit_cast<std::uint32_t>(heading));
    st32(pool + 0x50, nx), st32(pool + 0x150, nx), st32(pool + 0x58, nz), st32(pool + 0x158, nz);
}

struct Seen {
    std::uint32_t people = 0, visible = 0;
    float nearest = 1e9f, nearest_visible = 1e9f;
};

// PS2_DW3_SQUAD_LOG=<file>: test aid. A line for every squad whose people come or go: vblank, "made",
// "gone" or "dead", side, entry, people, how many of them are in the picture (for "made": in a part of it
// that had been in the picture for six frames), the nearest one's distance from the player, and the nearest one's in the picture; "man" lines for single people who join a
// squad, or leave one alive, in the picture. Once a second the state of the field.
void log_squads() {
    static const char *path = std::getenv("PS2_DW3_SQUAD_LOG");
    if (!path) return;
    static std::FILE *out = std::fopen(path, "w");
    if (!out) return;
    struct Man {
        std::uint8_t squad = kFree, place = 0;
        bool dying = false, visible = false;
    };
    static std::array<std::uint8_t, kEntries> before{};
    static std::array<Seen, kFree> last{};
    static std::vector<Man> men(kPoolRecords);
    static bool first = true;
    const std::uint32_t pool = ld32(kPool);
    if (!good(pool) || !good(pool + kPoolRecords * kRecord) || ld8(pool + 0x238) != kRows) return;
    const unsigned long long now = frame_count();
    const float px = fl(pool + 0x150), pz = fl(pool + 0x158);
    static std::array<View, 6> views;   // the pictures before: where nobody had looked yet, nobody saw them come
    View view;
    view.read();
    if (first) views.fill(view);
    const auto watched = [&](float x, float y, float z) { return std::all_of(views.begin(), views.end(), [&](const View &v) { return v.sees(x, y, z); }); };
    std::array<Seen, kFree> seen{};
    std::array<bool, kFree> fresh{}, there{};
    for (std::uint32_t e = 0; e < kEntries; ++e)
        if (const std::uint8_t id = ld8(kSquadTable + e * kEntry + 0x39); id < kFree) there[id] = true, fresh[id] = id != before[e];
    std::uint32_t people = 0, drawn = 0, visible = 0, waiting = 0, close = 0, around = 0;
    for (std::uint32_t i = 0; i < kPoolRecords; ++i) {
        const std::uint32_t r = pool + i * kRecord, squad = ld8(r + 0x238), place = ld8(r + 0x233);
        Man &was = men[i];
        if (squad >= kFree) {
            if (!first && was.squad < kFree && !was.dying && was.visible && there[was.squad] && !fresh[was.squad]) std::fprintf(out, "%llu man left %u\n", now, was.squad);
            was = {};
            continue;
        }
        const float x = fl(r + 0x150), y = fl(r + 0x154), z = fl(r + 0x158), d = std::hypot(x - px, z - pz);
        const bool dying = ld8(r + 0x23A) != 0;
        const bool sees = view.sees(x, y + 100.0f, z) && (!fresh[squad] || watched(x, y + 100.0f, z));
        if (!first && (was.squad != squad || was.place != place) && !fresh[squad] && sees && watched(x, y + 100.0f, z)) std::fprintf(out, "%llu man joins %u %.0f\n", now, squad, static_cast<double>(d));
        was = {static_cast<std::uint8_t>(squad), static_cast<std::uint8_t>(place), dying, sees};
        if (dying) continue;
        ++people;
        close += d < 3000.0f, around += d < 6500.0f;
        drawn += ld32(r + 0x34) != 0;
        visible += sees;
        Seen &s = seen[squad];
        ++s.people;
        s.nearest = std::min(s.nearest, d);
        if (sees) {
            ++s.visible;
            s.nearest_visible = std::min(s.nearest_visible, d);
        }
    }
    std::uint32_t real[2] = {}, marks[2] = {}, empty = 0;
    float next = 1e9f;   // the nearest marker in the picture: somebody who should be seen and is not
    for (std::uint32_t e = 0; e < kEntries; ++e) {
        const std::uint32_t at = kSquadTable + e * kEntry, side = e / kPerSide;
        const std::uint8_t id = ld8(at + 0x39);
        const bool live = ld8(at + 0x3D) == 0 && ld8(at + 0x2A) != 0 && good(ld32(at));
        if (live && id < kFree) ++real[side], waiting += reserve_of(e);
        if (live && id >= kFree) {
            const float x = fl(at + 4), z = fl(at + 8);
            ++marks[side];
            if (view.touches(x, fl(pool + 0x154), z, 0.0f)) ++empty, next = std::min(next, std::hypot(x - px, z - pz));
        }
        if (!first && id != before[e]) {
            const bool made = id < kFree;
            const Seen &s = made ? seen[id] : last[std::min<std::uint32_t>(before[e], kFree - 1)];
            std::fprintf(out, "%llu %s %u %u %u %u %.0f %.0f %d\n", now, made ? "made" : live ? "gone" : "dead", side, e % kPerSide, s.people, s.visible, static_cast<double>(s.nearest),
                         static_cast<double>(s.nearest_visible), ld8(at + 0x36));
        }
        before[e] = id;
    }
    last = seen;
    std::rotate(views.begin(), views.begin() + 1, views.end());
    views.back() = view;
    first = false;
    if (now % 60 == 0) {
        std::fprintf(out, "%llu state people %u drawn %u visible %u real %u %u marks %u %u unseen %u from %.0f waiting %u joined %u left %u at %.0f %.0f us %llu cycles %lld close %u around %u\n", now, people, drawn, visible, real[0],
                     real[1], marks[0], marks[1], empty, static_cast<double>(std::min(next, 99999.0f)), waiting, g.joined, g.left, static_cast<double>(px), static_cast<double>(pz),
                     static_cast<unsigned long long>(g.frames ? g.micro / g.frames : 0), static_cast<long long>(g.frames ? g_guest.spent / static_cast<std::int64_t>(g.frames) : 0), close, around);
        // How the room is shared: squads, people there and people meant to be there, near / looked at / further round.
        int n[3] = {}, alive[3] = {}, target[3] = {};
        for (const Squad &s : g.squads) {
            const int k = s.near ? 0 : s.round ? 2 : 1;
            ++n[k], alive[k] += static_cast<int>(s.alive), target[k] += static_cast<int>(s.target);
        }
        std::fprintf(out, "%llu shares near %d %d/%d seen %d %d/%d round %d %d/%d counted %u\n", now, n[0], alive[0], target[0], n[1], alive[1], target[1], n[2], alive[2], target[2], ld16(kPeopleCount));
        std::fflush(out);
    }
}

}  // namespace

bool enabled() {
    static const bool on = [] { const char *e = std::getenv("PS2_DW3_SQUADS"); return !e || std::atoi(e) != 0; }();
    return on && ld32(0x001BFA40u) == (0x08000000u | ((kAskBreak - 4) >> 2));
}

// The list for a vertical blank without a new frame (patch_elf.py AGAIN_HOOK): the picture on screen
// copied into the other buffer. Both are 640 wide in the game's environments for the field (at
// gp - 0x7850: DISPFB at +0x10 of 0x28 bytes a field; FRAME in the drawing environment at +0x60 or
// +0x1D0). Anything unexpected there: 0, and the game draws the last frame again.
// PS2_DW3_AGAIN=0 has it always drawn again. PS2_DW3_AGAIN_LOG=1 counts them.
std::uint32_t copy_picture(const Cpu &c) {
    static const bool on = [] { const char *e = std::getenv("PS2_DW3_AGAIN"); return !e || std::atoi(e) != 0; }();
    static const bool log = std::getenv("PS2_DW3_AGAIN_LOG") != nullptr;
    constexpr std::uint32_t kList = 0x060B3000u;
    const std::uint32_t gp = c.r[28].w[0], env = ld32(gp - 0x7850u) & 0x0FFFFFFFu, field = ld32(gp - 0x7824u) & 1u;
    static std::uint64_t copied = 0, again = 0;
    if (log && (copied + again) % 300 == 299) std::fprintf(stderr, "[again] %llu copied, %llu drawn again\n", static_cast<unsigned long long>(copied), static_cast<unsigned long long>(again));
    ++again;
    if (!on || !good(env)) return 0;
    const std::uint32_t shown = ld32(env + field * 0x28u + 0x10u), drawn = ld32(env + (field ? 0x1D0u : 0x60u)), window = ld32(env + (field ? 0x204u : 0x94u));
    const std::uint32_t scissor = ld32(env + (field ? 0x200u : 0x90u)), scissor_y = window;
    const std::uint32_t from = shown & 0x1FFu, to = drawn & 0x1FFu, width = (shown >> 9) & 0x3Fu, format = (shown >> 15) & 0x1Fu;
    const std::uint32_t right = (scissor >> 16) & 0x7FFu, bottom = (scissor_y >> 16) & 0x7FFu;
    if (from == to || width != ((drawn >> 16) & 0x3Fu) || format != ((drawn >> 24) & 0x3Fu) || (format != 0 && format != 1) || right + 1 > width * 64u || right < 63 || bottom < 63) return 0;
    const std::uint64_t blit = static_cast<std::uint64_t>(from * 32u) | (static_cast<std::uint64_t>(width) << 16) | (static_cast<std::uint64_t>(format) << 24) | (static_cast<std::uint64_t>(to * 32u) << 32) |
                               (static_cast<std::uint64_t>(width) << 48) | (static_cast<std::uint64_t>(format) << 56);
    const std::uint64_t list[16] = {
        0x70000007ull, 0,                                          // DMA: the last tag, 7 quadwords follow
        0x0000000011000000ull, 0x5000000600000000ull,              // VIF: FLUSH, DIRECT 6
        0x1000000000008005ull, 0xEull,                             // GIF: five registers by address
        blit, 0x50ull,                                             // BITBLTBUF
        0, 0x51ull,                                                // TRXPOS
        (right + 1ull) | ((bottom + 1ull) << 32), 0x52ull,         // TRXREG
        2, 0x53ull,                                                // TRXDIR: within GS memory
        0, 0x3Full,                                                // TEXFLUSH
    };
    for (std::uint32_t i = 0; i < 16; ++i) st64(kList + i * 8, list[i]);
    --again, ++copied;
    return kList;
}

bool on_break(Cpu &c, std::uint32_t pc) {
    if (pc == kAgainBreak) {
        if (const std::uint32_t list = copy_picture(c)) set32(c.r[5], list), set32(c.r[2], 1u);
        return true;
    }
    if (pc == kMarkerBreak) {
        // a0 = the entry or, while an interim save is written (0x210574), its copy in the save (s6 + 0x40A0).
        if (!enabled()) return true;
        const std::uint32_t at = c.r[4].w[0], copy = c.r[22].w[0] + 0x40A0u;
        if (at >= kSquadTable && at < kSquadTable + kEntries * kEntry) {
            const std::uint32_t e = (at - kSquadTable) / kEntry;
            give_back(at, e);
            set_reserve(e, 0, 0);
            ++g.back;
        } else if (at >= copy && at < copy + kEntries * kEntry) {
            give_back(at, (at - copy) / kEntry);   // the squad itself keeps its reserve
            g.copy = copy;
        }
        return true;
    }
    if (pc == kSortBreak) {
        // The farthest first, as the game's own sort (0x116650) leaves it: 8 bytes each, the distance at +4.
        const std::uint32_t list = c.r[17].w[0], count = good(list) ? ld32(list + 0x3E80) : 0;
        if (!count || count > 2000) return true;
        static std::vector<std::uint64_t> all;
        all.resize(count);
        for (std::uint32_t i = 0; i < count; ++i) all[i] = ld64(list + i * 8);
        std::stable_sort(all.begin(), all.end(), [](std::uint64_t a, std::uint64_t b) { return static_cast<std::int16_t>(a >> 32) > static_cast<std::int16_t>(b >> 32); });
        for (std::uint32_t i = 0; i < count; ++i) st64(list + i * 8, all[i]);
        set32(c.r[2], 1u);
        return true;
    }
    if (pc == kTroopsBreak) {
        const std::uint32_t at = c.r[10].w[0];
        if (enabled() && at >= kSquadTable && at < kSquadTable + kEntries * kEntry && ld8(at + 0x39) < kFree) set32(c.r[8], c.r[8].w[0] + reserve_of((at - kSquadTable) / kEntry));
        return true;
    }
    if (pc == kMetBreak) {
        // For the scripts he is there where the game would have him there: within six cells of 1,000 units.
        const std::uint32_t at = c.r[4].w[0], id = c.r[2].w[0], pool = ld32(kPool), lists = ld32(kLists);
        if (!enabled() || !g.active || id >= kRows || !good(pool) || !good(lists)) return true;
        if (const std::uint32_t unit = ld32(at); !good(unit) || ld8(unit + 0x12) == 0 || ld8(unit + 0x13) == 6) return true;
        const float px = fl(pool + 0x150), pz = fl(pool + 0x158);
        for (std::uint32_t p = 0; p < g.shape.members; ++p)
            if (const std::uint32_t man = ld32(lists + id * g.shape.row + p * 4); good(man) && ld8(man + 0x23A) == 0 && std::fabs(fl(man + 0x150) - px) < 6000.0f && std::fabs(fl(man + 0x158) - pz) < 6000.0f)
                return true;
        set32(c.r[2], kFree);
        return true;
    }
    if (pc != kAskBreak) return false;
    if (!enabled()) return true;   // v0 stays -1: the game decides
    const bool spawns = c.r[31].w[0] == kSpawnAsks;
    if (g.frame != frame_count()) {
        const auto t0 = std::chrono::steady_clock::now();
        decide(c, spawns && c.r[18].w[0] == 1);   // s2 of the pass: 1 before the battle's clock runs
        g.micro += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
        ++g.frames;
    }
    const std::uint32_t at = c.r[4].w[0];
    if (!g.active || at < kSquadTable || at >= kSquadTable + kEntries * kEntry) return true;
    const std::uint32_t unit = ld32(at), e = (at - kSquadTable) / kEntry, id = ld8(at + 0x39);
    if (!good(unit) || ld8(unit + 0x12) == 0 || ld8(unit + 0x13) == 6) return true;
    if (spawns) {
        if (g.want[e] > 0) {
            if (g.held[e] != g.frame) set_reserve(e, 0, 0);   // (some builds ask twice a frame)
            g.held[e] = g.frame;
            hold_back(at, e, static_cast<std::uint32_t>(g.want[e]));
            ++g.made;
        }
        set32(c.r[2], g.want[e] > 0 ? 1u : 0u);
        return true;
    }
    // It stays while anybody is in the picture, or still falling.
    bool stays = g.want[e] > 0;
    if (id < kRows) {
        const std::uint32_t row = ld32(kLists) + id * g.shape.row;
        for (std::uint32_t p = 0; p < g.shape.members && !stays; ++p)
            if (const std::uint32_t man = ld32(row + p * 4); good(man) && (ld8(man + 0x23A) != 0 || shows(man))) stays = true;
    }
    set32(c.r[2], stays ? 1u : 0u);
    return true;
}

// PS2_DW3_SAVE_TEST=<vblank>: test aid, runs the game's interim save (0x210390) then, compares the
// people in the save with those who are there and in reserve, and ends the run.
void save_test() {
    static const std::uint64_t at_frame = [] { const char *e = std::getenv("PS2_DW3_SAVE_TEST"); return e ? static_cast<std::uint64_t>(std::atoll(e)) : 0u; }();
    // PS2_DW3_SAVE_JUNK=1: with reserves left over from another battle, which must not count.
    static bool junk = std::getenv("PS2_DW3_SAVE_JUNK") != nullptr;
    if (at_frame && junk && g.frame == ~0ull) {   // before the first frame, as another battle would leave them
        for (std::uint32_t e = 0; e < kEntries; ++e)
            if (ld8(kSquadTable + e * kEntry + 0x39) >= kFree) set_reserve(e, 60, 90);
        junk = false;
    }
    if (!at_frame || frame_count() != at_frame || !g.shape.members) return;
    std::array<int, kEntries> expected{};
    int there = 0, held = 0;
    for (std::uint32_t e = 0; e < kEntries; ++e) {
        const std::uint32_t at = kSquadTable + e * kEntry, id = ld8(at + 0x39);
        if (ld8(at + 0x3D) != 0) continue;
        expected[e] = ld8(at + 0x2A);
        if (id >= kRows) continue;
        const std::uint32_t row = ld32(kLists) + id * g.shape.row;
        int alive = 0;
        for (std::uint32_t p = 0; p < g.shape.members; ++p)
            if (const std::uint32_t man = ld32(row + p * 4); good(man) && ld8(man + 0x23A) == 0) ++alive;
        there += alive, held += static_cast<int>(reserve_of(e));
        expected[e] = ld8(row + g.shape.members * 4 + 9) == 0 && alive ? alive + static_cast<int>(reserve_of(e)) : 0;   // (without its first leader the game drops it)
    }
    g.copy = 0;
    g_guest.call(g_cpu, 0x00210390u, {0x07E00000u}, (g_cpu.r[29].w[0] - 0x800u) & ~15u);
    int wrong = 0, total = 0, want = 0;
    for (std::uint32_t e = 0; g.copy && e < kEntries; ++e) {
        const int saved = ld8(kSquadTable + e * kEntry + 0x3D) ? 0 : ld8(g.copy + e * kEntry + 0x2A);
        total += saved, want += expected[e];
        if (saved != expected[e] && ++wrong <= 5) std::fprintf(stderr, "[save-test] squad %u: %d in the save, %d expected (held %u)\n", e, saved, expected[e], reserve_of(e));
    }
    std::fprintf(stderr, "[save-test] %d people there, %d held back; the save has %d people in all, %d expected; %d squads differ%s\n", there, held, total, want, wrong, g.copy ? "" : " (NO SAVE SEEN)");
    halt("save test done");
}

void vblank() {
    save_test();
    ride();
    log_squads();
}

}
