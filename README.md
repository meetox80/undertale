<img src="https://cdn.cloudflare.steamstatic.com/steam/apps/1671210/library_hero.jpg" width="100%" alt="Deltarune">

<h1 align="center">Undertale and Deltarune on your consoles</h1>

<p align="center">An unofficial fan port with an engine written from scratch, for the PSP, PS Vita, 3DS, Wii, Wii U, PS3, PS2 and Xbox 360. Bring your own copy of Undertale, Deltarune or both and the builder turns it into a game for the console you pick. With both, you choose between them when it starts.</p>

<p align="center"><a href="https://undertale.ox80.cc"><b>Build it in your browser at undertale.ox80.cc</b></a></p>

<p align="center">Updates on Telegram: <a href="https://t.me/kotwisia">t.me/kotwisia</a> &nbsp;&nbsp;|&nbsp;&nbsp; Suggestions: <a href="https://github.com/meetox80/undertale/discussions/categories/suggestions">GitHub Discussions</a></p>

<p align="center">
  <a href="#get-started"><b>Get started</b></a> &nbsp;&nbsp;|&nbsp;&nbsp;
  <a href="#consoles"><b>Consoles</b></a> &nbsp;&nbsp;|&nbsp;&nbsp;
  <a href="#controls"><b>Controls</b></a> &nbsp;&nbsp;|&nbsp;&nbsp;
  <a href="#whats-different-from-pc"><b>What's different</b></a> &nbsp;&nbsp;|&nbsp;&nbsp;
  <a href="#building-from-source"><b>Building from source</b></a>
</p>

<br>

## Get started

**You need** the Windows version of [Undertale](https://store.steampowered.com/app/391540/Undertale/),
[Deltarune](https://store.steampowered.com/app/1671210/DELTARUNE/) or both from Steam and one of the consoles below
(or its emulator).

1. Open [undertale.ox80.cc](https://undertale.ox80.cc), or download the desktop builder from Releases.
2. Pick your console.
3. Give it your game folder (or a .zip of it): the one with `data.win` in it for Undertale, the one with
   `chapter1_windows` in it for Deltarune, or a folder holding both. On Steam, right-click the game, then Manage, then
   Browse local files.
4. Wait for the build, then follow the steps for your console below.

## Consoles

| Console | What you get | What you need | Install |
|---|---|---|---|
| PSP | A `PSP/GAME/UNDERTALE` folder, about 1 GB | PSP-2000 or later with custom firmware, or PPSSPP | Copy the `PSP` folder to the root of the memory stick |
| PS Vita | `Undertale & Deltarune.vpk` and a `data` folder, about 1.1 GB | PS Vita or PS TV with HENkaku or Ensō and VitaShell, or Vita3K | Copy `data` to `ux0:`, install the vpk with VitaShell |
| 3DS | `undertale.3dsx` and `undertale.cia` in a `3ds/undertale` folder, about 1 GB | Any 3DS or 2DS with custom firmware, the Homebrew Launcher and `sdmc:/3ds/dspfirm.cdc` for sound, or Azahar | Copy the `3ds` folder to the root of the SD card; installing the CIA with FBI is optional |
| Wii | An `apps/undertale` folder, about 1.1 GB | Wii, or Wii U in Wii mode, with the Homebrew Channel, or Dolphin | Copy the `apps` folder to a FAT32 SD card or USB drive |
| Wii U | `undertale.wuhb` and `undertale.pak` in a `wiiu/apps/undertale` folder, about 1.1 GB | Wii U with Aroma, or Cemu | Copy the `wiiu` folder to the SD card; the game shows up on the Wii U Menu |
| PS3 | `Undertale & Deltarune.pkg`, about 1.1 GB | PS3 with PS3HEN or custom firmware, or RPCS3 | Package Manager, Install Package Files, from a FAT32 USB drive |
| PS2 | `Undertale & Deltarune.iso`, about 1 GB | A PS2 that runs homebrew (FreeMcBoot, PS2BBL, a modchip or similar) with Open PS2 Loader, or PCSX2 | Put the iso in OPL's `DVD` folder |
| Xbox 360 | `xenon.elf` and an `undertale` folder, about 1.1 GB | Xbox 360 with RGH or JTAG and XeLL, or with the [Peer Pressure](https://github.com/grimdoomer/Xbox360PeerPressure) softmod and its XeLL extra | Copy both to the root of a FAT32 USB drive and boot XeLL (with Peer Pressure, power on with the eject button) |

Sizes are with both games. Undertale alone takes about 160 MB and Deltarune alone 870 to 990 MB. With only one game,
the vpk, pkg and iso carry its name. The CIA is a HOME Menu icon that starts `undertale.3dsx`: it needs Luma3DS and the
Homebrew Launcher loader CIA, and the 3dsx has to stay on the card.

Saves stay on the console when you update: in a `saves` folder next to the game on the PSP, Vita, 3DS, Wii, Wii U and
Xbox 360 (the 3DS `.3dsx` and CIA share theirs), in `/dev_hdd0/game/UTDR00001/USRDIR/saves` on the PS3, and in an
`UNDERTALE` folder on the memory card in slot 1 (or slot 2) on the PS2.

> [!NOTE]
> The PSP-1000's 32 MB of memory isn't enough. PPSSPP emulates a PSP-2000 unless you set the PSP model to PSP-1000 in
> its system settings.

<details>
<summary><b>More about the browser builder</b></summary>
<br>

Everything happens inside your browser and nothing is uploaded. The page needs a current Chrome, Edge, Firefox or
Safari and free disk space for a copy of the games plus the result, because the browser keeps both in its own storage.
Deltarune's movies are converted with the browser's H.264 decoder; without one they're left out and those scenes skip
ahead.

Once it has your copy, the page dresses itself up with the title logo, the dialogue box, the font, characters, sounds,
music and lines of dialogue from it. There are a few things to find on it.

</details>

<details>
<summary><b>More about the desktop builder</b></summary>
<br>

One executable holds every console. Run it without arguments, or double-click it: it looks for the games in your Steam
library, asks for the folder if it can't find them, asks which console to build for and where to save, and shows its
progress while it works. From a terminal:

```
undertale-builder path/to/Undertale path/to/DELTARUNE -o out --target vita
```

`--target` takes `psp` (the default), `vita`, `3ds`, `wii`, `wiiu`, `ps3`, `ps2` or `xbox360`. `--usb` writes the PS2
build as a folder to start with uLaunchELF instead of an iso, and `--update-engine` swaps in a newer engine without
converting the games again. `undertale-builder --help` lists every option. Deltarune's movies are converted with
[ffmpeg](https://ffmpeg.org) and ffprobe from your PATH; without them the movies are left out and those scenes skip
ahead. The builder warns when a copy looks cracked.

</details>

## Controls

The games use three buttons besides the D-pad: confirm, cancel and menu. On the PSP, Vita and PS3, Cross and Circle
trade places when the console is set to confirm with Circle. Undertale's on-screen prompts name the console's buttons;
Deltarune shows PlayStation icons on the PSP, Vita, PS3 and PS2, and Xbox icons everywhere else.

<details>
<summary><b>PSP</b></summary>
<br>

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset=".github/controls/psp-light.svg">
    <img src=".github/controls/psp-dark.svg" width="100%" alt="PSP controls. D-pad and analog stick: move and choose. Cross: confirm and interact. Circle: cancel and skip text. Triangle, Square and Start: open the menu. L, R and Select aren't used, and Home, volume, screen and sound are handled by the PSP itself.">
  </picture>
</p>

</details>

<details>
<summary><b>PS Vita</b></summary>
<br>

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset=".github/controls/vita-light.svg">
    <img src=".github/controls/vita-dark.svg" width="100%" alt="PS Vita controls. D-pad and left stick: move and choose. Cross: confirm and interact. Circle: cancel and skip text. Triangle, Square and Start: open the menu. L, R, Select, the right stick, touch screen and rear touchpad aren't used, and the PS button is handled by the Vita itself.">
  </picture>
</p>

</details>

<details>
<summary><b>3DS</b></summary>
<br>

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset=".github/controls/3ds-light.svg">
    <img src=".github/controls/3ds-dark.svg" width="100%" alt="3DS controls. D-pad and Circle Pad: move and choose. A: confirm and interact. B: cancel and skip text. X, Y and Start: open the menu. L, R, Select, the touch screen and the 3D slider aren't used, and Home and power are handled by the 3DS itself.">
  </picture>
</p>

</details>

<details>
<summary><b>Wii, Wii Remote held sideways</b></summary>
<br>

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset=".github/controls/wii-remote-light.svg">
    <img src=".github/controls/wii-remote-dark.svg" width="100%" alt="Wii Remote controls, held sideways. D-pad: move and choose. 2: confirm and interact. 1: cancel and skip text. A, B on the back and plus: open the menu. Minus isn't used. Home and power quit the game. A Nunchuk's stick moves you too.">
  </picture>
</p>

</details>

<details>
<summary><b>Wii, Classic Controller</b></summary>
<br>

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset=".github/controls/wii-classic-light.svg">
    <img src=".github/controls/wii-classic-dark.svg" width="100%" alt="Classic Controller controls. D-pad and left stick: move and choose. a: confirm and interact. b: cancel and skip text. x, y and plus: open the menu. L, ZL, R, ZR, minus and the right stick aren't used. Home quits the game.">
  </picture>
</p>

</details>

<details>
<summary><b>Wii, GameCube controller</b></summary>
<br>

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset=".github/controls/gamecube-light.svg">
    <img src=".github/controls/gamecube-dark.svg" width="100%" alt="GameCube controller controls. D-pad and control stick: move and choose. A: confirm and interact. B: cancel and skip text. X, Y and Start/Pause: open the menu. L, R, Z and the C-stick aren't used.">
  </picture>
</p>

</details>

<details>
<summary><b>Wii U GamePad</b></summary>
<br>

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset=".github/controls/wiiu-gamepad-light.svg">
    <img src=".github/controls/wiiu-gamepad-dark.svg" width="100%" alt="Wii U GamePad controls. D-pad and left stick: move and choose. A: confirm and interact. B: cancel and skip text. X, Y and plus: open the menu. L, ZL, R, ZR, minus, the right stick and the touch screen aren't used. Home opens the Wii U's HOME Menu. The Pro Controller and Classic Controller use the same buttons, and a Wii Remote works as it does on the Wii.">
  </picture>
</p>

</details>

<details>
<summary><b>PS3</b></summary>
<br>

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset=".github/controls/ps3-light.svg">
    <img src=".github/controls/ps3-dark.svg" width="100%" alt="PS3 controls. D-pad and left stick: move and choose. Cross: confirm and interact. Circle: cancel and skip text. Triangle, Square and Start: open the menu. L1, L2, R1, R2, Select and the right stick aren't used, and the PS button is handled by the PS3 itself.">
  </picture>
</p>

</details>

<details>
<summary><b>PS2</b></summary>
<br>

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset=".github/controls/ps2-light.svg">
    <img src=".github/controls/ps2-dark.svg" width="100%" alt="PS2 controls. D-pad: move and choose. Left stick: move, in analog mode. Analog: switches analog mode. Cross: confirm and interact. Circle: cancel and skip text. Triangle, Square and Start: open the menu. L1, L2, R1, R2, Select and the right stick aren't used.">
  </picture>
</p>

</details>

<details>
<summary><b>Xbox 360</b></summary>
<br>

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset=".github/controls/xbox360-light.svg">
    <img src=".github/controls/xbox360-dark.svg" width="100%" alt="Xbox 360 controls. D-pad and left stick: move and choose. A: confirm and interact. B: cancel and skip text. X, Y and Start: open the menu. LB, LT, RB, RT, Back and the right stick aren't used. The Guide button quits the game.">
  </picture>
</p>

</details>

| Action | PSP, Vita, PS3, PS2 | Xbox 360 | 3DS | Wii U GamePad, Pro Controller | Wii Remote (sideways) | Classic or GameCube controller |
|---|---|---|---|---|---|---|
| Move | D-pad or stick | D-pad or left stick | D-pad or Circle Pad | D-pad or left stick | D-pad | D-pad or stick |
| Confirm, interact | Cross | A | A | A | 2 | A |
| Cancel, skip text | Circle | B | B | B | 1 | B |
| Menu | Triangle, Square or Start | Y, X or Start | X, Y or Start | X, Y or + | A, B or + | X, Y, + or Start |

## What's different from PC

- **No window options.** Fullscreen, borderless mode and window size mean nothing on a console.
- **Buttons are fixed.** Rebinding keys or controller buttons does nothing.
- **Deltarune's shader effects run on the CPU.** Where a console can't keep up, large effects are shaded in coarser
  blocks instead of dropping frames.
- **Picture size follows the console.** Both games draw at 640x480. The Vita, Wii U, PS3 and Xbox 360 scale that to the
  height of their screens, the Wii shows it at its own 640x480, and the PSP, 3DS and PS2 draw it at 320x240. On those
  three Deltarune's artwork is stored at half size.

## Under the hood

| Folder | What's in it |
|---|---|
| `engine/` | A GameMaker runner written in C++: it loads `data.win`, runs the GML bytecode of Undertale (GameMaker Studio 1.4) and Deltarune (GameMaker 2022), and compiles and interprets Deltarune's GLSL shaders. One renderer per console under `engine/src/platform/`: GU on the PSP, GXM on the Vita, citro3d on the 3DS, GX on the Wii, GX2 on the Wii U, RSX on the PS3, the GS on the PS2 and Xenos on the Xbox 360, plus SDL2 with a software renderer for testing on the desktop. Each console has a `profile.h` with its screen size, texture layout and memory budget. |
| `tools/builder/` | Reads your game files, scales and stores the artwork in the layout each console's GPU reads directly, converts Deltarune's movies, makes the icons, menu art and menu music, and writes the console's own package next to the prebuilt engine. |
| `shared/` | The texture and archive decoders the engine and the builder both use. |
| `web/` | The same builder compiled to WebAssembly, with a page around it. |

## Building from source

You need `make`, `cmake`, a C and C++ compiler and `curl`. Each console's toolchain, zig (for `make release` and
`make web`) and the tailwindcss cli (for `make web`) are downloaded into `_deps/` the first time you build for it. The
PS3 one also needs the development files for libelf, GMP, OpenSSL and zlib, and the Xbox 360 one is built from source.

```
make engines          # build every console engine
make psp              # or vita, 3ds, wii, wiiu, ps3, ps2, xbox360: build one engine
make builder          # build the builder for this machine (embeds every engine)
make run              # run the builder (GAME=path/to/games, OUT=folder and TARGET=console are optional)
make test             # run the builder unit tests
make desktop          # desktop test build (needs SDL2, libvorbis, zlib); TARGET picks the console layout, make play runs it
make web              # build the in-browser builder into build/web; make web-serve serves it on localhost:8080
make release          # cross-compile the builder for Linux, Windows (x64 and ARM) and macOS
make help             # every target
```

Plain `make` builds every engine and the builder. The Vita, Wii U, PS3 and Xbox 360 shaders are checked in;
`make vita-shaders`, `make wiiu-shaders`, `make ps3-shaders` and `make xbox360-shaders` rebuild them.

## License

All rights reserved; this is not open source. You may build and run it for your own personal use, but you may not
modify, redistribute or publish it or builds of it. That's only so the port can't be used to pirate the games or to
pass around malware under its name: every release comes from here. [LICENSE](LICENSE) has the details and lists the
third-party parts with their own licenses: miniz and fflate (MIT), the Pixel Operator font (CC0), stb (MIT or public domain), the Tremor Vorbis
decoder (BSD), the LLVM compiler-rt soft-float routines (Apache 2.0 with LLVM exceptions) and the bannertool and
makerom layouts (MIT).

Undertale and everything in it is &copy; Toby Fox, and Deltarune and everything in it is &copy; Toby Fox and Temmie
Chang, all rights reserved, and so is the artwork at the top of this page, which is loaded from Deltarune's Steam page.
This project is not affiliated with or endorsed by them. Most console drawings in the controls diagrams come from
Openclipart and are in the public domain (CC0): the
[PSP-2000 by Todd Partridge](https://openclipart.org/detail/171228/psp-2000-black), the
[3DS by BHSPitMonkey](https://openclipart.org/detail/158047/handheld-3d-game-system), the
[Wii Remote by lexaficus](https://openclipart.org/detail/96367/wiimote), and the
[PS3](https://openclipart.org/detail/25145/playstation3-gamepad), [GameCube](https://openclipart.org/detail/25144/gamecube-gamepad)
and [Xbox 360](https://commons.wikimedia.org/wiki/File:Xbox360_gamepad.svg) controllers by Grumbel, with the PS2
controller adapted from that PS3 drawing. The [PS Vita](https://commons.wikimedia.org/wiki/File:PlayStation_Vita_illustration.svg)
and [Wii U GamePad](https://commons.wikimedia.org/wiki/File:Wii_U_controller_illustration.svg) drawings are by Tokyoship on
Wikimedia Commons under [CC BY 3.0](https://creativecommons.org/licenses/by/3.0/), with the Vita recolored white for the dark theme.

<br>

<p align="center"><sub>made by <a href="https://github.com/meetox80">kotwicha</a></sub></p>
