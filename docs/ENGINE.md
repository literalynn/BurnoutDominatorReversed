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

What multiplies by neither changes with the frame rate: `src/burnout_frame_rate.cpp` and `src/burnout_steps.cpp` correct those (E021, E037).

## States and events

The current state is at `0x51B908`, the next at `0x51B90C`.

| Object | State | Prepare | Update |
|---|---|---|---|
| `0x4C1B38` | front end | | `0x206C08` |
| `0x4C1B70` | race, one player | `0x211B58` | `0x211DA8` |
| `0x4C1B84` | split screen | `0x214720` | `0x214968` |
| `0x4C1BA0` | not established | | `0x212180` |

In a race, `0x1D6CA0` picks the event's object from the round's mode number:

| Object | Modes | Event |
|---|---|---|
| `0x4C1BD0` | 1, 4 | not established |
| `0x4C1DF0` | 2, 13, 30 | a race |
| `0x4C2060` | 3, 14, 31 | a race |
| `0x4C26F0` | 11, 29 | Road Rage |
| `0x4C2A90` | 12 | Road Rage ("battle rage") |
| `0x4C2D00` | 9, 10, 28 | Burning Lap |
| `0x4C2F40` | 8, 15 | Eliminator |
| `0x4C3170` | 5 | not established |
| `0x4C36E0` | 32 to 35 | a race, four variants |

"A race" means that the event shows the Race titles; Maniac, Grand Prix and the challenges were not told apart. All of them share the base update `0x1C6440`.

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

A race view (`0x31B888`) draws, in order: lights `0x1C5650`, sky and environment maps `0x2F0440`, a first pass of the track `0x31A688`, traffic, race cars, a second pass `0x31ADF0` and a third `0x31B0D8`, effects `0x2E2DD8`, rivals' markers `0x2D87B8`, bloom `0x1AC968`, then the blur (E031).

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

Who selects the fourth state; the third kind of car (`0x1E9FDD0`, update `0x2F6380`); an entry function for the crash logic, which is spread over the event, the camera and the car (the wrecked flag is car + 0x2CE7); the world step's parts `0x2E1F50`, `0x2F3968` and `0x17A968`.
