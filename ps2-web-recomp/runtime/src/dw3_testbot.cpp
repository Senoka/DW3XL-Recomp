// DW3 XL test bot: drives player 1's controller from game state so test runs walk into fights on
// their own (PS2_DW3_BOT=1). It is a steering script, not the game's officer AI (the game decides
// pad control by something other than the character's CPU flag; see the plan doc).
//
// Character records: the soldier pool (pointer at gp-0x7B30 = 0x2D0640), 240 x 0x290 bytes.
//   +0x044 float facing (radians)       +0x050 / +0x058 float x / z position
//   +0x21C u16 current HP              +0x232 u8 kind (0 player, 1 bodyguard, 3 officer, 6 horse, 7 soldier)
//   +0x234 u8 army                      +0x238 u8 0x4A = empty record
// The d-pad moves the player in 8 directions relative to the camera, and the player then faces the
// way he moves. The bot learns, from what it sees: the angle convention (which atan2 form of the
// position change matches the facing), the turn sign of "right", and the camera direction (facing
// minus the held direction's offset). Each frame it holds the d-pad direction closest to the
// nearest living enemy, attacks in bursts when close, and takes a random detour when stuck.
#include "ps2/memory.hpp"
#include "ps2/settings.hpp"
#include "ps2/system.hpp"
#include "iop/sio2.hpp"

#include <cmath>
#include <vector>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ps2::sound { extern std::uint32_t g_struck_by; }

namespace ps2::dw3bot {

namespace {

constexpr std::uint32_t kPoolPointer = 0x002D0640, kRecord = 0x290, kRecords = 240;
constexpr std::uint16_t kUp = 1u << 4, kRight = 1u << 5, kDown = 1u << 6, kLeft = 1u << 7, kSquare = 1u << 15;
// d-pad direction k (k * 45 degrees clockwise from up)
constexpr std::uint16_t kDirs[8] = {kUp, kUp | kRight, kRight, kDown | kRight, kDown, kDown | kLeft, kLeft, kUp | kLeft};
constexpr float kPi = 3.14159265f, kStep = kPi / 4;

float f32(std::uint32_t a) {
    const std::uint32_t w = ld32(a);
    float f;
    std::memcpy(&f, &w, 4);
    return f;
}

float wrap(float a) {
    if (!(std::fabs(a) < 1.0e4f)) {
        static bool told = false;
        if (!told) std::fprintf(stderr, "[bot] an angle of %g\n", static_cast<double>(a)), told = true;
        return 0;
    }
    return std::remainder(a, 2 * kPi);
}

// Angle conventions tried for "direction of a vector (dx, dz)"; the one matching the facing wins.
float convention(int c, float dx, float dz) {
    const float a = (c & 1) ? std::atan2(dx, dz) : std::atan2(dz, dx);
    const float b = (c & 2) ? -a : a;
    return wrap((c & 4) ? b + kPi : b);
}

struct Bot {
    int conv = -1;             // learned angle convention, -1 = unknown
    float sign = 0;            // +1 or -1: facing change of "right"; 0 = unknown
    float camera = 0;          // facing when "up" is held
    bool camera_known = false;
    int dir = 0, held = 0;     // d-pad direction being held and for how many frames
    float hx = 0, hz = 0;      // position when the hold started
    int detour = 0;            // frames left of a random detour
    float sx = 0, sz = 0;      // position at the last stuck check
    std::uint64_t frame = 0;
    std::uint32_t chasing = 0;   // target record being chased
    float closest = 0;           // best distance reached to it
    std::uint64_t since = 0;     // frame of the last improvement
    std::uint32_t skip[8] = {};  // unreachable targets (behind walls), ignored until skip_until
    std::uint64_t skip_until[8] = {};
};
Bot g;

}

void st_f32(std::uint32_t a, float f) {
    std::uint32_t w;
    std::memcpy(&w, &f, 4);
    st32(a, w);
}

// PS2_DW3_WIN=1 (with the bot): wins battles quickly, through the game's own victory, to test what
// comes after a stage. While a battle runs, every enemy's health is held at 1, so the bot's first
// real hit defeats him, and every ten seconds the player is put next to the nearest enemy officer
// in the soldier pool (the bot then walks the last steps and strikes). Once a battle has been seen
// and its clock stands still (victory, review, results, items, save, briefing, cutscenes), it taps
// Cross, and every fourth time Start, to move through the screens into the next battle.
bool win_aid(std::uint32_t pool, std::uint32_t player) {
    static const bool on = std::getenv("PS2_DW3_WIN") != nullptr;
    if (!on) return false;
    // PS2_DW3_WIN_KO=<n>: the first player has beaten n people, as the results and the rules for new officers read it.
    static const char *const beaten = std::getenv("PS2_DW3_WIN_KO");
    if (beaten) st32(0x00334944u, static_cast<std::uint32_t>(std::atoi(beaten)));
    static bool seen_battle = std::atoi(std::getenv("PS2_DW3_WIN")) >= 2;  // 2: started from a state saved after a battle
    static std::uint64_t ticks = 0, absent = 0, battles = 0;
    ++ticks;
    // A battle is running while its clock (0x334900) ticks; it stands still in cutscenes, on the
    // pause, victory and review screens and in the menus between stages, where the player's record
    // can still be in the pool.
    static std::uint32_t clock_was = 0;
    static std::uint64_t clock_moved = 0;
    const std::uint32_t clock = ld32(0x00334900u);
    if (clock != clock_was) clock_was = clock, clock_moved = ticks;
    if (player && ticks - clock_moved > 240) player = 0;  // four seconds: officer entrances stop it for a moment
    if (!player) {
        if (!seen_battle) return false;
        if (absent++ == 0) std::fprintf(stderr, "[win] vblank %llu: battle %llu is not running (clock stopped or no player): tapping through\n", static_cast<unsigned long long>(ticks), static_cast<unsigned long long>(battles));
        // Every 60 vblanks: Left, Start, Cross. Left first because the save screens' questions
        // ("format?", "continue without saving?") start on NO; Start before Cross because on the
        // briefing screen Start moves to START (Cross alone would open the equipment menu and stay).
        // For the first ten seconds only Cross: a scene inside a battle stops the clock too, and
        // Start there would open the pause screen as soon as it ends.
        const std::uint64_t phase = absent % 60;
        const bool start_too = absent > 600;
        iop::sio2::set_buttons(0, phase < 3 ? std::uint16_t(1u << 7) : phase >= 14 && phase < 17 && start_too ? std::uint16_t(1u << 3) : phase >= 28 && phase < 31 ? std::uint16_t(1u << 14) : std::uint16_t(0));
        return true;
    }
    if (!seen_battle || absent > 120) {
        ++battles;
        std::fprintf(stderr, "[win] vblank %llu: battle %llu has a player on the field\n", static_cast<unsigned long long>(ticks), static_cast<unsigned long long>(battles));
    }
    seen_battle = true;
    absent = 0;
    const std::uint8_t army = ld8(player + 0x234);
    const float px = f32(player + 0x50), pz = f32(player + 0x58);
    std::uint32_t officer = 0, enemies = 0, officers = 0;
    float best = 1e30f;
    for (std::uint32_t i = 0; i < settings::kMaxPool; ++i) {
        const std::uint32_t r = pool + i * kRecord;
        if (ld8(r + 0x238) == 0x4A || ld8(r + 0x234) == army) continue;
        const std::uint8_t kind = ld8(r + 0x232);
        if (kind == 0 || kind == 6) continue;
        const auto hp = static_cast<std::int16_t>(ld16(r + 0x21C));
        if (hp <= 0) continue;
        ++enemies;
        if (hp > 1) st16(r + 0x21C, 1);
    }
    // Enemy officers that are not near the player are not in the pool: they are in the stage's unit
    // list (0x2F2570, 255 entries of 0x48 bytes per army: +0 definition, +4/+8 position, +0x2A
    // people left, +0x3D gone). A definition with 4 at +0x13 is a named officer.
    // The unit's kind is byte +0x12 of its definition: 0 the player's own, 2 an army's commander,
    // 3 an officer, 4 and up lieutenants, sergeants and troops. Beating the commander wins most
    // stages, so he comes first, then the officers, then whoever is left.
    float ox = 0, oz = 0;
    for (std::uint32_t want = 2; want <= 4 && !officer; ++want)
        for (std::uint32_t a = 0; a < 2; ++a)
            for (std::uint32_t i = 0; i < 255; ++i) {
                const std::uint32_t u = 0x002F2570u + (a * 255u + i) * 0x48u, def = ld32(u);
                if (def < 0x00100000u || def >= kRamSize || ld8(u + 0x34) == army || ld8(u + 0x3D) || !ld8(u + 0x2A)) continue;
                const std::uint32_t kind = ld8(def + 0x12);
                if (kind == 0 || (want < 4 ? kind != want : kind < 4)) continue;
                ++officers;
                const float x = f32(u + 4), z = f32(u + 8), d = (x - px) * (x - px) + (z - pz) * (z - pz);
                if (d < best) best = d, officer = u, ox = x, oz = z;
            }
    static bool none_left = false;
    if (officers == 0 && !none_left) std::fprintf(stderr, "[win] vblank %llu: battle %llu: no enemy units left\n", static_cast<unsigned long long>(ticks), static_cast<unsigned long long>(battles));
    none_left = officers == 0;
    if (ticks % 300 == 0) {
        std::fprintf(stderr, "[win] vblank %llu: %u enemies in the pool, %u enemy units of the kind to go for next (commander, officers, the rest), nearest %.0f away\n", static_cast<unsigned long long>(ticks), enemies, officers,
                     officer ? static_cast<double>(std::sqrt(best)) : -1.0);
        if (officer && best > 1200.0f * 1200.0f) {
            const float x = ox + 300.0f, z = oz;
            st_f32(player + 0x50, x), st_f32(player + 0x150, x), st_f32(player + 0x58, z), st_f32(player + 0x158, z);
        }
    }
    return false;
}

// PS2_DW3_DROP=1: the player (the bot, or the game's AI) is put down among the enemies (350 units from the one with the most of them around
// him), again whenever none is near for five seconds, and healed when half his life is gone: a long, steady
// measure of how hard they are on a player.
void drop() {
    static const bool on = std::getenv("PS2_DW3_DROP") != nullptr;
    static std::uint64_t frame = 0;
    static const std::uint64_t from = [] { const char *e = std::getenv("PS2_DW3_DROP_AT"); return e ? std::strtoull(e, nullptr, 10) : 30ull; }();
    if (!on || ++frame < from) return;
    const std::uint32_t pool = ld32(0x002D0640u), player = ld32(0x004B03A0u + 0x24u);
    if (pool < 0x00100000u || player < pool || player >= pool + kRecords * kRecord) return;
    const float px = f32(player + 0x50), pz = f32(player + 0x58);
    static std::uint64_t busy = 0;
    const std::uint8_t mine = ld8(player + 0x234);
    std::vector<std::array<float, 3>> foes, friends;   // (PS2_DW3_DROP=2: where both sides are thickest)
    static const bool mixed = std::getenv("PS2_DW3_DROP") && std::getenv("PS2_DW3_DROP")[0] == '2';
    bool near = false;
    for (std::uint32_t i = 0; i < kRecords; ++i) {
        const std::uint32_t r = pool + i * kRecord;
        if (ld8(r + 0x238) != 0x4A && ld8(r + 0x234) == mine && !ld8(r + 0x23A) && ld8(r + 0x232) == 7) friends.push_back({f32(r + 0x50), f32(r + 0x58), 0.0f});
        if (ld8(r + 0x238) == 0x4A || ld8(r + 0x234) > 1 || ld8(r + 0x234) == mine || ld8(r + 0x23A) || ld8(r + 0x232) != 7 || static_cast<std::int16_t>(ld16(r + 0x21C)) <= 0) continue;
        foes.push_back({f32(r + 0x50), f32(r + 0x58), f32(r + 0x54)});
        near |= std::hypot(f32(r + 0x50) - px, f32(r + 0x58) - pz) < 700.0f;
    }
    if (near) busy = frame;
    if (!foes.empty() && (frame == from || frame - busy > 300)) {
        std::size_t best_at = 0;
        int most = -1;
        for (std::size_t i = 0; i < foes.size(); ++i) {
            int n = 0;
            for (const auto &o : foes) n += std::hypot(o[0] - foes[i][0], o[1] - foes[i][1]) < 500.0f;
            if (mixed) {
                int m = 0;
                for (const auto &o : friends) m += std::hypot(o[0] - foes[i][0], o[1] - foes[i][1]) < 500.0f;
                n = std::min(n, m);
            }
            if (n > most) most = n, best_at = i;
        }
        const auto put = [&](std::uint32_t at, float v) { std::uint32_t w; std::memcpy(&w, &v, 4); st32(at, w); };
        const float aside = mixed ? 60.0f : 250.0f, x = foes[best_at][0] + aside, z = foes[best_at][1] + aside;
        for (const std::uint32_t at : {0x50u, 0x150u}) put(player + at, x), put(player + at + 4, foes[best_at][2]), put(player + at + 8, z);
        busy = frame;
        std::fprintf(stderr, "[bot] frame %llu dropped among %d\n", static_cast<unsigned long long>(ps2::frame_count()), most);
    }
    const std::int16_t life = static_cast<std::int16_t>(ld16(player + 0x21C)), full = static_cast<std::int16_t>(ld16(player + 0x220));
    if (life > 0 && life < full / 2) st16(player + 0x21C, static_cast<std::uint16_t>(full));
}

// PS2_DW3_HIT_LOG=<file>: "h frame lost full kind level type attack action distance" for every loss of the
// player's life (who struck him last), and "n frame within150 within300 within600 strikers" twice a second.
void hit_log() {
    static std::FILE *out = [] { const char *e = std::getenv("PS2_DW3_HIT_LOG"); return e ? std::fopen(e, "w") : nullptr; }();
    const std::uint32_t pool = ld32(0x002D0640u), me = ld32(0x004B03A0u + 0x24u);
    if (!out || pool < 0x00100000u || me < pool || me >= pool + kRecords * kRecord) return;
    static int last = -1;
    const int life = static_cast<std::int16_t>(ld16(me + 0x21C)), full = static_cast<std::int16_t>(ld16(me + 0x220));
    const auto far = [&](std::uint32_t r) { return std::hypot(f32(r + 0x50) - f32(me + 0x50), f32(r + 0x58) - f32(me + 0x58)); };
    if (last > 0 && life < last) {
        const std::uint32_t by = sound::g_struck_by;
        std::fprintf(out, "h %llu %d %d %d %d %d %d %d %.0f %d %d %d %d\n", static_cast<unsigned long long>(frame_count()), last - life, full, by ? ld8(by + 0x232) : -1, by ? ld8(by + 0x230) : -1, by ? ld8(by + 0x231) : -1,
                     by ? ld8(by + 0x24A) : -1, by ? static_cast<int>(static_cast<std::int16_t>(ld16(by + 0x3C))) : -1, static_cast<double>(by ? far(by) : -1.0f), by ? ld8(by + 0x237) : -1, by && ld8(by + 0x236) == ld8(me + 0x238) && ld8(by + 0x235) == ld8(me + 0x233), by ? ld8(by + 0x233) : -1, by ? ld8(by + 0x23D) : -1);
        sound::g_struck_by = 0;
    }
    last = life;
    static unsigned tick = 0;
    if (++tick % 30) return;
    int n[6] = {};
    for (std::uint32_t i = 0; i < kRecords; ++i) {
        const std::uint32_t r = pool + i * kRecord;
        if (r != me && ld8(r + 0x238) != 0x4A && ld8(r + 0x234) == ld8(me + 0x234) && !ld8(r + 0x23A) && ld8(r + 0x232) == 7 && static_cast<std::int16_t>(ld16(r + 0x21C)) > 0) n[5] += far(r) < 700;
        if (ld8(r + 0x238) == 0x4A || ld8(r + 0x234) > 1 || ld8(r + 0x234) == ld8(me + 0x234) || ld8(r + 0x23A) || ld8(r + 0x232) == 6 || static_cast<std::int16_t>(ld16(r + 0x21C)) <= 0) continue;
        const float d = far(r);
        n[0] += d < 150, n[1] += d < 300, n[2] += d < 600, n[3] += d < 250 && static_cast<std::int16_t>(ld16(r + 0x3C)) >= 0x96;
        n[4] += (ld8(r + 0x237) == 5 || ld8(r + 0x237) == 6) && ld8(r + 0x236) == ld8(me + 0x238) && ld8(r + 0x235) == ld8(me + 0x233);
    }
    std::fprintf(out, "n %llu %d %d %d %d %d %d\n", static_cast<unsigned long long>(frame_count()), n[0], n[1], n[2], n[3], n[4], n[5]);
    std::fflush(out);
}

// Tests: PS2_DW3_POKE="from-to:address:word;..." (hexadecimal words) keeps words of the game's memory for some frames, to
// enter a stage that is not open yet; PS2_DW3_LIST="frame:p0:p1:p2:what;..." puts a row into the game's list of messages
// and scenes (0x364A90; what = 4: scene p0 + 3 of the stage, 1F: the action at 0x225F80).
void test_pokes() {
    static const char *const pokes = std::getenv("PS2_DW3_POKE"), *const rows = std::getenv("PS2_DW3_LIST");
    if (!pokes && !rows) return;
    const unsigned long long now = ps2::frame_count();
    for (const char *p = pokes; p; p = std::strchr(p, ';'), p = p ? p + 1 : p) {
        unsigned long long from, to;
        unsigned at, word;
        if (std::sscanf(p, "%llu-%llu:%x:%x", &from, &to, &at, &word) == 4 && now >= from && now <= to) st32(at, word);
    }
    static unsigned long long done = 0;
    for (const char *p = rows; p && now != done; p = std::strchr(p, ';'), p = p ? p + 1 : p) {
        unsigned long long when;
        unsigned v[4];
        if (std::sscanf(p, "%llu:%x:%x:%x:%x", &when, &v[0], &v[1], &v[2], &v[3]) != 5 || now != when) continue;
        const std::uint32_t n = ld16(0x003651EEu), row[6] = {v[0], v[1], v[2], 0, 0, v[3]};
        for (std::uint32_t k = 0; k < 6; ++k) st32(0x00364A90u + n * 0x18u + 4 * k, row[k]);
        st16(0x003651EEu, static_cast<std::uint16_t>(n + 1));
        std::fprintf(stderr, "[test] frame %llu: row %u: %X %X %X, %X; stage %u battle %u\n", now, n, v[0], v[1], v[2], v[3], ld8(0x0033490Du), ld8(0x0033490Cu));
    }
    done = now;
}

void step() {
    test_pokes();
    hit_log();
    drop();
    static const bool on = std::getenv("PS2_DW3_BOT") != nullptr;
    if (!on) return;
    ++g.frame;
    const std::uint32_t pool = ld32(kPoolPointer);
    std::uint32_t player = 0;
    if (pool >= 0x00100000u && pool < kRamSize)
        for (std::uint32_t i = 0; i < kRecords && !player; ++i) {
            const std::uint32_t r = pool + i * kRecord;
            if (ld8(r + 0x238) != 0x4A && ld8(r + 0x232) == 0) player = r;
        }
    if (win_aid(pool, player)) return;
    if (!player) return;
    const float px = f32(player + 0x50), pz = f32(player + 0x58), facing = f32(player + 0x44);

    // Learn from the direction held so far (after it has had time to turn the player).
    // Position 10 frames ago, for the direction actually moved.
    static float trail_x[10], trail_z[10];
    const int slot = static_cast<int>(g.frame % 10);
    const float ox = trail_x[slot], oz = trail_z[slot];
    trail_x[slot] = px, trail_z[slot] = pz;
    if (g.held >= 12) {
        const float mx = px - ox, mz = pz - oz;
        if (g.conv < 0 && mx * mx + mz * mz > 60.0f * 60.0f) {
            int best = 0;
            float err = 10;
            for (int c = 0; c < 8; ++c) {
                const float e = std::fabs(wrap(convention(c, mx, mz) - facing));
                if (e < err) err = e, best = c;
            }
            if (err < 0.4f) g.conv = best;
        }
        if (g.dir == 0) {
            g.camera = facing;
            g.camera_known = true;
        } else if (g.camera_known && g.sign == 0 && (g.dir == 2 || g.dir == 6)) {
            const float turn = wrap(facing - g.camera);
            if (std::fabs(std::fabs(turn) - kPi / 2) < 0.4f) g.sign = (turn > 0) == (g.dir == 2) ? 1.0f : -1.0f;
        } else if (g.camera_known && g.sign != 0) {
            g.camera = wrap(facing - g.sign * kStep * static_cast<float>(g.dir));  // track a turning camera
        }
    }

    // Nearest living enemy.
    const std::uint8_t army = ld8(player + 0x234);
    std::uint32_t target = 0;
    float best = 1e30f, tx = 0, tz = 0;
    for (std::uint32_t i = 0; i < kRecords; ++i) {
        const std::uint32_t r = pool + i * kRecord;
        if (ld8(r + 0x238) == 0x4A || ld8(r + 0x234) == army) continue;
        const std::uint8_t kind = ld8(r + 0x232);
        static const bool any_kind = std::getenv("PS2_DW3_WIN") != nullptr;  // officers' kinds too
        if (any_kind ? (kind == 0 || kind == 6) : (kind != 3 && kind != 7)) continue;
        if (static_cast<std::int16_t>(ld16(r + 0x21C)) <= 0) continue;
        bool skipped = false;
        for (int s = 0; s < 8; ++s) skipped |= g.skip[s] == r && g.frame < g.skip_until[s];
        if (skipped) continue;
        const float x = f32(r + 0x50), z = f32(r + 0x58), d = (x - px) * (x - px) + (z - pz) * (z - pz);
        if (d < best) best = d, target = r, tx = x, tz = z;
    }
    const float distance = target ? std::sqrt(best) : 0.0f;
    // No enemy close: follow the nearest allied officer, who marches toward the fighting.
    std::uint32_t leader = 0;
    float lx = 0, lz = 0;
    bool waiting = false;
    if (!target || distance > 2500.0f) {
        float near = 1e30f;
        for (std::uint32_t i = 0; i < kRecords; ++i) {
            const std::uint32_t r = pool + i * kRecord;
            if (r == player || ld8(r + 0x238) == 0x4A || ld8(r + 0x234) != army || ld8(r + 0x232) != 3 || ld16(r + 0x21C) == 0) continue;
            const float x = f32(r + 0x50), z = f32(r + 0x58), d = (x - px) * (x - px) + (z - pz) * (z - pz);
            if (d < near) near = d, leader = r, lx = x, lz = z;
        }
        if (leader && near < 400.0f * 400.0f) leader = 0, waiting = true;  // already with him: wait for the fight
    }
    // Give up on a target that stays out of reach for 5 s (e.g. behind a wall) for 20 s.
    if (target != g.chasing) {
        g.chasing = target, g.closest = distance, g.since = g.frame;
    } else if (distance < g.closest - 100.0f) {
        g.closest = distance, g.since = g.frame;
    } else if (target && distance > 450.0f && g.frame - g.since > 300) {
        const int s = static_cast<int>(g.frame % 8);
        g.skip[s] = target, g.skip_until[s] = g.frame + 1200;
        g.chasing = 0;
    }

    // Stuck check every 90 frames while trying to move.
    if (g.frame % 90 == 0) {
        const float moved = std::sqrt((px - g.sx) * (px - g.sx) + (pz - g.sz) * (pz - g.sz));
        if (!g.detour && (!target || distance > 300.0f) && moved < 60.0f) g.detour = 45;
        g.sx = px, g.sz = pz;
    }

    int want = 0;
    if (g.detour) {
        --g.detour;
        want = g.detour == 44 ? static_cast<int>(std::rand() % 8) : g.dir;
    } else if (g.conv < 0 || !g.camera_known) {
        want = 0;  // learn the convention and camera from "up" first
    } else if (g.sign == 0) {
        want = 2;  // then learn which way "right" turns
    } else if (target || leader) {
        const float bearing = leader ? convention(g.conv, lx - px, lz - pz) : convention(g.conv, tx - px, tz - pz);
        const float k = wrap(bearing - g.camera) / (g.sign * kStep);
        want = ((static_cast<int>(std::lround(k)) % 8) + 8) % 8;
    }
    if (want != g.dir) {
        g.dir = want;
        g.held = 0;
        g.hx = px, g.hz = pz;
    } else {
        ++g.held;
    }
    std::uint16_t buttons = ((target && distance < 220.0f) || (waiting && (!target || distance > 2500.0f))) && !g.detour ? 0 : kDirs[g.dir];
    if (target && distance < 450.0f && (g.frame / 6) % 2 == 0) buttons |= kSquare | kDirs[g.dir];
    // PS2_DW3_BOT_MAP=1: tap R2 once, a second in, to switch the minimap to the local map.
    static const bool local_map = std::getenv("PS2_DW3_BOT_MAP") != nullptr;
    if (local_map && g.frame >= 60 && g.frame < 63) buttons = 1u << 9;
    // PS2_DW3_BOT_TURN=<frames>: every so many frames the player runs toward the camera for 40
    // frames and then puts the camera behind himself (L1): the view swings right round, as when
    // whoever plays turns to face what was behind him (the test for stutter as a crowd comes in).
    static const std::uint64_t turn_every = [] { const char *e = std::getenv("PS2_DW3_BOT_TURN"); return e ? std::strtoull(e, nullptr, 10) : 0ull; }();
    if (turn_every >= 120 && g.frame >= turn_every && g.sign != 0) {
        const std::uint64_t at = g.frame % turn_every;
        if (at < 40) {
            buttons = kDirs[4];
            g.dir = 4;
        } else if (at < 46) {
            buttons = 1u << 10;
            if (at == 40) std::fprintf(stderr, "[bot] frame %llu: camera swung round\n", static_cast<unsigned long long>(ps2::frame_count()));
        }
    }
    iop::sio2::set_buttons(0, buttons);
    if (g.frame % 60 == 0)
        std::fprintf(stderr, "[bot] frame %llu target %s dist %.0f dir %d conv %d sign %+.0f camera %.2f facing %.2f pos %.0f,%.0f%s\n",
                     static_cast<unsigned long long>(g.frame), target ? (ld8(target + 0x232) == 3 ? "officer" : "soldier") : "none",
                     static_cast<double>(distance), g.dir, g.conv, static_cast<double>(g.sign), static_cast<double>(g.camera),
                     static_cast<double>(facing), static_cast<double>(px), static_cast<double>(pz), g.detour ? " detour" : "");
}

}
