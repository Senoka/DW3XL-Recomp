// DW3 XL: the sounds of a battle with a thousand people (dw3xl/patch_elf.py SOUND_*).
//
// Every swing, hit and shout within 4,000 units of the camera asks 0x16B190 how loud it is, and the
// answer is generous: full volume up to 700 units, half at 4,000. That was made for the twenty people a
// PS2 shows. With a thousand on the field the game started up to 775 sounds in one second, on hardware
// with 48 voices: a wall of noise in which the player's own blows were lost, or cut off by the next one.
//
// And one sound was not even placed: what a movement sounds like (0x144150: a step, a thud, a weapon in
// the air) came at one volume from everybody on the map, 34 a second and often on top of each other,
// which is what made it rattle like a machine gun. It asks 0x16B190 like the others now
// (patch_elf.py BODY_SOUND).
//
// A BREAK at the end of that routine lets this file have a say, sound by sound:
//  - What the player does, and what is done to the player, is heard as always; of his blows into a
//    crowd no more than two at once and ten a second.
//  - The others get so many sounds a second of each kind (swings, hits, shouts, movements), as many as
//    a busy battle of the original's size has, those nearest to the player first: how near is worked
//    out from who asked in the last half second. They come at uneven times, and the same sound not
//    twice within a quarter of a second. Of what lies beyond, a few get through, quietly, so that a
//    battle is still going on over there.
//  - The further over the budget the asking is, the more the others step back with the distance too.
// A fight of the original's size stays about as it was. Nothing of this reaches the game: a sound that
// is left out is one that was too far away.
//
// battle_sounds in settings.ini: 0 = every sound the game asks for, 1 = calm, 2 = livelier.
// PS2_DW3_SOUND=<0-2> for tests (9: none of them), PS2_DW3_SOUND_LOG=<file>: a line for each sound asked for.
#include "ps2/generated.hpp"
#include "ps2/memory.hpp"
#include "ps2/settings.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace ps2::sound {

namespace {

constexpr std::uint32_t kBreak = 0x0606BC44u;                       // patch_elf.py SOUND_CAVE + 4
constexpr std::uint32_t kPool = 0x002D0640u, kRecord = 0x290u;      // the people; +0x50 and +0x150 are where they stand
constexpr std::uint32_t kPlayers = 0x004B03A0u, kPlayerStep = 0x70u;  // +0x24: a player's character
constexpr std::uint32_t kHitCall = 0x00103E1Cu;                     // where 0x103C90 asks for the sound of a hit (s4 = who struck)
constexpr std::uint32_t kBodyCall = 0x001445F8u;                    // where 0x144150 asks for the sound of a movement
constexpr std::uint32_t kBodyVolume = 0x50u, kBodySide = 0x40u;     // what it had of its own

enum Kind { kSwing, kHit, kShout, kBody, kKinds };
constexpr int kBins = 17;                 // of 250 units
constexpr float kBin = 250.0f, kFade = 0.97f, kWindow = 1.0f / (1.0f - kFade) / 60.0f;  // the memory of who asked: 0.55 s
constexpr std::array<float, kKinds> kPerSecond{2.5f, 3.0f, 1.5f, 1.2f};  // (the original's: 2-2.7, 1.6-3.7, 0.9-2.4, 2)
constexpr float kBeyond = 0.25f;          // of that again for what is further off
constexpr float kOwnAtOnce = 2.0f, kOwnPerFrame = 1.0f / 6.0f;  // of the player's hits: a charge may strike thirty at a time
constexpr std::uint64_t kSameAgain = 15;  // frames before the others may make the same sound once more

struct Crowd {
    std::array<float, kBins> asked{};     // by distance, faded
    std::uint64_t next_near = 0, next_far = 0;  // the frame from which one more may be heard
    float reach = 0;                      // nearer than this are the ones the budget covers
    float over = 0;                       // 0 within the budget .. 1 at three times it
};
Crowd g_crowd[kKinds];
std::uint64_t g_frame = 0;
float g_own_left = kOwnAtOnce;
std::array<std::uint64_t, 4096> g_heard{};  // by group and sound: when
std::uint32_t g_dice = 0x2545F491u;       // not the game's: its own must not notice

float dice() {
    g_dice ^= g_dice << 13, g_dice ^= g_dice >> 17, g_dice ^= g_dice << 5;
    return static_cast<float>(g_dice >> 8) / 16777216.0f;
}

std::uint32_t level() {
    static const char *e = std::getenv("PS2_DW3_SOUND");
    return e ? static_cast<std::uint32_t>(std::atoi(e)) : settings::get().battle_sounds;
}

void new_frame(float share) {
    const std::uint64_t now = frame_count(), passed = std::min<std::uint64_t>(now - g_frame, 120);
    if (!passed) return;
    g_own_left = std::min(kOwnAtOnce, g_own_left + kOwnPerFrame * static_cast<float>(passed));
    g_frame = now;
    for (int k = 0; k < kKinds; ++k) {
        Crowd &c = g_crowd[k];
        const float rate = kPerSecond[k] * share, budget = rate * kWindow;
        for (std::uint64_t i = 0; i < passed; ++i)
            for (float &n : c.asked) n *= kFade;
        float sum = 0;
        c.reach = kBin * kBins;
        for (int i = 0; i < kBins; ++i) {
            if (sum + c.asked[i] > budget) {
                c.reach = kBin * (static_cast<float>(i) + (budget - sum) / c.asked[i]);
                break;
            }
            sum += c.asked[i];
        }
        float all = 0;
        for (const float n : c.asked) all += n;
        c.over = std::clamp((all / budget - 1.0f) / 2.0f, 0.0f, 1.0f);
    }
}

struct Asked {
    std::uint32_t group, id, place, man = 0, by = 0;  // man: who it is heard from, or who is hit; by: who struck
    float far = 0;                                    // from the player
    bool own = false, body = false;
};

// The answer's volume (0: not heard).
std::uint32_t judge(const Asked &a, std::uint32_t volume, float share) {
    if (level() == 9) return 0;  // (test: the music alone)
    new_frame(share);
    const Kind kind = a.body ? kBody : a.by ? kHit : a.group == 5 ? kShout : kSwing;
    if (a.own) {
        if (kind != kHit) return volume;
        if (g_own_left < 1.0f) return 0;
        g_own_left -= 1.0f;
        return volume;
    }
    if (!a.man || (a.group != 2 && a.group != 4 && a.group != 5)) return volume;  // blasts, horns and the like
    Crowd &c = g_crowd[kind];
    c.asked[std::clamp(static_cast<int>(a.far / kBin), 0, kBins - 1)] += 1.0f;
    const bool officer = ld8(a.man + 0x232u) < 6 || (a.by && ld8(a.by + 0x232u) < 6);
    const float far = officer ? a.far * 0.6f : a.far;
    float loud = 1.0f - c.over * std::clamp((far - 350.0f) / 1800.0f, 0.0f, 1.0f) * 0.6f;
    std::uint64_t &heard = g_heard[(a.group * 256u + a.id) & 4095u];
    const std::uint64_t now = frame_count();
    if (heard && now - heard < kSameAgain) return 0;
    const float rest = 60.0f / (kPerSecond[kind] * share);
    const auto after = [&](float frames) { return now + 1 + static_cast<std::uint64_t>(frames * (0.3f + 1.2f * dice())); };
    if (far <= c.reach && now >= c.next_near) c.next_near = after(rest);
    else if (far > c.reach && now >= c.next_far && dice() < 0.25f) c.next_far = after(rest / kBeyond), loud *= 0.7f;  // (not always the first to ask)
    else return 0;
    heard = now;
    return std::max<std::uint32_t>(1, static_cast<std::uint32_t>(static_cast<float>(volume) * loud));
}

}

std::uint32_t g_struck_by = 0;  // who hit the player last (dw3_testbot.cpp, PS2_DW3_HIT_LOG)

// At the end of 0x16B190: s0 = the sound, s1 = its group, s4 = where the volume is, s3 = the side; the
// caller's s0 and s4 are on the stack at +0x10 and +0x50.
bool on_break(Cpu &c, std::uint32_t pc) {
    if (pc != kBreak) return false;
    static std::FILE *log = [] { const char *e = std::getenv("PS2_DW3_SOUND_LOG"); return e ? std::fopen(e, "w") : nullptr; }();
    const std::uint32_t how = level();
    static const bool hits = std::getenv("PS2_DW3_HIT_LOG") != nullptr;
    const std::uint32_t sp = c.r[29].w[0], pool = ld32(kPool), at = c.r[20].w[0];
    const std::uint32_t from = ld32(sp + 0x80u + 0x40u);  // where the routine above was called from
    const bool body = from == kBodyCall;
    if (body && !how) st8(at, kBodyVolume), st8(c.r[19].w[0], kBodySide);  // as the game has it
    if (&c != &g_cpu || (!how && !log && !hits)) return true;
    const auto person = [&](std::uint32_t p) { return p >= pool && p < pool + settings::kMaxPool * kRecord && (p - pool) % kRecord == 0; };
    Asked a{c.r[17].w[0], c.r[16].w[0], ld32(sp + 0x10u)};
    a.body = body;
    if (a.place < 0x00100000u || a.place >= 0x08000000u) return true;
    if (person(a.place - 0x150u)) a.man = a.place - 0x150u;
    else if (person(a.place - 0x50u)) a.man = a.place - 0x50u;
    if (from == kHitCall && person(ld32(sp + 0x50u))) a.by = ld32(sp + 0x50u);
    const float x = std::bit_cast<float>(ld32(a.place)), z = std::bit_cast<float>(ld32(a.place + 8));
    a.far = 1e9f;
    for (std::uint32_t p = 0; p < 2; ++p) {
        const std::uint32_t me = ld32(kPlayers + p * kPlayerStep + 0x24u);
        if (!person(me)) continue;
        a.own = a.own || me == a.man || me == a.by;
        a.far = std::min(a.far, std::hypot(x - std::bit_cast<float>(ld32(me + 0x150u)), z - std::bit_cast<float>(ld32(me + 0x158u))));
    }
    if (a.by && a.man == ld32(kPlayers + 0x24u)) g_struck_by = a.by;
    const std::uint32_t volume = body ? std::min<std::uint32_t>(ld8(at), kBodyVolume) : ld8(at), heard = how && a.far < 1e8f ? judge(a, volume, how >= 2 ? 2.0f : 1.0f) : volume;
    // frame, group, sound, volume asked, volume given, distance, kind of person, kind of who struck, the player's own
    if (log) std::fprintf(log, "%llu %u %u %u %u %.0f %d %d %d\n", static_cast<unsigned long long>(frame_count()), a.group, a.id, volume, heard, static_cast<double>(a.far),
                          a.man ? static_cast<int>(ld8(a.man + 0x232u)) : -1, a.by ? static_cast<int>(ld8(a.by + 0x232u)) : -1, a.own);
    if (heard) st8(at, static_cast<std::uint8_t>(heard));
    else set32(c.r[2], 0);
    return true;
}

}
