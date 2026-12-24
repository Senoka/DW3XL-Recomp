// DW3 XL, Empires Mode: weapons, and what becomes of the ones that are found.
//
// The game has one record of 24 bytes for each of its 171 weapons (kOwned; 0xAB in its twelfth byte: not
// owned): five effects of two bytes, what it does (0x28: nothing) and how much, then the weapon's number.
// So everybody has one weapon of each tier. What is found in a battle waits in a list of six such records
// (kFound), and after a victory the game shows them, one by one. Empires has a summary of its own: a
// new one is kept, and for one of a kind that is there already comes a page on which the player keeps his
// own, takes the found one, or puts one together from the effects of both.
//
// A campaign has weapons of its own. It begins with what the player's collection has; what is found or made in it
// is kept with it (empires.sav), put into the game's records for a battle, and taken out again after it.
#include "dw3_empires.hpp"
#include "ps2/memory.hpp"
#include "ps2/generated.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace ps2::empires {

namespace {

constexpr std::uint32_t kOwned = 0x0029C990u + 0x13A10u, kRecord = 24, kNobodys = 0xAB;
constexpr std::uint32_t kFound = 0x00334A50u, kFoundCount = 0x00334AE8u, kFoundMarks = 0x00334AEEu, kMostFound = 6;
constexpr std::uint32_t kOfficers = 0x0029C990u + 0x135E8u, kEquipped = 6;  // 24 bytes each; which weapon he carries
constexpr std::uint32_t kEffects = 0x0028A230u;                             // 16 bytes each; the eleventh: a quarter of the most it can be (0x1D0820), 0 for one without a strength
constexpr std::uint32_t kEffectNames = 0x00252EE0u + 40 * 4, kWeaponNames = 0x00253080u;

std::vector<std::uint8_t> g_was;  // the player's collection, while a battle has the campaign's
int g_was_equipped = -1, g_plays_as = -1;

std::string text_at(std::uint32_t pointer_at) {
    const std::uint32_t at = ld32(pointer_at);
    std::string s;
    for (std::uint32_t k = 0; k < 64 && at > 0x00200000u && at < 0x00600000u; ++k) {
        const char ch = static_cast<char>(ld8(at + k));
        if (!ch) break;
        s += ch;
    }
    return s;
}
Weapon read(std::uint32_t at) {
    Weapon w;
    for (std::uint32_t i = 0; i < kRecord; ++i) w[i] = static_cast<std::uint8_t>(ld8(at + i));
    return w;
}
void write(std::uint32_t at, const Weapon &w) {
    for (std::uint32_t i = 0; i < kRecord; ++i) st8(at + i, w[i]);
}
std::uint32_t record_of(int id) { return kOwned + static_cast<std::uint32_t>(id) * kRecord; }

}  // namespace

int weapon_id(const Weapon &w) { return w[11]; }
std::string weapon_name(int id) { return text_at(kWeaponNames + 4 * static_cast<std::uint32_t>(id)); }
// 1 and 2 are shared by those who fight alike, 3 to 5 are an officer's own.
int weapon_tier(int id) { return id < 48 ? 1 + (id & 1) : id < 89 ? 3 : id < 130 ? 4 : 5; }
std::string effect_name(int what) { return what < 40 ? text_at(kEffectNames + 4 * static_cast<std::uint32_t>(what)) : ""; }
int effect_quarter(int what) { return what < 40 ? static_cast<int>(ld8(kEffects + 16 * static_cast<std::uint32_t>(what) + 10)) : 0; }

Weapon own_weapon(int id) {
    for (const Weapon &w : g_campaign.weapons)
        if (weapon_id(w) == id) return w;
    return read(record_of(id));
}
void keep_weapon(const Weapon &w) {
    for (Weapon &one : g_campaign.weapons)
        if (weapon_id(one) == weapon_id(w)) {
            one = w;
            return;
        }
    g_campaign.weapons.push_back(w);
}

void hand_out_weapons(int plays_as) {
    take_weapons_back();
    g_was.resize(kWeapons * kRecord);
    for (std::uint32_t i = 0; i < g_was.size(); ++i) g_was[i] = static_cast<std::uint8_t>(ld8(kOwned + i));
    for (const Weapon &w : g_campaign.weapons) write(record_of(weapon_id(w)), w);
    g_plays_as = plays_as;
    const std::uint32_t at = kOfficers + static_cast<std::uint32_t>(plays_as) * 24 + kEquipped;
    g_was_equipped = static_cast<int>(ld8(at));
    if (const int mine = g_campaign.equipped[static_cast<std::size_t>(plays_as)]; mine >= 0 && ld8(record_of(mine) + 11) != kNobodys) st8(at, static_cast<std::uint8_t>(mine));
}

// Back on the map: what is new in the game's records is the campaign's, and the collection is as it was.
void take_weapons_back() {
    if (g_was.empty()) return;
    for (int id = 0; id < kWeapons; ++id) {
        const Weapon now = read(record_of(id));
        const std::uint8_t *before = &g_was[static_cast<std::size_t>(id) * kRecord];
        if (weapon_id(now) == id && now != own_weapon(id)) keep_weapon(now);
        else if (weapon_id(now) == id && !std::equal(now.begin(), now.end(), before)) keep_weapon(now);
        for (std::uint32_t i = 0; i < kRecord; ++i) st8(record_of(id) + i, before[i]);
    }
    const std::uint32_t at = kOfficers + static_cast<std::uint32_t>(g_plays_as) * 24 + kEquipped;
    g_campaign.equipped[static_cast<std::size_t>(g_plays_as)] = static_cast<int>(ld8(at));
    st8(at, static_cast<std::uint8_t>(g_was_equipped));
    g_was.clear();
}

void collect_found(bool won) {
    // PS2_EMP_FIND=1: three more, for the player's own weapon; 2: a pair that the game makes itself, his own and the next (tests).
    if (const char *find = std::getenv("PS2_EMP_FIND"); find && g_plays_as >= 0) {
        const int id = static_cast<int>(ld8(kOfficers + static_cast<std::uint32_t>(g_plays_as) * 24 + kEquipped));
        constexpr std::uint8_t kSome[3][10] = {{4, 3, 11, 2, 2, 8, 0x28, 0, 0x28, 0}, {4, 2, 5, 6, 0, 2, 12, 1, 0x28, 0}, {1, 2, 3, 9, 10, 2, 0x28, 0, 0x28, 0}};
        for (const std::uint32_t one : {static_cast<std::uint32_t>(id), static_cast<std::uint32_t>(id) + 1})
            if (*find == '2') call_game(g_cpu, 0x00152870u, {0x16u, one});
        for (const auto &some : kSome) {
            if (*find != '1') break;
            const std::uint32_t n = ld16(kFoundCount);
            if (n >= kMostFound) break;
            Weapon w = read(record_of(id));
            std::copy(std::begin(some), std::end(some), w.begin());
            write(kFound + n * kRecord, w);
            st16(kFoundCount, static_cast<std::uint16_t>(n + 1));
        }
    }
    const std::uint32_t count = std::min<std::uint32_t>(ld16(kFoundCount), kMostFound), marks = ld16(kFoundMarks);
    for (std::uint32_t i = 0; i < count; ++i) {
        const Weapon w = read(kFound + i * kRecord);
        const int id = weapon_id(w);
        std::fprintf(stderr, "[emp] found: weapon %d, mark %u, effects", id, marks >> i & 1);
        for (std::size_t k = 0; k < 10; k += 2) std::fprintf(stderr, " %d:%d", w[k], w[k + 1]);
        std::fprintf(stderr, "\n");
        if (id >= kWeapons) continue;
        if (!won) continue;
        if (ld8(record_of(id) + 11) != kNobodys) g_campaign.found.push_back(w);
        else write(record_of(id), w), g_battle.new_weapons.push_back(id);
    }
    st16(kFoundCount, 0);
    st16(kFoundMarks, 0);
    std::fprintf(stderr, "[emp] %u weapons found: %zu new, %zu to fuse\n", count, g_battle.new_weapons.size(), g_campaign.found.size());
}

}  // namespace ps2::empires
