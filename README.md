# Dynasty Warriors 3: Xtreme Legends, native on Windows

<a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

![The setup window](docs/window.png)

The PlayStation 2 game's program, translated to C++ and compiled on your PC, from your own disc. No emulator. It adds sharper resolutions, 16:9, longer
view distances, shadows and lighting, anti-aliasing and upscaling (NVIDIA DLSS 4.5 on GeForce RTX cards, FSR 2 on any), squads of up to 50 and battles with up to 1,000 people.

It also has a mode the original never had: **Empires**. Choose a kingdom, hold council every season, recruit and drill, prepare tactics, and unite the
land in battles with your own officers. It is on the main menu, and optional.

> [!WARNING]
> **Empires is a huge work in progress.** Expect bugs, rough edges, missing features and balance that is off. Big parts of it will still change, and a later
> version may not be able to load today's campaigns. The rest of the game is finished.

**You need your own copy.** Nothing of the game is in the download, no code and no data. The setup makes it from your disc images:

- **Dynasty Warriors 3: Xtreme Legends**, USA, SLUS-20617, as an `.iso` or `.chd`
- **Dynasty Warriors 3**, USA, SLUS-20277, if you have it: its stages and officers (ORIGINAL), loaded without swapping discs

One merged image that holds both works too. Other regions do not work.

## How to play

1. Download [DW3XL-Recomp-Windows-x64-setup.exe](../../releases/latest/download/DW3XL-Recomp-Windows-x64-setup.exe) and open it. If Windows
   asks: *More info*, *Run anyway*.
2. Press **Install**. Everything the game needs is in that one file.
3. It looks for your discs by itself. If it does not find them, drop them on the window.
4. It builds the game, once: about a minute on a fast PC, a few minutes on an older one.
5. Press **Play**. From then on there is a shortcut on your desktop.

Rather no installing? The [zip](../../releases/latest/download/DW3XL-Recomp-Windows-x64.zip) is the same game: unpack it into a folder of its
own and start **Dynasty Warriors 3 Xtreme Legends**.

**With [RecompLauncher](https://recomplauncher.com):** use the zip, or let the launcher get it. It asks for your discs, starts the game, and has the
settings on the game's page.

No administrator rights, and nothing else is downloaded. To update, open the new download and press **Update**; saves and settings stay. To remove
it, delete its folder (**Saves** in the window opens the one inside it) and the shortcut.

**What your PC needs:** Windows 10 or 11, 64-bit, and a graphics card with current drivers (DirectX 12 or Vulkan). A processor with 6 or
more cores is recommended. Linux and the Steam Deck (through Proton) are untested.

Settings, keys and help with problems are in the download's `README.txt`.

## For the curious

The setup reads the game's program from the disc, applies the patches, translates it to C++ (`ps2-web-recomp/recomp`), compiles that with the
small compiler in the download and links it to the engine (`ps2-web-recomp/runtime`). `launcher/src/maker.cpp` does all of it.

To build the download itself you need Visual Studio Build Tools (for the setup window), Python, CMake, Ninja,
[llvm-mingw](https://github.com/mstorsjo/llvm-mingw/releases) (for the engine, and to go along), and in `tools/`:
[LLVM](https://github.com/llvm/llvm-project/releases) (`llvm`), [SDL2 2.32.10](https://github.com/libsdl-org/SDL/releases)
(`SDL2-2.32.10`, the VC package) and [wgpu-native](https://github.com/gfx-rs/wgpu-native/releases) (`wgpu`). `Install.cmd` takes the files the
scripts work with off your disc; `packaging/make_play_package.ps1 -Llvm <folder of llvm-mingw>` makes the download.

| Folder | What is in it |
| --- | --- |
| `ps2-web-recomp` | The recompiler and the runtime |
| `dw3xl` | The game patches and what applies them |
| `launcher` | The setup window, and the setup step RecompLauncher runs |
| `dlss` | What connects NVIDIA DLSS (its files are not in here) |
| `kit`, `packaging` | Building from a disc, and making the download |

## Credits and licence

Made by [Senoka](https://github.com/Senoka) with [Claude](https://claude.com/claude-code) (Anthropic) and Codex (OpenAI), which wrote much of the code. It builds on the work of
others: see [CREDITS.md](CREDITS.md). MIT, see [LICENSE](LICENSE).

A fan project, not connected with or endorsed by KOEI TECMO or Sony. Dynasty Warriors is a trademark of KOEI TECMO GAMES; PlayStation is a
trademark of Sony Interactive Entertainment. NVIDIA, NVIDIA GeForce RTX™ and DLSS are trademarks of NVIDIA Corporation.
