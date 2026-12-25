// DW3 XL, Empires Mode: a march becomes a battle of the game's Free mode, and its result comes back.
//
// How a Free battle starts (0x157E30): the stage list (0x1E0E20), the officer list (0x1E4960), then
// 0x144E70 reads the stage's armies, shows the briefing (0x1ED480) and plays. Here:
//   the main menu    answers Free mode by itself (kMenuAnswer),
//   the stage list   is skipped: the territory's stage and the right side are the answer (kStageCue);
//   the officer list is skipped as well (kOfficerCue): the player chose one of those who fight,
//   the armies       get the two kingdoms' officers (kArmyCue),
//   the briefing     gets the deployment (kBriefingCue), on its own map.
//
// An army is 255 records of 32 bytes (kUnits), made into squads by 0x10ED40:
//   +0 x, +2 z (hundreds), +4 direction, +5 gate it guards, +6 home gate, +8 health, +0xA who,
//   +0x10 men, +0x11 whose follower (a record's number), +0x12 kind (2 commander .. 5 officers, 6 and 7
//   the rest), +0x13 rank, +0x14 what it does (5 = gate captain).
// GATES. In the game a beaten squad of kind 7 comes back through its home gate, again and again, until that gate's
// captain is beaten (0x1123F0). Here nobody holds the gates: everybody is on the field from the start, and only
// reserves come through, whom an officer has not had room for or who were called. Each takes one of his; without
// squads stay away. So men are what a battle is fought with, and gates are how they get there.
//
// TACTICS (use_tactic). Morale: each officer's group has its own, 0 to 900 (0x158E80 moves a side's). The limit
// of a battle is a table by scenario (kLimits), in sixtieths of a second: 30 minutes in Empires. Fire takes
// the health of squads as a stage's own fires do. How far a squad marches in a step is at kMarchCue. The
// others' officers use theirs when the time is right (their_tactics).
//
// ORDERS. Each record says what its squad does: +0x14 = 1 march on the enemy unit +0x16, 3 stay with the
// ally +0x16, 2 hold; and, while the squad's +0x37 is 0, go to the square +5 first (0x1B8370); +0x1A how many seconds it waits. The orders
// given in UNIT INFO are written there, so officers follow them as they follow the stage's own.
//
// NO STORY. A stage's scenes, lines, ambushes and arrivals are a list the game goes through every frame
// (0x174CF0: 128 conditions at 0x5891B0, 128 actions at 0x589A70). In Empires the list rests, there is
// no opening scene (gp-0x78B8 = 0, as in Versus), and a battle is won as in Versus: beat the commander.
// What battles need of that list is done at their start: officers who would arrive later (one stage in
// five hides its commander) are there from the beginning, and the ways it would open are open.
#include "dw3_empires.hpp"
#include "ps2/generated.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <utility>

namespace ps2::empires {

Battle g_battle;

namespace {

// patch_elf.py EMPIRES_CODE / EMPIRES_CAVES
constexpr std::uint32_t kGp0 = 0x002D8170u;
constexpr std::uint32_t kMenuAnswer = 0x001D7DD0u;    // was move v0,s0: what the main menu answers
constexpr std::uint32_t kStageCue = 0x0606BC84u;      // v1 = 1: the stage list has been answered
constexpr std::uint32_t kOfficerCue = 0x0606BCD4u;    // v1 = 1: the officer list has been answered
constexpr std::uint32_t kArmyCue = 0x0606BCA0u;       // the armies' records have been read
constexpr std::uint32_t kBriefingCue = 0x001ED4ECu;   // was lw v0,-0x70C0(gp): once a frame in the briefing
constexpr std::uint32_t kUnitInfoCue = 0x001F0C7Cu;   // the same in UNIT INFO: s0 = the column (0 ours, 1 theirs)
constexpr std::uint32_t kFiguresCue = 0x00216624u;    // was move s1,zero: the map's figures of both sides' officers are drawn
constexpr std::uint32_t kPassCue = 0x06069BD4u;       // CELL_FREE_CAVE, for lbu t0,0x36(a0): may this squad enter a full square? 3 = yes
constexpr std::uint32_t kReturnCue = 0x001BAFB0u;     // was lbu v1,0x3D(a0): may this squad come back?
constexpr std::uint32_t kReturnedCue = 0x001BB1A8u;   // was sb zero,0x3D(s1): it has

constexpr std::uint32_t kMarchCue = 0x0014C77Cu;      // was lui v1,0x42C0 (96.0): how far squad s4 marches in this step
constexpr std::uint32_t kLimits = 0x002539B0u, kScenario = 0x0033490Cu, kMinute = 60u * 60u;
constexpr std::uint32_t kListCue = 0x001EEA64u;       // was sw a0,-0x70B0(gp): the pause menu's list has been made
constexpr std::uint32_t kRowsCue = 0x001EED24u;       // was slti t1,a3,6: how many of its rows move
constexpr std::uint32_t kPageCue = 0x0606BCF4u;       // v1 = 1: the page is ours
constexpr std::uint32_t kInPageCue = 0x0606BD10u;     // each frame of it; v0: 9 back to the list, 1 and 2 the menu closes
constexpr std::uint32_t kAfterCue = 0x00144F68u;      // was lw v0,-0x7A70(gp): the battle is over; 0x100 in v0: straight back, without the pages of results
constexpr std::uint32_t kDropCue = 0x00152190u;       // was addiu sp,sp,-0x70: something is dropped, a0 = what
constexpr std::uint32_t kKills = 0x00334944u;         // the player's K.O. count
constexpr std::uint32_t kForceCue = 0x0015A90Cu;      // was lbu v0,(v0): which force side a0 is ("Wei Forces")
constexpr std::uint32_t kStoryCue = 0x0606BCB4u;      // v1 = 1: no story in this battle
constexpr std::uint32_t kVerdictCue = 0x00220C80u;    // was lh a0,0x4AF4(at): the mode, for how a battle is won

constexpr std::uint32_t kWays = 0x00301DC0u;          // 33 x 33: the squares and the ways between them, bit 0 = closed
constexpr std::uint32_t kStoryActions = 0x00589A70u;  // 128 of 16 bytes: which event, +4 what, +6 .. what with
constexpr std::uint32_t kOpening = kGp0 - 0x78B8u, kVerdict = 0x00334AF3u, kMode = 0x00334AF4u;
constexpr std::uint32_t kGp = 0x002D8170u, kSentinel = 0x0A7FFFE0u;
constexpr std::uint32_t kUnits = 0x002FB4E0u, kUnit = 0x20u, kSquads = 0x002F2570u, kSquad = 0x48u, kPerSide = 255u;
constexpr std::uint32_t kTiles = 0x002FF4C0u;         // 80 x 80 bytes, [x][z], a thousand units each: 2 and 3 are open ground
constexpr std::uint32_t kGates = 0x002F24B0u, kStillOpen = 0x57E40u;  // 16 of 12 bytes: column, row, side; +8 when it shut
constexpr std::uint32_t kMapMiddle = 0x00588AA0u;     // where the map's model is moved to: x, y, z
constexpr std::uint32_t kInfoRow = 0x002D8170u - 0x7058u, kInfoUnits = 0x004E7F40u;  // UNIT INFO: the row of each column, and the units of its rows (40 bytes a column)
constexpr std::uint32_t kLookAt = 0x002170D0u, kLookAtAll = 0x00216F40u;  // the map's camera: (frames, side, unit), (frames)
constexpr std::uint32_t kClock = 0x00334900u, kMatrix = 0x00369AC0u, kTroops = 0x002D8170u - 0x7078u;
constexpr std::uint32_t kPressed = kGp - 0x7838u, kHeld = kGp - 0x7830u, kAgain = kGp - 0x7840u;
constexpr std::uint64_t kSelect = 0x1, kUp = 0x10, kRight = 0x20, kDown = 0x40, kLeft = 0x80, kL1 = 0x400, kR1 = 0x800, kTriangle = 0x1000, kCross = 0x4000;
constexpr std::uint32_t kFreeOriginal = 0x0F, kFreeXtreme = 0x11;  // what the main menu answers for them

std::uint32_t unit(int side, int i) { return kUnits + (static_cast<std::uint32_t>(side) * kPerSide + static_cast<std::uint32_t>(i)) * kUnit; }
std::uint32_t squad(int side, int i) { return kSquads + (static_cast<std::uint32_t>(side) * kPerSide + static_cast<std::uint32_t>(i)) * kSquad; }
bool in_use(int side, int i) { return ld16(unit(side, i) + 8) != 0; }
int kind(int side, int i) { return ld8(unit(side, i) + 0x12); }
bool officer(int side, int i) { return in_use(side, i) && kind(side, i) >= 2 && kind(side, i) <= 5; }
bool gate_captain(int side, int i) { return in_use(side, i) && ld8(unit(side, i) + 0x14) == 5; }
bool gone(int side, int i) { return ld8(squad(side, i) + 0x3D) != 0; }

// Who somebody is: 15 bytes for each number, the first his name's place in the list of names. The first
// 41 numbers are the officers with a figure of their own, and their names.
constexpr std::uint32_t kPeople = 0x00253B80u, kNames = 0x00252930u, kPeopleCount = 0x180u;
int name_of(int who) { return ld8(kPeople + static_cast<std::uint32_t>(who) * 15); }
int who_is(int name) {
    for (std::uint32_t i = 0; i < kPeopleCount; ++i)
        if (ld8(kPeople + i * 15) == name) return static_cast<int>(i);
    return -1;
}

// --- the kingdoms' officers, by name: those with a figure of their own, then the others ---

constexpr int kFamous[kKingdoms][10] = {{11, 3, 22, 21, 28, 29, 5, 23, 4, 30}, {14, 1, 2, 0, 10, 19, 20, 26, 33, 34}, {16, 6, 7, 24, 8, 25, 13, 32, 31, 15}};
constexpr int kLesser[kKingdoms][18] = {{47, 54, 125, 66, 68, 69, 126, 77, 70, 163, 179, 180, 192, 159, 161, 165, 72, 71},
                                       {118, 83, 79, 80, 84, 123, 132, 140, 117, 156, 189, 136, 137, 122, 139, 133, 134, 191},
                                       {73, 48, 49, 74, 166, 75, 76, 129, 131, 127, 128, 152, 130, 153, 177, 183, 176, 170}};

// RANK AND STATS. The player's life, musou, attack and defence are his officer's, in the first six bytes of
// a record of 24 (kSaved). For a battle they are what his rank makes of the stats everybody starts with
// (kStarting), and the record is as it was afterwards. The game also makes all squads stronger the more
// the player's stats have grown over the starting ones (0x10FB10); here everybody has his own rank for
// that, so the starting ones are raised with them. What drops raises nobody's stats (kDropCue).
constexpr std::uint32_t kSaved = 0x0029C990u + 0x135E8u, kStarting = 0x002B18D0u;
int g_ranked = -1;
std::array<std::uint8_t, 12> g_ranked_was{};
void take_rank_back() {
    if (g_ranked < 0) return;
    for (std::uint32_t t = 0; t < 2; ++t)
        for (std::uint32_t i = 0; i < 6; ++i) st8((t ? kStarting : kSaved) + static_cast<std::uint32_t>(g_ranked) * 24 + i, g_ranked_was[t * 6 + i]);
    g_ranked = -1;
}
void put_rank_on(int plays_as, int person) {
    take_rank_back();
    const std::uint32_t saved = kSaved + static_cast<std::uint32_t>(plays_as) * 24, starting = kStarting + static_cast<std::uint32_t>(plays_as) * 24;
    for (std::uint32_t i = 0; i < 6; ++i) g_ranked_was[i] = static_cast<std::uint8_t>(ld8(saved + i)), g_ranked_was[6 + i] = static_cast<std::uint8_t>(ld8(starting + i));
    g_ranked = plays_as;
    const int more = rank_of(person) - 1;
    const int life = static_cast<int>(ld16(starting)) + kARank.life * more, musou = static_cast<int>(ld16(starting + 2)) + kARank.musou * more;
    const int attack = static_cast<int>(ld8(starting + 4)) + kARank.attack * more, defence = static_cast<int>(ld8(starting + 5)) + kARank.defence * more;
    for (const std::uint32_t at : {saved, starting}) {
        st16(at, static_cast<std::uint16_t>(std::min(400, life))), st16(at + 2, static_cast<std::uint16_t>(std::min(400, musou)));
        st8(at + 4, static_cast<std::uint8_t>(std::min(250, attack))), st8(at + 5, static_cast<std::uint8_t>(std::min(250, defence)));
    }
}

// DIFFICULTY. The game's Options keep it in two words, which a battle copies when it loads (0x1588E0): easy to
// very hard, and whether it is Novice. For a battle they are what was chosen with the campaign.
constexpr std::uint32_t kHardness = 0x0029C994u, kNovice = 0x0029C9C0u;
bool g_hardness_set = false;
std::uint32_t g_hardness_was = 0, g_novice_was = 0;
void put_hardness_on() {
    if (!g_hardness_set) g_hardness_was = ld32(kHardness), g_novice_was = ld32(kNovice), g_hardness_set = true;
    st32(kHardness, static_cast<std::uint32_t>(std::max(0, g_campaign.battle_difficulty - 1)));
    st32(kNovice, g_campaign.battle_difficulty == 0);
}
void take_hardness_back() {
    if (g_hardness_set) st32(kHardness, g_hardness_was), st32(kNovice, g_novice_was), g_hardness_set = false;
}

// WHO PLAYS. Anybody who fights here can be played. The game's own 41 have everything a player needs under
// their number: a figure, movements, a weapon, his level on the memory card. Every other officer moves like
// one of them (the table's fifth byte says how), so one who moves like him lends him all that for this
// battle, and wears his name, body and colours.
std::uint32_t g_lent = 0;           // whose record is changed, and what it was
std::array<std::uint8_t, 15> g_lent_was{};
void give_back() {
    if (g_lent)
        for (std::uint32_t i = 0; i < 15; ++i) st8(g_lent + i, g_lent_was[i]);
    g_lent = 0;
}
int playable(int person, const std::vector<int> &here) {
    const int who = who_of(person);
    if (who < 41) return who;
    const std::uint32_t his = kPeople + static_cast<std::uint32_t>(who) * 15;
    const auto free = [&](int o) { return std::none_of(here.begin(), here.end(), [&](int p) { return who_of(p) == o; }); };
    static constexpr int kLike[][6] = {{0x11, 20, 21, 25, 3, 15}, {0x15, 19, 26, 0, 24, 22}, {0x17, 22, 24, 28, 19, 26}, {0x12, 18, 14, 16, 15, 17}};
    int best = -1;
    for (const auto &like : kLike)
        if (like[0] == ld8(his + 4) || (best < 0 && &like == &kLike[0]))
            for (int i = 5; i > 0; --i)
                if (free(like[i])) best = like[i];
    for (int i = 0; i < 41 && best < 0; ++i)
        if (free(i)) best = i;  // (all who move like him are here themselves)
    if (best < 0) best = 0;
    give_back();
    g_lent = kPeople + static_cast<std::uint32_t>(best) * 15;
    for (std::uint32_t i = 0; i < 15; ++i) g_lent_was[i] = static_cast<std::uint8_t>(ld8(g_lent + i));
    for (const std::uint32_t i : {0u, 2u, 3u}) st8(g_lent + i, ld8(his + i));
    return best;
}

// --- the armies: each officer of the campaign with his own men ---
//
// A stage has places for its officers, and squads that belong to them (+0x11). Here the places go to those
// who marched, or who live in the territory; the rest stay empty. All of a man's soldiers are on the
// field from the start, ten to a squad (as the rules count: a squad of the campaign's size), in squads that were
// his place's own or stood near, and in new ones around him where the stage has too few (settle_field). A side
// has 255 records in all; only what is left over then comes through the gates as his squads fall. So his men are his squads' and those still to come: what
// UNIT INFO shows as TROOPS, and what he goes home with.

constexpr int kBurn = 12;  // health a second
Battle::Leader *leader_with(int side, int unit_number);
int player_unit();
bool under_orders(std::uint32_t squad_at);
bool empty(int side, int i) { return !in_use(side, i) || !ld8(unit(side, i) + 0x10); }
bool is_officer_place(int side, int i) { return !empty(side, i) && kind(side, i) >= 2 && kind(side, i) <= 5 && !gate_captain(side, i); }
int leader_of(int side, int i) { return ld8(unit(side, i) + 0x11); }
float apart(int side, int a, int b) { return std::hypot(static_cast<float>(ld16(unit(side, a))) - static_cast<float>(ld16(unit(side, b))), static_cast<float>(ld16(unit(side, a) + 2)) - static_cast<float>(ld16(unit(side, b) + 2))); }

// SUB GENERALS. Up to two of the campaign's officers under another one (March::under), as the stages
// do it, his record is one of kind 5 that belongs to the officer (+0x11) and follows him (+0x16). He comes without
// his squads, which are neither counted nor lost: a side has a hundred squads and thirty officers at most.
bool sub_general(int side, int i) { return officer(side, i) && leader_of(side, i) != i && leader_with(side, i); }
int general_of(int side, int i) { return leader_of(side, leader_of(side, i)); }  // an officer's, for his sub generals' squads too

// HOW GOOD THEY ARE. The game gives each squad a level (record +0x18, the low half: 0x1BF850 makes the
// behaviour of its people of it, two more or fewer for each step of the difficulty): 0 to 5 for squads, 5 to 7
// for officers, 4 to 6 for gate captains, each with health, attack and defence of its own. Which stage has the
// good ones is a matter of DW3's story. Here it is a matter of how long the campaign has lasted: on every
// battlefield both armies are about as good as grade_of() says, some a little better or worse as on the stage.
// The numbers are the averages of the game's own records at each level, over the 19 battlefields.
constexpr float kSquadLevels[7][3] = {{176, 26, 25}, {196, 34, 29}, {196, 34, 30}, {196, 34, 30}, {207, 37, 33}, {224, 43, 38}, {260, 52, 48}};
constexpr float kOfficerLevels[3][3] = {{304, 55, 45}, {319, 57, 47}, {344, 59, 49}};
void set_grade(int side) {
    const auto grade = static_cast<std::size_t>(grade_of(g_campaign.season));
    constexpr float kSquad_[kGrades] = {1, 2, 3, 4, 5}, kOfficer_[kGrades] = {5, 5.5f, 6, 6.5f, 7};
    constexpr int kCaptain_[kGrades] = {4, 4, 4, 5, 6};
    const auto level = [&](int i) { return static_cast<int>(ld8(unit(side, i) + 0x18) & 15u); };
    float sum[2]{}, n[2]{};
    for (int i = 0; i < static_cast<int>(kPerSide); ++i)
        if (!empty(side, i) && kind(side, i) >= 2 && !gate_captain(side, i)) sum[officer(side, i)] += static_cast<float>(level(i)), ++n[officer(side, i)];
    for (int i = 0; i < static_cast<int>(kPerSide); ++i) {
        if (empty(side, i) || kind(side, i) < 2) continue;
        const std::uint32_t at = unit(side, i);
        const int was = level(i);
        int now = was;
        const auto times = [&](const float *from, const float *to) {
            st16(at + 8, static_cast<std::uint16_t>(static_cast<float>(ld16(at + 8)) * to[0] / from[0]));
            st8(at + 0xE, static_cast<std::uint8_t>(std::min(255.0f, static_cast<float>(ld8(at + 0xE)) * to[1] / from[1])));
            st8(at + 0xF, static_cast<std::uint8_t>(std::min(255.0f, static_cast<float>(ld8(at + 0xF)) * to[2] / from[2])));
        };
        if (gate_captain(side, i)) now = kCaptain_[grade];
        else if (officer(side, i)) {
            now = std::clamp(static_cast<int>(std::lround(kOfficer_[grade] + 0.5f * (static_cast<float>(was) - sum[1] / std::max(1.0f, n[1])))), 5, 7);
            times(kOfficerLevels[std::clamp(was, 5, 7) - 5], kOfficerLevels[now - 5]);
        } else {
            now = std::clamp(static_cast<int>(std::lround(kSquad_[grade] + 0.5f * (static_cast<float>(was) - sum[0] / std::max(1.0f, n[0])))), 0, 5);
            times(kSquadLevels[std::clamp(was, 0, 6)], kSquadLevels[now]);
        }
        st8(at + 0x18, static_cast<std::uint8_t>((ld8(at + 0x18) & 0xF0u) | static_cast<std::uint32_t>(now)));
    }
}

bool g_settled = true;  // everybody has his place on the field (settle_field)
std::array<std::vector<int>, 2> g_new;  // squads the stage did not have
bool is_new(int side, int i) { return std::find(g_new[side].begin(), g_new[side].end(), i) != g_new[side].end(); }

void set_army(int side, const March &march, bool defends) {
    std::vector<int> who = mains_of(march, defends);
    const int land = march.to;
    if (who.size() > static_cast<std::size_t>(kMostLead)) who.resize(static_cast<std::size_t>(kMostLead));
    g_settled = false;
    std::vector<Battle::Leader> &army = g_battle.army[side];
    army.clear();
    const auto person = [](int p) -> const Person & { return g_campaign.people[static_cast<std::size_t>(p)]; };
    // PS2_EMP_ARMY_LOG=<file>: the stage's own records, as they are read.
    if (static const char *path = std::getenv("PS2_EMP_ARMY_LOG"); path)
        if (std::FILE *f = std::fopen(path, side ? "a" : "w")) {
            for (int x = 0; x < 80; ++x)
                for (int z = 0; z < 80; ++z) std::fprintf(f, "%s%d%s", !x && !z ? "T " : "", ld8(0x002FF4C0u + static_cast<std::uint32_t>(x * 80 + z)), x == 79 && z == 79 ? "\n" : "");
            for (int i = 0; i < static_cast<int>(kPerSide); ++i)
                if (in_use(side, i)) {
                    std::fprintf(f, "%d %d", side, i);
                    for (std::uint32_t k = 0; k < 32; ++k) std::fprintf(f, " %d", ld8(unit(side, i) + k));
                    std::fprintf(f, "\n");
                }
            std::fclose(f);
        }
    // Nobody arrives later (+0x15 = 1, 2, 4), and nobody is on the run (3: at Chang Ban Liu Bei himself, his peasants
    // and their escort walk off the field, in the commander's place and in everybody's way). Officers of either
    // sort and their men are there like the others; peasants, and whoever is left without an officer, are not.
    constexpr int kPeasant = 224, kCarriage = 223;
    for (int i = 0; i < static_cast<int>(kPerSide); ++i)
        if (officer(side, i) && ld8(unit(side, i) + 0x15)) {
            const std::uint32_t when = ld8(unit(side, i) + 0x15);
            for (int k = 0; k < static_cast<int>(kPerSide); ++k)
                if (in_use(side, k) && ld8(unit(side, k) + 0x15) == when && (k == i || leader_of(side, k) == i)) st8(unit(side, k) + 0x15, 0);
        }
    for (int i = 0; i < static_cast<int>(kPerSide); ++i)
        if (in_use(side, i) && (ld8(unit(side, i) + 0x15) || name_of(ld16(unit(side, i) + 0xA)) == kPeasant || name_of(ld16(unit(side, i) + 0xA)) == kCarriage)) st8(unit(side, i) + 0x10, 0), st8(unit(side, i) + 0x15, 0);
    // No gate captains: everybody is on the field from the start. The gates stay open, for reserves.
    for (int i = 0; i < static_cast<int>(kPerSide); ++i)
        if (gate_captain(side, i)) st8(unit(side, i) + 0x10, 0);
    // What a sub general looks like in this stage's records; without any, its last officer.
    std::array<std::uint8_t, 32> like{};
    for (int pass = 0, found = -1; pass < 2 && found < 0; ++pass)
        for (int i = static_cast<int>(kPerSide) - 1; i > 0 && found < 0; --i)
            if (is_officer_place(side, i) && (pass || leader_of(side, i) != i)) {
                found = i;
                for (std::uint32_t k = 0; k < 32; ++k) like[k] = static_cast<std::uint8_t>(ld8(unit(side, i) + k));
            }
    // The places, the commander's first, then those with the most squads of their own.
    std::vector<int> places;
    std::array<int, kPerSide> follow{};
    for (int i = 0; i < static_cast<int>(kPerSide); ++i)
        if (!empty(side, i) && !ld8(unit(side, i) + 0x15)) ++follow[static_cast<std::size_t>(leader_of(side, i)) % kPerSide];
    for (int i = 0; i < static_cast<int>(kPerSide); ++i)
        if (is_officer_place(side, i) && !ld8(unit(side, i) + 0x15)) places.push_back(i);
    std::stable_sort(places.begin(), places.end(), [&](int a, int b) { return (a == 0 ? 1000 : follow[static_cast<std::size_t>(a)]) > (b == 0 ? 1000 : follow[static_cast<std::size_t>(b)]); });

    // Who has which: the ruler or the strongest is the commander. The player takes over the record that has
    // the number he plays under (0x10FF50, as when somebody plays an officer of the stage).
    int mine = -1;
    std::stable_sort(who.begin(), who.end(), [&](int a, int b) { return (ruler(a) && person(a).lord == a / kPerKingdom ? 100000 : person(a).men) > (ruler(b) && person(b).lord == b / kPerKingdom ? 100000 : person(b).men); });
    std::vector<int> extra;  // the stage has too few places: some of its squads' leaders make room
    for (int i = 0; i < static_cast<int>(kPerSide); ++i)
        if (!empty(side, i) && kind(side, i) >= 6 && !gate_captain(side, i) && !ld8(unit(side, i) + 0x15)) extra.push_back(i);
    for (std::size_t n = 0; n < who.size(); ++n) {
        int place = -1;
        if (n < places.size()) place = places[n];
        else if (!extra.empty() && !places.empty()) {
            place = extra[extra.size() * (n - places.size() + 1) / (who.size() - places.size() + 1) % extra.size()];
            std::erase(extra, place);
            for (const std::uint32_t at : {8u, 9u, 0xEu, 0xFu, 0x10u}) st8(unit(side, place) + at, ld8(unit(side, places.back()) + at));
            st8(unit(side, place) + 0x12, 5);
            st8(unit(side, place) + 0x14, 1), st8(unit(side, place) + 0x16, 0);
        } else break;
        const bool played = side == 0 && who[n] == g_battle.player;
        if (played) mine = place;
        st16(unit(side, place) + 0xA, static_cast<std::uint16_t>(played ? g_battle.plays_as : who_of(who[n])));
        army.push_back({who[n], place, 0, person(who[n]).men, false});
    }
    const auto leads_here = [&](int i) { return std::any_of(army.begin(), army.end(), [&](const Battle::Leader &l) { return l.unit == i; }); };
    for (const int i : places)
        if (!leads_here(i)) st8(unit(side, i) + 0x10, 0);
    for (const Battle::Leader &l : army) {
        st8(unit(side, l.unit) + 0x11, static_cast<std::uint8_t>(l.unit));
        if (l.unit != 0) st8(unit(side, l.unit) + 0x13, 4);  // (UNIT INFO and the map show those)
    }

    // Sub generals: in records nobody uses, or else in a squad's. Where they stand is settle_field's.
    for (std::size_t n = 0, mains = army.size(); n < mains; ++n)
        for (const auto &[p, main] : march.under) {
            if (main != army[n].person || !like[0x10]) continue;
            int at = -1;
            for (int i = static_cast<int>(kPerSide) - 1; i > 0 && at < 0; --i)
                if (empty(side, i)) at = i;
            for (int i = static_cast<int>(kPerSide) - 1; i > 0 && at < 0; --i)
                if (kind(side, i) >= 6 && !gate_captain(side, i)) at = i;
            if (at < 0) break;
            const int his = army[n].unit;
            const std::uint32_t u = unit(side, at), his_at = unit(side, his);
            for (std::uint32_t i = 0; i < 32; ++i) st8(u + i, like[i]);
            for (const std::uint32_t i : {0u, 2u}) st16(u + i, ld16(his_at + i));
            st8(u + 4, ld8(his_at + 4)), st8(u + 5, ld8(his_at + 5)), st8(u + 6, ld8(his_at + 6));
            st16(u + 0xA, static_cast<std::uint16_t>(who_of(p)));
            st8(u + 0x11, static_cast<std::uint8_t>(his)), st8(u + 0x12, 5), st8(u + 0x13, 1);
            st8(u + 0x14, 3), st8(u + 0x15, 0), st8(u + 0x16, static_cast<std::uint8_t>(his)), st16(u + 0x1A, 0);
            army.push_back({p, at, 0, 0, false});
            army.back().under = his;
        }

    // The squads: whose they are.
    std::vector<int> free;
    int gate = -1;
    for (int i = 0; i < static_cast<int>(kPerSide); ++i) {
        if (empty(side, i) || leads_here(i) || kind(side, i) < 2) continue;
        if (ld8(unit(side, i) + 0x15)) continue;
        if (kind(side, i) == 7 && gate < 0) gate = static_cast<int>(ld8(unit(side, i) + 6));
        free.push_back(i);
    }
    // As many squads as he has men for. More are made where the stage has too few, as long as there are records:
    // those that nobody uses.
    std::vector<int> quota, given(army.size());
    int wanted = 0, spare = 0;
    for (const Battle::Leader &l : army) wanted += l.men / 10;
    for (int i = 0; i < static_cast<int>(kPerSide); ++i) spare += empty(side, i);
    const int most = static_cast<int>(free.size()) + spare;
    for (const Battle::Leader &l : army) quota.push_back(l.men < 10 ? 0 : wanted <= most ? l.men / 10 : std::max(1, l.men / 10 * most / wanted));
    std::array<std::uint8_t, 32> plain{};  // what a squad of this stage looks like
    for (const int i : free)
        if (kind(side, i) == 7 || !plain[0x10])
            for (std::uint32_t k = 0; k < 32; ++k) plain[k] = static_cast<std::uint8_t>(ld8(unit(side, i) + k));
    for (int pass = 0; pass < 2; ++pass)  // first those that were his place's own, then whoever stands nearest
        for (bool more = true; more;) {
            more = false;
            for (std::size_t n = 0; n < army.size(); ++n) {
                if (given[n] >= quota[n]) continue;
                int best = -1;
                for (std::size_t f = 0; f < free.size(); ++f)
                    if ((pass || leader_of(side, free[f]) == army[n].unit) && (best < 0 || apart(side, free[f], army[n].unit) < apart(side, free[static_cast<std::size_t>(best)], army[n].unit))) best = static_cast<int>(f);
                if (best < 0) continue;
                const std::uint32_t u = unit(side, free[static_cast<std::size_t>(best)]);
                if (leader_of(side, free[static_cast<std::size_t>(best)]) != army[n].unit && ld8(u + 0x14) == 3) st8(u + 0x16, static_cast<std::uint8_t>(army[n].unit));
                st8(u + 0x11, static_cast<std::uint8_t>(army[n].unit));
                free.erase(free.begin() + best);
                ++given[n], more = true;
            }
        }
    for (const int i : free) st8(unit(side, i) + 0x10, 0);
    // The new ones: like one of his own, or the stage's; where they stand is settle_field's.
    g_new[side].clear();
    for (std::size_t n = 0, at = 1; n < army.size(); ++n) {
        std::array<std::uint8_t, 32> like_his = plain;
        for (int i = 0, seen = 0; i < static_cast<int>(kPerSide) && seen < 1; ++i)
            if (!empty(side, i) && leader_of(side, i) == army[n].unit && kind(side, i) >= 6 && !gate_captain(side, i)) {
                for (std::uint32_t k = 0; k < 32; ++k) like_his[k] = static_cast<std::uint8_t>(ld8(unit(side, i) + k));
                ++seen;
            }
        const std::uint32_t his_at = unit(side, army[n].unit);
        for (; given[n] < quota[n] && like_his[0x10]; ++given[n]) {
            while (at < kPerSide && !empty(side, static_cast<int>(at))) ++at;
            if (at >= kPerSide) break;
            const std::uint32_t u = unit(side, static_cast<int>(at));
            for (std::uint32_t k = 0; k < 32; ++k) st8(u + k, like_his[k]);
            for (const std::uint32_t k : {0u, 2u}) st16(u + k, ld16(his_at + k));
            st8(u + 5, ld8(his_at + 5)), st8(u + 0x11, static_cast<std::uint8_t>(army[n].unit)), st8(u + 0x15, 0);
            // Every second one stays with him, the others go for the enemy (mend_aims finds somebody).
            st8(u + 0x14, given[n] % 2 ? 3 : 1), st8(u + 0x16, static_cast<std::uint8_t>(given[n] % 2 ? army[n].unit : 255)), st16(u + 0x1A, 0);
            g_new[side].push_back(static_cast<int>(at));
        }
    }
    // What the stage's story had in mind for them: to go somewhere else (8 with a square that is not theirs). Here
    // officers go for the enemy, but for the commander, who holds; their men stay with them if they are near.
    for (int i = 0; i < static_cast<int>(kPerSide); ++i) {
        if (empty(side, i) || ld8(unit(side, i) + 0x14) != 8) continue;
        const std::uint32_t u = unit(side, i), square = ld8(u + 5);
        if (square == ((ld16(u) / 50u) << 4 | ld16(u + 2) / 50u)) continue;
        if (i == 0) st8(u + 0x14, 2);
        else if (leads_here(i) || apart(side, i, leader_of(side, i)) > 60) st8(u + 0x14, 1), st8(u + 0x16, 255);  // (mend_aims finds somebody)
        else st8(u + 0x14, 3), st8(u + 0x16, static_cast<std::uint8_t>(leader_of(side, i)));
    }
    // The commander stays where he is (settle_field puts the enemy's behind his army).
    if (side == 1 && !army.empty() && army.front().unit == 0) st8(unit(1, 0) + 0x14, 2);
    set_grade(side);
    // Only squads of kind 7 come back through a gate: everybody has some (reserves may be called).
    for (std::size_t n = 0; n < army.size(); ++n) {
        army[n].reserve = std::max(0, army[n].men / 10 - given[n]);
        int back = 0;
        for (int i = 0; i < static_cast<int>(kPerSide); ++i) back += !empty(side, i) && leader_of(side, i) == army[n].unit && kind(side, i) == 7;
        if (gate < 0 || back * 2 >= given[n]) continue;
        for (int i = 0; i < static_cast<int>(kPerSide) && back * 2 < given[n]; ++i)
            if (!empty(side, i) && leader_of(side, i) == army[n].unit && kind(side, i) == 6 && !gate_captain(side, i)) st8(unit(side, i) + 0x12, 7), st8(unit(side, i) + 6, static_cast<std::uint8_t>(gate)), ++back;
    }

    // Drill for his men and himself, and what the territory's walls are worth to those who defend it.
    const auto times = [](std::uint32_t at, float by) { st8(at, static_cast<std::uint8_t>(std::min(255.0f, static_cast<float>(ld8(at)) * by))); };
    const float walls = defends ? 1 + 0.06f * static_cast<float>(g_campaign.walls[static_cast<std::size_t>(land)]) : 1.0f;
    for (int i = 0; i < static_cast<int>(kPerSide); ++i) {
        if (empty(side, i)) continue;
        float by = 1;
        for (const Battle::Leader &l : army)
            if (l.unit == (leads_here(i) ? i : leader_of(side, i))) by = (1 + 0.06f * static_cast<float>(person(l.person).drill)) * (1 + (i == l.unit ? 0.05f : 0.02f) * static_cast<float>(rank_of(l.person) - 1)) * walls;
        const std::uint32_t at = unit(side, i);
        st16(at + 8, static_cast<std::uint16_t>(std::min(30000.0f, static_cast<float>(ld16(at + 8)) * by)));
        times(at + 0xE, by), times(at + 0xF, by);
    }
    for (std::size_t n = 0; n < army.size(); ++n)
        std::fprintf(stderr, "[emp] side %d: %s%s (unit %d, rank %d) %d men: %d squads here, %d to come\n", side, army[n].under >= 0 ? "  under him " : "", person_name(who_of(army[n].person)).c_str(), army[n].unit, rank_of(army[n].person), army[n].men, given[n], army[n].reserve);
}

// Whoever was told to attack or to stay with somebody who is not here.
void mend_aims() {
    for (int side = 0; side < 2; ++side)
        for (int i = 0; i < static_cast<int>(kPerSide); ++i) {
            if (empty(side, i)) continue;
            const std::uint32_t u = unit(side, i);
            const int does = ld8(u + 0x14), whom = ld8(u + 0x16);
            if (does == 3 && (empty(side, whom) || whom == i)) {
                if (leader_of(side, i) != i) st8(u + 0x16, static_cast<std::uint8_t>(leader_of(side, i)));
                else st8(u + 0x14, 1), st8(u + 0x16, 0);
            } else if (does == 1 && (whom >= static_cast<int>(kPerSide) || empty(1 - side, whom))) {
                const auto &foes = g_battle.army[1 - side];
                st8(u + 0x16, foes.empty() ? 0 : static_cast<std::uint8_t>(foes[static_cast<std::size_t>(i) % foes.size()].unit));
            }
        }
}

// THE FIELD KEEPS MOVING. Once a second: the player's own squads go for whoever is near, and come back to him when
// nobody is; and of the invaders one squad every few seconds that would hold its place for good sets out.
void keep_moving() {
    const auto x = [](int side, int i) { return std::bit_cast<float>(ld32(squad(side, i) + 4)); };
    const auto z = [](int side, int i) { return std::bit_cast<float>(ld32(squad(side, i) + 8)); };
    const auto nearest = [&](int side, int i, bool officers) {
        int best = -1;
        float least = 1e9f;
        for (int k = 0; k < static_cast<int>(kPerSide); ++k) {
            if (empty(1 - side, k) || gone(1 - side, k) || gate_captain(1 - side, k) || (officers && !leader_with(1 - side, k))) continue;
            if (const float d = std::hypot(x(1 - side, k) - x(side, i), z(1 - side, k) - z(side, i)); d < least) least = d, best = k;
        }
        return std::pair{best, least};
    };
    const auto told = [](int side, int i, std::uint32_t does, int whom) {
        const std::uint32_t u = unit(side, i);
        if (ld8(u + 0x14) == does && ld8(u + 0x16) == static_cast<std::uint32_t>(whom)) return;
        st8(u + 0x14, static_cast<std::uint8_t>(does)), st8(u + 0x16, static_cast<std::uint8_t>(whom));
        st16(u + 0x1A, 0), st8(squad(side, i) + 0x37, 1);
    };
    const int me = player_unit();
    if (leader_with(0, me))
        for (int i = 0; i < static_cast<int>(kPerSide); ++i) {
            if (i == me || empty(0, i) || gone(0, i) || leader_of(0, i) != me || kind(0, i) < 6 || gate_captain(0, i) || ld8(squad(0, i) + 0x36) == 5) continue;
            if (const float far = std::hypot(x(0, me) - x(0, i), z(0, me) - z(0, i)); far > 20000) continue;  // (they do what they were there for)
            const auto [foe_near, d] = nearest(0, i, false);
            if (foe_near >= 0 && d < 7000) told(0, i, 1, foe_near);
            else told(0, i, 3, me);
        }
    const std::uint32_t now = ld32(kClock) / 60;
    const int side = g_battle.attacking ? 0 : 1;
    if (now < 60 || now % 4) return;
    int first = -1;
    for (int i = 1; i < static_cast<int>(kPerSide) && first < 0; ++i) {
        if (empty(side, i) || gone(side, i) || gate_captain(side, i) || i == me || (side == 0 && leader_of(side, i) == me) || ld8(squad(side, i) + 0x36) == 5 || kind(side, i) < 2) continue;
        if (side == 0 && under_orders(squad(0, i))) continue;
        const std::uint32_t does = ld8(unit(side, i) + 0x14);
        if (does == 2 || does == 7 || (does == 8 && ld8(squad(side, i) + 0x37))) first = i;
    }
    if (first >= 0)
        if (const int whom = nearest(side, first, true).first; whom >= 0) told(side, first, 1, whom);
}

// A squad that comes near while the field is full steps in with the men there is room for, and the game forgets the
// others: they are not lost. Seen as many men going in one frame from a squad that is not in a fight.
std::array<std::array<std::uint8_t, kPerSide>, 2> g_had{}, g_no_room{};
void watch_room() {
    for (int side = 0; side < 2; ++side)
        for (int i = 0; i < static_cast<int>(kPerSide); ++i) {
            auto &had = g_had[static_cast<std::size_t>(side)][static_cast<std::size_t>(i)], &out = g_no_room[static_cast<std::size_t>(side)][static_cast<std::size_t>(i)];
            const std::uint32_t full = ld8(unit(side, i) + 0x10), men = !full || gone(side, i) ? 0 : ld8(squad(side, i) + 0x2A);
            if (!had) had = static_cast<std::uint8_t>(full);
            if (!men || men + out > full) out = 0;  // beaten, or a fresh one in its place
            else if (had >= men + 6) out = static_cast<std::uint8_t>(std::min(full - men, out + had - men));
            had = static_cast<std::uint8_t>(men);
        }
}
// How many men everybody has now.
void count_men() {
    for (int side = 0; side < 2; ++side)
        for (Battle::Leader &l : g_battle.army[side]) {
            l.fell = l.fell || gone(side, l.unit);
            float men = static_cast<float>(l.reserve) * (l.fell ? 5.0f : 10.0f);  // (of those who never came to fight for the beaten one, half go home)
            for (int i = 0; i < static_cast<int>(kPerSide); ++i)
                if (i != l.unit && !empty(side, i) && !gone(side, i) && leader_of(side, i) == l.unit && !gate_captain(side, i) && !sub_general(side, i))
                    men += 10 * std::min(1.0f, static_cast<float>(ld8(squad(side, i) + 0x2A) + g_no_room[static_cast<std::size_t>(side)][static_cast<std::size_t>(i)]) / static_cast<float>(ld8(unit(side, i) + 0x10)));
            l.men = std::min(l.men, static_cast<int>(std::lround(men)));
        }
}
// Who has beaten the squads that have gone since the last time: whose squad was fighting it, or the player
// if he is near, or the nearest officer.
void count_deeds() {
    static std::array<std::array<bool, kPerSide>, 2> was{};
    if (!g_battle.fought) {
        for (int side = 0; side < 2; ++side)
            for (int i = 0; i < static_cast<int>(kPerSide); ++i) was[static_cast<std::size_t>(side)][static_cast<std::size_t>(i)] = gone(side, i);
        return;
    }
    const auto x = [](int side, int i) { return std::bit_cast<float>(ld32(squad(side, i) + 4)); };
    const auto z = [](int side, int i) { return std::bit_cast<float>(ld32(squad(side, i) + 8)); };
    for (int side = 0; side < 2; ++side)
        for (int i = 0; i < static_cast<int>(kPerSide); ++i) {
            const bool now = gone(side, i);
            if (std::exchange(was[static_cast<std::size_t>(side)][static_cast<std::size_t>(i)], now) == now || !now || empty(side, i)) continue;
            const int other = 1 - side;
            const auto far = [&](int j) { return std::hypot(x(other, j) - x(side, i), z(other, j) - z(side, i)); };
            Battle::Leader *who = nullptr;
            for (int j = 0; j < static_cast<int>(kPerSide) && !who; ++j)
                if (!empty(other, j) && !gone(other, j) && ld8(squad(other, j) + 0x36) == 5 && ld8(squad(other, j) + 0x3C) == static_cast<std::uint32_t>(i)) who = leader_with(other, j) ? leader_with(other, j) : leader_with(other, leader_of(other, j));
            if (other == 0)
                for (Battle::Leader &l : g_battle.army[0])
                    if (l.person == g_battle.player && far(l.unit) < 2500) who = &l;
            if (!who) {
                float least = 1e9f;
                for (Battle::Leader &l : g_battle.army[other])
                    if (!l.fell && far(l.unit) < least) least = far(l.unit), who = &l;
            }
            if (!who) continue;
            if (leader_with(side, i)) ++who->officers;
            else ++who->squads;
            ++g_battle.beaten[side];
        }
    g_battle.kills = static_cast<int>(ld16(kKills));
}
int side_men(int side) {  // (without the sub generals')
    int sum = 0;
    for (const Battle::Leader &l : g_battle.army[side]) sum += l.under < 0 ? l.men : 0;
    return sum;
}
int side_reserve(int side) {
    int sum = 0;
    for (const Battle::Leader &l : g_battle.army[side]) sum += l.reserve;
    return sum;
}
Battle::Leader *leader_with(int side, int unit_number) {
    for (Battle::Leader &l : g_battle.army[side])
        if (l.unit == unit_number) return &l;
    return nullptr;
}

// --- tactics ---

std::uint32_t g_limit_at = 0, g_limit_was = 0;
struct Said { std::string what; Colour colour{}; std::uint64_t until = 0; bool shown = false; } g_said;
// The pause menu's own page for them. Its list (kList: the kinds of its rows, kRowCount) gets one row more, of
// the kind 2P QUIT has; the row's word is ours (write_tactics_word), its page the cave at kPageCue.
struct Page { int row = 0; int word = 0; std::uint64_t seen = 0; bool dirty = true; } g_page;
constexpr std::uint32_t kList = 0x004C29E0u, kRowCount = kGp0 - 0x70B8u, kSeventhRow = 0x004C2A60u, kTacticsRow = 4;
bool tactics_in_list() { return g_battle.fought && ld32(kRowCount) == 7 && ld32(kList + 4 * 3) == kTacticsRow; }
std::uint32_t seconds() { return ld32(kClock) / 60; }
int foe();

void say(int side, const std::string &what) {
    g_said = {what, side ? Colour{255, 120, 110} : Colour{140, 190, 255}, frame_count() + 300, false};
    std::fprintf(stderr, "[emp] %u s: %s\n", seconds(), what.c_str());
}

std::vector<Tactic> for_pause() {
    std::vector<Tactic> out;
    for (const Tactic t : g_battle.tactics[0])
        if (!at_start(t)) out.push_back(t);
    return out;
}

void use_tactic(int side, Tactic t) {
    const std::uint32_t us = static_cast<std::uint32_t>(side), them = us ^ 1;
    auto &left = g_battle.tactics[side];
    const auto at = std::find(left.begin(), left.end(), t);
    if (at == left.end()) return;
    left.erase(at);
    g_battle.used[side].push_back(t);
    const std::string who = kRealms[static_cast<std::size_t>(side ? foe() : g_campaign.you)].name, other = kRealms[static_cast<std::size_t>(side ? g_campaign.you : foe())].name;
    std::string what;
    switch (t) {
    case Tactic::rally: call_game(g_cpu, 0x00158E80u, {us, 250}), what = who + ": morale +250"; break;
    case Tactic::dishearten: call_game(g_cpu, 0x00158E80u, {them, static_cast<std::uint32_t>(-250)}), what = other + ": morale -250"; break;
    case Tactic::fire: g_battle.fire_until[them] = seconds() + 30, what = other + ": distant squads -12 HP/sec for 30 seconds"; break;
    case Tactic::reserves:
        for (Battle::Leader &l : g_battle.army[side])
            if (!l.fell && l.under < 0) ++l.reserve, l.men += kSquadMen;
        what = who + ": +1 reserve squad per officer";
        break;
    case Tactic::poison:
        // (as the fire: what a squad out of sight has left is +0x32; those in sight have their men's own)
        for (int i = 0; i < static_cast<int>(kPerSide); ++i) {
            if (const int s = static_cast<int>(them); empty(s, i) || gone(s, i) || officer(s, i) || kind(s, i) < 2 || gate_captain(s, i)) continue;
            const std::uint32_t health = squad(static_cast<int>(them), i) + 0x32;
            st16(health, static_cast<std::uint16_t>(std::max(1u, ld16(health) * 3u / 4)));
        }
        what = other + ": distant squads -25% HP";
        break;
    case Tactic::march: g_battle.speed[side] = 2, g_battle.march_until[side] = seconds() + 300, what = who + ": distant squads 2x speed for 5 minutes"; break;
    case Tactic::gates:
        for (const Battle::Leader &l : g_battle.army[them]) {
            const std::uint32_t health = squad(static_cast<int>(them), l.unit) + 0x32;
            st16(health, static_cast<std::uint16_t>(std::max(1u, ld16(health) * 3u / 4)));
        }
        what = other + ": officers -25% HP";
        break;
    case Tactic::longer: what = "Time limit +15 minutes"; break;
    case Tactic::shorter: what = "Time limit -15 minutes"; break;
    case Tactic::scouts: what = who + ": Unit Info shows enemy targets"; break;
    }
    say(side, what);
}

// Thirty minutes, and what the tactics make of it. Before the briefing, which shows it.
void set_limit() {
    int minutes = 30;
    for (const auto &all : g_battle.tactics)
        for (const Tactic t : all) minutes += t == Tactic::longer ? 15 : t == Tactic::shorter ? -15 : 0;
    g_limit_at = kLimits + 4 * ld8(kScenario), g_limit_was = ld32(g_limit_at);
    st32(g_limit_at, static_cast<std::uint32_t>(std::clamp(minutes, 10, 60)) * kMinute);
    if (const char *limit = std::getenv("PS2_EMP_LIMIT")) st32(g_limit_at, static_cast<std::uint32_t>(std::atoi(limit)) * 60);  // seconds (tests)
}

// When the other ruler thinks the time has come.
void their_tactics() {
    const std::uint32_t now = seconds();
    const int men = side_men(1);
    for (const Tactic t : std::vector<Tactic>(g_battle.tactics[1])) {
        bool time = false;
        switch (t) {
        case Tactic::march: time = now > 20; break;
        case Tactic::poison: time = now > 60; break;
        case Tactic::dishearten: time = now > 120; break;
        case Tactic::fire: time = now > 180; break;
        case Tactic::rally: time = now > 240 || men * 10 < g_battle.began[1] * 8; break;
        case Tactic::reserves: time = men * 10 < g_battle.began[1] * 6; break;
        default: break;
        }
        if (time) {
            use_tactic(1, t);
            return;  // (one at a time)
        }
    }
}

// Once a second of the battle's clock.
void tactics_go_on() {
    static std::uint32_t last = 0;
    const std::uint32_t now = seconds();
    if (std::exchange(last, now) == now) return;
    for (int side = 0; side < 2; ++side) {
        if (g_battle.speed[side] != 1 && now >= g_battle.march_until[side]) g_battle.speed[side] = 1;
        if (now < g_battle.fire_until[side])
            for (int i = 0; i < static_cast<int>(kPerSide); ++i) {
                if (empty(side, i) || gone(side, i) || officer(side, i) || kind(side, i) < 2 || gate_captain(side, i)) continue;
                const std::uint32_t health = squad(side, i) + 0x32;
                st16(health, static_cast<std::uint16_t>(std::max(1, static_cast<int>(ld16(health)) - kBurn)));
            }
    }
    their_tactics();
}

int foe() { return g_campaign.owner[static_cast<std::size_t>(g_battle.attacking ? g_battle.march.to : g_battle.march.from)]; }

// --- deployment ---

struct Deploy {
    bool on = false;
    float x = 40000, z = 40000;
    int held = -1;                 // the officer in hand
    std::vector<std::uint8_t> ours;  // 80 x 80: where our squads may stand
    std::uint64_t seen = 0;
    bool shown = false, dirty = true;
    bool before = true;            // before the battle, not in its pause menu
} g_deploy;

bool open_tile(int x, int z) {
    if (x < 0 || z < 0 || x >= 80 || z >= 80) return false;
    const int t = ld8(kTiles + static_cast<std::uint32_t>(x * 80 + z));
    return t == 2 || t == 3;
}
int tile(float v) { return static_cast<int>(v / 1000); }
float unit_x(int side, int i) { return static_cast<float>(ld16(unit(side, i))) * 100; }
float unit_z(int side, int i) { return static_cast<float>(ld16(unit(side, i) + 2)) * 100; }

// The squares (5 x 5 tiles) where the stage itself has people. The ground goes on past the edge of the field, along
// the roads that lead away, but whoever stands there has left the battle: a commander there loses it at once.
std::array<bool, 256> field_squares() {
    std::array<bool, 256> field{};
    for (int side = 0; side < 2; ++side)
        for (int i = 0; i < static_cast<int>(kPerSide); ++i)
            if (in_use(side, i)) field[static_cast<std::size_t>(std::clamp(tile(unit_x(side, i)), 0, 79) / 5 * 16 + std::clamp(tile(unit_z(side, i)), 0, 79) / 5)] = true;
    return field;
}

// Our part of the field: nearer to where our squads begin than to the enemy's, and not in his face.
void mark_ours() {
    g_deploy.ours.assign(6400, 0);
    const std::array<bool, 256> field = field_squares();
    for (int x = 0; x < 80; ++x)
        for (int z = 0; z < 80; ++z) {
            if (!open_tile(x, z) || !field[static_cast<std::size_t>(x / 5 * 16 + z / 5)]) continue;
            float near[2] = {1e9f, 1e9f};
            for (int side = 0; side < 2; ++side)
                for (int i = 0; i < static_cast<int>(kPerSide); ++i)
                    if (in_use(side, i) && !gone(side, i)) near[side] = std::min(near[side], std::hypot(unit_x(side, i) - static_cast<float>(x * 1000 + 500), unit_z(side, i) - static_cast<float>(z * 1000 + 500)));
            g_deploy.ours[static_cast<std::size_t>(x * 80 + z)] = near[0] <= near[1] && near[1] > 5000;
        }
}
bool is_ours(int x, int z) { return x >= 0 && z >= 0 && x < 80 && z < 80 && g_deploy.ours[static_cast<std::size_t>(x * 80 + z)]; }

// The cursor need not hit a narrow path exactly.
bool near_ours(float x, float z) {
    for (int dx = -1; dx <= 1; ++dx)
        for (int dz = -1; dz <= 1; ++dz)
            if (is_ours(tile(x) + dx, tile(z) + dz)) return true;
    return false;
}

// The nearest free tile of ours to a place; no two squads on one.
bool free_tile(float x, float z, const std::vector<std::uint8_t> &taken, int &tx, int &tz) {
    float best = 1e9f;
    for (int a = 0; a < 80; ++a)
        for (int b = 0; b < 80; ++b) {
            if (!is_ours(a, b) || taken[static_cast<std::size_t>(a * 80 + b)]) continue;
            const float d = std::hypot(static_cast<float>(a * 1000 + 500) - x, static_cast<float>(b * 1000 + 500) - z);
            if (d < best) best = d, tx = a, tz = b;
        }
    return best < 8000;
}

// An officer goes somewhere else, and the squads that stand around him and follow him go with him.
bool move_officer(const Cpu &c, int who, float x, float z) {
    std::vector<int> moving{who};
    const float from_x = unit_x(0, who), from_z = unit_z(0, who);
    for (int i = 0; i < static_cast<int>(kPerSide); ++i)
        if (i != who && in_use(0, i) && (!officer(0, i) || sub_general(0, i)) && !gate_captain(0, i) && !gone(0, i) && (leader_of(0, i) == who || general_of(0, i) == who) && std::hypot(unit_x(0, i) - from_x, unit_z(0, i) - from_z) < 6000) moving.push_back(i);
    std::vector<std::uint8_t> taken(6400);
    for (int side = 0; side < 2; ++side)
        for (int i = 0; i < static_cast<int>(kPerSide); ++i)
            if (in_use(side, i) && !gone(side, i) && (side || std::find(moving.begin(), moving.end(), i) == moving.end()))
                taken[static_cast<std::size_t>(std::clamp(tile(unit_x(side, i)), 0, 79) * 80 + std::clamp(tile(unit_z(side, i)), 0, 79))] = 1;
    std::vector<std::pair<int, int>> to;
    for (const int i : moving) {
        int tx = 0, tz = 0;
        if (!free_tile(x + unit_x(0, i) - from_x, z + unit_z(0, i) - from_z, taken, tx, tz)) return false;
        taken[static_cast<std::size_t>(tx * 80 + tz)] = 1;
        to.push_back({tx, tz});
    }
    for (std::size_t k = 0; k < moving.size(); ++k) {
        st16(unit(0, moving[k]), static_cast<std::uint16_t>(to[k].first * 10 + 5));
        st16(unit(0, moving[k]) + 2, static_cast<std::uint16_t>(to[k].second * 10 + 5));
    }
    // The game makes its squads from the records again, as it did when it read the stage.
    for (const std::uint32_t routine : {0x0010ED40u, 0x001BAE30u, 0x00158F80u, 0x0010EB70u}) call_game(c, routine, {});
    return true;
}

// EVERYBODY IN HIS PLACE, once, when the briefing opens (only then the field's ground is there, kTiles).
// The enemy's commander stands behind his army: in some stages he led it from the front, for the story's
// sake. Behind is measured the way people walk, from our officers over open ground: he goes, with those
// around him, to that place of his own army's that most of it stands before. Then sub generals beside their officers, and the squads the stage did not have.
void settle_field(const Cpu &c) {
    if (std::exchange(g_settled, true)) return;
    // PS2_EMP_FIELD=<file>: the ground and everybody's place before (0) and after (1), for tests.
    const auto note = [](int when) {
        const char *path = std::getenv("PS2_EMP_FIELD");
        std::FILE *f = path ? std::fopen(path, when ? "a" : "w") : nullptr;
        if (!f) return;
        for (std::uint32_t t = 0; t < 6400 && !when; ++t) std::fprintf(f, "%u%c", ld8(kTiles + t), t == 6399 ? '\n' : ' ');
        for (int side = 0; side < 2; ++side)
            for (int i = 0; i < static_cast<int>(kPerSide); ++i)
                if (!empty(side, i)) std::fprintf(f, "%d %d %d %d %d %d %d %d\n", when, side, i, ld16(unit(side, i)), ld16(unit(side, i) + 2), kind(side, i), leader_of(side, i), gate_captain(side, i));
        std::fclose(f);
    };
    note(0);
    const auto at_tile = [](int side, int i) { return std::clamp(tile(unit_x(side, i)), 0, 79) * 80 + std::clamp(tile(unit_z(side, i)), 0, 79); };
    // How far it is to walk from the nearest of our officers, in tenths of a tile. Ditches, walls and gates count as
    // fifteen tiles: some places are only reached through a gate that opens later, or over a bridge the ground
    // (kTiles) does not show, and are far, not nowhere.
    std::vector<int> steps(6400, 1 << 28);
    const auto start = [&](int side, int i) {
        int best = -1;
        float least = 1e9f;
        for (int t = 0; t < 6400; ++t)
            if (open_tile(t / 80, t % 80))
                if (const float d = std::hypot(static_cast<float>(t / 80) - unit_x(side, i) / 1000, static_cast<float>(t % 80) - unit_z(side, i) / 1000); d < least) least = d, best = t;
        return best;
    };
    std::vector<std::pair<int, int>> heap;  // how far, which tile; the nearest on top
    const auto reach = [&](int t, int d) {
        if (d >= steps[static_cast<std::size_t>(t)]) return;
        steps[static_cast<std::size_t>(t)] = d;
        heap.push_back({-d, t}), std::push_heap(heap.begin(), heap.end());
    };
    for (const Battle::Leader &l : g_battle.army[0])
        if (const int t = start(0, l.unit); t >= 0) reach(t, 0);
    while (!heap.empty()) {
        std::pop_heap(heap.begin(), heap.end());
        const auto [minus, t] = heap.back();
        heap.pop_back();
        if (-minus > steps[static_cast<std::size_t>(t)]) continue;
        for (int dx = -1; dx <= 1; ++dx)
            for (int dz = -1; dz <= 1; ++dz) {
                const int x = t / 80 + dx, z = t % 80 + dz;
                if ((!dx && !dz) || x < 0 || z < 0 || x >= 80 || z >= 80) continue;
                reach(x * 80 + z, -minus + (dx && dz ? 14 : 10) * (open_tile(x, z) ? 1 : 15));
            }
    }
    const auto far = [&](int i) { return steps[static_cast<std::size_t>(start(1, i))]; };
    std::vector<std::pair<int, int>> theirs;  // each of them who can be reached: how far, who
    for (int i = 0; i < static_cast<int>(kPerSide); ++i)
        if (!empty(1, i) && kind(1, i) >= 2 && !gate_captain(1, i) && !sub_general(1, i) && !is_new(1, i))
            theirs.push_back({far(i), i});
    const auto before_him = [&](int d) { return theirs.empty() ? 0.0f : static_cast<float>(std::count_if(theirs.begin(), theirs.end(), [&](const auto &t) { return t.first <= d; })) / static_cast<float>(theirs.size()); };
    std::vector<std::uint8_t> taken(6400);
    const auto look = [&] {
        std::fill(taken.begin(), taken.end(), std::uint8_t{0});
        for (int side = 0; side < 2; ++side)
            for (int i = 0; i < static_cast<int>(kPerSide); ++i)
                if (!empty(side, i) && !sub_general(side, i) && !is_new(side, i)) taken[static_cast<std::size_t>(at_tile(side, i))] = 1;
    };
    const std::array<bool, 256> field = field_squares();
    // The nearest free open tile of the field.
    const auto put_near = [&](int side, int i, float x, float z) {
        int best = -1;
        float least = 1e9f;
        for (int t = 0; t < 6400; ++t) {
            if (taken[static_cast<std::size_t>(t)] || !open_tile(t / 80, t % 80) || !field[static_cast<std::size_t>(t / 80 / 5 * 16 + t % 80 / 5)]) continue;
            const float d = std::hypot(static_cast<float>(t / 80 * 1000 + 500) - x, static_cast<float>(t % 80 * 1000 + 500) - z);
            if (d < least) least = d, best = t;
        }
        if (best < 0) return;
        taken[static_cast<std::size_t>(best)] = 1;
        const std::uint32_t u = unit(side, i), tx = static_cast<std::uint32_t>(best / 80 * 10 + 5), tz = static_cast<std::uint32_t>(best % 80 * 10 + 5);
        st16(u, static_cast<std::uint16_t>(tx)), st16(u + 2, static_cast<std::uint16_t>(tz));
        st8(u + 5, static_cast<std::uint8_t>((tx / 50) << 4 | tz / 50));
    };
    look();
    if (!g_battle.army[1].empty() && !theirs.empty()) {
        const int chief = g_battle.army[1].front().unit, was = far(chief);
        constexpr float kEnough = 0.85f;
        const float had = before_him(was);
        if (had < kEnough) {
            // Not the very last, who may be a lone squad in a corner: among those behind enough, where most of them are.
            int to = -1;
            float best = -1;
            for (const auto &[d, i] : theirs) {
                const float part = before_him(d);
                int company = 0;
                for (const auto &t : theirs) company += t.second != i && std::hypot(unit_x(1, t.second) - unit_x(1, i), unit_z(1, t.second) - unit_z(1, i)) < 7000;
                const float worth = std::min(part, 0.97f) * 100 + static_cast<float>(std::min(company, 8)) * (part >= kEnough ? 1.0f : 0.1f);
                if (worth > best) best = worth, to = i;
            }
            if (to >= 0 && to != chief) {
                const float fx = unit_x(1, chief), fz = unit_z(1, chief), x = unit_x(1, to), z = unit_z(1, to);
                std::vector<int> moving{chief};
                for (int i = 0; i < static_cast<int>(kPerSide); ++i)
                    if (i != chief && !empty(1, i) && kind(1, i) >= 6 && !gate_captain(1, i) && (leader_of(1, i) == chief || general_of(1, i) == chief) && !is_new(1, i) && std::hypot(unit_x(1, i) - fx, unit_z(1, i) - fz) < 6000) moving.push_back(i);
                for (const int i : moving) put_near(1, i, x + unit_x(1, i) - fx, z + unit_z(1, i) - fz);
                look();
            }
        }
        std::fprintf(stderr, "[emp] the enemy's commander: %.0f%% of his army stood before him, now %.0f%%\n", 100 * had, 100 * before_him(far(chief)));
    }
    // Sub generals beside their officers.
    int subs[2]{};
    for (int side = 0; side < 2; ++side)
        for (const Battle::Leader &l : g_battle.army[side])
            if (l.under >= 0) put_near(side, l.unit, unit_x(side, l.under), unit_z(side, l.under)), ++subs[side];
    // The new squads: spreading out from their officer over the open field, on their own army's part of it, one to a
    // tile; and more to a tile where the field is small.
    std::vector<std::uint8_t> whose(6400, 2), many(6400);
    for (int t = 0; t < 6400; ++t) {
        if (!open_tile(t / 80, t % 80) || !field[static_cast<std::size_t>(t / 80 / 5 * 16 + t % 80 / 5)]) continue;
        float near[2] = {1e9f, 1e9f};
        for (int side = 0; side < 2; ++side)
            for (int i = 0; i < static_cast<int>(kPerSide); ++i)
                if (!empty(side, i) && !is_new(side, i)) near[side] = std::min(near[side], std::hypot(unit_x(side, i) - static_cast<float>(t / 80 * 1000 + 500), unit_z(side, i) - static_cast<float>(t % 80 * 1000 + 500)));
        whose[static_cast<std::size_t>(t)] = near[0] <= near[1] ? 0 : 1;
    }
    for (int side = 0; side < 2; ++side)
        for (int i = 0; i < static_cast<int>(kPerSide); ++i)
            if (!empty(side, i) && !is_new(side, i)) ++many[static_cast<std::size_t>(at_tile(side, i))];
    for (int side = 0; side < 2; ++side)
        for (const Battle::Leader &l : g_battle.army[side]) {
            std::vector<int> his;
            for (const int i : g_new[side])
                if (leader_of(side, i) == l.unit) his.push_back(i);
            const int from = start(side, l.unit);
            if (his.empty() || from < 0) continue;
            std::vector<std::uint8_t> been(6400);
            std::vector<int> flood{from};
            been[static_cast<std::size_t>(from)] = 1;
            for (std::size_t k = 0; k < flood.size(); ++k)
                for (int dx = -1; dx <= 1; ++dx)
                    for (int dz = -1; dz <= 1; ++dz) {
                        const int x = flood[k] / 80 + dx, z = flood[k] % 80 + dz;
                        if (!open_tile(x, z) || been[static_cast<std::size_t>(x * 80 + z)] || whose[static_cast<std::size_t>(x * 80 + z)] != side) continue;
                        been[static_cast<std::size_t>(x * 80 + z)] = 1, flood.push_back(x * 80 + z);
                    }
            std::size_t n = 0;
            for (std::uint8_t full = 1; full < 100 && n < his.size(); ++full)
                for (const int t : flood) {
                    if (n >= his.size()) break;
                    if (many[static_cast<std::size_t>(t)] >= full || whose[static_cast<std::size_t>(t)] != side) continue;
                    ++many[static_cast<std::size_t>(t)];
                    const std::uint32_t u = unit(side, his[n++]), tx = static_cast<std::uint32_t>(t / 80 * 10 + 5), tz = static_cast<std::uint32_t>(t % 80 * 10 + 5);
                    st16(u, static_cast<std::uint16_t>(tx)), st16(u + 2, static_cast<std::uint16_t>(tz));
                    st8(u + 5, static_cast<std::uint8_t>((tx / 50) << 4 | tz / 50));
                }
        }
    std::fprintf(stderr, "[emp] officers %zu and %zu, sub generals %d and %d, battle level %d\n", g_battle.army[0].size() - static_cast<std::size_t>(subs[0]), g_battle.army[1].size() - static_cast<std::size_t>(subs[1]), subs[0], subs[1], grade_of(g_campaign.season) + 1);
    note(1);
    for (const std::uint32_t routine : {0x0010ED40u, 0x001BAE30u, 0x00158F80u, 0x0010EB70u}) call_game(c, routine, {});
}

// Where a place of the battlefield is on the briefing's map: the map is a model of it, a hundredth of its size, moved to the middle.
Spot on_map(float x, float z) {
    const auto m = [](int row, int column) { return std::bit_cast<float>(ld32(kMatrix + static_cast<std::uint32_t>(row * 16 + column * 4))); };
    const auto middle = [](std::uint32_t i) { return std::bit_cast<float>(ld32(kMapMiddle + 4 * i)); };
    const float mx = x / 100 + middle(0), my = middle(1), mz = z / 100 + middle(2);
    const auto part = [&](int column) { return mx * m(0, column) + my * m(1, column) + mz * m(2, column) + m(3, column); };
    const float w = std::max(part(3), 1.0f);
    return {320 + 320 * part(0) / w, 224 + 224 * part(1) / w};
}

std::string officer_name(int side, int i) {
    return person_name(ld16(unit(side, i) + 0xA));
}
int gates(int side) {
    int n = 0;
    for (std::uint32_t at = kGates; at < kGates + 16 * 12; at += 12) n += ld8(at + 2) == static_cast<std::uint32_t>(side) && ld32(at + 8) == kStillOpen;
    return n;
}

int officer_near(float x, float z) {
    int best = -1;
    float least = 3500;
    for (int i = 0; i < static_cast<int>(kPerSide); ++i)
        if (officer(0, i) && !gone(0, i))
            if (const float d = std::hypot(unit_x(0, i) - x, unit_z(0, i) - z); d < least) least = d, best = i;
    return best;
}

// --- everyone on the map ---

bool leads(int side, int i) { return officer(side, i) && (i == 0 || ld8(unit(side, i) + 0x13) == 4); }  // the game has a figure for these
int player_unit() { return static_cast<int>(ld32(0x00331300u + 0x366Cu)); }
float now_x(int side, int i) { return std::bit_cast<float>(ld32(squad(side, i) + 4)); }
float now_z(int side, int i) { return std::bit_cast<float>(ld32(squad(side, i) + 8)); }

// The generals without a figure on the map get a small shield, every squad a dot. free: where the page has nothing of its own.
template <class F>
void draw_everyone(F free) {
    constexpr Colour kSide[2] = {{110, 170, 255}, {255, 110, 100}}, kDark{10, 8, 14};
    for (int pass = 0; pass < 2; ++pass)
        for (int side = 0; side < 2; ++side)
            for (int i = 0; i < static_cast<int>(kPerSide); ++i) {
                if (!in_use(side, i) || gone(side, i) || gate_captain(side, i) || leads(side, i) || sub_general(side, i) || (side == 0 && i == player_unit()) || officer(side, i) != (pass == 1)) continue;
                const Spot s = on_map(now_x(side, i), now_z(side, i));
                if (!free(s)) continue;
                if (pass) {
                    disc(s.x, s.y, 3.6f, kDark, 0.9f);
                    disc(s.x, s.y, 2.8f, kSide[side]);
                    disc(s.x, s.y, 1.1f, {255, 255, 255});
                } else {
                    disc(s.x, s.y, 1.5f, kDark, 0.7f);
                    disc(s.x, s.y, 1.05f, kSide[side]);
                }
            }
}
// SUB GENERALS have the officers' own figure on the map, smaller. The game keeps 0x30 bytes for each of its ten
// officers a side (kFigures: a turn, +0x10 the place, +0x20 there is one, +0x24 whose, +0x28 its size, +0x2C how it
// is lit) and draws each with 0x2166B0, which keeps nothing of them: so these are drawn the same way, one after another.
constexpr std::uint32_t kFigures = 0x00588680u, kOneFigure = 0x060B3100u, kDrawFigure = 0x002166B0u;
constexpr std::uint32_t kGateFigures = 0x00588320u;  // sixteen more, drawn after these
constexpr float kSmall = 0.6f;
void small_figures(const Cpu &c) {
    for (std::uint32_t i = 0; i < 16; ++i) st32(kGateFigures + i * 0x30 + 0x20, 0);  // (nobody holds a gate here)
    const auto put_float = [](std::uint32_t at, float v) { st32(at, std::bit_cast<std::uint32_t>(v)); };
    for (int side = 0; side < 2; ++side)
        for (const Battle::Leader &l : g_battle.army[side]) {
            if (l.under < 0 || empty(side, l.unit) || gone(side, l.unit) || (side == 0 && l.unit == player_unit())) continue;
            // Lit as his officer's, which blinks when he is chosen.
            std::uint32_t lit = 0;
            for (std::uint32_t row = 0; row < 10; ++row)
                if (const std::uint32_t f = kFigures + static_cast<std::uint32_t>(side) * 0x1E0u + row * 0x30u; ld32(f + 0x20) && ld8(0x00331300u + static_cast<std::uint32_t>(side) * 0x1B00u + row * 0x240u + 0x220u) == static_cast<std::uint32_t>(l.under)) lit = ld32(f + 0x2C);
            for (std::uint32_t i = 0; i < 0x30; i += 4) st32(kOneFigure + i, 0);
            st32(kOneFigure + 4, ld32(squad(side, l.unit) + 0x1C));
            put_float(kOneFigure + 0xC, 1), put_float(kOneFigure + 0x1C, 1);
            put_float(kOneFigure + 0x10, now_x(side, l.unit) / 100), put_float(kOneFigure + 0x18, now_z(side, l.unit) / 100);
            st32(kOneFigure + 0x20, 1), st32(kOneFigure + 0x24, side ? 0 : 1);
            put_float(kOneFigure + 0x28, kSmall), st32(kOneFigure + 0x2C, lit);
            call_game(c, kDrawFigure, {kOneFigure, c.r[29].w[0] + 0x50});
        }
}
// The map has been turned, or the camera has moved.
bool map_moved() {
    static std::uint32_t was = 0;
    std::uint32_t now = 0;
    for (std::uint32_t i = 0; i < 16; ++i) now = now * 31 + ld32(kMatrix + 4 * i);
    return std::exchange(was, now) != now;
}

constexpr Colour kPale{240, 234, 214}, kGold{255, 214, 0}, kDim{176, 166, 146}, kFrame{150, 14, 30}, kOurs{90, 150, 255}, kTheirs{255, 90, 80};
void window(float x0, float y0, float x1, float y1) {
    box(x0 - 1.5f, y0 - 1.5f, x1 + 1.5f, y1 + 1.5f, kFrame);
    box(x0, y0, x1, y1, {6, 4, 26});
}

void cursor(Spot s, Colour c);
void draw_deploy() {
    g_picture.assign(static_cast<std::size_t>(kWide * kTall), 0);  // see-through: the game's map is under it
    draw_everyone([](Spot s) { return g_deploy.on ? s.x > 172 && s.y < 406 : s.y < 382 && (s.x > 180 || s.y < 128 || (s.y > 280 && s.y < 336)); });
    if (!g_deploy.on && !g_deploy.before) return;  // (the pause menu)
    if (!g_deploy.on) {
        window(178, 386, 470, 405);
        text(186, 387, "SELECT: Deploy your squads", 0.68f, kGold);
        // Who fights whom, over the stage's own two sides.
        window(76, 15, 345, 105);
        put(stage_names(g_battle.field.stage), 0, static_cast<float>(stage_name_row(g_battle.field.stage)) * 48, 304, 48, 90, 10, 240, 38);
        for (int side = 0; side < 2; ++side) {
            const Realm &r = kRealms[static_cast<std::size_t>(side ? foe() : g_campaign.you)];
            const float x = side ? 214.0f : 82.0f;
            put(force_names(), 0, static_cast<float>(r.forces) * 32, 184, 32, x, 44, 130, 22.6f, 1, side ? &kTheirs : &kOurs);
            text(x + 2, 64, squads(side_men(side)), 0.66f, side ? kTheirs : kOurs);
        }
    } else {
        // Where they may stand, while somebody is in hand.
        if (g_deploy.held >= 0)
            for (int x = 0; x < 80; ++x)
                for (int z = 0; z < 80; ++z)
                    if (is_ours(x, z)) {
                        const Spot s = on_map(static_cast<float>(x * 1000 + 500), static_cast<float>(z * 1000 + 500));
                        disc(s.x, s.y, 1.5f, kOurs, 0.55f);
                    }
        for (int i = 0; i < static_cast<int>(kPerSide); ++i)
            if (officer(0, i) && !gone(0, i)) {
                const Spot s = on_map(unit_x(0, i), unit_z(0, i));
                ring(s.x, s.y, 5, 1.2f, i == g_deploy.held ? kGold : kPale, 0.9f);
            } else if (gate_captain(0, i) && !gone(0, i)) {
                const Spot s = on_map(unit_x(0, i), unit_z(0, i));
                ring(s.x, s.y, 5, 1.2f, kOurs, 0.9f);
            }
        const Spot s = on_map(g_deploy.x, g_deploy.z);
        const int who = g_deploy.held >= 0 ? g_deploy.held : officer_near(g_deploy.x, g_deploy.z);
        const bool fine = g_deploy.held < 0 || near_ours(g_deploy.x, g_deploy.z);
        const Colour c = fine ? kGold : kTheirs;
        cursor(s, c);
        // Who it is, instead of the briefing's buttons.
        window(12, 128, 168, 292);
        text(22, 131, "DEPLOYMENT", 0.85f, kGold);
        if (who >= 0) {
            const int id = ld16(unit(0, who) + 0xA);
            put(face_in(face_of(id), g_campaign.you), 0, 0, 64, 80, 22, 158, 48, 60);
            text(76, 160, officer_name(0, who), 0.74f, kPale);
            text(76, 180, who == 0 ? "Commander" : sub_general(0, who) ? "Sub general" : "Officer", 0.62f, kDim);
        } else text(22, 164, "Choose an officer", 0.7f, kDim);
        text(22, 226, "Army", 0.66f, kDim);
        text(22, 242, squads(side_men(0)), 0.74f, kOurs);
        box(0, 410, 640, 436, {10, 6, 34});
        text(30, 413, g_deploy.held >= 0 ? (fine ? "Cross: Place here     Triangle: Put back" : "Not there: too near the enemy, or no open ground") : "Cross: Pick up     L1 R1: Next officer     Triangle: Done", 0.74f, fine ? kPale : kTheirs);
    }
}
void show() {
    set_screen(g_picture.data(), kFine);
    g_deploy.shown = true;
    g_deploy.dirty = false;
}

// The way of the buttons on the screen, for a cursor on the map (which may have been turned).
bool steer(std::uint64_t held, float speed) {
    if (!(held & (kUp | kDown | kLeft | kRight))) return false;
    Deploy &d = g_deploy;
    const float sx = held & kRight ? 1.0f : held & kLeft ? -1.0f : 0.0f, sy = held & kDown ? 1.0f : held & kUp ? -1.0f : 0.0f;
    const Spot o = on_map(d.x, d.z), a = on_map(d.x + 1000, d.z), b = on_map(d.x, d.z + 1000);
    const float ax = a.x - o.x, ay = a.y - o.y, bx = b.x - o.x, by = b.y - o.y, det = ax * by - ay * bx;
    if (std::abs(det) < 1e-3f) return false;
    const float u = (sx * by - sy * bx) / det, v = (sy * ax - sx * ay) / det, step = speed / std::max(std::hypot(u, v), 1e-3f);
    d.x = std::clamp(d.x + u * step, 500.0f, 79500.0f), d.z = std::clamp(d.z + v * step, 500.0f, 79500.0f);
    return true;
}
void cursor(Spot s, Colour c) {
    ring(s.x, s.y, 8, 1.8f, c);
    for (const auto &[dx, dy] : {std::pair{1.0f, 0.0f}, {-1.0f, 0.0f}, {0.0f, 1.0f}, {0.0f, -1.0f}}) line(s.x + dx * 6, s.y + dy * 6, s.x + dx * 13, s.y + dy * 13, 1.6f, c);
}

// --- orders ---

struct Orders {
    enum Step { none, menu, enemy, ally, place } step = none;
    int who = 0, choice = 0;
    struct Was { int unit, how, whom, wait; bool going = false; };
    std::vector<Was> given;  // what those with orders did before
} g_orders;
constexpr const char *kChoices[] = {"Attack an officer", "Defend an officer", "Move to location", "Automatic"};

bool can_order(int i) { return officer(0, i) && !gone(0, i) && i != player_unit(); }

void write_order(int who, int how, int whom, int square) {
    const std::uint32_t u = unit(0, who), s = squad(0, who);
    if (std::none_of(g_orders.given.begin(), g_orders.given.end(), [&](const Orders::Was &w) { return w.unit == who; })) g_orders.given.push_back({who, ld8(u + 0x14), ld8(u + 0x16), ld16(u + 0x1A)});
    st8(u + 0x14, static_cast<std::uint8_t>(how));
    st8(u + 0x16, static_cast<std::uint8_t>(whom));
    st16(u + 0x1A, 0);                   // at once: many wait for some minutes of the battle
    if (square >= 0) st8(u + 5, static_cast<std::uint8_t>(square));
    st8(s + 0x37, square >= 0 ? 0 : 1);  // 0: on the way to a square
    st8(s + 0x3B, 0);
    st8(s + 0x3C, 0xFF);                 // not after anybody he has just seen
    st8(s + 0x36, 0);                    // nor on the way home, nor in a fight any more
    for (Orders::Was &w : g_orders.given)
        if (w.unit == who) w.going = square >= 0;
}
void free_from_orders(int who) {
    const auto at = std::find_if(g_orders.given.begin(), g_orders.given.end(), [&](const Orders::Was &w) { return w.unit == who; });
    if (at == g_orders.given.end()) return;
    const Orders::Was was = *at;
    write_order(who, was.how, was.whom, -1);
    st16(unit(0, who) + 0x1A, static_cast<std::uint16_t>(was.wait));
    std::erase_if(g_orders.given, [&](const Orders::Was &w) { return w.unit == who; });
}
bool has_orders(int who) { return std::any_of(g_orders.given.begin(), g_orders.given.end(), [&](const Orders::Was &w) { return w.unit == who; }); }

// Him, or a squad that follows him. The squares of the field hold so many squads, and everybody waits
// for a place in the next one; who has orders is let through, as the game lets those through who go home.
bool under_orders(std::uint32_t squad_at) {
    if (g_orders.given.empty() || squad_at < kSquads || squad_at >= kSquads + kPerSide * kSquad) return false;
    const int i = static_cast<int>((squad_at - kSquads) / kSquad);
    return has_orders(i) || (ld8(unit(0, i) + 0x14) == 3 && has_orders(ld8(unit(0, i) + 0x16)));
}

// What an enemy is up to, for the scouts.
std::string plan_of(int who) {
    const std::uint32_t u = unit(1, who);
    const int whom = ld8(u + 0x16);
    switch (ld8(u + 0x14)) {
    case 1: return empty(0, whom) ? "Target: your army" : officer(0, whom) || whom == player_unit() ? "Target: " + officer_name(0, whom) : "Target: your army";
    case 3: return empty(1, whom) ? "Follows own squad" : "Follows " + officer_name(1, whom);
    default: return "Holds position";
    }
}
bool scouted() { return std::find(g_battle.used[0].begin(), g_battle.used[0].end(), Tactic::scouts) != g_battle.used[0].end(); }

std::string order_of(int who) {
    const std::uint32_t u = unit(0, who);
    const int whom = ld8(u + 0x16);
    if (!has_orders(who)) return "Automatic";
    switch (ld8(u + 0x14)) {
    case 1: if (std::any_of(g_orders.given.begin(), g_orders.given.end(), [&](const Orders::Was &w) { return w.unit == who && w.going; })) return "Move to location";
        return "Attack " + officer_name(1, whom);
    case 3: return "Defend " + officer_name(0, whom);
    case 2: return "Hold position";
    default: return "Automatic";
    }
}

int nearest_officer(int side, float x, float z, int but) {
    int best = -1;
    float least = 1e9f;
    for (int i = 0; i < static_cast<int>(kPerSide); ++i)
        if (officer(side, i) && !gone(side, i) && !(side == 0 && i == but))
            if (const float d = std::hypot(now_x(side, i) - x, now_z(side, i) - z); d < least) least = d, best = i;
    return best;
}

void draw_orders(int side, int looked_at) {
    g_picture.assign(static_cast<std::size_t>(kWide * kTall), 0);
    const Orders &o = g_orders;
    const bool picking = o.step > Orders::menu;
    draw_everyone([&](Spot s) { return picking ? s.y < 406 : s.x > 156 && s.x < 486 && s.y > 60 && s.y < 292; });
    if (o.step == Orders::none) {
        const Battle::Leader *l = side < 2 ? leader_with(side, looked_at) : nullptr;
        const std::string men = l ? squads(l->men) : "";
        if (side == 0 && can_order(looked_at)) {
            window(222, 22, 486, 58);
            text(230, 23, "Orders: " + order_of(looked_at), 0.66f, kPale);
            text(230, 40, "Cross: Give orders", 0.66f, kGold);
            text(480 - text_width(men, 0.66f), 40, men, 0.66f, kPale);
        } else if (l) {
            const bool more = side == 1 && scouted();
            window(222, 22, 486, more ? 58.0f : 42.0f);
            text(230, 24, officer_name(side, looked_at) + ": " + men, 0.66f, kPale);
            if (more) text(230, 40, plan_of(looked_at), 0.66f, kTheirs);
        }
        return;
    }
    if (!picking) {
        window(170, 92, 470, 268);
        const int id = ld16(unit(0, o.who) + 0xA);
        put(face_in(face_of(id), g_campaign.you), 0, 0, 64, 80, 180, 100, 40, 50);
        text(228, 100, officer_name(0, o.who), 0.95f, kGold);
        text(228, 124, "Now: " + order_of(o.who), 0.66f, kDim);
        for (int i = 0; i < 4; ++i) {
            const float y = 158 + static_cast<float>(i) * 25;
            if (i == o.choice) box(178, y, 462, y + 23, {150, 14, 30});
            text(190, y + 1, kChoices[i], 0.85f, i == o.choice ? kGold : kPale);
        }
        box(0, 410, 640, 436, {10, 6, 34});
        text(30, 413, "Cross: Choose     L1 R1: Next officer     Triangle: Back", 0.74f, kPale);
        return;
    }
    const Spot from = on_map(now_x(0, o.who), now_z(0, o.who));
    ring(from.x, from.y, 7, 1.6f, kOurs);
    const int whom = o.step == Orders::place ? -1 : nearest_officer(o.step == Orders::enemy ? 1 : 0, g_deploy.x, g_deploy.z, o.who), whose = o.step == Orders::enemy ? 1 : 0;
    const Spot to = whom < 0 ? on_map(g_deploy.x, g_deploy.z) : on_map(now_x(whose, whom), now_z(whose, whom));
    const bool fine = whom >= 0 || (o.step == Orders::place && open_tile(tile(g_deploy.x), tile(g_deploy.z)));
    line(from.x, from.y, to.x, to.y, 1.8f, fine ? kGold : kTheirs, 0.85f);
    cursor(to, fine ? kGold : kTheirs);
    const std::string what = o.step == Orders::enemy ? "Attack " : o.step == Orders::ally ? "Defend " : fine ? "Move here" : "No open ground";
    window(222, 20, 540, 48);
    text_centred(381, 23, officer_name(0, o.who) + ": " + what + (whom >= 0 ? officer_name(whose, whom) : ""), 0.85f, kPale);
    box(0, 410, 640, 436, {10, 6, 34});
    text(30, 413, "Cross: Give the order     Triangle: Back", 0.74f, kPale);
}

void unit_info(const Cpu &c) {
    Deploy &d = g_deploy;
    Orders &o = g_orders;
    if (frame_count() > d.seen + 2) o.step = Orders::none, d.dirty = true;
    d.seen = frame_count();
    const std::uint64_t pressed = ld64(kPressed), again = ld64(kAgain), held = ld64(kHeld);
    const int side = static_cast<int>(c.r[16].w[0]), row = side < 2 ? static_cast<int>(ld32(kInfoRow + 4 * static_cast<std::uint32_t>(side))) : 0;
    const int looked_at = side < 2 && row >= 0 && row < 10 ? static_cast<int>(ld32(kInfoUnits + static_cast<std::uint32_t>(side * 40 + row * 4)) % kPerSide) : 0;
    const auto look = [&](int who) { call_game(c, kLookAt, {0x10, 0, static_cast<std::uint32_t>(who)}); };
    static int last = -1;
    if (std::exchange(last, side * 1000 + looked_at) != side * 1000 + looked_at) d.dirty = true;
    if (o.step == Orders::none) {
        if ((pressed & kCross) && side == 0 && can_order(looked_at)) {
            o.step = Orders::menu, o.who = looked_at, o.choice = 0;
            sound(c, 3);
            d.dirty = true;
        }
    } else if (o.step == Orders::menu) {
        if (pressed & kTriangle) {
            o.step = Orders::none;
            look(looked_at);
            sound(c, 4), d.dirty = true;
        } else if (again & (kUp | kDown)) {
            o.choice = (o.choice + (again & kDown ? 1 : 3)) % 4;
            sound(c, 1), d.dirty = true;
        } else if (pressed & (kL1 | kR1)) {
            const int way = pressed & kR1 ? 1 : static_cast<int>(kPerSide) - 1;
            int next = o.who;
            do next = (next + way) % static_cast<int>(kPerSide);
            while (next != o.who && !can_order(next));
            o.who = next;
            look(next);
            sound(c, 1), d.dirty = true;
        } else if (pressed & kCross) {
            if (o.choice == 3) free_from_orders(o.who);
            else {
                o.step = o.choice == 0 ? Orders::enemy : o.choice == 1 ? Orders::ally : Orders::place;
                d.x = now_x(0, o.who), d.z = now_z(0, o.who);
                call_game(c, kLookAtAll, {0x10});
            }
            sound(c, 3), d.dirty = true;
        }
    } else {
        const int whose = o.step == Orders::enemy ? 1 : 0;
        if (pressed & kTriangle) {
            o.step = Orders::menu;
            look(o.who);
            sound(c, 4), d.dirty = true;
        } else if (pressed & kCross) {
            const int whom = o.step == Orders::place ? -1 : nearest_officer(whose, d.x, d.z, o.who);
            const bool open = open_tile(tile(d.x), tile(d.z));
            if (o.step == Orders::place && open) write_order(o.who, 1, 0, tile(d.x) / 5 << 4 | tile(d.z) / 5);
            else if (whom >= 0) write_order(o.who, whose ? 1 : 3, whom, -1);
            else {
                sound(c, 4);
                goto done;
            }
            std::fprintf(stderr, "[emp] orders: %s: %s\n", officer_name(0, o.who).c_str(), order_of(o.who).c_str());
            o.step = Orders::menu;
            look(o.who);
            sound(c, 2), d.dirty = true;
        } else if (steer(held, 520)) d.dirty = true;
    }
done:
    if (o.step != Orders::none || (pressed & kCross)) st64(kPressed, 0), st64(kHeld, 0), st64(kAgain, 0);
    // The bar beside TROOPS is full at 256: his men, of the thousand he could have.
    if (const Battle::Leader *l = side < 2 ? leader_with(side, looked_at) : nullptr) st32(kTroops, static_cast<std::uint32_t>(std::min(256, l->men * 256 / max_men(l->person))));
    if (map_moved()) d.dirty = true;
    if (d.dirty && (frame_count() & 1 || !d.shown)) draw_orders(side, looked_at), show();
}

// The page of the pause menu: how the battle stands, and what can still be done about it.
void draw_page() {
    g_picture.assign(static_cast<std::size_t>(kWide * kTall), 0);
    const std::vector<Tactic> mine = for_pause();
    std::vector<Tactic> done = g_battle.used[0];
    const float tall = 118 + 42 * static_cast<float>(mine.size() + done.size()), top = std::max(70.0f, (440 - tall) / 2);
    window(120, top, 520, top + tall);
    for (int side = 0; side < 2; ++side) {
        const Realm &one = kRealms[static_cast<std::size_t>(side ? foe() : g_campaign.you)];
        const Colour k = side ? kTheirs : kOurs;
        const float x = side ? 334.0f : 132.0f;
        put(force_names(), 0, static_cast<float>(one.forces) * 32, 184, 32, x - 4, top + 2, 130, 22.6f, 1, &k);
        text(x, top + 24, squads(side_men(side)), 0.78f, kPale);
        text(x, top + 44, squads(side_reserve(side) * kSquadMen) + " in reserve", 0.66f, kDim);
        std::string theirs;
        if (side)
            for (const Tactic t : g_battle.used[1]) theirs += (theirs.empty() ? "" : ", ") + std::string(kTacticInfo[static_cast<std::size_t>(t)].name);
        if (!theirs.empty()) text(x, top + 76, theirs, 0.58f, kTheirs);
    }
    float y = top + 94;
    const auto row = [&](Tactic one, bool here, bool used) {
        const TacticInfo &info = kTacticInfo[static_cast<std::size_t>(one)];
        if (here) box(126, y, 514, y + 40, {120, 16, 30});
        text(136, y + 1, info.name, 0.84f, here ? kGold : used ? kDim : kPale);
        text(136, y + 21, info.effect, 0.62f, used ? kDim : kPale);
        if (used) text(504 - text_width("used", 0.7f), y + 3, "used", 0.7f, kDim);
        y += 42;
    };
    for (std::size_t i = 0; i < mine.size(); ++i) row(mine[i], static_cast<int>(i) == g_page.row, false);
    for (const Tactic one : done) row(one, false, true);
    text(136, y + 2, !mine.empty() ? "Cross: Use now" : done.empty() ? "No tactics selected for this battle" : "All tactics used", 0.68f, mine.empty() ? kDim : kGold);
}

// What the menu does next: 0 stays here, 9 back to the list.
int page(const Cpu &c) {
    if (ld32(kGp - 0x70BCu)) return 1;
    if (ld32(kGp - 0x70C0u)) return 2;
    if (frame_count() > g_page.seen + 2) g_page.row = 0, g_page.dirty = true;
    g_page.seen = g_deploy.seen = frame_count();
    const std::uint64_t pressed = ld64(kPressed), again = ld64(kAgain);
    const std::vector<Tactic> mine = for_pause();
    const int n = static_cast<int>(mine.size());
    if (pressed & kTriangle) {
        sound(c, 4);
        if (g_deploy.shown) set_screen(nullptr), g_deploy.shown = false;
        return 9;
    }
    if ((again & (kUp | kDown)) && n > 1) g_page.row = (g_page.row + 1) % n, sound(c, 1), g_page.dirty = true;
    else if ((pressed & kCross) && n) {
        use_tactic(0, mine[static_cast<std::size_t>(g_page.row % n)]);
        g_page.row = 0;
        sound(c, 2), g_page.dirty = true;
    }
    if (g_page.dirty || !g_deploy.shown) draw_page(), show(), g_page.dirty = false;
    return 0;
}

void briefing(Cpu &c) {
    Deploy &d = g_deploy;
    d.seen = frame_count();
    const std::uint64_t pressed = ld64(kPressed), held = ld64(kHeld);
    if (!d.on) {
        if ((pressed & kSelect) && d.before) {
            if (d.ours.empty()) mark_ours();
            d.on = d.dirty = true;
            d.held = -1;
            for (int i = 0; i < static_cast<int>(kPerSide); ++i)
                if (officer(0, i) && i == 0) d.x = unit_x(0, i), d.z = unit_z(0, i);
            sound(c, 3);
        } else {
            if (map_moved()) d.dirty = true;
            if (d.dirty || !d.shown) draw_deploy(), show();
            return;
        }
    } else if (pressed & kTriangle) {
        if (d.held >= 0) d.held = -1;
        else d.on = false;
        d.dirty = true;
        sound(c, 4);
    } else if (pressed & kCross) {
        if (d.held < 0) {
            d.held = officer_near(d.x, d.z);
            sound(c, d.held < 0 ? 4 : 3);
        } else if (near_ours(d.x, d.z) && move_officer(c, d.held, d.x, d.z)) {
            d.held = -1;
            sound(c, 2);
        } else sound(c, 4);
        d.dirty = true;
    } else if ((pressed & (kL1 | kR1)) && d.held < 0) {
        std::vector<int> list;
        for (int i = 0; i < static_cast<int>(kPerSide); ++i)
            if (officer(0, i) && !gone(0, i)) list.push_back(i);
        if (!list.empty()) {
            const auto at = std::find(list.begin(), list.end(), officer_near(d.x, d.z));
            const std::size_t n = list.size(), i = at == list.end() ? 0 : (static_cast<std::size_t>(at - list.begin()) + (pressed & kR1 ? 1 : n - 1)) % n;
            d.x = unit_x(0, list[i]), d.z = unit_z(0, list[i]), d.dirty = true;
            sound(c, 1);
        }
    } else if (held & (kUp | kDown | kLeft | kRight)) {
        if (steer(held, 420)) d.dirty = true;
    }
    st64(kPressed, 0);
    st64(kHeld, 0);
    st64(kAgain, 0);
    if (d.dirty && (frame_count() & 1 || !d.shown)) draw_deploy(), show();
}

}  // namespace

unsigned battle_squad() { return g_battle.phase == Battle::none ? 0u : static_cast<unsigned>(g_campaign.squad); }

int who_of(int p) {
    const int kingdom = p / kPerKingdom, i = p % kPerKingdom;
    return i < 10 ? kFamous[kingdom][i] : std::max(0, who_is(kLesser[kingdom][i - 10]));
}
int face_of(int who) { return who < 41 ? who : std::min(56, static_cast<int>(ld8(kPeople + static_cast<std::uint32_t>(who) * 15 + 2))); }
std::string person_name(int who) {
    const std::uint32_t at = ld32(kNames + 4u * static_cast<std::uint32_t>(name_of(who)));
    std::string s;
    for (std::uint32_t k = 0; k < 24 && at > 0x00200000u && at < 0x00600000u; ++k) {
        const char ch = static_cast<char>(ld8(at + k));
        if (!ch) break;
        s += ch;
    }
    return s;
}

// Runs one of the game's routines on a copy of the CPU: only what it does to memory stays.
void call_game(const Cpu &c, std::uint32_t routine, std::initializer_list<std::uint32_t> args) {
    static Cpu w;
    w = c;
    w.budget = 0x40000000;
    std::size_t r = 4;
    for (const std::uint32_t a : args) set32(w.r[r++], a);
    set32(w.r[29], (c.r[29].w[0] - 0x200u) & ~15u);
    set32(w.r[31], kSentinel);
    w.pc = routine;
    while (w.pc != kSentinel && !(w.pc & kUnwind)) dispatch(w, 0, 0);
    if (w.pc & kUnwind) std::fprintf(stderr, "[emp] the routine at %08X did not come back\n", routine);
}
void sound(const Cpu &c, std::uint32_t id) { call_game(c, 0x0016D080u, {id, 0x7Fu}); }

void begin_battle(const March &march, const Field &field) {
    g_battle = {};
    g_battle.phase = Battle::leaving;
    g_battle.march = march, g_battle.field = field;
    arrange(g_battle.march);
    g_battle.attacking = g_campaign.owner[static_cast<std::size_t>(march.from)] == g_campaign.you;
    g_deploy = {};
    g_orders = {};
    g_said = {}, g_page = {};
    load_art();
}
void end_battle() {
    give_back();
    take_rank_back();
    take_hardness_back();
    take_weapons_back();
    if (g_limit_at) st32(g_limit_at, g_limit_was), g_limit_at = 0;
}

// Once every vertical blank: how the battle stands, while there is one.
void watch_battle() {
    if (g_deploy.shown && frame_count() > g_deploy.seen + 2) set_screen(nullptr), g_deploy.shown = false, g_deploy.on = false;
    // What has just been done, over the fight, for five seconds.
    if (!g_said.what.empty() && !g_deploy.shown && g_battle.fought) {
        if (frame_count() >= g_said.until || g_battle.verdict) {
            if (g_said.shown) set_screen(nullptr);
            g_said = {};
        } else if (!g_said.shown) {
            g_picture.assign(static_cast<std::size_t>(kWide * kTall), 0);
            const float w = text_width(g_said.what, 0.8f) / 2 + 14;
            window(320 - w, 112, 320 + w, 138);
            text_centred(320, 115, g_said.what, 0.8f, g_said.colour);
            set_screen(g_picture.data(), kFine);
            g_said.shown = true;
        }
    } else if (g_deploy.shown) g_said.shown = false;  // (again when the menu is gone)
    // One who has come to his place holds it (a squad told to hold does not march, so that comes last).
    if (g_battle.phase == Battle::fighting && g_battle.fought)
        for (Orders::Was &w : g_orders.given)
            if (w.going && ld8(squad(0, w.unit) + 0x37)) w.going = false, st8(unit(0, w.unit) + 0x14, 2);
    // An officer whose target has fallen does what he did before.
    if (g_battle.phase == Battle::fighting && g_battle.fought && frame_count() % 60 == 0)
        for (std::size_t i = g_orders.given.size(); i-- > 0;) {
            const int who = g_orders.given[i].unit, how = ld8(unit(0, who) + 0x14), whom = ld8(unit(0, who) + 0x16);
            if ((how == 1 && !g_orders.given[i].going && gone(1, whom)) || (how == 3 && gone(0, whom))) free_from_orders(who);
        }
    if (g_battle.phase != Battle::fighting) return;
    static std::uint32_t last = 0;
    const std::uint32_t clock = ld32(kClock);
    if ((clock == last || clock < 60) && !(g_battle.fought && ld8(kVerdict) & 0x1F)) {
        last = clock;
        return;
    }
    last = clock;
    if (!g_battle.fought) std::fprintf(stderr, "[emp] the battle has begun: difficulty %u%s, %d and %d men, gates %d and %d\n", ld32(0x00334AFCu), ld32(0x00334AF8u) ? " (novice)" : "", side_men(0), side_men(1), gates(0), gates(1));
    if (!g_battle.fought) {
        // The ways the story would open (1: closed to those on foot, 2: to the others; 0x1B9170 finds the routes again).
        const Cpu &c = g_cpu;
        bool opened = false;
        for (std::uint32_t at = kStoryActions; at < kStoryActions + 128 * 16; at += 16)
            if (ld32(at) != 0x30 && ld16(at + 4) == 23 && ld16(at + 6) == 1 && ld16(at + 8) < 33 && ld16(at + 10) < 33) {
                const std::uint32_t now = ld8(kWays + 33u * ld16(at + 8) + ld16(at + 10));
                call_game(c, 0x001124D0u, {ld16(at + 8), ld16(at + 10), now & 2}), opened = true;
            }
        if (opened) call_game(c, 0x001B9170u, {0});
    }
    if (!g_battle.fought) {
        for (int side = 0; side < 2; ++side) g_battle.began[side] = side_men(side);
        g_had = {}, g_no_room = {};
        count_deeds();
        for (const int side : {1, 0})
            for (const Tactic t : std::vector<Tactic>(g_battle.tactics[side]))
                if (at_start(t)) use_tactic(side, t);
    }
    g_battle.fought = true;
    if (!g_battle.verdict) tactics_go_on();
    if (!g_battle.verdict && frame_count() % 60 == 0) keep_moving();
    // PS2_EMP_USE=<second>: ours are used then, one a second (tests).
    static const char *use = std::getenv("PS2_EMP_USE");
    if (use && seconds() >= static_cast<std::uint32_t>(std::atoi(use)) && !for_pause().empty() && frame_count() % 60 == 0) use_tactic(0, for_pause().front());
    // PS2_EMP_FALL=<second>: the enemy's commander falls then, and every second officer of his before him (tests).
    static const char *fall = std::getenv("PS2_EMP_FALL");
    static bool fell = false;
    if (fall && !fell && seconds() >= static_cast<std::uint32_t>(std::atoi(fall))) {
        fell = true;
        for (std::size_t i = g_battle.army[1].size(); i-- > 0;)
            if (i % 2 == 0) {
                const std::uint32_t s = squad(1, g_battle.army[1][i].unit);
                st8(s + 0x2A, 0), call_game(g_cpu, 0x001BFD50u, {s});
            }
    }
    // PS2_EMP_GATES=open | shut | empty: the enemy's captains fall at the start, or he has nobody in reserve; and how many came back (tests).
    static const char *gate_test = std::getenv("PS2_EMP_GATES");
    if (gate_test) {
        static bool done = false;
        static std::uint64_t next = 0;
        if (!done && *gate_test == 's')
            for (int i = 0; i < static_cast<int>(kPerSide); ++i)
                if (gate_captain(1, i)) call_game(g_cpu, 0x001123F0u, {squad(1, i)});
        if (!done && *gate_test == 'e')
            for (Battle::Leader &l : g_battle.army[1]) l.reserve = 0;
        done = true;
        if (frame_count() >= next) next = frame_count() + 1800, std::fprintf(stderr, "[emp] came back: %d and %d; beaten %d and %d; to come %d and %d; men %d and %d\n", g_battle.returned[0], g_battle.returned[1], g_battle.beaten[0], g_battle.beaten[1], side_reserve(0), side_reserve(1), side_men(0), side_men(1));
    }
    // PS2_EMP_ORDER=<officer>,<1 attack | 3 defend | 2 go to>,<unit or square>: an order at the start, and how far he is from it (tests; order 0: just look).
    static const char *test = std::getenv("PS2_EMP_ORDER");
    if (test) {
        static int who = 0, how = 0, whom = 0;
        static bool given = false;
        if (!given) {
            given = true;
            std::sscanf(test, "%d,%d,%d", &who, &how, &whom);
            if (how > 0) write_order(who, how == 2 ? 1 : how, how == 2 ? 0 : whom, how == 2 ? whom : -1);
        }
        static std::uint64_t next = 0;
        if (frame_count() >= next) {
            next = frame_count() + 900;
            const int kind_of = std::abs(how);
            const float x = kind_of == 2 ? static_cast<float>((whom >> 4) * 5000 + 2500) : now_x(kind_of == 1, whom), z = kind_of == 2 ? static_cast<float>((whom & 15) * 5000 + 2500) : now_z(kind_of == 1, whom);
            std::fprintf(stderr, "[emp] %s (at %.0f %.0f, way %d, state %d, seen %d/%d, does %d %d) is %.0f away%s\n", officer_name(0, who).c_str(), static_cast<double>(now_x(0, who)), static_cast<double>(now_z(0, who)), ld8(squad(0, who) + 0x37), ld8(squad(0, who) + 0x36), ld8(squad(0, who) + 0x3B), ld8(squad(0, who) + 0x3C), ld8(unit(0, who) + 0x14), ld8(unit(0, who) + 0x16), static_cast<double>(std::hypot(now_x(0, who) - x, now_z(0, who) - z)), gone(0, who) ? " (beaten)" : gone(kind_of == 1, whom) && kind_of != 2 ? " (the other is beaten)" : "");
        }
    }
    if (!g_battle.verdict) count_deeds(), watch_room();
    if (!g_battle.verdict && (ld8(kVerdict) & 0x1F || frame_count() % 30 == 0)) count_men();
    if (const int verdict = ld8(kVerdict) & 0x1F; verdict && !g_battle.verdict) {
        count_deeds();
        g_battle.verdict = verdict;
        collect_found((verdict & 4) || (verdict == 0x10 && !g_battle.attacking));
        std::fprintf(stderr, "[emp] the verdict is %02X (4: won); %d and %d men left\n", verdict, side_men(0), side_men(1));
    }
}

static int squads_in(int side, std::uint32_t column, std::uint32_t row) {
    int n = 0;
    for (int i = 0; i < static_cast<int>(kPerSide); ++i) {
        const std::uint32_t at = squad(side, i);
        n += ld8(at + 0x22) == column && ld8(at + 0x23) == row && !ld8(at + 0x3D) && ld8(unit(side, i) + 0x10);
    }
    return n;
}
// Whose a squad is.
static Battle::Leader *his(std::uint32_t squad_at) {
    const int side = static_cast<int>(ld8(squad_at + 0x34) & 1), i = static_cast<int>((squad_at - squad(side, 0)) / kSquad);
    return i >= 0 && i < static_cast<int>(kPerSide) ? leader_with(side, leader_of(side, i)) : nullptr;
}

bool battle_break(Cpu &c, std::uint32_t pc) {
    const bool ours = g_battle.phase != Battle::none;
    switch (pc) {
    case kMenuAnswer:
        c.r[2].d[0] = c.r[16].d[0];
        if (g_battle.phase == Battle::leaving) {
            set32(c.r[2], g_battle.field.stage == 24 ? kFreeXtreme : kFreeOriginal);
            g_battle.phase = Battle::choosing;
        }
        return true;
    case kStageCue:
        if (g_battle.phase == Battle::choosing) {
            // a1 and a2 are where the answers go: the stage, and which side of it the player has.
            st32(c.r[5].w[0], g_battle.field.stage == 24 ? 0u : static_cast<std::uint32_t>(g_battle.field.stage));
            st32(c.r[6].w[0], static_cast<std::uint32_t>(g_battle.field.stage == 24 ? 0 : g_battle.attacking ? g_battle.field.attacker : 1 - g_battle.field.attacker));  // (Ru Nan's other side is another war)
            set32(c.r[2], 1);
            set32(c.r[3], 1);
            set_screen(nullptr);
        }
        return true;
    case kOfficerCue:
        if (g_battle.phase == Battle::choosing) {  // a2: where the answer goes
            std::vector<int> here = fighters(g_battle.march, true);
            here.insert(here.end(), g_battle.march.who.begin(), g_battle.march.who.end());
            g_battle.plays_as = playable(g_battle.player, here);
            hand_out_weapons(g_battle.plays_as);
            put_rank_on(g_battle.plays_as, g_battle.player);
            put_hardness_on();
            st32(c.r[6].w[0], static_cast<std::uint32_t>(g_battle.plays_as));
            set32(c.r[2], 1);
            set32(c.r[3], 1);
        }
        return true;
    case kArmyCue:
        if (g_battle.phase == Battle::choosing) {
            for (int side = 0; side < 2; ++side) {
                const bool attacks = (side == 0) == g_battle.attacking;
                set_army(side, g_battle.march, !attacks);
            }
            mend_aims();
            set_limit();
            g_battle.phase = Battle::fighting;
        }
        return true;
    case kBriefingCue:
        set32(c.r[2], ld32(kGp - 0x70C0u));
        if (g_battle.phase == Battle::fighting) {
            g_deploy.before = !g_battle.fought && c.r[20].w[0] != 1;  // (s4 = 1: the pause menu)
            if (g_deploy.before) st32(kOpening, 0), settle_field(c);
            briefing(c);
        }
        return true;
    case kUnitInfoCue:
        set32(c.r[2], ld32(kGp - 0x70C0u));
        if (g_battle.phase == Battle::fighting) unit_info(c);
        return true;
    case kFiguresCue:
        set64(c.r[17], 0);
        if (g_battle.phase == Battle::fighting) small_figures(c);
        return true;
    case kPassCue:
        // a0: the squad, a1: the square it wants (column, row). The stage's own numbers were made for its own armies:
        // here a square is full with ten squads of a side, and never for those under orders.
        set32(c.r[8], ld8(c.r[4].w[0] + 0x36));
        if (ours && (under_orders(c.r[4].w[0]) || squads_in(static_cast<int>(ld8(c.r[4].w[0] + 0x34) & 1), ld32(c.r[5].w[0]), ld32(c.r[5].w[0] + 4)) < 10)) set32(c.r[8], 3);
        return true;
    case kListCue:
        st32(kGp - 0x70B0u, c.r[4].w[0]);
        // PERSONAL, CONDITIONS, UNIT INFO, HISTORY, QUIT, RESUME: a seventh, after UNIT INFO. (What moves a row is
        // 16 bytes for each of six; the next 16 belong to EQUIPMENT, which only the briefing has, and are made anew for it.)
        if (g_battle.phase == Battle::fighting && g_battle.fought && ld32(kRowCount) == 6 && ld32(kList) == 6 && ld32(kList + 8) == 2) {
            for (std::uint32_t i = 6; i > 3; --i) st32(kList + 4 * i, ld32(kList + 4 * i - 4));
            st32(kList + 4 * 3, kTacticsRow);
            st32(kRowCount, 7);
            for (std::uint32_t i = 0; i < 16; i += 4) st32(kSeventhRow + i, 0);
            g_page.word = 0;
        }
        return true;
    case kRowsCue: {
        const bool seven = ours && tactics_in_list();
        // Its word, as soon as the sheet of words is there; again for some frames, should the sheet be sent anew.
        if (seven && c.r[7].w[0] == 1 && g_page.word < 5 && write_tactics_word()) ++g_page.word;
        set32(c.r[9], c.r[7].w[0] < (seven ? 7u : 6u));
        return true;
    }
    case kPageCue:
        if (ours && tactics_in_list()) set32(c.r[3], 1), g_page.dirty = true;
        return true;
    case kInPageCue:
        set32(c.r[2], static_cast<std::uint32_t>(page(c)));
        return true;
    case kAfterCue:
        set32(c.r[2], ld32(kGp - 0x7A70u) | (ours ? 0x100u : 0u));
        return true;
    case kDropCue: {
        c.r[29].d[0] -= 0x70;
        // Swords and shields, and what makes life and musou longer: something to eat or arrows instead.
        static const char *force = std::getenv("PS2_EMP_DROPS");  // (tests) 1: say what drops; 2 and more: only that
        if (force && std::atoi(force) > 1) set32(c.r[4], static_cast<std::uint32_t>(std::atoi(force)));
        const std::uint32_t what = c.r[4].w[0];
        if (ours && what >= 8 && what <= 11) set32(c.r[4], what < 10 ? 0u : what - 9);
        else if (ours && what >= 12 && what <= 15) set32(c.r[4], what - 8);
        else if (ours && what == 16) set32(c.r[4], 3);
        else if (ours && what == 23) set32(c.r[4], 17);
        if (force) std::fprintf(stderr, "[emp] drop %u -> %u\n", what, c.r[4].w[0]);
        return true;
    }
    case kMarchCue:
        c.r[3].d[0] = std::bit_cast<std::uint32_t>(96.0f * (ours ? g_battle.speed[ld8(c.r[20].w[0] + 0x34) & 1] : 1.0f));
        return true;
    case kForceCue:
        set32(c.r[2], g_battle.phase == Battle::fighting ? static_cast<std::uint32_t>(kRealms[static_cast<std::size_t>(c.r[4].w[0] & 1 ? foe() : g_campaign.you)].forces) : ld8(c.r[2].w[0]));
        return true;
    case kStoryCue:
        if (g_battle.phase == Battle::fighting) set32(c.r[3], 1);
        return true;
    case kVerdictCue:
        set32(c.r[4], g_battle.phase == Battle::fighting ? 9u : ld16(kMode));
        return true;
    case kReturnCue: {
        const std::uint32_t at = c.r[4].w[0];
        std::uint32_t may = ld8(at + 0x3D);
        if (ours) {
            const Battle::Leader *l = his(at);
            if (!l || l->fell || l->reserve <= 0) may = 0;
        }
        set32(c.r[3], may);
        return true;
    }
    case kReturnedCue: {
        const std::uint32_t at = c.r[17].w[0];
        if (ours && g_battle.fought && !g_battle.verdict) count_deeds();  // (beaten and back within one frame)
        st8(at + 0x3D, 0);
        if (ours) count_deeds();
        if (ours) {
            if (Battle::Leader *l = his(at)) --l->reserve;
            ++g_battle.returned[ld8(at + 0x34) & 1];
        }
        return true;
    }
    default: return false;
    }
}

}  // namespace ps2::empires
