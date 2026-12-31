Dynasty Warriors 3: Xtreme Legends - PC recomp, ready to play
=============================================================

A native Windows version of the PS2 game, made on your PC from your own disc. It adds
higher resolutions, 16:9, a wider field of view, longer view distances and bigger battles.

Nothing of the game is in this download: no program, no models, sound, video or text. The
setup translates the game's program from your disc image and compiles it here, with the
small compiler that comes along. The rest is read from the image while you play.


HOW TO START
------------
1. Unpack the whole download into a folder of its own, for example C:\Games\DW3XL.
   (Do not start it from inside the zip.)
2. Double-click "Dynasty Warriors 3 Xtreme Legends".
   If Windows shows "Windows protected your PC", choose More info > Run anyway.
3. The window looks for your disc images by itself. If it does not find them, drop them
   on it, or press Choose.
4. It builds the game, once. That takes about a minute on a fast PC and a few minutes
   on an older one; a bar shows how far it is.
5. Press Play.

Nothing is installed on your PC and nothing is downloaded: it all stays in this folder.
"Desktop shortcut" in the window makes a shortcut. Play.cmd starts the game without the
window.

With RecompLauncher (https://recomplauncher.com): it asks for your discs, starts the game
and has the settings on the game's page. Saves and settings are then in the game's
recompdata folder, where it can back them up.


THE DISC IMAGES
---------------
Images made from your own discs, USA releases, as .iso or .chd files:

  Dynasty Warriors 3: Xtreme Legends (SLUS-20617, version 1.01)   the game itself
  Dynasty Warriors 3 (SLUS-20277)                                  for ORIGINAL

One merged image that holds both works too. Without Dynasty Warriors 3 the game still
runs, but ORIGINAL (its stages and officers in Musou and Free mode) cannot load.

The window checks each image and says what is wrong with one it cannot use. The images
are not copied: the game reads them where they are, so leave them in place. If you move
one, the window asks for it again.


WHAT YOUR PC NEEDS
------------------
Windows 10 or 11, 64-bit, and a graphics card with current drivers (DirectX 12 or
Vulkan). A processor with 6 or more cores is recommended. 1.5 GB of free space for the
setup. No other software is needed.


KEYS
----
Keyboard:  Enter = Start        Backspace = Select
           Z = Cross   X = Circle   A = Square   S = Triangle
           Q / W = L1 / R1      1 / 2 = L2 / R2
           Arrow keys = D-pad and left stick
           F10 = settings page   F11 = fullscreen   F9 = disc tray
Any gamepad that Windows recognises works too, in the window as well.

ORIGINAL is loaded by itself when the game starts, so the main menu's ORIGINAL item is
not needed. If you choose it anyway, it asks you to change discs: press F9 (the disc
tray) at each prompt; both discs are already in, so that is all it takes.

Saves go to a PS2 memory card file: saves\dw3xl.ps2 (the layout PCSX2 uses). Back that
file up to keep your progress.


SETTINGS (Options in the window, F10 in the game, or settings.ini in this folder)
---------------------------------------------------------------------------------
Preset in the window sets everything at once: Original, Balanced (to start), Big battles
and Everything. The main ones are also in the game: OPTIONS, then GRAPHICS at the bottom.

  scale          resolution: 1 = 640 x 224, 2 = 1280 x 448, 3 = 1920 x 672, 4 = 2560 x 896,
                 5 = 3200 x 1120, 6 = 3840 x 1344 (2 to start)
  unit_limit     people drawn at once (0 = Auto: as many as hold 60 fps; 22 = original)
  view_distance  scenery distance (1 = original)
  squad_size     soldiers in each squad: 1 = normal (5), 2 = large (10), 3 = huge (25)
                 (bigger squads need a faster PC; counts from the next battle)
  battle_size    people on the field at once, both armies (128 = original)
  ee_rate        emulated CPU speed in percent; raise it when big crowds run slow
  soldier_fighters
                 how many soldiers may fight one enemy soldier at once (5 = original,
                 10 to start, 0 = no limit); above 5 soldiers also spread out over
                 the enemies near them, fight whoever is beside them and don't
                 pace about
  fx_edges       anti-aliasing: 1 simple, 2 high (FSR 2). fx_upscaling draws battles smaller and
                 makes the whole picture of several, for slower graphics cards: 1 to 3
  fx_dlss        1: NVIDIA DLSS 4.5 does both instead. GeForce RTX, after a restart
  button_icons   the buttons in the menus: 0 as your controller is, 1 PlayStation, 2 Xbox
  fx_...         effects on the battle's picture: shadows, lighting, glow, haze, colors and so
                 on. In the game: Options, GRAPHICS, EFFECTS. All off to start; the
                 PRESET row sets them together. High and Ultra need a fast graphics card
  battle_sounds  how much of a big battle is heard at once: 1 = calm (to start), 2 = livelier,
                 0 = every swing, hit and shout. What you do is always heard
  camera_angle   raises the battle camera, 0 (original) to 5. The right stick turns it, and
                 tips it up and down; camera_speed (1 to 10) is how fast
  turn_lock      0: the left stick turns you during attacks (1 = original)
  horse_call     1: L3 brings your horse, 2: up on the D-pad does (0 = original). Hold to get on
  stick_camera   the right stick: 0 off, 1 on, 2 with up and down the other way round
  horse_pickup   1: riding over an item picks it up
  attack_camera  1: guarding brings the camera behind you in the middle of an attack
  names_and_life, ally_bars, bar_style
                 names and life bars always shown; bars for your own soldiers; 1 one bar
                 for a squad, 2 bars in a metal frame
  musou_pause    0: the battle goes on when a Musou attack begins (1 = original)
  charge_reward  1: filling the Musou gauge by hand, from half or less, gives a bonus and life
  sounds_at_once, sound_distance
                 more sounds together, and from farther away
  ground_detail  1 to 4: clearer ground in the distance
  frame_rate     1 to 4: 120, 144, 240 or as many pictures a second as can be had
  show_fps       1: the pictures drawn each second, in the corner of the screen
  full_screen    0 window, 1 full screen, 2 exclusive. vsync, renderer, frame_skip:
                 explained in settings.ini
  widescreen, fov, fsr, soldier_models, cpu_threads: explained in settings.ini

Resolution and widescreen apply after restarting; squad and battle sizes need
a new battle.

With 25 per squad, fewer squads fit on the field at once (battle_size 1000 holds about
forty), so the rest of each army waits on the map until others fall.

If the title bar shows under 60 fps in big fights, lower unit_limit or scale, or set
unit_limit to 0 (Auto).


SHADERS
-------
All of the graphics card's programs are made ready when the game starts. The first start, or
the first after a new graphics driver, can take a few seconds longer; the title bar shows how
far it is. After that they come from your driver's cache and from shader_cache.bin, beside
settings.ini. That file can be deleted at any time: it is made again.


UPDATING FROM AN OLDER VERSION
------------------------------
Close the game and unpack the new download over the old folder. Saves, settings and the
places of your discs stay. A desktop shortcut to Play.cmd keeps working.


IF SOMETHING GOES WRONG
-----------------------
- ORIGINAL missing from Musou or Free mode: Dynasty Warriors 3 was not added. Do that
  under Discs in the window.
- The building stops: press Try again; what is done already is kept. The reason is in
  game\logs\build.log. A virus scanner can be in the way of the compiler.
- The game does not start, or stops: the window shows the reason and the end of the log;
  the whole log is game\logs\play.log. Updating the graphics driver fixes most start-up
  failures.
- "Windows did not let the game start": a virus scanner or Windows 11's Smart App Control
  blocks programs without a paid signature.
- A short slowdown the first time something new happens in a battle is normal.
- Start over: delete game\data. Your saves and settings stay.

To remove it all, delete this folder and the desktop shortcut.


WHAT IS IN THIS FOLDER
----------------------
  Dynasty Warriors 3 Xtreme Legends.exe   what you start
  Play.cmd              starts the game without the window
  recomplauncher.json   tells RecompLauncher how to set the game up
  game\                 what the setup makes the game with (game\make), libraries (SDL2,
                        wgpu-native) and the patch lists
  LICENSES\             licences of everything included
Created when you play:
  settings.ini          your settings
  saves\                your memory card
  game\data\            the game, made from your disc image (do not share it)
  game\logs\            logs of the last few starts


CREDITS AND LEGAL
-----------------
- Recompiler and runtime: ps2-web-recomp by snuri00 (MIT licence),
  https://github.com/snuri00/ps2-web-recomp, with changes for Windows and for this game.
  Its MPEG tables are adapted from Play! (BSD 2-clause). The .chd decoders are from
  ps2-native-recomp by exoteric33 (MIT licence).
- Game patches: the Dynasty Warriors 3 XL patch collection by Michael of the Musou
  Warriors Discord and the authors credited in it, with further options added.
- SDL2 (zlib licence), wgpu-native (MIT or Apache 2.0). FSR 1 is AMD FidelityFX Super
  Resolution 1.0.
- The setup window takes its pictures and letters from your own disc. None of them are in the download.

Dynasty Warriors is a trademark of KOEI TECMO GAMES; PlayStation is a trademark of Sony
Interactive Entertainment. This project is not affiliated with or endorsed by either.
What the setup makes in game\data is a translation of the game's own code: it is for you
only. Do not pass it on. It all comes with no warranty.

This software uses NVIDIA DLSS. (c) NVIDIA Corporation. NVIDIA, NVIDIA GeForce RTX, NVIDIA RTX and
DLSS are trademarks of NVIDIA Corporation. Its licence is in LICENSES.
