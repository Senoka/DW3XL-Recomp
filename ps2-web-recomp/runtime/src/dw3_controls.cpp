// DW3 XL: two settings for how a player's officer is controlled (dw3xl/patch_elf.py TURN_*, HORSE_*).
//
// turn_lock. While somebody attacks, 0x13F070 lets them turn for the first few frames of the blow only (byte +0xD
// of the attack's row), and in an ordinary blow with an enemy within 250 it turns them to that enemy, whatever the
// stick says. With turn_lock=0 a player on foot follows the stick through the whole attack, at the game's own pace
// (5 degrees a frame). With the stick let go, and for everybody else, the game's rule stands.
//
// horse_call. L3 brings a player's horse: the one last ridden (the game keeps it at +0x30 of the player's record),
// (Hold the button and the player gets on as soon as it stands; with 2 it is up on the D-pad, which then does not walk.)
// Or, for a player who has none yet, the kind the game gives their officer, if they may ride it, else an ordinary one.
// It is made as the game makes one when a battle goes on from a saved point (0x150D00, 0x150740). A horse without a
// rider is moved by the same routine as a ridden one (0x14EFB0), so it gets a stick of its own to gallop with.
//
// ko_morale. Every 50 enemies an officer of the player's side beats, Dynasty Warriors 4 rolls once: 1 time in 4 the morale of
// everybody who commands on that side goes up by 100, a star (DW4 XL 0x19F6D0). Dynasty Warriors 3 has a smaller rule at the same
// place (0x1CA8C0): 1 time in 4, with the commander on the field, 50 for that officer alone. The setting puts DW4's in its place, for
// all, for one of them, or up to the most there is. At 1,000 the game itself gives everybody the most, as DW4 does: that stays.
// The game itself reports each officer whose morale rises (message 9, and a flash on the map).
#include "iop/sio2.hpp"
#include "ps2/generated.hpp"
#include "ps2/memory.hpp"
#include "ps2/settings.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>

namespace ps2::bars { void always_shown(); }

namespace ps2::controls {

namespace {

constexpr std::uint32_t kTurnBreak = 0x0606BD80u, kHorsesBreak = 0x0606BDC0u, kBeatenBreak = 0x001CA9B4u;
constexpr std::uint32_t kFlags = 0x002D0700u;      // what is going on: 4, 8: a duel or a scene, unless 0x20
// Somebody's record, and a horse's (the same up to +0x200).
constexpr std::uint32_t kMove = 0x3C, kRow = 0x2C, kHorse = 0x38, kAngles = 0x40, kFacing = 0x44, kPlace = 0x50, kTurnLeft = 0x18, kTurnTo = 0x1C, kSeen = 0x150, kGround = 0x180,
                        kKeys = 0x194, kStickX = 0x19C, kStickZ = 0x19E, kInView = 0x1A2, kStick = 0x1BC;
constexpr std::uint32_t kHealth = 0x21C, kKind = 0x232, kOwnKind = 0x246;
constexpr std::uint32_t kRider = 0x200, kOwner = 0x204, kAlone = 0x208, kUsed = 0x20C, kHorseSize = 0x220, kHorses = 0x28;
constexpr std::uint32_t kPlayers = 0x004B03A0u, kPlayerSize = 0x70;   // +0x12: plays, +0x24: the officer, +0x30: the horse
// The game's routines.
constexpr std::uint32_t kMake = 0x00150D00u, kMayRide = 0x001D4890u, kLeaveSlot = 0x00114B30u, kHeight = 0x0017CF40u, kWall = 0x0010C9D0u, kInSight = 0x00114400u, kBegin = 0x00143C20u, kGetOn = 0x00142FB0u, kGoTo = 0x00143B40u;
constexpr std::uint32_t kTakeUp = 0x001518E0u, kGiveItem = 0x001520B0u, kGiveLife = 0x00143E90u;   // (0x13 attack, 0x14 defense, 0x15 speed; who), (who, tenths of a point)
constexpr std::uint32_t kFullLife = 0x220, kGauge = 0x222, kFullGauge = 0x252;
constexpr std::uint32_t kEye = 0x00282CC0u + 0x30u, kCameraSize = 0xF0u;
constexpr std::uint32_t kSentinel = 0x0A7FFFE0u;
constexpr float kPi = 3.14159265f, kNoStick = 6.2831855f;

float ldf(std::uint32_t a) { return std::bit_cast<float>(ld32(a)); }
void stf(std::uint32_t a, float v) { st32(a, std::bit_cast<std::uint32_t>(v)); }
float wrap(float a) { return std::remainder(a, 2 * kPi); }
bool scene() { const std::uint32_t f = ld32(kFlags); return (f & 0xCu) != 0 && !(f & 0x20u); }

bool telling() {
    static const bool on = std::getenv("PS2_CONTROLS_LOG") != nullptr;   // (test aid)
    return on;
}

// Runs one of the game's routines on a copy of the CPU: only what it does to memory stays.
Cpu g_guest;
std::uint32_t call(const Cpu &c, std::uint32_t fn, std::initializer_list<std::uint32_t> args, float first = 0) {
    Cpu &w = g_guest;
    w = c;
    w.budget = 0x40000000;
    std::uint32_t r = 4;
    for (const std::uint32_t a : args) set32(w.r[r++], a);
    set32(w.r[29], (c.r[29].w[0] - 0x200u) & ~15u);
    w.f[12] = std::bit_cast<std::uint32_t>(first);
    set32(w.r[31], kSentinel);
    w.pc = fn;
    while (w.pc != kSentinel) {
        if (w.pc & kUnwind) {
            halt("the horse left the translated code");
            break;
        }
        dispatch(w, 0, 0);
    }
    return w.r[2].w[0];
}

// --- turning in an attack ---

// s0 = who, attacking. Whether the turn of this frame is settled here.
bool turn(std::uint32_t who) {
    if (settings::get().turn_lock || ld8(who + kKind) != 0 || ld32(who + kHorse) != 0 || scene()) return false;
    if ((ld32(ld32(who + kRow) + 4) & 0x4001u) == 0x4001u) return false;   // (holds on to somebody: the two stay together)
    const float to = ldf(who + kStick);
    if (to == kNoStick) return false;
    stf(who + kTurnTo, to);
    stf(who + kTurnLeft, std::fabs(wrap(to - ldf(who + kFacing))) / 0.08726647f + 1.0f);
    return true;
}

// --- the horse ---

struct Spot { float x, y, z; };
constexpr int kTrail = 96;
constexpr float kStride = 60.0f;   // between two places of the trail

struct Call {
    Spot trail[kTrail] = {};    // where the player walked: a horse can walk there too
    int walked = 0;             // how many of them, the newest last
    std::uint32_t officer = 0;
    bool held = false;
    std::uint32_t horse = 0;    // the one on its way
    int at = -1;                // the place of the trail it runs to, -1: straight to the player
    int frames = 0, stuck = 0;
    float side = 0;             // which side of the player it comes to
    bool braking = false;
    float share = 1;            // how much of its usual way it takes to stop
    Spot last{}, me{};          // the horse and the player, a frame ago
    float vx = 0, vz = 0;       // how the player moves, eased
    bool wants = false;         // the button is still held: to get on
    int charged = -1;           // the Musou gauge when filling it by hand began
    Spot was{};
};
Call g_calls[2];

float apart(const Spot &a, const Spot &b) { return std::hypot(a.x - b.x, a.z - b.z); }
Spot place_of(std::uint32_t who) { return {ldf(who + kSeen), ldf(who + kGround), ldf(who + kSeen + 8)}; }

std::uint32_t scratch(const Cpu &c, int n) { return ((c.r[29].w[0] - 0x100u) & ~15u) + 0x10u * static_cast<std::uint32_t>(n); }
void put(std::uint32_t at, const Spot &p) { stf(at, p.x), stf(at + 4, p.y), stf(at + 8, p.z), stf(at + 12, 1.0f); }

// Nothing in the way of a horse from one place to the other, as the game sees it for one without a rider.
bool clear(const Cpu &c, const Spot &from, const Spot &to) {
    put(scratch(c, 0), from), put(scratch(c, 1), to);
    return call(c, kWall, {scratch(c, 2), scratch(c, 3), scratch(c, 0), scratch(c, 1), 1u}) == 0;
}
float ground(const Cpu &c, const Spot &p) {
    put(scratch(c, 0), p);
    call(c, kHeight, {scratch(c, 0), scratch(c, 1), scratch(c, 2), 0u});
    return std::bit_cast<float>(std::bit_cast<std::uint32_t>(g_guest.f[0]));
}
bool in_sight(const Cpu &c, int view, const Spot &p) {
    put(scratch(c, 0), {p.x, p.y - 100.0f, p.z});
    return call(c, kInSight, {static_cast<std::uint32_t>(view), scratch(c, 0)}) != 0;
}
// Whether the ground goes from one place to the other without a drop.
bool level(const Cpu &c, const Spot &from, const Spot &to) {
    const int n = static_cast<int>(apart(from, to) / 100.0f) + 1;
    float last = from.y;
    for (int i = 1; i <= n; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(n);
        const float y = ground(c, {from.x + (to.x - from.x) * t, last, from.z + (to.z - from.z) * t});
        if (std::fabs(y - last) > 70.0f) return false;
        last = y;
    }
    return true;
}
bool can_run(const Cpu &c, const Spot &from, const Spot &to) { return clear(c, from, to) && level(c, from, to); }

// Where a horse sets out from: out of sight behind the camera, or back on the way the player came, or beside them.
Spot start(const Cpu &c, int n, const Call &s, const Spot &me, int &at) {
    at = -1;
    const std::uint32_t eye = kEye + static_cast<std::uint32_t>(n) * kCameraSize;
    const float ex = ldf(eye) - me.x, ez = ldf(eye + 8) - me.z, away = std::hypot(ex, ez);
    if (away > 1.0f)
        for (const float far : {1300.0f, 1000.0f, 800.0f})
            for (const float side : {0.3f, -0.3f, 0.0f}) {
                const float a = std::atan2(ex, ez) + side;
                Spot p{me.x + std::sin(a) * far, me.y, me.z + std::cos(a) * far};
                p.y = ground(c, p);
                if (can_run(c, me, p) && clear(c, p, me) && !in_sight(c, n, p)) return p;
            }
    for (int i = s.walked - 1; i >= 0; --i)
        if (apart(s.trail[i], me) > 600.0f && !in_sight(c, n, s.trail[i])) return at = i, s.trail[i];
    for (const float side : {0.5f * kPi, -0.5f * kPi, kPi, 0.0f}) {
        const float a = (away > 1.0f ? std::atan2(ex, ez) : 0.0f) + side;
        Spot p{me.x + std::sin(a) * 170.0f, me.y, me.z + std::cos(a) * 170.0f};
        p.y = ground(c, p);
        if (can_run(c, me, p)) return p;
    }
    return me;
}

void set_down(const Cpu &c, std::uint32_t horse, const Spot &p, const Spot &towards) {
    if (ld8(horse + kInView)) call(c, kLeaveSlot, {horse});   // (it gets a place among those drawn again when it is in sight)
    for (const std::uint32_t at : {kPlace, kSeen, kSeen + 0x10}) put(horse + at, p);
    stf(horse + kGround, p.y), stf(horse + kGround + 4, p.y), stf(horse + kGround + 8, p.y);
    if (apart(p, towards) <= 200.0f) return;
    stf(horse + kFacing, std::atan2(towards.x - p.x, towards.z - p.z));
    call(c, kBegin, {7u, horse});   // (galloping already: from rest it takes a second)
}

std::uint32_t horses(const Cpu &c) { return ld32(c.r[28].w[0] - 0x7ED8u); }
void let_go(std::uint32_t horse) { st16(horse + kStickX, 0), st16(horse + kStickZ, 0), st32(horse + kKeys, 0); }

// A horse for a player without one.
std::uint32_t make(const Cpu &c, std::uint32_t officer, const Spot &p) {
    const std::uint32_t own = ld8(officer + kOwnKind);
    for (const std::uint32_t kind : {own < 6u ? own : 0u, 0u}) {
        std::uint32_t free = 0;
        for (std::uint32_t i = 0, h = horses(c); i < kHorses && !free; ++i, h += kHorseSize)
            if (!ld32(h + kUsed)) free = h;
        if (!free) return 0;
        put(scratch(c, 0), p), put(scratch(c, 1), p), put(scratch(c, 2), {0, 0, 0});
        const std::uint32_t horse = call(c, kMake, {kind, scratch(c, 0), scratch(c, 1), scratch(c, 2)});
        if (horse != free) return 0;
        st32(horse + kRider, 0), st16(horse + kAlone, 0);
        let_go(horse);
        if (call(c, kMayRide, {officer, horse})) {
            st32(horse + kOwner, officer);
            return horse;
        }
        st32(horse + kUsed, 0);   // (it would throw them)
    }
    return 0;
}

void summon(const Cpu &c, int n, std::uint32_t player, std::uint32_t officer, Call &s) {
    const Spot me = place_of(officer);
    std::uint32_t horse = ld32(player + 0x30u);
    if (horse && (!ld32(horse + kUsed) || ld32(horse + kOwner) != officer)) horse = 0;
    if (horse && ld32(horse + kRider)) return;   // (somebody rides it)
    int at = -1;
    if (horse && apart(place_of(horse), me) < 200.0f && ld8(horse + kInView)) return;   // (it is here)
    if (!horse) {
        const Spot from = start(c, n, s, me, at);
        if (!(horse = make(c, officer, from))) return;
        st32(player + 0x30u, horse);
        set_down(c, horse, from, at < 0 ? me : s.trail[std::min(at + 5, s.walked - 1)]);
    } else {
        const Spot from = place_of(horse);
        if (apart(from, me) > 1600.0f || !can_run(c, from, me)) {
            const Spot to = start(c, n, s, me, at);
            set_down(c, horse, to, at < 0 ? me : s.trail[std::min(at + 5, s.walked - 1)]);
        }
    }
    s.horse = horse, s.at = at, s.frames = 0, s.stuck = 0, s.side = 0, s.braking = false, s.was = place_of(horse);
    if (telling()) std::fprintf(stderr, "[horse] f%llu player %d: horse %08X kind %u, %.0f away, trail %d\n", static_cast<unsigned long long>(frame_count()), n + 1, horse, ld16(horse + 0x20Au), apart(s.was, me), at);
}

constexpr float kToStop = 560.0f;   // how far a horse goes on when it stops

// Turns a horse more tightly than the game does (0x14F7D0, in the same way), or it would circle the player.
void turn_more(std::uint32_t h, const Spot &to) {
    const float x = ldf(h + kSeen), z = ldf(h + kSeen + 8), a = std::clamp(wrap(std::atan2(to.x - x, to.z - z) - ldf(h + kFacing)), -0.05f, 0.05f);
    const float dx = ldf(h + kPlace) - x, dz = ldf(h + kPlace + 8) - z, sine = std::sin(a), cosine = std::cos(a);
    stf(h + kFacing, wrap(ldf(h + kFacing) + a));
    stf(h + kPlace, x + dz * sine + dx * cosine);
    stf(h + kPlace + 8, z + dz * cosine - dx * sine);
}

// One frame of the way: the stick points along the trail, or to a place beside the player.
void ride(const Cpu &c, std::uint32_t officer, Call &s) {
    const std::uint32_t h = s.horse;
    if (!ld32(h + kUsed) || ld32(h + kOwner) != officer || ld32(h + kRider) || ld32(officer + kHorse)) {
        if (ld32(h + kUsed) && !ld32(h + kRider)) let_go(h);
        s.horse = 0;
        return;
    }
    const Spot me = place_of(officer);
    Spot it = place_of(h);
    const bool running = std::hypot(s.vx, s.vz) > 4.0f;
    const float far = apart(me, it);
    if (telling() && s.frames % 15 == 0) std::fprintf(stderr, "[horse] f%llu %.0f away, move %u, at %.0f %.0f %.0f, seen %u%s%s\n", static_cast<unsigned long long>(frame_count()), far, ld16(h + kMove), it.x, it.y, it.z, ld8(h + kInView), running ? ", running" : "", s.braking ? ", braking" : "");
    ++s.frames;
    const bool seen = ld8(h + kInView) != 0;
    if (s.braking && !seen) {   // (out of the picture a horse that stops does not move at all)
        s.braking = false;
        call(c, kBegin, {far < 260.0f ? 0u : 7u, h});
        if (far < 260.0f) {
            s.horse = 0;
            return;
        }
    }
    if (s.braking) {
        let_go(h);
        if (const std::uint32_t move = ld16(h + kMove); move <= 2) {   // it stands
            s.braking = false;
            if (far < 260.0f || s.frames > 1200) s.horse = 0;
            s.side = 0;
            return;
        }
        const float x = (it.x - s.last.x) * (s.share - 1.0f), z = (it.z - s.last.z) * (s.share - 1.0f);
        for (const std::uint32_t at : {kPlace, kSeen}) stf(h + at, ldf(h + at) + x), stf(h + at + 8, ldf(h + at + 8) + z);
        s.last = place_of(h);
        return;
    }
    if (s.frames % 30 == 0) {
        s.stuck = apart(it, s.was) < 60.0f ? s.stuck + 1 : 0;
        s.was = it;
        if (s.stuck >= 3) {   // it does not get through: beside the player, then
            let_go(h);
            s.horse = 0;
            Spot p = me;
            for (const float side : {0.5f * kPi, -0.5f * kPi, kPi, 0.0f}) {
                const float a = ldf(officer + kFacing) + side;
                const Spot q{me.x + std::sin(a) * 170.0f, me.y, me.z + std::cos(a) * 170.0f};
                if (can_run(c, me, q)) {
                    p = {q.x, ground(c, q), q.z};
                    break;
                }
            }
            set_down(c, h, p, me);
            return;
        }
    }
    // The side it comes to is settled once, from the way it comes.
    const float ux = far > 1.0f ? (me.x - it.x) / far : 0.0f, uz = far > 1.0f ? (me.z - it.z) / far : 0.0f;
    const auto beside = [&](float side) { return Spot{me.x + uz * side, me.y, me.z - ux * side}; };
    if (s.side == 0) s.side = clear(c, me, beside(150.0f)) ? 130.0f : clear(c, me, beside(-150.0f)) ? -130.0f : 1.0f;
    const Spot goal = far > 150.0f ? beside(s.side) : it;
    if (s.at >= 0 && s.frames % 10 == 0 && can_run(c, it, me)) s.at = -1;
    while (s.at >= 0 && apart(s.trail[s.at], it) < 300.0f) s.at = s.at + 1 < s.walked ? s.at + 1 : -1;
    Spot to = s.at >= 0 ? s.trail[s.at] : goal;
    if (s.at < 0) {
        const float left = apart(goal, it), way = std::atan2(goal.x - it.x, goal.z - it.z);
        const bool ahead = left < 60.0f || std::fabs(wrap(way - ldf(h + kFacing))) < 0.3f;
        if (!seen && ((!running && left < 80.0f) || s.frames > 1200)) {
            let_go(h);
            call(c, kBegin, {0u, h});
            s.horse = 0;
            return;
        }
        if (seen && ((!running && left < kToStop && ahead) || s.frames > 1200)) {
            s.braking = true, s.share = std::clamp(left / kToStop, 0.1f, 1.0f), s.last = it;
            let_go(h);
            return;
        }
        if (running) to.x += s.vx * 25.0f, to.z += s.vz * 25.0f;   // (along with the player)
        if (far < 1000.0f && ld16(h + kMove) == 7u) turn_more(h, to);
    }
    const float x = to.x - it.x, z = to.z - it.z, all = std::max(1.0f, std::hypot(x, z));
    st16(h + kStickX, static_cast<std::uint16_t>(static_cast<std::int16_t>(x / all * 100.0f)));
    st16(h + kStickZ, static_cast<std::uint16_t>(static_cast<std::int16_t>(z / all * 100.0f)));
    st32(h + kKeys, 0);
}

void follow(Call &s, std::uint32_t officer) {
    const Spot me = place_of(officer);
    if (s.officer != officer || (s.walked && apart(me, s.trail[s.walked - 1]) > 600.0f)) s.walked = 0, s.officer = officer, s.at = -1, s.me = me;
    s.vx += (me.x - s.me.x - s.vx) * 0.2f, s.vz += (me.z - s.me.z - s.vz) * 0.2f, s.me = me;
    if (std::fabs(ldf(officer + kPlace + 4) - me.y) > 5.0f) return;   // (in the air)
    if (s.walked && apart(me, s.trail[s.walked - 1]) < kStride) return;
    if (s.walked == kTrail) {
        std::copy(s.trail + 1, s.trail + kTrail, s.trail);
        --s.walked;
        if (s.at > 0) --s.at;
    }
    s.trail[s.walked++] = me;
}

// The button is still held and the horse stands beside the player: on, as with the game's own button (0x142FB0, 0x141880).
void get_on(const Cpu &c, std::uint32_t officer, std::uint32_t horse) {
    if (ld16(officer + kMove) != 0 || ld16(horse + kMove) > 2u || ld32(horse + kRider) || apart(place_of(officer), place_of(horse)) > 198.0f) return;
    const std::uint32_t keys = ld32(officer + kKeys);
    st32(officer + kKeys, keys | 0x20u);
    const std::uint32_t move = call(c, kGetOn, {officer});
    st32(officer + kKeys, keys);
    if (move != 0x1FFu) call(c, kGoTo, {move, officer}, ldf(officer));
}

// charge_reward: the gauge filled by hand, from half or less, in one go: attack, defense or speed as the game's items
// give them, and an eighth of the player's life.
void reward(const Cpu &c, int n, std::uint32_t officer, Call &s) {
    const std::uint32_t move = ld16(officer + kMove);
    if (move != 0x78u && move != 0x79u && move != 0x7Eu) return void(s.charged = -1);
    const int now = static_cast<std::int16_t>(ld16(officer + kGauge)), full = static_cast<std::int16_t>(ld16(officer + kFullGauge));
    if (s.charged < 0) s.charged = now;
    if (telling() && frame_count() % 60 == 0) std::fprintf(stderr, "[gauge] f%llu %d of %d, from %d\n", static_cast<unsigned long long>(frame_count()), now, full, s.charged);
    if (now < full || s.charged > full) return;
    if (s.charged * 2 <= full) {
        static std::uint32_t dice = 0x2545F491u;   // not the game's: its own must not notice
        dice ^= dice << 13, dice ^= dice >> 17, dice ^= dice << 5;
        const std::uint32_t item = 0x13u + (dice ^ static_cast<std::uint32_t>(frame_count())) % 3u;
        call(c, kGiveItem, {item, officer});
        call(c, kGiveLife, {officer, static_cast<std::uint32_t>(static_cast<std::int16_t>(ld16(officer + kFullLife)) * 10 / 8)});
        if (telling()) std::fprintf(stderr, "[reward] f%llu player %d: item %X, life %d, flags %X\n", static_cast<unsigned long long>(frame_count()), n + 1, item, ld16(officer + kHealth), ld32(officer + 0x198u));
    }
    s.charged = 0x7FFF;   // (once)
}

// KO MORALE. Morale is kept for each of a side's twelve commanders.
constexpr std::uint32_t kCommanders = 0x00331300u, kCommanderSize = 0x240u, kSquads = 0x002F2570u, kSquadSize = 0x48u, kSideSquads = 0x47B8u, kMostMorale = 899;
constexpr std::uint32_t kAddMorale = 0x001593F0u, kDice = 0x0023C330u;
int dice(const Cpu &c, int sides) { return static_cast<int>(static_cast<std::uint64_t>(call(c, kDice, {})) * static_cast<std::uint64_t>(sides) >> 31); }

// Whether the game's own rule is left out.
bool beaten(const Cpu &c, int count, std::uint32_t commander, std::uint32_t who) {
    const int mode = settings::get().options[settings::kOptMorale];
    if (!mode || ld8(who + 0x34u) != 0 || ld8(0x0033490Cu) == 0x21u || (count % 1000 == 0 && commander != 0xFFu)) return false;
    const bool lucky = dice(c, 4) == 0;
    if (telling()) std::fprintf(stderr, "[morale] f%llu %d beaten: %s\n", static_cast<unsigned long long>(frame_count()), count, lucky ? "yes" : "no");
    if (!lucky) return true;
    std::uint32_t can[12];
    int n = 0;
    for (std::uint32_t i = 0; i < 12; ++i) {   // (the ones 0x158E80 counts)
        const std::uint32_t at = kCommanders + i * kCommanderSize, plan = ld32(kSquads + ld8(at + 0x220u) * kSquadSize);
        if (ld8(at + 0x222u) || !plan) continue;
        const std::uint32_t kind = ld8(plan + 0x15u);
        if (kind != 1 && kind != 2 && kind != 4 && ld16(at + 0x232u) < kMostMorale && (mode != 2 || ld16(at + 0x232u))) can[n++] = i;   // (0: not in the battle yet)
    }
    if (!n) return true;
    const std::uint32_t by = mode == 3 ? kMostMorale : 100u, one = can[mode == 2 ? dice(c, n) : 0];
    for (int k = 0; k < n; ++k)
        if (mode != 2 || can[k] == one) call(c, kAddMorale, {0, can[k], by});
    return true;
}

// Once a frame. PS2_KO_NEXT=<n> (test aid): the next one the player beats is always number n.
void morale_frame() {
    static const char *next = std::getenv("PS2_KO_NEXT");
    if (telling() && frame_count() % 30 == 0) {
        std::string s;
        for (std::uint32_t i = 0; i < 12; ++i) s += ' ' + std::to_string(ld16(kCommanders + i * kCommanderSize + 0x232u));
        std::fprintf(stderr, "[morale] f%llu%s\n", static_cast<unsigned long long>(frame_count()), s.c_str());
    }
    const std::uint32_t me = ld16(kPlayers + 0x12u) ? ld32(kPlayers + 0x24u) : 0;
    if (next && me) st16(kSquads + ld8(me + 0x234u) * kSideSquads + ld8(me + 0x239u) * kSquadSize + 0x42u, static_cast<std::uint16_t>(std::atoi(next) - 1));
}

// HORSE PICKUP. The game takes up what lies within 110 of the middle of somebody's body, up and down as well, and does not ask
// whether they ride: in the saddle they are 150 to 200 above it. So for a rider it looks once more, from where their middle would be on foot.
void pick_up(const Cpu &c, std::uint32_t player, std::uint32_t officer) {
    const std::uint32_t horse = ld32(officer + kHorse);
    if (!horse || ld8(officer + 0x23Au) || !ld16(officer + kHealth)) return;
    const std::uint32_t height = ld32(officer + kSeen + 4);
    stf(officer + kSeen + 4, ldf(horse + kGround) - 80.0f);
    call(c, kTakeUp, {player});
    st32(officer + kSeen + 4, height);
}

// Once a frame of a battle, before the game moves the horses.
void frame(const Cpu &c) {
    for (int n = 0; n < 2; ++n) {
        Call &s = g_calls[n];
        const std::uint32_t player = kPlayers + static_cast<std::uint32_t>(n) * kPlayerSize, officer = ld16(player + 0x12u) ? ld32(player + 0x24u) : 0;
        const std::uint32_t mode = settings::get().horse_call;
        // Up on the D-pad comes from the keyboard's arrow as well, with the stick pushed: that one still walks.
        const bool up = mode == 2 && (iop::sio2::buttons(n) & 0x10u) && std::abs(static_cast<int>(iop::sio2::axis(n, 3)) - 128) < 40;
        const bool held = (iop::sio2::buttons(n) & 2u) || up, pressed = held && !s.held;
        if (mode == 2 && officer) iop::sio2::hide(n, up ? 0x10u : 0u);
        s.held = held;
        if (!officer || ld8(officer + kKind) != 0) {
            s = {};
            s.held = held;
            continue;
        }
        if (scene()) continue;
        if (telling() && n == 0 && frame_count() % 4 == 0)
            std::fprintf(stderr, "[you] f%llu move %u frame %.0f facing %.2f stick %.2f nearest %.0f at %.0f %.0f %.0f riding %d horse %.0f %.0f move %u\n", static_cast<unsigned long long>(frame_count()), ld16(officer + kMove), ldf(officer), ldf(officer + kFacing),
                         ldf(officer + kStick), ldf(officer + 0x1C4u), ldf(officer + kSeen), ldf(officer + kGround), ldf(officer + kSeen + 8), ld32(officer + kHorse) != 0, ldf(ld32(player + 0x30u) + kSeen) - ldf(officer + kSeen), ldf(ld32(player + 0x30u) + kSeen + 8) - ldf(officer + kSeen + 8), ld16(ld32(player + 0x30u) + kMove));
        // PS2_CONTROLS_ITEM=<kind>[:<ahead>] (test aid): every second a thing of that kind lies at the player's feet, or that far ahead; what becomes of it.
        static const char *thing = std::getenv("PS2_CONTROLS_ITEM");
        if (thing && n == 0) {
            constexpr std::uint32_t kThings = 0x00326C70u, kThing = 0x3D0u;
            static std::uint32_t lies = 0;
            const char *beside = std::strchr(thing, ':');
            const std::uint64_t f = frame_count();
            if (f % 60 == 0) {
                for (std::uint32_t i = 0; i < 20; ++i) st32(kThings + i * kThing + 0x3C0u, 0);
                const std::uint32_t at = (c.r[29].w[0] - 0x80u) & ~15u;
                for (std::uint32_t i = 0; i < 4; ++i) st32(at + 4 * i, ld32(officer + kSeen + 4 * i));
                if (beside) stf(at, ldf(at) + static_cast<float>(std::atof(beside + 1)) * std::sin(ldf(officer + kFacing))), stf(at + 8, ldf(at + 8) + static_cast<float>(std::atof(beside + 1)) * std::cos(ldf(officer + kFacing)));
                call(c, 0x00152190u, {static_cast<std::uint32_t>(std::atoi(thing)), at, 0xFFFFu, 0});
                lies = kThings;
            } else if (lies && (f % 60 == 1 || f % 60 == 59)) {
                std::fprintf(stderr, "[item] f%llu riding %d at %.0f %.0f (thing %.0f %.0f) seen y %.0f ground %.0f item y %.0f: %s\n", static_cast<unsigned long long>(f), ld32(officer + kHorse) != 0, ldf(officer + kSeen), ldf(officer + kSeen + 8), ldf(lies + 0x3B0u), ldf(lies + 0x3B8u), ldf(officer + kSeen + 4), ldf(officer + kGround), ldf(lies + 0x3B4u), ld32(lies + 0x3C0u) ? "lies" : "taken");
            }
        }
        follow(s, officer);
        if (settings::get().options[settings::kOptPickup]) pick_up(c, player, officer);
        if (pressed && settings::get().horse_call && !ld32(officer + kHorse) && ld16(officer + kHealth)) summon(c, n, player, officer, s);
        if (pressed) s.wants = settings::get().horse_call != 0;
        if (!held || ld32(officer + kHorse)) s.wants = false;
        if (s.horse) ride(c, officer, s);
        else if (const std::uint32_t mine = ld32(player + 0x30u); s.wants && mine && ld32(mine + kUsed) && ld32(mine + kOwner) == officer) get_on(c, officer, mine);
        if (settings::get().options[settings::kOptReward]) reward(c, n, officer, s);
    }
}

}

bool on_break(Cpu &c, std::uint32_t pc) {
    if (pc == kTurnBreak) {
        set32(c.r[3], &c == &g_cpu && turn(c.r[16].w[0]) ? 1u : 0u);
        return true;
    }
    if (pc == kBeatenBreak) {
        if (&c == &g_cpu && beaten(c, static_cast<int>(c.r[16].w[0]), c.r[17].w[0], c.r[18].w[0])) set32(c.r[17], 0xFFu);   // (no commander: no 50 for the officer)
        return true;
    }
    if (pc != kHorsesBreak) return false;
    if (&c == &g_cpu) bars::always_shown(), morale_frame(), frame(c);
    return true;
}

}
