# Project data

`functions.ee.csv`: function map of the PAL ELF `SLES_546.27` (SHA256 in `project.json`). Each line gives a Ghidra-generated name (`FUN_…`, `entry_…`, `caseD_…`), a start address, an end address and a size. It contains no game bytes.

Provenance: analysis of `SLES_546.27` by Ghidra 12.1.4 with the Emotion Engine Reloaded 2.1.38 extension (processor `r5900:LE:32:default`; archives and hashes in `tools/ghidra/docs/toolchain.json`), exported by the upstream script `ps2xRecomp/tools/ghidra/ExportPS2Functions.java` (method: `ps2xAnalyzer/Readme.md`, section "Ghidra Integration"). Only the `.text` records (`0x00100000` to `0x003BEB28`) are kept: 48,969 lines, i.e. 8,860 functions and 40,109 resume labels. The 65 records outside `.text` are dropped (`docs/FINDINGS.md`, E003 and E004).

`tools/install.py` uses it in place, unless the work directory contains `local/analysis/ghidra/functions.ee.csv` (a newer export); `--function-map` picks another map. `project.py generate --augment` writes the map completed by `tools/augment_function_map.py` into `local/analysis/ghidra/` of the work directory, never here.

To redo it: analyse `SLES_546.27` in Ghidra with these versions, run `ExportPS2Functions.java`, keep the lines whose start address is in `.text` and save the result as `functions.ee.csv`. `tools/ghidra/README.md` describes the pseudocode export and the project's analysis scripts, not this map.

SHA256: `449eb932a36f348a6e032e023c8dd1b1f5a3996e0e5129ddbf12773df8011138`

## vu_programs.manifest

Where the game's VU0 and VU1 microprograms sit in `SLES_546.27`, for `tools/compile_vu_programs.py`. Each `image` line gives the entry points of one recorded code image, an FNV-1a 64-bit checksum over all the code it is rebuilt from, and the unit; each `run` line a range of instruction pairs and its offset in the ELF. It contains no game bytes, and a single checksum per image gives none of them away (`tools/vu_program_manifest.py`).

`project.py configure` uses it when the work directory has no recordings (`local/vu-programs/`): it rebuilds the code images from the extracted ELF into `local/vu-programs-shipped/`, and the runtime compiles them. Without them the VU interpreter runs everything, about 20 times slower in a race.

Provenance: 29 code images recorded with `project.py run --vu-capture` in the menus and in races (25 once identical ones are merged), then `python tools/vu_program_manifest.py make --output data/vu_programs.manifest --game-root <work>/local/disc --game <work>/local/disc/SLES_546.27 --native-programs data/vu_native_programs.txt <work>/local/vu-programs`. `--native-programs` adds the code that only a register jump reaches, which the native translations below also need. The C++ compiled from its expansion is byte for byte the C++ compiled from the recordings.

SHA256 (LF line endings, as committed): `3047a73cf3fa8282705eec8c16d2422c5c8266db7a59d3f9ca2b85e839944458`

## vu_native_programs.txt

The VU1 microprograms that `tools/translate_vu_programs.py` translates to C++ (`docs/NATIVE_RENDERER.md`). Each line gives a name, the MSCAL address that starts the program, the range of code bytes the translation is made from and their FNV-1a 64-bit checksum. It contains no game bytes: the build takes the code from the recorded or shipped code images whose bytes in that range have the checksum, and the C++ it writes stays in the build tree.

Provenance: `python tools/translate_vu_programs.py --describe sky_dome <work>/local/vu-programs/vu1-d1f5b3863340b9ec.code 0` prints the line of the sky dome program; the image rebuilt from `vu_programs.manifest` gives the same translation.

SHA256 (LF line endings, as committed): `c0dc25dc8776bbda22608cef278417cd8674e42f15d4757dd065d0c9c233fa30`

## clang.profdata

How often each part of the game's code ran in recorded scenes, for clang-cl: `cmake/ClangRelease.cmake` gives it to the compiler, which optimizes what runs most for speed and the rest for size. It holds names, checksums and counters of the C++ functions (the runtime's, and the translated ones, whose names are addresses), no game bytes. A function that changed since the recording is compiled without it, so it needs no update with each change; the game works the same without it, about 14% slower in a race. Clang names what is in an anonymous namespace after its source's path, so those functions are compiled without it in another folder than the one it was recorded in: 1 to 2% of a race's time.

Provenance: the game built with `-DBDR_CLANG_PROFILE=RECORD` by the Clang that `tools/portable_toolchain.py` pins (from Microsoft's whole package: the players' download has neither the profile library nor `llvm-profdata`), run without a window from thirteen deterministic starts (`BDR_DETERMINISTIC=1`, `BDR_STOP_AT_VSYNC`, one `LLVM_PROFILE_FILE` each): three races (one in 16:9) and a crash, a race's end, the car choice, a loading, the start-up with its videos, a race with 16 samples, a race (at 1 and at 4 samples) and the car choice with `renderer = fast`, and a race at 1,000 frames a second. Then `llvm-profdata merge --sparse`, which leaves out what never ran.

SHA256: `5b2e60ca75a1d449b2145ce68f8f6eb00c06bef38f8ac4f87f69da5bf47fb390`
