#pragma once

// Empires Mode: what its parts share.
//   dw3_empires.cpp         opening it from the menu, the buttons, what is on the screen
//   dw3_empires_rules.cpp   the campaign: territories, gold and orders, marches, the other rulers
//   dw3_empires_save.cpp    the campaign on the disk
//   dw3_empires_weapons.cpp the weapons of a campaign, and those that are found
//   dw3_empires_battle.cpp  from a march to a battle of the game: armies, deployment, gates, the result
//   dw3_empires_map.cpp     the map of China
//   dw3_empires_canvas.cpp  drawing: shapes, pictures and text
//   dw3_empires_panels.cpp  windows, buttons and headings out of the game's own menu pictures
//   dw3_empires_art.cpp     the game's own pictures, from the player's disc
//   dw3_empires_menu.cpp    its ball on the main menu
#include <array>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

namespace ps2 { struct Cpu; }

namespace ps2::empires {

// --- drawing. Places and sizes are in a 640 x 448 screen; the picture is kFine times that. ---

constexpr int kFine = 3, kWide = 640 * kFine, kTall = 448 * kFine;
struct Colour { int r, g, b; };

extern std::vector<std::uint32_t> g_picture;  // kWide x kTall, RGBA

// Many threads together: what is drawn after draw_later() comes into g_picture with draw_now(), which says whether it
// had to. Pictures (Image) given to put() must stay until then.
void draw_later();
bool draw_now();
void box(float x0, float y0, float x1, float y1, Colour c, float alpha = 1);
void disc(float x, float y, float radius, Colour c, float alpha = 1);
void ring(float x, float y, float radius, float thick, Colour c, float alpha = 1);
void line(float x0, float y0, float x1, float y1, float thick, Colour c, float alpha = 1);
// The game's font; size 1 is its own (a line of 24). An edge of another colour goes around it if edge > 0.
float text_width(const std::string &s, float size);
void text(float x, float y, const std::string &s, float size, Colour c, float edge = 0, Colour around = {0, 0, 0});
void text_centred(float x, float y, const std::string &s, float size, Colour c, float edge = 0, Colour around = {0, 0, 0});

// A piece (u, v, w, h) of a picture at (x, y), dw x dh big. With a colour, the picture only gives light and shade.
struct Image { int w = 0, h = 0; std::vector<std::uint32_t> pixels; };
void put(const Image &from, float u, float v, float w, float h, float x, float y, float dw, float dh, float alpha = 1, const Colour *colour = nullptr);
// The same as light: added to what is there.
void put_light(const Image &from, float x, float y, float w, float h);

// --- panels in the manner of the game's menus (dw3_empires_panels.cpp) ---

void sign(float x, float y, float w, float h);  // EMPIRES in its frame
void window(float x0, float y0, float x1, float y1);
void chosen_row(float x0, float y0, float x1, float y1);
void field(float x0, float y0, float x1, float y1, bool lit);
void menu_button(float y, float right, float tall, const std::string &name, bool lit, Colour c);
void tick_box(float x, float y, bool on, bool can = true);
void wall_behind();
void foot(float top, float bottom);
void button(float &x, float y, char which, const std::string &what);  // x o t q + L R S(TART) s(ELECT)
void buttons_in(float x, float y, const std::string &all);
// Headings in the menus' capitals (size 1: 13 high, y their top); anything else than A to Z in the game's font.
float label_width(const std::string &s, float size);
float word_cover(const std::string &word, float x, float y);  // 0 to 1, x and y at size 1
void label(float x, float y, const std::string &s, float size, Colour c);
void label_centred(float x, float y, const std::string &s, float size, Colour c);

// --- the game's pictures ---

bool load_art();
const Image &wall();                   // the wall behind the menus, 640 x 448
const Image &frames();                 // red frames, among other things
const Image &lights();                 // yellow light for the chosen one, for several kinds of frames
const Image &letter_sheet();           // the alphabet of the data base
const Image &big_buttons();            // its buttons, 320 x 64 each
const Image &big_light();              // for one of those
const Image &map_picture();            // China, 480 x 448
const Image &plate();                  // the sign at the top, 248 x 56, without words
const Image &ball();                   // a place on the map, 16 x 16
const Image &glow();                   // around the chosen one, 64 x 64
const Image &stage_names(int stage);   // 304 wide, rows of 48
int stage_name_row(int stage);
const Image &force_names();            // 184 wide, rows of 32
const Image &stage_picture(int stage); // 256 x 128, in its red frame
const Image &face(int officer);        // 64 x 80, by the game's number of the officer
const Image &face_in(int number, int kingdom);  // the same; those the generic officers share (49 to 51) in the kingdom's colour
const Image &button_picture(int number);  // 24 x 24: 0 circle, 1 cross, 2 triangle, 3 square, 4 to 6, 9 and 10 the others, 7 L1, 8 R1, 11 L2, 12 R2
bool write_tactics_word();            // into the pause menu's sheet of words; false: it is not there yet

// --- the land ---

enum Kingdom : int { kWei, kShu, kWu, kKingdoms };
struct Realm { const char *name, *ruler; Colour colour; int face, forces; };  // the ruler's number, and the row of "... Forces"
extern const std::array<Realm, kKingdoms> kRealms;

// A battlefield: the game's own number of the stage (the order of its table of names at 0x252810).
struct Field { int stage; const char *name; int year; int attacker; };  // attacker: which side of the stage came to take it (0 = the one named first)
struct Territory {
    const char *name, *today;     // today's place
    float east, north;            // degrees, where the battle was
    Field field, second;          // second.stage < 0: only one
    int owner;                    // at the start
    int men;                      // the same, in hundreds
    float label_x, label_y;       // the name, from the place; label_side: -1 to its left, 0 centred, 1 to its right
    int label_side;
};
constexpr int kLands = 17;
extern const std::array<Territory, kLands> kTerritories;
bool linked(int a, int b);
// On the screen.
struct Spot { float x, y; };
Spot place_of(int land);

// The land in the kingdoms' colours, the roads, and the places with their names. lit: only this kingdom's land stands out.
void show_dimmed(const std::vector<std::uint32_t> &picture, float light);  // on the screen, 0 black to 1
// The land as draw_map makes it (`from`), smaller, into g_picture.
void put_small(const std::vector<std::uint32_t> &from, float x, float y, float w);
void draw_map(const std::array<int, kLands> &owner, const std::array<int, kLands> &men, int lit = -1);

// --- the campaign ---

// The officers. Soldiers belong to them: where an officer goes his men go, on the map and in battle.
// Each kingdom's 28 have the numbers from 28 * the kingdom on; the first ten have a figure and a portrait.
struct Person {
    int lord = -1, land = -1;     // -1: in nobody's service, and can be found
    int men = 0, drill = 0;       // drill 0 to kMostSkill
    int points = 0;               // earned in battles; they make his rank
    bool marched = false;         // has fought this season
    int thanks = 0;               // how often the player has let him go
    bool moved = false;           // has been stationed elsewhere this season
};
constexpr int kPerKingdom = 28, kPersons = kPerKingdom * kKingdoms;
// A SQUAD is ten men in the rules (Person::men), whatever its size on the field; everything the player reads is in squads.
constexpr int kSquadMen = 10, kMostSquad = 10, kMostMen = kMostSquad * kSquadMen;
constexpr int kMostHere = 30, kMostSkill = 5;  // a territory's officers
// In a battle each side has up to ten officers (UNIT INFO has ten rows), and each of those up to two others as his sub generals.
constexpr int kMostLead = 10, kMostUnder = 2;
static_assert(kMostHere == kMostLead * (1 + kMostUnder));
// RANK, as the game has it for officers (0x253B50, 0x2004C0): from 16 to 1, and after that MAX. Everybody starts at 16 and
// rises by the points he earns where he fights; he is stronger for it, with his men, and has more squads: two at
// rank 16, one more for every second rank, ten at MAX.
// In the rules a rank counts the other way round, from 1 to kMostRank; rank_name is what the player reads.
constexpr int kMostRank = 17;
inline std::string rank_name(int rank) { return rank >= kMostRank ? "MAX" : std::to_string(kMostRank - rank); }
inline int squads_at(int rank) { return 2 + (rank - 1) / 2; }
static_assert(2 + (kMostRank - 1) / 2 == kMostSquad);
int points_for(int rank);        // to reach it
int rank_with(int points);
int rank_of(int person);
int max_men(int person);         // his rank's squads
std::string squads(int men);     // "3 squads"
struct Stats { int life, musou, attack, defence; };
constexpr Stats kARank{8, 7, 5, 5};  // what each adds
inline bool famous(int p) { return p % kPerKingdom < 10; }
inline bool ruler(int p) { return p % kPerKingdom == 0; }

// What an order can do. The council offers them in pairs, two for one order.
enum class Policy : int { trade, recruit, muster, drill, fortify, prepare, search, persuade, relief, levy, truce, provoke, none };
enum class Aim { all, land, officer, tactic, foe, realm };  // foe: another ruler's officer; realm: another ruler
constexpr int kPolicies = 12;
struct PolicyInfo { const char *name, *effect; int gold; Aim aim; };
extern const std::array<PolicyInfo, kPolicies> kPolicyInfo;
// TACTICS are prepared with an order, kept, and two of them go into a battle. Those before kFirstAtStart
// are used from the pause menu, the others work from the start.
enum class Tactic : int { rally, dishearten, fire, reserves, poison, march, gates, longer, shorter, scouts };  // gates: sabotage, since nobody holds gates
constexpr int kTactics = 10, kFirstAtStart = 6, kMostTactics = 3, kTakeAlong = 2;
struct TacticInfo { const char *name, *effect; int gold; };
extern const std::array<TacticInfo, kTactics> kTacticInfo;
inline bool at_start(Tactic t) { return static_cast<int>(t) >= kFirstAtStart; }
struct Advice { int officer = 0; std::array<Policy, 2> what{Policy::none, Policy::none}; std::array<int, 2> aim{-1, -1}; };  // aim: a territory or an officer

// who: everybody who goes, sub generals too. stay: who defends, as the player chose (empty: all who are there).
// under: sub generals of both sides, and whose.
struct March { int from = 0, to = 0; std::vector<int> who; std::vector<int> stay{}; std::vector<std::pair<int, int>> under{}; };

// The game's own record of a weapon: five effects (what, how much), and its number.
constexpr int kWeapons = 171, kNoEffect = 0x28, kPlayable = 41;
using Weapon = std::array<std::uint8_t, 24>;

// DIFFICULTY is chosen with a new campaign and stays. There are two, each of five levels: the battles', which is
// the game's own, and the campaign's, which is what the other rulers get on the map.
struct Level {
    const char *name;
    float income, men;            // the others' gold a season, and their men at the start
    int gold, eager, favour;      // ours at the start; how much more they want our land; how much more willing officers are to come to us
};
constexpr int kLevels = 5, kNormal = 2, kMostSquads = 5;
extern const std::array<Level, kLevels> kLevel;

struct Campaign {
    bool running = false;
    int difficulty = kNormal, battle_difficulty = kNormal, squad = 1;  // squad: men in one, in tens (1 to kMostSquads)
    int you = kShu, season = 0;   // seasons since spring 208
    std::array<Person, kPersons> people{};
    std::array<int, kLands> owner{}, walls{};  // walls 0 to kMostSkill
    std::array<int, kKingdoms> gold{};
    std::array<std::array<int, kTactics>, kKingdoms> tactics{};  // how many of each are prepared
    int orders = 0;                // yours, left this season
    std::array<Advice, 4> council{};
    int fighting = 0;              // the season's second half: 1 to invade or to end the season, 2 the invasion is over
    bool season_ends = false;      // the others have moved; the season turns when their attacks are met
    std::uint32_t luck = 1;
    std::vector<std::string> news;
    std::vector<March> attacks;    // on your land, still to be fought
    struct Captive { int person, lord; };  // whose he was
    std::vector<Captive> captives;  // yours, to decide on
    std::string said;              // what came of the last order
    // MOOD: how the people like their ruler, 0 to 100, 50 at first: gold, recruits, risings and volunteers.
    std::array<int, kKingdoms> mood = [] { std::array<int, kKingdoms> a; a.fill(50); return a; }();
    // A TRUCE is between two of the three; neither has another meanwhile. provoked: which territory a ruler will attack.
    std::array<int, kKingdoms> truce_with{-1, -1, -1}, truce_left{}, provoked{-1, -1, -1};
    int offer = -1;                // who asks the player for a truce
    std::vector<Weapon> weapons;   // found or made in this campaign
    std::vector<Weapon> found;     // to be looked at after the battle
    std::array<int, kPlayable> equipped = [] { std::array<int, kPlayable> a; a.fill(-1); return a; }();  // -1: as in the player's collection
};
extern Campaign g_campaign;

int orders_of(int kingdom);              // a season's
int income_of(int kingdom);
int trade_gain(int kingdom);
bool can_do(int kingdom, Policy what, int aim);  // whatever it costs
bool can_pay(int kingdom, const Advice &a);
int cost_of(Policy what, int aim);
int price(const Advice &a);
// The other rulers' choice for a battle, at most two of what they have prepared.
std::vector<Tactic> choose_tactics(int kingdom, bool attacks);
void do_policy(int kingdom, Policy what, int aim);
void take_advice(int kingdom, const Advice &a);
void call_council();                     // four officers of yours have two ideas each
std::string say_policy(int kingdom, Policy what, int aim);

// Three campaigns on the disk, beside the memory card; g_slot is the one that is played. attack: one that still
// has to be met, or null.
constexpr int kSlots = 3;
extern int g_slot;
void save_campaign(const March *attack);
bool read_campaign(int slot, Campaign &out);  // false: none, or not to be read
bool load_campaign(int slot);
void forget_campaign();

int weapon_id(const Weapon &w);
std::string weapon_name(int id);
int weapon_tier(int id);          // 1 to 5
std::string effect_name(int what);
int effect_quarter(int what);     // of the most it can be; 0: it has no strength
Weapon own_weapon(int id);        // the campaign's, or the collection's
void keep_weapon(const Weapon &w);
void hand_out_weapons(int plays_as);  // before a battle; the other way after it
void take_weapons_back();
void collect_found(bool won);     // when a battle is decided

void new_campaign(int you, std::uint32_t seed, int difficulty = kNormal, int battle_difficulty = kNormal, int squad = 1);
std::vector<int> people_in(int land);          // his territory's officers, the strongest first
int men_in(int land);
int men_of(const std::vector<int> &who);
int main_of(const March &m, int p);                                // whose sub general he is; -1: nobody's
std::vector<int> fighters(const March &m, bool defends);           // one side's, sub generals too
std::vector<int> mains_of(const March &m, bool defends);           // without them, the commander first
void arrange(March &m);                                            // where nobody chose: the ten strongest lead, the others are under them
std::vector<int> ready_in(int land);           // those who have not fought
std::vector<int> free_in(int land);            // those who can be stationed elsewhere
std::vector<int> invaders(int kingdom, int land);  // everybody ready in the territories next to it, the strongest first
std::vector<std::string> delegate(int officer);  // he gives all the orders that are left; what he did
bool can_march(int from, int to, int how_many);
void march(const March &m);       // settles a battle by the numbers; adds to the news
// A battle is over and everybody has the men he has left: who is where now. fought: in the game, where those
// who were beaten have been captured already.
void settle(const March &m, bool taken, bool fought = false);
// Officers change hands. In hundredths: how likely he is to serve a kingdom that has captured him, or to leave his lord for it.
int hire_chance(int kingdom, int person, int lord);
int persuade_chance(int kingdom, int person);
void capture(int kingdom, int person);  // by the player: he decides later; another ruler decides at once
bool roll(int hundredths);
constexpr int kTruceSeasons = 4, kTruceGold = 300;
bool at_peace(int a, int b);            // two kingdoms
int truce_chance(int kingdom, int other);
void make_truce(int a, int b);
void answer_offer(bool yes);
int who_is_provoked(int kingdom, int land);  // from which territory, -1: nobody would come
int recruits_of(int kingdom);           // men for one order
int mood_of(int kingdom);               // 0 to 100
std::string mood_text(int kingdom);     // the number, and what it does
std::string policy_effect(Policy what);  // exactly, with today's numbers
int place_for(int kingdom, int near);   // a territory with room for one more, -1: none
bool hire_captive();                    // the first of them; false: he will not
void free_captive();                    // home, or wherever he likes
void end_season();                // the others move; their attacks on you wait in `attacks`
void next_season();
int lands_of(int kingdom);
int winner();                     // -1: not yet
std::string date();
// How good both armies are at fighting, on every battlefield alike: 0 to 4, one more every 25 turns.
constexpr int kGrades = 5, kGradeTurns = 25;
int grade_of(int season);
std::string date_of(int season);

// --- a battle in the game ---

struct Battle {
    enum Phase { none, leaving, choosing, fighting } phase = none;  // leaving the menu, choosing an officer, from the briefing on
    March march;
    Field field{};
    bool attacking = true;                 // the player attacks (or defends)
    bool fought = false;                   // it got past the briefing
    // Each side's officers (0 = the player's): his squad's number, the squads of his that can still come
    // through the gates, and his men now.
    struct Leader {
        int person, unit, reserve, men;
        bool fell;
        int squads = 0, officers = 0;  // what he and his men have beaten
        int under = -1;                           // a sub general: the unit he is under
    };
    std::vector<Leader> army[2];
    int player = 0, plays_as = 0;          // whom he plays, and the number the game knows him by
    int returned[2]{}, beaten[2]{};        // squads of each side
    std::vector<Tactic> tactics[2], used[2];  // taken along and not used yet; used
    int kills = 0;                         // the player's own
    std::vector<int> new_weapons;          // that he found
    int began[2]{};                        // the men at the start
    float speed[2]{1, 1};                  // of the march
    std::uint32_t march_until[2]{}, fire_until[2]{};  // by the battle's clock, in seconds; fire: on that side
    int verdict = 0;                       // the game's: 1 << 2 won, 3 the commander fell, 0 and 1 a player fell, 4 no time left
};
extern Battle g_battle;
void begin_battle(const March &march, const Field &field);
void end_battle();                         // back on the map
void watch_battle();
bool battle_break(Cpu &c, std::uint32_t pc);
int who_of(int person);  // the game's number of an officer
int face_of(int who);     // which face the game has for him: his own, or the one of his kind of body
std::string person_name(int who);
void call_game(const Cpu &c, std::uint32_t routine, std::initializer_list<std::uint32_t> args);
void sound(const Cpu &c, std::uint32_t id);

}  // namespace ps2::empires
