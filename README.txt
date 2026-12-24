Dynasty Warriors 3: Xtreme Legends - PC recomp kit
===================================================

This folder turns YOUR copy of the game into a native Windows program: the PS2 game's
machine code is translated to C++ and compiled for your PC, and a small runtime stands
in for the console. It adds higher resolutions, 16:9, a wider field of view, longer view
distances and much larger battles (hundreds of soldiers on screen).

No part of the game is in this folder. There is no disc image, no game program and no
game data here. Install.cmd reads all of that from the disc image you supply, and
everything it builds stays on your PC. Please keep it that way: the files it creates
(the build, generated and games folders) are made from the game and are not for sharing.


WHAT YOU NEED
-------------
1. Your own disc images, USA releases:

     Dynasty Warriors 3: Xtreme Legends (SLUS-20617, version 1.01)   the game is built from it
     Dynasty Warriors 3 (SLUS-20277)                                  for the ORIGINAL content

   Plain images of the two discs work, and so does one merged image that holds both.
   Install.cmd asks for whichever is missing and checks each image before it does
   anything else. Other regions or revisions cannot be used. Without the Dynasty
   Warriors 3 image everything but the ORIGINAL (Dynasty Warriors 3) content works.

2. Windows 10 or 11, 64-bit, and a graphics card with current drivers (DirectX 12 or
   Vulkan). A processor with 6 or more cores is recommended for the big battles.

3. About 2 GB of free space in this folder, plus the build tools below if you do not
   have them yet.

4. Build tools. Install.cmd looks for them and offers to install what is missing:
     - Visual Studio Build Tools with "Desktop development with C++" (free, from
       Microsoft; about 6 to 8 GB). It provides the Windows headers and libraries.
     - Python 3.8 or newer (free; about 30 MB).
   The compiler itself (clang), SDL2 and wgpu-native come with this folder.


INSTALL
-------
1. Unzip the whole package to a simple path, for example C:\Games\DW3XL-Recomp.
   Avoid paths with accented or non-English letters, and do not put it in OneDrive.
2. Double-click Install.cmd (or drag your .iso onto it).
   If Windows shows "Windows protected your PC", choose More info > Run anyway.
3. Choose your disc image when the file window opens; it asks for the other one next.
4. Answer the questions. If build tools are missing it asks before installing them.
5. Wait. Translating and compiling takes 5 to 30 minutes depending on your processor.
   It builds five versions of the game (see squad_size below).

When it says "Installed", start the game with Play.cmd or the desktop shortcut.

The disc images are not copied: the game reads them where they are, so leave them in place.
Do not move this folder after installing; the build is tied to its path. If you have
to move it, run Install.cmd again with -Clean added (Install.cmd -Clean).


PLAY
----
Keyboard:  Enter = Start        Backspace = Select
           Z = Cross   X = Circle   A = Square   S = Triangle
           Q / W = L1 / R1      1 / 2 = L2 / R2
           Arrow keys = D-pad and left stick     I J K L = left stick
           F10 = settings page   F11 = fullscreen   F9 = disc tray
Any gamepad that Windows recognises works too.

The ORIGINAL (Dynasty Warriors 3) content is loaded by itself when the game starts, so
the main menu's ORIGINAL item is not needed. If you choose it anyway, it asks you to
change discs: press F9 (the disc tray) at each prompt; both discs are already in.

Saves go to a PS2 memory card file: ps2-web-recomp\games\dw3xl\dw3xl.ps2. It uses the
layout PCSX2 uses. Back that file up to keep your progress.


SETTINGS (F10 in the game, or ps2-web-recomp\games\dw3xl\settings.ini)
---------------------------------------------------------------------
The main ones are also in the game itself: OPTIONS, then GRAPHICS at the bottom.
The kit starts with moderate settings that should run on most gaming PCs:

  scale          internal resolution, 1 to 6 times 640x448 (2 to start; 5 is 4K class)
  unit_limit     people drawn at once (0 = Auto: as many as hold 60 fps; 22 = original)
  view_distance  scenery distance (1 = original)
  squad_size     which build runs: 1 = original squads, 2 = up to 20 per squad,
                 3 = 20 per squad and twice the squads, 4 = up to 40 per squad,
                 5 = 50 per squad
  battle_size    people on the field at once, both armies (128 = original)
  ee_rate        emulated CPU speed in percent; raise it when big crowds run slow
  soldier_fighters
                 how many soldiers may fight one enemy soldier at once (5 = original,
                 10 to start, 0 = no limit); above 5 soldiers also spread out over
                 the enemies near them, fight whoever is beside them and don't
                 pace about
  widescreen, fov, fsr, soldier_models, cpu_threads: explained in settings.ini

Resolution, widescreen and squad_size apply after restarting; squad and battle sizes
need a new battle. kit\settings.high-end.ini is an example for a very fast PC (copy it
over settings.ini to try it).

If the title bar shows the game rate under 60 in big fights, lower unit_limit or scale,
or set unit_limit to 0 (Auto).


IF SOMETHING GOES WRONG
-----------------------
- Install stops: the reason is on screen and in install.log. Build output is in
  build\logs. Running Install.cmd again continues where it can.
- "not the version this build was made for": the image is a different release of the
  game than the one this kit targets.
- Slowdowns the first time something new happens in a battle: the game met a
  vector-unit program it had not seen. Run Rebuild.cmd once after playing; it compiles
  what was recorded.
- The game does not start: see ps2-web-recomp\games\dw3xl\play.err and the logs folder
  next to it.
- Start over: Install.cmd -Clean rebuilds everything from your disc image.

To remove it all, delete this folder (and the desktop shortcut). The build tools are
separate programs: remove them in Windows' Settings > Apps if you do not want them.


WHAT IS IN THIS FOLDER
----------------------
  Install.cmd, Play.cmd, Rebuild.cmd   what you run
  kit\             the installer, build scripts and the recipes that rebuild the
                   game's vector-unit programs from your disc (offsets only, no data)
  ps2-web-recomp\  the recompiler and runtime (source code)
  dw3xl\           the scripts and patch file that apply the game changes
  tools\           clang, SDL2 and wgpu-native
  LICENSES\        licences of everything included

Created by Install.cmd, from your disc (do not share these):
  ps2-web-recomp\games\      the game's program files, patched copies, saves, logs
  ps2-web-recomp\generated\  the game's code translated to C++
  build\                     the compiled game


CREDITS AND LEGAL
-----------------
- Recompiler and runtime: ps2-web-recomp by snuri00 (MIT licence),
  https://github.com/snuri00/ps2-web-recomp, with changes for Windows and for this game.
  Its MPEG tables are adapted from Play! (BSD 2-clause).
- Game patches: the Dynasty Warriors 3 XL patch collection by Michael of the Musou
  Warriors Discord and the authors credited inside it, with further options added
  (dw3xl\user_SLUS-20617_C22D5152.pnach lists who wrote what).
- clang/LLVM (Apache 2.0 with LLVM exceptions), SDL2 (zlib licence), wgpu-native
  (MIT or Apache 2.0). FSR 1 is AMD FidelityFX Super Resolution 1.0.

Dynasty Warriors is a trademark of KOEI TECMO GAMES; PlayStation is a trademark of Sony
Interactive Entertainment. This project is not affiliated with or endorsed by either.
Use it only with a game you own. The software comes with no warranty.
