# Changelog

What changes for players, newest first. The launcher shows the entries an update brings before installing it, and each version is a release on GitHub. Technical details are in `docs/CHANGES.md` and the commit log.

## 1.7.2 (December 28, 2026)

- **Much faster with a strong graphics card.** With an RTX 5090 at 16 samples a pixel in 2560x1440, the Accurate engine draws a race in about half the time of 1.7.1. The graphics card shares its work better between its units, skips what a scene does not use, draws the glow and the speed blur in a few large steps instead of many small ones, and no longer decodes a texture it has already seen. The picture is the same.
- **The Fast engine is faster on modest graphics cards**: with an integrated Radeon, a race takes 22% less time for each picture. Cars and their reflections are now drawn together. On NVIDIA cards, some colours were a hair too dark: fixed. On AMD cards in high resolution, a thin strip at the right edge sometimes showed an earlier picture: fixed.
- **True colours.** The PS2 showed its finished picture in 16-bit colours under a pattern of dots, which is still visible today on a car's paint or in the sky. Both graphics engines now show all the colours the game draws: smooth shades, bright whites. The Accurate engine is also about 6% faster this way. Turn *Dithering* on in F1 > Effects for the PS2's look.
- **Direct display on Windows.** Vulkan now shows the picture itself, for both graphics engines, instead of handing each frame to OpenGL: about 15% more frames a second with the Accurate engine and 50% more with the Fast one at a high resolution. The game goes back to the old way by itself when OBS or the overlay of Steam or Discord is there. If another recording program shows a black picture, or if the counter or the frame limit of RivaTuner (MSI Afterburner) no longer works, turn *Direct display* off in the launcher's settings.
- **The controller answers sooner.** The game now reads it at your frame rate, 240 times a second at least, instead of 60: at 480 frames a second the car follows the stick after 2 frames, where it took 2 to 9.
- **The picture answers a press three frames sooner**: 50 ms less at 60 frames a second, 25 ms at 120. The PS2 needed that time to draw, a PC does not: each frame is now shown as soon as it is drawn.
- **Less delay on the screen when the graphics card is the limit.** Fewer frames wait for it: about half the time from the game to the finished picture (10.6 to 5.4 ms with an RTX 5090 at 16 samples, 24 to 12 ms with an integrated graphics card, which also draws about 18% more frames).
- **High frame rates play like the console.** Above 60 frames a second, some of the game went too fast or too weakly: at 480, a slam pushed a rival eight times less, wrecks stopped eight times sooner, aftertouch was eight times too strong, traffic braked and turned too sharply, tyres, scrapes and horns sounded too often, and lights left trails eight times too short. They are now the same at every frame rate.
- **The menus' texts in their right proportions in 16:9**: titles, buttons, numbers and arrows are no longer stretched by a third, in the front end, the pause menu, the results and the loading screen. The large pictures still are. Turn *Stretched HUD* on for the PS2's look.
- **A profile with everything unlocked.** The launcher's *New profile* has a switch that starts it with every event and car, from a copy of your save: the game must have saved once.
- **Videos and menus keep their speed** after the frame rate is changed while playing: they ran too fast.
- **Discord status**: the launcher now says whether Discord shows the game, and why when it does not.
- **Linux**: the Accurate engine crashed at start with the graphics drivers of Mesa 26.2. It no longer uses the feature at fault. This was checked without a real graphics card only: tell us on GitHub if it still crashes on yours.
- Save states made with this version cannot be loaded by older versions; older save states still load.

## 1.7.1 (December 26, 2026)

- **Mods, and HD textures in one click.** The launcher has a new *Mods* page: it downloads HD textures for the cars, the tracks and the menus (made by Panda_Venom for PCSX2) and turns each mod on or off. Both graphics engines draw them. You can also put another texture pack made for PCSX2 in the `mods` folder, if its images are `.dds` files.
- **Four more versions of the game.** The American, Japanese, Asian and Korean discs install and play like the European one. On the last three, F1 uses the circle to choose and the cross to go back, as the game does. GitHub issue 15. The European disc in English only (SLES-54681) is not supported yet.
- **Your gamepad, your way.** Each button of the gamepad can be changed, in F1 > Controls or in the launcher. *Pressure-sensitive triggers* makes the right trigger accelerate and the left one brake as far as you press them, which the PS2 game never did. If you used *Drive with the triggers* in 1.7.0, it is kept as four changed buttons (L1, R1, L2 and R2). GitHub issue 16.
- **Faster to play, and much faster to build.** On Windows, the launcher now builds the game with Clang, in a few minutes and with far less memory. The game itself takes about a third less processor time: on the test PC, 37% more frames in a race with the Accurate engine and 65% more with the Fast one. This update builds the whole game once.
- **System components.** The launcher's Play page shows what builds the game (Microsoft's C++ Build Tools, Clang and Ninja) and installs what is missing with one button.
- **More frame rates.** 360, 480, any number of your own up to 1000, or *Unlimited*: as many frames as your PC can draw, measured in each race for the next one. The race keeps its speed when the PC cannot follow. In F1 > Display and in the launcher.
- **F1 looks like the game's own menu**: it is drawn with the same pieces, gradient, stains and torn edges.
- **The Fast graphics engine is faster and closer to the PS2's picture.** It asks less of the processor and of small graphics chips. Above 1 sample, the light and dark dashes and dots around trees and cars against the sky are gone, and nothing is half a line off any more. The telephone wires along the roads are thin and soft instead of black.
- The language setting offers the languages your disc has, and the launcher also speaks Japanese.
- A short message says when a save state is saved (F5) or loaded (F7).
- On Windows, the game keeps its full speed when another window has the focus.
- Fixed: an update that was stopped or failed halfway (while the game was being translated, or while its files were being replaced) could never be finished. A folder that was moved updates again on Linux and macOS.
- Fixed: after an update, the launcher could reopen without building the new version, and *Play* then started the old game.

## 1.7.0 (December 26, 2026)

- **A second graphics engine for small graphics chips**: with Graphics engine set to Fast, in the launcher's settings or the F1 menu, the game asks much less of the graphics card, for a picture very close to the PS2's. On a small AMD integrated chip at the PS2's resolution, a race goes from about 70 to 140 frames a second, a crash from 75 to 110. The usual engine, Accurate, stays the default: the new one has not been tried on Intel chips or on Linux yet. It applies from the game's next start.
- **Faster on every PC**: the game's own code, its sound and the graphics units' programs all take less processor time. With an RTX 5090, 10 to 20% more frames a second when nothing else limits them.
- **Smooth crashes**: your crashes now run at the frame rate of the race. The PS2 halves it there; turn Smooth crashes off to get that back.
- **The race display in its right proportions in 16:9**: the speedometer, the boost bar and the messages are no longer stretched by a third. Turn Stretched HUD on for the PS2's look. The menus and the results are still stretched.
- **Field of view** up to 120, **detail distance** up to 400%, and **bloom** and **motion blur** that can be turned off: all in the F1 menu and the launcher's settings.
- **The F1 menu looks like the game's own pause menu**, with a short list and one page a subject.
- **A new launcher**: pages on the left, one big button to install, play or stop, the installation in four steps with its progress, and the reason when it fails. No more console windows opening and closing around it. In a Git copy on Windows, double-click `Launcher.pyw`.
- **Drive with the triggers**: a setting for the controls of the Xbox versions, with the right trigger to accelerate and the left one to brake. Also choose Type B in the game's Driver Details, Settings, Controls: A then boosts. GitHub issue 16.
- **No more crash at start with recording or overlay programs** such as OBS or Medal, which add themselves to every game's graphics. GitHub issue 19.
- **The sun's glare is as strong as on a PS2**: it was often missing or at full strength.
- **The game starts again after *Free up disk space***: Play failed until the next complete build. The installer also asks for 5 GB of free space to build the game instead of 12: that is what it takes.
- **A slightly shorter installation**: 14 and a half minutes instead of 17 on a Ryzen 7 9800X3D. This update rebuilds the whole game, which takes longer than usual the first time.

## 1.6.1 (November 19, 2026)

- **Faster graphics, above all on small graphics chips**: several steps of the graphics card's work now do less. The program that colours the pixels is built in a way the drivers run faster, and texture copies, the search for the parts of each texture a frame reads, the sorting of triangles into screen tiles and the preparation of textures read from the sharper frame skip needless work. On a small AMD integrated chip, a race frame takes 19% less time at 1 sample a pixel (14.0 ms instead of 17.2, now under the 16.7 ms of 60 frames a second) and 22% less at the default 4 samples (48 ms instead of 62). Big graphics cards work about 5% less (an RTX 5090 at 16 samples). The picture is the same, pixel for pixel.

## 1.6.0 (November 17, 2026)

- **Play in French, German, Spanish or Italian**: the European disc has the game in five languages, and a new Language setting chooses which one (in the launcher's Settings tab, or the F1 menu). It applies from the game's next start: the game reads its language once, when it starts. A save state keeps the language it was saved with. In languages other than English, the memory card messages keep the console's wording.
- **The launcher in five languages**: English, French, German, Spanish and Italian, the game's own, chosen in Settings, Launcher language. It starts in English.
- **Discord status**: in Settings, turn on Discord status and your Discord profile shows that you are playing Burnout Dominator Reversed, and for how long. Off until you turn it on; Discord must be open on the same computer.
- The F1 menu looks more like the game's results screens: torn black ink along the edges of its dark band, ink splashes over the stripes, and black that thickens towards the top and bottom of the screen.
- A setting newer than your settings file, such as the game's language, now shows in the launcher's Settings tab straight away, instead of only after the F1 menu rewrote the file.

## 1.5.3 (November 17, 2026)

- **Two processor threads feed the graphics card**: the work of sending each frame to the graphics card is now shared between two threads instead of one, so the thread that was the busiest works about a third less. With an RTX 5090 at 16 samples a pixel and 165 Hz, about 3% more frames a second, the graphics card kept busy 91% of the time instead of 88%. PCs whose processor held the game back gain more. The picture is the same, pixel for pixel.
- **Faster at high quality on Linux**: the game no longer copies each finished frame in memory before showing it. At 16 samples a pixel with high resolution, that is a 21 MB copy less per frame, and the thread that runs the graphics units works about a quarter less. On Windows, frames already went straight to the window. The picture is the same, pixel for pixel.
- The game uses a little less processor time to send each frame to the graphics card: it reuses its texture images of every size instead of creating and destroying about 90 of them a frame, and it reads each shape's corners without making the processor wait for its own writes. About 3% less time on that thread with an RTX 5090 at 16 samples a pixel, about 10% less with a small integrated chip. The picture is the same, pixel for pixel.
- The game's own code also runs about 3% faster: it reads the console's registers the way they were written. This update rebuilds the whole game, which takes longer than usual the first time.
- **The Supercharge's refill arrows light up to the last one**: during a Supercharge (the blue boost), the orange arrows that show the boost bar refilling stopped two short of the end. Only the display was wrong: the refill itself was complete. The arrows now all light up and flash, as on a PS2; a division gave a result a tiny bit smaller than the PS2's. GitHub issue 17.

## 1.5.2 (November 15, 2026)

- **No more choppy sound when the PC cannot keep up**: when a race or the car selection was too heavy for the PC to draw every frame, the game kept its speed but its sound slowed down to the frames drawn. It sounded choppy, and below half speed it broke up. The sound now keeps real time. GitHub issue 14.
- **Less work for the graphics card at high quality**: at 16 samples a pixel the graphics card shades fewer hidden surfaces, prepares textures while it updates palettes instead of waiting for them, draws the speed blur in far fewer separate steps, and no longer starts a whole drawing step for a single shape when its work queue fills up. About 11% less graphics card time a frame. The picture is the same, pixel for pixel.

## 1.5.1 (November 14, 2026)

- **Less work for the graphics card**: after each frame, the game no longer copies the graphics memory back from the card when nothing reads it: about 16% less graphics card time a frame at the default quality on NVIDIA cards.
- **Faster on AMD and Intel graphics**: the game prepares the next frame while the graphics card finishes the current one, instead of waiting for it: about 6% faster on a small integrated chip, and up to a quarter faster at 16 samples a pixel. The picture is not shown any later.

## 1.5.0 (November 13, 2026)

- **Faster installation and updates**: the game's code is now translated once instead of almost twice, so there is half as much to compile and the game file is a third smaller. The installer no longer builds test programs players never use (about 20 minutes saved on a first installation) and skips graphics routines the game already has in a faster form. This update translates and builds the whole game again, once.
- **Smoother loading on hard disks**: the game reads the disc image ahead of what it asks for, so music, the track being driven and files being loaded wait less for the disk.
- The game uses a little less processor time: about 6% less in a race.
- Save states made with this version cannot be loaded by older versions; older save states still load.

## 1.4.0 (November 13, 2026)

- **AMD graphics cards no longer crash at start**: on Radeon cards the game closed about a second after starting, when it drew its first textured picture (AMD's shader compiler crashed on one of the graphics shaders; the graphics library now avoids it). GitHub issue 13.
- **Adaptive resolution**: when the graphics card cannot keep up, the picture steps down (4x, then 2x, then the PS2's resolution) and goes back up once the card has room, instead of the game slowing down. It is on for new installations. On an existing one, turn on "Adaptive resolution" in the launcher's settings or in the F1 menu, which says when the picture is lowered.
- **Fewer stutters on a first start**: at start-up the game now prepares only the graphics shaders it really uses, in a few seconds. It used to spend minutes of processor time on thousands it never uses, and still froze for a fifth of a second each time a race showed something new for the first time. This mattered on the first start and after a graphics driver update, and most on small processors.
- **Laptops with two graphics chips** (NVIDIA Optimus, AMD switchable graphics) now draw the window on the dedicated card, where the game already renders, instead of copying every frame to the integrated one.

## 1.3.0 (November 13, 2026)

- **No Visual Studio needed on Windows**: when no C++ compiler is installed, the launcher offers to download Microsoft's C++ Build Tools, CMake and Ninja into the game's folder (about 500 MB, 1.25 GB once unpacked) once you accept Microsoft's licence. Nothing is installed on the system and no administrator rights are needed; deleting the folder removes them. A Visual Studio you already have is still used.
- **Skip any video**: while a video plays, hold Start (or the key bound to it) for a second and it ends at once, the way it ends when you watch it to the end, including the Basic Training video the game shows once per profile and does not let you skip. One hold skips all three videos at start-up. Setting "Skip videos".
- **Button prompts for your controller**: the ✕ ○ □ △ and L1/R1 symbols become A B X Y and LB RB LT RT on Xbox and other gamepads, or the key you bound on the keyboard, and they change as soon as you use another device. Setting "Button prompts": Auto, PlayStation, Xbox or Keyboard (a PlayStation pad that shows up as an Xbox pad, through DSX for example, needs "PlayStation").
- **Brighter car lights**, optional: "Car lights" at 150 % or 200 % makes headlights and tail lights brighter, to see traffic sooner. It brightens every car, yours and the rivals' included. Off by default.
- **A new F1 menu** in the game's own font, art and sounds, usable with a gamepad: hold Select (or press the Guide button) to open it. It has a **Quit game** entry, which asks first and waits for a save in progress to finish before closing the game.
- **16:9 without stretching**: the window now always shows the picture in the shape the game draws. Switching "Picture shape" while playing no longer stretches the 4:3 view; the game draws 16:9 from its next start. New installations start in 16:9, in a 1280 × 720 window.
- Videos play with half the processor time they took.
- **Builds on PCs with less memory**: the installation no longer stops with "compiler is out of heap space". It compiles fewer files at once when the PC has little memory.
- **Free up disk space**: once the game is built, a small button in the launcher's Installation card deletes the files only building needs (about 12 GB). The game still plays, but the next update has to build the whole game again (30 to 90 minutes) instead of only what changed.
- Above 60 frames a second, the menus' animations keep the console's speed: the scrolling text of the World Tour pages no longer runs four times too fast at 240.

## 1.2.3 (November 11, 2026)

- **Browse no longer closes the launcher**: choosing the ISO, or a folder of saves, in the Browse window closed the launcher's window as soon as the choice was made.

## 1.2.2 (November 10, 2026)

- Linux: the launcher's window also builds with the Clang compiler (it fell back to the page).

## 1.2.1 (November 10, 2026)

- The launcher shows the red B again; only its icon in the taskbar and the title bar is grey.

## 1.2.0 (November 10, 2026)

- **The launcher has a window of its own**, drawn by the program itself instead of a page in Edge: same tabs, same settings, nothing to translate. It is the same on Windows, Linux and macOS. On Windows it is inside `BurnoutDominator.exe`; on Linux and macOS `BurnoutDominator.py` builds it the first time (about a minute) and after each update. If it cannot start, the launcher opens as a page like before.
- `BurnoutDominator.exe` now updates itself with the rest: after this update, the next start of the launcher opens the new window.

## 1.1.4 (November 10, 2026)

- **Sharper HUD and menus in high resolution**: the race display (speed, laps, positions, the names over the rivals) and the menus' text and art are now smooth at 2x and 4x instead of showing big square pixels. The setting is "Smooth HUD", on by default.
- **16:9 explained**: the game reads the screen shape when it starts. After changing "Picture shape" to or from 16:9, restart the game to get the wider view; a save state keeps the view it was saved with. "Stretch" fills the window with the 4:3 view.
- The launcher's icon is now a grey B, so it is not mistaken for the game, which keeps the red one.

## 1.1.3 (November 10, 2026)

- **A `save` folder**: in an installation made with `BurnoutDominator.exe`, your saves are now in the `save` folder next to it, one folder per profile (`save\Default`...). The saves you already have move there by themselves at the launcher's next start.
- The game's window and its executable carry the game's icon, and the window is titled "Burnout Dominator".

## 1.1.2 (November 10, 2026)

- **Browse buttons fixed**: the window to choose the ISO or a folder of saves opened behind the launcher, so nothing seemed to happen. It now opens in front of it.

## 1.1.1 (November 10, 2026)

- **Settings tab redone**: the settings are grouped by subject, with switches, sliders and choices, and a line that says what each one does. A change is saved at once. To change a key, press + and then the key.
- **Saves from elsewhere**: a new save profile can start with a copy of the saves in a folder you give, another installation's for example.
- The launcher's window opens at 1280 × 720 (16:9).
- Edge no longer offers to translate the launcher's window.

## 1.1.0 (November 10, 2026)

- **One file to install.** Download `BurnoutDominator.exe` (Windows) or `BurnoutDominator.py` (Linux, macOS) from the latest release, put it in an empty folder and start it. It downloads what it needs into that folder (on Windows a Python and a Git of its own) and everything stays there: the project, the game's files, the settings and the saves. The folder can be moved.
- **A new launcher**: a sober, dark window of its own, with tabs for the game, its console, the settings and updates.
- **Less to install first.** PowerShell 7 is no longer needed; on Windows only the C++ compiler (Visual Studio or its Build Tools) has to be there.
- **Updates without Git.** The launcher downloads the new version's files and the build only compiles what changed.

## 1.0.0 (November 10, 2026)

- **Launcher** (`Launcher.bat`): one window to choose the ISO, generate the code and build the game, pick a save profile, play, read the console and change the settings. No console window stays open while you play.
- **Save profiles**: each profile has its own memory card and save states. The saves you already have are the profile "Default".
- **Updates**: the launcher's Updates tab checks GitHub, shows what the new version brings and installs it.
- **Real 16:9**: with `aspect = 16:9` the game draws a true widescreen picture by itself, because the console now tells it that the screen is 16:9. The game reads it when it starts.
