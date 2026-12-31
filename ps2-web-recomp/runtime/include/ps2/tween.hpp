#pragma once
#include <cstdint>

// FRAME RATE: more pictures than the 60 a second in which the game moves (gs/gpu/tween.inl). The game itself is left alone:
// each of its pictures is drawn several times, everything in it on its way from where it was in the picture before.
namespace ps2::tween {

// The window's thread, now and then: the screen. `waits`: pictures wait for its refresh. `follows`: the game's frame in ns when
// the game goes by the screen, else 0. `timing`: a recent refresh and the time between two, in ns of the steady clock.
struct Screen {
    double hz = 0;
    bool waits = false;
    std::uint64_t follows = 0;
    bool (*timing)(std::uint64_t &refresh, std::uint64_t &period) = nullptr;
};
void screen(const Screen &s);

// The emulation thread: when the frame it is about to make began (steady clock, ns); 0: nobody keeps time.
void frame_started(std::uint64_t ns);
std::uint64_t frame_started();

bool marks();          // the camera has to go with every battle's picture (dw3_effects.cpp)
double shown();        // pictures shown since the start

}
