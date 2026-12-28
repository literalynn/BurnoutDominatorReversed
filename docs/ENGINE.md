# The game's engine

A map of the game's own code, for whoever wants to read or change it. Addresses are those of the European version (SLES_546.27); `tools/versions.py` maps them to the other discs. The program has no symbols, so names here describe what a function does, except those in `CAPITALS`, which are the engine's own (see [Identifiers](#identifiers)). Everything comes from reading the code (December 28, 2026), checked by a second reading; what a run confirmed is in [FINDINGS.md](FINDINGS.md), under the row given.

## The frame

`0x21B3F8` is the main function: it sets up the game object `0x491540`, runs the boot (`0x207D08`) until it is over, then calls the frame function `0x208390` until the quit word `0x51B910` is set.

| Order | Function | Runs | What it does |
|---|---|---|---|
| 1 | `0x204290` | once a frame | file requests (queue `0x4922C0`, 24 entries) |
| 2 | `0x216A28`, `0x1E6C30`, `0x208FA8` | once | memory manager, 64-bit clock, pause and half rate |
| 3 | `0x1E68F8`, `0x1E6A20` | every step | step count `0x3C4C10`, then the game's clock and the world's |
| 4 | `0x215CE8`, `0x212580` | every step | pads, then each player's controls |
| 5 | `0x2091D8` | every step | the simulation step: the world (`0x317A98`), then the state's update (vtable +0x1C) |
| 6 | `0x209248` | once | sound, then both camera managers |
| 7 | `0x209338` | once | the governor: how many steps the next frame runs (E019) |
| 8 | `0x2093A0` | once | drawing (the state's vtable +0x24) |
| 9 | `0x2462F0`, `0x246390` | once | menus and in-game pages: Apt's update, then its drawing (E029), a call of `0x1E9CE0` for each shape and text (E038) |
| 10 | `0x1B5BE0` | once | shows the frame |

"Every step" is `0x51B944` times a frame: once, or more when frames come late. The simulation does not run while the pause menu is open, nor outside the running phase.

`0x51B950` is the phase: 1 first state, 4 loading, 5 running, 6 leaving a state, 7, 9 and 11 waiting for the next state, 8 and 10 restarting. `0x51B94C` is the phase wanted next.

## Time

Two clocks have the same layout (`+0` dt, `+8` steps, `+0x20` the step's time, `+0x24` seconds).

- `0x49159C`, the game's: its step `0x4915BC` is never slowed. The HUD, the race sound and the menus use it.
- `0x1D1CBC0`, the world's: its step `0x1D1CBE0` is dt divided by the slow motion's divisor (`0x1E6B48` sets it, `0x1E6B50` applies it). Cars, physics, traffic and most cameras use it.

What multiplies by neither changes with the frame rate: `src/burnout_frame_rate.cpp` and `src/burnout_steps.cpp` correct those (E021, E037, E040).

## States and events

The current state is at `0x51B908`, the next at `0x51B90C`.

| Object | State | Prepare | Update |
|---|---|---|---|
| `0x4C1B38` | front end | | `0x206C08` |
| `0x4C1B70` | race, one player | `0x211B58` | `0x211DA8` |
| `0x4C1B84` | split screen | `0x214720` | `0x214968` |
| `0x4C1BA0` | online play, unfinished: its prepare function does nothing, and nothing selects it | | `0x212180` |

`0x24AD80` launches an event. It reads the kind of game at `0x1CA70C0`: 0 World Tour, 1 one player, 2 split screen, 3 party play, 4 online, 5 car viewer (the last two lead nowhere). A builder for each kind (`0x24BF40`, `0x24AE58`, `0x24B290`, `0x24B7C0`) fills the rounds and gives the state. In World Tour and with one player, `0x1CA70C8` holds the event: 0 Race, 1 Burning Lap, 2 Time Attack, 3 Road Rage, 4 Maniac, 5 Domination, 6 Eliminator, 8 Grand Prix, 9 Near Miss, 10 Drift, 11 Burnout Challenge (0, 1 and 11 seen in runs, with their objects below). World Tour's 88 events are in `DATA/DIPRGDAT.BIN`: 21 Maniac, 14 Race, 14 Road Rage, 7 Grand Prix, 7 Eliminator, 7 Burnout Challenge, 6 Burning Lap, 6 Near Miss, 6 Drift. Texts are found by a hash of their name (`0x1DBEC8`) in `LANGUAGE/STRINGS`.

In a race, `0x1D6CA0` picks the event's object from the round's mode number:

| Object | Event | Modes: one player, split screen, party |
|---|---|---|
| `0x4C1BD0` | Race | 1, 4 |
| `0x4C1DF0` | Maniac | 2, 13, 30 |
| `0x4C2060` | Drift and Near Miss Challenges, told apart by the byte `0x4C24C0` (1: Near Miss); a cut mode, Domination | 3, 14, 31 |
| `0x4C26F0` | Road Rage | 11, -, 29 |
| `0x4C2A90` | Road Rage ("battle rage") | -, 12 |
| `0x4C2D00` | Burning Lap, Time Attack (10) | 9 and 10, -, 28 |
| `0x4C2F40` | Eliminator | 8, 15 |
| `0x4C36E0` | challenges: Oncoming, Near Miss, Drift, Burnout (word `0x4C390C`, 1 to 4) | 32 to 35; only 35, Burnout, is ever used |
| `0x4C3170` | a race against the clock, unused | 5 |
| `0x4C34A0` | a pursuit, unfinished and unused | |
| `0x4C3950` | probably the car viewer, unused | |

A Grand Prix is made of Race rounds with their own round manager: the state's second word is `0x508598` instead of `0x4D6A90`. All the events share the base update `0x1C6440`.

## The world's step

`0x317A98` runs, in order:

1. light by place on the track `0x2EFE68`, brightness and glow of each view `0x148FB0`, animated textures `0x302078`, track streaming `0x317E78` (it stops the world's clock while data is missing);
2. each car's update (vtable +0x14), the race order `0x2D8618`, traffic `0x30C330`, the props' tree `0x2FCD80`, the opening scenes of the signature shortcuts `0x2F3968` (the track's `Gamedata.bgd`), physics `0x26BD10`, then each car's section of the track `0x2FE070`;
3. effects between `0x2E2AC8` and `0x2E2BF0`: cars, loose bodies, traffic, contacts `0x2E9120`, roadside dust `0x1C3600`;
4. a map of what lies around each wrecked player `0x17A968`, from which the crash camera chooses its view, and the vehicles each player touched `0x2DF780`.

`0x2E1F50`, between traffic and props, swaps the player's car for another model; in a race it does nothing.

A car's kind is at +0x2D78: 0 a player, 1 an opponent, 2 a third kind (5 objects at `0x1E9FDD0`) that nothing creates or steps: probably the cars of an online game.

## Subsystems

| Part | Main object | Set up | Step | Drawing |
|---|---|---|---|---|
| World | `0x1D1CBC0` | `0x316A48`, `0x316DE8` | `0x317A98` | `0x31B888` |
| Cars | list at `0x1E879F8`, count `0x1E879EC` | | `0x2FE1A0`, called by each kind | `0x3185E0` |
| Players' cars | `0x1E87A30`, 2 of 0x39E0 bytes | `0x2FBFD0` | `0x2FC188` | |
| Opponents | `0x1E8EDF0`, 5 of 0x3660 bytes | `0x2CD410` | `0x2CD6A8`, driver `0x2CDDA8` | |
| Traffic | `0x1D22BA0` | `0x30F858`, `0x30B6F0` | `0x30C330` | `0x30FF40` |
| Physics | `0x1D5E2A0` | `0x3BDE50` | `0x26BD10` | |
| Boost | car + 0x2430 | `0x2DB080` | `0x2DB4A8`, gains `0x2DB8A8` | |
| Track, streamed | `0x1E86F30`, `0x1E871B0` | `0x303AD0` | `0x304C88` | `0x305060` |
| Cameras | `0x4BAA30`, `0x4BC920` | `0x14C818` | `0x14D098`; behind the car `0x169998` | |
| Graphics | `0x43E7C0` | `0x1B48F8`, `0x1B49B0` | | `0x1B5BE0` |
| HUD | `0x1C92068` | | `0x22B828` | `0x22BA68` |
| Sound | `0x1CB11C0` | `0x29D608` | `0x29DC60` | |
| Race sound | `0x1CB7B40` | `0x2A81A0` | `0x2A8668` | |
| Music | `0x1CEDB00` | `0x2C4040` | `0x2C3DB8` | |
| Menus (Apt) | `0x1CA5370` | `0x245C70`, pages `0x246468` | `0x2462F0` | `0x246390` |
| Profile | `0x55E470` | `0x2125C8` | | |

Physics bodies have their vtable at +0x214:

| Bodies | Where | Update |
|---|---|---|
| players | `0x1D8EA10`, 2 of 0x7CE0 bytes | `0x279CF0` |
| opponents | `0x1D9E3D0`, 5 of 0x2E80 | `0x254A48` |
| traffic | `0x1DACC50`, 48 of 0x3740 | `0x282A08` |
| props | `0x1E59C30`, 32 of 0x720 | `0x27B988` |

A race view (`0x31B888`) draws, in order: lights `0x1C5650`, sky and environment maps `0x2F0440`, a first pass of the track `0x31A688`, traffic, race cars, a second pass `0x31ADF0` and a third `0x31B0D8`, effects `0x2E2DD8`, then the passes of [The end of a picture](#the-end-of-a-picture) (E031).

## Crashes and takedowns

Every crash of a car goes through `0x2628F8`. `0x26CD90` first picks a handler for a contact from the two bodies, and `0x2521C8` answers whether one may wreck the other, from the table `0x421A40` (victim's class by row) or because the other weighs 4 t or more. A car then crashes when:

| Cause | Function | Condition |
|---|---|---|
| wall, scenery | `0x27C508` | a change of speed over 27.5 m/s x f, and the nose towards the wall (cosine over 0.707 x f) |
| on its roof | `0x27BE90` | tilted by more than 60 degrees, or on a surface that kills |
| another car, head-on | `0x26D520` | closing at over 150 mph: both crash |
| traffic | `0x26DE20` | closing at over 75 mph x f, or against a wall at the same time; lighter traffic is only knocked away ("checked") |
| a wreck, traffic hit by someone | `0x270D10`, `0x26E750` | a contact strong enough for its weight (`0x26FE08`) |
| a car that lands on it | `0x2732E8` | one of the two in the air, the contact from above |
| a ram in the side | `0x273130` | at 80 mph or more, 50 to 130 degrees between the two |
| an explosion | `0x281288`, `0x281630` | in reach of a player's crashbreaker |

f is the body's +0x14E8: 1 for a player (0.25 while boosting if car +0x24D6 is set), 1 for an opponent within about 40 m of a player, down to 0.03 at 80 m, 0.1 or 0.02 just after a player hit it. Bits of +0x12D3, set again at each step, protect a car: 1 and 4 from traffic, 3 from walls, 5 from cars and rolling over. A player has the last three for 2 s after coming back on the road and during a takedown's camera, an opponent for 0.4 s after it hit someone and whenever it is far from the players.

- **The crash.** `0x262AB0` gives it a group and a timer of 1.5 s; `0x27E6C0` wrecks the body (+0x1FF, the car's +0x2CE7) and `0x170C90` is the camera's state (`S_PCGENCRASH`). `0x27A5E8` chooses the slow motion's divisor, `0x1D1CBE8`: 3 while the boost button is held, 99 before an explosion, 1 otherwise. `0x261298` adds a second, twice at most, while the wreck still moves. `0x264228` counts down and ends it.
- **Aftertouch.** `0x27B1F0` allows it (slow motion only, or 2 s after an explosion), `0x27EAB0` pushes the wreck towards the stick and turns its speed by up to 0.4 degrees a step, less as time goes.
- **Takedowns.** At the start of a crash, `0x2F94F0` looks for who caused it: the last car that touched it less than 1.5 s before, the one that knocked the traffic it hit, a wreck it hit (type 3 with aftertouch, 4 without). `0x2F9948` keeps the takedown waiting, `0x2F8E68` confirms it 0.1 s later if its author still drives, `0x2FA550` awards it once a crash and `0x1C67C8` counts it, pays the boost and starts the camera (`0x146748`: divisor 3 for 2.5 s of 3.5). Road Rage takes a life there (`0x1CD328`).
- **Back on the road.** `0x2FC5A0` for a player, who starts from the last place on the route and goes forward until one is free (`0x2FEFC0`); `0x2CD888` for an opponent, three points further back. Both start again at 55 mph, with a second without traffic crashes.

## The end of a picture

After the third pass, a race view ends with, in order:

| Pass | Function | What it does |
|---|---|---|
| distance haze | `0x1A8CE8` | mixes in a colour by depth, which the console first copies into the scene's alpha (`0x1A8EC0`, then `0x1A9490`); the Accurate engine reads depth itself (E042); switch `0x43E819` |
| brightness | `0x1B59B0` | multiplies by the part of the track's brightness, not drawn when neutral |
| effects | `0x2E3058` | flashes, fades (`0x2EEB20`) and the takedown's tint (`0x2E3488`), all drawn by `0x1B50A8` |
| smoke, sparks | `0x2E3850` | 37 particle systems. While the player's car is a wreck (+0x2CE7), `0x2E36C0` draws them at a quarter of the size instead: `0x1C2520` shrinks depth, `0x1C2408` and `0x1C2470` put the result over the scene |
| markers, sun test | `0x2D87B8`, `0x2F0388` | |
| bloom | `0x1AC968` | what is brighter than white, spread, with trails above 100 mph (E040); it uses the depth buffer's memory, so nothing can read depth afterwards; drawn in whole passes here (E041); switch `0x43E818` |
| sun flare | `0x2F0408` | |
| one blur | `0x1C0178` or `0x1BA1E0` | towards a direction (impact, boost, camera moves), else from the centre, full from 45 mph, in whole passes here (E041); switch `0x43E81A` |

Then come the HUD and the menus, and `0x1B5BE0` ends the frame: a contrast pass, (colour - 3) x 141/128 (`0x1B5850`, switch `0x1CA7166`), then the copy to the display (`0x1B1C68`), the only pass with dithering: from 32 bits to 16, with one of four patterns in turn, unless the runner keeps all the colours. The scene is drawn at half range, 128 for white, and the copy doubles it.

GS memory in a race, in pages of 8 KB: the display `0` (640x512, 16 bits), the scene `0x50` (32 bits), depth `0xF0` (24 bits, the top byte holds textures), the kept glow `0x190`, the blurs' half-size picture `0x19D` to `0x1C4`, over the environment maps that the next view draws again.

## Drawing lists

RenderWare keeps what a frame draws in a list and has two, filled in turn. An entry is two words, a kind and its data.

- `0x336458(a0 = data, a1 = kind)` adds an entry. Kinds: 1 starts a VIF1 chain, 2 a GIF chain, 0x21 both (the GIF's textures wait for the VIF1 stream to let them pass), 0x40 and 0x41 a page flip, 0x4F calls a function, 0x7F goes on in another block, 0 does nothing.
- `0x3365D0`, called at the end of the drawing (`0x343200`), adds the frame's page flip.
- `0x336240` waits until the list before is over, then hands this one over. `0x337DE8` does so only if a frame ended since the last time; the frame function calls it after the simulation (row 7).
- `0x3355A0` runs the entries, called by the two above and by the DMA interrupts. It stops at a page flip, which `0x335B10`, the VBlank handler, does once the last one is `gp-0x7DD4` VBlanks old: 1 in a race, 2 in the menus.

So a frame's list was handed over by the next frame, and started once the list before it was on the screen: on a console, a press on the pad shows four frames later. `src/burnout_frame_rate.cpp` (`startFrame`) calls these functions at the start of each frame instead, and it shows at the next one (E039).

## Identifiers

The engine names things with twelve characters packed into 64 bits, in base 40: space, `-`, `/`, `0` to `9`, `A` to `Z`, `_`, the first character in the highest place. Decoded, they give original names:

- **Game flow** (table `0x41D838`): `MF_GAMESTATE`, `MFS_GMPAUSED`, `MFS_RESULTS_`, `MS_DBGMENUST`, `MFS_FRONTEND`, `MSMAINMENU__`, `MFS_GEVIDEOS`.
- **Camera** (table `0x40AAE0`): `S_PCINACTIVE`, `S_PCINGAME__`, `S_PCDEBUG___`, `S_PCGENCRASH`, `S_PCEDITOR__`, `S_PCTAKEDOWN`, `S_PCSIGNATTD`, `S_PCSIGNATSC`, `S_PCREVENGTD`, `S_PCRRAIWAVE`, `S_PCROLLINGS`.
- **Tracks** (table `0x422B40`): `US_S1_V1` to `AS_L2_V2`: a region (US, EU, AS), S or L and a number, then V1 or V2 (probably the direction).
- **Sounds**, built by the code that asks for them: `BOOSTGAIN` (near `0x2C1084`), `BOOSTPASSL` (`0x2B2384`), `IMPACTWORL` (`0x2BDCC0`), `GLASSDEBRI` (`0x2B17F8`), `CRASHSWEET` (`0x2A2AE0`), `TRUCK_HORN` (`0x2B3D98`) and about fifty more.

## Not established

What makes a place on the road free for a car that comes back (`0x2FEFC0`); how the crash camera picks its shots (`0x17B588`); takedown types 6 and 9; the word `0x534968`, which turns the contrast pass on; the level from 0 to 3 at `0x1F56F80`; what the pool of two bodies at `0x1D5E2A0` + 0xF45B0 is for. The sections on crashes and on the end of a picture were read, not run, except where a row of FINDINGS says so.
