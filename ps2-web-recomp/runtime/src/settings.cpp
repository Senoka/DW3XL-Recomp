#include "ps2/settings.hpp"
#include "ps2/empires.hpp"

#include "ps2/disc.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"

#include <cmath>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <vector>

namespace ps2::dw3bot {
void step();  // dw3_testbot.cpp
}

namespace ps2::squads { bool enabled(); }   // dw3_squads.cpp

namespace ps2::settings {

namespace {

std::mutex g_mutex;
Values g_values;
std::string g_path;
std::uint32_t g_startup_scale = 1;
bool g_loaded = false;

// "Units on screen: Auto": keeps 60 fps by moving the people cap. apply() runs once per vblank on
// the emulation thread, which the window paces to 60 Hz, so vblanks that take longer than 16.7 ms
// mean the game is behind. Every half second: if the average is over 17.5 ms, scale the cap down
// by the shortfall; if it is under 17.0 ms, raise it slowly. The game drops the farthest people
// when the cap falls (and brings them back when it rises).
std::uint32_t g_auto_cap = 96;
std::uint32_t auto_limit() {
    using clock = std::chrono::steady_clock;
    static clock::time_point window_start = clock::now();
    static int frames = 0;
    if (++frames >= 30) {
        const clock::time_point now = clock::now();
        const double ms = std::chrono::duration<double, std::milli>(now - window_start).count() / frames;
        if (ms > 17.5) g_auto_cap = static_cast<std::uint32_t>(std::max(24.0, g_auto_cap * (16.7 / ms) - 2.0));
        else if (ms < 17.0) g_auto_cap = std::min(kMaxUnits, g_auto_cap + 2);
        window_start = now;
        frames = 0;
    }
    return g_auto_cap;
}


// Holding 60 with a fixed limit. The limit in the settings is the most people drawn; this trims it
// a little when the threads that do the work are about to run out of time, and gives it back when
// they have time again. Four times a second it takes the least idle of the three (the emulation
// thread, the VU1 thread and the drawing thread):
//   under 5% spare   the cap drops by 6%; under 10%, when the game is already late (a vblank over
//                    17.2 ms), by 14%; at most twice a second and never under two fifths of the limit;
//   over 12% spare   it rises by 4 people, by 12 over 25%, up to the limit.
// (Until 2026-12-23 it cut at 10% and gave back 2 people at a time: the farthest soldiers went from
// the screen, and stayed away for a minute, long before a frame was late.)
// Lateness alone never cuts: a late frame with idle threads is a hiccup (a load, the desktop), and
// cutting the crowd for it made things worse (people thrown out and let back in is work too; a
// version that cut by the shortfall took the cap from 222 to 75 in one second at 57 fps and the
// game then ran at 43). The game drops the farthest people first. Off for benchmarks without
// pacing (PS2_UNCAP), when the threads are not running (headless), and with PS2_HOLD60=0.
std::uint32_t g_held_cap = kMaxUnits;
std::uint32_t held_limit(std::uint32_t limit) {
    static const bool off = (std::getenv("PS2_UNCAP") && std::atoi(std::getenv("PS2_UNCAP")) != 0) || (std::getenv("PS2_HOLD60") && std::atoi(std::getenv("PS2_HOLD60")) == 0);
    if (off) return limit;
    using clock = std::chrono::steady_clock;
    static clock::time_point since = clock::now();
    static double vu0 = vu_thread_idle_ms(), gs0 = thread_waited_ms(2), emu0 = emu_thread_idle_ms();
    static int frames = 0;
    if (++frames >= 15) {
        const clock::time_point now = clock::now();
        const double wall = std::chrono::duration<double, std::milli>(now - since).count();
        const double vu = vu_thread_idle_ms(), gs = thread_waited_ms(2), emu = emu_thread_idle_ms();
        if (wall > 0 && (vu > 0 || gs > 0)) {
            const double spare = std::min({vu - vu0, gs - gs0, emu - emu0}) / wall;
            static int rest = 0;
            if (rest > 0) --rest;
            const bool late = wall / 15.0 > 17.2;
            if (spare < (late ? 0.10 : 0.05) && rest == 0) {
                // The cut starts from the people on screen now, not from a cap that may be far above
                // them (300 allowed, 225 shown: three cuts would pass before anyone left).
                std::uint32_t shown = limit;
                const std::uint32_t records = ld32(0x002D0240u);
                if (records >= 0x00100000u && records < kRamSize) {
                    shown = 0;
                    for (std::uint32_t i = 0; i < kMaxUnits; ++i) shown += ld8(records + i * 0x2150 + 0x28) != 0;
                }
                const std::uint32_t from = std::min({g_held_cap, limit, std::max(shown, limit * 2 / 5)});
                g_held_cap = std::max<std::uint32_t>(limit * 2 / 5, static_cast<std::uint32_t>(from * (late ? 0.86 : 0.94)));
                rest = 2;
            } else if (spare > 0.12) {
                g_held_cap = std::min(kMaxUnits, g_held_cap + (spare > 0.25 ? 12u : 4u));
            }
        }
        vu0 = vu;
        gs0 = gs;
        emu0 = emu;
        since = now;
        frames = 0;
    }
    return std::min(limit, g_held_cap);
}

}

std::uint32_t current_auto_limit() { return g_auto_cap; }

namespace {

Values clamped(Values v) {
    v.scale = std::clamp<std::uint32_t>(v.scale, 1u, 6u);
    if (v.unit_limit != 0) v.unit_limit = std::clamp<std::uint32_t>(v.unit_limit, 8u, kMaxUnits);  // 0 = Auto
    v.squad_size = std::clamp<std::uint32_t>(v.squad_size, 1u, kMostSquad);  // (6 to 10 were 60 to 100 a squad until 2026-12-23)
    v.ee_rate = std::clamp<std::uint32_t>(v.ee_rate, 100u, 600u);
    v.battle_size = std::clamp<std::uint32_t>(v.battle_size, 96u, kMaxBattle);
    v.soldier_activity = std::min(v.soldier_activity, 10u);
    v.soldier_spacing = std::min(v.soldier_spacing, 1u);
    if (v.soldier_fighters != 0) v.soldier_fighters = std::clamp(v.soldier_fighters, 5u, 40u);  // 0 = no limit
    v.widescreen = std::min(v.widescreen, 1u);
    v.fsr = std::min(v.fsr, 1u);
    v.button_icons = std::min(v.button_icons, 2u);
    v.soldier_models = std::min(v.soldier_models, 2u);
    v.cpu_threads = std::min(v.cpu_threads, 16u);
    v.soldier_drawing = std::min(v.soldier_drawing, 2u);
    v.fov = std::clamp(v.fov, 41.5f, 75.0f);
    v.camera_angle = std::min(v.camera_angle, 5u);
    v.camera_speed = std::clamp(v.camera_speed, 1u, 10u);
    v.battle_sounds = std::min(v.battle_sounds, 2u);
    for (int i = 0; i < kEffects; ++i) v.effects[i] = static_cast<std::uint8_t>(std::min<int>(v.effects[i], kEffectRows[i].count - 1));
    v.view_distance = std::clamp(v.view_distance, 0.5f, 5.0f);
    if (v.soldier_range > 0.0f) v.soldier_range = std::clamp(v.soldier_range, 0.5f, 5.0f);
    else v.soldier_range = 0.0f;
    return v;
}

}

// The highest setting takes the limit off: a frame of a battle with 800 people on screen needs more
// than six times the console's cycles, and one that does not fit into a vertical blank takes two.
std::uint32_t ee_rate_for(const Values &v) { return v.ee_rate >= 600 ? 1000u : v.ee_rate; }

void load(const std::string &path) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_path = path;
    g_loaded = true;
    Values v;
    if (std::ifstream in(path); in) {
        std::string line;
        while (std::getline(in, line)) {
            const auto eq = line.find('=');
            if (line.empty() || line[0] == '#' || line[0] == ';' || eq == std::string::npos) continue;
            std::string key = line.substr(0, eq), value = line.substr(eq + 1);
            key.erase(key.find_last_not_of(" \t\r") + 1);
            if (key == "scale") v.scale = static_cast<std::uint32_t>(std::atoi(value.c_str()));
            else if (key == "unit_limit") v.unit_limit = static_cast<std::uint32_t>(std::atoi(value.c_str()));
            else if (key == "view_distance") v.view_distance = static_cast<float>(std::atof(value.c_str()));
            else if (key == "soldier_distance") v.soldier_range = static_cast<float>(std::atof(value.c_str()));
            else if (key == "squad_size") v.squad_size = static_cast<std::uint32_t>(std::atoi(value.c_str()));
            else if (key == "ee_rate") v.ee_rate = static_cast<std::uint32_t>(std::atoi(value.c_str()));
            else if (key == "battle_size") v.battle_size = static_cast<std::uint32_t>(std::atoi(value.c_str()));
            else if (key == "soldier_activity") v.soldier_activity = static_cast<std::uint32_t>(std::atoi(value.c_str()));
            else if (key == "soldier_spacing") v.soldier_spacing = static_cast<std::uint32_t>(std::atoi(value.c_str()));
            else if (key == "soldier_fighters") v.soldier_fighters = static_cast<std::uint32_t>(std::atoi(value.c_str()));
            else if (key == "widescreen") v.widescreen = static_cast<std::uint32_t>(std::atoi(value.c_str()));
            else if (key == "button_icons") v.button_icons = static_cast<std::uint32_t>(std::atoi(value.c_str()));
            else if (key == "fsr") v.fsr = static_cast<std::uint32_t>(std::atoi(value.c_str()));
            else if (key == "soldier_models") v.soldier_models = static_cast<std::uint32_t>(std::atoi(value.c_str()));
            else if (key == "soldier_drawing") v.soldier_drawing = static_cast<std::uint32_t>(std::atoi(value.c_str()));
            else if (key == "cpu_threads") v.cpu_threads = static_cast<std::uint32_t>(std::atoi(value.c_str()));
            else if (key == "battle_sounds") v.battle_sounds = static_cast<std::uint32_t>(std::max(std::atoi(value.c_str()), 0));
            else if (key == "fov") v.fov = static_cast<float>(std::atof(value.c_str()));
            else if (key == "camera_angle") v.camera_angle = static_cast<std::uint32_t>(std::max(std::atoi(value.c_str()), 0));
            else if (key == "camera_speed") v.camera_speed = static_cast<std::uint32_t>(std::max(std::atoi(value.c_str()), 0));
            else
                for (int i = 0; i < kEffects; ++i)
                    if (key == kEffectRows[i].key) v.effects[i] = static_cast<std::uint8_t>(std::clamp(std::atoi(value.c_str()), 0, 99));
        }
    }
    g_values = clamped(v);
    g_startup_scale = g_values.scale;
    set_ee_rate(std::getenv("PS2_EE_RATE") ? static_cast<std::uint32_t>(std::atoi(std::getenv("PS2_EE_RATE"))) : ee_rate_for(g_values));
    std::fprintf(stderr, "[settings] %s: scale %ux, unit limit %u, view distance %.2fx, soldier distance %.2fx%s\n", path.c_str(), g_values.scale,
                 g_values.unit_limit, static_cast<double>(g_values.view_distance), static_cast<double>(soldier_factor(g_values)),
                 g_values.soldier_range > 0.0f ? "" : " (matches view)");
}

std::string file_path() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_path;
}

bool save() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_path.empty()) return false;
    std::ofstream out(g_path, std::ios::trunc);
    if (!out) return false;
    out << "# Dynasty Warriors 3 XL recomp settings (edited by the F10 page in the game window)\n"
        << "# scale: internal resolution 1-6 x 640x448 (5 = 3200x2240, 4K class; applies after restarting)\n"
        << "scale=" << g_values.scale << "\n"
        << "# unit_limit: people drawn on screen at once, 8-1000 (22 = original game, 0 = Auto: as many as hold 60 fps)\n"
        << "unit_limit=" << g_values.unit_limit << "\n"
        << "# view_distance: scenery and fog distance multiplier, 0.5-5.0 (1.0 = original game)\n"
        << "view_distance=" << g_values.view_distance << "\n"
        << "# soldier_distance: how far away soldiers and horses are drawn, 0.5-5.0 (1.0 = original game, 0 = same as view_distance).\n"
        << "# Above 1.3 the squads you can see are on the field that far away as well, with a part of their men until they come nearer, and up\n"
        << "# to a third more people than battle_size are there for it.\n"
        << "soldier_distance=" << g_values.soldier_range << "\n"
        << "# squad_size: 1 = original squads, 2 = up to 20 per squad, 3 = 20 per squad and twice as many troop squads on the map, 4 = 40 per squad,\n"
        << "# 5 = 50 per squad (counts from the next battle)\n"
        << "squad_size=" << g_values.squad_size << "\n"
        << "# ee_rate: emulated CPU speed in percent, 100-600 (100 = PS2: big crowds play in slow motion, as on the console; 200 keeps ~120 people at full speed, 450 for 300;\n"
        << "# 600 = as fast as this computer goes)\n"
        << "ee_rate=" << g_values.ee_rate << "\n"
        << "# battle_size: people on the field at once, both armies, 96-1000 (128 = original game). More people near you means more on screen,\n"
        << "# up to unit_limit; it costs emulated CPU time, so raise ee_rate with it if the title bar's game rate drops below 60\n"
        << "battle_size=" << g_values.battle_size << "\n"
        << "# soldier_activity: how ready soldiers are to fight each other, 0-10 (0 = original game: they stand and wait most of the time; 6 = they\n"
        << "# attack about four times as often and wait half as long). Soldiers near you and officers are not changed: how hard they are on you\n"
        << "# is up to the difficulty chosen in the game's own Options\n"
        << "soldier_activity=" << g_values.soldier_activity << "\n"
        << "# soldier_spacing: 1 = soldiers shuffle apart when they stand inside each other (looser crowds, but they move about more), 0 = off\n"
        << "soldier_spacing=" << g_values.soldier_spacing << "\n"
        << "# soldier_fighters: how many soldiers may go for one enemy soldier at once, 5-40 or 0 = no limit. Above 5, soldiers also pick their\n"
        << "# enemies by how near and how free they are, spread out instead of crowding one, fight whoever is right beside them, queue behind the\n"
        << "# men in front, and step in to strike when nobody else does. 5 = original game (enemies taken in squad-list order, and the rest of a\n"
        << "# squad walks round the fight with its guard up).\n"
        << "soldier_fighters=" << g_values.soldier_fighters << "\n"
        << "# widescreen: 1 = 16:9 picture that shows more to the sides (0 = the game's 4:3; applies after restarting). The HUD is stretched in 16:9.\n"
        << "widescreen=" << g_values.widescreen << "\n"
        << "# button_icons: the button pictures in menus: 0 = as your controller is, 1 = PlayStation, 2 = Xbox (counts from the next loading).\n"
        << "button_icons=" << g_values.button_icons << "\n"
        << "# fsr: 1 = FSR 1 upscaling and sharpening (AMD FidelityFX Super Resolution 1.0) when the resolution chosen is below the window's size,\n"
        << "# so a lower scale looks closer to a higher one; 0 = off (plain smoothing). Takes effect at once.\n"
        << "fsr=" << g_values.fsr << "\n"
        << "# soldier_models: 0 = the game's normal soldier models, 1 = its lighter ones everywhere (the models it uses in 2-player mode: about\n"
        << "# half the triangles), 2 = normal for the 100 people nearest to you and lighter beyond. Officers and your character are not changed.\n"
        << "# With 0, soldiers more than 7,000 units away are light ones too. Applies when a battle loads.\n"
        << "soldier_models=" << g_values.soldier_models << "\n"
        << "# soldier_drawing: 0 = automatic: the graphics card works out the soldiers' shapes and draws them, much faster in big battles; a\n"
        << "# card that cannot goes on as before. If soldiers look wrong: 2 = the card only draws them, 1 = the older way altogether. Takes\n"
        << "# effect at the next start.\n"
        << "soldier_drawing=" << g_values.soldier_drawing << "\n"
        << "# cpu_threads: how many processor threads work out the soldiers' poses each frame. 0 = automatic (6 on a 12-thread processor or\n"
        << "# better, 4 on 8, 2 on 4), 1 = off (one thread, as the game was written), 2-16 = that many. Applies after restarting.\n"
        << "cpu_threads=" << g_values.cpu_threads << "\n"
        << "# fov: battle camera field of view in degrees, 41.5-75 (41.5 = original game; higher shows more and draws more people)\n"
        << "fov=" << g_values.fov << "\n"
        << "# camera_angle: raises the battle camera, a little more with each step, 0-5 (0 = original game).\n"
        << "camera_angle=" << g_values.camera_angle << "\n"
        << "# camera_speed: how fast the right stick turns the battle camera, 1-10.\n"
        << "camera_speed=" << g_values.camera_speed << "\n"
        << "# How many of a big battle's swings, hits and shouts are heard at once (your own always are).\n"
        << "# 1 = calm, 2 = livelier, 0 = all of them.\n"
        << "battle_sounds=" << g_values.battle_sounds << "\n"
        << "# Effects on the battle's picture (the second page of GRAPHICS in the game's options: R1 or L1). 0 = as in the original game.\n";
    for (int i = 0; i < kEffects; ++i) {
        out << "# " << kEffectRows[i].about;
        for (int k = 0; k < kEffectRows[i].count; ++k) out << (k ? ", " : " ") << k << " = " << kEffectRows[i].names[k];
        out << "\n" << kEffectRows[i].key << "=" << static_cast<int>(g_values.effects[i]) << "\n";
    }
    return static_cast<bool>(out);
}

const Values &get() { return g_values; }

void set(const Values &v) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_values = clamped(v);
    if (!std::getenv("PS2_EE_RATE")) set_ee_rate(ee_rate_for(g_values));  // takes effect at once
}

// The members a squad got when this battle started
// (0 = no battle yet), noted in apply() when the section's battle-start pass sets its flag.
namespace {
std::atomic<std::uint32_t> g_battle_members{0};
}
std::atomic<bool> g_battle_twice{false};
std::uint32_t battle_squad_size() { return g_battle_twice.load() ? 3 : g_battle_members.load() / 10; }

std::uint32_t startup_scale() {
    if (!g_loaded) {
        if (const char *scale = std::getenv("PS2_SCALE")) return std::clamp<std::uint32_t>(static_cast<std::uint32_t>(std::atoi(scale)), 1u, 6u);
        return 1;
    }
    return g_startup_scale;
}

// The soldier pool of an executable built with the pool hooks: 0x10E0E8 is then
// `lhu a0, kPoolCountWord(zero)`, and the pool's size is the bound of the loop at 0x10E968.
std::uint32_t pool_capacity() {
    if (ld32(0x0010E0E8u) != (0x94040000u | kPoolCountWord)) return 0;
    const std::uint32_t loop = ld32(0x0010E968u);
    return (loop >> 16) == 0x2A02u ? loop & 0xFFFFu : 0;
}

namespace {

std::uint32_t g_field_people = 240, g_field_all = 240;

// How many people may be on the field in a 1-player battle (the game's spawn pass reads these
// through the hooks; 2-player budgets stay as the Soldier Pool sections set them).
void apply_pool(std::uint32_t people) {
    const std::uint32_t capacity = pool_capacity();
    if (!capacity) return;
    g_field_people = std::clamp(people, 96u, std::min(capacity, kMaxBattle));
    // Halfword counters at 0x7F1A and 0x7F1C. dw3_squads.cpp shares the room out itself, and has a
    // third more of it for squads far away when soldiers are drawn that far.
    const bool shared = squads::enabled(), far = shared && soldier_factor(g_values) > 1.3f;
    const std::uint32_t total = far ? std::min(capacity, g_field_people + g_field_people * 36 / 100) : g_field_people;
    g_field_all = total;
    const std::uint32_t army = shared ? total : total / 2;
    if (ld32(0x001BC94Cu) == (0x94100000u | kPoolBudgetWord)) {
        st32(kPoolBudgetWord, total | (army << 16));  // "pool only" build: lhu s0 / lhu s1 at 0x1BC94C
    } else {
        // "+ wider active area" build: the budgets are in its table at 0x060C0100. Squads in the wide
        // ring may fill 7/12 of the field (the section's 140 of 240), and an army within 25 of its
        // budget starts sending its far squads back to map markers.
        st32(0x060C0130u, total);
        st32(0x060C0134u, army);
        st32(0x060C0140u, shared ? total : total * 7 / 12);
        st32(0x060C0144u, shared ? total : army * 7 / 12);
        st32(0x060C0118u, army - 25);
    }
}


// Room between bodies (patch_elf.py BODY_ROOM_CODE; the soldier_spacing setting). The game's own
// body push (0x14DC20, now dw3_crowd.cpp) only nudges overlapping bodies apart, so a fight still
// packs into a knot. Once a frame this looks at everyone in
// the pool and, for each soldier with somebody too close, writes a small step away from them into
// the table the patched think routine reads (two floats per pool record at 0x060A0000); the game
// side takes the step if its map test allows it. People of the same army keep more room than
// enemies, who have to stay within reach of each other. PS2_DW3_BODY_ROOM=0 turns it off;
// PS2_DW3_BODY_ROOM=<same>,<enemy> sets the two distances.
void body_room() {
    constexpr std::uint32_t kTable = 0x060A0000u;
    if (ld32(0x001824F0u) != 0x09819C90u) return;  // the build has no cave
    static float same_room = 90.0f, enemy_room = 70.0f;
    static const bool on = [] {
        const char *e = std::getenv("PS2_DW3_BODY_ROOM");
        if (!e) {
            std::lock_guard<std::mutex> lock(g_mutex);
            return (g_loaded ? g_values.soldier_spacing : Values{}.soldier_spacing) != 0;
        }
        if (std::strcmp(e, "0") == 0) return false;
        float a = 0, b = 0;
        if (std::sscanf(e, "%f,%f", &a, &b) == 2) same_room = a, enemy_room = b;
        return true;
    }();
    const std::uint32_t pool = ld32(0x002D0640u);
    if (pool < 0x00100000u || pool + kMaxPool * 0x290u > kRamSize) return;
    // PS2_DW3_BODY_ROOM_HARD=1: the first version of the rule (hard, immediate pushes), for comparisons.
    static const bool hard = std::getenv("PS2_DW3_BODY_ROOM_HARD") != nullptr;
    struct Body {
        float x, z;
        std::uint16_t index;
        std::uint8_t army, kind;
    };
    static Body body[kMaxPool];
    static bool had_step[kMaxPool];
    std::uint32_t count = 0;
    for (std::uint32_t i = 0; i < kMaxPool; ++i) {
        const std::uint32_t r = pool + i * 0x290u;
        if (ld8(r + 0x238) == 0x4A || static_cast<std::int16_t>(ld16(r + 0x21C)) <= 0) continue;
        Body &b = body[count++];
        const std::uint32_t w[2] = {ld32(r + 0x150), ld32(r + 0x158)};
        std::memcpy(&b.x, &w[0], 4);
        std::memcpy(&b.z, &w[1], 4);
        b.index = static_cast<std::uint16_t>(i);
        b.army = ld8(r + 0x234);
        b.kind = ld8(r + 0x232);
    }
    static bool live[kMaxPool];
    std::memset(live, 0, sizeof live);
    for (std::uint32_t k = 0; k < count; ++k) {
        const Body &b = body[k];
        if (b.kind != 7 || !on) continue;
        float px = 0, pz = 0;
        for (std::uint32_t j = 0; j < count; ++j) {
            if (j == k) continue;
            const Body &o = body[j];
            const float room = o.army == b.army ? same_room : enemy_room;
            const float dx = b.x - o.x, dz = b.z - o.z;
            if (dx >= room || dx <= -room || dz >= room || dz <= -room) continue;
            const float d2 = dx * dx + dz * dz;
            if (d2 >= room * room) continue;
            const float d = std::sqrt(d2);
            float ux, uz;
            if (d < 1.0f) {
                // On the same spot: each goes its own way, by its number in the pool.
                const float turn = 2.4f * static_cast<float>(b.index);
                ux = std::cos(turn), uz = std::sin(turn);
            } else {
                ux = dx / d, uz = dz / d;
            }
            const float push = (room - d) * (hard ? 0.12f : 0.05f);
            px += ux * push, pz += uz * push;
        }
        // PS2_DW3_BODY_ROOM_TEST=1: test aid, walks every soldier east until the map stops it.
        static const bool east = std::getenv("PS2_DW3_BODY_ROOM_TEST") != nullptr;
        if (east) px = 4.0f, pz = 0.0f;
        // Smoothed over about ten frames and kept slow (1.2 units a frame, a slow shuffle next to
        // a walk): a hard, immediate push made the edge of a packed crowd shoot outwards, the men
        // walked back in, and whole groups jerked from side to side.
        static float smooth[kMaxPool][2];
        if (!hard) {
            px = smooth[b.index][0] = smooth[b.index][0] * 0.9f + px * 0.1f;
            pz = smooth[b.index][1] = smooth[b.index][1] * 0.9f + pz * 0.1f;
        }
        const float size = std::sqrt(px * px + pz * pz);
        if (size < 0.15f) continue;
        const float kMost = hard ? 4.0f : 1.2f;
        if (size > kMost) px *= kMost / size, pz *= kMost / size;
        std::uint32_t w[2];
        std::memcpy(&w[0], &px, 4);
        std::memcpy(&w[1], &pz, 4);
        st32(kTable + b.index * 8u, w[0]);
        st32(kTable + b.index * 8u + 4, w[1]);
        live[b.index] = true;
    }
    // Steps written last frame that nobody took (the character left, or its think did not run).
    for (std::uint32_t i = 0; i < kMaxPool; ++i) {
        if (had_step[i] && !live[i]) st32(kTable + i * 8u, 0), st32(kTable + i * 8u + 4, 0);
        had_step[i] = live[i];
    }
    static const bool report = std::getenv("PS2_DW3_TRACK_TARGET") != nullptr;
    static int tick = 0;
    // How jerky people move: every ten frames each soldier's movement over those frames is compared
    // with the ten before; a "turn-back" is moving over 20 units both times in opposite directions.
    static float was[kMaxPool][2], moved[kMaxPool][2];
    static std::uint64_t turn_backs = 0, movers = 0;
    if (report && tick % 10 == 0) {
        // Also: how many soldiers walked (over 20 units) in these ten frames. A stretch where
        // almost nobody does, in a battle that was moving, is logged with its length.
        static std::uint32_t still_ticks = 0;
        std::uint32_t soldiers = 0, moving = 0;
        for (std::uint32_t k = 0; k < count; ++k) {
            const Body &b = body[k];
            if (b.kind != 7) continue;
            ++soldiers;
            const float dx = b.x - was[b.index][0], dz = b.z - was[b.index][1];
            if (dx * dx + dz * dz > 400.0f) ++moving;  // 2 units a frame: walking, not shuffling
        }
        if (soldiers > 60 && moving * 12 < soldiers) {
            ++still_ticks;
        } else {
            if (still_ticks >= 3) std::fprintf(stderr, "[still] almost nobody moved for %u frames (ending at vblank %d; now %u of %u move)\n", still_ticks * 10, tick, moving, soldiers);
            still_ticks = 0;
        }
        // Hits: soldiers whose health went down since the last look, a measure of how much fighting goes on.
        static std::int16_t health[kMaxPool];
        static std::uint64_t hits = 0, walk_sum = 0, soldier_sum = 0;
        for (std::uint32_t k = 0; k < count; ++k) {
            const Body &b = body[k];
            if (b.kind != 7) continue;
            const auto hp = static_cast<std::int16_t>(ld16(pool + b.index * 0x290u + 0x21C));
            if (hp < health[b.index]) ++hits;
            health[b.index] = hp;
        }
        walk_sum += moving, soldier_sum += soldiers;
        static int every = 0;
        if (++every % 30 == 0) {
            std::fprintf(stderr, "[moving] %.0f%% of %llu soldiers walking, %llu hits in 5 s\n", soldier_sum ? 100.0 * static_cast<double>(walk_sum) / static_cast<double>(soldier_sum) : 0.0,
                         static_cast<unsigned long long>(soldier_sum / 30), static_cast<unsigned long long>(hits));
            hits = walk_sum = soldier_sum = 0;
        }
        for (std::uint32_t k = 0; k < count; ++k) {
            const Body &b = body[k];
            if (b.kind != 7) continue;
            const float mx = b.x - was[b.index][0], mz = b.z - was[b.index][1];
            const float ox = moved[b.index][0], oz = moved[b.index][1];
            const float now2 = mx * mx + mz * mz, old2 = ox * ox + oz * oz;
            if (now2 > 400.0f && now2 < 250000.0f) {
                ++movers;
                if (old2 > 400.0f && old2 < 250000.0f && mx * ox + mz * oz < -0.5f * std::sqrt(now2 * old2)) ++turn_backs;
            }
            moved[b.index][0] = mx, moved[b.index][1] = mz;
            was[b.index][0] = b.x, was[b.index][1] = b.z;
        }
    }
    if (report && (tick + 1) % 300 == 0) {
        std::fprintf(stderr, "[jerk] %llu turn-backs among %llu moves (%.1f%%)\n", static_cast<unsigned long long>(turn_backs), static_cast<unsigned long long>(movers),
                     movers ? 100.0 * static_cast<double>(turn_backs) / static_cast<double>(movers) : 0.0);
        turn_backs = movers = 0;
    }
    if (report && (tick + 1) % 300 == 0) {
        // Minimap check: the map shows one dot per unit, at the unit's own position (unit list
        // 0x2F2570 + (army * 255 + record +0x239) * 0x48, floats at +4/+8). How far are the enemy
        // soldiers near the player from the dot of the unit they belong to?
        const std::uint32_t me = ld32(0x004B03A0u + 0x24u);
        if (me >= pool && me < pool + kMaxPool * 0x290u) {
            float mx, mz;
            std::uint32_t w = ld32(me + 0x150);
            std::memcpy(&mx, &w, 4);
            w = ld32(me + 0x158);
            std::memcpy(&mz, &w, 4);
            // The local map: its list of characters (patch_elf.py LOCAL_MAP_CODE moved it to 0x060E4000,
            // 12 bytes each: +0 the character, +9 shown) against the people really within its range.
            {
                std::uint32_t in_range = 0, listed = 0, shown = 0;
                for (std::uint32_t k = 0; k < count; ++k)
                    if (body[k].kind != 6 && (body[k].x - mx) * (body[k].x - mx) + (body[k].z - mz) * (body[k].z - mz) < 25.0e6f) ++in_range;
                const bool moved = ld32(0x001636E4u) >> 26 == 2;
                const std::uint32_t list = moved ? 0x060E4000u : 0x00334B40u + 0x4710u, slots = moved ? kMaxPool : 128u;
                for (std::uint32_t i = 0; i < slots; ++i) {
                    if (ld32(list + i * 12u)) ++listed;
                    if (ld8(list + i * 12u + 9)) ++shown;
                }
                std::fprintf(stderr, "[local] %u people within the local map's range, %u characters listed, %u dots\n", in_range, listed, shown);
            }
            std::uint32_t near = 0, far_dot = 0, gone = 0, hidden = 0;
            double sum = 0;
            // The map's list of units to show: 510 entries of 8 bytes (+0 the unit, +5 shown), found by its first pointers.
            static std::uint32_t shown_list = 0;
            if (!shown_list || ld32(shown_list) != 0x002F2570u)
                for (std::uint32_t at = 0x00280000u; at + 20 < kRamSize; at += 4)
                    if (ld32(at) == 0x002F2570u && ld32(at + 8) == 0x002F25B8u && ld32(at + 16) == 0x002F2600u) { shown_list = at; break; }
            std::uint8_t hidden_units[2][255] = {};
            for (std::uint32_t k = 0; k < count; ++k) {
                const Body &b = body[k];
                if (b.kind != 7 || b.army == ld8(me + 0x234)) continue;
                if ((b.x - mx) * (b.x - mx) + (b.z - mz) * (b.z - mz) > 1500.0f * 1500.0f) continue;
                ++near;
                const std::uint32_t r = pool + b.index * 0x290u, u = 0x002F2570u + ((b.army & 1u) * 255u + ld8(r + 0x239)) * 0x48u;
                float ux, uz;
                w = ld32(u + 4);
                std::memcpy(&ux, &w, 4);
                w = ld32(u + 8);
                std::memcpy(&uz, &w, 4);
                const float d = std::sqrt((b.x - ux) * (b.x - ux) + (b.z - uz) * (b.z - uz));
                sum += d;
                if (d > 1500.0f) ++far_dot;
                if (ld8(u + 0x3D)) ++gone;
                const std::uint32_t n = (b.army & 1u) * 255u + ld8(r + 0x239);
                if (shown_list && !ld8(shown_list + n * 8u + 5)) ++hidden, hidden_units[b.army & 1u][ld8(r + 0x239)] = 1;
            }
            if (hidden) {
                std::fprintf(stderr, "[dots] %u of them belong to units the map does not show:", hidden);
                for (std::uint32_t a2 = 0; a2 < 2; ++a2)
                    for (std::uint32_t i = 0; i < 255; ++i)
                        if (hidden_units[a2][i]) {
                            const std::uint32_t u = 0x002F2570u + (a2 * 255u + i) * 0x48u, def = ld32(u);
                            float ux, uz;
                            w = ld32(u + 4);
                            std::memcpy(&ux, &w, 4);
                            w = ld32(u + 8);
                            std::memcpy(&uz, &w, 4);
                            std::fprintf(stderr, " [#%u at %.0f,%.0f cell %u,%u gone %u order %u def12 %u def13 %u people %u]", i, static_cast<double>(ux), static_cast<double>(uz), ld8(u + 0x22), ld8(u + 0x23),
                                         ld8(u + 0x3D), ld8(u + 0x36), ld8(def + 0x12), ld8(def + 0x13), ld8(u + 0x2A));
                        }
                std::fprintf(stderr, "\n");
            }
            std::fprintf(stderr, "[dots] %u enemy soldiers within 1500 of the player: on average %.0f from their unit's dot, %u more than 1500 from it, %u in a unit marked gone, %u in a unit the map hides (list at %08X)\n", near,
                         near ? sum / near : 0.0, far_dot, gone, hidden, shown_list);
        }
        // The behaviour level of each soldier (record +0x230, row of the table at 0x282B10).
        std::uint32_t levels[2][40] = {};
        for (std::uint32_t k = 0; k < count; ++k)
            if (body[k].kind == 7) ++levels[body[k].army & 1][std::min<std::uint32_t>(39, ld8(pool + body[k].index * 0x290u + 0x230))];
        for (int army = 0; army < 2; ++army) {
            std::fprintf(stderr, "[levels] army %d:", army);
            for (int l = 0; l < 40; ++l)
                if (levels[army][l]) std::fprintf(stderr, " %d:%u", l, levels[army][l]);
            std::fprintf(stderr, "\n");
        }
    }
    if (report && ++tick % 300 == 0) {
        std::fprintf(stderr, "[room] steps taken %u, stopped by the map %u\n", ld32(kTable + 0x1F00u), ld32(kTable + 0x1F04u));
        st32(kTable + 0x1F00u, 0), st32(kTable + 0x1F04u, 0);
    }
}

}

// How ready soldiers are to fight. The game gives every character a behaviour level (record +0x230)
// that picks a row of the table at 0x282B10: chances to attack and to stand and wait, and how long
// the waits are. Troops are levels 1 to 5 on most stages: they wait up to a second and a half
// between moves and attack one time in ten, so a big fight is mostly people standing in a crowd.
// The setting moves each of the lower rows up by that many levels, to row 12 at most (rows from 12
// up, the strongest officers, stay as they are). 0 = the original game.
//
// The game's own difficulty setting works on the same level: two more for each step above Normal
// (0x1BF850). Six more, for everybody, made Normal play like something above the hardest setting. So
// since December 2026 it is for soldiers among themselves only: whoever is after a player, or stands near
// one of the other side, and every officer has the row the game gives him. Everybody's think routine
// stops at MOOD_CAVE (patch_elf.py) first, and the row of his level is set for him there.
constexpr std::uint32_t kMoodBreak = 0x0606BC50u;
constexpr float kPlayerNear = 500.0f;
// The table as the player's own program has it (note_program(), before anything changes it).
constexpr std::uint32_t kRowsAt = 0x00282B10u;
std::uint8_t kRows[20][12] = {};
bool g_rows = false;
std::uint32_t g_boost = 0;      // for soldiers among themselves

bool behaviour_table() {
    constexpr std::uint32_t kTable = 0x00282B10u;
    if (!g_rows) return false;
    for (int c = 0; c < 12; ++c)
        if (ld8(kTable + 19 * 12 + c) != kRows[19][c] || ld8(kTable + 13 * 12 + c) != kRows[13][c]) return false;
    return true;
}

void set_row(std::uint32_t row, std::uint32_t boost) {
    const std::uint32_t from = std::max(row, std::min(row + boost, 12u)), at = 0x00282B10u + row * 12;
    if (ld8(at + 3) == kRows[from][3] && ld8(at) == kRows[from][0] && ld8(at + 8) == kRows[from][8]) return;   // (no two rows have these three alike)
    for (std::uint32_t c = 0; c < 12; ++c) st8(at + c, kRows[from][c]);
}

// a0 = whoever is about to think.
bool on_break(Cpu &c, std::uint32_t pc) {
    if (pc != kMoodBreak) return false;
    const std::uint32_t man = c.r[4].w[0];
    if (&c != &g_cpu || man < 0x00100000u || man >= 0x08000000u) return true;
    const std::uint32_t level = ld8(man + 0x230u);
    if (level >= 12 || !behaviour_table()) return true;
    bool lively = g_boost != 0 && ld8(man + 0x232u) == 7;
    static const bool all = std::getenv("PS2_DW3_ACTIVITY_ALL") != nullptr;  // (against everybody, as it was: to compare)
    for (std::uint32_t p = 0; p < 2 && lively && !all; ++p) {
        const std::uint32_t me = ld32(0x004B03A0u + p * 0x70u + 0x24u);
        if (me < 0x00100000u || me >= 0x08000000u || ld8(me + 0x232u) != 0 || ld8(me + 0x234u) == ld8(man + 0x234u)) continue;
        float at[4];
        const std::uint32_t words[4] = {ld32(me + 0x150u), ld32(me + 0x158u), ld32(man + 0x150u), ld32(man + 0x158u)};
        std::memcpy(at, words, sizeof at);
        const std::uint8_t mode = ld8(man + 0x237u);
        const bool after_him = (mode == 5 || mode == 6) && ld8(man + 0x236u) == ld8(me + 0x238u) && ld8(man + 0x235u) == ld8(me + 0x233u);
        lively = !after_him && std::hypot(at[0] - at[2], at[1] - at[3]) > kPlayerNear;
    }
    set_row(level, lively ? g_boost : 0);
    return true;
}

void note_program() {
    std::uint64_t sum = 0xCBF29CE484222325ull;  // is it the table that is meant? (another program: left alone)
    for (std::uint32_t i = 0; i < 240; ++i) {
        kRows[i / 12][i % 12] = ld8(kRowsAt + i);
        sum = (sum ^ kRows[i / 12][i % 12]) * 0x100000001B3ull;
    }
    g_rows = sum == 0x0CE81E8C5B11D5E2ull;
}

void apply_activity(std::uint32_t boost) {
    constexpr std::uint32_t kTable = 0x00282B10u;
    // Only where the table is the game's own: its last rows are never changed and must match.
    if (!behaviour_table()) return;
    g_boost = boost;
    if (ld32(kMoodBreak) == 0x0000000Du) boost = 0;   // (else a program without the hook: for everybody, as before)
    for (std::uint32_t row = 0; row < 12; ++row) {
        const std::uint32_t from = std::max(row, std::min(row + boost, 12u));
        for (std::uint32_t c = 0; c < 12; ++c)
            if (ld8(kTable + row * 12 + c) != kRows[from][c]) st8(kTable + row * 12 + c, kRows[from][c]);
    }
}

bool no_interlacing() { return ld32(0x0019A05Cu) == 0; }

std::uint32_t soldier_drawing() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_loaded ? g_values.soldier_drawing : 0;
}

std::uint32_t cpu_threads() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_loaded ? g_values.cpu_threads : 0;
}

bool widescreen() {
    static const char *e = std::getenv("PS2_DW3_WIDESCREEN");
    if (e) return std::atoi(e) != 0;
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_loaded && g_values.widescreen != 0;
}

// Whether the picture on screen now is a 3D scene with ground (a battle, its
// in-engine cutscenes): only those are drawn wide by the game. Menus, the character ring and
// movies are 4:3 pictures, and showing them across a 16:9 window would stretch them, so they get
// bars at the sides instead. The sign is the list of ground strips the game rebuilds for every 3D
// frame (0x70080000, patch_elf.py TERRAIN_LISTS): a mark written there each vblank is gone again
// when a frame was built. Half a second of memory covers frames that take several vblanks.
std::atomic<int> g_ground_seen{0};
bool wide_scene_now() { return g_ground_seen.load(std::memory_order_relaxed) > 0; }
void watch_ground() {
    constexpr std::uint32_t kList = 0x70080000u, kMark = 0x5EEDF00Du;
    // The pause menu draws no ground, but it opens out of a battle and closes into it: the picture keeps the battle's
    // shape meanwhile (until 2026-12-24 it snapped to 4:3 half a second after Start). 1 from Start until the
    // battle goes on; 0 in the battle, at the briefing and in the menus.
    constexpr std::uint32_t kPaused = 0x002D0358u;
    constexpr std::uint32_t kScene = 0x002D0580u;   // 2 in a battle, 1 at its briefing and paused, 0 in the main menu
    static const bool always = std::getenv("PS2_DW3_WIDE_ALWAYS") != nullptr;  // (test aid)
    if (always || ld32(kList) != kMark) g_ground_seen.store(30, std::memory_order_relaxed);
    else if (g_ground_seen.load(std::memory_order_relaxed) > 0 && !(ld32(kPaused) == 1u && ld32(kScene))) g_ground_seen.fetch_sub(1, std::memory_order_relaxed);
    st32(kList, kMark);
    static bool was = false;
    static std::uint64_t vblanks = 0;
    ++vblanks;
    if (wide_scene_now() != was) {
        was = !was;
        std::fprintf(stderr, "[shape] vblank %llu: %s\n", static_cast<unsigned long long>(vblanks), was ? "3D scene with ground (drawn wide in 16:9)" : "menu, movie or other 4:3 picture");
    }
}
bool wide_scene() { return g_ground_seen.load(std::memory_order_relaxed) > 0; }

// Which draw slots count as far for the half-rate posing (patch_elf.py POSE_LOD_CODE): soldiers
// beyond the nearest kNear people to the player. One byte per slot at 0x060AA000, rewritten every
// vblank. PS2_DW3_POSE_LOD=0 turns it off, =<n> sets how many nearest people stay at full rate.
void pose_lod() {
    constexpr std::uint32_t kTable = 0x060AA000u, kSlots = kMaxUnits + 19;
    if (ld32(0x0014D6FCu) >> 26 != 2u) return;  // the build has no cave
    static const int near_people = [] {
        const char *e = std::getenv("PS2_DW3_POSE_LOD");
        return e ? std::atoi(e) : 100;
    }();
    const std::uint32_t records = ld32(0x002D0240u), player = ld32(0x004B03A0u + 0x24u);
    static std::uint8_t far_now[kSlots];
    std::memset(far_now, 0, sizeof far_now);
    if (near_people > 0 && records >= 0x00100000u && records < kRamSize && player >= 0x00100000u && player < kRamSize) {
        float px, pz;
        std::uint32_t w = ld32(player + 0x150);
        std::memcpy(&px, &w, 4);
        w = ld32(player + 0x158);
        std::memcpy(&pz, &w, 4);
        static std::pair<float, std::uint16_t> order[kSlots];
        std::uint32_t count = 0;
        for (std::uint32_t i = 0; i < kSlots; ++i) {
            const std::uint32_t slot = records + i * 0x2150u;
            if (!ld8(slot + 0x28)) continue;
            const std::uint32_t c = ld32(slot + 0x20);
            if (c < 0x00100000u || c >= kRamSize) continue;
            float x, z;
            w = ld32(c + 0x150);
            std::memcpy(&x, &w, 4);
            w = ld32(c + 0x158);
            std::memcpy(&z, &w, 4);
            // Only soldiers are ever far; everyone counts towards the nearest.
            order[count++] = {(x - px) * (x - px) + (z - pz) * (z - pz) + (ld8(c + 0x232) == 7 ? 0.0f : -1.0e12f), static_cast<std::uint16_t>(i)};
        }
        if (count > static_cast<std::uint32_t>(near_people)) {
            std::nth_element(order, order + near_people, order + count);
            for (std::uint32_t k = static_cast<std::uint32_t>(near_people); k < count; ++k)
                if (order[k].first >= 0.0f) far_now[order[k].second] = 1;
        }
    }
    for (std::uint32_t i = 0; i < kSlots; ++i)
        if (ld8(kTable + i) != far_now[i]) st8(kTable + i, far_now[i]);
}

// Which draw slots want the lighter soldier model (patch_elf.py MODEL_LOD_CODE): soldiers beyond
// the nearest 100 people to the player, where the soldier's type has a light model set up and its
// skeleton is the same as the normal one's. A byte per slot at 0x060AA400; the game's pose loop
// does the switch. A soldier goes light past the 100th nearest person's distance and comes back
// inside 0.88 of it, so nobody flips back and forth at the edge. With normal models asked for
// (soldier_models=0) only those beyond kFarModel units go light: with the longer soldier distances
// hundreds of people stand there, a few dozen pixels high.
// PS2_DW3_MODEL_LOD=0 asks for the normal model everywhere, =<n> sets the near count;
// PS2_DW3_MODEL_LOG=1 prints the loaded entries whenever they change.
void model_lod() {
    constexpr std::uint32_t kWant = 0x060AA400u, kSlots = kMaxUnits + 19, kEntries = 0x00303C00u, kShadow = 0x060AB000u, kCount = 26;
    if (ld32(0x0011311Cu) >> 26 != 2u) return;  // the build has no caves
    static const int near_people = [] {
        const char *e = std::getenv("PS2_DW3_MODEL_LOD");
        return e ? std::atoi(e) : 100;
    }();
    static const bool log = std::getenv("PS2_DW3_MODEL_LOG") != nullptr;
    const auto good = [](std::uint32_t p) { return p >= 0x00100000u && p < kRamSize - 0x10000u; };
    // Per entry: is the light model usable in place of the normal one?
    bool usable[kCount] = {};
    static std::uint32_t seen[kCount][2];
    for (std::uint32_t i = 0; i < kCount; ++i) {
        const std::uint32_t full = ld32(kEntries + i * 0xC8u + 8), light = ld32(kShadow + i * 0xC8u + 8), parts = ld32(kShadow + i * 0xC8u + 0xC0);
        bool same = false;
        std::uint32_t nodes = 0, nodes_light = 0;
        if (good(full) && good(light) && good(parts)) {
            const std::uint32_t a = ld32(full + 4), b = ld32(light + 4);
            if (good(a) && good(b)) {
                nodes = ld32(a) & 0xFFFFu;
                nodes_light = ld32(b) & 0xFFFFu;
                same = nodes == nodes_light && nodes <= 128 && ld32(a) == ld32(b);
                // Same bone count and parents. The rest (bind positions and angles) differs only by
                // rounding and by the same rotation written two ways (checked on every soldier type
                // of one stage), so the skeleton built from the normal model serves both.
                for (std::uint32_t k = 4; same && k < 4 + nodes * 4u; k += 4) same = ld32(a + k) == ld32(b + k);
            }
        }
        usable[i] = same;
        const std::uint32_t key = light ^ (parts << 1) ^ (same ? 1u : 0u);
        if (log && (seen[i][0] != full || seen[i][1] != key)) {
            seen[i][0] = full;
            seen[i][1] = key;
            if (full || light)
                std::fprintf(stderr, "[models] entry %u type %u: normal %08X (%u nodes, %d parts), light %08X (%u nodes, %d parts)%s\n", i, ld8(0x002F2490u + i), full, nodes,
                             static_cast<std::int8_t>(ld8(kEntries + i * 0xC8u + 0xBE)), light, nodes_light, static_cast<std::int8_t>(ld8(kShadow + i * 0xC8u + 0xBE)),
                             light ? (same ? ", same skeleton" : ", NOT interchangeable") : "");
        }
    }
    if (log) {  // which skeleton nodes of each type have per-frame matrices
        static std::uint32_t told[kCount];
        const std::uint32_t recs = ld32(0x002D0240u);
        for (std::uint32_t i = 0; good(recs) && i < kSlots; ++i) {
            const std::uint32_t slot = recs + i * 0x2150u;
            if (!ld8(slot + 0x28)) continue;
            std::uint32_t e = ld32(slot + 0x24);
            if (e >= kShadow && e < kShadow + kCount * 0xC8u) e -= kShadow - kEntries;
            const std::uint32_t entry = (e - kEntries) / 0xC8u, inst = ld32(slot + 0x14);
            if (e < kEntries || entry >= kCount || told[entry] == ld32(e + 8) || !good(inst) || !good(ld32(inst + 8)) || !good(ld32(e + 8))) continue;
            told[entry] = ld32(e + 8);
            const std::uint32_t head = ld32(ld32(ld32(e + 8) + 4)), sk = ld32(inst + 8);
            std::fprintf(stderr, "[models] entry %u head %08X body type %u, nodes with matrices:", entry, head, ld8(slot + 0x2A));
            for (std::uint32_t n = 0; n < (head & 0xFFFFu) && n < 128; ++n)
                if (ld32(sk + n * 0x90u + 0x80)) std::fprintf(stderr, " %u", n);
            std::fprintf(stderr, "; outside parents:");
            for (std::uint32_t n = 0; n < (head & 0xFFFFu) && n < 128; ++n) {
                const std::uint32_t parent = ld32(sk + n * 0x90u + 0x88);
                if (parent && (parent < sk || parent >= sk + (head & 0xFFFFu) * 0x90u)) std::fprintf(stderr, " %u->%08X", n, parent);
            }
            std::fprintf(stderr, " (skeleton %08X, character %08X)\n", sk, ld32(slot + 0x20));
        }
    }
    const std::uint32_t records = ld32(0x002D0240u), player = ld32(0x004B03A0u + 0x24u);
    static std::uint8_t want[kSlots];
    std::uint8_t now[kSlots] = {};
    if (near_people > 0 && (ld32(kModelWord) & 0x800u) && good(records) && good(player)) {
        float px, pz;
        std::uint32_t w = ld32(player + 0x150);
        std::memcpy(&px, &w, 4);
        w = ld32(player + 0x158);
        std::memcpy(&pz, &w, 4);
        static float dist[kSlots], order[kSlots];
        static std::uint8_t kind[kSlots];  // 0 = no one, 1 = someone, 2 = a soldier whose type has a usable light model
        std::uint32_t count = 0;
        for (std::uint32_t i = 0; i < kSlots; ++i) {
            const std::uint32_t slot = records + i * 0x2150u;
            kind[i] = 0;
            if (!ld8(slot + 0x28)) continue;
            const std::uint32_t c = ld32(slot + 0x20);
            if (!good(c)) continue;
            float x, z;
            w = ld32(c + 0x150);
            std::memcpy(&x, &w, 4);
            w = ld32(c + 0x158);
            std::memcpy(&z, &w, 4);
            dist[i] = (x - px) * (x - px) + (z - pz) * (z - pz);
            order[count++] = dist[i];
            std::uint32_t e = ld32(slot + 0x24);
            if (e >= kShadow && e < kShadow + kCount * 0xC8u) e -= kShadow - kEntries;
            const std::uint32_t entry = (e - kEntries) / 0xC8u;
            kind[i] = (ld8(c + 0x232) == 7 && e >= kEntries && entry < kCount && usable[entry]) ? 2 : 1;
        }
        constexpr float kFarModel = 7000.0f;
        const bool normal = g_loaded && g_values.soldier_models == 0 && !std::getenv("PS2_DW3_MODEL_LOD");
        if (normal || count > static_cast<std::uint32_t>(near_people)) {
            if (!normal) std::nth_element(order, order + near_people, order + count);
            const float edge = normal ? kFarModel * kFarModel : order[near_people];
            for (std::uint32_t i = 0; i < kSlots; ++i)
                if (kind[i] == 2) now[i] = want[i] ? dist[i] > edge * 0.77f : dist[i] > edge;  // squared distances: 0.88 squared
        }
    }
    for (std::uint32_t i = 0; i < kSlots; ++i) {
        want[i] = now[i];
        if (ld8(kWant + i) != now[i]) st8(kWant + i, now[i]);
    }
}

// PS2_DW3_TRACE_CHARS=<file>,<first call>,<calls>: test aid, every live character record (pool
// at 0x2D0640, 0x290 bytes each) once per vblank, for offline study of how people move. File:
// per vblank [u32 call][u32 game frame (0x2D0588)][u32 player record][u32 count], then count x
// ([u32 pool index][0x290 bytes]).
void trace_chars() {
    static const char *spec = std::getenv("PS2_DW3_TRACE_CHARS");
    if (!spec) return;
    static std::FILE *out = nullptr;
    static unsigned first = 0, calls = 0, call = 0;
    static bool parsed = false;
    if (!parsed) {
        parsed = true;
        char path[512] = {};
        if (std::sscanf(spec, "%511[^,],%u,%u", path, &first, &calls) != 3) return;
        out = std::fopen(path, "wb");
        if (!out) std::fprintf(stderr, "[trace-chars] cannot write %s\n", path);
    }
    const unsigned now = call++;
    if (!out || now < first) return;
    if (now >= first + calls) {
        std::fclose(out);
        out = nullptr;
        std::fprintf(stderr, "[trace-chars] %u vblanks written\n", calls);
        return;
    }
    const std::uint32_t pool = ld32(0x002D0640u);
    if (pool < 0x00100000u || pool + kMaxPool * 0x290u > kRamSize) return;
    static std::vector<std::uint32_t> buf;
    buf.clear();
    std::uint32_t count = 0;
    for (std::uint32_t i = 0; i < kMaxPool; ++i) {
        const std::uint32_t r = pool + i * 0x290u;
        if (ld8(r + 0x238) == 0x4A || static_cast<std::int16_t>(ld16(r + 0x21C)) <= 0) continue;
        buf.push_back(i);
        for (std::uint32_t w = 0; w < 0x290u; w += 4) buf.push_back(ld32(r + w));
        ++count;
    }
    const std::uint32_t head[4] = {now, ld32(0x002D0588u), ld32(0x004B03A0u + 0x24u), count};
    std::fwrite(head, 4, 4, out);
    std::fwrite(buf.data(), 4, buf.size(), out);
    // PS2_DW3_TRACE_SQUADS=<file>: with it, for the same vblanks, the squads' table on the map (0x2F2570, 2 x 255 of 0x48 bytes).
    static std::FILE *squads = [] { const char *e = std::getenv("PS2_DW3_TRACE_SQUADS"); return e ? std::fopen(e, "wb") : nullptr; }();
    if (squads) std::fwrite(g_ram + 0x002F2570u, 0x48u, 510, squads);
}

void apply() {
    trace_chars();
    body_room();
    pose_lod();
    model_lod();
    watch_ground();
    // ORIGINAL at start-up, when the disc (a merged image, or Xtreme Legends with the Dynasty
    // Warriors 3 disc beside it) has what ORIGINAL reads. PS2_AUTO_ORIGINAL=0 leaves it to the
    // main menu, as on the console (for scripts that go through the menus themselves).
    {
        static const bool wanted = [] { const char *e = std::getenv("PS2_AUTO_ORIGINAL"); return !e || std::atoi(e) != 0; }();
        static int ready = -1;
        if (ready < 0 && disc::is_open()) {
            ready = disc::find("SLUS_202.77") && disc::find("LINKDATA.BNS") ? 1 : 0;
            if (wanted) std::fprintf(stderr, "[original] %s\n", ready ? "the Dynasty Warriors 3 files are on the disc: ORIGINAL loads before the main menu" : "no Dynasty Warriors 3 files on the disc: ORIGINAL cannot load");
        }
        st32(kAutoOriginalWord, wanted && ready == 1 ? 1u : 0u);
    }
    // Soldier model detail (patch_elf.py MODEL_WORD): the game's own 2-player flag, or 0x400 when
    // the lighter models are asked for. Read by the game only while a battle loads.
    {
        std::uint32_t low = 0;
        if (g_loaded) {
            std::lock_guard<std::mutex> lock(g_mutex);
            low = g_values.soldier_models;
        }
        if (const char *e = std::getenv("PS2_DW3_SOLDIER_MODELS")) low = static_cast<std::uint32_t>(std::atoi(e));
        const std::uint32_t two_player = ld32(kModeFlagsWord) & 0x400u;
        // (0, normal models, loads both as well when soldiers are drawn far away: model_lod())
        const bool both = low == 2 || (low == 0 && squads::enabled() && soldier_factor(g_values) > 1.3f);
        st32(kModelWord, two_player | (low == 1 ? 0x400u : 0u) | (both && !two_player ? 0x800u : 0u));
    }
    // Field of view and widescreen: the patched code has no other source for these words, so they
    // are written whether or not there is a settings file (defaults = the original game).
    {
        float fov = 41.539f;
        if (g_loaded) {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (g_values.fov > 41.6f) fov = g_values.fov;
        }
        if (const char *e = std::getenv("PS2_DW3_FOV")) fov = static_cast<float>(std::atof(e));
        // Wide only while a wide picture is on screen: in menus and the character ring the window
        // shows a 4:3 picture, and the game's 3D there (the character models) must keep 4:3 too.
        const bool wide = widescreen() && wide_scene_now();
        // The ground reaches half the view's width in the game; a wider picture or view needs more.
        // 16:9: 0.875, the value of the user's widescreen code, which covers a field of view of 64
        // in their emulator; more only past that. (A larger factor draws ground nobody sees, and
        // ground strips cost all three threads.)
        const float floor = wide ? 0.875f * std::max(1.0f, fov / 64.0f) : std::min(1.5f, 0.5f * std::max(1.0f, fov / 41.539f));
        const float aspect = wide ? 4.0f / 3.0f : 1.0f;
        std::uint32_t bits;
        std::memcpy(&bits, &fov, 4);
        st32(kFovWord, bits);
        std::memcpy(&bits, &floor, 4);
        st32(kFloorWord, bits);
        // The natural-scale HUD code from the user's pnach (profile section "16:9 Natural-Scale HUD",
        // code at 0xF0000, found by its first instruction). Its settings are five words: size factors
        // in 16.16 (0.75 wide, 1.0 high, twice) and an "on" flag. It is for 16:9 only, where the
        // game would otherwise stretch its HUD by a third; in 4:3 it is off and the HUD is the game's.
        if (ld32(0x000F0000u) == 0x27BDFF80u) {
            st32(0x000F3F00u, 0xC000u);
            st32(0x000F3F04u, 0x10000u);
            st32(0x000F3F18u, 0xC000u);
            st32(0x000F3F1Cu, 0x10000u);
            st32(0x000F3F08u, wide ? 1u : 0u);
        }
        // Only where the game's own values are in place (the executable's data, in a battle or not).
        std::memcpy(&bits, &aspect, 4);
        for (const std::uint32_t at : kAspectWords)
            if (ld32(at) == 0x3F800000u || ld32(at) == 0x3FAAAAABu) st32(at, bits);
    }
    {
        std::uint32_t activity = Values{}.soldier_activity, fighters = Values{}.soldier_fighters;
        if (g_loaded) {
            std::lock_guard<std::mutex> lock(g_mutex);
            activity = g_values.soldier_activity;
            fighters = g_values.soldier_fighters;
        }
        if (const char *e = std::getenv("PS2_DW3_ACTIVITY")) activity = static_cast<std::uint32_t>(std::atoi(e));
        apply_activity(std::min(activity, 10u));
        // How many soldiers may go for one enemy soldier (patch_elf.py ENGAGE_CODE): 5 is the game's
        // own count and rule; above it (or 0, no limit) a soldier is also held back only by a squadmate
        // between it and its enemy. PS2_DW3_ENGAGE=0/1 and PS2_DW3_ATTACKERS=<n> (test aids) override.
        static const char *engage = std::getenv("PS2_DW3_ENGAGE");
        static const char *attackers = std::getenv("PS2_DW3_ATTACKERS");
        st32(kEngageWord, engage ? (std::atoi(engage) != 0 ? 1u : 0u) : (fighters != 5 ? 1u : 0u));
        st32(kAttackersWord, attackers ? static_cast<std::uint32_t>(std::atoi(attackers)) : fighters == 0 ? 255u : fighters);
        // Map-cell caps (patch_elf.py CELL_FREE_CODE): 1 lets a squad into any cell however many are
        // there already. Off: measured at 40 to a squad (three battles, 30 s each) it put more men in
        // the fight (79% with an enemy, from 68%) but on the same few enemies (crowded 11% -> 28%,
        // circling 38% -> 49%) for the same hits. PS2_DW3_CELLS=1 (test aid) turns it on.
        // The cells' people counters (bytes, at most 255) cannot hold big squads: the test is off for those (below).
        static const char *cells = std::getenv("PS2_DW3_CELLS");
        if (cells) st32(kCellFreeWord, std::atoi(cells) != 0 ? 1u : 0u);
        // Members a squad, from squad_size (PS2_DW3_SQUAD_MEMBERS=<n> test aid).
        // The Squad Size section's battle-start pass (0x06060000) reads the byte once a battle, when
        // its block at 0x06061000 ("2S3D", then a flag the stage load clears) shows it has not run;
        // the size it used is noted (before this vblank's write) for the page's note.
        {
            static std::uint32_t last_flag = 0;
            const std::uint32_t flag = ld32(0x06061000u) == 0x44335332u ? ld32(0x06061004u) : 0u;
            if (flag && !last_flag) g_battle_members.store(ld8(kSquadCountWord) ? ld8(kSquadCountWord) : 10u), g_battle_twice.store(ld8(kSquadCountWord + 1) != 0);
            last_flag = flag;
            std::uint32_t size = 1;
            bool twice = false;
            if (g_loaded) {
                std::lock_guard<std::mutex> lock(g_mutex);
                twice = g_values.squad_size == 3;
                size = twice ? 2u : g_values.squad_size;
            }
            const std::uint32_t campaign = empires::battle_squad();
            if (campaign) size = campaign, twice = false;   // Empires: the campaign's own
            std::uint32_t members = size * 10;
            static const char *forced = std::getenv("PS2_DW3_SQUAD_MEMBERS");
            if (forced) members = std::clamp<std::uint32_t>(static_cast<std::uint32_t>(std::atoi(forced)), 10u, 100u);
            // The original's squads have as many as the stage gives them, 9 at the most (0: left alone).
            const bool own = size == 1 && !campaign && !forced;
            st8(kSquadCountWord, own ? 0 : static_cast<std::uint8_t>(members));
            st8(kSquadCountWord + 1, twice ? 1 : 0);
            // How many people and squads one cell of the map takes (patch_elf.py CELL_CAPS): the game's own figures
            // for 10 a squad, and more for bigger ones. In Empires only the squads count; from 50 on, and there above 10, everyone is let in.
            const std::uint32_t men = g_battle_members.load() ? g_battle_members.load() : members;
            const bool doubled = g_battle_members.load() ? g_battle_twice.load() : twice;
            static constexpr std::uint8_t kCaps[5][4] = {{28, 37, 46, 9}, {72, 96, 119, 9}, {144, 192, 238, 9}, {110, 150, 170, 17}, {255, 255, 255, 9}};
            const std::uint8_t *caps = kCaps[campaign ? 4 : doubled ? 3 : men <= 10 ? 0 : men <= 20 ? 1 : 2];
            for (std::uint32_t i = 0; i < 4; ++i) st8(0x7F44u + i, caps[i]);
            if (!cells) st32(kCellFreeWord, men >= 50 || (campaign && men > 10) ? 1u : 0u);
        }
    }
    // PS2_DW3_GATHER=<n>: test aid, at the n-th vblank puts every living soldier in rings around the
    // player, to get the whole field on screen at once.
    {
        static const char *gather = std::getenv("PS2_DW3_GATHER");
        static long ticks = 0;
        if (gather && ++ticks >= std::atol(gather) && ticks < std::atol(gather) + 400 && (ticks - std::atol(gather)) % 40 == 0) {   // ten times, 40 vblanks apart
            const std::uint32_t pool = ld32(0x002D0640u), player = ld32(0x004B03A0u + 0x24u);
            if (pool >= 0x00100000u && pool + kMaxPool * 0x290u <= kRamSize && player >= pool && player < pool + kMaxPool * 0x290u) {
                float px, pz;
                std::uint32_t w = ld32(player + 0x150);
                std::memcpy(&px, &w, 4);
                w = ld32(player + 0x158);
                std::memcpy(&pz, &w, 4);
                // In front of the player: PS2_DW3_GATHER_TURN=<degrees> is added to the facing.
                {
                    const char *t = std::getenv("PS2_DW3_GATHER_TURN");
                    float f;
                    w = ld32(player + 0x44);
                    std::memcpy(&f, &w, 4);
                    f += (t ? static_cast<float>(std::atof(t)) : 0.0f) * 0.0174533f;
                    px += 1400.0f * std::sin(f), pz += 1400.0f * std::cos(f);
                }
                // PS2_DW3_GATHER_GRID=1: rows of 30, 70 apart, from 300 in front of the player on, all
                // in the camera's view (to draw as many people as the pool holds).
                static const bool grid = std::getenv("PS2_DW3_GATHER_GRID") != nullptr;
                float facing = 0;
                {
                    const std::uint32_t fw = ld32(player + 0x44);
                    std::memcpy(&facing, &fw, 4);
                }
                const float ox = px - 1400.0f * std::sin(facing), oz = pz - 1400.0f * std::cos(facing);  // the player
                std::uint32_t n = 0;
                for (std::uint32_t i = 0; i < kMaxPool; ++i) {
                    const std::uint32_t r = pool + i * 0x290u;
                    if (r == player || ld8(r + 0x238) == 0x4A || ld8(r + 0x232) != 7) continue;
                    const float ring = 110.0f + 110.0f * static_cast<float>(n / 24), turn = 0.2618f * static_cast<float>(n % 24) + 0.1f * static_cast<float>(n / 24);
                    float x = px + ring * std::cos(turn), z = pz + ring * std::sin(turn);
                    if (grid) {
                        const float ahead = 300.0f + 70.0f * static_cast<float>(n / 30), side = 70.0f * (static_cast<float>(n % 30) - 14.5f);
                        x = ox + ahead * std::sin(facing) + side * std::cos(facing);
                        z = oz + ahead * std::cos(facing) - side * std::sin(facing);
                    }
                    // PS2_DW3_GATHER_SPLIT=index|place|squad: two blocks instead, one to each side of the
                    // player (east: pool record 256 and up / place in squad 9 and up / squad number 32 and
                    // up; west: the rest), to see which of them the minimap shows.
                    static const char *split = std::getenv("PS2_DW3_GATHER_SPLIT");
                    if (split) {
                        static std::uint32_t side_n[2];
                        if (n == 0) side_n[0] = side_n[1] = 0;
                        const bool east = split[0] == 'i' ? i >= 256 : split[0] == 'p' ? ld8(r + 0x233) >= 9 : ld8(r + 0x238) >= 32;
                        const std::uint32_t m = side_n[east]++;
                        x = px + (east ? 2500.0f : -2500.0f) + 90.0f * static_cast<float>(m % 12) * (east ? 1.0f : -1.0f);
                        z = pz - 1500.0f + 90.0f * static_cast<float>(m / 12);
                    }
                    std::uint32_t xb, zb;
                    std::memcpy(&xb, &x, 4);
                    std::memcpy(&zb, &z, 4);
                    st32(r + 0x50, xb), st32(r + 0x150, xb), st32(r + 0x58, zb), st32(r + 0x158, zb);
                    ++n;
                }
                std::fprintf(stderr, "[gather] moved %u soldiers to the player\n", n);
            }
        }
    }
    // Demo time limit for the patched check (patch_elf.py DEMO_CODE); needed even without a settings file.
    {
        static const char *ai = std::getenv("PS2_DW3_AI_PLAYER");
        st32(kDemoLimitWord, ai && std::strcmp(ai, "demo") == 0 ? 0x7FFFFFFFu : 0xE10u);
    }
    // The pool budgets too: the hooked code has no other source for them.
    {
        std::uint32_t people = Values{}.battle_size;
        if (g_loaded) {
            std::lock_guard<std::mutex> lock(g_mutex);
            people = g_values.battle_size;
        }
        apply_pool(people);
    }
    if (!g_loaded) return;
    Values v;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        v = g_values;
    }
    std::uint32_t limit = v.unit_limit ? held_limit(v.unit_limit) : auto_limit();
    // PS2_DW3_FORCE_CAP=<people>,<vblank>: test aid, the cap drops to that many from that vblank on
    // (to watch how fast the game lets people go).
    {
        static const char *force = std::getenv("PS2_DW3_FORCE_CAP");
        static std::uint64_t ticks = 0;
        ++ticks;
        if (force) {
            unsigned people = 0, from = 0;
            if (std::sscanf(force, "%u,%u", &people, &from) == 2 && ticks >= from) limit = std::min<std::uint32_t>(limit, people);
        }
    }
    // Split screen shares a packet block. Player 2 starts 0x14810 bytes after player 1.
    if (ld32(kModeFlagsWord) & 0x400u) limit = std::min(limit, 2u * (0x14810u / 0x140u));
    st32(kUnitLimitWord, limit);
    // The game copies the limit into its people cap (gp-0x7F28 = 0x2D0248) only when a battle
    // loads, halved in 2-player mode (flag 0x400 at gp-0x7A70); keep it current so the setting
    // applies immediately. The slot code culls the farthest people when the cap drops.
    st32(kBattleCapWord, (ld32(kModeFlagsWord) & 0x400u) ? limit / 2 : limit);
    // How many slots the game looks through for people to take off the screen (patch_elf.py
    // SLOTS_HOOK, SLOT_LOOK_WORD): all of them, so that a cap that drops reaches everybody.
    st32(0x7F40u, (ld32(kModeFlagsWord) & 0x400u) ? limit / 2 : kMaxUnits);
    std::uint32_t bits;
    std::memcpy(&bits, &v.view_distance, 4);
    st32(kViewDistanceWord, bits);
    const float soldier = soldier_factor(v);
    std::memcpy(&bits, &soldier, 4);
    st32(kSoldierRangeWord, bits);
    dw3bot::step();
    empires::step();
    // PS2_DW3_AI_PLAYER=<n>: test aid, hands player 1 to the game's AI by giving its character
    // record the CPU flag the game tests (byte +0x232: 0 = human, nonzero = CPU). Records are the
    // 0x290-byte soldier pool from the pointer at gp-0x7B30 (0x2D0640); +0x238 0x4A = empty.
    static const char *ai_player = std::getenv("PS2_DW3_AI_PLAYER");
    // PS2_DW3_AI_PLAYER=demo: set mode bit 0x10 (gp-0x7A70 = 0x2D0700). With it the player
    // controller (0x1D4F00) skips the pad and the AI loop (0x181E60) runs the AI think routine
    // 0x1824F0 for the player too, as for every CPU character.
    // The demo would end after 60 s of battle clock; the patched check reads its limit from
    // kDemoLimitWord (patch_elf.py DEMO_CODE): native unless this switch is on.
    if (ai_player && std::strcmp(ai_player, "demo") == 0) {
        st32(kModeFlagsWord, ld32(kModeFlagsWord) | 0x10u);
    } else if (ai_player && std::strcmp(ai_player, "me") == 0) {  // a state saved with it, for the pad again
        st32(kModeFlagsWord, ld32(kModeFlagsWord) & ~0x10u);
    } else if (ai_player) {
        const std::uint32_t pool = ld32(0x002D0640u);
        static bool reported = false;
        if (pool >= 0x00100000u && pool < kRamSize) {
            std::uint32_t histogram[256] = {}, humans = 0, human = 0, squad = 0;
            for (std::uint32_t i = 0; i < 240; ++i) {
                const std::uint32_t r = pool + i * 0x290;
                if (ld8(r + 0x238) == 0x4A) continue;
                const std::uint8_t flag = ld8(r + 0x232);
                ++histogram[flag];
                if (flag == 0 && !human) human = r;
                // A bodyguard (flag 1) points at its leader's squad data from +0x240.
                if (flag == 1 && !squad) squad = ld32(r + 0x240);
            }
            if (human) {
                ++humans;
                st8(human + 0x232, static_cast<std::uint8_t>(std::atoi(ai_player)));
                if (squad && std::getenv("PS2_DW3_AI_SQUAD")) st32(human + 0x240, squad);
            }
            if (humans && !reported) {
                reported = true;
                std::fprintf(stderr, "[ai-player] gave %u human record(s) flag %d; flags in use:", humans, std::atoi(ai_player));
                for (int f = 0; f < 256; ++f)
                    if (histogram[f]) std::fprintf(stderr, " %02X:%u", f, histogram[f]);
                std::fprintf(stderr, "\n");
            }
        }
    }
    // PS2_DW3_TRACK_TARGET=1: every five seconds, how soldiers pick targets (character record +0x20C
    // points at the character a soldier is going for).
    static const bool track_target = std::getenv("PS2_DW3_TRACK_TARGET") != nullptr;
    if (track_target) {
        static std::uint32_t before[kMaxPool];
        static int tick = 0;
        static std::uint64_t took_player = 0, left_fight = 0, took_far = 0, near_sum = 0, on_player_sum = 0, far_on_player_sum = 0, samples = 0;
        static std::uint16_t chased[kMaxPool];
        static std::uint64_t targets = 0, chasers = 0, mobbed = 0, gaps = 0, tight = 0;
        static double gap_sum = 0;
        const std::uint32_t pool = ld32(0x002D0640u), player = ld32(0x004B03A0u + 0x24u);
        const auto in_pool = [&](std::uint32_t r) { return r >= pool && r < pool + kMaxPool * 0x290u && (r - pool) % 0x290u == 0; };
        const auto live = [&](std::uint32_t r) { return ld8(r + 0x238) != 0x4A && static_cast<std::int16_t>(ld16(r + 0x21C)) > 0; };
        const auto apart = [&](std::uint32_t a, std::uint32_t b) {
            float ax, az, bx, bz;
            std::uint32_t w[4] = {ld32(a + 0x50), ld32(a + 0x58), ld32(b + 0x50), ld32(b + 0x58)};
            std::memcpy(&ax, &w[0], 4);
            std::memcpy(&az, &w[1], 4);
            std::memcpy(&bx, &w[2], 4);
            std::memcpy(&bz, &w[3], 4);
            return std::sqrt((ax - bx) * (ax - bx) + (az - bz) * (az - bz));
        };
        if (pool >= 0x00100000u && pool < kRamSize && in_pool(player)) {
            std::uint32_t near = 0, on_player = 0, far_on_player = 0;
            for (std::uint32_t i = 0; i < kMaxPool; ++i) {
                const std::uint32_t r = pool + i * 0x290u;
                if (!live(r) || r == player || ld8(r + 0x234) == ld8(player + 0x234)) {
                    before[i] = 0;
                    continue;
                }
                // The enemy it is after: squad id (+0x236) and place in that squad (+0x235), matched
                // against the other characters' own squad id (+0x238) and place (+0x233).
                std::uint32_t target = 0;
                if (ld8(r + 0x236) == ld8(player + 0x238) && ld8(r + 0x235) == ld8(player + 0x233)) {
                    target = player;
                } else {
                    for (std::uint32_t k = 0; k < kMaxPool; ++k) {
                        const std::uint32_t o = pool + k * 0x290u;
                        if (o != r && live(o) && ld8(o + 0x234) != ld8(r + 0x234) && ld8(o + 0x238) == ld8(r + 0x236) && ld8(o + 0x233) == ld8(r + 0x235)) {
                            target = o;
                            break;
                        }
                    }
                }
                const float to_player = apart(r, player);
                {
                    // Where it is heading (+0x150/+0x158) against where the player stands.
                    float dx, dz, px, pz;
                    std::uint32_t w[4] = {ld32(r + 0x150), ld32(r + 0x158), ld32(player + 0x50), ld32(player + 0x58)};
                    std::memcpy(&dx, &w[0], 4);
                    std::memcpy(&dz, &w[1], 4);
                    std::memcpy(&px, &w[2], 4);
                    std::memcpy(&pz, &w[3], 4);
                    const float gap = std::sqrt((dx - px) * (dx - px) + (dz - pz) * (dz - pz));
                    static std::uint64_t heading[4], total[4], shown = 0;
                    const int band = to_player < 800.0f ? 0 : to_player < 1500.0f ? 1 : to_player < 3000.0f ? 2 : 3;
                    ++total[band];
                    if (gap < 300.0f) ++heading[band];
                    if (tick % 300 == 299 && i == kMaxPool - 1) (void)shown;
                    if (tick % 300 == 299 && ++shown % 1 == 0 && i + 1 == kMaxPool) {}
                    static int last_tick = -1;
                    if (tick % 300 == 299 && last_tick != tick) {
                        last_tick = tick;
                        std::fprintf(stderr, "[heading] enemies heading for the player's spot, by their distance from the player: under 800: %.0f%% of %llu, 800-1500: %.0f%% of %llu, 1500-3000: %.0f%% of %llu, over 3000: %.0f%% of %llu\n",
                                     total[0] ? 100.0 * heading[0] / total[0] : 0.0, static_cast<unsigned long long>(total[0] / 300), total[1] ? 100.0 * heading[1] / total[1] : 0.0,
                                     static_cast<unsigned long long>(total[1] / 300), total[2] ? 100.0 * heading[2] / total[2] : 0.0, static_cast<unsigned long long>(total[2] / 300),
                                     total[3] ? 100.0 * heading[3] / total[3] : 0.0, static_cast<unsigned long long>(total[3] / 300));
                        for (int k = 0; k < 4; ++k) heading[k] = total[k] = 0;
                    }
                }
                if (to_player < 1500.0f) ++near;
                if (target == player) {
                    ++on_player;
                    if (to_player >= 1500.0f) ++far_on_player;
                    if (before[i] != player) {
                        ++took_player;
                        if (to_player >= 1500.0f) ++took_far;
                        // It had someone alive within reach and let them go.
                        if (in_pool(before[i]) && live(before[i]) && apart(r, before[i]) < 600.0f) ++left_fight;
                    }
                }
                before[i] = target;
                if (in_pool(target)) ++chased[(target - pool) / 0x290u];
            }
            // How many go for the same enemy, and how close soldiers stand to their nearest comrade.
            for (std::uint32_t i = 0; i < kMaxPool; ++i) {
                if (chased[i]) {
                    ++targets;
                    chasers += chased[i];
                    if (chased[i] >= 5) ++mobbed;
                    chased[i] = 0;
                }
            }
            if (tick % 30 == 0) {
                for (std::uint32_t i = 0; i < kMaxPool; ++i) {
                    const std::uint32_t r = pool + i * 0x290u;
                    if (!live(r) || ld8(r + 0x232) != 7 || apart(r, player) > 3000.0f) continue;
                    float best = 1e9f;
                    for (std::uint32_t k = 0; k < kMaxPool; ++k) {
                        const std::uint32_t o = pool + k * 0x290u;
                        if (k != i && live(o)) best = std::min(best, apart(r, o));
                    }
                    if (best < 1e8f) {
                        gap_sum += best;
                        ++gaps;
                        if (best < 60.0f) ++tight;
                    }
                }
            }
            near_sum += near;
            on_player_sum += on_player;
            far_on_player_sum += far_on_player;
            ++samples;
        }
        if (++tick % 300 == 0 && samples) {
            std::fprintf(stderr, "[target] enemies within 1500 of the player %.0f, going for the player %.1f (%.1f of them from farther than 1500); in 5 s %llu took the player as target, %llu of them from "
                                 "farther than 1500, %llu dropped a live target within 600 to do it\n",
                         static_cast<double>(near_sum) / samples, static_cast<double>(on_player_sum) / samples, static_cast<double>(far_on_player_sum) / samples,
                         static_cast<unsigned long long>(took_player), static_cast<unsigned long long>(took_far), static_cast<unsigned long long>(left_fight));
            std::fprintf(stderr, "[crowd] %.1f soldiers per enemy being chased, %.1f enemies with 5 or more on them; nearest other person %.0f away on average, %.0f%% closer than 60\n",
                         targets ? static_cast<double>(chasers) / targets : 0.0, static_cast<double>(mobbed) / samples, gaps ? gap_sum / gaps : 0.0, gaps ? 100.0 * tight / gaps : 0.0);
            targets = chasers = mobbed = gaps = tight = 0;
            gap_sum = 0;
            took_player = left_fight = took_far = near_sum = on_player_sum = far_on_player_sum = samples = 0;
        }
    }
    // PS2_DW3_TRACK_SPAWN=1: when soldiers of a squad appear, logs each one's distance to its nearest
    // squad mate at that moment and two seconds later (are squads created bunched up?).
    static const bool track_spawn = std::getenv("PS2_DW3_TRACK_SPAWN") != nullptr;
    if (track_spawn) {
        struct Seen {
            std::uint32_t squad = 0;
            int age = -1;
            float first = 0;
        };
        static Seen seen[kMaxPool];
        static int tick = 0;
        ++tick;
        const std::uint32_t pool = ld32(0x002D0640u);
        const auto live = [&](std::uint32_t r) { return ld8(r + 0x238) != 0x4A && ld8(r + 0x232) == 7 && ld32(r + 0x21C) != 0; };
        const auto nearest = [&](std::uint32_t i) {
            const std::uint32_t r = pool + i * 0x290, squad = ld32(r + 0x240);
            float x, z, best = 1e9f;
            std::uint32_t wx = ld32(r + 0x50), wz = ld32(r + 0x58);
            std::memcpy(&x, &wx, 4);
            std::memcpy(&z, &wz, 4);
            for (std::uint32_t k = 0; k < kMaxPool; ++k) {
                const std::uint32_t o = pool + k * 0x290;
                if (k == i || !live(o) || ld32(o + 0x240) != squad) continue;
                float ox, oz;
                std::uint32_t a = ld32(o + 0x50), b = ld32(o + 0x58);
                std::memcpy(&ox, &a, 4);
                std::memcpy(&oz, &b, 4);
                best = std::min(best, std::sqrt((x - ox) * (x - ox) + (z - oz) * (z - oz)));
            }
            return best;
        };
        for (std::uint32_t i = 0; i < kMaxPool && pool >= 0x00100000u && pool < kRamSize; ++i) {
            const std::uint32_t r = pool + i * 0x290;
            Seen &e = seen[i];
            if (!live(r)) {
                e.age = -1;
                continue;
            }
            if (e.age < 0 || e.squad != ld32(r + 0x240)) {
                e.squad = ld32(r + 0x240);
                e.age = 0;
                e.first = -1;
            }
            if (e.age == 1) e.first = nearest(i);   // one tick after it appears, so its mates are there too
            if (e.age == 120 && e.first >= 0)
                std::fprintf(stderr, "[spawn] tick %d squad %08X soldier %u: nearest mate %.0f when it appeared, %.0f two seconds later\n", tick, e.squad, i, e.first, nearest(i));
            ++e.age;
        }
    }
    // PS2_DW3_DUMP_UNITS=<frames>: after that many vblanks, write every non-soldier character record
    // (flag +0x232 != 7) of the soldier pool to logs as hex, once (for comparing player and AI).
    static const char *dump_units = std::getenv("PS2_DW3_DUMP_UNITS");
    if (dump_units) {
        static int countdown = std::atoi(dump_units);
        if (countdown >= 0 && --countdown < 0) {
            const std::uint32_t pool = ld32(0x002D0640u);
            if (std::FILE *f = std::fopen("units_dump.txt", "w")) {
                for (std::uint32_t i = 0; i < 240 && pool >= 0x00100000u && pool < kRamSize; ++i) {
                    const std::uint32_t r = pool + i * 0x290;
                    if (ld8(r + 0x238) == 0x4A || ld8(r + 0x232) == 7) continue;
                    std::fprintf(f, "record %u at %08X flag %02X\n", i, r, ld8(r + 0x232));
                    for (std::uint32_t o = 0; o < 0x290; o += 16) {
                        std::fprintf(f, "  %03X:", o);
                        for (std::uint32_t b = 0; b < 16; b += 4) std::fprintf(f, " %08X", ld32(r + o + b));
                        std::fprintf(f, "\n");
                    }
                    const std::uint32_t squad = ld32(r + 0x240);
                    if (squad >= 0x00100000u && squad < kRamSize && (squad & 3) == 0) {
                        std::fprintf(f, "squad of %u at %08X\n", i, squad);
                        for (std::uint32_t o = 0; o < 0x200; o += 16) {
                            std::fprintf(f, "  %03X:", o);
                            for (std::uint32_t b = 0; b < 16; b += 4) std::fprintf(f, " %08X", ld32(squad + o + b));
                            std::fprintf(f, "\n");
                        }
                    }
                }
                std::fclose(f);
                std::fprintf(stderr, "[units] dumped to units_dump.txt\n");
            }
        }
    }
    // PS2_DW3_RAMDUMP=<n1,n2,...>: at those vblank counts (from start or load) write the first
    // 32 MB of EE RAM to ramdump_<n>.bin, for finding game state by diffing.
    static const char *ramdump = std::getenv("PS2_DW3_RAMDUMP");
    if (ramdump) {
        static int tick = 0;
        ++tick;
        for (const char *p = ramdump; *p;) {
            const int at = std::atoi(p);
            if (at == tick) {
                char name[64];
                std::snprintf(name, sizeof name, "ramdump_%d.bin", at);
                if (std::FILE *f = std::fopen(name, "wb")) {
                    static const std::uint32_t limit = std::getenv("PS2_DW3_RAMDUMP_BIG") ? 0x07000000u : kGameRamSize;
                    for (std::uint32_t a = 0; a < limit; a += 4) {
                        const std::uint32_t w = ld32(a);
                        std::fwrite(&w, 4, 1, f);
                    }
                    std::fclose(f);
                }
            }
            while (*p && *p != ',') ++p;
            if (*p == ',') ++p;
        }
    }
    // PS2_DW3_COUNTERS=1: finds counters in the first 32 MB of RAM. Every 60 refreshes it keeps the
    // words that went up by 1-60 since the last look, and after ten looks prints the survivors with
    // their steps: a word that steps 60 is a refresh counter, one that steps less in a heavy scene
    // and 60 in a light one counts the game's own frames.
    static const bool counters = std::getenv("PS2_DW3_COUNTERS") != nullptr;
    if (counters) {
        struct Candidate {
            std::uint32_t address, last;
            std::uint8_t steps[12];
        };
        static std::vector<Candidate> candidates;
        static std::vector<std::uint32_t> before;
        static int tick = 0, round = -1;
        if (++tick % 60 == 0 && round < 11) {
            if (round < 0) {
                before.resize(kGameRamSize / 4);
                for (std::uint32_t i = 0; i < kGameRamSize / 4; ++i) before[i] = ld32(i * 4);
            } else if (round == 0) {
                for (std::uint32_t i = 0; i < kGameRamSize / 4; ++i) {
                    const std::uint32_t now = ld32(i * 4), step = now - before[i];
                    if (step >= 1 && step <= 60) candidates.push_back({i * 4, now, {static_cast<std::uint8_t>(step)}});
                }
                before = {};
            } else {
                std::size_t kept = 0;
                for (Candidate &c : candidates) {
                    const std::uint32_t now = ld32(c.address), step = now - c.last;
                    if (step < 1 || step > 60) continue;
                    c.last = now;
                    c.steps[round] = static_cast<std::uint8_t>(step);
                    candidates[kept++] = c;
                }
                candidates.resize(kept);
            }
            if (++round == 11) {
                std::fprintf(stderr, "[counters] %zu words stepped 1-60 in every one of 11 seconds\n", candidates.size());
                std::size_t shown = 0;
                for (const Candidate &c : candidates) {
                    if (++shown > 400) break;
                    std::fprintf(stderr, "[counters] %08X:", c.address);
                    for (int i = 0; i < 11; ++i) std::fprintf(stderr, " %u", c.steps[i]);
                    std::fprintf(stderr, "\n");
                }
            }
        }
    }
    // PS2_DW3_SLOTS=1: once a second, the most people render slots in use (slot records of
    // 0x2150 bytes from the pointer at 0x2D0240; a slot holds someone when its byte +0x28 != 0).
    static const bool slots = std::getenv("PS2_DW3_SLOTS") != nullptr;
    if (slots) {
        static std::uint32_t frames = 0, peak = 0;
        const std::uint32_t records = ld32(0x002D0240u);
        if (records >= 0x00100000u && records < kRamSize) {
            std::uint32_t used = 0;
            for (std::uint32_t i = 0; i < kMaxUnits; ++i) used += ld8(records + i * 0x2150 + 0x28) != 0;
            peak = std::max(peak, used);
        }
        // The frame's draw packets: two buffers, descriptors at 0x461E00 and 0x461E20 (+0 write
        // pointer, +4 start). Sampled at vblank, so the peak is of what was written by then.
        static std::uint32_t packets = 0;
        for (std::uint32_t d = 0x00461E00u; d <= 0x00461E20u; d += 0x20u) {
            const std::uint32_t at = ld32(d) & 0x0FFFFFFFu, base = ld32(d + 4) & 0x0FFFFFFFu;
            if (base && at >= base) packets = std::max(packets, at - base);
        }
        if (++frames % 60 == 0) {
            // The soldier pool: every person who exists on the field (records of 0x290 bytes from the
            // pointer at 0x2D0640; byte +0x238 is 0x4A in a free record, +0x234 is the army).
            std::uint32_t pool_used = 0, army[2] = {};
            const std::uint32_t pool = ld32(0x002D0640u);
            // 240 records in executables without the pool hooks (the Soldier Pool sections as they come).
            const std::uint32_t kPoolRecords = pool_capacity() ? pool_capacity() : 240u;
            if (pool >= 0x00100000u && pool < kRamSize)
                for (std::uint32_t i = 0; i < kPoolRecords; ++i) {
                    const std::uint32_t r = pool + i * 0x290;
                    if (ld8(r + 0x238) == 0x4A) continue;
                    ++pool_used;
                    ++army[ld8(r + 0x234) & 1u];
                }
            std::fprintf(stderr, "[slots] people slots in use (peak) %u, draw packets %u KB, cap %u, pool %u of %u (armies %u + %u)\n", peak, packets >> 10, v.unit_limit ? std::min(v.unit_limit, g_held_cap) : g_auto_cap, pool_used,
                         std::min(kPoolRecords, v.battle_size), army[0], army[1]);
            peak = packets = 0;
        }
    }
}

std::uint32_t field_people() { return g_field_people; }
std::uint32_t held_people() { return g_held_cap; }
std::uint32_t field_people_all() { return g_field_all; }

std::uint32_t upscaler() {
    static const char *const forced = std::getenv("PS2_FSR2");
    if (forced) return static_cast<std::uint32_t>(std::clamp(std::atoi(forced), 0, 4));
    const std::uint32_t smaller = g_values.effects[kFxUpscaling];
    return smaller ? smaller + 1 : g_values.effects[kFxEdges] == 2 || dlss() ? 1 : 0;
}

bool dlss() {
    static const char *const forced = std::getenv("PS2_DLSS");
    return forced ? std::atoi(forced) != 0 : g_values.effects[kFxDlss] != 0;
}

std::uint32_t button_icons() {
    static const char *const forced = std::getenv("PS2_BUTTONS");
    return forced ? static_cast<std::uint32_t>(std::clamp(std::atoi(forced), 0, 2)) : g_values.button_icons;
}

bool fsr() {
    static const char *const forced = std::getenv("PS2_FSR");
    return forced ? std::atoi(forced) != 0 : g_values.fsr != 0;
}

std::uint32_t fsr_softness() {
    static const std::uint32_t tenths = [] { const char *e = std::getenv("PS2_FSR_SOFT"); return e ? static_cast<std::uint32_t>(std::clamp(std::atoi(e), 0, 20)) : 2u; }();
    return tenths;
}

// Dynasty Warriors 3 XL: the word at 0x2D0588 steps once per game frame (found with
// PS2_DW3_COUNTERS: 30 a second in a 120-person fight at ee_rate 100, 60 in a light scene).
std::uint32_t frame_counter() { return ld32(0x002D0588u); }

}

namespace ps2 {
std::uint32_t game_frame_counter() { return settings::frame_counter(); }

}
