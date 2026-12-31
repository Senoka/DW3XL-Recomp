// DW3 XL: the battle camera raised by a setting, and turned with the right stick (dw3xl/patch_elf.py CAMERA_*).
//
// 0x18D0A0 moves the camera after its player once a frame, as if on a rope: it stays 500 to 700 away and comes
// round behind the player slowly (0x18F6B0: with somebody else in view too). A cave around the calls has a BREAK before and after. Before: the
// camera is put back to where the game itself had it, and the stick turns it around the player; the game goes
// on from there, so walls, slopes and running "away from the camera" work as ever. After: the whole camera is
// swung up around the player, who keeps the same place on the screen. What is seen from there (who is drawn,
// who is heard) follows the raised camera, as everything reads the same numbers.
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
#include <initializer_list>

namespace ps2::camera {

namespace {

constexpr std::uint32_t kBefore = 0x0606BF20u, kAfter = 0x0606BF38u, kOther = 0x30u;   // (+0x30: 0x18F6B0's)
constexpr std::uint32_t kCameras = 0x00282CC0u, kStep = 0xF0u;
// In a camera: two rows of its directions (down, forward), pitch and yaw, its place, where it looks, whom it
// follows (as of the last frame), the frames left of a scene around the player, its flags (1: to go behind the
// player), which of the two it is.
constexpr std::uint32_t kDown = 0x00, kForward = 0x10, kPitch = 0x20, kYaw = 0x24, kEye = 0x30, kLook = 0x40, kPlayer = 0x70, kScene = 0xB0, kFlags = 0xE4, kNumber = 0xE8;
constexpr std::uint32_t kObstacle = 0x00192810u;   // (view, from, to, where, slope, 1): whether something is between two places
constexpr std::uint32_t kSentinel = 0x0A7FFFE0u;
constexpr float kDegree = 0.01745329f;
constexpr float kStage = 6.0f * kDegree, kMost = 50.0f * kDegree, kSteepest = 75.0f * kDegree, kUsual = 0.22f;   // (the game's own camera on level ground looks down by kUsual)

float ldf(std::uint32_t a) { return std::bit_cast<float>(ld32(a)); }
void stf(std::uint32_t a, float v) { st32(a, std::bit_cast<std::uint32_t>(v)); }

struct View {
    std::uint32_t kept[20] = {};   // the game's own first 0x50 bytes, while the raised ones are in their place
    float eye[3] = {};             // the raised place: still there next frame, unless a scene or a loaded state moved it
    bool raised = false;
    float stick = 0;               // how far the stick has it above the setting (or below)
    float now = 0, limit = kMost;  // the height in use, and what is over the player's head
    int clear = 0, quiet = 0;      // frames without an obstacle; frames the game does not turn the camera itself
    float turn = 0, tip = 0;       // the stick, eased
    std::uint32_t setting = 0;
    bool guarded = false;          // guard was down the frame before
    int behind = 0;                // frames left of going behind the player in an attack
    float at[2] = {};
};
View g_views[2];
Cpu g_guest;

std::uint32_t call(const Cpu &c, std::uint32_t fn, std::initializer_list<std::uint32_t> args) {
    Cpu &w = g_guest;
    w = c;
    w.budget = 0x40000000;
    std::uint32_t r = 4;
    for (const std::uint32_t a : args) set32(w.r[r++], a);
    set32(w.r[29], (c.r[29].w[0] - 0x100u) & ~15u);
    set32(w.r[31], kSentinel);
    w.pc = fn;
    while (w.pc != kSentinel) {
        if (w.pc & kUnwind) {
            halt("the camera left the translated code");
            break;
        }
        dispatch(w, 0, 0);
    }
    return w.r[2].w[0];
}

// -1 to 1: nothing near the middle, then gently.
float pushed(int pad, int axis) {
    const float v = std::clamp((static_cast<float>(iop::sio2::axis(pad, axis)) - 128.0f) / 127.0f, -1.0f, 1.0f), a = std::max(0.0f, (std::fabs(v) - 0.2f) / 0.8f);
    return std::copysign(a * (0.4f + 0.6f * a), v);
}

void before(std::uint32_t cam, View &s, int pad) {
    if (s.raised && ldf(cam + kEye) == s.eye[0] && ldf(cam + kEye + 4) == s.eye[1] && ldf(cam + kEye + 8) == s.eye[2])
        for (std::uint32_t i = 0; i < 20; ++i) st32(cam + 4 * i, s.kept[i]);
    s.raised = false;
    const settings::Values &v = settings::get();
    const float px = ldf(cam + kPlayer), pz = ldf(cam + kPlayer + 8);
    // Another battle, or another setting: the stick starts over.
    if (v.camera_angle != s.setting || std::fabs(px - s.at[0]) + std::fabs(pz - s.at[1]) > 3000.0f) s.stick = 0, s.setting = v.camera_angle;
    s.at[0] = px, s.at[1] = pz;
    const float speed = static_cast<float>(v.camera_speed) * 0.6f * kDegree;
    const int stick = v.options[settings::kOptStick];   // off, on, up and down the other way round
    s.turn += ((stick ? pushed(pad, 0) : 0.0f) - s.turn) * 0.35f;
    s.tip += ((stick == 2 ? -pushed(pad, 1) : stick ? pushed(pad, 1) : 0.0f) - s.tip) * 0.35f;
    if (std::fabs(s.turn) < 0.002f) s.turn = 0;
    if (std::fabs(s.tip) < 0.002f) s.tip = 0;
    if (ld32(cam + kScene)) return;
    const float base = static_cast<float>(v.camera_angle) * kStage;
    s.stick = std::clamp(s.stick + s.tip * speed * 0.6f, -base, kMost - base);
    if (s.turn != 0 || s.tip != 0) s.quiet = 90;
    if (ld32(cam + kFlags) & 1u) s.quiet = 0;
    // Guarding in the middle of an attack brings it behind the player, as it does in the original at any other time: one
    // press is enough for all the way, at the pace the game itself has when the player stands (180 degrees to 55 in 6 frames).
    float behind = 0;
    if (const std::uint32_t me = ld32(0x004B03A0u + 0x70u * static_cast<std::uint32_t>(pad) + 0x24u); me >= 0x00100000u && me < 0x08000000u) {
        const bool guards = (ld32(me + 0x194u) & 0x4000u) != 0;
        if (guards && ld16(me + 0x3Cu) >= 0x96u && v.options[settings::kOptAttackCamera]) s.behind = s.guarded ? std::max(s.behind, 2) : 40;
        s.guarded = guards;
        if (s.turn != 0) s.behind = 0;
        if (s.behind > 0) {
            --s.behind;
            behind = std::remainder(ldf(me + 0x44u) - ldf(cam + kYaw), 6.2831853f) * 0.18f;
            if (std::fabs(behind) < 0.0005f) behind = 0;
        }
    }
    if (s.turn != 0 || behind != 0) {
        const float a = s.turn * speed + behind, sine = std::sin(a), cosine = std::cos(a);
        const auto spin = [&](std::uint32_t at, float x0, float z0) {
            const float x = ldf(at) - x0, z = ldf(at + 8) - z0;
            stf(at, x0 + x * cosine + z * sine);
            stf(at + 8, z0 + z * cosine - x * sine);
        };
        spin(cam + kEye, px, pz);
        spin(cam + kLook, px, pz);
        spin(cam + kDown, 0, 0);
        spin(cam + kForward, 0, 0);
        float yaw = ldf(cam + kYaw) + a;
        if (yaw > 3.14159265f) yaw -= 6.2831853f;
        if (yaw < -3.14159265f) yaw += 6.2831853f;
        stf(cam + kYaw, yaw);
    }
}

// The game turns the camera behind a player who has moved: as far as it can tell the player stands still while
// the stick has the word.
void hold(std::uint32_t cam, View &s, std::uint32_t player) {
    if (s.quiet <= 0 || ld32(cam + kScene)) return;
    --s.quiet;
    st32(cam + kPlayer, ld32(player));
    st32(cam + kPlayer + 8, ld32(player + 8));
}

void after(const Cpu &c, std::uint32_t cam, View &s) {
    const settings::Values &v = settings::get();
    const float want = std::clamp(static_cast<float>(v.camera_angle) * kStage + s.stick, 0.0f, kMost);
    s.now += (std::min(want, s.limit) - s.now) * 0.2f;
    if (std::fabs(want - s.now) < 0.0005f) s.now = want;
    if (ld32(cam + kScene) || s.now < 0.0005f) return;
    const float p[3] = {ldf(cam + kPlayer), ldf(cam + kPlayer + 4), ldf(cam + kPlayer + 8)};
    float fx = ldf(cam + kForward), fz = ldf(cam + kForward + 8);
    const float flat = std::hypot(fx, fz), away = std::hypot(ldf(cam + kEye) - p[0], ldf(cam + kEye + 8) - p[2]);
    if (!(flat > 0.1f) || !(away > 60.0f) || !(away < 2000.0f)) return;
    fx /= flat, fz /= flat;
    const auto swing = [&](std::uint32_t at, const float *mid, float angle, float (&to)[3]) {
        const float x = ldf(at) - (mid ? mid[0] : 0), y = ldf(at + 4) - (mid ? mid[1] : 0), z = ldf(at + 8) - (mid ? mid[2] : 0);
        const float back = -(x * fx + z * fz), up = -y, sine = std::sin(angle), cosine = std::cos(angle), change = back - (back * cosine - up * sine);
        to[0] = (mid ? mid[0] : 0) + x + change * fx;
        to[1] = (mid ? mid[1] : 0) - (up * cosine + back * sine);
        to[2] = (mid ? mid[2] : 0) + z + change * fz;
    };
    // With its back to a wall the game raises the camera itself: only what is missing is added, and less and less as
    // the camera comes close.
    const float steep = -ldf(cam + kPitch), angle = std::clamp(std::min(kUsual + s.now, kSteepest) - steep, 0.0f, s.now) * std::clamp((away - 60.0f) / 240.0f, 0.0f, 1.0f);
    if (angle < 0.0005f) return;
    float eye[3];
    swing(cam + kEye, p, angle, eye);
    // Something over the player's head (a gate, a roof): down until it is not in between.
    const std::uint32_t work = c.r[29].w[0] - 0x60u, from = work, to = work + 0x10, where = work + 0x20, slope = work + 0x30;
    for (std::uint32_t i = 0; i < 3; ++i) stf(from + 4 * i, p[i]), stf(to + 4 * i, eye[i]);
    stf(from + 4, p[1] - 60.0f);
    stf(from + 12, 1.0f), stf(to + 12, 1.0f);
    if (call(c, kObstacle, {ld32(cam + kNumber), from, to, where, slope, 1u})) s.limit = std::max(0.0f, std::min(s.limit, s.now) - 1.5f * kDegree), s.clear = 0;
    else if (++s.clear > 30) s.limit = std::min(kMost, s.limit + 0.5f * kDegree);

    for (std::uint32_t i = 0; i < 20; ++i) s.kept[i] = ld32(cam + 4 * i);
    const auto put = [&](std::uint32_t at, const float *mid) {
        float t[3];
        swing(at, mid, angle, t);
        for (std::uint32_t i = 0; i < 3; ++i) stf(at + 4 * i, t[i]);
    };
    put(cam + kEye, p);
    put(cam + kLook, p);
    put(cam + kDown, nullptr);
    put(cam + kForward, nullptr);
    stf(cam + kPitch, ldf(cam + kPitch) - angle);
    for (std::uint32_t i = 0; i < 3; ++i) s.eye[i] = ldf(cam + kEye + 4 * i);
    s.raised = true;
}

}

bool on_break(Cpu &c, std::uint32_t pc) {
    if (pc != kBefore && pc != kAfter && pc != kBefore + kOther && pc != kAfter + kOther) return false;
    const std::uint32_t cam = c.r[4].w[0], n = (cam - kCameras) / kStep;
    if (&c != &g_cpu || cam < kCameras || n > 1) return true;
    if (pc == kBefore || pc == kBefore + kOther) {
        before(cam, g_views[n], static_cast<int>(n));
        hold(cam, g_views[n], c.r[5].w[0]);
        return true;
    }
    after(c, cam, g_views[n]);
    static const int tell = [] { const char *e = std::getenv("PS2_CAMERA_LOG"); return e ? std::atoi(e) : 0; }();  // (test aid: every so many frames)
    if (tell > 0 && n == 0 && frame_count() % static_cast<unsigned>(tell) == 0)
        std::fprintf(stderr, "[camera] f%llu eye %.0f %.0f %.0f player %.0f %.0f %.0f pitch %.3f yaw %.3f up %.1f limit %.1f\n", static_cast<unsigned long long>(frame_count()), ldf(cam + kEye), ldf(cam + kEye + 4),
                     ldf(cam + kEye + 8), ldf(cam + kPlayer), ldf(cam + kPlayer + 4), ldf(cam + kPlayer + 8), ldf(cam + kPitch), ldf(cam + kYaw), g_views[0].now / kDegree, g_views[0].limit / kDegree);
    return true;
}

}
