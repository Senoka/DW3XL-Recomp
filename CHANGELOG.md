# Changelog

The newest version is on top. To update, close the game and unpack the new zip over its folder: saves and settings stay.

## 1.23 (2027-01-02)

- **EARN CHARACTERS**, in the launcher's Options and in RecompLauncher (off at first): you begin with the nine officers of Dynasty Warriors 3 (Zhao Yun, Guan Yu, Zhang Fei, Xiahou Dun, Dian Wei, Zhang He, Zhou Yu, Sun Shang Xiang, Huang Gai) and earn the others by its own rules, in Musou Mode under ORIGINAL. It needs the Dynasty Warriors 3 disc.
  - It works with the save you have: Musou stories you finished before count. Switched off, everybody is there again, and nothing is lost.
  - The stories of Xtreme Legends open when one of their seven officers is earned.
- **Fixed:** choosing an officer with everybody there could run out of room for pictures.

## 1.22 (2027-01-02), experimental

- **The graphics card draws the game itself.** Until now it imitated the PlayStation 2's graphics chip. The picture stays the same, for far less work: about a third of it or less.
- **Faster big battles**: people and land take a shorter way to the graphics card, and some of the game's own work is shared among more processor cores.
- **A warning when Windows has no graphics driver.** The game would be very slow then and may crash.
- **RENDERER:** when the chosen one does not work with the graphics card, the game takes the other one.
- If something looks wrong, Soldier Drawing set to "By the Processor" (Troubleshooting; soldier_drawing=1 in settings.ini) brings back the older way to draw.

## 1.21 (2027-01-01)

- **Less work for the graphics card**: at the highest resolution about a fifth less for a battle with 900 people, and over two thirds less for the main menu.
- **Less memory (RAM)**: 400 to 500 MB less. At default settings a battle needs about 420 MB instead of 960.
- **Fixed:** in 1.20 running soldiers were smeared with ANTI-ALIASING on High, UPSCALING or DLSS while shadows, lighting, skin, metal and weather were all off.

## 1.20 (2027-01-01)

- **Less work for the graphics card**: about 40 % less in a battle with 900 people at the highest resolution, effects on. With FRAME RATE above 60 that means more pictures a second.
- **Less graphics memory**: 200 to 280 MB less at low and default settings (640 x 224 without effects: 207 MB instead of 488), for cards with little of it.
- **Fixed:** with ANTI-ALIASING on High, a few rows of the picture could have tiny marks on people.

## 1.19 (2026-12-31)

- **RESOLUTION** shows the real size of the picture the game draws, such as 1920 x 672, everywhere it can be set.

## 1.18 (2026-12-31)

- **Fixed:** with FRAME RATE above 60, everybody's clothes flickered in wrong colors. 1.16 had fixed only a rare case of it.
- **Fixed:** with FRAME RATE above 60, the letters on the screen before a Musou battle could be wrong, in black boxes.
- **EXIT GAME** in the main menu, right of MUSOU. It asks first. With Xtreme Legends alone, LOAD ORIGINAL stays in its place.

## 1.17 (2026-12-31)

- **GRAPHICS is sorted.** It opens with eight names: CAMERA, DETAIL, EFFECTS, SYSTEM, DISPLAY, SOUND, BATTLE and ARMIES. Cross opens one, Triangle goes back, L1 and R1 go on to the next. DEFAULT sets only the page you are on. F10 and RecompLauncher have the same names.
- **KO MORALE**, under BATTLE: every 50 KOs there is a 1 in 4 chance that morale rises. **Full army**: every officer's on your side, by a star, as in Dynasty Warriors 4. **Random officer**: one officer's, by a star. **Max**: every officer's, all the way. It starts as in the original.
- **Fixed:** a small dot beside the letter Y in the names of settings.

## 1.16 (2026-12-31)

- **FRAME RATE counts everywhere**: still menu pages, the pause menu and movies stayed at 60 with a higher setting. They follow it now. The game's own speed stays the same.
- **SHOW FPS**: the pictures drawn each second, in the corner of the screen. On the first GRAPHICS page, off at the start.
- The window's title shows the same number.
- **Fixed:** with FRAME RATE above 60, people's clothes could flicker in wrong colors after several battles in one sitting.

## 1.15 (2026-12-30)

- **All menus fill a 16:9 screen**: the title, stage and officer selection, the briefing, the pause menu, Options, the data base, the results. Nothing is stretched: what is at a page's edges goes on to both sides. Movies are still 4:3.
- **HORSE PICKUP**: riding over an item picks it up. On the second GRAPHICS page, off as in the original.
- **ATTACK CAMERA**: one press of L1 brings the camera all the way behind you. It took several.
- **Fixed:** with FRAME RATE above 60, big battles began with a second or two of slow motion, and letters broke up in panels that slide in.
- `play.log` has a line for every slow second, and for when the window is not the one in use.

## 1.14 (2026-12-30)

- **FRAME RATE**: 60, 120, 144, 240 or Unlimited pictures a second, on the first GRAPHICS page. The game's own speed stays the same: the pictures in between show the movement in between. It starts at 60. With VSYNC on, your screen's refresh rate is the limit. Movies stay as they are.
- **The main menu fills a 16:9 screen**, with nothing stretched. The title, movies and the other menu pages are still 4:3.
- **Fixed:** in 16:9 the results page was stretched for a moment after a battle.

## 1.13.3 (2026-12-30)

- **Fixed:** the screen could stay white at He Fei after Sun Quan's jump over the bridge, if you were guarding when the scene ended.

## 1.13.2 (2026-12-30)

- **Fixed:** above 1x the officer on the character selection screen had a black rim around him, made by SMOOTH FONT.

## 1.13.1 (2026-12-30)

- **The launcher looks like the game.** Its title screen, buttons, frames, officers and letters are the game's own, read from your disc when it opens. None of them are in the download. Until it knows your disc it is a plain window.
- The desktop shortcut has a button and an icon of its own.
- The game itself is the same as in 1.13.

## 1.13 (2026-12-30)

New settings in Options, GRAPHICS, which has three pages now (L1 and R1), and on the F10 page. Until you change them the game plays as the original.

Battle
- **STICK CAMERA:** the right stick's camera off, on or inverted. **ATTACK CAMERA:** guarding in the middle of an attack brings the camera behind you.
- **FIELD OF VIEW** goes up to 90.
- **SUMMON HORSE:** hold the button to get on as well. Up on the D-pad can call the horse instead of L3.
- **SHOW NAMES:** names and life bars are always there. **ALLY BARS:** soldiers on your side have life bars too. **LIFE BARS:** as in the original, one for each squad, or in a metal frame.
- **MUSOU PAUSE** off: the battle goes on when a Musou attack begins.
- **CHARGE REWARD:** filling the Musou gauge by hand, from half or less, gives attack, defense or speed for a while, and some life.
- **SOUNDS AT ONCE** and **SOUND DISTANCE:** sounds in the thickest crowds no longer cut each other off, and battles are heard from farther away.

Picture
- **GROUND DETAIL:** calmer ground and walls in the distance. 8x and 16x are for fast graphics cards.
- **SUNBEAMS** and **SHADOW DISTANCE** on the page of effects.
- **FULL SCREEN** (also exclusive), **VSYNC**, **RENDERER** (DirectX or Vulkan) and **FRAME SKIP**, for graphics cards that are too slow. The first start with DirectX takes longer.

Not tested yet: exclusive full screen on a real screen, two players, AMD and Intel graphics cards.

## 1.12 (2026-12-30)

- **New setting TURN LOCK.** In the original you can only turn as an attack begins, and with an enemy close by you attack towards them. Set to OFF, the left stick turns you all through an attack, on foot.
- **New setting SUMMON HORSE.** Set to ON, L3 (press the left stick, or 3 on the keyboard) brings your horse. It is the one you rode last. If you have not ridden yet, it is your officer's own kind if your riding is good enough, otherwise an ordinary horse.
- Both are in Options, GRAPHICS, and on the F10 page. Until you change them the game plays as the original.
- The F10 page scrolls.
- Not tested yet: two players, elephants, and a long battle played to the end.

## 1.11 (2026-12-29)

- Much faster with many people on screen and ANTI-ALIASING on High, FSR 2 or DLSS: 86 frames a second instead of 50 in one test (4K, about 960 people, no frame limit, Core i9-14900KF, GeForce RTX 5080).
- SOLDIERS on Auto or a high number can keep more people on screen at 60 frames a second.
- Less processor use: threads that wait for work sleep.

## 1.10 (2026-12-29)

- SQUAD SIZE has three choices: Normal (5, the original), Large (10) and Huge (25). Older settings of 20 become Large, bigger ones Huge.
- The presets "Big battles" and "Everything" use Huge.

## 1.9 (2026-12-28)

- The original game's modes only, with better graphics and speed.
- One download: the zip, also for RecompLauncher. There is no setup program any more.
- L2 and R2 (1 and 2 on the keyboard) are in the list of controls.

## 1.8.1 (2026-12-25)

- Fixed: "The game stopped with an error (3221225781)". A file the game needs, `libunwind.dll`, was missing from the download. This affected 1.8 and older versions.

## 1.8 (2026-12-25)

- Smooth lettering and menu pictures at higher resolutions (SMOOTH FONT turns it off), and a redrawn main menu.
- New effects: SKIN, METAL, WEATHER and WEATHER TYPE. LIGHTING is less shiny.
- Fixed: flicker on people in burning stages, flicker and lines on the ground in snow, and a yellow shine at night in the rain.

## 1.7 (2026-12-25)

- The original modes play as in 1.6.

## 1.6 (2026-12-24)

- Much faster big battles: about 850 people on screen at a steady 60 frames a second on our test PC.
- Crowds are no longer thinned by mistake, so battles are fuller at the same settings.
- Building the game from your discs takes longer, about 75 seconds instead of 42 on our PC.

## 1.5 (2026-12-24)

- Difficulty comes only from the original game's own code and the difficulty you pick. Earlier versions changed how enemies attack.
- Fixed: soldiers blocked far too often.
- The setting "Soldier Activity" is gone.

## 1.4 (2026-12-24)

- All shaders are built when the game starts and kept on disk, instead of during battles.
- The sound, controller and memory card code and all graphics programs on the disc are compiled ahead too.

## 1.3 (2026-12-24)

- New camera controls: CAMERA ANGLE, CAMERA SPEED, and the right stick turns and tips the camera.
- Squad size counts from the next battle, without a restart.
- Everything from the F10 page is in the game's own menu too: Options, GRAPHICS.

## 1.2 (2026-12-24)

- The original modes play as in 1.1.

## 1.1 (2026-12-24)

- ANTI-ALIASING (Simple, or High with FSR 2), UPSCALING, and NVIDIA DLSS 4.5 on GeForce RTX cards.
- The menus show Xbox buttons with an Xbox controller.

## 1.0.1 (2026-12-24)

- Fixed: in 16:9 the pause menu jumped to 4:3.

## 1.0 (2026-12-24)

- First release.
