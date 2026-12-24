// DW3 XL: which people get a dot on the local map (R2), dw3xl/patch_elf.py LOCAL_PICK_*.
//
// Every frame the game lists everybody in the squads, marks who is within 5,000 units of the player
// (0x15F878) and draws a dot for each from the top of the list: squad by squad, whoever is near or far.
// There is room for 340 dots (LOCAL_MAP_CODE), and a big battle has 500 to 800 people in reach: with
// the first few squads the room was gone, and of the enemies right around the player three in four had
// no dot. At a BREAK between the two this file sorts the list instead:
//  - a dot is some 440 units wide, so of people of one side who stand on the same spot one is enough
//    (the spots are as small as the room allows);
//  - officers always have theirs, then enemies and then allies, those near the player first;
//  - what is drawn last is on top: officers over enemies over allies, the near over the far.
//
// PS2_DW3_LOCAL_MAP=0 leaves the list as the game made it.
#include "ps2/generated.hpp"
#include "ps2/memory.hpp"
#include "ps2/settings.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <unordered_set>
#include <vector>

namespace ps2::localmap {

namespace {

constexpr std::uint32_t kBreak = 0x0606BC20u;                     // patch_elf.py LOCAL_PICK_CAVE
constexpr std::uint32_t kHud = 0x00334B40u;                       // player 1's
constexpr std::uint32_t kList = 0x060E4000u, kListStep = 0x4000u, kEntry = 12;  // +0 the character, +4 distance squared, +8 blink, +9 shown
constexpr std::uint32_t kRoom = 340;                              // LOCAL_MAP_CODE's limit
constexpr float kSpots[] = {100.0f, 140.0f, 190.0f, 250.0f, 320.0f};  // a quarter of a dot to three quarters

struct Dot {
    std::uint32_t man;
    float x, z, far2;
    bool enemy, officer;
};

}

bool on_break(Cpu &c, std::uint32_t pc) {
    if (pc != kBreak) return false;
    static const bool off = [] { const char *e = std::getenv("PS2_DW3_LOCAL_MAP"); return e && e[0] == '0'; }();
    if (off || &c != &g_cpu) return true;
    const std::uint32_t hud = c.r[19].w[0], player = hud == kHud ? 0 : 1, list = kList + player * kListStep;
    const std::uint32_t me = ld32(0x004B03A0u + player * 0x70u + 0x24u);  // the character this map belongs to
    if (me < 0x00100000u || me >= 0x08000000u) return true;
    const std::uint8_t army = ld8(me + 0x234u);
    const float x0 = std::bit_cast<float>(ld32(hud)), z0 = std::bit_cast<float>(ld32(hud + 8));
    static std::vector<Dot> dots;
    dots.clear();
    for (std::uint32_t i = 0; i < settings::kMaxPool; ++i) {
        const std::uint32_t at = list + i * kEntry, man = ld32(at);
        if (!man || !ld8(at + 9)) continue;
        const float x = std::bit_cast<float>(ld32(man + 0x150u)), z = std::bit_cast<float>(ld32(man + 0x158u));
        const bool enemy = ld8(man + 0x234u) != army;
        dots.push_back({man, x, z, (x - x0) * (x - x0) + (z - z0) * (z - z0), enemy, ld8(man + 0x232u) < 6 || man == me});
    }
    // Who comes first when the room runs out.
    std::sort(dots.begin(), dots.end(), [](const Dot &a, const Dot &b) {
        if (a.officer != b.officer) return a.officer;
        if (!a.officer && a.enemy != b.enemy) return a.enemy;
        return a.far2 != b.far2 ? a.far2 < b.far2 : a.man < b.man;
    });
    static std::unordered_set<std::uint32_t> taken;
    static std::vector<Dot> kept;
    static int size[2] = {};
    for (int k = 0; k < static_cast<int>(std::size(kSpots)); ++k) {
        // Spots of the world, not of the map: they stay where they are as the player walks.
        const auto cell = [&](float v) { return static_cast<std::uint32_t>(static_cast<int>(std::floor(v / kSpots[k])) + 1024) & 2047u; };
        taken.clear();
        kept.clear();
        for (const Dot &d : dots)
            if (d.officer || taken.insert(cell(d.x) | cell(d.z) << 11 | static_cast<std::uint32_t>(d.enemy) << 22).second) kept.push_back(d);
        // (a smaller size again only with room to spare, or it would go to and fro)
        if (kept.size() <= (k < size[player] ? kRoom * 9 / 10 : kRoom) || k + 1 == static_cast<int>(std::size(kSpots))) {
            size[player] = k;
            break;
        }
    }
    dots.swap(kept);
    const std::size_t n = std::min<std::size_t>(dots.size(), kRoom);
    dots.resize(n);
    // Last on top: the other way round.
    static std::uint8_t beat[2] = {};
    beat[player] = static_cast<std::uint8_t>((beat[player] + 1) % 0x78u);
    std::uint32_t at = list;
    for (std::size_t i = n; i-- > 0; at += kEntry) {
        st32(at, dots[i].man);
        st32(at + 4, std::bit_cast<std::uint32_t>(dots[i].far2));
        st8(at + 8, beat[player]);
        st8(at + 9, 1);
    }
    for (; at < list + settings::kMaxPool * kEntry; at += kEntry) st32(at, 0), st8(at + 9, 0);
    return true;
}

}
