# Burnout Dominator Reversed

Static recompilation of Burnout Dominator PS2 (PAL, SLES_546.27, SHA256 locked in `project.json`) to native code with PS2Recomp. Windows first, Linux/macOS next. The owner writes in French: answer in French. The repository is public and entirely in English: README, docs, runner and installer messages, code, comments and commit messages. Contributor rules for humans are in `CONTRIBUTING.md`; keep them in line with the rules below.

## Layout

- Upstream PS2Recomp snapshot at the root (`ps2xRecomp`, `ps2xRuntime`, `ps2xIOP`, `ps2xTest`, ...), commit in `UPSTREAM.json`. Change it minimally and list every change in `docs/CHANGES.md`.
- Project code: `src/burnout_main.cpp` (runner), `src/burnout_overrides.cpp` (SDK bindings by address + ROM0 profile), `cmake/Burnout.cmake`, `tools/` (Python driver and analysis), `tests/python`, `tests/native`.
- State and evidence: `docs/STATUS.md`, `docs/BOOT.md` (boot sequence, IOP modules, run history), `docs/SDK_FUNCTIONS.md` (identified SDK functions), `docs/FINDINGS.md`.
- Game files, Ghidra output, generated C++ (~13.5k files) and builds are never committed. Two exceptions, without game bytes (provenance and SHA256 in `data/README.md`): `data/functions.ee.csv`, the Ghidra function map (generated names, addresses and sizes), shipped so that `tools/install.py` works without Ghidra; and `data/vu_programs.manifest` (offsets in the ELF and checksums), from which `project.py configure` rebuilds the VU programs to compile when the work directory has no recordings. They live in a work directory chosen by `BDR_WORK_DIR` or the ignored `work.json`, outside the checkout. Cloud sessions have no game files.

## Commands

```
python tools/launcher.py              # the players' launcher (Launcher.pyw in a Git copy on Windows): ISO, install, save profiles, play, settings, updates, console; in its window when there is one (tools/launcher_window.py builds it into <work>/launcher), else as a local page, tools/launcher.html
cmake -S tools/launcher -B build/launcher && cmake --build build/launcher --config Release   # the same launcher in a window of its own (raylib): BurnoutDominator.exe on Windows (with the first start's downloads), bdr_launcher elsewhere, which BurnoutDominator.py builds; it runs `--python <python> --script tools/launcher.py`
python tools/install.py --iso <ISO> [--download-compiler]   # one-command install (Installer.bat on Windows): extract, build tools, generate, build the game; without Visual Studio, --download-compiler puts MSVC, the Windows SDK pieces, CMake and Ninja in <work>/toolchain (tools/portable_toolchain.py)
python tools/project.py configure [--game] [--generator Ninja|"Visual Studio 18 2026" --arch x64] [--lto]
python tools/project.py build [--game] --jobs N
python tools/project.py generate --tool <ps2_recomp> --function-map <functions.ee.csv> --augment --regenerate
python tools/project.py run --headless --seconds 30 --status-ms 1000 --log runN.log --tail 120 [--no-iso] [--trace-calls 0xA,0xB] [--trace-watch 0xC]   # windowed runs read <repo>/settings.ini [--load-state [FILE]] [--save-state-at VSYNC]
python -m unittest discover -s tests/python
```

Without `--game`, `build` compiles the tools, the runtime and every test (no game files needed). Run `ps2x_tests` from the repository root (one test reads `ps2xRecomp` headers by relative path). Other test programs: `ps2_iop_{cpu,emulator,import,compatibility,import_version}_tests`, `ps2_iso9660_tests`, `burnout_overrides_tests`, `vu1_native_tests` (`BDR_VU_NATIVE_CAPTURES=<recorded starts>`). CI (`.github/workflows/build.yml`) runs them on GCC, Clang and MSVC.

`run` exit codes: 124 = time limit reached (an observation, not a pass), 3 = missing guest function, 1 = failure.

## Cloud sessions

The owner can upload at most 30 MB, never the ISO. On the PC with the disc, `python tools/cloud_bundle.py --iso <ISO>` writes `bdr-cloud.zip` (Desktop): ELF, SYSTEM.CNF, all `IOP/` files, ELF/IRX reports, the Ghidra map, previous run logs, the disc files read during the LOADING screen (`BOOT_FILES`) and as many small disc files as fit, with `bundle.json` as manifest. In the cloud: unzip it into a scratch directory `W`, then with `BDR_WORK_DIR=W`: `project.py configure --generator Ninja`, `build`, `generate --tool W/build/ps2xRecomp/ps2_recomp --function-map W/local/analysis/ghidra/functions.ee.csv --augment`, `configure --game`, `build --game`. Without the ISO, disc reads beyond the bundled files fail: debug the boot up to the first missing file, and say so.

To go further than whole files allow (music and movie streams are 100–200 MB), the owner records a run and bundles the sectors it read: `$env:BDR_TRACE_CDVD='1'; python tools/project.py run --headless --seconds 40 --log runN.log`, then `python tools/cloud_bundle.py --iso <ISO> --sectors-log <work>/local/logs/runN.log` (sectors in read order, plus the ISO9660 descriptors and directories, until the size limit; the trace stops after 20,000 reads). In the cloud, `python tools/sparse_iso.py W` writes `W/local/sparse.iso`, a sparse image of the original size; run the game with `--iso W/local/sparse.iso` (invoke `burnout_dominator` directly: `project.py run` checks the ISO's SHA256). Unrecorded sectors read as zeros: past the recorded run, results are not evidence.

## Rules

- Never make guest code return a fabricated success, skip a function or stub game code to get further. Bind an SDK function to a runtime handler only when its identity is established (RPC SID and function number, referenced strings or semaphore names, library version marker, matching arity) and the handler's ABI matches. Bind every IOP-facing entry point of a library together. Record the evidence in `docs/SDK_FUNCTIONS.md` and the expected handler in `tests/native/burnout_overrides_tests.cpp`.
- Upstream files are CRLF and `.gitattributes` does not normalize them: keep CRLF when editing them (read bytes, edit, write back with `\r\n`). Project files are LF.
- Editing `ps2xRuntime/include/ps2_runtime.h` forces a full rebuild of the generated code (about 10 minutes with 15 cores); prefer changes in `.cpp` files or in `src/`.
- The Windows release build compiles the runtime, the generated code and the tests with `/fp:fast` (`ps2xRuntime/cmake/ReleaseMode.cmake`): a C++ test for NaN is folded away and a comparison with a NaN is undefined. Clang gets `/fp:precise` and `-fdenormal-fp-math=dynamic` (without it, Clang turns an integer test for zero into a float comparison, which takes denormals for zeros under DAZ). Code that must give exact float bits uses intrinsics or integer code (`ps2xRuntime/include/ps2_float.h`), and a float instruction's semantics are checked against a console's results where some exist (`ps2xTest/src/ps2_float_hw_*.inc`, FINDINGS E024).
- Players install with one file, `BurnoutDominator.exe` or `.py` (`tools/portable/`), which downloads the latest release's `source.zip` into its own folder and sets `BDR_PORTABLE`: the work directory is then `<folder>/work`, the settings `<folder>/settings.ini` and the save profiles `<folder>/save/<profile>`. The launcher (`tools/launcher.py`) and everything it runs use Python's standard library only (the Windows file brings the embeddable Python, which has no Tk and no pip). Its window (`tools/launcher/`, C++) uses raylib, the game's library, and nothing else; it only draws: the logic stays in Python (`launcher.py` starts it, `launcher_app.py` holds the state and the commands, the other `launcher_*.py` one subject each), and its Settings page, like `launcher.html`'s, comes from `tools/launcher_settings.json`. The window and the page keep the same structure and look; colours, sizes and durations are in `tools/launcher/theme.h`. The launcher has no console on Windows, so a console program it starts would open one: everything it runs starts programs with `tools/processes.py` (a test checks it). An update replaces `BurnoutDominator.exe` with the release's (the running one becomes `BurnoutDominator.exe.old`).
- A change that players notice gets an entry in `CHANGELOG.md` under a new version heading (`## X.Y.Z (date)`, newest first, plain words): the launcher shows the new entries before an update and `.github/workflows/release.yml` publishes each version as a GitHub release with `BurnoutDominator.exe`, `BurnoutDominator.py` and `source.zip`: players only get what a version releases.
- Addresses in `local/analysis/SLES_546.27.strings.txt` are file offsets: VA = offset - 0x1000 + 0x100000 (segment 0), offset - 0x306000 + 0x408080 (segment 1).
- Ghidra pseudocode drops uncached reads (`| 0x20000000`) in libcdvd; check return values in the disassembly.
