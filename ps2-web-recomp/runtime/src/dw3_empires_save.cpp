// DW3 XL, Empires Mode: the campaign on the disk.
//
// Three campaigns, in empires.sav, empires2.sav and empires3.sav beside the memory card's file: a line for each
// thing, its name first.
// It is written after everything the player decides, so there is nothing to save by hand. A new file
// is written whole before it takes the old one's place.
#include "dw3_empires.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

namespace ps2::empires {

namespace {

constexpr int kVersion = 12;  // 2: the men are the officers'; 3: tactics; 4: weapons; 5: points; 6: captives; 7: mood, truces; 8: the two halves of a season; 9: difficulty; 10: two of them; 11: the squads' size; 12: men in squads, sixteen ranks

std::filesystem::path place(int slot) {
    if (g_options.memcard_path.empty()) return {};
    return std::filesystem::path(g_options.memcard_path).parent_path() / (slot ? "empires" + std::to_string(slot + 1) + ".sav" : std::string("empires.sav"));
}

template <class List>
void put_line(std::ostream &out, const char *name, const List &list) {
    out << name;
    for (const auto &v : list) out << ' ' << static_cast<long long>(v);
    out << '\n';
}

}  // namespace

int g_slot = 0;

void save_campaign(const March *attack) {
    const std::filesystem::path file = place(g_slot);
    if (file.empty() || !g_campaign.running) return;
    const Campaign &c = g_campaign;
    std::filesystem::path fresh = file;
    fresh += ".new";
    {
        std::ofstream out(fresh, std::ios::trunc);
        out << "empires " << kVersion << '\n';
        put_line(out, "you", std::array<int, 1>{c.you});
        put_line(out, "difficulty", std::array<int, 1>{c.difficulty});
        put_line(out, "battles", std::array<int, 1>{c.battle_difficulty});
        put_line(out, "squad", std::array<int, 1>{c.squad});
        put_line(out, "season", std::array<int, 1>{c.season});
        put_line(out, "orders", std::array<int, 1>{c.orders});
        put_line(out, "ends", std::array<int, 1>{c.season_ends});
        put_line(out, "fighting", std::array<int, 1>{c.fighting});
        put_line(out, "luck", std::array<std::uint32_t, 1>{c.luck});
        put_line(out, "gold", c.gold);
        put_line(out, "mood", c.mood);
        put_line(out, "truce_with", c.truce_with);
        put_line(out, "truce_left", c.truce_left);
        put_line(out, "provoked", c.provoked);
        put_line(out, "offer", std::array<int, 1>{c.offer});
        put_line(out, "owner", c.owner);
        put_line(out, "walls", c.walls);
        std::vector<int> flat;
        for (const Person &p : c.people) flat.insert(flat.end(), {p.lord, p.land, p.men, p.drill, p.marched | p.moved << 1});
        put_line(out, "people", flat);
        flat.clear();
        for (const Person &p : c.people) flat.push_back(p.points);
        put_line(out, "points", flat);
        flat.clear();
        for (const Person &p : c.people) flat.push_back(p.thanks);
        put_line(out, "thanks", flat);
        flat.clear();
        for (const Campaign::Captive &one : c.captives) flat.insert(flat.end(), {one.person, one.lord});
        put_line(out, "captives", flat);
        flat.clear();
        for (const Weapon &w : c.weapons) flat.insert(flat.end(), w.begin(), w.end());
        put_line(out, "weapons", flat);
        flat.clear();
        for (const Weapon &w : c.found) flat.insert(flat.end(), w.begin(), w.end());
        put_line(out, "found", flat);
        put_line(out, "equipped", c.equipped);
        flat.clear();
        for (const auto &all : c.tactics) flat.insert(flat.end(), all.begin(), all.end());
        put_line(out, "tactics", flat);
        flat.clear();
        for (const Advice &a : c.council) flat.insert(flat.end(), {a.officer, static_cast<int>(a.what[0]), a.aim[0], static_cast<int>(a.what[1]), a.aim[1]});
        put_line(out, "council", flat);
        flat.clear();
        const auto add = [&](const March &m) {
            flat.insert(flat.end(), {m.from, m.to, static_cast<int>(m.who.size())});
            flat.insert(flat.end(), m.who.begin(), m.who.end());
        };
        if (attack) add(*attack);
        for (const March &m : c.attacks) add(m);
        put_line(out, "attacks", flat);
        if (!out.flush()) {
            std::fprintf(stderr, "[emp] the campaign could not be saved\n");
            return;
        }
    }
    std::error_code wrong;
    std::filesystem::rename(fresh, file, wrong);
    if (wrong) std::fprintf(stderr, "[emp] the campaign could not be saved: %s\n", wrong.message().c_str());
}

// Nothing in the file is trusted: a number out of its range, or a line missing, and there is no campaign.
bool read_campaign(int slot, Campaign &campaign) {
    const std::filesystem::path file = place(slot);
    std::ifstream in(file);
    if (file.empty() || !in) return false;
    std::map<std::string, std::vector<long long>> lines;
    for (std::string line; std::getline(in, line) && lines.size() < 64;) {
        std::istringstream words(line);
        std::string name;
        words >> name;
        for (long long v; lines[name].size() < 8192 && words >> v;) lines[name].push_back(v);
    }
    const bool second = lines["empires"] == std::vector<long long>{2};
    if (second) {  // no tactics yet, and "no policy" was one less
        lines["tactics"].assign(static_cast<std::size_t>(kKingdoms * kTactics), 0);
        for (std::size_t i = 0; i < lines["council"].size(); ++i)
            if ((i % 5 == 1 || i % 5 == 3) && lines["council"][i] == 5) lines["council"][i] = kPolicies;
    }
    const bool third = second || lines["empires"] == std::vector<long long>{3};
    if (third) lines["equipped"].assign(static_cast<std::size_t>(kPlayable), -1);  // no weapons of its own yet
    const bool fourth = third || lines["empires"] == std::vector<long long>{4};
    if (fourth) lines["points"].assign(static_cast<std::size_t>(kPersons), 0);
    const bool fifth = fourth || lines["empires"] == std::vector<long long>{5};
    if (fifth) {  // "no policy" was 6 once tactics had come
        lines["thanks"].assign(static_cast<std::size_t>(kPersons), 0);
        for (std::size_t i = 0; i < lines["council"].size(); ++i)
            if ((i % 5 == 1 || i % 5 == 3) && lines["council"][i] == 6) lines["council"][i] = kPolicies;
    }
    const bool only_sixth = lines["empires"] == std::vector<long long>{6}, sixth = fifth || only_sixth;
    if (sixth) {
        lines["mood"] = {50, 50, 50}, lines["truce_with"] = {-1, -1, -1}, lines["truce_left"] = {0, 0, 0}, lines["provoked"] = {-1, -1, -1}, lines["offer"] = {-1};
        for (std::size_t i = 0; only_sixth && i < lines["council"].size(); ++i)
            if ((i % 5 == 1 || i % 5 == 3) && lines["council"][i] == 8) lines["council"][i] = kPolicies;
    }
    const bool seventh = sixth || lines["empires"] == std::vector<long long>{7};
    if (seventh) lines["fighting"] = {0};
    const bool eighth = seventh || lines["empires"] == std::vector<long long>{8};
    if (eighth) lines["difficulty"] = {kNormal};
    const bool ninth = eighth || lines["empires"] == std::vector<long long>{9};
    if (ninth) lines["battles"] = lines["difficulty"];
    const bool tenth = ninth || lines["empires"] == std::vector<long long>{10};
    if (tenth) lines["squad"] = {1};
    const bool eleventh = tenth || lines["empires"] == std::vector<long long>{11};
    if (eleventh) {  // a hundred men are a squad now, as many as his rank allows; muster is for a territory
        auto &people = lines["people"], &points = lines["points"], &council = lines["council"];
        for (std::size_t i = 0; i < points.size() && i * 5 + 2 < people.size(); ++i)
            if (long long &men = people[i * 5 + 2]; men > 0) men = std::clamp((men + 50) / 100, 1LL, static_cast<long long>(squads_at(rank_with(static_cast<int>(points[i]))))) * kSquadMen;
        for (std::size_t i = 0; i < council.size(); ++i)
            if ((i % 5 == 1 || i % 5 == 3) && council[i] == static_cast<long long>(Policy::muster)) council[i] = kPolicies;
    }
    bool good = eleventh || lines["empires"] == std::vector<long long>{kVersion};
    const auto one = [&](const char *name, long long low, long long high) {
        const auto &l = lines[name];
        if (l.size() != 1 || l[0] < low || l[0] > high) return good = false, low;
        return l[0];
    };
    const auto many = [&](const char *name, auto &to, long long low, long long high) {
        const auto &l = lines[name];
        if (l.size() != to.size() || std::any_of(l.begin(), l.end(), [&](long long v) { return v < low || v > high; })) {
            good = false;
            return;
        }
        for (std::size_t i = 0; i < l.size(); ++i) to[i] = static_cast<std::remove_reference_t<decltype(to[i])>>(l[i]);
    };
    Campaign c;
    c.running = true;
    c.you = static_cast<int>(one("you", 0, kKingdoms - 1));
    c.difficulty = static_cast<int>(one("difficulty", 0, kLevels - 1));
    c.battle_difficulty = static_cast<int>(one("battles", 0, kLevels - 1));
    c.squad = static_cast<int>(one("squad", 1, kMostSquads));
    c.season = static_cast<int>(one("season", 0, 100000));
    c.orders = static_cast<int>(one("orders", 0, 9));
    c.season_ends = one("ends", 0, 1) != 0;
    c.fighting = static_cast<int>(one("fighting", 0, 2));
    c.luck = static_cast<std::uint32_t>(one("luck", 1, 0xFFFFFFFFll));
    many("gold", c.gold, 0, 9999);
    many("mood", c.mood, 0, 100);
    many("truce_with", c.truce_with, -1, kKingdoms - 1);
    many("truce_left", c.truce_left, 0, kTruceSeasons);
    many("provoked", c.provoked, -1, kLands - 1);
    c.offer = static_cast<int>(one("offer", -1, kKingdoms - 1));
    for (int k = 0; k < kKingdoms; ++k)  // it takes two
        if (const int r = c.truce_with[static_cast<std::size_t>(k)]; r >= 0 && (r == k || c.truce_with[static_cast<std::size_t>(r)] != k)) good = false;
    if (c.offer == c.you) good = false;
    many("owner", c.owner, 0, kKingdoms - 1);
    many("walls", c.walls, 0, kMostSkill);
    many("equipped", c.equipped, -1, kWeapons - 1);
    for (auto *to : {&c.weapons, &c.found}) {
        const auto &l = lines[to == &c.weapons ? "weapons" : "found"];
        if (l.size() % 24 || l.size() > 24u * kWeapons) good = false;
        for (std::size_t i = 0; good && i < l.size(); i += 24) {
            Weapon w{};
            for (std::size_t k = 0; k < 24; ++k) {
                if (l[i + k] < 0 || l[i + k] > 255) good = false;
                w[k] = static_cast<std::uint8_t>(l[i + k]);
            }
            for (std::size_t k = 0; k < 10; k += 2)
                if (w[k] > kNoEffect) good = false;
            if (w[11] >= kWeapons) good = false;
            to->push_back(w);
        }
    }
    std::array<int, static_cast<std::size_t>(kKingdoms * kTactics)> tactics{};
    many("tactics", tactics, 0, kMostTactics);
    for (std::size_t i = 0; i < tactics.size(); ++i) c.tactics[i / kTactics][i % kTactics] = tactics[i];
    std::array<int, kPersons * 5> people{};
    std::array<int, kPersons> points{};
    many("points", points, 0, 1000000);
    std::array<int, kPersons> thanks{};
    many("thanks", thanks, 0, 100000);
    if (const auto &l = lines["captives"]; l.size() % 2 == 0 && l.size() <= 2 * kPersons)
        for (std::size_t i = 0; good && i < l.size(); i += 2) {
            if (l[i] < 0 || l[i] >= kPersons || l[i + 1] < 0 || l[i + 1] >= kKingdoms) good = false;
            else c.captives.push_back({static_cast<int>(l[i]), static_cast<int>(l[i + 1])});
        }
    else good = false;
    many("people", people, -1, kMostMen);
    std::array<int, kLands> here{};
    for (std::size_t i = 0; good && i < kPersons; ++i) {
        const int *v = &people[i * 5];
        c.people[i] = {v[0], v[1], v[2], v[3], points[i], v[4] > 0 && (v[4] & 1), thanks[i], v[4] > 0 && (v[4] & 2)};
        if (v[0] < 0 && v[1] < 0) c.people[i].men = 0;
        else if (v[0] < 0 || v[0] >= kKingdoms || v[1] < 0 || v[1] >= kLands || c.owner[static_cast<std::size_t>(v[1])] != v[0] || v[2] < 0 || v[3] < 0 || v[3] > kMostSkill || ++here[static_cast<std::size_t>(v[1])] > kMostHere) good = false;
    }
    const auto &council = lines["council"], &attacks = lines["attacks"];
    const auto person = [](long long v) { return v >= 0 && v < kPersons; };
    const auto aim = [&](long long what, long long v) {
        const Aim a = what < kPolicies ? kPolicyInfo[static_cast<std::size_t>(what)].aim : Aim::all;
        return a == Aim::all || (a == Aim::realm ? v >= 0 && v < kKingdoms : a == Aim::tactic ? v >= 0 && v < kTactics : a == Aim::land ? v >= 0 && v < kLands : person(v) && c.people[static_cast<std::size_t>(v)].lord >= 0);
    };
    if (council.size() != 20) good = false;
    for (std::size_t i = 0; good && i < 4; ++i) {
        const long long *v = &council[i * 5];
        if (!person(v[0]) || v[1] < 0 || v[1] > kPolicies || v[3] < 0 || v[3] > kPolicies || !aim(v[1], v[2]) || !aim(v[3], v[4])) good = false;
        else c.council[i] = {static_cast<int>(v[0]), {static_cast<Policy>(v[1]), static_cast<Policy>(v[3])}, {static_cast<int>(v[2]), static_cast<int>(v[4])}};
    }
    for (std::size_t i = 0; good && i < attacks.size();) {
        March m;
        good = attacks.size() - i >= 4 && attacks[i] >= 0 && attacks[i] < kLands && attacks[i + 1] >= 0 && attacks[i + 1] < kLands && attacks[i + 2] > 0 && attacks[i + 2] <= kMostHere && attacks.size() - i - 3 >= static_cast<std::size_t>(attacks[i + 2]);
        if (!good) break;
        m.from = static_cast<int>(attacks[i]), m.to = static_cast<int>(attacks[i + 1]);
        for (std::size_t k = 0; k < static_cast<std::size_t>(attacks[i + 2]); ++k) {
            good = good && person(attacks[i + 3 + k]);
            m.who.push_back(static_cast<int>(attacks[i + 3 + k]));
        }
        c.attacks.push_back(m);
        i += 3 + m.who.size();
    }
    if (!good || std::find(c.owner.begin(), c.owner.end(), c.you) == c.owner.end()) {
        std::fprintf(stderr, "[emp] the saved campaign cannot be read; it is left where it is\n");
        return false;
    }
    campaign = c;
    return true;
}
bool load_campaign(int slot) {
    if (!read_campaign(slot, g_campaign)) return false;
    g_slot = slot;
    return true;
}

void forget_campaign() {
    std::error_code wrong;
    if (const std::filesystem::path file = place(g_slot); !file.empty()) std::filesystem::remove(file, wrong);
}

}  // namespace ps2::empires
