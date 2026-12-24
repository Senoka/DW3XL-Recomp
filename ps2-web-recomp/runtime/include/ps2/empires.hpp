#pragma once

#include <cstdint>

// Empires Mode (runtime/src/dw3_empires.cpp, dw3_empires_menu.cpp).
namespace ps2::empires {

// Once every vertical blank.
void step();
unsigned battle_squad();  // men in a squad, in tens, for a campaign's battle; 0: not one
// EMPIRES' words and figure into the main menu's pictures, which have just been read.
void write_menu_pictures(std::uint32_t archive);

}
