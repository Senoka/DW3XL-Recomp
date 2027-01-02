#pragma once

#include "settings_lists.hpp"

#include <cstdint>
#include <string>

// Player-facing settings for the DW3 XL build, kept in a small ini file next to the game
// (settings.ini). Two are game values the patched executable reads from fixed RAM words every
// time it uses them; the render scale is read by the GPU renderer at start-up.
namespace ps2::settings {

inline constexpr std::uint32_t kUnitLimitWord = 0x7F00;    // int: people on screen (native 22)
inline constexpr std::uint32_t kViewDistanceWord = 0x7F04; // float: scenery/fog distance multiplier
// People slots in the patched executable (dw3xl/sections.txt: generated 1000 Onscreen).
inline constexpr std::uint32_t kMaxUnits = 1000;
inline constexpr std::uint32_t kBattleCapWord = 0x2D0248;  // game's people cap (copied from the limit at battle load)
inline constexpr std::uint32_t kModeFlagsWord = 0x2D0700;  // 0x400 = 2-player split screen, 0x10 = AI-played demo
inline constexpr std::uint32_t kDemoLimitWord = 0x7F0C;    // battle-clock ticks before an AI-played demo ends (native 0xE10)
inline constexpr std::uint32_t kSoldierRangeWord = 0x7F08; // float: character/horse draw distance multiplier
// Soldier pool (dw3xl/patch_elf.py hook_pool): the patched executable has room for kMaxPool people
// and reads how many may be on the field from these words.
inline constexpr std::uint32_t kPoolBudgetWord = 0x7F10;   // u16 both armies, u16 at +2 per army ("pool only" builds)
inline constexpr std::uint32_t kPoolCountWord = 0x7F18;    // u16: people in the pool now (the game's own count, widened from a byte)
inline constexpr std::uint32_t kMaxPool = 1360;   // patch_elf.py POOL_RECORDS
inline constexpr std::uint32_t kMaxBattle = 1000; // the most battle_size asks for; the others are for squads far away (dw3_squads.cpp)
// Field of view and widescreen (dw3xl/patch_elf.py VIEW_OPTIONS).
inline constexpr std::uint32_t kModelWord = 0x7F28;        // int: 0x400 = lighter soldier models at the next battle load
inline constexpr std::uint32_t kFovWord = 0x7F20;          // float: base field of view (game 41.539)
inline constexpr std::uint32_t kFloorWord = 0x7F24;        // float: how far to the sides the ground is drawn (game 0.5)
inline constexpr std::uint32_t kAspectWords[2] = {0x00282F58, 0x00282F64};  // floats: picture width factor (game 1.0)
// ORIGINAL at start-up (dw3xl/patch_elf.py AUTO_ORIGINAL_CODE): 1 = the disc holds Dynasty Warriors
// 3's files, so the game loads ORIGINAL by itself before its first main menu.
inline constexpr std::uint32_t kAutoOriginalWord = 0x7F2C;
// Soldiers who hold back (dw3xl/patch_elf.py ENGAGE_CODE), from the soldier_fighters setting:
// 1 = only a squadmate nearer than the enemy holds a soldier back from going in (0 = the game's rule:
// any squadmate in that direction), and how many may go for one enemy soldier at once (0 = the game's 5).
inline constexpr std::uint32_t kEngageWord = 0x7F30;
inline constexpr std::uint32_t kAttackersWord = 0x7F34;
inline constexpr std::uint32_t kCellFreeWord = 0x7F38;   // patch_elf.py CELL_FREE_WORD: 1 = no map-cell caps
inline constexpr std::uint32_t kSquadCountWord = 0x7F3C; // patch_elf.py SQUAD_COUNT_WORD: byte, members a squad (100 build)
// The game's "No Interlacing" code is in (profile section): frames no longer shift by half a line.
bool no_interlacing();
// The 16:9 setting, for the window and the final scaling.
bool widescreen();
// The cpu_threads setting (0 = automatic), for dw3_parallel.cpp.
std::uint32_t cpu_threads();
// The soldier_drawing setting (0 = automatic, 1 = the older way, 2 = halfway), for gs/gpu/gpu.cpp.
std::uint32_t soldier_drawing();
// True while the game is drawing a 3D scene with ground (the only pictures it draws wide); menus
// and movies stay 4:3 inside a 16:9 window.
bool wide_scene();
bool battle_paused();   // its pause menu is open, or was a moment ago
// FSR 1 for the final picture (the fsr setting; PS2_FSR=0/1 overrides it), and how much softer
// than its sharpest it sharpens, in tenths of a stop (PS2_FSR_SOFT, default 2).
bool fsr();
// Letters and flat pictures with round edges instead of square texels (smooth_text; PS2_SMOOTH_TEXT=0/1 overrides it).
bool smooth_text();
// Button pictures: 0 by the controller, 1 PlayStation, 2 Xbox (PS2_BUTTONS overrides).
std::uint32_t button_icons();
// FSR 2 for the battle's picture (gs/gpu/fsr.wgsl): 0 off, 1 for smooth edges alone, 2 to 4 drawn 1.5, 1.7 and 2 times
// smaller each way (upscaling, or anti-aliasing at its highest; PS2_FSR2=0-4 overrides them).
std::uint32_t upscaler();
// DLSS instead of FSR 2 for it, where there is one (gs/gpu/dlss.inl; PS2_DLSS=0/1 overrides). It needs Direct3D 12 from the start.
bool dlss();
// How many pictures a second are wanted: 60 the game's own, 120, 144, 240, or 1e6 for as many as can be had (gs/gpu/tween.inl).
double frame_rate();
bool no_effects();   // on the battle's picture
std::uint32_t fsr_softness();

inline constexpr std::uint32_t kMostSquad = 3;   // squad_size: normal, large, huge
inline constexpr std::uint32_t kSquadMen[kMostSquad + 1] = {0, 5, 10, 25};   // men a squad (normal: the stage's own number, 5 in nearly all)
inline constexpr const char *kSquadNames[kMostSquad + 1] = {"", "Normal (5)", "Large (10)", "Huge (25)"};

struct Values {
    std::uint32_t scale = 1;        // internal resolution, 1x-6x the PS2's (5x = 4K class; applies on restart)
    std::uint32_t unit_limit = 22;  // 22 = native; the patched executable has kMaxUnits render slots
    float view_distance = 1.0f;     // 1.0 = native
    float soldier_range = 1.0f;     // 1.0 = native; 0 = match view_distance
    std::uint32_t squad_size = 1;   // from the next battle: 1 normal (as in the original), 2 large, 3 huge (kSquadMen)
    std::uint32_t battle_size = 240; // people on the field at once, both armies (native 128); up to the pool size
    std::uint32_t soldier_spacing = 0;   // 1 = soldiers shuffle apart when they stand inside each other
    std::uint32_t soldier_fighters = 10; // how many soldiers may go for one enemy soldier at once: 5 = original game (and its rule that
                                         // any squadmate ahead holds a soldier back), 0 = no limit; fights with a player are not changed
    std::uint32_t soldier_models = 2;    // 0 = normal, 1 = the game's lighter soldier models (its 2-player ones), 2 = normal near you, lighter far away; applies when a battle loads
    std::uint32_t widescreen = 0;        // 1 = 16:9 picture with a wider view (0 = the game's 4:3)
    std::uint32_t smooth_text = 1;       // 1 = letters and flat pictures drawn smooth at higher resolutions, 0 = square texels, as the game draws them
    std::uint32_t fsr = 0;               // 1 = FSR 1 upscaling and sharpening when the resolution is below the window's size
    std::uint32_t button_icons = 0;      // button pictures: 0 = as the controller is, 1 = PlayStation, 2 = Xbox
    std::uint32_t soldier_drawing = 0;   // 0 = shapes and drawing by the graphics card where it can, 1 = by the processor and tile lists, 2 = the card draws, the processor makes the shapes
    std::uint32_t cpu_threads = 0;       // threads for soldier posing: 0 = automatic by core count, 1 = off (the game's own single thread), 2-16
    float fov = 41.5f;                   // battle camera field of view in degrees, 41.5 (the game) to 90
    std::uint32_t camera_angle = 0;      // the battle camera raised, 0 (the game's own) to 5: 6 degrees more with each (dw3_camera.cpp)
    std::uint32_t camera_speed = 5;      // how fast the right stick turns it, 1-10
    std::uint32_t turn_lock = 1;         // 1 = attacks go where the game turns them, 0 = the stick turns you all through an attack (dw3_controls.cpp)
    std::uint32_t earn_characters = 0;   // 1 = only the officers Dynasty Warriors 3 starts with, the others are earned
    std::uint32_t horse_call = 0;        // 1 = L3 brings your horse, 2 = up on the D-pad does
    Options options = kUsualOptions;     // the ones with a few named steps (settings_lists.hpp)
    Effects effects{};                   // the effects on the battle's picture (settings_lists.hpp), all off
    std::uint32_t battle_sounds = 1;     // 0: every sound the game asks for, 1: calm, 2: livelier (dw3_sound.cpp)
    std::uint32_t ee_rate = 200;    // emulated CPU speed in percent of the PS2's, 100-300: at 100 a 120-person fight runs at half speed
};
// The squad size this battle was started with (0: no battle yet).
std::uint32_t battle_squad_size();
// Soldier pool size of the running executable (0 before a battle's code is in memory, or when it
// has no pool hooks), and how many people are in the pool now.
std::uint32_t pool_capacity();
// How many people may be on the field in a 1-player battle now: near the player (battle_size, as
// far as the pool goes), and with those far away whom the longer soldier distance shows.
std::uint32_t field_people();
std::uint32_t field_people_all();
// The most people on screen while 60 frames a second are hard to hold (kMaxUnits: no trouble).
std::uint32_t held_people();
// The people cap Auto (unit_limit = 0) is using right now.
std::uint32_t current_auto_limit();

// The multiplier the game uses for character/horse culling (resolves "match view distance").
inline float soldier_factor(const Values &v) { return v.soldier_range > 0.0f ? v.soldier_range : v.view_distance; }


// Loads the file if it exists (missing keys keep their defaults). Remembers the path for save().
void load(const std::string &path);
bool save();
std::string file_path();   // empty: none was loaded
const Values &get();
void set(const Values &v);
// Scale chosen at start-up, for the renderer (later changes apply after a restart).
std::uint32_t startup_scale();
// Writes the game-facing words into EE RAM; called at boot and every vblank.
void apply();

}
