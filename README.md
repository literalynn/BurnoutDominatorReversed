<div align="center">

# Burnout Dominator Reversed

**Burnout Dominator, the PlayStation 2 game, as a native PC program.**

[![release](https://img.shields.io/github/v/release/literalynn/BurnoutDominatorReversed)](https://github.com/literalynn/BurnoutDominatorReversed/releases/latest)
[![build](https://github.com/literalynn/BurnoutDominatorReversed/actions/workflows/build.yml/badge.svg)](https://github.com/literalynn/BurnoutDominatorReversed/actions/workflows/build.yml)
![platform](https://img.shields.io/badge/platform-Windows%20%7C%20Linux-blue)
![license](https://img.shields.io/badge/license-GPLv3-green)

<img src="docs/screenshots/banner.jpg" width="100%" alt="A yellow supercar speeding down a mountain road">

[Install](#install) · [Controls](#controls) · [Settings](#settings) · [Mods](#mods) · [Questions and problems](#questions-and-problems) · [How it works](#how-it-works) · [What's new](CHANGELOG.md)

</div>

The game's PS2 code is translated into C++ and compiled on your PC. You get a normal program that plays the whole game, from the opening videos to the last World Tour event, with more frames, a sharper picture, a wider view and, if you like, HD textures.

> [!IMPORTANT]
> **You need your own disc image (ISO) of the game**: the European (`SLES-54627`), American (`SLUS-21596`), Japanese (`SLPM-66739`), Asian (`SLAJ-25094`) or Korean (`SLKA-25260`) release. No game data is distributed here: the game is built on your PC, from your disc.

## What you get

- **The whole game for one player**: World Tour, every event and track, crashes and Impact Time, videos, music and saves, in the languages of your disc: English, French, German, Spanish and Italian on the European one, Japanese on the Japanese one, English on the others. Split screen does not work yet.
- **60 frames a second or more**: 120, 144, 240, up to 1000, or as many as your PC can draw. The game really computes each frame, at its original speed; nothing is interpolated.
- **A sharper picture**: two or four times the PS2's resolution, smooth edges, a smooth HUD.
- **Real 16:9**: the game draws a wider view, and the display of a race keeps its proportions. The field of view can be widened further.
- **HD textures in one click**, and other [mods](#mods): texture packs made for the PCSX2 emulator work here.
- **Your controller**: Xbox, PlayStation and most other gamepads, with vibration and buttons you can rearrange, or keyboard and mouse. The game shows the buttons of the device you use. The triggers can accelerate and brake as far as you press them, which the PS2 game never did.
- **Comforts**: save states (keep any moment of the game and go back to it), separate save profiles, faster loading screens, videos you can skip.
- **One file to install**, with a launcher that builds the game, starts it and keeps it up to date.

<table>
<tr>
<td width="50%"><img src="docs/screenshots/race-mountain.jpg" alt="A race on a mountain road"></td>
<td width="50%"><img src="docs/screenshots/race-city.jpg" alt="Boosting through a town"></td>
</tr>
<tr>
<td><img src="docs/screenshots/race-supercharge.jpg" alt="The blue flames of a Supercharge"></td>
<td><img src="docs/screenshots/crash.jpg" alt="A crash"></td>
</tr>
<tr>
<td><img src="docs/screenshots/event-select.jpg" alt="Choosing an event"></td>
<td><img src="docs/screenshots/settings-menu.jpg" alt="The settings menu, opened with F1 in the game"></td>
</tr>
</table>

## Will it run on my PC?

| | You need |
|---|---|
| **System** | Windows 10 or 11 (64-bit), or Linux (x86-64). There is no macOS or Android version. |
| **Processor** | On Windows, one with AVX2: Intel since 2013, AMD since 2015. The speed of a single core matters most. |
| **Graphics** | A card or an integrated chip with up-to-date Vulkan drivers. |
| **Memory** | 16 GB. With less, the game is built with fewer files at once. On Linux, some of them can take several GB each. |
| **Disk** | 12 GB free for the installation, which takes 4 to 5 GB once done, plus 1.2 GB for the HD textures. The ISO (up to 4.7 GB) comes on top: the game reads it each time it runs. |

What the development PC (Ryzen 7 9800X3D) can compute in a race when nothing limits it. The game itself stops at 60 until you raise *Frame rate*:

| Graphics | Settings | Frames a second |
|---|---|---|
| GeForce RTX 5090 | the default ones | about 450 |
| The processor's integrated Radeon (2 compute units) | the PS2's resolution | about 70 |
| The same integrated Radeon | the PS2's resolution, *Graphics engine* on *Fast* | about 140 |

Smaller PCs have barely been tested: your reports are welcome.

## Install

The game is compiled on your PC, once. It takes 4 minutes on the PC above; count on 10 to 30 minutes on most others.

### Windows

1. Download **[BurnoutDominator.exe](https://github.com/literalynn/BurnoutDominatorReversed/releases/latest/download/BurnoutDominator.exe)** into an empty folder and start it. It downloads what it needs into that folder, then opens the launcher.
2. Choose your ISO and press **Install**. Without Visual Studio on your PC, the button is **Accept the licence and download** instead: read Microsoft's **Licence terms**, then press it. The launcher downloads what builds the game (Microsoft's C++ Build Tools, 500 MB, and Clang, 75 MB) and goes on with the installation.
3. When it is done, press **Play**. Keep the ISO where it is: the game reads it each time it runs.

The file is not signed, so Windows SmartScreen may stop it: choose *More info*, then *Run anyway*. Nothing is installed in Windows itself: everything stays in the folder.

### Linux

1. Install the build tools. Python must be 3.11 or later: Ubuntu 24.04 has it, Ubuntu 22.04 does not. On Ubuntu:

   ```bash
   sudo apt install git python3 cmake ninja-build g++ pkg-config libgl-dev libx11-dev libxrandr-dev libxinerama-dev \
     libxcursor-dev libxi-dev libasound2-dev libsdl2-dev libavcodec-dev libavformat-dev libavutil-dev libswresample-dev \
     libswscale-dev
   ```

2. Download **[BurnoutDominator.py](https://github.com/literalynn/BurnoutDominatorReversed/releases/latest/download/BurnoutDominator.py)** into an empty folder and run `python3 BurnoutDominator.py`. The first start builds the launcher's window, which takes a few minutes. If it cannot, the launcher opens in your browser and works the same.
3. Choose your ISO, press **Install**, then **Play**. Keep the ISO where it is.

Linux is built automatically for every change and played by contributors, but tested less than Windows.

### Update, move, uninstall

- **Update**: the launcher's *Updates* page shows what a new version brings and installs it. Only what changed is compiled again, which can still be the whole game.
- **Move**: move the whole folder. The next update then builds everything again. Keep the ISO outside this folder: when it moves, the launcher asks for it again.
- **Uninstall**: delete the folder. Your saves are in its `save` folder: keep a copy if you want them.

## The launcher

<img src="docs/screenshots/launcher.jpg" width="80%" alt="The launcher's Play page">

| Page | |
|---|---|
| **Play** | One button to install, play or stop. Below it, your save profile, the ISO and the build files. On Windows, when something that builds the game is missing, *System components* lists it and installs it with one button. |
| **Settings** | All the game's settings, once the game has been started a first time, plus a Discord status and the launcher's language: English, French, German, Spanish, Italian or Japanese. |
| **Mods** | HD textures to download with one button, and each mod on or off ([more](#mods)). |
| **Updates** | New versions and what they change. |
| **Console** | What the installation and the game print, for when something goes wrong. |

A **save profile** has its own memory card and save states. **+** creates one, empty or with a copy of saves you already have. *Everything unlocked* opens all the cars, tracks and events in that copy, with their gold medals; it needs a profile the game has saved once. **Free up disk space** deletes the build files (1 to 5 GB): the game still plays, but the next update builds it all again.

Closing the launcher does not stop the game.

## Controls

| Action | Keyboard and mouse | Xbox gamepad | PlayStation gamepad |
|---|---|---|---|
| Accelerate, select | W · left click | A | ✕ |
| Brake | Space | X | □ |
| Boost, Impact Time | Left Ctrl | RB | R1 |
| Steer, move in menus | A · D · S · arrows · mouse wheel | D-pad, left stick | D-pad, left stick |
| Back | V · Escape (while driving, it asks to quit) · right click | Y | △ |
| Horn (○) | C · keypad 1 | B | ○ |
| Look back (L1) · next song (L2) · R2 | Left Shift · E · Q | LB · LT · RT | L1 · L2 · R2 |
| Start · Select | Enter · Tab | Start · Back | Options · Share |
| Skip a video | hold Enter | hold Start | hold Options |

On the Japanese, Asian and Korean discs, the game's menus use ○ (C, keypad 1, B) to select and ✕ (W, left click, A) to go back. In the F1 menu, this changes the gamepad's buttons only.

Any button of the gamepad can take the place of another, in F1 > *Controls > Gamepad buttons* or in the launcher's *Settings > Gamepad buttons*.

**To drive with the triggers**, first choose *Type B* in the game's own *Driver Details > Settings > Controls*: A (✕) then boosts and X (□) looks back. Then pick one:

- **As far as you press them**: turn on *Pressure-sensitive triggers* in F1 > *Controls*. The right one accelerates and the left one brakes. While it is on, L2 and R2 cannot be moved to another button.
- **The layout of the Xbox versions**: in *Gamepad buttons*, set R1 to RT, L1 to LT, then L2 to RB, in this order. The right trigger accelerates, the left one brakes and RB plays the next song.

| Key | |
|---|---|
| **F1**, or on the gamepad hold **Select** or press **Guide** | Settings menu, with *Quit*; the game pauses |
| **F5** · **F7** | Keep this exact moment of the game · go back to it. This is a *save state*; a new one replaces the last one |
| **F9** | Mark a glitch: a screenshot and a save state go to the `work/marks` folder, for a bug report |
| **F11** or **Alt+Enter** | Full screen |

## Settings

Change them in the game with **F1**, or in the launcher, which has them all; what you change in the launcher applies the next time the game starts. The keys, mouse buttons and gamepad buttons of the first table above can be changed in both.

The names below are the launcher's. In the F1 menu, *Samples per pixel* and *High resolution* are one line, *Resolution*: 1x is 1 sample, 2x is 4 samples, 4x is 16 samples.

| You want | Set |
|---|---|
| More frames a second | *Frame rate* on the hertz (Hz) of your screen, 144 for example, or on *Unlimited* |
| A faster game on a small graphics chip | *Graphics engine* on *Fast*, *Samples per pixel* on 1, then start the game again |
| The sharpest picture | *Samples per pixel* on 16, *High resolution* on |
| The picture of the PS2 | *Picture shape* on 4:3, *Samples per pixel* on 1, *High resolution* off, *Graphics engine* on *Accurate*, *Smooth crashes* off, *Dithering* on |
| To see more of the road | *Field of view* on 100 to 120, *Detail distance* on 200% or 400% |
| A clearer picture at speed | *Motion blur* off |
| Sharper cars, roads and menus | the [HD textures](#mods) |

<details>
<summary><b>Every setting of <code>settings.ini</code></b></summary>

<br>

The file is in the installation folder (in a Git copy, at the root of the repository). The game writes it when it starts for the first time.

**Display**

| Setting | Default | |
|---|---|---|
| `aspect` | 16:9 | `16:9`, `4:3`, or `stretch` to fill the window. Applies from the game's next start |
| `field_of_view` | 90 | how much the camera behind your car sees: `90` (original), `100`, `110` or `120` degrees, for a 4:3 picture (16:9 shows about 10 more) |
| `stretched_hud` | false | in 16:9, `true` makes the race display and the menus' texts a third wider, as the PS2 does |
| `fullscreen` | false | borderless full screen |
| `window_width`, `window_height` | 1280, 720 | the window's size at the start |
| `refresh_rate` | 60 | frames the game computes a second: `50` or `60` as on a console, any number up to `1000`, or `unlimited`: as many as your PC can draw, measured in each race for the next one (from the menus for the first). More frames are more work for the processor. Applies at the game's next menu page, not during a race |
| `vsync` | true | vertical sync |
| `fps_limit` | 0 | most frames shown a second; `0` for no limit |
| `direct_display` | true | on Windows, Vulkan shows the picture itself: more frames a second. The game goes back to OpenGL by itself for OBS and the overlays of Steam and Discord; `false` does so for any other program that does not see the game. Applies from the game's next start |
| `show_fps` | false | frames a second in the corner |

**Picture quality**

| Setting | Default | |
|---|---|---|
| `renderer` | accurate | the graphics engine: `accurate` draws the console's picture; `fast` asks much less of the graphics card, for a picture very close to it (`hud_smoothing` and `progressive_scan` change nothing there). Applies from the game's next start |
| `super_sampling` | 4 | samples per pixel: `1`, `2`, `4`, `8` or `16` (`fast` takes only the resolution from it) |
| `high_resolution` | true | twice the PS2's resolution with 4 or 8 samples, four times with 16 |
| `adaptive_resolution` | true | lowers the resolution while the graphics card cannot keep up (off in settings files older than version 1.4.0) |
| `fxaa` | false | smooths the edges of the finished picture |
| `hud_smoothing` | true | smooth menus and HUD at two and four times the resolution |
| `progressive_scan` | true | whole frames, without interlacing lines |
| `smooth_scaling` | true | smooth enlargement to the window's size |

**Effects**

| Setting | Default | |
|---|---|---|
| `detail_distance` | 100 | how far cars and scenery keep their detailed models, in percent: `100`, `200` or `400` |
| `car_lights` | 100 | brightness of the cars' lights, in percent: `100`, `150` or `200`, to see traffic from further away |
| `bloom` | true | the glow around bright parts of the picture |
| `motion_blur` | true | the blur at speed |
| `dithering` | false | the PS2's 16-bit colours under a pattern of dots, instead of smooth shades |
| `smooth_crashes` | true | your crashes at the frame rate of the race; `false` halves it there, as the PS2 does |

**Performance**

| Setting | Default | |
|---|---|---|
| `gs_thread` | true | the PS2's graphics work on a second processor core |
| `fast_loading` | true | loading screens run faster than real time |
| `video_skip` | true | holding Start for a second skips any video, and those that follow while you hold it |
| `keep_speed` | true | when the PC cannot keep up, the game draws fewer frames instead of slowing down. Always on with `refresh_rate = unlimited`. Applies from the next race |

**Sound, language and controls**

| Setting | Default | |
|---|---|---|
| `volume` | 100 | percent |
| `language` | english | the game's language, one that your disc has: `english`, `french`, `german`, `spanish`, `italian` or `japanese`. Applies from the game's next start |
| `button_prompts` | auto | the buttons the game shows: `playstation`, `xbox`, `keyboard`, or `auto` for the device used last |
| `vibration` | true | gamepad vibration |
| `analog_triggers` | false | *Pressure-sensitive triggers*: the right one accelerates and the left one brakes, as far as you press them |
| `pad_cross`, `pad_l1`... | see Controls | the gamepad's button for a PS2 button. Two that trade places also change the buttons the game shows |
| `stick_deadzone` | 12 | percent |
| `gamepad_mappings` | | full path of an extra `gamecontrollerdb.txt`, for a gamepad that is not recognised. Applies from the game's next start |
| `key_cross`, `key_l1`... | see Controls | up to three inputs for a PS2 button (`W`, `LEFT_SHIFT`, `MOUSE_LEFT`, `MOUSE_WHEEL_UP`...), or `NONE` |

</details>

## Mods

Mods change the game's looks. The launcher's *Mods* page downloads some, and turns each one on or off. A change applies the next time the game starts.

<img src="docs/screenshots/mods.jpg" width="80%" alt="The launcher's Mods page">

- **HD textures**, by Panda_Venom, a pack made for PCSX2: press **Download**. The launcher gets it (434 MB), checks it and puts it in place. Cars, tracks, the sky and the menus get up to four times finer textures, with both graphics engines.
- **Another texture pack made for PCSX2**: press **Open the folder** and put the pack's folder there. Its images must be `.dds` files. A pack made for another version of the game works where the textures are the same.
- **Your own**: [mods/README.md](mods/README.md) says what a mod holds.

The folder is `mods`, next to `settings.ini`. To remove a mod, delete its folder there.

| The PS2's textures | HD textures |
|---|---|
| <img src="docs/screenshots/textures-ps2.jpg" alt="The back of a car, the road, trees and a street sign, with the PS2's textures"> | <img src="docs/screenshots/textures-hd.jpg" alt="The same with the HD textures: the licence plate, the road and the leaves are sharper"> |

## Questions and problems

**The game is slow.** Set *Graphics engine* to *Fast* and *Samples per pixel* to 1 (in the F1 menu, *Resolution* on 1x), leave *Frame rate* on 60, and start the game again. If it is still slow, the processor is the limit.

**The installation fails.** The *Play* page says why, and the *Console* page has the details. Press **Install** again after fixing the cause (**Build again** if it was an update): it goes on from where it stopped. If the compiler runs out of memory, close other programs.

**Why is there no ready-to-play download?** The finished program contains the game's own code, translated from your disc. Sharing it would be sharing the game.

**Does another release work?** The five above are the only ones, and the installer checks your ISO. A second European disc exists, in English only (`SLES-54681`): it could not be tried. The PSP game is a different program.

**Can I bring my saves?** Yes, if it is a save of your disc's version, in a folder named after it (`BESLES-54627...` for the European one), as PCSX2 keeps it on a *folder* memory card: add it when you create a save profile. Memory card images, `.psu` and `.max` files cannot be read.

**Can two people play in split screen?** Not yet: the game only receives one controller.

**Is there an "unlock everything" option?** Yes: in the launcher, **+** next to the save profiles, then *Everything unlocked*. It makes a new profile from a copy of your save, so the game must have saved once.

**Are the PSP version's extra tracks in it?** No, their data is not on the PS2 disc.

**Is it an emulator?** Partly. The game's code is translated and compiled, not emulated. The console's graphics chip, sound chip and input/output processor are emulated.

**Is it a decompilation?** No. The C++ is made by a program from the PS2's machine code; it is not the original source code, and it is not meant to be read. What is written by hand is around it: the code that plays the console's part, and changes such as the race display in 16:9.

### Known problems

- The game's speed can vary briefly on some PCs.
- In 16:9, the large pictures of the menus (the logo, the tracks, the cars) are still stretched.
- At two and four times the resolution, a faint line can show where a menu picture is made of several pieces.
- A save state keeps the picture shape (4:3 or 16:9) it was made with. Just after loading one, a texture can have wrong colours for an instant.
- With the HD textures, a few textures of a race stay the PS2's.
- The *Fast* graphics engine has not been tried on Intel chips or on Linux.

To report another one, open an [issue](https://github.com/literalynn/BurnoutDominatorReversed/issues) with what you saw, your processor and graphics card, and the files of `work/marks` in a `.zip` (press **F9** when it happens; GitHub refuses a save state without the `.zip`). Never attach the ISO or game files.

## How it works

| Part of the PS2 | On the PC |
|---|---|
| **Main processor (EE)**, which runs the game | Its code, about 13,500 functions, is translated into C++ by [PS2Recomp](https://github.com/ran-j/PS2Recomp), then compiled. |
| **Vector units (VU0, VU1)**, which place and light the 3D scene | Their programs are translated into C++ too, by this project's tools, with an interpreter for what is left ([details](docs/NATIVE_RENDERER.md)). |
| **Graphics chip (GS)** | Emulated on the graphics card through Vulkan, by [paraLLEl-GS](https://github.com/Arntzen-Software/parallel-gs) (*Accurate*) or by [ps2-port-engine](https://github.com/danielgomesvieira2000/ps2-port-engine)'s renderer (*Fast*). |
| **Input/output processor (IOP)**: sound, disc, controllers | Emulated; it runs the game's own modules. |
| **Sound chip (SPU2)** | Emulated. |
| **Videos (IPU)** | Decoded with FFmpeg. |

Nothing in the game is skipped or faked. A function of Sony's library is replaced by native code only where its identity is proven ([evidence](docs/SDK_FUNCTIONS.md)).

## For developers

```bash
git clone https://github.com/literalynn/BurnoutDominatorReversed.git
cd BurnoutDominatorReversed
python tools/launcher.py        # Windows: double-click Launcher.pyw
```

This needs Python 3.11 or later. The launcher first opens as a page in your browser; on Windows it builds its own window in the background and uses it from the next start. The game's files go to a folder outside the repository (`C:\bdr-work` on Windows, `~/bdr-work` elsewhere). The same thing without the launcher:

```bash
python tools/install.py --iso <ISO>
python tools/project.py run
```

| Document | |
|---|---|
| [DEVELOPMENT](docs/DEVELOPMENT.md) | build steps, run options, tests, layout of the repository |
| [STATUS](docs/STATUS.md) | history of the project and what is left |
| [BOOT](docs/BOOT.md) | how the game starts, diagnostics |
| [NATIVE_RENDERER](docs/NATIVE_RENDERER.md) | the graphics programs and where the time goes |
| [ENGINE](docs/ENGINE.md) | map of the game's own engine: its frame, clocks, states, subsystems and their addresses |
| [CHANGES](docs/CHANGES.md) | every change made to PS2Recomp |
| [SDK_FUNCTIONS](docs/SDK_FUNCTIONS.md) · [FINDINGS](docs/FINDINGS.md) | reverse-engineering evidence |

Pull requests are welcome: read [CONTRIBUTING](CONTRIBUTING.md) first. Help counts most on speed on small PCs, Linux and macOS, the sound's fidelity to a console, and modding ([`disc_patches.cpp`](ps2xRuntime/src/lib/disc_patches.cpp) changes the disc's files as the game reads them).

## Credits

- [PS2Recomp](https://github.com/ran-j/PS2Recomp) by ran-j and contributors (GPLv3): the recompiler and the runtime this project is built on. The engine of the vector units comes from [Sinan Karakaya's fork](https://github.com/Sinan-Karakaya/PS2Recomp).
- [paraLLEl-GS](https://github.com/Arntzen-Software/parallel-gs) by Arntzen Software (LGPLv3): the *Accurate* graphics engine.
- [ps2-port-engine](https://github.com/danielgomesvieira2000/ps2-port-engine) by Daniel Gomes Vieira (MIT): the *Fast* graphics engine.
- [raylib](https://github.com/raysan5/raylib) (zlib): windows, keyboard, mouse and sound output.
- [SDL2](https://www.libsdl.org/) (zlib): gamepads.
- [FFmpeg](https://ffmpeg.org/) (LGPL): video decoding.
- [ps2autotests](https://github.com/unknownbrackets/ps2autotests) (ISC): results measured on a console, to check the arithmetic.
- [PCSX2](https://github.com/PCSX2/pcsx2) (GPLv3 or later): reference for the divider and the sound chip.

## License

GPLv3, see [LICENSE](LICENSE).

Burnout Dominator is a trademark of Electronic Arts. This project is not affiliated with or endorsed by Electronic Arts, Criterion Games or Sony Interactive Entertainment. It contains no game code or game data; the screenshots show the game running in this project.
