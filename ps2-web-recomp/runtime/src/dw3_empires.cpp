// DW3 XL: Empires Mode (EMPIRES_MODE.md). dw3_empires_menu.cpp puts it on the main menu's ring.
//
// The menu's loop stops at kInputBreak before it looks at the buttons (patch_elf.py EMPIRES_CODE).
// When the EMPIRES ball is chosen the mode's screen opens over the menu, and the menu sees no buttons
// until it closes. The screen is a picture of ours laid over the game's (system.cpp set_screen).
//
// PS2_EMP_BATTLE=<territory>[,<field>[,d]]: straight into a battle (test_battle).
// PS2_EMP_SEED=<number>: the same luck every time. PS2_EMP_SHOTS=<folder>: every screen drawn, at full detail.
// PS2_EMP_DUMP=<folder>, PS2_EMP_DUMP_AT=<frame,frame,...>: the console's memory at those frames.
#include "ps2/buttons.hpp"
#include "ps2/empires.hpp"
#include "dw3_empires.hpp"
#include "ps2/generated.hpp"
#include "ps2/memory.hpp"
#include "ps2/settings.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

namespace ps2::empires {

namespace {

constexpr std::uint32_t kInputBreak = 0x001D869Cu;     // was ld v0,-0x7838(gp)
constexpr std::uint32_t kPicturesBreak = 0x001D7CE0u;  // was move s2,v0: the menu's pictures have been read
constexpr std::uint32_t kGp = 0x002D8170u, kPressed = kGp - 0x7838u, kHeld = kGp - 0x7830u, kAgain = kGp - 0x7840u, kIdle = kGp - 0x730Cu;
constexpr std::uint32_t kKinds = 0x004B0660u, kOriginalLoaded = kGp - 0x7B44u;
constexpr std::uint32_t kEmpires = 8;  // the ball's kind

// --- what is on the screen ---

constexpr Colour kPale{240, 234, 214}, kDim{176, 166, 146}, kGold{255, 214, 0}, kFrame{150, 14, 30}, kDark{12, 8, 20};
constexpr std::uint64_t kSelect = 0x1, kStart = 0x8, kUp = 0x10, kRight = 0x20, kDown = 0x40, kLeft = 0x80, kTriangle = 0x1000, kCircle = 0x2000, kCross = 0x4000, kSquare = 0x8000;

// council, policy, place: an order is spent on an officer's advice, or on a policy of your choice, and where
enum class Page { title, level, slots, choose, orders, target, news, battle, council, policy, place, people, tactics, fusion, summary, captives, realms, offer, menu, fight, kingdoms, seconds };
// menu, fight: the two halves of a season. A season begins with the council, on top of the strategy menu: orders,
// officers stationed elsewhere, a look around; PROCEED leads to the battle phase: one invasion, or none. As in
// Dynasty Warriors 5 Empires. orders and target are the big map, for an errand:
enum class Errand { look, station, invade };
// tactics: to prepare one with an order, or to take two of them into a battle
// The list of a territory's officers: to choose who marches, whom an order is for, whom to play, or just to look.
// invade, defend: who fights, ten at most (kMostLead); second: a sub general for one of them (Page::seconds)
enum class List { march, policy, lead, look, invade, delegate, defend, second };
Page g_page = Page::title;
int g_title_row = 0, g_slot_row = 0;
std::array<int, 3> g_levels{kNormal, kNormal, 0};  // the battles', the campaign's, and the squads' size (0: ten men)
int g_level_column = 0;
bool g_replacing = false;  // the slots' page: which campaign the new one takes the place of
std::array<Campaign, kSlots> g_slots;  // as they are on the disk; running: there is one
int g_kingdom = kShu;    // on the first page
int g_at = 0, g_from = -1;  // the chosen territory, and where a march begins
int g_side = 0;          // which of its two battlefields shows
List g_list = List::look;
std::vector<int> g_people;     // in the list
std::vector<bool> g_goes;      // who marches
std::vector<int> g_who;        // the same, once they are chosen
// SUB GENERALS are chosen after the officers: a row for each officer, two places in it, filled at first with who is left.
struct Seconds {
    bool defends = false;
    std::vector<int> mains, pool;                 // the officers; everybody else who could come
    std::vector<std::array<int, kMostUnder>> under;  // -1: nobody
    int row = 0, column = 0;
} g_seconds;
std::size_t g_line = 0;  // the first line of the news that shows
int g_row = 0;           // in the council, or in the list of policies
int g_menu_row = 0, g_fight_row = 0;  // in the two menus
Errand g_errand = Errand::look;
std::string g_news_title;  // for the news page, when it is not the season's
bool g_new_season = false;
Policy g_policy = Policy::trade;
std::string g_note;
March g_attack;          // the battle to decide on
int g_play = 0;          // whom the player has chosen for it
bool g_taking = false;   // the tactics' page: to take along, not to prepare
std::vector<Tactic> g_taken;
// A found weapon beside the player's own: the effects of both (0 his, 1 the found one's), and which go into the one he keeps.
std::string g_captive_said;  // what came of the decision on the first captive; empty: still to decide
struct Report { Battle battle; bool won = false; std::string what; std::array<std::vector<int>, 2> points, before; int side = 0, page = 0; } g_report;  // the last battle
struct Fusion { Weapon own{}, found{}; std::array<std::array<bool, 5>, 2> in{}; int side = 1, row = 0; } g_fusion;
std::vector<std::uint32_t> g_board;  // the map as it is now, under everything else
std::array<int, kLands> g_board_owner{}, g_board_men{};
int g_board_lit = -2;
Image g_words;           // the main menu's words

const Realm &realm(int k) { return kRealms[static_cast<std::size_t>(k)]; }
const Territory &territory(int i) { return kTerritories[static_cast<std::size_t>(i)]; }
int owner_of(int i) { return g_campaign.owner[static_cast<std::size_t>(i)]; }
const Person &person(int p) { return g_campaign.people[static_cast<std::size_t>(p)]; }
std::string levels_of(const Campaign &c);
// Smaller when it would not fit into `most`.
void text_in(float x, float y, const std::string &s, float size, float most, Colour c) { text(x, y, s, std::min(size, size * most / std::max(1.0f, text_width(s, size))), c); }
// "2/3 squads": what he has, and what his rank allows.
std::string of_most(int p) { return std::to_string((person(p).men + kSquadMen - 1) / kSquadMen) + "/" + std::to_string(max_men(p) / kSquadMen) + " squads"; }
std::string count_of(int n, const std::string &what) { return std::to_string(n) + " " + what + (n == 1 ? "" : "s"); }

// Whether the chosen policy can be done there, for the place or for somebody who lives there.
bool can_be_for(int land) {
    if (kPolicyInfo[static_cast<std::size_t>(g_policy)].aim == Aim::foe) {
        for (const int p : people_in(land))
            if (can_do(g_campaign.you, g_policy, p)) return true;
        return false;
    }
    if (owner_of(land) != g_campaign.you) return false;
    if (kPolicyInfo[static_cast<std::size_t>(g_policy)].aim == Aim::land) return can_do(g_campaign.you, g_policy, land);
    for (const int p : people_in(land))
        if (can_do(g_campaign.you, g_policy, p)) return true;
    return false;
}

// The dark window with the red frame, as the game's questions have.
void window(float x0, float y0, float x1, float y1) {
    box(x0 - 2, y0 - 2, x1 + 2, y1 + 2, kFrame);
    box(x0, y0, x1, y1, {6, 4, 16}, 0.93f);
}

void button(float &x, float y, char which, const std::string &what) {
    if (which == 'S' || which == 's') {
        const std::string name = which == 'S' ? "START" : "SELECT";
        const float w = text_width(name, 0.5f) + 8;
        box(x, y + 4, x + w, y + 16, {70, 66, 80});
        text(x + 4, y + 4, name, 0.5f, kPale);
        x += w + 5;
    } else if (which == '+') {
        box(x + 4.5f, y + 4, x + 8.5f, y + 16, kGold), box(x + 0.5f, y + 8, x + 12.5f, y + 12, kGold);
        x += 17;
    } else {
        const float cx = x + 6.5f, cy = y + 10;
        disc(cx, cy, 6.5f, {40, 38, 50});
        if (buttons::xbox()) {
            const char *letter = which == 'x' ? "A" : which == 'o' ? "B" : which == 'q' ? "X" : "Y";
            const Colour ink = which == 'x' ? Colour{112, 204, 70} : which == 'o' ? Colour{236, 72, 62} : which == 'q' ? Colour{76, 156, 240} : Colour{250, 192, 44};
            text_centred(cx, y + 3.4f, letter, 0.62f, ink);
        } else if (which == 'o') ring(cx, cy, 3.2f, 1.4f, {255, 120, 110});
        else if (which == 'x') line(cx - 2.8f, cy - 2.8f, cx + 2.8f, cy + 2.8f, 1.5f, {130, 170, 255}), line(cx + 2.8f, cy - 2.8f, cx - 2.8f, cy + 2.8f, 1.5f, {130, 170, 255});
        else if (which == 'q') line(cx - 3, cy - 3, cx + 3, cy - 3, 1.4f, {240, 150, 210}), line(cx + 3, cy - 3, cx + 3, cy + 3, 1.4f, {240, 150, 210}), line(cx + 3, cy + 3, cx - 3, cy + 3, 1.4f, {240, 150, 210}), line(cx - 3, cy + 3, cx - 3, cy - 3, 1.4f, {240, 150, 210});
        else line(cx, cy - 3.6f, cx + 3.3f, cy + 2.2f, 1.4f, {90, 220, 160}), line(cx + 3.3f, cy + 2.2f, cx - 3.3f, cy + 2.2f, 1.4f, {90, 220, 160}), line(cx - 3.3f, cy + 2.2f, cx, cy - 3.6f, 1.4f, {90, 220, 160});
        x += 17;
    }
    text(x, y + 1, what, 0.68f, kPale);
    x += text_width(what, 0.68f) + 16;
}

void draw_panel(int land) {
    const Territory &t = territory(land);
    const Field &f = g_side && t.second.stage >= 0 ? t.second : t.field;
    constexpr float kX = 440, kY = 219;
    window(kX - 4, kY - 4, kX + 192, 420);
    put(stage_picture(f.stage), 0, 0, 256, 128, kX, kY, 188, 94);
    put(stage_names(f.stage), 0, static_cast<float>(stage_name_row(f.stage)) * 48, 304, 48, kX, kY + 93, 188, 29.7f);
    const Realm &r = realm(owner_of(land));
    box(kX + 1, kY + 124, kX + 47, kY + 182, r.colour, 0.45f);
    put(face(r.face), 0, 0, 64, 80, kX + 1, kY + 124, 46, 58);
    put(force_names(), 0, static_cast<float>(r.forces) * 32, 184, 32, kX + 53, kY + 122, 128, 22.3f);
    text(kX + 53, kY + 142, squads(men_in(land)), 0.72f, kGold);
    text(kX + 53, kY + 157, count_of(static_cast<int>(people_in(land).size()), "officer") + ", fortify " + std::to_string(g_campaign.walls[static_cast<std::size_t>(land)]) + "/5", 0.6f, kPale);
    text(kX + 53, kY + 170, t.today, 0.6f, kDim);
    text(kX + 53, kY + 183, t.second.stage >= 0 ? std::to_string(f.year) + (g_side ? " A.D., field 2 of 2" : " A.D., field 1 of 2") : std::to_string(f.year) + " A.D.", 0.6f, kDim);
}

void draw_kingdom(int k) {
    const Realm &r = realm(k);
    constexpr float kX = 440, kY = 232;
    window(kX - 4, kY - 4, kX + 192, 420);
    text_centred(kX + 94, kY + 4, "Choose your kingdom", 0.78f, kPale);
    for (int i = 0; i < kKingdoms; ++i) {
        const float x = kX + 2 + static_cast<float>(i) * 63, y = kY + 34;
        const Realm &one = realm(i);
        box(x - 1, y - 1, x + 59, y + 73, i == k ? kGold : Colour{60, 50, 60});
        box(x + 1, y + 1, x + 57, y + 71, {one.colour.r / 3, one.colour.g / 3, one.colour.b / 3});
        put(face(one.face), 0, 0, 64, 80, x + 1, y + 1, 56, 70, i == k ? 1.0f : 0.45f);
    }
    put(force_names(), 0, static_cast<float>(r.forces) * 32, 184, 32, kX + 36, kY + 112, 138, 24);
    int lands = 0;
    for (const Territory &t : kTerritories) lands += t.owner == k;
    text_centred(kX + 94, kY + 138, std::string(r.ruler) + ", " + std::to_string(lands) + " territories", 0.72f, kPale);
    text_centred(kX + 94, kY + 158, "Goal: all " + std::to_string(kLands) + " territories", 0.66f, kDim);
}

// A battle is about to be fought: who, where, and with how many.
void draw_battle() {
    const int from = g_attack.from, to = g_attack.to;
    const Territory &t = territory(to);
    const Field &f = g_side && t.second.stage >= 0 ? t.second : t.field;
    window(110, 96, 530, 376);
    put(stage_picture(f.stage), 0, 0, 256, 128, 192, 104, 256, 128);
    put(stage_names(f.stage), 0, static_cast<float>(stage_name_row(f.stage)) * 48, 304, 48, 168, 230, 304, 48);
    const Realm &a = realm(owner_of(from)), &d = realm(owner_of(to));
    for (int side = 0; side < 2; ++side) {
        const Realm &r = side ? d : a;
        const float x = side ? 456.0f : 124.0f;
        box(x, 284, x + 60, 359, r.colour, 0.45f);
        put(face(r.face), 0, 0, 64, 80, x, 284, 60, 75);
        const std::vector<int> who = mains_of(g_attack, side != 0);
        const int under = static_cast<int>(fighters(g_attack, side != 0).size() - who.size());
        const std::string men = squads(men_of(who)), people = count_of(static_cast<int>(who.size()), "officer"), more = under ? count_of(under, "sub general") : "", role = side ? "defends" : "attacks";
        const float size = std::min(0.9f, 0.9f * 122 / text_width(men, 0.9f)), tx = side ? 448 - text_width(men, size) : 192.0f;  // (side by side)
        text(side ? 448 - text_width(r.name, 0.9f) : 192.0f, 284, r.name, 0.9f, kPale);
        text(side ? 448 - text_width(role, 0.7f) : 192.0f, 306, role, 0.7f, kDim);
        text(tx, 324, men, size, kGold);
        text(side ? 448 - text_width(people, 0.64f) : 192.0f, 340, people, 0.64f, kDim);
        text(side ? 448 - text_width(more, 0.64f) : 192.0f, 353, more, 0.64f, kDim);
    }
}

int gold() { return g_campaign.gold[static_cast<std::size_t>(g_campaign.you)]; }

void purse(float right, float y) {
    const std::string s = count_of(g_campaign.orders, "order") + ", " + std::to_string(gold()) + " gold";
    text(right - text_width(s, 0.74f), y, s, 0.74f, kGold);
}
void chosen_row(float x0, float y0, float x1, float y1) { box(x0, y0, x1, y1, {120, 16, 30}, 0.75f); }

void portrait(int p, float x, float y, float w, float h, bool lit) {
    const int k = person(p).lord >= 0 ? person(p).lord : p / kPerKingdom;
    box(x, y, x + w, y + h, realm(k).colour, 0.45f);
    put(face_in(face_of(who_of(p)), k), 0, 0, 64, 80, x, y, w, h, lit ? 1.0f : 0.75f);
}

// The officers of a territory, or of an army: their men, their drill, and who is chosen.
void draw_people() {
    const std::size_t shown = std::min<std::size_t>(g_people.size(), 7), first = std::min(g_people.size() - shown, static_cast<std::size_t>(std::max(0, g_row - 3)));
    const bool ticks = g_list == List::march || g_list == List::invade || g_list == List::defend;
    const float tall = 66 + 46 * static_cast<float>(shown), top = (426 - tall) / 2;
    window(70, top, 570, top + tall);
    const std::string where = territory(g_at).name;
    text(84, top + 5, g_list == List::march ? where + ": select who moves" : g_list == List::invade ? "Invade " + where + ": select officers" : g_list == List::defend ? "Defend " + where + ": select officers" : g_list == List::second ? "Sub general for " + person_name(who_of(g_seconds.mains[static_cast<std::size_t>(g_seconds.row)])) : g_list == List::delegate ? "Delegate: select an officer" : g_list == List::policy ? g_policy == Policy::persuade ? where + ": select an officer" : std::string(kPolicyInfo[static_cast<std::size_t>(g_policy)].name) + ": select an officer" : g_list == List::lead ? "Select your officer" : where, 0.95f, kPale);
    int men = 0;
    for (std::size_t i = 0; i < g_people.size(); ++i) men += !ticks || g_goes[i] ? person(g_people[i]).men : 0;
    const std::string sum = squads(men);
    if (g_list != List::second) text(556 - text_width(sum, 0.78f), top + 8, sum, 0.78f, kGold);
    for (std::size_t i = first; i < first + shown; ++i) {
        const Person &p = person(g_people[i]);
        const float y = top + 34 + static_cast<float>(i - first) * 46;
        const bool here = static_cast<int>(i) == g_row && g_list != List::look, tired = g_list == List::march && (p.marched || p.moved);
        if (here) chosen_row(76, y, 564, y + 44);
        if (ticks) {
            box(82, y + 14, 98, y + 30, tired ? Colour{60, 54, 60} : kPale), box(84, y + 16, 96, y + 28, kDark);
            if (g_goes[i]) line(85, y + 22, 89, y + 27, 2.2f, kGold), line(89, y + 27, 96, y + 15, 2.2f, kGold);
        }
        const float x = ticks ? 106.0f : 82.0f;
        portrait(g_people[i], x, y + 1, 34, 42, here);
        text(x + 44, y + 3, person_name(who_of(g_people[i])), 0.84f, here ? kGold : tired ? kDim : kPale);
        text(x + 44, y + 24, tired ? p.marched ? "Already fought this turn" : "Already moved this turn" : g_list == List::invade ? "From " + std::string(territory(p.land).name) + ", rank " + rank_name(rank_of(g_people[i])) : g_list == List::policy && g_policy == Policy::persuade ? (persuade_chance(g_campaign.you, g_people[i]) ? "Rank " + rank_name(rank_of(g_people[i])) + ", success: " + std::to_string(persuade_chance(g_campaign.you, g_people[i])) + "%" : "Cannot be persuaded") : "Rank " + rank_name(rank_of(g_people[i])) + ", drill " + std::to_string(p.drill) + "/5 (+" + std::to_string(p.drill * 6) + "%)", 0.66f, kDim);
        // A mark for every squad: those he has, those his rank allows, and the rest.
        if (g_list == List::second) continue;
        for (int k = 0; k < kMostSquad; ++k) {
            const float at = 318 + 12 * static_cast<float>(k);
            box(at, y + 17, at + 9, y + 29, k * kSquadMen < p.men ? Colour{80, 200, 80} : k * kSquadMen < max_men(g_people[i]) ? Colour{84, 78, 92} : Colour{30, 27, 36});
        }
        const std::string n = of_most(g_people[i]);
        text(552 - text_width(n, 0.78f), y + 12, n, 0.78f, kGold);
    }
    const std::string foot = g_people.empty() ? "No officers here." : g_list == List::march ? "Squads move with their officer. Max " + std::to_string(kMostHere) + " officers per territory." : g_list == List::invade || g_list == List::defend ? std::to_string(std::count(g_goes.begin(), g_goes.end(), true)) + " of " + std::to_string(kMostLead) + " officers selected" + (g_people.size() > shown ? " (scroll for more)" : "") : g_list == List::delegate ? "Uses all remaining orders: 1 policy per order" : g_list == List::lead ? "You play as this officer, with the officer's own squads." : "";
    text_centred(320, top + tall - 24, g_note.empty() ? foot : g_note, 0.7f, g_note.empty() ? kDim : kGold);
}

// Whose sub generals: an officer to a row, his two places beside him.
void draw_seconds() {
    const Seconds &s = g_seconds;
    const std::size_t rows = s.mains.size();
    constexpr float kTall = 34;
    const float tall = 60 + kTall * static_cast<float>(rows), top = std::max(6.0f, (426 - tall) / 2);
    window(40, top, 600, top + tall);
    text(54, top + 4, std::string(s.defends ? "Defend " : "Invade ") + territory(g_at).name + ": select sub generals", 0.95f, kPale);
    const std::string sum = squads(men_of(s.mains));
    text(586 - text_width(sum, 0.78f), top + 7, sum, 0.78f, kGold);
    int chosen = 0;
    const auto one = [&](int p, float x, float y, float wide, Colour c) {
        portrait(p, x, y + 1, 24, 30, true);
        const std::string who = person_name(who_of(p)), men = std::find(s.mains.begin(), s.mains.end(), p) != s.mains.end() ? of_most(p) : "Rank " + rank_name(rank_of(p));
        text(x + 30, y + 1, who, std::min(0.74f, 0.74f * (wide - 34) / text_width(who, 0.74f)), c);
        text(x + 30, y + 18, men, 0.54f, kDim);
    };
    for (std::size_t i = 0; i < rows; ++i) {
        const float y = top + 32 + static_cast<float>(i) * kTall;
        one(s.mains[i], 50, y, 180, static_cast<int>(i) == s.row ? kGold : kPale);
        for (std::size_t k = 0; k < kMostUnder; ++k) {
            const float x = 236 + 180 * static_cast<float>(k);
            const bool here = static_cast<int>(i) == s.row && static_cast<int>(k) == s.column;
            box(x, y, x + 174, y + 32, {40, 36, 46}, 0.7f);
            if (here) chosen_row(x, y, x + 174, y + 32);
            if (const int p = s.under[i][k]; p >= 0) one(p, x + 4, y, 170, here ? kGold : kPale), ++chosen;
            else text(x + 34, y + 9, "Empty", 0.66f, here ? kGold : kDim);
        }
    }
    const std::string foot = std::to_string(chosen) + " of " + std::to_string(std::min(rows * kMostUnder, s.pool.size())) + " sub generals selected";
    text_centred(320, top + tall - 24, g_note.empty() ? foot : g_note, 0.7f, g_note.empty() ? kDim : kGold);
}

// Four officers with two ideas each, one order for both; the last row is the ruler's own choice.
void draw_council() {
    window(70, 58, 570, 404);
    text(84, 63, "War council", 1, kPale);
    purse(556, 67);
    for (int i = 0; i < 4; ++i) {
        const Advice &a = g_campaign.council[static_cast<std::size_t>(i)];
        const float y = 90 + static_cast<float>(i) * 66;
        if (i == g_row) chosen_row(76, y, 564, y + 64);
        const int who = who_of(a.officer);
        portrait(a.officer, 81, y + 2, 48, 60, i == g_row);
        text(140, y + 2, person_name(who), 0.8f, i == g_row ? kGold : kPale);
        const bool can = can_pay(g_campaign.you, a) && g_campaign.orders > 0;
        for (std::size_t k = 0; k < 2; ++k)
            if (a.what[k] != Policy::none) text_in(140, y + 22 + static_cast<float>(k) * 18, say_policy(g_campaign.you, a.what[k], a.aim[k]), 0.74f, 414, can ? kPale : kDim);
        const std::string cost = price(a) ? std::to_string(price(a)) + " gold" : std::string("free");
        text(552 - text_width(cost, 0.74f), y + 2, cost, 0.74f, can ? kGold : Colour{235, 90, 90});
    }
    if (g_row == 4) chosen_row(76, 356, 564, 378);
    text_centred(320, 358, "Choose a policy manually", 0.78f, g_row == 4 ? kGold : kPale);
    text_centred(320, 382, g_note.empty() ? "1 order: both policies of 1 officer" : g_note, 0.7f, g_note.empty() ? kDim : kGold);
}

void draw_policies() {
    window(70, 58, 570, 406);
    text(84, 62, "Policies", 1, kPale);
    purse(556, 66);
    for (int i = 0; i < kPolicies; ++i) {
        const PolicyInfo &p = kPolicyInfo[static_cast<std::size_t>(i)];
        const float y = 88 + static_cast<float>(i) * 24.6f;
        if (i == g_row) chosen_row(76, y, 564, y + 24);
        const bool can = gold() >= p.gold;
        text(86, y + 1, p.name, 0.76f, i == g_row ? kGold : can ? kPale : kDim);
        const std::string cost = p.aim == Aim::tactic ? "100-800 gold" : p.gold ? std::to_string(p.gold) + " gold" : i == static_cast<int>(Policy::levy) ? std::string("+400 gold") : "+" + std::to_string(trade_gain(g_campaign.you)) + " gold";
        text(556 - text_width(cost, 0.7f), y + 2, cost, 0.7f, can ? kGold : Colour{235, 90, 90});
        text_in(176, y + 4, policy_effect(static_cast<Policy>(i)), 0.6f, 556 - text_width(cost, 0.7f) - 186, i == g_row ? kPale : kDim);
    }
    text_centred(320, 386, g_note.empty() ? "1 order: 1 policy" : g_note, 0.7f, g_note.empty() ? kDim : kGold);
}

int stock(Tactic t) { return g_campaign.tactics[static_cast<std::size_t>(g_campaign.you)][static_cast<std::size_t>(t)]; }
std::vector<Tactic> tactics_shown() {
    std::vector<Tactic> out;
    for (int i = 0; i < kTactics; ++i)
        if (!g_taking || stock(static_cast<Tactic>(i))) out.push_back(static_cast<Tactic>(i));
    return out;
}

// To prepare: all of them with their prices. To take along: those in store.
void draw_tactics() {
    const std::vector<Tactic> list = tactics_shown();
    const float each = 33, tall = 62 + each * static_cast<float>(list.size()), top = (426 - tall) / 2;
    window(70, top, 570, top + tall);
    text(84, top + 4, g_taking ? "Select 2 tactics for this battle" : "Store a tactic", 0.95f, kPale);
    if (!g_taking) purse(556, top + 8);
    for (std::size_t i = 0; i < list.size(); ++i) {
        const Tactic t = list[i];
        const TacticInfo &info = kTacticInfo[static_cast<std::size_t>(t)];
        const float y = top + 32 + static_cast<float>(i) * each;
        const bool here = static_cast<int>(i) == g_row, can = g_taking || (gold() >= info.gold && stock(t) < kMostTactics);
        if (here) chosen_row(76, y, 564, y + each - 1);
        float x = 84;
        if (g_taking) {
            box(82, y + 8, 98, y + 24, kPale), box(84, y + 10, 96, y + 22, kDark);
            if (std::find(g_taken.begin(), g_taken.end(), t) != g_taken.end()) line(85, y + 16, 89, y + 21, 2.2f, kGold), line(89, y + 21, 96, y + 9, 2.2f, kGold);
            x = 106;
        }
        text(x, y, info.name, 0.76f, here ? kGold : can ? kPale : kDim);
        text_in(x, y + 17, std::string(info.effect) + (at_start(t) ? ". Active from the start" : ". Use from the pause menu"), 0.58f, (g_taking ? 474 : 488) - x, kDim);
        const std::string cost = std::to_string(info.gold) + " gold", have = stock(t) ? "stored: " + std::to_string(stock(t)) : "";
        if (!g_taking) text(552 - text_width(cost, 0.72f), y, cost, 0.72f, can ? kGold : Colour{235, 90, 90});
        text(552 - text_width(have, 0.58f), y + (g_taking ? 9 : 17), have, 0.58f, kPale);
    }
    const std::string foot = g_taking ? "Unused tactics are returned after the battle" : "1 order: 1 tactic. Max 3 of each";
    text_centred(320, top + tall - 24, g_note.empty() ? foot : g_note, 0.7f, g_note.empty() ? kDim : kGold);
}

int summary_pages() { return static_cast<int>((g_report.battle.army[g_report.side].size() + 9) / 10); }
// Everybody who fought, what he did, and what it made of him.
void draw_summary() {
    const Battle &b = g_report.battle;
    const auto &army = b.army[g_report.side];
    const int lord = army.empty() ? g_campaign.you : person(army.front().person).lord >= 0 ? person(army.front().person).lord : army.front().person / kPerKingdom;
    window(20, 57, 620, 424);
    text(34, 60, g_report.won ? "Victory" : "Defeat", 1.1f, g_report.won ? kGold : Colour{235, 90, 90});
    text(34 + text_width(g_report.won ? "Victory" : "Defeat", 1.1f) + 14, 66, g_report.what, 0.76f, kPale);
    const std::string whose = std::string(realm(lord).name) + ", your K.O.s: " + std::to_string(b.kills);
    const std::string shown = g_report.side ? std::string(realm(lord).name) : whose;
    text(606 - text_width(shown, 0.74f), 67, shown, 0.74f, kGold);
    const auto head = [](float right, const char *s) { text(right - text_width(s, 0.62f), 89, s, 0.62f, kDim); };
    head(248, "Squads"), head(312, "Officers"), head(414, "Points"), text(430, 89, "Rank", 0.62f, kDim);
    box(28, 105, 612, 106.5f, kFrame);
    // (six fill the page; of more each has one line instead of two)
    const bool many = army.size() > 6;
    const float tall = many ? 28.0f : 44.0f;
    // Each officer, then his sub generals.
    std::vector<std::size_t> order;
    for (std::size_t i = 0; i < army.size(); ++i) {
        if (army[i].under >= 0) continue;
        order.push_back(i);
        for (std::size_t k = 0; k < army.size(); ++k)
            if (army[k].under == army[i].unit) order.push_back(k);
    }
    const std::size_t first = static_cast<std::size_t>(g_report.page) * 10;
    for (std::size_t n = first; n < order.size() && n < first + 10; ++n) {
        const std::size_t i = order[n];
        const Battle::Leader &l = army[i];
        const float y = 109 + static_cast<float>(n - first) * tall;
        const bool you = g_report.side == 0 && l.person == b.player;
        if (you) chosen_row(26, y, 614, y + tall - 2);
        if (many) portrait(l.person, 34, y + 1, 20, 25, true);
        else portrait(l.person, 32, y + 1, 32, 40, true);
        text(many ? 62.0f : 72.0f, y + (many ? 0.0f : 2.0f), person_name(who_of(l.person)), many ? 0.68f : 0.8f, you ? kGold : l.under >= 0 ? kDim : kPale);
        text(many ? 62.0f : 72.0f, y + (many ? 15.0f : 22.0f), person(l.person).lord < 0 ? std::string("Captured") : (l.fell ? std::string("Beaten, ") : std::string()) + (l.under >= 0 ? std::string("Sub general") : of_most(l.person)), many ? 0.52f : 0.62f, l.fell || person(l.person).lord < 0 ? Colour{235, 90, 90} : kDim);
        const auto number = [&](float right, int n, Colour c) { const std::string s = std::to_string(n); text(right - text_width(s, 0.8f), y + (many ? 5.0f : 10.0f), s, many ? 0.74f : 0.8f, c); };
        number(248, l.squads, kPale), number(312, l.officers, kPale);
        const int got = g_report.points[static_cast<std::size_t>(g_report.side)][i], before = g_report.before[static_cast<std::size_t>(g_report.side)][i], now = rank_of(l.person);
        number(414, got, kGold);
        // The way to the next rank, what he got in this battle brighter.
        const int from = points_for(now), to = now < kMostRank ? points_for(now + 1) : from + 1, had = std::clamp(person(l.person).points - got, from, to), has = std::clamp(person(l.person).points, from, to);
        const auto along = [&](int p) { return 430 + 118 * static_cast<float>(p - from) / static_cast<float>(to - from); };
        text(430, y + (many ? 0.0f : 2.0f), "Rank " + rank_name(now), many ? 0.64f : 0.76f, now > before ? kGold : kPale);
        if (now > before) text(602 - text_width("Rank up!", many ? 0.64f : 0.76f), y + (many ? 0.0f : 2.0f), "Rank up!", many ? 0.64f : 0.76f, kGold);
        const float bar = y + (many ? 17.0f : 27.0f), thick = many ? 6.0f : 8.0f;
        box(430, bar, 548, bar + thick, {40, 36, 46}), box(430, bar, along(had), bar + thick, {70, 120, 200}), box(along(had), bar, now < kMostRank ? along(has) : 548, bar + thick, kGold);
        const std::string next = now < kMostRank ? std::to_string(to - person(l.person).points) + " to go" : "";
        text(556, bar - 4, next, many ? 0.5f : 0.56f, kDim);
    }
    std::string foot;
    if (g_report.side == 0) {
        for (const Battle::Leader &l : army)
            if (l.person == b.player) {
                std::size_t i = static_cast<std::size_t>(&l - army.data());
                if (const int up = rank_of(l.person) - g_report.before[0][i]; up > 0) foot = (squads_at(rank_of(l.person)) > squads_at(g_report.before[0][i]) ? "You: max squads " + std::to_string(squads_at(rank_of(l.person))) + ", " : std::string("You: ")) + "max life +" + std::to_string(up * kARank.life) + ", musou +" + std::to_string(up * kARank.musou) + ", attack +" + std::to_string(up * kARank.attack) + ", defense +" + std::to_string(up * kARank.defence);
            }
        for (std::size_t i = 0; i < b.new_weapons.size() && i < 2; ++i) foot += (foot.empty() ? "" : "   ") + std::string("New weapon: ") + weapon_name(b.new_weapons[i]);
    }
    if (foot.empty()) foot = "Each rank: officer +5%, squads +2% (HP, attack, defense). 2 ranks: +1 max squad";
    text_centred(320, 398, foot, std::min(0.72f, 0.72f * 580 / text_width(foot, 0.72f)), foot[0] == 'E' ? kDim : kGold);
}

std::vector<int> rivals() {
    std::vector<int> out;
    for (int k = 0; k < kKingdoms; ++k)
        if (k != g_campaign.you && lands_of(k)) out.push_back(k);
    return out;
}
// Whom to ask for a truce.
void draw_realms() {
    window(110, 110, 530, 326);
    text(124, 115, "Alliance: select a rival", 0.95f, kPale);
    const std::vector<int> list = rivals();
    for (std::size_t i = 0; i < list.size(); ++i) {
        const Realm &r = realm(list[i]);
        const float y = 146 + static_cast<float>(i) * 72;
        const bool here = static_cast<int>(i) == g_row;
        if (here) chosen_row(116, y, 524, y + 70);
        box(122, y + 3, 173, y + 67, r.colour, 0.45f);
        put(face(r.face), 0, 0, 64, 80, 122, y + 3, 51, 64, here ? 1.0f : 0.75f);
        text(186, y + 6, std::string(r.name) + ", " + r.ruler, 0.86f, here ? kGold : kPale);
        text(186, y + 28, count_of(lands_of(list[i]), "territory").replace(0, std::string::npos, std::to_string(lands_of(list[i])) + (lands_of(list[i]) == 1 ? " territory" : " territories")), 0.7f, kDim);
        const int chance = truce_chance(g_campaign.you, list[i]);
        text(186, y + 46, chance ? "Success: " + std::to_string(chance) + "%" : g_campaign.truce_with[static_cast<std::size_t>(list[i])] == g_campaign.you ? "Allied with you" : "Not possible", 0.74f, chance ? kGold : kDim);
    }
    text_centred(320, 300, g_note.empty() ? "4 turns, 1 alliance at a time. On refusal the gold is lost." : g_note, 0.66f, g_note.empty() ? kDim : kGold);
}
void draw_offer() {
    if (g_campaign.offer < 0) return;
    const Realm &r = realm(g_campaign.offer);
    window(130, 130, 510, 290);
    box(146, 142, 226, 242, r.colour, 0.45f);
    put(face(r.face), 0, 0, 64, 80, 146, 142, 80, 100);
    text(242, 146, r.ruler, 0.95f, kGold);
    text(242, 172, std::string(r.name) + " offers an alliance:", 0.8f, kPale);
    text(242, 194, "no attacks for 4 turns.", 0.8f, kPale);
    text(242, 216, "You receive " + std::to_string(kTruceGold) + " gold.", 0.8f, kPale);
    text_centred(320, 260, "You can have 1 alliance at a time.", 0.68f, kDim);
}

// A captured officer, and what to do with him.
void draw_captive() {
    if (g_campaign.captives.empty()) return;
    const Campaign::Captive c = g_campaign.captives.front();
    window(110, 100, 530, 340);
    text(124, 105, "A captive", 1, kPale);
    if (const std::size_t more = g_campaign.captives.size() - 1; more) {
        const std::string s = std::to_string(more) + " more";
        text(516 - text_width(s, 0.72f), 110, s, 0.72f, kDim);
    }
    box(146, 136, 226, 236, realm(c.lord).colour, 0.45f);
    put(face_in(face_of(who_of(c.person)), c.lord), 0, 0, 64, 80, 146, 136, 80, 100);
    text(242, 136, person_name(who_of(c.person)), 1, kGold);
    text(242, 162, std::string("Served ") + realm(c.lord).name + ", rank " + rank_name(rank_of(c.person)), 0.76f, kPale);
    if (person(c.person).thanks) text(242, 184, "Released before: hire chance +" + std::to_string(20 * person(c.person).thanks) + "%", 0.72f, kDim);
    const bool room = place_for(g_campaign.you, -1) >= 0;
    if (g_captive_said.empty()) {
        text(242, 212, room ? "Hire: " + std::to_string(hire_chance(g_campaign.you, c.person, c.lord)) + "% success" : "Hire: no territory has room", 0.8f, kGold);
        text_centred(320, 262, "Hire: joins with 1 squad. If it fails: becomes a free officer", 0.64f, kDim);
        text_centred(320, 284, "Release: returns home. People +3, next hire chance +20%", 0.64f, kDim);
    } else text_centred(320, 272, g_captive_said, 0.86f, kGold);
}

int effect(const Weapon &w, int i) { return w[static_cast<std::size_t>(i * 2)]; }
int amount(const Weapon &w, int i) { return w[static_cast<std::size_t>(i * 2 + 1)]; }
// Both weapons' chosen effects in one. The same effect twice is one, and a step stronger than the better of the two.
Weapon fused() {
    Weapon out = g_fusion.own;
    int n = 0;
    for (int i = 0; i < 5; ++i) out[static_cast<std::size_t>(i * 2)] = kNoEffect, out[static_cast<std::size_t>(i * 2 + 1)] = 0;
    for (int side = 0; side < 2; ++side) {
        const Weapon &from = side ? g_fusion.found : g_fusion.own;
        for (int i = 0; i < 5; ++i) {
            if (effect(from, i) == kNoEffect || !g_fusion.in[static_cast<std::size_t>(side)][static_cast<std::size_t>(i)]) continue;
            int at = 0;
            while (at < n && effect(out, at) != effect(from, i)) ++at;
            if (at < n) {
                const int better = std::max(amount(out, at), amount(from, i)), quarter = effect_quarter(effect(from, i));
                out[static_cast<std::size_t>(at * 2 + 1)] = static_cast<std::uint8_t>(std::max(better, std::min(better + (quarter + 2) / 4, quarter * 4)));
            } else if (n < 5) out[static_cast<std::size_t>(n * 2)] = from[static_cast<std::size_t>(i * 2)], out[static_cast<std::size_t>(n * 2 + 1)] = from[static_cast<std::size_t>(i * 2 + 1)], ++n;
        }
    }
    return out;
}
// How many places the chosen ones need.
int places_needed() {
    std::vector<int> seen;
    for (int side = 0; side < 2; ++side)
        for (int i = 0; i < 5; ++i)
            if (const int what = effect(side ? g_fusion.found : g_fusion.own, i); what != kNoEffect && g_fusion.in[static_cast<std::size_t>(side)][static_cast<std::size_t>(i)] && std::find(seen.begin(), seen.end(), what) == seen.end()) seen.push_back(what);
    return static_cast<int>(seen.size());
}
std::string say_effect(const Weapon &w, int i) { return effect_name(effect(w, i)) + (effect_quarter(effect(w, i)) ? " +" + std::to_string(amount(w, i)) : ""); }

void draw_fusion() {
    const int id = weapon_id(g_fusion.own);
    window(30, 60, 610, 380);
    text(44, 65, weapon_name(id), 1, kGold);
    const std::string left = "Weapon " + std::to_string(weapon_tier(id)) + " of 5" + (g_campaign.found.size() > 1 ? ", " + std::to_string(g_campaign.found.size() - 1) + " more to see" : "");
    text(596 - text_width(left, 0.7f), 70, left, 0.7f, kDim);
    const Weapon out = fused();
    for (int column = 0; column < 3; ++column) {
        const float x = 44 + static_cast<float>(column) * 190;
        text(x, 98, column == 0 ? "Yours" : column == 1 ? "Found" : "Fused together", 0.82f, column == 2 ? kGold : kPale);
        box(x, 120, x + 172, 121.5f, kFrame);
        const Weapon &w = column == 0 ? g_fusion.own : column == 1 ? g_fusion.found : out;
        bool any = false;
        for (int i = 0; i < 5; ++i) {
            if (effect(w, i) == kNoEffect) continue;
            any = true;
            const float y = 128 + static_cast<float>(i) * 36;
            if (column == 2) {
                text(x, y + 5, say_effect(w, i), 0.76f, kPale);
                continue;
            }
            const bool here = g_fusion.side == column && g_fusion.row == i, in = g_fusion.in[static_cast<std::size_t>(column)][static_cast<std::size_t>(i)];
            if (here) chosen_row(x - 6, y, x + 178, y + 32);
            box(x, y + 8, x + 15, y + 23, kPale), box(x + 2, y + 10, x + 13, y + 21, kDark);
            if (in) line(x + 2.5f, y + 15, x + 6, y + 20, 2.2f, kGold), line(x + 6, y + 20, x + 13, y + 8, 2.2f, kGold);
            text(x + 22, y + 5, say_effect(w, i), 0.72f, here ? kGold : in ? kPale : kDim);
        }
        if (!any) text(x, 133, "No effects", 0.72f, kDim);
    }
    const std::string places = std::to_string(places_needed()) + " of 5 places";
    text(596 - text_width(places, 0.7f), 318, places, 0.7f, kDim);
    text_centred(320, 338, g_note.empty() ? "Same effect on both weapons: merged, +1 step" : g_note, 0.72f, g_note.empty() ? kDim : kGold);
}

// The two menus: rows on the left as in the game's pause menu, the land small on the right.
struct Row { const char *name, *about; };
constexpr std::array<Row, 7> kMenuRows{{{"COUNCIL", "1 order: 2 policies of 1 officer. Pick from 4 officers."},
                                        {"DELEGATE", "1 officer uses all remaining orders for you."},
                                        {"POLICIES", "1 order: 1 policy of your choice."},
                                        {"STATION", "Move officers and their squads between your territories."},
                                        {"INFO", "Map, all officers and kingdom stats."},
                                        {"QUIT", "Save and return to New Game / Load Game."},
                                        {"PROCEED", "Go to the battle phase. Unused orders are lost."}}};
constexpr std::array<Row, 3> kFightRows{{{"INVADE", "Attack 1 bordering territory. Max 1 invasion per turn."},
                                         {"INFO", "Map, all officers and kingdom stats."},
                                         {"END TURN", "End your turn. Rivals act, then the next turn starts."}}};

std::vector<int> targets() {
    std::vector<int> out;
    for (int i = 0; i < kLands; ++i)
        if (!invaders(g_campaign.you, i).empty()) out.push_back(i);
    return out;
}

void draw_phase(bool fight, bool behind) {
    // Dark blue, lighter in the middle, and the big ring of the game's menus.
    for (int y = 0; y < kTall; ++y) {
        const float v = 1 - std::abs(static_cast<float>(y) / kTall - 0.5f) * 1.6f;
        const std::uint32_t b = static_cast<std::uint32_t>(14 + 34 * v), g = static_cast<std::uint32_t>(6 + 12 * v), r = static_cast<std::uint32_t>(6 + 8 * v);
        std::fill_n(g_picture.begin() + static_cast<std::ptrdiff_t>(y) * kWide, kWide, 0xFF000000u | r | g << 8 | b << 16);
    }
    ring(250, 224, 250, 5, {110, 10, 24}), ring(250, 224, 244, 1.5f, {60, 6, 20});
    put_small(g_board, 236, 84, 396);
    box(234.5f, 82.5f, 633.5f, 84, kFrame), box(234.5f, 361.2f, 633.5f, 362.7f, kFrame), box(234.5f, 82.5f, 236, 362.7f, kFrame), box(632, 82.5f, 633.5f, 362.7f, kFrame);
    put(plate(), 0, 0, 248, 56, 6, 4, 205, 46);
    put(g_words, 0, 8 * 32, 160, 32, 22, 6, 172, 40);
    window(228, 10, 632, 56);
    text(238, 11, fight ? "BATTLE PHASE" : "STRATEGY PHASE", 0.9f, kGold);
    text(622 - text_width(date(), 0.8f), 13, date(), 0.8f, kPale);
    const int with = g_campaign.truce_with[static_cast<std::size_t>(g_campaign.you)];
    const std::string purse_now = std::to_string(gold()) + " gold (+" + std::to_string(income_of(g_campaign.you)) + ")";
    text(622 - text_width(purse_now, 0.7f), 34, purse_now, 0.7f, kGold);
    text_in(238, 35, "People: " + (with >= 0 ? std::to_string(mood_of(g_campaign.you)) + "/100" : mood_text(g_campaign.you)) + (with >= 0 ? std::string(". Allied with ") + realm(with).name + ": " + count_of(g_campaign.truce_left[static_cast<std::size_t>(g_campaign.you)], "turn") : ""), 0.66f, 374 - text_width(purse_now, 0.7f), kPale);

    const std::size_t n = fight ? kFightRows.size() : kMenuRows.size();
    const int at = fight ? g_fight_row : g_menu_row;
    for (std::size_t i = 0; i < n; ++i) {
        const Row &r = fight ? kFightRows[i] : kMenuRows[i];
        const bool here = static_cast<int>(i) == at, can = fight ? i || !targets().empty() : i > 2 || g_campaign.orders > 0;
        const float y = i + 1 == n ? 330.0f : 86 + static_cast<float>(i) * 37, x1 = 196;  // (the last one stands apart)
        box(0, y - 2, x1 + 2, y + 28, here ? kGold : kFrame), box(0, y, x1, y + 26, here ? Colour{70, 52, 6} : Colour{16, 12, 44});
        text(x1 - 14 - text_width(r.name, 0.84f), y + 3, r.name, 0.84f, here ? kGold : can ? kPale : kDim);
    }
    if (behind) return;
    // The orders as lamps, what everybody has, and what the row is for.
    window(236, 370, 632, 418);
    text(246, 372, "Orders", 0.72f, kPale);
    const int all = std::max(orders_of(g_campaign.you), g_campaign.orders);
    static constexpr Colour kOff{70, 66, 74};
    for (int i = 0; i < all; ++i) put(ball(), 0, 0, 16, 16, 306 + static_cast<float>(i) * 19, 373, 15, 15, 1, i < g_campaign.orders ? &kGold : &kOff);
    float x = 466;
    for (int k = 0; k < kKingdoms; ++k) {
        put(ball(), 0, 0, 16, 16, x, 374, 13, 13, 1, &realm(k).colour);
        text(x + 16, 371, std::string(realm(k).name) + " " + std::to_string(lands_of(k)), 0.7f, k == g_campaign.you ? kGold : kPale);
        x += 56;
    }
    const std::string about = !g_note.empty() ? g_note : fight && at == 0 && targets().empty() ? "Not possible: no ready officers next to a rival." : (fight ? kFightRows[static_cast<std::size_t>(at)] : kMenuRows[static_cast<std::size_t>(at)]).about;
    text(246, 394, about, std::min(0.7f, 0.7f * 376 / std::max(1.0f, text_width(about, 0.7f))), g_note.empty() ? kDim : kGold);
}

void draw_kingdoms() {
    window(70, 96, 570, 366);
    text(84, 101, "The kingdoms", 1, kPale);
    const std::string level = levels_of(g_campaign);
    text(556 - text_width(level, 0.74f), 106, level, 0.74f, kDim);
    for (int k = 0; k < kKingdoms; ++k) {
        const Realm &r = realm(k);
        const float y = 132 + static_cast<float>(k) * 76;
        int officers = 0, men = 0;
        for (const Person &p : g_campaign.people) officers += p.lord == k, men += p.lord == k ? p.men : 0;
        if (k == g_campaign.you) chosen_row(76, y, 564, y + 74);
        box(82, y + 3, 136, y + 71, r.colour, 0.45f);
        put(face(r.face), 0, 0, 64, 80, 82, y + 3, 54, 68, lands_of(k) ? 1.0f : 0.4f);
        text(150, y + 4, std::string(r.name) + ", " + r.ruler, 0.88f, k == g_campaign.you ? kGold : kPale);
        if (!lands_of(k)) {
            text(150, y + 28, "Defeated", 0.74f, kDim);
            continue;
        }
        text(150, y + 27, std::to_string(lands_of(k)) + (lands_of(k) == 1 ? " territory, " : " territories, ") + count_of(officers, "officer") + ", " + squads(men), 0.74f, kPale);
        const int with = g_campaign.truce_with[static_cast<std::size_t>(k)];
        text(150, y + 48, std::to_string(g_campaign.gold[static_cast<std::size_t>(k)]) + " gold, people " + std::to_string(mood_of(k)) + "/100" + (with >= 0 ? std::string(", allied with ") + realm(with).name + ": " + count_of(g_campaign.truce_left[static_cast<std::size_t>(k)], "turn") : ""), 0.7f, kDim);
    }
}

constexpr std::size_t kLines = 7;
void draw_news() {
    window(70, 130, 570, 330);
    text_centred(320, 136, winner() >= 0 ? std::string("All territories united") : g_news_title.empty() ? "Turn report" : g_news_title, 1, kPale);
    const auto &news = g_campaign.news;
    for (std::size_t i = 0; i < kLines && g_line + i < news.size(); ++i) {
        const std::string &s = news[g_line + i];
        text(86, 168 + static_cast<float>(i) * 21, s, std::min(0.76f, 0.76f * 468 / std::max(1.0f, text_width(s, 0.76f))), s.find('!') != std::string::npos ? kGold : kPale);  // (a long one smaller, so that it fits)
    }
    if (news.empty()) text_centred(320, 218, "No events", 0.85f, kDim);
}

bool g_hold = false;  // only into g_picture: it comes out of the dark later (show_go_on)
void g_picture_done();
std::string levels_of(const Campaign &c) { return std::string("Battle: ") + kLevel[static_cast<std::size_t>(c.battle_difficulty)].name + "   Campaign: " + kLevel[static_cast<std::size_t>(c.difficulty)].name; }
constexpr int kLevelColumns = 3;  // the battles' difficulty, the campaign's, the squad size
int usual_squad() {
    const int size = static_cast<int>(settings::get().squad_size);
    return size == 3 ? 2 : std::clamp(size, 1, kMostSquads);  // (3 is 20 men, and twice the squads)
}
bool any_campaign() { return std::any_of(g_slots.begin(), g_slots.end(), [](const Campaign &c) { return c.running; }); }

// Before a campaign: New Game and Load Game, the difficulty, the slots.
void draw_outside() {
    box(0, 0, 640, 448, {4, 2, 14}, 0.66f);
    ring(320, 236, 330, 5, {110, 10, 24}), ring(320, 236, 322, 1.5f, {60, 6, 20});
    put(plate(), 0, 0, 248, 56, 168, 26, 304, 69);
    put(g_words, 0, 8 * 32, 160, 32, 192, 30, 256, 59);
    float x = 14;
    box(0, 426, 640, 448, {10, 6, 24}, 0.88f);
    if (g_page == Page::title) {
        static constexpr const char *kNames[] = {"NEW GAME", "LOAD GAME", "BACK"};
        static constexpr const char *kAbout[] = {"Select difficulty, squad size and kingdom.", "Continue a saved campaign.", "To the main menu."};
        for (int i = 0; i < 3; ++i) {
            const float y = 160 + static_cast<float>(i) * 58 + (i == 2 ? 14.0f : 0.0f);
            const bool here = i == g_title_row, can = i != 1 || any_campaign();
            box(198, y - 2, 442, y + 40, here ? kGold : kFrame), box(200, y, 440, y + 38, here ? Colour{70, 52, 6} : Colour{16, 12, 44});
            text_centred(320, y + 6, kNames[i], 1.1f, here ? kGold : can ? kPale : kDim);
        }
        text_centred(320, 372, g_note.empty() ? kAbout[g_title_row] : g_note, 0.8f, g_note.empty() ? kPale : kGold);
        button(x, 427, '+', "Select"), button(x, 427, 'x', "Enter"), button(x, 427, 't', "Main menu");
    } else if (g_page == Page::level) {
        // Columns of five each: the two difficulties, and the men in a squad where the game was built for a choice.
        const int columns = kLevelColumns;
        const float wide = columns == 3 ? 174.0f : 202.0f, left = 320 - wide * static_cast<float>(columns) / 2;
        window(left - 8, 116, 648 - left, 384);
        text_centred(320, 121, "New game", 1, kPale);
        for (int column = 0; column < columns; ++column) {
            const float x0 = left + 4 + static_cast<float>(column) * wide, x1 = x0 + wide - 8;
            const bool here = column == g_level_column;
            text_centred((x0 + x1) / 2, 152, column == 0 ? "Battle" : column == 1 ? "Campaign" : "Squad size", 0.9f, here ? kGold : kPale);
            box(x0, 177, x1, 178.5f, kFrame);
            for (int i = 0; i < kLevels; ++i) {
                const float y = 186 + static_cast<float>(i) * 37;
                const bool chosen = g_levels[static_cast<std::size_t>(column)] == i;
                if (chosen) box(x0, y, x1, y + 33, here ? kGold : kFrame), box(x0 + 1.5f, y + 1.5f, x1 - 1.5f, y + 31.5f, here ? Colour{120, 16, 30} : Colour{40, 10, 24});
                text_centred((x0 + x1) / 2, y + 5, column == 2 ? std::to_string((i + 1) * 10) : std::string(kLevel[static_cast<std::size_t>(i)].name), 0.88f, chosen ? here ? kGold : kPale : kDim);
            }
        }
        button(x, 427, '+', "Select"), button(x, 427, 'x', "Enter"), button(x, 427, 't', "Back");
    } else {
        window(110, 116, 530, 400);
        text_centred(320, 121, g_replacing ? "Select a campaign to overwrite" : "Load game", 1, kPale);
        for (int i = 0; i < kSlots; ++i) {
            const Campaign &c = g_slots[static_cast<std::size_t>(i)];
            const float y = 152 + static_cast<float>(i) * 74;
            const bool here = i == g_slot_row;
            if (here) chosen_row(116, y, 524, y + 72);
            if (!c.running) {
                text(192, y + 24, "Empty", 0.84f, kDim);
                continue;
            }
            const Realm &r = realm(c.you);
            box(122, y + 3, 175, y + 69, r.colour, 0.45f);
            put(face(r.face), 0, 0, 64, 80, 122, y + 3, 53, 66, here ? 1.0f : 0.75f);
            text(192, y + 4, std::string(r.name) + ", " + r.ruler, 0.88f, here ? kGold : kPale);
            const int lands = static_cast<int>(std::count(c.owner.begin(), c.owner.end(), c.you));
            text(192, y + 27, date_of(c.season) + ", " + std::to_string(lands) + (lands == 1 ? " territory" : " territories"), 0.74f, kPale);
            text(192, y + 47, levels_of(c), 0.7f, kDim);
        }
        text_centred(320, 376, !g_note.empty() ? g_note : g_replacing ? "The selected campaign is deleted permanently." : "Saved automatically after every action.", 0.7f, g_note.empty() ? kDim : kGold);
        button(x, 427, '+', "Select"), button(x, 427, 'x', g_replacing ? "Replace" : "Load"), button(x, 427, 't', "Back");
    }
}

// The squads of each territory when a campaign begins, for the pages before one.
const std::array<int, kLands> &at_the_start() {
    static const std::array<int, kLands> men = [] {
        const Campaign now = g_campaign;
        new_campaign(kShu, 1);
        std::array<int, kLands> out{};
        for (int l = 0; l < kLands; ++l) out[static_cast<std::size_t>(l)] = men_in(l) / kSquadMen;
        g_campaign = now;
        return out;
    }();
    return men;
}

void draw() {
    if (!load_art()) {
        g_picture.assign(static_cast<std::size_t>(kWide * kTall), 0xFF100810u);
        text_centred(320, 200, "The game's pictures could not be read.", 1, kPale);
        set_screen(g_picture.data(), kFine);
        return;
    }
    g_picture.resize(static_cast<std::size_t>(kWide * kTall));
    std::array<int, kLands> owners = g_campaign.owner, men{};
    for (int i = 0; i < kLands; ++i) men[static_cast<std::size_t>(i)] = men_in(i) / kSquadMen;
    const bool outside = g_page == Page::choose || g_page == Page::title || g_page == Page::level || g_page == Page::slots;
    const int lit = g_page == Page::choose ? g_kingdom : -1;
    if (outside)
        for (std::size_t i = 0; i < kLands; ++i) owners[i] = kTerritories[i].owner, men[i] = at_the_start()[i];
    if (g_board.empty() || owners != g_board_owner || men != g_board_men || lit != g_board_lit) {
        draw_map(owners, men, lit);
        g_board = g_picture, g_board_owner = owners, g_board_men = men, g_board_lit = lit;
    } else g_picture = g_board;

    if (g_words.pixels.empty()) g_words = menu_picture(8);
    const bool strategy = g_page == Page::council || g_page == Page::policy || g_page == Page::realms || (g_page == Page::tactics && !g_taking) || (g_page == Page::people && g_list == List::delegate)
                          || (g_page == Page::news && !g_news_title.empty());
    const bool phase = strategy || g_page == Page::menu || g_page == Page::fight;
    if (outside && g_page != Page::choose) {
        draw_outside();
        g_picture_done();
        return;
    }
    // The sign, with the menu's own word.
    put(plate(), 0, 0, 248, 56, 6, 4, 205, 46);
    put(g_words, 0, 8 * 32, 160, 32, 22, 6, 172, 40);

    if (phase) draw_phase(g_page == Page::fight, strategy);
    else if (g_page != Page::choose) {
        // Where a march can go, and the chosen place in the game's yellow glow.
        if (g_page == Page::target)
            for (int i = 0; i < kLands; ++i)
                if (owner_of(i) == g_campaign.you && can_march(g_from, i, static_cast<int>(g_who.size()))) {
                    const Spot s = place_of(i), a = place_of(g_from);
                    line(a.x, a.y, s.x, s.y, i == g_at ? 3.4f : 1.4f, i == g_at ? kGold : kPale, i == g_at ? 0.95f : 0.5f);
                    ring(s.x, s.y, 8.5f, 1.6f, kPale, 0.9f);
                }
        if (g_page == Page::orders && g_errand == Errand::invade)
            for (const int i : targets()) {
                const Spot s = place_of(i);
                ring(s.x, s.y, 8.5f, 1.6f, kPale, 0.9f);
                if (i != g_at) continue;
                for (const int p : invaders(g_campaign.you, i)) {
                    const Spot a = place_of(person(p).land);
                    line(a.x, a.y, s.x, s.y, 3.0f, kGold, 0.95f);
                }
            }
        const Spot s = place_of(g_at);
        put_light(glow(), s.x - 26, s.y - 26, 52, 52);
        ring(s.x, s.y, 8.5f, 2.2f, kGold);
        if (g_page == Page::target) {
            const Spot a = place_of(g_from);
            ring(a.x, a.y, 8.5f, 2.2f, realm(g_campaign.you).colour);
        }
        put(ball(), 0, 0, 16, 16, s.x - 6, s.y - 6, 12, 12, 1, &realm(owner_of(g_at)).colour);
        if (g_page == Page::place)
            for (int i = 0; i < kLands; ++i)
                if (can_be_for(i)) {
                    const Spot p = place_of(i);
                    ring(p.x, p.y, 8.5f, 1.6f, kPale, 0.9f);
                }
        // The date, what everyone has, and what the ruler has to spend.
        const bool plain = g_page == Page::orders || g_page == Page::target || g_page == Page::place;
        window(396, 8, 632, plain ? 74.0f : 54.0f);
        if (plain) {
            const int with = g_campaign.truce_with[static_cast<std::size_t>(g_campaign.you)];
            text(405, 52, "People: " + std::to_string(mood_of(g_campaign.you)) + (with >= 0 ? "" : "/100"), 0.68f, g_campaign.mood[static_cast<std::size_t>(g_campaign.you)] < 25 ? Colour{235, 90, 90} : kPale);
            if (with >= 0) {
                const std::string truce = std::string("Allied: ") + realm(with).name + ", " + count_of(g_campaign.truce_left[static_cast<std::size_t>(g_campaign.you)], "turn");
                text(626 - text_width(truce, 0.68f), 52, truce, 0.68f, kPale);
            }
        }
        text(405, 31, count_of(g_campaign.orders, "order"), 0.72f, g_campaign.orders ? kGold : kDim);
        const std::string purse_now = std::to_string(gold()) + " gold (+" + std::to_string(income_of(g_campaign.you)) + ")";
        text(626 - text_width(purse_now, 0.72f), 31, purse_now, 0.72f, kGold);
        text_in(405, 11, date(), 0.76f, 140, kPale);
        float x = 552;
        for (int k = 0; k < kKingdoms; ++k) {
            put(ball(), 0, 0, 16, 16, x, 15, 12, 12, 1, &realm(k).colour);
            text(x + 13, 12, std::to_string(lands_of(k)), 0.7f, k == g_campaign.you ? kGold : kPale);
            x += 27;
        }
        draw_panel(g_at);
    } else draw_kingdom(g_kingdom);
    if (g_page == Page::council) draw_council();
    else if (g_page == Page::policy) draw_policies();
    else if (g_page == Page::people) draw_people();
    else if (g_page == Page::seconds) draw_seconds();
    else if (g_page == Page::tactics) draw_tactics();
    else if (g_page == Page::fusion) draw_fusion();
    else if (g_page == Page::summary) draw_summary();
    else if (g_page == Page::captives) draw_captive();
    else if (g_page == Page::realms) draw_realms();
    else if (g_page == Page::offer) draw_offer();
    else if (g_page == Page::kingdoms) draw_kingdoms();
    else if (!g_note.empty() && !phase) {
        const float w = text_width(g_note, 0.8f) / 2 + 12;
        window(215 - w, 392, 215 + w, 416);
        text_centred(215, 394, g_note, 0.8f, kPale);
    }
    if (g_page == Page::news) draw_news();
    if (g_page == Page::battle) draw_battle();
    // What the buttons do, along the foot.
    box(0, 426, 640, 448, {10, 6, 24}, 0.88f);
    float x = 14;
    switch (g_page) {
    case Page::choose: button(x, 427, '+', "Select"), button(x, 427, 'x', "Begin"), button(x, 427, 't', "Back"); break;
    case Page::orders: button(x, 427, '+', "Select"), button(x, 427, 'x', g_errand == Errand::invade ? "Invade" : g_errand == Errand::station ? "Choose" : "Officers");
        if (g_errand == Errand::look) button(x, 427, 'q', "Kingdoms");
        button(x, 427, 't', "Back");
        break;
    case Page::menu: button(x, 427, '+', "Select"), button(x, 427, 'x', "Enter"), button(x, 427, 't', "Quit"); break;
    case Page::fight: button(x, 427, '+', "Select"), button(x, 427, 'x', "Enter"), button(x, 427, 't', "Back to strategy"); break;
    case Page::kingdoms: button(x, 427, 't', "Back"); break;
    case Page::council: button(x, 427, '+', "Select"), button(x, 427, 'x', g_row == 4 ? "Policies" : "Agree"), button(x, 427, 't', "Back"); break;
    case Page::policy: button(x, 427, '+', "Select"), button(x, 427, 'x', "Order it"), button(x, 427, 't', "Back"); break;
    case Page::people:
        if (g_list != List::look) button(x, 427, '+', "Select");
        if (g_list == List::march) button(x, 427, 'x', "Select"), button(x, 427, 'S', "Where to");
        else if (g_list == List::invade || g_list == List::defend) button(x, 427, 'x', "Select"), button(x, 427, 'S', "Next");
        else if (g_list == List::second) button(x, 427, 'x', "Choose");
        else if (g_list == List::delegate) button(x, 427, 'x', "Choose");
        else if (g_list == List::policy) button(x, 427, 'x', kPolicyInfo[static_cast<std::size_t>(g_policy)].name);
        else if (g_list == List::lead) button(x, 427, 'x', "Choose");
        button(x, 427, 't', "Back");
        break;
    case Page::seconds: {
        const Seconds &s = g_seconds;
        const bool none = std::all_of(s.under.begin(), s.under.end(), [](const auto &u) { return u[0] < 0 && u[1] < 0; });
        button(x, 427, '+', "Select"), button(x, 427, 'x', s.under[static_cast<std::size_t>(s.row)][static_cast<std::size_t>(s.column)] < 0 ? "Choose" : "Remove");
        button(x, 427, 'q', none ? "Fill all" : "Clear all"), button(x, 427, 'S', s.defends ? "Defend" : "Invade"), button(x, 427, 't', "Back");
        break;
    }
    case Page::realms: button(x, 427, '+', "Select"), button(x, 427, 'x', "Ask"), button(x, 427, 't', "Back"); break;
    case Page::offer: button(x, 427, 'x', "Accept"), button(x, 427, 't', "Refuse"); break;
    case Page::captives:
        if (g_captive_said.empty()) button(x, 427, 'x', "Hire"), button(x, 427, 't', "Release");
        else button(x, 427, 'x', "Continue");
        break;
    case Page::summary: button(x, 427, 'x', "Continue"), button(x, 427, '+', g_report.side ? "Our army" : "The enemy's army");
        if (const int pages = summary_pages(); pages > 1) button(x, 427, 'q', "Page " + std::to_string(g_report.page + 1) + " of " + std::to_string(pages));
        break;
    case Page::fusion: button(x, 427, '+', "Select"), button(x, 427, 'x', "Select"), button(x, 427, 'S', "Fuse"), button(x, 427, 'q', "Use the found one"), button(x, 427, 't', "Keep yours"); break;
    case Page::tactics:
        button(x, 427, '+', "Select");
        if (g_taking) button(x, 427, 'x', "Select"), button(x, 427, 'S', "To battle");
        else button(x, 427, 'x', "Store");
        button(x, 427, 't', "Back");
        break;
    case Page::place: button(x, 427, '+', "Select"), button(x, 427, 'x', kPolicyInfo[static_cast<std::size_t>(g_policy)].name), button(x, 427, 't', "Back"); break;
    case Page::target: button(x, 427, '+', "Select"), button(x, 427, 'x', "Send " + squads(men_of(g_who))), button(x, 427, 't', "Back"); break;
    case Page::news: button(x, 427, 'x', g_line + kLines < g_campaign.news.size() ? "More" : "Continue"); break;
    case Page::battle:
        button(x, 427, 'x', owner_of(g_attack.from) == g_campaign.you ? "Lead the attack" : "Lead the defence"), button(x, 427, 'o', "Leave it to the officers");
        if (owner_of(g_attack.from) == g_campaign.you) button(x, 427, 't', "Back");
        break;
    default: break;
    }
    g_picture_done();
}

void g_picture_done() {
    if (!g_hold) set_screen(g_picture.data(), kFine);
    static const char *shots = std::getenv("PS2_EMP_SHOTS");  // a folder: every screen, at full detail
    if (!shots) return;
    static int number = 0;
    char path[512];
    std::snprintf(path, sizeof path, "%s/%03d.ppm", shots, number++);
    if (std::FILE *f = std::fopen(path, "wb")) {
        std::fprintf(f, "P6\n%d %d\n255\n", kWide, kTall);
        for (const std::uint32_t p : g_picture) std::fwrite(&p, 1, 3, f);
        std::fclose(f);
    }
}

// --- the buttons ---

bool g_open = false;
std::uint64_t g_seen = 0;  // the frame the menu last asked
std::uint64_t g_turned = 0;

void close() {
    g_open = false;
    set_screen(nullptr);
}

// --- between the pages ---
//
// Into the mode, out of it, to a battle and back, and from season to season the screen goes dark, shows what comes
// next, and gets light again. The steps run one after another, a frame at a time; a button goes to the end of one.
struct Step {
    enum Kind { cover, card, reveal, uncover, act } kind;
    int frames = 0;
    std::string big, small;
    std::function<void()> what;
};
std::vector<Step> g_show;
int g_show_at = 0;
bool g_over_menu = false;  // the game's own menu is what gets dark

void draw_card(const Step &s, float light, float open) {
    g_picture.assign(static_cast<std::size_t>(kWide * kTall), 0xFF000000u);
    box(320 - 250 * open, 224, 320 + 250 * open, 225.6f, kFrame), box(320 - 180 * open, 282, 320 + 180 * open, 283, kFrame);
    put(plate(), 0, 0, 248, 56, 196, 142, 248, 56);
    if (g_words.pixels.empty()) g_words = menu_picture(8);
    put(g_words, 0, 8 * 32, 160, 32, 216, 145, 208, 48);
    text_centred(320, 232, s.big, 1.5f, kPale);
    text_centred(320, 292, s.small, 0.9f, kGold);
    show_dimmed(g_picture, light);
}

// True while there is something to show; then the buttons wait.
bool show_go_on(bool skip) {
    // PS2_EMP_TIME=1: how long the pictures of each step took, and how far apart they came (tests).
    static const bool timed = std::getenv("PS2_EMP_TIME") != nullptr;
    static std::chrono::steady_clock::time_point before;
    if (timed && !g_show.empty()) {
        const auto now = std::chrono::steady_clock::now();
        std::fprintf(stderr, "[time] step %d frame %d: %.1f ms since the last\n", static_cast<int>(g_show.front().kind), g_show_at, std::chrono::duration<double, std::milli>(now - before).count());
        before = now;
    }
    while (!g_show.empty()) {
        Step &s = g_show.front();
        const float part = s.frames > 0 ? std::min(1.0f, static_cast<float>(g_show_at) / static_cast<float>(s.frames)) : 1.0f;
        const bool over = g_show_at >= s.frames || (skip && s.kind == Step::card);
        switch (s.kind) {
        case Step::cover:
            if (g_over_menu) {
                g_picture.assign(static_cast<std::size_t>(kWide * kTall), static_cast<std::uint32_t>(part * 255) << 24);
                set_screen(g_picture.data(), kFine);
            } else show_dimmed(g_picture, 1 - part);
            break;
        case Step::card: draw_card(s, std::min({1.0f, part * 5, (1 - part) * 5}), std::min(1.0f, part * 2.5f)); break;
        case Step::reveal:
            if (g_show_at == 0) g_hold = true, draw(), g_hold = false;
            if (over) set_screen(g_picture.data(), kFine);
            else show_dimmed(g_picture, part);
            break;
        case Step::uncover:
            g_picture.assign(static_cast<std::size_t>(kWide * kTall), static_cast<std::uint32_t>((1 - part) * 255) << 24);
            if (over) set_screen(nullptr);
            else set_screen(g_picture.data(), kFine);
            break;
        case Step::act: break;
        }
        ++g_show_at;
        if (!over) return true;
        const std::function<void()> what = s.what;
        g_show.erase(g_show.begin()), g_show_at = 0;
        if (what) what();
        if (!g_show.empty() && g_show.front().kind != Step::act) return true;
    }
    return false;
}
void show(std::vector<Step> steps) { g_show = std::move(steps), g_show_at = 0; }
std::string who_rules() { return std::string(realm(g_campaign.you).ruler) + " of " + realm(g_campaign.you).name; }
void leave_mode() {
    show({{Step::cover, 18, {}, {}, {}}, {Step::uncover, 22, {}, {}, [] { close(); }}});
}
// New Game and Load Game. A campaign that was being played is on the disk.
void look_at_slots() {
    for (int i = 0; i < kSlots; ++i) {
        g_slots[static_cast<std::size_t>(i)] = {};
        read_campaign(i, g_slots[static_cast<std::size_t>(i)]);
    }
}
void to_title() {
    g_campaign.running = false;
    look_at_slots();
    g_page = Page::title, g_title_row = any_campaign() ? 1 : 0;
}

// After everything the player decides (never from a test battle).
void save() {
    if (std::getenv("PS2_EMP_BATTLE") || !g_campaign.running) return;
    const bool attacked = (g_page == Page::battle || (g_page == Page::people && g_list == List::lead) || (g_page == Page::tactics && g_taking) || (g_seconds.defends && (g_page == Page::seconds || (g_page == Page::people && (g_list == List::defend || g_list == List::second))))) && owner_of(g_attack.from) != g_campaign.you;
    save_campaign(attacked ? &g_attack : nullptr);
}

// The next weapon that was found; false: none left.
bool next_found() {
    if (g_campaign.found.empty()) return false;
    g_fusion = {};
    g_fusion.found = g_campaign.found.front();
    g_fusion.own = own_weapon(weapon_id(g_fusion.found));
    if (weapon_id(g_fusion.own) >= kWeapons) {  // (he has none like it after all)
        keep_weapon(g_fusion.found);
        g_campaign.found.erase(g_campaign.found.begin());
        return next_found();
    }
    // His own stay; of the found one's, what makes his stronger or has a place.
    g_fusion.in[0].fill(true);
    for (std::size_t i = 0; i < 5; ++i) {
        g_fusion.in[1][i] = effect(g_fusion.found, static_cast<int>(i)) != kNoEffect;
        if (places_needed() > 5) g_fusion.in[1][i] = false;
    }
    if (effect(g_fusion.found, 0) == kNoEffect) g_fusion.side = 0;
    g_page = Page::fusion;
    return true;
}

void go_on();
// A battle is over (or was called off before it began): back on the map, with what came of it.
void battle_over() {
    const Battle b = g_battle;
    end_battle();
    g_battle = {};
    if (!b.fought) {
        g_attack = b.march;
        g_page = Page::battle;
        return;  // (saved before it was entered)
    }
    // Out of time, the one who defends has held. Whoever leaves has lost.
    const bool won = (b.verdict & 4) || (b.verdict == 0x10 && !b.attacking);
    std::fprintf(stderr, "[emp] the battle is over: %s; %d and %d squads came back\n", won ? "won" : "lost", b.returned[0], b.returned[1]);
    const int foe = owner_of(b.attacking ? b.march.to : b.march.from);
    // What everybody has left goes home with him.
    for (int side = 0; side < 2; ++side)
        for (Battle::Leader l : b.army[side]) {
            if (l.under >= 0) continue;  // (a sub general's squads were not there)
            const int began = g_campaign.people[static_cast<std::size_t>(l.person)].men;
            if (won == (side == 1)) l.men = std::min(l.men, began * 7 / 10);
            l.men = std::min(l.men, max_men(l.person));  // (a beaten army runs: three in ten are lost at least)
            g_campaign.people[static_cast<std::size_t>(l.person)].men = (l.men + kSquadMen / 2) / kSquadMen * kSquadMen;
            std::fprintf(stderr, "[emp]   %s: %d men left%s\n", person_name(who_of(l.person)).c_str(), l.men, l.fell ? ", beaten" : "");
        }
    for (int side = 0; side < 2; ++side)
        for (const Tactic t : b.used[side]) {
            int &left = g_campaign.tactics[static_cast<std::size_t>(side ? foe : g_campaign.you)][static_cast<std::size_t>(t)];
            left = std::max(0, left - 1);
        }
    // Points for everybody: for being there, for winning, and for what he and his men have beaten.
    g_report = {};
    g_report.battle = b, g_report.won = won, g_report.what = b.field.name;
    for (std::size_t side = 0; side < 2; ++side)
        for (const Battle::Leader &l : b.army[side]) {
            int got = 50 + (won == (side == 0) ? 100 : 0) + l.squads * 10 + l.officers * 80;
            if (side == 0 && l.person == b.player) got += std::min(200, b.kills);
            if (l.fell) got /= 2;
            g_report.before[side].push_back(rank_of(l.person)), g_report.points[side].push_back(got);
            g_campaign.people[static_cast<std::size_t>(l.person)].points += got;
            std::fprintf(stderr, "[emp]   %s: %d squads, %d officers, %d points, rank %d\n", person_name(who_of(l.person)).c_str(), l.squads, l.officers, got, rank_of(l.person));
        }
    // Of the losers those who were beaten may be captured: every second of theirs, every third of ours.
    const int winner_of_it = won ? g_campaign.you : foe;
    static const bool all = std::getenv("PS2_EMP_CAPTIVES") != nullptr;  // (tests)
    for (const Battle::Leader &l : b.army[won ? 1 : 0])
        if ((l.fell || all) && !ruler(l.person) && person(l.person).lord >= 0 && (all || roll(won ? 50 : 33))) capture(winner_of_it, l.person);
    settle(b.march, won == b.attacking, true);
    g_at = b.march.to;
    g_captive_said.clear();
    if (b.attacking) g_campaign.fighting = 2;
    g_page = Page::summary;
    save();
}

// PS2_EMP_BATTLE=<territory>[,<field>[,d]]: straight into a battle for it (d: as the defender), for tests.
bool test_battle() {
    static const char *spec = std::getenv("PS2_EMP_BATTLE");
    if (!spec) return false;
    const int to = std::atoi(spec) % kLands;
    const std::string rest = spec;
    const Territory &t = territory(to);
    const bool defend = rest.find('d') != std::string::npos, second = rest.find(",1") != std::string::npos && t.second.stage >= 0;
    int from = 0;
    while (!linked(from, to)) ++from;
    if (t.owner == territory(from).owner)
        for (int i = 0; i < kLands; ++i)
            if (linked(i, to) && territory(i).owner != t.owner) from = i;
    new_campaign(defend ? t.owner : territory(from).owner, 1);
    if (owner_of(from) == t.owner) {  // (nobody's neighbour: somebody of another kingdom comes from there)
        const int other = (t.owner + 1) % kKingdoms;
        g_campaign.owner[static_cast<std::size_t>(from)] = other, g_campaign.you = defend ? t.owner : other;
        for (Person &p : g_campaign.people)
            if (p.land == from) p = {};
        for (int i = 0; i < 3; ++i) g_campaign.people[static_cast<std::size_t>(other * kPerKingdom + 5 + i * 3)].land = from;
    }
    // PS2_EMP_LEVEL=<0 to 4>: the battles' difficulty.
    if (const char *level = std::getenv("PS2_EMP_LEVEL")) g_campaign.battle_difficulty = std::clamp(std::atoi(level), 0, kLevels - 1);
    // PS2_EMP_SQUAD=<1 to 5>: the men in a squad, in tens.
    g_campaign.squad = usual_squad();
    if (const char *size = std::getenv("PS2_EMP_SQUAD")) g_campaign.squad = std::clamp(std::atoi(size), 1, kMostSquads);
    // PS2_EMP_POINTS=<points>: everybody has so many.
    if (const char *points = std::getenv("PS2_EMP_POINTS"))
        for (Person &p : g_campaign.people) p.points = std::atoi(points);
    // PS2_EMP_PLAY=<n>: the nth of those who fight; PS2_EMP_MEN=<men>: everybody has so many; PS2_EMP_FULL=1: six on each side.
    // (PS2_EMP_FULL=<n>: so many on each side, 1 = six; PS2_EMP_TURN=<n>: as if it were that turn)
    if (const char *turn = std::getenv("PS2_EMP_TURN")) g_campaign.season = std::max(0, std::atoi(turn) - 1);
    const int full = std::getenv("PS2_EMP_FULL") && std::atoi(std::getenv("PS2_EMP_FULL")) > 1 ? std::atoi(std::getenv("PS2_EMP_FULL")) : 6;
    if (std::getenv("PS2_EMP_FULL"))
        for (int i = 0, a = 0, b = 0; i < kPersons; ++i) {
            Person &p = g_campaign.people[static_cast<std::size_t>(i)];
            const bool attacker = i / kPerKingdom == owner_of(from), defender = i / kPerKingdom == owner_of(to);
            const int third = 3 - owner_of(from) - owner_of(to);  // (more than a kingdom has: some of the third)
            if (i / kPerKingdom == third && full > kPerKingdom) p = i % 2 ? Person{owner_of(from), from, 20, 0, 0, false} : Person{owner_of(to), to, 20, 0, 0, false};
            if (i / kPerKingdom == third && i % kPerKingdom >= 2 * (full - kPerKingdom)) p = {};
            if (attacker || defender) p = attacker ? a++ < full ? Person{owner_of(from), from, 20, 0, 0, false} : Person{} : b++ < full ? Person{owner_of(to), to, 20, 0, 0, false} : Person{};
        }
    if (const char *men = std::getenv("PS2_EMP_MEN"))
        for (Person &p : g_campaign.people)
            if (p.lord >= 0) p.men = std::atoi(men);
    const char *play = std::getenv("PS2_EMP_PLAY");
    begin_battle({from, to, people_in(from)}, second ? t.second : t.field);
    // PS2_EMP_TACTICS=<ours>[/<theirs>], a digit each: what both sides take along.
    if (const char *t = std::getenv("PS2_EMP_TACTICS"))
        for (int side = 0; *t; ++t) {
            if (*t == '/') side = 1;
            else if (*t >= '0' && *t <= '9') g_battle.tactics[side].push_back(static_cast<Tactic>(*t - '0'));
        }
    const std::vector<int> mine = mains_of(g_battle.march, defend);
    g_battle.player = mine[static_cast<std::size_t>(play ? std::atoi(play) : 0) % mine.size()];
    return true;
}

// The nearest place that way; on the target page only those a march can go to.
int neighbour(int from, float dx, float dy) {
    const Spot a = place_of(from);
    int best = from;
    float least = 1e9f;
    for (int i = 0; i < kLands; ++i) {
        if (i == from || (g_page == Page::target && i != g_from && (owner_of(i) != g_campaign.you || !can_march(g_from, i, static_cast<int>(g_who.size())))) || (g_page == Page::place && !can_be_for(i))
            || (g_page == Page::orders && g_errand == Errand::invade && invaders(g_campaign.you, i).empty()) || (g_page == Page::orders && g_errand == Errand::station && owner_of(i) != g_campaign.you)) continue;
        const Spot b = place_of(i);
        const float along = (b.x - a.x) * dx + (b.y - a.y) * dy, off = std::abs((b.x - a.x) * dy - (b.y - a.y) * dx);
        if (along <= 1 || off > along * 2.2f) continue;
        if (const float far = along + off * 1.8f; far < least) least = far, best = i;
    }
    return best;
}

int home(int k) {
    int best = 0;
    for (int i = 0; i < kLands; ++i)
        if (owner_of(i) == k && (owner_of(best) != k || men_in(i) > men_in(best))) best = i;
    return best;
}

// The next thing after a battle, or after the others have moved: an attack on you, or the new season.
void to_news();
void go_on() {
    if (!g_campaign.captives.empty()) {
        g_page = Page::captives, g_captive_said.clear();
        return;
    }
    if (next_found()) return;
    if (g_campaign.offer >= 0) {
        g_page = Page::offer;
        return;
    }
    auto &attacks = g_campaign.attacks;
    while (!attacks.empty()) {
        March m = attacks.front();
        attacks.erase(attacks.begin());
        // (the land may have changed hands since, and people have moved)
        std::erase_if(m.who, [&](int p) { return person(p).land < 0 || person(p).lord != owner_of(m.from) || owner_of(person(p).land) != person(p).lord; });
        if (owner_of(m.from) == g_campaign.you || owner_of(m.to) != g_campaign.you || m.who.empty()) continue;
        if (people_in(m.to).empty()) {  // nobody is left to defend it
            march(m);
            continue;
        }
        arrange(m);
        g_attack = m, g_at = m.to, g_side = 0;
        g_page = Page::battle;
        return;
    }
    if (g_campaign.season_ends) next_season(), g_new_season = true;
    to_news();
}

void to_news() {
    g_news_title.clear();
    g_page = Page::news;
    g_line = 0;
}

// The orders page at the start of a season, or of a campaign that was read from the disk.
void to_orders() {
    if (owner_of(g_at) != g_campaign.you) g_at = home(g_campaign.you);
    g_menu_row = g_campaign.orders ? 0 : static_cast<int>(kMenuRows.size()) - 1, g_fight_row = 0, g_row = 0;
    g_page = g_campaign.fighting ? Page::fight : Page::menu;  // (a turn begins with the whole menu, not in the council)
}
// The season's card, then its council.
void season_begins() {
    to_orders();
    show({{Step::cover, 14, {}, {}, {}}, {Step::card, 80, date(), count_of(g_campaign.orders, "order") + " for " + who_rules(), {}}, {Step::reveal, 18, {}, {}, {}}});
}

void begin_campaign() {
    static const char *seed = std::getenv("PS2_EMP_SEED");  // (the same luck every time, for tests)
    new_campaign(g_kingdom, seed ? static_cast<std::uint32_t>(std::atoi(seed)) : static_cast<std::uint32_t>(frame_count()), g_levels[1], g_levels[0], g_levels[2] + 1);
    g_at = home(g_kingdom), g_side = 0, g_new_season = false;
    season_begins();
}
// From the strategy menu back to New Game and Load Game.
void quit_campaign() {
    show({{Step::cover, 16, {}, {}, [] { to_title(); }}, {Step::reveal, 18, {}, {}, {}}});
}

// Our half of the season is over: the others move.
void others_move() {
    g_campaign.fighting = 2;
    end_season();
    g_campaign.season_ends = true;
    go_on();
}
// Back on the menu a page belongs to.
void to_menu(int row) { g_page = Page::menu, g_menu_row = row; }

void open_list(List what, const std::vector<int> &who) {
    g_list = what, g_people = who, g_row = 0;
    g_goes.assign(who.size(), false);
    for (std::size_t i = 0; i < who.size(); ++i) g_goes[i] = what == List::invade || what == List::defend ? i < static_cast<std::size_t>(kMostLead) : what == List::march && !person(who[i]).marched && !person(who[i]).moved;
    g_page = Page::people;
}

bool is_under(int p) {
    return std::any_of(g_seconds.under.begin(), g_seconds.under.end(), [&](const auto &u) { return u[0] == p || u[1] == p; });
}
// Those who are left and nobody's sub generals yet.
std::vector<int> left_over() {
    std::vector<int> out = g_seconds.pool;
    std::erase_if(out, is_under);
    return out;
}
void fill_seconds() {
    for (std::size_t k = 0; k < kMostUnder; ++k)
        for (auto &u : g_seconds.under)
            if (const std::vector<int> left = left_over(); u[k] < 0 && !left.empty()) u[k] = left.front();
}
// The officers are chosen (g_who); everyone else of g_people could be a sub general. What was chosen before stays, where it still can.
void open_seconds(bool defends) {
    Seconds now;
    now.defends = defends, now.mains = g_who;
    for (const int p : g_people)
        if (std::find(g_who.begin(), g_who.end(), p) == g_who.end()) now.pool.push_back(p);
    std::stable_sort(now.pool.begin(), now.pool.end(), [](int a, int b) { return rank_of(a) > rank_of(b); });  // (they come without squads)
    now.under.assign(now.mains.size(), {-1, -1});
    bool any = false;
    for (std::size_t i = 0; i < now.mains.size(); ++i)
        for (std::size_t k = 0; k < kMostUnder; ++k) {
            const int p = main_of(g_attack, now.mains[i]) >= 0 ? -1 : [&] {
                std::size_t n = 0;
                for (const auto &[one, main] : g_attack.under)
                    if (main == now.mains[i] && std::find(now.pool.begin(), now.pool.end(), one) != now.pool.end() && n++ == k) return one;
                return -1;
            }();
            now.under[i][k] = p, any = any || p >= 0;
        }
    g_seconds = now;
    if (!any) fill_seconds();
    g_page = Page::seconds;
}
// And they are chosen too: who fights.
void seconds_chosen() {
    const Seconds &s = g_seconds;
    std::vector<int> all = s.mains;
    std::erase_if(g_attack.under, [&](const auto &u) { return std::find(s.mains.begin(), s.mains.end(), u.first) != s.mains.end() || std::find(s.pool.begin(), s.pool.end(), u.first) != s.pool.end(); });
    for (std::size_t i = 0; i < s.mains.size(); ++i)
        for (const int p : s.under[i])
            if (p >= 0) all.push_back(p), g_attack.under.push_back({p, s.mains[i]});
    (s.defends ? g_attack.stay : g_attack.who) = all;
    arrange(g_attack);
    if (s.defends) open_list(List::lead, mains_of(g_attack, true));
    else g_side = 0, g_page = Page::battle;
}

// Off to the battle that was decided on, with the officer and the tactics that were chosen.
void to_battle() {
    const Territory &t = territory(g_attack.to);
    save();
    begin_battle(g_attack, g_side && t.second.stage >= 0 ? t.second : t.field);
    g_battle.player = g_play;
    g_battle.tactics[0] = g_taken;
    const bool attacks = owner_of(g_attack.from) != g_campaign.you;
    g_battle.tactics[1] = choose_tactics(attacks ? owner_of(g_attack.from) : owner_of(g_attack.to), attacks);
}

// An order has been spent.
void order_given(const std::string &what) {
    --g_campaign.orders;
    call_council();
    g_note = g_campaign.said.empty() ? what : g_campaign.said;  // (what came of it, where that was not certain)
    g_campaign.said.clear();
    if (g_campaign.orders) g_page = Page::council;
    else to_menu(static_cast<int>(kMenuRows.size()) - 1);  // (nothing left but to proceed)
    g_row = 0;
}

// What a press does; the answer is the sound (-1: none).
int press(std::uint64_t pressed, std::uint64_t held) {
    enum { kMove = 1, kTurnBack = 4, kDone = 3 };
    g_note.clear();
    const float dx = held & kRight ? 1.0f : held & kLeft ? -1.0f : 0.0f, dy = dx != 0 ? 0.0f : held & kDown ? 1.0f : held & kUp ? -1.0f : 0.0f;
    switch (g_page) {
    case Page::title:
        if (pressed & kTriangle) {
            leave_mode();
            return kTurnBack;
        }
        if (dy != 0) {
            g_title_row = (g_title_row + (dy > 0 ? 1 : 2)) % 3;
            return kMove;
        }
        if (!(pressed & (kCross | kStart))) return -1;
        if (g_title_row == 2) {
            leave_mode();
            return kTurnBack;
        }
        if (g_title_row == 1 && !any_campaign()) {
            g_note = "No saved campaign.";
            return kTurnBack;
        }
        if (g_title_row == 0) g_page = Page::level, g_levels = {kNormal, kNormal, usual_squad() - 1}, g_level_column = 0;
        else {
            g_page = Page::slots, g_replacing = false;
            if (!g_slots[static_cast<std::size_t>(g_slot_row)].running)
                for (int i = kSlots - 1; i >= 0; --i)
                    if (g_slots[static_cast<std::size_t>(i)].running) g_slot_row = i;
        }
        return 2;
    case Page::level:
        if (pressed & kTriangle) {
            g_page = Page::title;
            return kTurnBack;
        }
        if (pressed & kCross) {
            g_page = Page::choose;
            return 2;
        }
        if (dx != 0) {
            g_level_column = (g_level_column + (dx > 0 ? 1 : kLevelColumns - 1)) % kLevelColumns;
            return kMove;
        }
        if (dy == 0) return -1;
        {
            int &level = g_levels[static_cast<std::size_t>(g_level_column)];
            level = (level + (dy > 0 ? 1 : kLevels - 1)) % kLevels;
        }
        return kMove;
    case Page::slots:
        if (pressed & kTriangle) {
            g_page = g_replacing ? Page::choose : Page::title;
            return kTurnBack;
        }
        if (pressed & kCross) {
            if (g_replacing) {
                g_slot = g_slot_row;
                begin_campaign();
                return kDone;
            }
            if (!g_slots[static_cast<std::size_t>(g_slot_row)].running || !load_campaign(g_slot_row)) {
                g_note = "This slot is empty.";
                return kTurnBack;
            }
            g_kingdom = g_campaign.you, g_at = home(g_campaign.you), g_new_season = false;
            if (!g_campaign.captives.empty() || !g_campaign.found.empty() || g_campaign.offer >= 0 || g_campaign.season_ends || !g_campaign.attacks.empty()) go_on();
            else to_orders();
            show({{Step::cover, 18, {}, {}, {}}, {Step::card, 90, date(), who_rules(), {}}, {Step::reveal, 22, {}, {}, {}}});
            return 2;
        }
        if (dy == 0) return -1;
        g_slot_row = (g_slot_row + (dy > 0 ? 1 : kSlots - 1)) % kSlots;
        return kMove;
    case Page::choose:
        if (pressed & kTriangle) {
            g_page = Page::level;
            return kTurnBack;
        }
        if (pressed & kCross) {
            // Into the first empty slot; with none the player says which campaign goes.
            for (int i = 0; i < kSlots; ++i)
                if (!g_slots[static_cast<std::size_t>(i)].running) {
                    g_slot = g_slot_row = i;
                    begin_campaign();
                    return kDone;
                }
            g_page = Page::slots, g_replacing = true;
            return 2;
        }
        if (dx + dy == 0) return -1;
        g_kingdom = (g_kingdom + (dx + dy > 0 ? 1 : kKingdoms - 1)) % kKingdoms;
        return kMove;
    case Page::menu: {
        const int n = static_cast<int>(kMenuRows.size());
        if (pressed & kTriangle) {
            quit_campaign();
            return kTurnBack;
        }
        if (dy != 0) {
            g_menu_row = (g_menu_row + (dy > 0 ? 1 : n - 1)) % n;
            return kMove;
        }
        if (!(pressed & (kCross | kStart))) return -1;
        if (pressed & kStart) g_menu_row = n - 1;
        if (g_menu_row < 3 && !g_campaign.orders) {
            g_note = "No orders left this turn.";
            return kTurnBack;
        }
        g_row = 0;
        switch (g_menu_row) {
        case 0: g_page = Page::council; break;
        case 1: {
            std::vector<int> ours;
            for (int p = 0; p < kPersons; ++p)
                if (person(p).lord == g_campaign.you) ours.push_back(p);
            std::stable_sort(ours.begin(), ours.end(), [](int a, int b) { return rank_of(a) > rank_of(b); });
            open_list(List::delegate, ours);
            break;
        }
        case 2: g_page = Page::policy; break;
        case 3:
        case 4:
            g_errand = g_menu_row == 3 ? Errand::station : Errand::look, g_side = 0;
            if (owner_of(g_at) != g_campaign.you) g_at = home(g_campaign.you);
            g_page = Page::orders;
            break;
        case 5: quit_campaign(); break;
        default:
            g_campaign.fighting = 1;
            g_fight_row = targets().empty() ? static_cast<int>(kFightRows.size()) - 1 : 0;
            g_page = Page::fight;
            break;
        }
        return kDone;
    }
    case Page::fight: {
        const int n = static_cast<int>(kFightRows.size());
        if (pressed & kTriangle) {
            g_campaign.fighting = 0;
            to_menu(static_cast<int>(kMenuRows.size()) - 1);
            return kTurnBack;
        }
        if (dy != 0) {
            g_fight_row = (g_fight_row + (dy > 0 ? 1 : n - 1)) % n;
            return kMove;
        }
        if (!(pressed & kCross)) return -1;
        if (g_fight_row == 0) {
            const std::vector<int> can = targets();
            if (can.empty()) return kTurnBack;
            if (std::find(can.begin(), can.end(), g_at) == can.end()) g_at = can.front();
            g_errand = Errand::invade, g_side = 0;
            g_page = Page::orders;
        } else if (g_fight_row == 1) {
            g_errand = Errand::look, g_side = 0;
            g_page = Page::orders;
        } else others_move();
        return kDone;
    }
    case Page::kingdoms:
        if (!(pressed & (kTriangle | kCross | kSquare))) return -1;
        g_page = Page::orders;
        return kTurnBack;
    case Page::orders:
        if (pressed & kTriangle) {
            if (g_campaign.fighting) g_page = Page::fight;
            else to_menu(g_errand == Errand::station ? 3 : 4);
            return kTurnBack;
        }
        if (g_errand == Errand::look && (pressed & kSquare)) {
            g_page = Page::kingdoms;
            return kDone;
        }
        if (pressed & kCross) {
            if (g_errand == Errand::look) open_list(List::look, people_in(g_at));
            else if (g_errand == Errand::invade) open_list(List::invade, invaders(g_campaign.you, g_at));
            else if (free_in(g_at).empty()) {
                g_note = people_in(g_at).empty() ? "No officers here." : "All officers here already moved this turn.";
                return kTurnBack;
            } else open_list(List::march, people_in(g_at));
            return kDone;
        }
        break;
    case Page::target:
        if (pressed & kTriangle) {
            g_at = g_from, g_page = Page::people;
            return kTurnBack;
        }
        if (pressed & kCross) {
            if (owner_of(g_at) != g_campaign.you || !can_march(g_from, g_at, static_cast<int>(g_who.size()))) return -1;
            march({g_from, g_at, g_who});
            g_note = g_campaign.news.back();
            g_campaign.news.clear();
            g_page = Page::orders;
            return kDone;
        }
        break;
    case Page::council: {
        if (pressed & kTriangle) {
            to_menu(0);
            return kTurnBack;
        }
        if (pressed & kCross) {
            if (g_row == 4) {
                g_page = Page::policy, g_row = 0;
                return kDone;
            }
            const Advice a = g_campaign.council[static_cast<std::size_t>(g_row)];
            if (!can_pay(g_campaign.you, a)) {
                g_note = "Not enough gold for both.";
                return kTurnBack;
            }
            take_advice(g_campaign.you, a);
            order_given(person_name(who_of(a.officer)) + ": both policies done.");
            return kDone;
        }
        if (dy == 0) return -1;
        g_row = (g_row + (dy > 0 ? 1 : 4)) % 5;
        return kMove;
    }
    case Page::policy: {
        if (pressed & kTriangle) {
            to_menu(2);
            return kTurnBack;
        }
        if (pressed & kCross) {
            const Policy p = static_cast<Policy>(g_row);
            const PolicyInfo &info = kPolicyInfo[static_cast<std::size_t>(g_row)];
            int first = -1;  // the first place for it, where the cursor is if it can be there
            for (int i = 0; i < kLands; ++i)
                if (g_policy = p; can_be_for(i) && (first < 0 || i == g_at)) first = i;
            if (gold() < info.gold) g_note = "Not enough gold.";
            else if (info.aim == Aim::all ? !can_do(g_campaign.you, p, -1) : info.aim != Aim::tactic && info.aim != Aim::realm && first < 0) g_note = "Not possible right now.";
            else if (info.aim == Aim::tactic) {
                g_page = Page::tactics, g_taking = false, g_row = 0;
                return kDone;
            } else if (info.aim == Aim::realm) {
                g_page = Page::realms, g_row = 0;
                return kDone;
            } else if (info.aim != Aim::all) {
                g_at = first, g_side = 0;
                g_page = Page::place;
                return kDone;
            } else {
                const std::string said = say_policy(g_campaign.you, p, -1);
                do_policy(g_campaign.you, p, -1);
                order_given(said + ": done.");
                return kDone;
            }
            return kTurnBack;
        }
        if (dy == 0) return -1;
        g_row = (g_row + (dy > 0 ? 1 : kPolicies - 1)) % kPolicies;
        return kMove;
    }
    case Page::place:
        if (pressed & kTriangle) {
            g_page = Page::policy, g_row = static_cast<int>(g_policy);
            return kTurnBack;
        }
        if (pressed & kCross) {
            if (!can_be_for(g_at)) return -1;
            if (const Aim aim = kPolicyInfo[static_cast<std::size_t>(g_policy)].aim; aim == Aim::officer || aim == Aim::foe) {
                open_list(List::policy, people_in(g_at));
                return kDone;
            }
            do_policy(g_campaign.you, g_policy, g_at);
            order_given(say_policy(g_campaign.you, g_policy, g_at) + ": done.");
            return kDone;
        }
        break;
    case Page::people:
        if (pressed & kTriangle) {
            if (g_list == List::delegate) to_menu(1);
            else g_page = g_list == List::policy ? Page::place : g_list == List::lead || g_list == List::defend ? Page::battle : g_list == List::second ? Page::seconds : Page::orders;
            return kTurnBack;
        }
        if (g_list == List::march && (pressed & kStart)) {
            g_who.clear();
            for (std::size_t i = 0; i < g_people.size(); ++i)
                if (g_goes[i]) g_who.push_back(g_people[i]);
            int first = -1;
            for (int i = 0; i < kLands; ++i)
                if (owner_of(i) == g_campaign.you && can_march(g_at, i, static_cast<int>(g_who.size())) && first < 0) first = i;
            if (first < 0 || g_who.empty()) {
                g_note = g_who.empty() ? "Select at least 1 officer." : "No bordering territory of yours has room.";
                return kTurnBack;
            }
            g_from = g_at, g_at = first, g_side = 0;
            g_page = Page::target;
            return kDone;
        }
        if ((g_list == List::invade || g_list == List::defend) && (pressed & kStart)) {
            g_who.clear();
            for (std::size_t i = 0; i < g_people.size(); ++i)
                if (g_goes[i]) g_who.push_back(g_people[i]);
            if (g_who.empty()) {
                g_note = "Select at least 1 officer.";
                return kTurnBack;
            }
            if (g_list == List::defend) {
                open_seconds(true);
                if (g_seconds.pool.empty()) seconds_chosen();
                return kDone;
            }
            const March m{person(g_who.front()).land, g_at, g_who};
            if (people_in(g_at).empty()) {  // nobody defends it: it falls at once
                march(m);
                g_campaign.fighting = 2;
                go_on();
                return kDone;
            }
            if (g_attack.to != m.to || g_attack.from != m.from) g_attack.under.clear();
            g_attack.from = m.from, g_attack.to = m.to, g_attack.who = m.who, g_attack.stay.clear();
            open_seconds(false);
            if (g_seconds.pool.empty()) seconds_chosen();
            return kDone;
        }
        if ((pressed & kCross) && g_list != List::look && !g_people.empty()) {
            const int who = g_people[static_cast<std::size_t>(g_row)];
            if (g_list == List::delegate) {
                g_campaign.news = delegate(who);
                to_news();
                g_news_title = "The orders of " + person_name(who_of(who));
                return kDone;
            }
            if (g_list == List::second) {
                Seconds &s = g_seconds;
                s.under[static_cast<std::size_t>(s.row)][static_cast<std::size_t>(s.column)] = who;
                g_page = Page::seconds;
                return kDone;
            }
            if (g_list == List::invade || g_list == List::defend) {
                if (!g_goes[static_cast<std::size_t>(g_row)] && std::count(g_goes.begin(), g_goes.end(), true) >= kMostLead) {
                    g_note = "Max " + std::to_string(kMostLead) + " officers.";
                    return kTurnBack;
                }
                g_goes[static_cast<std::size_t>(g_row)] = !g_goes[static_cast<std::size_t>(g_row)];
                return kMove;
            }
            if (g_list == List::march) {
                if (person(who).marched || person(who).moved) return kTurnBack;
                g_goes[static_cast<std::size_t>(g_row)] = !g_goes[static_cast<std::size_t>(g_row)];
                return kMove;
            }
            if (g_list == List::policy) {
                if (!can_do(g_campaign.you, g_policy, who)) {
                    g_note = g_policy == Policy::persuade ? "Cannot be persuaded." : "Already at maximum.";
                    return kTurnBack;
                }
                const std::string said = say_policy(g_campaign.you, g_policy, who);
                do_policy(g_campaign.you, g_policy, who);
                order_given(said + ": done.");
                return kDone;
            }
            g_play = who, g_taken.clear();
            g_taking = true;
            if (!tactics_shown().empty()) {
                g_page = Page::tactics, g_row = 0;
                return kDone;
            }
            show({{Step::cover, 24, {}, {}, [] { to_battle(); }}});
            return 2;
        }
        if (dy == 0 || g_people.empty() || g_list == List::look) return -1;
        g_row = (g_row + (dy > 0 ? 1 : static_cast<int>(g_people.size()) - 1)) % static_cast<int>(g_people.size());
        return kMove;
    case Page::seconds: {
        Seconds &s = g_seconds;
        int &at = s.under[static_cast<std::size_t>(s.row)][static_cast<std::size_t>(s.column)];
        if (pressed & kTriangle) {
            const std::vector<int> mains = s.mains;
            if (s.defends) open_list(List::defend, people_in(g_attack.to));
            else open_list(List::invade, invaders(g_campaign.you, g_at));
            for (std::size_t i = 0; i < g_people.size(); ++i) g_goes[i] = std::find(mains.begin(), mains.end(), g_people[i]) != mains.end();
            return kTurnBack;
        }
        if (pressed & kStart) {
            seconds_chosen();
            return kDone;
        }
        if (pressed & kSquare) {
            if (std::all_of(s.under.begin(), s.under.end(), [](const auto &u) { return u[0] < 0 && u[1] < 0; })) fill_seconds();
            else std::fill(s.under.begin(), s.under.end(), std::array<int, kMostUnder>{-1, -1});
            return kMove;
        }
        if (pressed & kCross) {
            if (at >= 0) at = -1;
            else if (const std::vector<int> left = left_over(); !left.empty()) open_list(List::second, left);
            else {
                g_note = "No officers left.";
                return kTurnBack;
            }
            return kDone;
        }
        if (dx != 0) s.column ^= 1;
        else if (dy != 0) s.row = (s.row + (dy > 0 ? 1 : static_cast<int>(s.mains.size()) - 1)) % static_cast<int>(s.mains.size());
        else return -1;
        return kMove;
    }
    case Page::tactics: {
        const std::vector<Tactic> list = tactics_shown();
        if (pressed & kTriangle) {
            if (g_taking) open_list(List::lead, mains_of(g_attack, owner_of(g_attack.from) != g_campaign.you));
            else g_page = Page::policy, g_row = static_cast<int>(Policy::prepare);
            return kTurnBack;
        }
        if (g_taking && (pressed & kStart)) {
            show({{Step::cover, 24, {}, {}, [] { to_battle(); }}});
            return 2;
        }
        if (pressed & kCross) {
            const Tactic t = list[static_cast<std::size_t>(g_row)];
            if (g_taking) {
                if (const auto at = std::find(g_taken.begin(), g_taken.end(), t); at != g_taken.end()) g_taken.erase(at);
                else if (g_taken.size() < kTakeAlong) g_taken.push_back(t);
                else {
                    g_note = "Max 2 tactics.";
                    return kTurnBack;
                }
                return kMove;
            }
            if (gold() < cost_of(Policy::prepare, g_row)) g_note = "Not enough gold.";
            else if (!can_do(g_campaign.you, Policy::prepare, g_row)) g_note = "Max 3 of each.";
            else {
                do_policy(g_campaign.you, Policy::prepare, g_row);
                order_given(std::string(kTacticInfo[static_cast<std::size_t>(t)].name) + " stored.");
                return kDone;
            }
            return kTurnBack;
        }
        if (dy == 0) return -1;
        g_row = (g_row + (dy > 0 ? 1 : static_cast<int>(list.size()) - 1)) % static_cast<int>(list.size());
        return kMove;
    }
    case Page::realms: {
        const std::vector<int> list = rivals();
        if ((pressed & kTriangle) || list.empty()) {
            g_page = Page::policy, g_row = static_cast<int>(Policy::truce);
            return kTurnBack;
        }
        const int r = list[static_cast<std::size_t>(g_row) % list.size()];
        if (pressed & kCross) {
            if (!can_do(g_campaign.you, Policy::truce, r)) {
                g_note = list.size() < 2 ? "No alliances with only 2 kingdoms left." : "One side already has an alliance.";
                return kTurnBack;
            }
            do_policy(g_campaign.you, Policy::truce, r);
            order_given("");
            return kDone;
        }
        if (dy == 0) return -1;
        g_row = (g_row + (dy > 0 ? 1 : static_cast<int>(list.size()) - 1)) % static_cast<int>(list.size());
        return kMove;
    }
    case Page::offer:
        if (!(pressed & (kCross | kTriangle))) return -1;
        answer_offer((pressed & kCross) != 0);
        go_on();
        return kDone;
    case Page::captives: {
        if (g_campaign.captives.empty()) {
            go_on();
            return kDone;
        }
        const std::string who = person_name(who_of(g_campaign.captives.front().person));
        if (!g_captive_said.empty()) {
            if (!(pressed & (kCross | kStart | kTriangle))) return -1;
            g_campaign.captives.erase(g_campaign.captives.begin());
            go_on();
            return kDone;
        }
        if (pressed & kCross) {
            if (place_for(g_campaign.you, -1) < 0) return kTurnBack;
            const bool ours = hire_captive();
            g_captive_said = ours ? who + " joins in " + territory(person(g_campaign.captives.front().person).land).name + "." : who + " refuses: now a free officer.";
            return ours ? 2 : kTurnBack;
        }
        if (pressed & kTriangle) {
            free_captive();
            g_captive_said = who + " released. People +3.";
            return kDone;
        }
        return -1;
    }
    case Page::summary:
        if (pressed & (kCross | kStart)) {
            go_on();
            return kDone;
        }
        if ((pressed & kSquare) && summary_pages() > 1) {
            g_report.page = (g_report.page + 1) % summary_pages();
            return kMove;
        }
        if (dx + dy == 0) return -1;
        g_report.side ^= 1, g_report.page = 0;
        return kMove;
    case Page::fusion: {
        const auto done = [&](const Weapon *keep) {
            if (keep) keep_weapon(*keep);
            g_campaign.found.erase(g_campaign.found.begin());
            go_on();
            return kDone;
        };
        if (pressed & kTriangle) return done(nullptr);
        if (pressed & kSquare) return done(&g_fusion.found);
        if (pressed & kStart) {
            if (places_needed() > 5) {
                g_note = "Max 5 effects: remove some.";
                return kTurnBack;
            }
            const Weapon out = fused();
            return done(&out);
        }
        const auto there = [&](int side, int row) { return effect(side ? g_fusion.found : g_fusion.own, row) != kNoEffect; };
        if ((pressed & kCross) && there(g_fusion.side, g_fusion.row)) {
            bool &in = g_fusion.in[static_cast<std::size_t>(g_fusion.side)][static_cast<std::size_t>(g_fusion.row)];
            in = !in;
            if (places_needed() > 5) {
                in = false;
                g_note = "Max 5 effects: remove one first.";
                return kTurnBack;
            }
            return kMove;
        }
        if (dx != 0) {
            const int other = 1 - g_fusion.side;
            int row = g_fusion.row;
            while (row >= 0 && !there(other, row)) --row;
            if (row < 0) return -1;
            g_fusion.side = other, g_fusion.row = row;
            return kMove;
        }
        if (dy == 0 || !there(g_fusion.side, g_fusion.row)) return -1;
        do g_fusion.row = (g_fusion.row + (dy > 0 ? 1 : 4)) % 5;
        while (!there(g_fusion.side, g_fusion.row));
        return kMove;
    }
    case Page::news:
        if (!(pressed & (kCross | kStart | kTriangle))) return -1;
        if (g_line + kLines < g_campaign.news.size()) {
            g_line += kLines;
            return kMove;
        }
        g_campaign.news.clear();
        if (winner() >= 0 || lands_of(g_campaign.you) == 0) {
            if (winner() < 0) g_note = "Your last territory has fallen.";
            const std::string said = winner() >= 0 ? realm(winner()).name + std::string(" has united the land.") : g_note;
            forget_campaign();
            to_title();
            g_note = said;
        } else if (!g_news_title.empty()) to_menu(static_cast<int>(kMenuRows.size()) - 1);
        else if (g_new_season) g_new_season = false, season_begins();
        else if (g_campaign.fighting) others_move();
        else to_orders();
        return kDone;
    case Page::battle: {
        const bool mine = owner_of(g_attack.from) == g_campaign.you;
        if ((pressed & kTriangle) && mine) {
            open_list(List::invade, invaders(g_campaign.you, g_attack.to));
            const std::vector<int> mains = mains_of(g_attack, false);
            for (std::size_t i = 0; i < g_people.size(); ++i) g_goes[i] = std::find(mains.begin(), mains.end(), g_people[i]) != mains.end();
            return kTurnBack;
        }
        if (pressed & kCircle) {
            if (mine) g_campaign.fighting = 2;
            march(g_attack);
            go_on();
            return kDone;
        }
        if (pressed & kCross) {
            if (const std::vector<int> all = people_in(g_attack.to); !mine && all.size() > 1) {
                g_seconds.defends = true;
                const std::vector<int> mains = mains_of(g_attack, true);
                open_list(List::defend, all);
                for (std::size_t i = 0; i < all.size(); ++i) g_goes[i] = std::find(mains.begin(), mains.end(), all[i]) != mains.end();
            } else open_list(List::lead, mains_of(g_attack, !mine));
            return kDone;
        }
        return -1;
    }
    }
    if (dx + dy == 0) return -1;
    const int to = neighbour(g_at, dx, dy);
    if (to == g_at) return -1;
    g_at = to, g_side = 0;
    return kMove;
}

void dump() {
    static const char *folder = std::getenv("PS2_EMP_DUMP"), *when = std::getenv("PS2_EMP_DUMP_AT");
    if (!folder || !when) return;
    const std::string list = std::string(",") + when + ",", now = "," + std::to_string(frame_count()) + ",";
    if (list.find(now) == std::string::npos) return;
    if (std::FILE *f = std::fopen((std::string(folder) + "/" + std::to_string(frame_count()) + ".ram").c_str(), "wb")) {
        std::fwrite(g_ram, 1, 0x08000000u, f);
        std::fclose(f);
        std::fprintf(stderr, "[emp] memory of frame %llu written\n", static_cast<unsigned long long>(frame_count()));
    }
}

}  // namespace

void step() {
    dump();
    watch_battle();
    if (g_open && frame_count() > g_seen + 60 && g_battle.phase == Battle::none) g_show.clear(), close();  // (a saved state loaded while the screen was open)
}

bool on_break(Cpu &c, std::uint32_t pc) {
    if (pc == kPicturesBreak) {
        c.r[18].d[0] = c.r[2].d[0];
        if (ld32(kOriginalLoaded)) write_menu_pictures(c.r[2].w[0]);
        return true;
    }
    if (pc != kInputBreak) return battle_break(c, pc);
    if (g_battle.phase == Battle::leaving) {  // the menu's own way out: it has been left alone long enough
        g_seen = frame_count();
        st64(kPressed, 0);
        st64(kHeld, 0);
        st32(kIdle, 0x400);
        c.r[2].d[0] = 0;
        return true;
    }
    if (g_battle.phase != Battle::none) {
        battle_over();
        g_open = true, g_words = {};
        show({{Step::card, 1, {}, {}, {}}, {Step::reveal, 26, {}, {}, {}}});
    }
    const std::uint64_t pressed = ld64(kPressed);
    g_seen = frame_count();
    const std::uint64_t held = ld64(kAgain);  // (a direction comes again while it is held, at the game's own pace)
    const bool chosen = (pressed & (kCross | kStart)) && ld32(kKinds + 4 * c.r[16].w[0]) == kEmpires && ld32(kOriginalLoaded);
    if (!g_show.empty()) {
        if (show_go_on((pressed & (kCross | kStart)) != 0) || g_battle.phase == Battle::leaving) {
            if (g_battle.phase == Battle::leaving) g_open = false;  // (it stays dark until the battle shows)
        }
        st64(kPressed, 0);
        st64(kHeld, 0);
        st32(kIdle, 0);
    } else if (g_open || chosen) {
        if (!g_open) {
            sound(c, 2);
            g_open = true;
            g_words = {};
            if (!std::getenv("PS2_EMP_BATTLE")) to_title();
            if (test_battle()) g_open = false;
            else {  // the menu goes dark, the mode says its name, and the first page comes up
                load_art();
                g_over_menu = true;
                show({{Step::cover, 28, {}, {}, [] { g_over_menu = false; }}, {Step::card, 130, "The Three Kingdoms", "One land, three rulers", {}}, {Step::reveal, 28, {}, {}, {}}});
            }
        } else if (pressed || (held & (kUp | kDown | kLeft | kRight))) {
            const int id = press(pressed, held);
            if (id == 3 && g_battle.phase == Battle::none) save();  // (3: something was decided)
            if (id >= 0) sound(c, static_cast<std::uint32_t>(id));
            if (g_battle.phase == Battle::leaving) g_open = false;  // (the screen stays up until the officers are shown)
            else if (g_open && g_show.empty()) draw();
        } else if (frame_count() / 240 != g_turned) {  // a territory with two battlefields shows them in turn
            g_turned = frame_count() / 240;
            if ((g_page == Page::orders || g_page == Page::target) && territory(g_at).second.stage >= 0) g_side ^= 1, draw();
        }
        st64(kPressed, 0);
        st64(kHeld, 0);
        st32(kIdle, 0);  // (the menu goes back to the title when it is left alone)
    }
    c.r[2].d[0] = ld64(kPressed);
    return true;
}

}  // namespace ps2::empires
