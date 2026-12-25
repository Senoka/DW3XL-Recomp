// DW3 XL, Empires Mode: the campaign's rules.
//
// SOLDIERS BELONG TO OFFICERS. Every officer lives in a territory with his own men, at most kMostHere to
// a territory; a march is a choice of who goes, and the men each has left after a battle stay his.
//
// A turn is a season. First orders: a few a season, more with more land. An order buys what one of
// the council's officers proposes, two policies at once, or one of your own choice; they cost gold,
// which every territory brings in. Each officer may be stationed in a linked territory of the kingdom's, once.
// Then come the invasions: everybody next to the territory may take part, kMostHere at most, and fights once a season. The player's battles can be fought in the game (dw3_empires_battle.cpp); the
// others are settled here from the numbers, with some luck; the defender has an edge. Who loses his
// territory falls back to the nearest of his own. Then the other kingdoms do the same by the same rules.
//
// OFFICERS CHANGE HANDS. Of those who are beaten and lose some are captured, and so is whoever has nowhere
// left to go; the captor may win him for himself. A ruler gets away as long as he has land. Who serves nobody
// can be searched for, and another ruler's officer near the border persuaded to come over.
//
// THE PEOPLE like a ruler more or less (mood): that makes his gold and his recruits more or fewer; where they are
// angry they rise, where they are happy volunteers come. TWO OF THE THREE can have a truce for four seasons.
#include "dw3_empires.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace ps2::empires {

Campaign g_campaign;

const std::array<Level, kLevels> kLevel{{
    {"Novice", 0.7f, 0.7f, 2000, -3, 15},
    {"Easy", 0.85f, 0.85f, 1500, -1, 8},
    {"Normal", 1.0f, 1.0f, 1000, 0, 0},
    {"Hard", 1.2f, 1.15f, 1000, 1, -5},
    {"Very hard", 1.4f, 1.3f, 800, 2, -10},
}};
static const Level &level_now() { return kLevel[static_cast<std::size_t>(g_campaign.difficulty)]; }

namespace {

constexpr int kCaptured = 25;  // in a hundred, of those who lose where nobody plays

float luck() {  // 0 to 1
    std::uint32_t &l = g_campaign.luck;
    l ^= l << 13, l ^= l >> 17, l ^= l << 5;
    return static_cast<float>(l & 0xFFFF) / 65536.0f;
}

Person &person(int p) { return g_campaign.people[static_cast<std::size_t>(p)]; }
int &owner(int land) { return g_campaign.owner[static_cast<std::size_t>(land)]; }
int &walls(int land) { return g_campaign.walls[static_cast<std::size_t>(land)]; }
int &gold(int k) { return g_campaign.gold[static_cast<std::size_t>(k)]; }
std::string name(int land) { return kTerritories[static_cast<std::size_t>(land)].name; }
std::string realm(int k) { return kRealms[static_cast<std::size_t>(k)].name; }
int room_in(int land) { return kMostHere - static_cast<int>(people_in(land).size()); }

// How much an army is worth, in squads: drill, and good officers of high rank.
// Of more than kMostLead officers the others would be sub generals, whose squads stay at home: what they are worth is themselves.
float strength(std::vector<int> who, std::size_t lead = kMostLead) {
    if (who.size() > lead) std::stable_sort(who.begin(), who.end(), [](int a, int b) { return person(a).men > person(b).men; });
    float sum = 0;
    for (std::size_t i = 0; i < who.size(); ++i) {
        const int p = who[i];
        const float men = i < lead ? static_cast<float>(person(p).men) / kSquadMen : 0.0f;
        sum += men * (1 + 0.06f * static_cast<float>(person(p).drill)) * (1 + 0.02f * static_cast<float>(rank_of(p) - 1)) + (i < lead ? 1.0f : 3.0f) * (famous(p) ? 0.8f : 0.3f) * (1 + 0.1f * static_cast<float>(rank_of(p) - 1));
    }
    return sum;
}
// One side of a battle, as it was arranged.
float strength(const March &m, bool defends) {
    std::vector<int> under = fighters(m, defends);
    std::erase_if(under, [&](int p) { return main_of(m, p) < 0; });
    return (strength(mains_of(m, defends)) + strength(under, 0)) * (defends ? 1 + 0.06f * static_cast<float>(walls(m.to)) : 1.0f);
}
float defence(int land) { return strength(people_in(land)) * (1 + 0.06f * static_cast<float>(walls(land))); }

// Steps to the nearest foreign territory.
int to_front(int from) {
    std::array<int, kLands> far;
    far.fill(99);
    far[static_cast<std::size_t>(from)] = 0;
    for (int step = 0; step < kLands; ++step)
        for (int a = 0; a < kLands; ++a)
            if (far[static_cast<std::size_t>(a)] == step)
                for (int b = 0; b < kLands; ++b)
                    if (linked(a, b)) {
                        if (owner(b) != owner(from)) return step + 1;
                        far[static_cast<std::size_t>(b)] = std::min(far[static_cast<std::size_t>(b)], step + 1);
                    }
    return 99;
}

// The strongest foreign army next to a territory, not counting the one it would attack.
float threat(int land, int but) {
    float most = 0;
    for (int b = 0; b < kLands; ++b)
        if (b != but && linked(land, b) && owner(b) != owner(land) && !at_peace(owner(b), owner(land))) most = std::max(most, strength(people_in(b)));
    return most;
}

// Where each policy would do the most good for a kingdom now, and how much it is wanted.
struct Idea { Policy what; int aim; float want; };
std::vector<Idea> ideas(int k) {
    std::vector<Idea> out;
    const auto offer = [&](Policy what, int aim, float want) {
        if (!can_do(k, what, aim)) return;
        for (Idea &i : out)
            if (i.what == what) {
                if (want > i.want) i.aim = aim, i.want = want;
                return;
            }
        out.push_back({what, aim, want});
    };
    offer(Policy::trade, -1, std::max(0.3f, 2.4f - static_cast<float>(gold(k)) / 450));
    int room = 0;
    for (int l = 0; l < kLands; ++l) {
        if (owner(l) != k) continue;
        const std::vector<int> here = people_in(l);
        const float danger = threat(l, -1), has = strength(here);
        const bool front = danger > 0;
        int lacking = 0;
        offer(Policy::fortify, l, front ? 0.9f + (danger - has) * 0.15f - static_cast<float>(walls(l)) * 0.2f : 0.1f);
        for (const int p : here) {
            const float men = static_cast<float>(person(p).men) / kSquadMen, lacks = static_cast<float>(max_men(p) - person(p).men) / kSquadMen;
            room += person(p).men < max_men(p);
            lacking += person(p).men < max_men(p);
            offer(Policy::recruit, p, (front ? 1.2f : 0.3f) + (danger - has) * 0.12f + (famous(p) ? 0.3f : 0.0f) + (std::min(lacks, 3.0f) - 2) * 0.3f);
            offer(Policy::drill, p, front ? 0.6f + men * 0.12f - static_cast<float>(person(p).drill) * 0.25f : 0.1f);
        }
        offer(Policy::muster, l, (front ? 0.5f : 0.1f) + static_cast<float>(lacking) * 0.25f + (front ? (danger - has) * 0.1f : 0.0f));
    }
    // Tactics: a few in store. Scouts are of no use to another ruler: he has no map to look at.
    int stored = 0;
    for (const int n : g_campaign.tactics[static_cast<std::size_t>(k)]) stored += n;
    const int one = static_cast<int>(luck() * static_cast<float>(k == g_campaign.you ? kTactics : kTactics - 1));
    offer(Policy::prepare, one, 1.5f - 0.35f * static_cast<float>(stored));
    int serving = 0;
    for (const Person &p : g_campaign.people) serving += p.lord == k;
    const float few = 2.6f - static_cast<float>(serving) / std::max(1.0f, static_cast<float>(lands_of(k)));
    int emptiest = -1;
    for (int l = 0; l < kLands; ++l)
        if (owner(l) == k && (emptiest < 0 || people_in(l).size() < people_in(emptiest).size())) emptiest = l;
    offer(Policy::search, emptiest, 0.5f + few * 0.9f);
    const float mood = static_cast<float>(g_campaign.mood[static_cast<std::size_t>(k)]);
    offer(Policy::relief, -1, 1.7f - mood * 0.026f);
    offer(Policy::levy, -1, (mood - 60) * 0.03f + static_cast<float>(room) * 0.08f);
    for (int r = 0; r < kKingdoms; ++r)  // with whoever is stronger, when one is weak
        if (r != k) offer(Policy::truce, r, (lands_of(k) < 5 ? 1.1f : 0.35f) + static_cast<float>(lands_of(r) - lands_of(k)) * 0.12f + static_cast<float>(truce_chance(k, r) - 50) * 0.01f);
    if (k == g_campaign.you)
        for (int l = 0; l < kLands; ++l)
            if (const int from = owner(l) == k ? who_is_provoked(k, l) : -1; from >= 0) offer(Policy::provoke, l, 0.5f + (defence(l) - strength(ready_in(from)) * 1.1f) * 0.08f);
    for (int p = 0; p < kPersons; ++p)
        if (person(p).lord >= 0 && person(p).lord != k && (k == g_campaign.you || person(p).lord != g_campaign.you || !famous(p)))  // (nobody takes your best from you like that)
            offer(Policy::persuade, p, static_cast<float>(persuade_chance(k, p)) * (famous(p) ? 0.036f : 0.022f) + few * 0.3f);
    return out;
}

// An officer's two favourites: what is needed, seen through his own taste, and not what was said already.
Advice advice_of(int k, int officer, std::array<int, kPolicies> &said) {
    std::vector<Idea> list = ideas(k);
    for (Idea &i : list) i.want *= (0.55f + 0.9f * luck()) * std::pow(0.6f, static_cast<float>(said[static_cast<std::size_t>(i.what)]));
    std::sort(list.begin(), list.end(), [](const Idea &a, const Idea &b) { return a.want > b.want; });
    Advice a;
    a.officer = officer;
    for (std::size_t i = 0; i < 2 && i < list.size(); ++i) a.what[i] = list[i].what, a.aim[i] = list[i].aim, ++said[static_cast<std::size_t>(list[i].what)];
    return a;
}

// Four who serve the kingdom, the famous ones first.
std::array<Advice, 4> council_of(int k) {
    std::vector<int> who;
    for (int pass = 0; pass < 2 && who.size() < 4; ++pass)
        for (int p = 0; p < kPersons; ++p)
            if (person(p).lord == k && famous(p) == (pass == 0)) who.push_back(p);
    std::array<Advice, 4> out;
    std::array<int, kPolicies> said{};
    std::size_t at = static_cast<std::size_t>(luck() * static_cast<float>(who.size()));
    for (Advice &a : out) a = advice_of(k, who.empty() ? k * kPerKingdom : who[at++ % who.size()], said);
    return out;
}

// Another kingdom's orders: of what its council says, the best it can pay for.
void give_orders(int k) {
    for (int o = orders_of(k); o > 0; --o) {
        const std::vector<Idea> list = ideas(k);
        const auto want = [&](const Advice &a) {
            float sum = 0;
            for (const Idea &i : list)
                for (const Policy p : a.what) sum += i.what == p ? i.want : 0.0f;
            return sum;
        };
        const std::array<Advice, 4> council = council_of(k);
        const Advice *best = nullptr;
        for (const Advice &a : council)
            if (can_pay(k, a) && (!best || want(a) > want(*best))) best = &a;
        if (best) take_advice(k, *best);
        else do_policy(k, Policy::trade, -1);
    }
}

// Another kingdom's season: orders, moving up, and one invasion if it should succeed.
void rule(int k) {
    give_orders(k);
    const auto attack_with = [&](const March &m) {
        if (owner(m.to) == g_campaign.you && !people_in(m.to).empty()) {  // the player decides how to meet it
            for (const int p : m.who) person(p).marched = true;
            g_campaign.attacks.push_back(m);
        } else march(m);
    };
    // Whoever was provoked goes there with all who are ready, whatever waits for them.
    if (const int to = std::exchange(g_campaign.provoked[static_cast<std::size_t>(k)], -1); to >= 0 && owner(to) != k && !at_peace(k, owner(to))) {
        int from = -1;
        for (int a = 0; a < kLands; ++a)
            if (owner(a) == k && linked(a, to) && men_of(ready_in(a)) >= 2 * kSquadMen && (from < 0 || men_of(ready_in(a)) > men_of(ready_in(from)))) from = a;
        if (from >= 0) attack_with({from, to, ready_in(from)});
    }
    // Up to the front, or beside, where nobody is: before the invasions, and with whoever is left after them.
    const auto move_up = [&] {
        for (int p = 0; p < kPersons; ++p) {
            const int a = person(p).land;
            if (person(p).lord != k || person(p).marched || person(p).moved || a < 0) continue;
            const int here = to_front(a);
            for (int b = 0; b < kLands; ++b)
                if (owner(b) == k && can_march(a, b, 1) && person(p).men > 0 && (to_front(b) < here || (people_in(b).empty() && to_front(b) == 1 && people_in(a).size() > 1))) {
                    march({a, b, {p}});
                    break;
                }
        }
    };
    move_up();
    {
        March best;
        float most = 0.5f;
        for (int b = 0; b < kLands; ++b) {
            if (owner(b) == k || at_peace(k, owner(b)) || (owner(b) == g_campaign.you && g_campaign.offer == k)) continue;
            std::vector<int> go = invaders(k, b);
            // One stays behind in each place where another enemy is near.
            float danger = 0;
            for (int a = 0; a < kLands; ++a) {
                if (owner(a) != k || !linked(a, b)) continue;
                const float near = threat(a, b);
                const std::vector<int> here = people_in(a);
                if (near <= 0 || here.empty()) continue;
                danger = std::max(danger, near);
                if (std::all_of(here.begin(), here.end(), [&](int p) { return std::find(go.begin(), go.end(), p) != go.end(); })) std::erase(go, here.back());
            }
            if (go.size() > kMostHere) go.resize(kMostHere);
            if (go.empty() || men_of(go) < 2 * kSquadMen) continue;
            const float worth = strength(go) - defence(b) - danger * 0.35f + luck() * (4.0f + static_cast<float>(g_campaign.season) * 0.04f)
                                + (owner(b) == g_campaign.you ? static_cast<float>(level_now().eager) : 0.0f) + static_cast<float>(lands_of(owner(b)) - lands_of(k)) * 1.2f;  // (everyone goes for the biggest)
            if (worth > most) most = worth, best = {person(go.front()).land, b, go};
        }
        if (!best.who.empty()) attack_with(best);
    }
    move_up();
}

void leave_service(int p) {
    Person &one = person(p);
    one.lord = one.land = -1, one.men = 0, one.marched = false;
}
void enter_service(int p, int k, int land, int men) {
    Person &one = person(p);
    one.lord = k, one.land = land, one.men = men, one.marched = true;
}

// Falls back to a territory of his own, the nearest with a place for him; with none he is in the victor's hands.
void fall_back(int p, int from, int victor) {
    int best = -1, best_room = 0;
    for (int l = 0; l < kLands; ++l)
        if (l != from && owner(l) == person(p).lord && room_in(l) > 0)
            if (const int worth = room_in(l) + (linked(from, l) ? 10 : 0); worth > best_room) best = l, best_room = worth;
    if (best >= 0) person(p).land = best;
    else capture(victor, p);
}

}  // namespace

std::vector<int> free_in(int land) {
    std::vector<int> out = people_in(land);
    std::erase_if(out, [](int p) { return person(p).marched || person(p).moved; });
    return out;
}
std::vector<int> invaders(int k, int land) {
    std::vector<int> out;
    if (owner(land) == k || at_peace(k, owner(land))) return out;
    for (int a = 0; a < kLands; ++a)
        if (owner(a) == k && linked(a, land))
            for (const int p : ready_in(a)) out.push_back(p);
    std::stable_sort(out.begin(), out.end(), [](int a, int b) { return person(a).men > person(b).men; });
    return out;
}
std::vector<std::string> delegate(int officer) {
    std::vector<std::string> done;
    const int k = g_campaign.you;
    std::array<int, kPolicies> said{};
    for (; g_campaign.orders > 0; --g_campaign.orders) {
        const Advice a = advice_of(k, officer, said);
        std::size_t i = 0;
        while (i < 2 && (a.what[i] == Policy::none || !can_do(k, a.what[i], a.aim[i]) || gold(k) < cost_of(a.what[i], a.aim[i]))) ++i;
        const Policy what = i < 2 ? a.what[i] : Policy::trade;
        const int aim = i < 2 ? a.aim[i] : -1;
        const std::string plan = say_policy(k, what, aim);
        g_campaign.said.clear();
        do_policy(k, what, aim);
        done.push_back(g_campaign.said.empty() ? plan + "." : g_campaign.said);
    }
    g_campaign.said.clear();
    call_council();
    return done;
}

std::vector<int> people_in(int land) {
    std::vector<int> out;
    for (int p = 0; p < kPersons; ++p)
        if (person(p).land == land && person(p).lord >= 0) out.push_back(p);
    std::stable_sort(out.begin(), out.end(), [](int a, int b) { return person(a).men > person(b).men; });
    return out;
}
std::vector<int> ready_in(int land) {
    std::vector<int> out = people_in(land);
    std::erase_if(out, [](int p) { return person(p).marched || person(p).men <= 0; });
    return out;
}
int men_of(const std::vector<int> &who) {
    int sum = 0;
    for (const int p : who) sum += person(p).men;
    return sum;
}
int men_in(int land) { return men_of(people_in(land)); }
std::string squads(int men) { return std::to_string((men + kSquadMen - 1) / kSquadMen) + (men > 0 && men <= kSquadMen ? " squad" : " squads"); }

int points_for(int rank) { return 50 * (rank - 1) * (rank + 2); }  // 200, 500, 900, 1400 ... 20900
int rank_with(int points) {
    int r = 1;
    while (r < kMostRank && points >= points_for(r + 1)) ++r;
    return r;
}
int rank_of(int p) { return rank_with(person(p).points); }
int max_men(int p) { return squads_at(rank_of(p)) * kSquadMen; }
// Whole squads: what is over is one more, as often as it is much.
static int whole(float men) {
    const float n = std::max(0.0f, men) / kSquadMen, all = std::floor(n);
    return (static_cast<int>(all) + (luck() < n - all)) * kSquadMen;
}

void new_campaign(int you, std::uint32_t seed, int difficulty, int battle_difficulty, int squad) {
    g_campaign = {};
    g_campaign.running = true;
    g_campaign.difficulty = difficulty, g_campaign.battle_difficulty = battle_difficulty, g_campaign.squad = squad;
    g_campaign.you = you;
    std::array<std::vector<int>, kKingdoms> lands;
    for (int i = 0; i < kLands; ++i) owner(i) = kTerritories[static_cast<std::size_t>(i)].owner, lands[static_cast<std::size_t>(owner(i))].push_back(i);
    // Twenty-two officers for Wu, more for Wei, which has enemies on every side, and fewer for Shu in its corner; the more important territories, and the ruler's own, get theirs first.
    for (int k = 0; k < kKingdoms; ++k) {
        std::vector<int> &mine = lands[static_cast<std::size_t>(k)];
        std::stable_sort(mine.begin(), mine.end(), [](int a, int b) { return kTerritories[static_cast<std::size_t>(a)].men > kTerritories[static_cast<std::size_t>(b)].men; });
        for (int i = 0; i < (k == kWei ? 23 : k == kShu ? 21 : 22); ++i) person(k * kPerKingdom + i) = {k, mine[static_cast<std::size_t>(i) % mine.size()], i < 10 ? 2 * kSquadMen : kSquadMen, 0, 0, false, 0};
    }
    g_campaign.gold.fill(1000);
    const Level &level = level_now();
    if (you >= 0) gold(you) = level.gold;
    g_campaign.luck = seed * 2654435761u | 1u;
    for (int p = 0; p < kPersons && level.men != 1; ++p)
        if (person(p).lord >= 0 && person(p).lord != you) person(p).men = std::clamp(whole(static_cast<float>(person(p).men) * level.men), kSquadMen, max_men(p));
    g_campaign.orders = orders_of(you);
    call_council();
}

// --- gold and orders ---

// What they do is said in numbers, those of the rules: who changes a rule changes its text.
const std::array<PolicyInfo, kPolicies> kPolicyInfo{{
    {"Trade", "Gain gold: 350 + 25 per territory", 0, Aim::all},
    {"Recruit", "", 300, Aim::officer},  // (policy_effect)
    {"Muster", "+1 squad to each officer in 1 territory", 400, Aim::land},
    {"Drill", "1 officer: +6% HP, attack, defense (5 levels)", 400, Aim::officer},
    {"Fortify", "1 territory: defenders +6% HP, attack, defense (5 levels)", 400, Aim::land},
    {"Tactics", "Store 1 tactic. Max 3 of each, 2 per battle", 0, Aim::tactic},
    {"Search", "+1 free officer with 1 squad", 400, Aim::land},
    {"Persuade", "Take 1 officer from a bordering rival (3-80%)", 500, Aim::foe},
    {"Relief", "People +15 (max 100)", 300, Aim::all},
    {"Levy", "+1 squad to all officers, People -20", 0, Aim::all},
    {"Alliance", "No attacks with 1 rival for 4 turns (5-90%)", 300, Aim::realm},
    {"Provoke", "1 rival attacks your chosen territory this turn", 300, Aim::land},
}};
std::string policy_effect(Policy what) {
    if (what == Policy::recruit) return "+" + squads(recruits_of(g_campaign.you)) + " to 1 officer (max by rank: 2 to 10)";
    return kPolicyInfo[static_cast<std::size_t>(what)].effect;
}

const std::array<TacticInfo, kTactics> kTacticInfo{{
    {"Rally", "+250 morale to your officers (max 900)", 300},
    {"Dishearten", "-250 morale to enemy officers", 300},
    {"Fire", "Distant enemy squads: -12 HP/sec for 30 seconds", 800},
    {"Call reserves", "+1 reserve squad to each officer still fighting", 600},
    {"Poison supplies", "Distant enemy squads: -25% HP", 500},
    {"Forced march", "Your distant squads: 2x speed for 5 minutes", 400},
    {"Sabotage", "Enemy officers: -25% HP at the start", 600},
    {"More time", "+15 minutes to the time limit", 200},
    {"Less time", "-15 minutes to the time limit", 400},
    {"Scouts", "Unit Info shows each enemy officer's target", 100},
}};
int cost_of(Policy what, int aim) {
    if (what == Policy::none) return 0;
    if (what == Policy::prepare) return aim >= 0 && aim < kTactics ? kTacticInfo[static_cast<std::size_t>(aim)].gold : 0;
    return kPolicyInfo[static_cast<std::size_t>(what)].gold;
}

std::vector<Tactic> choose_tactics(int k, bool attacks) {
    std::vector<Tactic> have;
    for (int t = 0; t < kTactics; ++t) {
        const Tactic one = static_cast<Tactic>(t);
        if (one == Tactic::scouts || one == (attacks ? Tactic::shorter : Tactic::longer)) continue;
        if (g_campaign.tactics[static_cast<std::size_t>(k)][static_cast<std::size_t>(t)]) have.push_back(one);
    }
    while (have.size() > kTakeAlong) have.erase(have.begin() + static_cast<std::ptrdiff_t>(luck() * static_cast<float>(have.size())));
    return have;
}

int orders_of(int k) { return std::clamp(2 + (lands_of(k) - 6) / 3, 1, 5); }
// What the people's mood makes of it: 0.7 to 1.3.
static float willing(int k) { return 0.7f + 0.006f * static_cast<float>(g_campaign.mood[static_cast<std::size_t>(k)]); }
static void please(int k, int by) {
    int &mood = g_campaign.mood[static_cast<std::size_t>(k)];
    mood = std::clamp(mood + by, 0, 100);
}
int mood_of(int k) { return g_campaign.mood[static_cast<std::size_t>(k)]; }
std::string mood_text(int k) {
    const int percent = static_cast<int>(std::lround(100 * willing(k))) - 100;
    return std::to_string(mood_of(k)) + "/100 (gold, recruits " + (percent < 0 ? "" : "+") + std::to_string(percent) + "%)";
}
int recruits_of(int k) { return static_cast<int>(std::lround(2 * willing(k))) * kSquadMen; }
int income_of(int k) { return static_cast<int>(std::lround(static_cast<float>(200 + 44 * lands_of(k)) * willing(k) * (k == g_campaign.you ? 1.0f : level_now().income) / 10)) * 10; }

bool at_peace(int a, int b) { return a >= 0 && b >= 0 && a != b && g_campaign.truce_with[static_cast<std::size_t>(a)] == b; }
int truce_chance(int k, int r) {
    if (r < 0 || r >= kKingdoms || r == k || !lands_of(r) || !lands_of(k) || g_campaign.truce_with[static_cast<std::size_t>(k)] >= 0 || g_campaign.truce_with[static_cast<std::size_t>(r)] >= 0) return 0;
    const int third = 3 - k - r;
    if (!lands_of(third)) return 0;  // (the last two fight it out)
    // Better against a third who is the stronger, worse for one who is far ahead; and a loved ruler is believed.
    const int chance = 55 + (lands_of(third) > lands_of(r) ? 20 : -5) + (lands_of(r) < lands_of(k) ? 10 : 0) - (lands_of(k) >= lands_of(r) + 3 && lands_of(k) > lands_of(third) ? 30 : 0) + (g_campaign.mood[static_cast<std::size_t>(k)] - 50) / 5;
    return std::clamp(chance, 5, 90);
}
void make_truce(int a, int b) {
    for (const auto &[x, y] : {std::pair{a, b}, std::pair{b, a}}) g_campaign.truce_with[static_cast<std::size_t>(x)] = y, g_campaign.truce_left[static_cast<std::size_t>(x)] = kTruceSeasons;
    std::erase_if(g_campaign.attacks, [&](const March &m) { return (owner(m.from) == a && owner(m.to) == b) || (owner(m.from) == b && owner(m.to) == a); });
    if (a != g_campaign.you && b != g_campaign.you) g_campaign.news.push_back(realm(a) + " and " + realm(b) + " are allied for 4 turns.");
}
void answer_offer(bool yes) {
    const int r = std::exchange(g_campaign.offer, -1);
    if (r < 0) return;
    if (yes && truce_chance(r, g_campaign.you) > 0) make_truce(r, g_campaign.you), gold(g_campaign.you) = std::min(9999, gold(g_campaign.you) + kTruceGold);
    else gold(r) = std::min(9999, gold(r) + kTruceGold);
}
int who_is_provoked(int k, int land) {
    int from = -1;
    for (int a = 0; a < kLands; ++a) {
        const int r = owner(a);
        if (r == k || !linked(a, land) || at_peace(r, k) || r == g_campaign.you || g_campaign.provoked[static_cast<std::size_t>(r)] >= 0) continue;
        if (const int men = men_of(ready_in(a)); men >= 2 * kSquadMen && (from < 0 || men > men_of(ready_in(from)))) from = a;
    }
    return from;
}
int trade_gain(int k) { return 350 + 25 * lands_of(k); }

bool can_do(int k, Policy what, int aim) {
    const bool land = aim >= 0 && aim < kLands && owner(aim) == k, his = aim >= 0 && aim < kPersons && person(aim).lord == k;
    switch (what) {
    case Policy::trade: return true;
    case Policy::recruit: return his && person(aim).men < max_men(aim);
    case Policy::muster: {
        const std::vector<int> here = land ? people_in(aim) : std::vector<int>{};
        return std::any_of(here.begin(), here.end(), [](int p) { return person(p).men < max_men(p); });
    }
    case Policy::drill: return his && person(aim).drill < kMostSkill;
    case Policy::fortify: return land && walls(aim) < kMostSkill;
    case Policy::prepare: return aim >= 0 && aim < kTactics && g_campaign.tactics[static_cast<std::size_t>(k)][static_cast<std::size_t>(aim)] < kMostTactics;
    case Policy::search: return land && room_in(aim) > 0 && std::any_of(g_campaign.people.begin(), g_campaign.people.end(), [](const Person &p) { return p.lord < 0; });
    case Policy::persuade: return aim >= 0 && aim < kPersons && persuade_chance(k, aim) > 0 && place_for(k, person(aim).land) >= 0;
    case Policy::relief: return g_campaign.mood[static_cast<std::size_t>(k)] < 100;
    case Policy::levy: return g_campaign.mood[static_cast<std::size_t>(k)] >= 20;
    case Policy::truce: return truce_chance(k, aim) > 0 && !(aim == g_campaign.you && g_campaign.offer >= 0) && g_campaign.offer != k;
    case Policy::provoke: return land && who_is_provoked(k, aim) >= 0;
    default: return false;
    }
}

int price(const Advice &a) {
    int sum = 0;
    for (std::size_t i = 0; i < 2; ++i) sum += cost_of(a.what[i], a.aim[i]);
    return sum;
}
// (trade comes first, so its gold can pay for the other half)
bool can_pay(int k, const Advice &a) { return gold(k) + (a.what[0] == Policy::trade || a.what[1] == Policy::trade ? trade_gain(k) : 0) >= price(a); }

void do_policy(int k, Policy what, int aim) {
    if (!can_do(k, what, aim)) return;
    const auto say = [&](const std::string &s) {
        if (k == g_campaign.you) g_campaign.said += (g_campaign.said.empty() ? "" : " ") + s;
    };
    gold(k) = std::max(0, gold(k) - cost_of(what, aim));
    switch (what) {
    case Policy::trade: gold(k) += trade_gain(k); break;
    case Policy::recruit: person(aim).men = std::min(max_men(aim), person(aim).men + recruits_of(k)); break;
    case Policy::muster:
        for (const int p : people_in(aim)) person(p).men = std::min(max_men(p), person(p).men + kSquadMen);
        break;
    case Policy::drill: ++person(aim).drill; break;
    case Policy::fortify: ++walls(aim); break;
    case Policy::prepare: ++g_campaign.tactics[static_cast<std::size_t>(k)][static_cast<std::size_t>(aim)]; break;
    case Policy::search: {
        // Somebody of the kingdom's own first; the famous are not found first, but they are found.
        std::vector<int> free;
        for (int pass = 0; pass < 2 && free.empty(); ++pass)
            for (int p = 0; p < kPersons; ++p)
                if (person(p).lord < 0 && (pass || p / kPerKingdom == k) && std::none_of(g_campaign.captives.begin(), g_campaign.captives.end(), [&](const Campaign::Captive &c) { return c.person == p; })) free.push_back(p);
        if (free.empty()) break;
        const int found = free[static_cast<std::size_t>(luck() * static_cast<float>(free.size()))];
        enter_service(found, k, aim, kSquadMen);
        person(found).marched = false;
        say(person_name(who_of(found)) + " joins in " + name(aim) + " with 1 squad.");
        break;
    }
    case Policy::persuade: {
        const int lord = person(aim).lord, to = place_for(k, person(aim).land);
        const std::string who = person_name(who_of(aim));
        if (!roll(persuade_chance(k, aim))) {
            say("Failed: " + who + " stays with " + realm(lord) + ".");
            break;
        }
        enter_service(aim, k, to, person(aim).men);
        say(who + " joins in " + name(to) + "!");
        if (lord == g_campaign.you) g_campaign.news.push_back(who + " was persuaded and joins " + realm(k) + "!");
        break;
    }
    case Policy::relief: please(k, 15); break;
    case Policy::levy:
        please(k, -20);
        for (int p = 0; p < kPersons; ++p)
            if (person(p).lord == k) person(p).men = std::min(max_men(p), person(p).men + kSquadMen);
        break;
    case Policy::truce:
        if (aim == g_campaign.you) g_campaign.offer = k;  // (his gold comes with it)
        else if (roll(truce_chance(k, aim))) make_truce(k, aim), say(realm(aim) + " accepts: allied for 4 turns.");
        else say(realm(aim) + " refuses. The 300 gold is lost.");
        break;
    case Policy::provoke: {
        const int r = owner(who_is_provoked(k, aim));
        g_campaign.provoked[static_cast<std::size_t>(r)] = aim;
        say(realm(r) + " will attack " + name(aim) + " this turn.");
        break;
    }
    default: break;
    }
}

void take_advice(int k, const Advice &a) {
    const std::size_t first = a.what[1] == Policy::trade ? 1 : 0;
    do_policy(k, a.what[first], a.aim[first]);
    do_policy(k, a.what[1 - first], a.aim[1 - first]);
}

void call_council() { g_campaign.council = council_of(g_campaign.you); }

std::string say_policy(int k, Policy what, int aim) {
    const auto level = [](int now) { return " (level " + std::to_string(now + 1) + " of " + std::to_string(kMostSkill) + ")"; };
    switch (what) {
    case Policy::trade: return "Trade: +" + std::to_string(trade_gain(k)) + " gold";
    case Policy::recruit: return "Recruit: +" + squads(recruits_of(k)) + " to " + person_name(who_of(aim)) + ", " + name(person(aim).land);
    case Policy::muster: return "Muster: +1 squad to each officer in " + name(aim);
    case Policy::drill: return "Drill: " + person_name(who_of(aim)) + " +6% stats" + level(person(aim).drill);
    case Policy::fortify: return "Fortify: " + name(aim) + " defenders +6% stats" + level(walls(aim));
    case Policy::prepare: return std::string("Tactic: ") + kTacticInfo[static_cast<std::size_t>(aim)].name + ". " + kTacticInfo[static_cast<std::size_t>(aim)].effect;
    case Policy::search: return "Search: +1 officer with 1 squad in " + name(aim);
    case Policy::persuade: return "Persuade: " + person_name(who_of(aim)) + " of " + realm(std::max(0, person(aim).lord)) + " (" + std::to_string(persuade_chance(k, aim)) + "%)";
    case Policy::relief: return "Relief: People +15";
    case Policy::levy: return "Levy: +1 squad to all officers, People -20";
    case Policy::truce: return "Alliance: " + realm(aim) + ", 4 turns (" + std::to_string(truce_chance(k, aim)) + "%)";
    case Policy::provoke: return "Provoke: " + realm(std::max(0, who_is_provoked(k, aim) < 0 ? 0 : owner(who_is_provoked(k, aim)))) + " attacks " + name(aim) + " this turn";
    default: return "";
    }
}

// --- marches ---

bool can_march(int from, int to, int how_many) { return how_many > 0 && linked(from, to) && !at_peace(owner(from), owner(to)) && (owner(to) != owner(from) || room_in(to) >= how_many); }

// --- officers change hands ---

bool roll(int hundredths) { return luck() * 100 < static_cast<float>(hundredths); }

int place_for(int k, int near) {
    int best = -1, most = -1;
    for (int l = 0; l < kLands; ++l)
        if (owner(l) == k && room_in(l) > 0)
            if (const int worth = room_in(l) + (l == near ? 40 : near >= 0 && linked(l, near) ? 20 : 0); worth > most) most = worth, best = l;
    return best;
}

int hire_chance(int k, int p, int lord) {
    if (ruler(p) && lands_of(lord) > 0) return 0;
    const int chance = (ruler(p) ? 25 : famous(p) ? 45 : 65) + (p / kPerKingdom == k ? 30 : 0) + (k == g_campaign.you ? 20 * person(p).thanks + level_now().favour : 0) + (lands_of(lord) == 0 ? 15 : 0) - rank_of(p);
    return std::clamp(chance, 5, 95);
}
int persuade_chance(int k, int p) {
    const Person &one = person(p);
    if (one.lord < 0 || one.lord == k || ruler(p) || one.land < 0) return 0;
    bool near = false;
    for (int l = 0; l < kLands; ++l) near = near || (owner(l) == k && linked(l, one.land));
    if (!near) return 0;
    const int chance = (famous(p) ? 12 : 30) + (p / kPerKingdom == k ? 30 : 0) + (k == g_campaign.you ? 10 * one.thanks + level_now().favour : 0) + (lands_of(one.lord) < 4 ? 15 : 0) + (lands_of(k) > lands_of(one.lord) ? 5 : 0) - rank_of(p);
    return std::clamp(chance, 3, 80);
}

void capture(int k, int p) {
    const int lord = person(p).lord;
    leave_service(p);
    if (k == g_campaign.you) {
        g_campaign.captives.push_back({p, lord});
        return;
    }
    const int home = lands_of(lord) ? place_for(lord, -1) : -1, to = place_for(k, -1);
    const std::string who = person_name(who_of(p));
    if (to >= 0 && roll(hire_chance(k, p, lord))) {
        enter_service(p, k, to, kSquadMen);
        if (lord == g_campaign.you) g_campaign.news.push_back(who + " was captured and joins " + realm(k) + "!");
    } else if (home >= 0) {
        enter_service(p, lord, home, kSquadMen);
        if (lord == g_campaign.you) g_campaign.news.push_back(who + " was captured and released to " + name(home) + " with 1 squad.");
    } else if (lord == g_campaign.you) g_campaign.news.push_back(who + " was captured and is now a free officer.");
}

bool hire_captive() {
    const Campaign::Captive c = g_campaign.captives.front();
    const int to = place_for(g_campaign.you, -1);
    if (to < 0 || !roll(hire_chance(g_campaign.you, c.person, c.lord))) return false;  // (he serves nobody, and may be found again)
    enter_service(c.person, g_campaign.you, to, kSquadMen);
    return true;
}
void free_captive() {
    const Campaign::Captive c = g_campaign.captives.front();
    ++person(c.person).thanks;
    please(g_campaign.you, 3);
    if (const int home = lands_of(c.lord) ? place_for(c.lord, -1) : -1; home >= 0) enter_service(c.person, c.lord, home, kSquadMen);
}

void settle(const March &m, bool taken, bool fought) {
    const int k = owner(m.from), foe = owner(m.to);
    for (const int p : m.who) person(p).marched = true;
    if (!taken) {
        g_campaign.news.push_back(realm(foe) + " holds " + name(m.to) + " against " + realm(k) + ".");
        return;
    }
    const std::vector<int> beaten = people_in(m.to);
    owner(m.to) = k, walls(m.to) /= 2;
    // The victors move in first: then it is clear who has room for whom.
    for (const int p : beaten) person(p).land = -1, person(p).marched = true;
    for (const int p : m.who)
        if (person(p).lord == k) person(p).land = m.to;
    for (const int p : beaten) {
        if (!fought && !(ruler(p) && lands_of(foe)) && roll(kCaptured)) capture(k, p);
        else fall_back(p, m.to, k);
    }
    g_campaign.news.push_back(realm(k) + " takes " + name(m.to) + " from " + realm(foe) + "!");
}

void march(const March &asked) {
    March m = asked;
    const int k = person(m.who.front()).lord;
    if (owner(m.to) == k) {
        for (const int p : m.who) person(p).land = m.to, person(p).moved = true;
        if (k == g_campaign.you) g_campaign.news.push_back(squads(men_of(m.who)) + " moved to " + name(m.to) + ".");
        return;
    }
    arrange(m);
    const std::vector<int> theirs = fighters(m, true), our_mains = mains_of(m, false), their_mains = mains_of(m, true);
    float a = strength(m, false) * (0.8f + 0.4f * luck()), d = theirs.empty() ? 0 : strength(m, true) * (1.0f + 0.4f * luck());
    // The other rulers use their tactics here too: an eighth more for each. (The player's wait for a battle he leads.)
    if (!theirs.empty())
        for (const int side : {k, owner(m.to)})
            if (side != g_campaign.you)
                for (const Tactic t : choose_tactics(side, side == k)) --g_campaign.tactics[static_cast<std::size_t>(side)][static_cast<std::size_t>(t)], (side == k ? a : d) *= 1.125f;
    constexpr float kLoses = 0.8f;
    // The loser keeps a fifth of his men (sub generals' stayed at home); the winner loses the more, the closer it was.
    const bool taken = a > d;
    const float cost = 0.5f * std::min(a, d) / std::max(a, d);
    const auto lose = [](const std::vector<int> &who, float part) {
        for (const int p : who) person(p).men = whole(static_cast<float>(person(p).men) * (1 - part));
    };
    // Points, as after a battle that is fought: for being there, for winning, and for what they beat.
    const int beaten_men[2] = {static_cast<int>(static_cast<float>(men_of(their_mains)) * (taken ? kLoses : cost)), static_cast<int>(static_cast<float>(men_of(our_mains)) * (taken ? cost : kLoses))};
    for (int side = 0; side < 2 && !theirs.empty(); ++side)
        for (const int p : side ? theirs : m.who) person(p).points += 50 + (taken == (side == 0) ? 100 : 0) + 10 * beaten_men[side] / static_cast<int>(side ? theirs.size() : m.who.size());
    lose(taken ? our_mains : their_mains, cost);
    lose(taken ? their_mains : our_mains, kLoses);
    settle(m, taken);
}

void end_season() {
    const int start = static_cast<int>(luck() * 3);  // (nobody is always first)
    for (int i = 0; i < kKingdoms; ++i)
        if (const int k = (start + i) % kKingdoms; k != g_campaign.you) rule(k);
}

void next_season() {
    for (Person &p : g_campaign.people) {
        p.marched = p.moved = false;
        if (p.lord >= 0 && p.men < kSquadMen && roll(50)) p.men = kSquadMen;  // (a first squad comes by itself)
    }
    for (int k = 0; k < kKingdoms; ++k) gold(k) = std::min(9999, gold(k) + income_of(k));
    for (int k = 0; k < kKingdoms; ++k) {
        std::vector<int> mine;
        for (int p = 0; p < kPersons; ++p)
            if (person(p).lord == k) mine.push_back(p);
        const int mood = g_campaign.mood[static_cast<std::size_t>(k)];
        if (!mine.empty()) {
            const int p = mine[static_cast<std::size_t>(luck() * static_cast<float>(mine.size()))];
            const std::string where = name(person(p).land);
            if (mood < 25 && roll(30)) {  // the people rise, and it is a lesson to both
                for (const int q : people_in(person(p).land)) person(q).men = whole(static_cast<float>(person(q).men) * 0.7f);
                gold(k) = std::max(0, gold(k) - 200);
                please(k, 10);
                if (k == g_campaign.you) g_campaign.news.push_back("Revolt in " + where + "! -30% squads there, -200 gold.");
            } else if (mood >= 75 && roll(40)) {
                person(p).men = std::min(max_men(p), person(p).men + kSquadMen);
                if (k == g_campaign.you) g_campaign.news.push_back("Volunteers: +1 squad to " + person_name(who_of(p)) + " in " + where + ".");
            }
        }
        please(k, mood < 50 ? 1 : mood > 50 ? -1 : 0);
        // Truces run out; and there is none once only two are left.
        const int other = g_campaign.truce_with[static_cast<std::size_t>(k)];
        if (other < 0) continue;
        if (--g_campaign.truce_left[static_cast<std::size_t>(k)] > 0 && lands_of(k) && lands_of(other) && lands_of(3 - k - other)) continue;
        for (const int one : {k, other}) g_campaign.truce_with[static_cast<std::size_t>(one)] = -1, g_campaign.truce_left[static_cast<std::size_t>(one)] = 0;
        if (k == g_campaign.you || other == g_campaign.you) g_campaign.news.push_back("The alliance with " + realm(k == g_campaign.you ? other : k) + " has ended!");
    }
    g_campaign.provoked = {-1, -1, -1};
    g_campaign.season_ends = false, g_campaign.fighting = 0;
    ++g_campaign.season;
    if (const int grade = grade_of(g_campaign.season); grade > grade_of(g_campaign.season - 1))
        g_campaign.news.push_back("Battle level " + std::to_string(grade + 1) + " of " + std::to_string(kGrades) + ": all officers and squads fight harder.");
    if (lands_of(g_campaign.you)) g_campaign.orders = orders_of(g_campaign.you), call_council();
}

int lands_of(int k) { return static_cast<int>(std::count(g_campaign.owner.begin(), g_campaign.owner.end(), k)); }
int winner() {
    for (int k = 0; k < kKingdoms; ++k)
        if (lands_of(k) == kLands) return k;
    return -1;
}

int grade_of(int season) { return std::clamp(season / kGradeTurns, 0, kGrades - 1); }

int main_of(const March &m, int p) {
    for (const auto &[one, main] : m.under)
        if (one == p) return main;
    return -1;
}
std::vector<int> fighters(const March &m, bool defends) {
    if (!defends) return m.who;
    std::vector<int> out = people_in(m.to);
    if (!m.stay.empty()) std::erase_if(out, [&](int p) { return std::find(m.stay.begin(), m.stay.end(), p) == m.stay.end(); });
    return out;
}
std::vector<int> mains_of(const March &m, bool defends) {
    std::vector<int> out = fighters(m, defends);
    std::erase_if(out, [&](int p) { return main_of(m, p) >= 0; });
    const auto worth = [](int p) { return ruler(p) && person(p).lord == p / kPerKingdom ? 100000 : person(p).men; };
    std::stable_sort(out.begin(), out.end(), [&](int a, int b) { return worth(a) > worth(b); });
    return out;
}
void arrange(March &m) {
    std::vector<std::pair<int, int>> under;
    for (const bool defends : {false, true}) {
        const std::vector<int> all = fighters(m, defends);
        const auto here = [&](int p) { return std::find(all.begin(), all.end(), p) != all.end(); };
        for (const auto &u : m.under)
            if (here(u.first) && here(u.second) && main_of(m, u.second) < 0) under.push_back(u);
    }
    m.under = under;
    for (const bool defends : {false, true}) {
        const std::vector<int> mains = mains_of(m, defends);
        for (std::size_t i = kMostLead; i < mains.size(); ++i) {
            const auto many = [&](int p) { return std::count_if(m.under.begin(), m.under.end(), [&](const auto &u) { return u.second == p; }); };
            const auto to = std::min_element(mains.begin(), mains.begin() + kMostLead, [&](int a, int b) { return many(a) < many(b); });
            m.under.push_back({mains[i], *to});
        }
    }
}

std::string date() { return date_of(g_campaign.season); }
std::string date_of(int season) {
    static constexpr const char *kSeasons[] = {"Spring", "Summer", "Autumn", "Winter"};
    return "Turn " + std::to_string(season + 1) + ", " + kSeasons[season % 4] + " " + std::to_string(208 + season / 4);
}

}  // namespace ps2::empires
