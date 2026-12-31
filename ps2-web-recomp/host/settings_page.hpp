#pragma once


// The F10 graphics settings page: drawn over the game with the game's own font (USA_FONT.TM2
// from the disc) in the style of its dialog boxes. Changes apply live (unit limit, view
// distance) or on the next start (resolution) and are saved to settings.ini when it closes.
namespace settings_page {

bool open();
// SHOW FPS: once a second, how many pictures were shown. Nothing is drawn with the setting off.
void show_rate(double pictures);
// EXIT GAME in the main menu (dw3_menu_art.cpp): the question, 0 with NO chosen, 1 with YES; -1: it goes away.
void ask_exit(int chosen);
// Handles a key press; returns true when the page consumed it (F10 always toggles).
bool key(int scancode);  // an SDL_Scancode
// Same, by name (F10, UP, DOWN, LEFT, RIGHT, RETURN, ESCAPE), for scripted runs (PS2_PAGE_KEYS).
bool key_named(const char *name);

}
