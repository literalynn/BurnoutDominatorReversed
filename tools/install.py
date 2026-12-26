#!/usr/bin/env python3
"""One-command setup: check the prerequisites, verify and extract the disc,
build the tools, translate the game and build it. Finished steps are skipped
when the command is run again.

Usage: python tools/install.py --iso "<path to the original ISO>"
"""
from __future__ import annotations

import argparse
import contextlib
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import zipfile
import zlib

import portable_toolchain
import processes
import versions
from iso9660 import DiscError

ROOT = Path(__file__).resolve().parents[1]
PROJECT = ROOT / "tools" / "project.py"
AUGMENTER = ROOT / "tools" / "augment_function_map.py"
SHIPPED_MAP = ROOT / "data" / "functions.ee.csv"
MAP_RELATIVE = Path("analysis") / "ghidra" / "functions.ee.csv"
STATE_NAME = "install-state.json"
ISO_RECORD_NAME = "iso_verified.json"  # same record as project.verified_iso()
GENERATORS = {18: "Visual Studio 18 2026", 17: "Visual Studio 17 2022"}
GIB = 1024 ** 3
EXTRACTION_BYTES = 4_700_000_000  # every file of the disc
TRANSLATION_BYTES = GIB           # generated C++: about 13,500 files, 240 MB
BUILD_BYTES = 4 * GIB             # tools, runtime and game build tree: 3.4 GiB measured with Visual Studio (December 2026)
JOB_BYTES = 3 * GIB               # one compiler on the game's code (2.7 GB at most); CMake limits the VU programs'
CLANG_JOB_BYTES = 3 * GIB // 4    # Clang: 0.5 GB at most, for any file
# Inputs that project.py generate records in generation.json. The source map
# hash is kept in install-state.json: generation.json hashes the augmented map.
RECORDED_INPUTS = ("elf_sha256", "ps2recomp_commit", "tool_sha256", "augmenter_sha256")
CHANGE_LABELS = {
    "regenerate": "option --regenerate",
    "translation": "no complete translation",
    "augmentation": "translated without --augment",
    "elf_sha256": "game executable changed",
    "ps2recomp_commit": "new PS2Recomp version",
    "tool_sha256": "ps2_recomp recompiler changed",
    "augmenter_sha256": "tools/augment_function_map.py changed",
    "function_map_sha256": "function map changed",
}
BACKUP_NAME = re.compile(r"generated-\d{8}-\d{6}-\d{6}")  # project.py generate --regenerate


class SetupError(RuntimeError):
    pass


def say(message: str) -> None:
    print(f"\n==> {message}", flush=True)


def sha256(path: Path, progress: bool = False) -> str:
    digest = hashlib.sha256()
    total, done, shown = path.stat().st_size, 0, -1
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(8 * 1024 * 1024), b""):
            digest.update(block)
            done += len(block)
            if progress and done * 100 // total != shown:
                shown = done * 100 // total
                print(f"\r  {shown} %", end="", flush=True)
    if progress:
        print(flush=True)
    return digest.hexdigest()


def read_json(path: Path) -> dict:
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except json.JSONDecodeError as error:
        raise SetupError(f"{path} cannot be read ({error}). Fix or delete this file, then run again.") from None


def physical_memory() -> int | None:
    """The machine's memory in bytes, None when it cannot be read."""
    try:
        if os.name == "nt":
            import ctypes

            class Status(ctypes.Structure):
                _fields_ = [("dwLength", ctypes.c_ulong), ("dwMemoryLoad", ctypes.c_ulong)] + [
                    (name, ctypes.c_ulonglong) for name in ("ullTotalPhys", "ullAvailPhys", "ullTotalPageFile",
                                                            "ullAvailPageFile", "ullTotalVirtual", "ullAvailVirtual",
                                                            "ullAvailExtendedVirtual")]
            status = Status()
            status.dwLength = ctypes.sizeof(status)
            return status.ullTotalPhys if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(status)) else None
        return os.sysconf("SC_PAGE_SIZE") * os.sysconf("SC_PHYS_PAGES")
    except (AttributeError, OSError, ValueError):
        return None


def default_jobs(cpu_count: int | None, memory: int | None = None, each: int = JOB_BYTES) -> int:
    # project.py gives MSBuild at most 64 jobs. More jobs than the memory holds run out of it
    # ("compiler is out of heap space", GitHub issue 11).
    jobs = min(cpu_count or 4, 64)
    return max(1, min(jobs, memory // each)) if memory else jobs


# --- Work directory ---------------------------------------------------------

def choose_work_dir(requested: Path | None, environ: dict, root: Path, home: Path,
                    windows: bool = os.name == "nt") -> tuple[Path, bool]:
    """Return (work directory, whether work.json must be written).

    Same priority as project.work_root(): BDR_WORK_DIR, then work.json. Without
    either: C:\\bdr-work on Windows (the profile path may hold accents and the
    checkout may sit in a synced folder), ~/bdr-work elsewhere. The translated
    game is ~50,000 files.
    """
    if environ.get("BDR_WORK_DIR"):
        work, write = Path(environ["BDR_WORK_DIR"]).resolve(), False
        if requested and requested.resolve() != work:
            raise SetupError(f"BDR_WORK_DIR is already {work}; remove this variable or do not use --work-dir.")
    elif requested:
        work, write = requested.resolve(), True
    elif (root / "work.json").is_file():
        work, write = Path(read_json(root / "work.json")["work_dir"]).resolve(), False
    elif windows:
        # os.environ copies have upper-case keys on Windows.
        drive = next((value for key, value in environ.items() if key.upper() == "SYSTEMDRIVE" and value), "C:")
        work, write = Path(drive + "\\", "bdr-work"), True
    else:
        work, write = (home / "bdr-work").resolve(), True
    if windows and not str(work).isascii():
        raise SetupError(f"The work directory {work} contains accents or other special characters, "
                         "which MSBuild, CMake and Ninja handle badly. Choose a plain folder name, for example "
                         "--work-dir C:\\bdr-work")
    return work, write


# --- Prerequisites ----------------------------------------------------------

def find_visual_studio() -> tuple[int, Path] | None:
    vswhere = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
    if not vswhere.is_file():
        return None
    result = processes.run([str(vswhere), "-latest", "-products", "*", "-requires",
                             "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-format", "json", "-utf8"],
                            capture_output=True, text=True, encoding="utf-8")
    try:
        instances = json.loads(result.stdout or "[]")
    except json.JSONDecodeError:
        return None
    if not instances:
        return None
    return int(instances[0]["installationVersion"].split(".")[0]), Path(instances[0]["installationPath"])


def cache_entry(build_dir: Path, key: str) -> str | None:
    """Value of a CMakeCache.txt entry (KEY:TYPE=value), or None."""
    cache = build_dir / "CMakeCache.txt"
    if not cache.is_file():
        return None
    for line in cache.read_text(encoding="utf-8", errors="replace").splitlines():
        name, separator, value = line.partition("=")
        if separator and ":" in name and name.split(":", 1)[0] == key:
            return value
    return None


def foreign_source(build_dir: Path) -> Path | None:
    """The checkout a build tree was configured from, when it is not this one."""
    source = cache_entry(build_dir, "CMAKE_HOME_DIRECTORY")
    if not source or os.path.normcase(os.path.abspath(source)) == os.path.normcase(os.path.abspath(ROOT)):
        return None
    return Path(source)


def cached_cmake(build_dir: Path) -> str | None:
    """The CMake that configured the build tree, while it is still installed."""
    command = cache_entry(build_dir, "CMAKE_COMMAND")
    return command if command and Path(command).is_file() else None


def existing_parent(path: Path) -> Path:
    while not path.exists() and path.parent != path:
        path = path.parent
    return path


def required_space(disc_ready: bool, game_built: bool) -> int:
    """Free bytes the remaining steps need. A translation is always counted: an
    update can require a new one, and the previous one is kept as a backup."""
    return (0 if disc_ready else EXTRACTION_BYTES) + TRANSLATION_BYTES + (0 if game_built else BUILD_BYTES)


def choose_compiler(studio: bool, ready: bool, tree: bool, tree_portable: bool) -> tuple[bool, bool]:
    """(use the downloaded compiler, start the build tree over). Visual Studio when it is installed, as before;
    the downloaded one without it, or while a build tree made with it is there. A tree made with the other one
    is started over: CMake keeps a tree's generator and compiler."""
    portable = (tree_portable and ready) or not studio
    return portable, tree and (portable != tree_portable or (portable and not ready))


def check_prerequisites(work: Path, build_dir: Path, needed: int, download_compiler: bool = False) -> dict:
    """Return the CMake executable and generator options, or raise with what to install."""
    windows = os.name == "nt"
    problems = []
    compiler_missing = False
    if sys.version_info < (3, 11):
        problems.append("Python 3.11 or later: in a terminal, type  winget install Python.Python.3.12"
                        if windows else "Python 3.11 or later.")
    if not shutil.which("git"):
        problems.append("Git, which downloads the dependencies and the updates: in a terminal, type  "
                        "winget install Git.Git" if windows else "Git (Ubuntu: sudo apt install git).")
    toolchain = {"cmake": cached_cmake(build_dir), "generator": [], "path": [], "portable": None, "studio": None, "fresh": False}
    if windows:
        studio = find_visual_studio()
        studio = studio if studio and studio[0] in GENERATORS else None
        folder, ready = work / "toolchain", portable_toolchain.ready(work / "toolchain")
        made_by = cache_entry(build_dir, "CMAKE_COMMAND")  # the CMake that configured the build tree
        portable, toolchain["fresh"] = choose_compiler(bool(studio), ready, made_by is not None,
                                                       made_by is not None and folder.resolve() in Path(made_by).resolve().parents)
        if toolchain["fresh"]:
            toolchain["cmake"] = None
        if portable and (ready or download_compiler):
            toolchain.update(portable=folder, cmake=str(folder / "cmake" / "bin" / "cmake.exe"),
                             generator=["--generator", "Ninja"])
            needed += 0 if ready else portable_toolchain.DISK_BYTES
        elif portable:
            compiler_missing = True
        else:
            major, location = studio
            toolchain["studio"] = location
            if not toolchain["cmake"]:
                bundled = location / "Common7" / "IDE" / "CommonExtensions" / "Microsoft" / "CMake" / "CMake" / "bin" / "cmake.exe"
                toolchain["cmake"] = str(bundled) if bundled.is_file() else shutil.which("cmake")
                if not toolchain["cmake"]:
                    problems.append("CMake: tick \"C++ CMake tools for Windows\" in the Visual Studio Installer.")
            toolchain["generator"] = ["--generator", GENERATORS[major], "--arch", "x64"]
        needed += 0 if portable_toolchain.clang_ready(work / "clang") else portable_toolchain.CLANG_DISK_BYTES
    else:
        if not toolchain["cmake"]:
            toolchain["cmake"] = shutil.which("cmake")
            if not toolchain["cmake"]:
                problems.append("CMake 3.21+ (Ubuntu: sudo apt install cmake ninja-build).")
        if not any(shutil.which(c) for c in ("c++", "g++", "clang++")):
            problems.append("A C++20 compiler (Ubuntu: sudo apt install g++).")
        if shutil.which("ninja"):
            toolchain["generator"] = ["--generator", "Ninja"]
        if sys.platform.startswith("linux"):
            probe = processes.run(["pkg-config", "--exists", "libavcodec", "libavformat", "libswscale", "libswresample", "gl", "x11"],
                                   capture_output=True) if shutil.which("pkg-config") else None
            if probe is None or probe.returncode:
                problems.append("Development libraries (Ubuntu): sudo apt install pkg-config libgl-dev libx11-dev "
                                "libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libasound2-dev libsdl2-dev libavcodec-dev "
                                "libavformat-dev libavutil-dev libswresample-dev libswscale-dev")
    toolchain["new_generator"] = toolchain["generator"]  # a new build tree's
    if cache_entry(build_dir, "CMAKE_GENERATOR") and not toolchain["fresh"]:
        # An existing build tree keeps its generator; CMake rejects a different one.
        toolchain["generator"] = []
    free = shutil.disk_usage(existing_parent(work)).free
    if free < needed:
        problems.append(f"At least {needed / GIB:.0f} GB free for {work} "
                        f"({free / GIB:.1f} GB left). Free some space or choose another drive with --work-dir.")
    if problems or compiler_missing:
        listed = problems + [COMPILER_HINT.format(folder=work / "toolchain")] * compiler_missing
        error = SetupError("Missing:\n  - " + "\n  - ".join(listed)
                           + "\nInstall them, close and reopen the terminal, then run the same command again.")
        error.problems = problems  # for the launcher, which has no terminal to reopen
        error.compiler = compiler_missing  # the launcher offers the download itself
        raise error
    return toolchain


def use_clang(work: Path, build_dir: Path, toolchain: dict, env: dict[str, str]) -> bool:
    """Set `toolchain` and `env` to build with Clang and Ninja, downloaded the first time: the game takes a fifth of
    the time to build and runs faster. When they cannot be had, or do not work here, Microsoft's compiler builds it."""
    folder, made_by = work / "clang", cache_entry(build_dir, "CMAKE_CXX_COMPILER")
    same_tree = made_by is not None and Path(made_by) == folder / "bin" / "clang-cl.exe"
    try:
        if not portable_toolchain.clang_ready(folder):
            same_tree = False  # CMake would not see that the compiler changed
            say(f"Downloading Clang and Ninja into {folder} (about {portable_toolchain.CLANG_MB} MB)")
            if folder.exists():
                remove_inside(folder, work)
            portable_toolchain.download_clang(folder)
        # The C++ library and the Windows SDK are Microsoft's.
        microsoft = {} if toolchain["portable"] else portable_toolchain.studio_environment(toolchain["studio"])
        environment = portable_toolchain.clang_environment(folder, {**env, **microsoft})
        portable_toolchain.check_clang(folder, environment)
    except (OSError, ValueError, KeyError, TypeError, zipfile.BadZipFile, zlib.error) as error:
        say("Clang cannot be used: Microsoft's compiler builds the game, which takes longer")
        print(f"  {error}", flush=True)
        if made_by is not None and folder in Path(made_by).parents:
            toolchain.update(fresh=True, generator=toolchain["new_generator"])
        return False
    env.update(environment)
    # Starts over a tree of another compiler, or whose CMake or Microsoft half is gone.
    kept = same_tree and not toolchain["fresh"] and cached_cmake(build_dir) is not None
    toolchain.update(fresh=(build_dir / "CMakeCache.txt").is_file() and not kept, generator=["--generator", "Ninja"])
    return True


COMPILER_HINT = (f"The C++ compiler. Run the same command with --download-compiler to download Microsoft's C++ Build "
                 f"Tools, CMake and Ninja into {{folder}} (about {portable_toolchain.DOWNLOAD_MB} MB, nothing installed on "
                 "the system; you accept Microsoft's licence terms for the Build Tools, which the launcher and "
                 "Installer.bat show). Or install Visual Studio 2026 or 2022 (Community or Build Tools) with the "
                 "\"Desktop development with C++\" workload, from https://visualstudio.microsoft.com/downloads/")


def accept_licence(folder: Path) -> bool:
    """In a terminal: offer the download, with Microsoft's licence terms, and return the answer."""
    if not sys.stdin or not sys.stdin.isatty():
        return False
    try:
        terms = portable_toolchain.licence()
    except (OSError, ValueError, KeyError, StopIteration) as error:
        raise SetupError(f"Microsoft's servers could not be reached ({error}). Check the connection and run again.") from None
    print(f"\nNo C++ compiler was found. The installer can download Microsoft's C++ Build Tools, CMake and Ninja "
          f"into {folder} (about {portable_toolchain.DOWNLOAD_MB} MB). Nothing is installed on the system; "
          f"deleting the folder removes them.\nMicrosoft's licence terms: {terms}\n"
          "Or install Visual Studio 2026 or 2022 with \"Desktop development with C++\" yourself.", flush=True)
    return input("Accept the licence terms and download them? [y/N] ").strip().lower() in ("y", "yes")


# --- Disc -------------------------------------------------------------------

def disc_state(local: Path, lock: dict) -> str:
    """'ok', 'partial' (only executables extracted) or 'missing'."""
    elf = local / "disc" / lock["boot_path"]
    if (versions.of_disc(local / "disc") or {}).get("boot_path") != lock["boot_path"] or not elf.is_file() or elf.stat().st_size != lock["elf_size"] or sha256(elf) != lock["elf_sha256"]:
        return "missing"
    inventory = local / "disc_inventory.json"
    if not inventory.is_file() or read_json(inventory).get("disc_extraction") != "all files":
        return "partial"
    return "ok"


def forget_disc(local: Path, build_dir: Path, work: Path, lock: dict) -> None:
    """Before an extraction: one that stops half-way must not pass for whole, and another version's game and files go."""
    if versions.of_disc(local / "disc") not in (None, lock):
        say("Deleting the other version's game and files")
        for game in game_files(build_dir):
            game.unlink()  # first: a game that is running stops the installation here, with everything still in place
        (local / "disc_inventory.json").unlink(missing_ok=True)
        remove_inside(local / "disc", work)
    (local / "disc_inventory.json").unlink(missing_ok=True)


def recorded_iso(local: Path) -> Path | None:
    paths = local / "paths.json"
    recorded = read_json(paths).get("iso") if paths.is_file() else None
    return Path(recorded) if recorded else None


def iso_hint(windows: bool) -> str:
    if windows:
        return ("Choose it in the launcher (Launcher.pyw), drop it onto Installer.bat, or type  "
                'python tools\\install.py --iso "D:\\path\\to\\the game.iso"')
    return 'Give it with  python3 tools/install.py --iso "/path/to/the game.iso"'


def choose_iso(given: Path | None, recorded: Path | None, windows: bool) -> Path:
    """The ISO given now, else the one recorded by the last extraction. The game
    reads it at every launch, so the recorded one must still exist."""
    if given is None and recorded is None:
        raise SetupError("Give your Burnout Dominator ISO. " + iso_hint(windows))
    source = given or recorded
    if not source.is_file():
        if given is None:
            raise SetupError(f"The ISO recorded by the previous installation cannot be found: {source}\n"
                             "It was moved or deleted. " + iso_hint(windows))
        raise SetupError(f"ISO not found: {source}")
    return source.resolve()


def game_version(iso: Path | None, local: Path) -> dict:
    """The version of the game on this ISO; without one, the version installed before."""
    if not iso or not iso.is_file():  # choose_iso says so
        return versions.of_disc(local / "disc") or versions.VERSIONS[0]
    try:
        version = versions.of_iso(iso)
    except DiscError as error:
        raise SetupError(f"{iso} is not a PlayStation 2 disc image (ISO): {error}") from None
    if not version:
        raise SetupError(f"{iso} is not Burnout Dominator, or a version that is not supported yet. "
                         f"Supported: {versions.names()}.")
    return version


def iso_record(iso: Path, lock: dict) -> dict:
    stat = iso.stat()
    return {"path": str(iso), "size": stat.st_size, "mtime_ns": stat.st_mtime_ns, "sha256": lock["iso_sha256"]}


def verify_iso(iso: Path, local: Path, lock: dict) -> bool:
    """Check the ISO size and SHA256 against project.json. Return False when a
    check of the same file (path, size, modification time) is reused: hashing
    4.6 GB takes minutes. project.py run reads the same record."""
    record, cache = iso_record(iso, lock), local / ISO_RECORD_NAME
    if cache.is_file() and read_json(cache) == record:
        return False
    expected = (f"A 1:1 copy of the {lock['region']} disc ({lock['serial']}) is needed, the one described in project.json.")
    if record["size"] != lock["iso_size"]:
        raise SetupError(f"{iso} is not the expected ISO ({record['size']} bytes instead of {lock['iso_size']}). " + expected)
    say("Checking the ISO (only once, one to three minutes)")
    if sha256(iso, progress=True) != lock["iso_sha256"]:
        raise SetupError(f"{iso} is not the expected ISO (different SHA256 hash). " + expected)
    local.mkdir(parents=True, exist_ok=True)
    cache.write_text(json.dumps(record, indent=2) + "\n", encoding="utf-8")
    return True


# --- Translation ------------------------------------------------------------

def choose_function_map(local: Path, explicit: Path | None, shipped: Path) -> Path:
    """--function-map, else a map kept in the work directory (a newer Ghidra
    export), else the shipped one, used in place: project.py writes the
    augmented map into the work directory, never next to its source."""
    work_map = local / MAP_RELATIVE
    source = explicit.resolve() if explicit else work_map if work_map.is_file() else shipped
    if not source.is_file():
        raise SetupError(f"Function map not found: {source}. Update the repository (git pull) "
                         "or pass --function-map.")
    return source


def generation_inputs(lock: dict, recompiler: Path, map_path: Path, augmenter: Path = AUGMENTER) -> dict:
    return {"elf_sha256": lock["elf_sha256"], "ps2recomp_commit": lock["ps2recomp_commit"],
            "tool_sha256": sha256(recompiler), "augmenter_sha256": sha256(augmenter),
            "function_map_sha256": sha256(map_path) if not lock.get("moved") else
            hashlib.sha256(versions.moved_map(lock, map_path.read_text(encoding="utf-8")).encode()).hexdigest()}


def generation_changes(generated: Path, local: Path, current: dict) -> list[str]:
    """Why the game must be translated again (keys of CHANGE_LABELS); empty
    when generated/ is up to date.

    Values come from generation.json, else from install-state.json. A value
    neither holds (a translation made before it was recorded) is assumed
    unchanged once and remembered in install-state.json."""
    record = generated / "generation.json"
    if not record.is_file():
        return ["translation"]
    info = read_json(record)
    if not info.get("augmentation"):
        return ["augmentation"]
    state_path = local / STATE_NAME
    state = read_json(state_path) if state_path.is_file() else {}
    changes = []
    for key, value in current.items():
        known = info.get(key) if key in RECORDED_INPUTS and info.get(key) else state.get(key)
        if known is not None and known != value:
            changes.append(key)
    if not changes and state != current:
        write_state(local, current)
    return changes


def write_state(local: Path, inputs: dict) -> None:
    (local / STATE_NAME).write_text(json.dumps(inputs, indent=2) + "\n", encoding="utf-8")


def remove_inside(path: Path, work: Path) -> None:
    """shutil.rmtree limited to a real directory (not a link) inside the work directory."""
    resolved = path.resolve()
    if work.resolve() not in resolved.parents or resolved != path.parent.resolve() / path.name or not resolved.is_dir():
        raise SetupError(f"Deletion refused: {path} is not a folder inside the work directory {work}.")

    def writable(remove, name, _error):  # Git keeps its objects read-only (build/_deps/*/.git)
        os.chmod(name, stat.S_IWRITE)
        remove(name)
    shutil.rmtree(resolved, **{"onexc" if sys.version_info >= (3, 12) else "onerror": writable})


def prune_backups(backups: Path, work: Path, keep: int = 1) -> list[Path]:
    """Delete the translations project.py saved in local/backups/, except the newest `keep`."""
    if not backups.is_dir():
        return []
    saved = sorted(p for p in backups.iterdir() if p.is_dir() and BACKUP_NAME.fullmatch(p.name))
    removed = saved[:max(len(saved) - keep, 0)]
    for path in removed:
        remove_inside(path, work)
    return removed


# --- Build ------------------------------------------------------------------

def find_recompiler(build_dir: Path) -> Path | None:
    for candidate in (build_dir / "ps2xRecomp" / "Release" / "ps2_recomp.exe",
                      build_dir / "ps2xRecomp" / "ps2_recomp.exe",
                      build_dir / "ps2xRecomp" / "ps2_recomp"):
        if candidate.is_file():
            return candidate
    return None


def game_files(build_dir: Path) -> list[Path]:
    return [file for file in (build_dir / "ps2xRuntime" / "Release" / "burnout_dominator.exe",
                              build_dir / "ps2xRuntime" / "burnout_dominator.exe",  # Ninja
                              build_dir / "ps2xRuntime" / "burnout_dominator") if file.is_file()]


def find_game(build_dir: Path) -> Path | None:
    """The last one built: Visual Studio and Ninja put it in different folders."""
    return max(game_files(build_dir), key=lambda file: file.stat().st_mtime, default=None)


def remove_old_game(build_dir: Path) -> Path:
    """Delete the game another generator built, with its libraries (in use, it goes another time). Returns the one to play."""
    game = find_game(build_dir)
    for old in game_files(build_dir):
        if old != game:
            for file in (old, *old.parent.glob("*.dll")):
                with contextlib.suppress(OSError):
                    file.unlink()
    return game


def empty_build(work: Path) -> None:
    """Delete the build tree except the game and the libraries next to it: it stays playable."""
    build = work / "build"
    game = find_game(build)
    # The runner keeps saves in <work>/local/saves; mc0 and mc1 are the runtime's fallback memory cards, kept in case.
    keep = {game, game.parent / "mc0", game.parent / "mc1",
            *(p for p in game.parent.iterdir() if p.suffix.lower() in (".dll", ".dylib") or ".so" in p.suffixes)} if game else set()

    def prune(folder: Path) -> None:
        # CMakeCache.txt last: when this is interrupted, the next run sees the same tree and goes on.
        for entry in sorted(folder.iterdir(), key=lambda entry: entry.name == "CMakeCache.txt"):
            if entry in keep:
                continue
            if entry.is_symlink() or entry.is_file():
                entry.unlink()
            elif any(entry in path.parents for path in keep):
                prune(entry)
            else:
                remove_inside(entry, work)

    if build.is_dir():
        prune(build)


def purge(work: Path) -> None:
    """Free the space only building needs: the translated C++, the backups of earlier translations and the build
    tree, except the game. The next installation or update translates and builds it all again."""
    build = work / "build"
    before = shutil.disk_usage(existing_parent(work)).free
    for folder in (work / "generated", work / "local" / "backups"):
        if folder.is_dir():
            say(f"Deleting {folder}")
            remove_inside(folder, work)
    if build.is_dir():
        say(f"Deleting {build}, except the game and its libraries")
        empty_build(work)
    freed = max(shutil.disk_usage(existing_parent(work)).free - before, 0)
    say(f"{freed / GIB:.1f} GB freed. The game stays playable; the next update translates and builds it all again.")


def project(env: dict, *arguments: str) -> None:
    command = [sys.executable, str(PROJECT), *arguments]
    if processes.run(command, cwd=ROOT, env=env).returncode:
        step = " ".join([arguments[0]] + (["--game"] if "--game" in arguments else []))
        raise SetupError(f"Step failed: {step}. The full log is shown just above.")


def final_message(windows: bool) -> list[str]:
    if os.environ.get("BDR_PORTABLE"):
        launch = "To start the game: Play, in the launcher."
    elif windows:
        launch = "To start the game: Play in the launcher (Launcher.pyw), or double-click Play.bat."
    else:
        launch = "To start the game: python3 tools/launcher.py, or python3 tools/project.py run"
    return [launch, "Keep the ISO where it is: the game reads it at every launch."]


# --- Main -------------------------------------------------------------------

def setup(args: argparse.Namespace) -> int:
    windows = os.name == "nt"
    given = args.iso.strip().strip('"')
    iso = Path(given).resolve() if given else None
    work, write_config = choose_work_dir(args.work_dir, dict(os.environ), ROOT, Path.home(), windows)
    build_dir, local, generated = work / "build", work / "local", work / "generated"
    say(f"Work directory: {work}")
    lock = game_version(iso or recorded_iso(local), local)
    say(f"Version of the game: {lock['region']} ({lock['serial']})")
    disc = disc_state(local, lock)
    needed = required_space(disc == "ok", find_game(build_dir) is not None and (build_dir / "CMakeCache.txt").is_file())
    try:
        toolchain = check_prerequisites(work, build_dir, needed, args.download_compiler)
    except SetupError as error:
        if not getattr(error, "compiler", False) or error.problems or args.check or not accept_licence(work / "toolchain"):
            raise
        toolchain = check_prerequisites(work, build_dir, needed, download_compiler=True)
    if args.check:
        say("All prerequisites are present.")
        return 0
    work.mkdir(parents=True, exist_ok=True)
    if write_config:
        (ROOT / "work.json").write_text(json.dumps({"work_dir": str(work)}, indent=2) + "\n", encoding="utf-8")
    env = dict(os.environ)
    env["PATH"] = os.pathsep.join(toolchain["path"] + [env.get("PATH", "")])
    env["BDR_WORK_DIR"] = str(work)
    if toolchain["portable"]:
        folder = toolchain["portable"]
        if not portable_toolchain.ready(folder):
            say(f"Downloading Microsoft's C++ Build Tools, CMake and Ninja into {folder} "
                f"(about {portable_toolchain.DOWNLOAD_MB} MB, a few minutes)")
            if folder.exists():
                remove_inside(folder, work)  # an interrupted download
            try:
                portable_toolchain.download(folder, say=lambda text: print("  " + text, flush=True))
            except (OSError, ValueError, KeyError, StopIteration) as error:
                raise SetupError(f"The C++ Build Tools could not be downloaded: {error}\nRun the same command again "
                                 "to try again.") from None
        env.update(portable_toolchain.environment(folder, env["PATH"]))
    clang = windows and use_clang(work, build_dir, toolchain, env)
    if args.components:
        say("The system components are installed." if clang or not windows else "Clang is missing: try again later.")
        return 0 if clang or not windows else 1
    jobs = str(args.jobs or default_jobs(os.cpu_count(), physical_memory(), CLANG_JOB_BYTES if clang else JOB_BYTES))
    foreign = foreign_source(build_dir)
    if toolchain["fresh"] or foreign:
        # A tree of another folder too: the dependencies' own trees in it hold that folder's paths, which CMake refuses.
        if foreign:
            say(f"The existing build comes from another copy of the project ({foreign}): "
                "configuring again, then a full rebuild")
        else:
            say("The build was made with another C++ compiler: building everything again")
        empty_build(work)
        toolchain["generator"] = toolchain["generator"] or toolchain["new_generator"]
    cmake = ["--cmake", toolchain["cmake"]]

    known_iso = recorded_iso(local)
    source = choose_iso(iso, known_iso, windows)
    if not verify_iso(source, local, lock):
        say(f"ISO already checked: {source}")
    if disc != "ok":
        forget_disc(local, build_dir, work, lock)
        say("Extracting the disc (about 4.7 GB, a few minutes)")
        project(env, "extract", "--iso", str(source), "--all")
    elif source != known_iso:
        (local / "paths.json").write_text(json.dumps({"iso": str(source), "disc": str(local / "disc")}, indent=2) + "\n",
                                          encoding="utf-8")
        say(f"New ISO location recorded: {source}")
    else:
        say("Disc already extracted")

    map_path = choose_function_map(local, args.function_map, SHIPPED_MAP)
    recompiler = find_recompiler(build_dir)
    # Without a whole translation, a tree configured for the game stops at its missing sources: for the tools alone, then.
    if not recompiler or not (build_dir / "CMakeCache.txt").is_file() or not (generated / "generation.json").is_file():
        say("Configuring the tools (downloading dependencies)")
        project(env, "configure", *cmake, *toolchain["generator"])
        toolchain["generator"] = []
    # Always built: after an update, only the changed sources are compiled again. Only the
    # translator: the tests would compile the runtime once more, for a GS backend the game does not use.
    say("Building the translator (a few minutes the first time)" if not recompiler
        else "Updating the translator (only changed files are rebuilt)")
    project(env, "build", *cmake, "--target", "ps2_recomp", "--jobs", jobs)
    recompiler = find_recompiler(build_dir)
    if not recompiler:
        raise SetupError(f"ps2_recomp not found in {build_dir} after the build.")

    current = generation_inputs(lock, recompiler, map_path)
    changes = ["regenerate"] if args.regenerate else generation_changes(generated, local, current)
    if changes:
        say("Translating the game to C++ (a few minutes): " + ", ".join(CHANGE_LABELS[c] for c in changes))
        if generated.is_dir() and not (generated / "generation.json").is_file():
            say(f"Deleting an interrupted translation: {generated}")
            remove_inside(generated, work)
        prune_backups(local / "backups", work)
        regenerate = ["--regenerate"] if generated.is_dir() and any(generated.iterdir()) else []
        project(env, "generate", "--tool", str(recompiler), "--function-map", str(map_path), "--augment", *regenerate)
        write_state(local, current)
        prune_backups(local / "backups", work)
    else:
        say("Game code already translated")

    say("Building the game (2 to 15 minutes depending on the processor)" if clang else
        "Building the game (10 to 60 minutes depending on the processor)")
    project(env, "configure", "--game", *cmake, *toolchain["generator"])
    project(env, "build", "--game", *cmake, "--jobs", jobs)
    game = remove_old_game(build_dir)
    if toolchain["portable"]:
        # Visual Studio puts the C++ runtime in Windows; here the game and FFmpeg's DLLs find it next to them.
        for dll in portable_toolchain.runtime_dlls(toolchain["portable"]):
            shutil.copy2(dll, game.parent)
    say("Installation finished.")
    print("\n".join(final_message(windows)))
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--iso", default="", help="Original ISO (only needed the first time or after moving it)")
    parser.add_argument("--work-dir", type=Path,
                        help="Where extracted files, translated code and builds go (default C:\\bdr-work, ~/bdr-work)")
    parser.add_argument("--function-map", type=Path,
                        help="Ghidra function map (default: <work>/local/analysis/ghidra/functions.ee.csv "
                             "if present, else data/functions.ee.csv)")
    parser.add_argument("--jobs", type=int, help="Parallel compile jobs (default: processor count, as far as the memory goes)")
    parser.add_argument("--regenerate", action="store_true", help="Translate the game again even if nothing changed")
    parser.add_argument("--check", action="store_true", help="Only check the prerequisites")
    parser.add_argument("--components", action="store_true",
                        help="Only download what builds the game (Windows): Clang and Ninja, and with --download-compiler "
                             "Microsoft's C++ Build Tools")
    parser.add_argument("--download-compiler", action="store_true",
                        help="Windows without Visual Studio: download Microsoft's C++ Build Tools, CMake and Ninja into "
                             "<work>/toolchain, accepting Microsoft's licence terms for the Build Tools")
    parser.add_argument("--purge", action="store_true",
                        help="Delete the translated code and the build files to free disk space; the game stays playable "
                             "and the next update translates and builds it all again")
    args = parser.parse_args(argv)
    try:
        if args.purge:
            purge(choose_work_dir(args.work_dir, dict(os.environ), ROOT, Path.home())[0])
            return 0
        return setup(args)
    except KeyboardInterrupt:
        print("\nInstallation interrupted. Run the same command again to resume.", file=sys.stderr)
        return 130
    except SetupError as error:
        message = str(error)
    except subprocess.CalledProcessError as error:
        command = error.cmd if isinstance(error.cmd, str) else subprocess.list2cmdline([str(c) for c in error.cmd])
        message = f"The command {command} failed (code {error.returncode})."
    except json.JSONDecodeError as error:
        message = f"A JSON file cannot be read ({error}). Fix or delete this file, then run again."
    except KeyError as error:
        message = f"Entry {error} is missing from a configuration file (work.json, project.json or local/*.json)."
    except OSError as error:
        message = (f"Cannot access a file or folder: {error}\n"
                   "Check that the drive is connected, that there is space left and that the folder is not read-only.")
    except ValueError as error:
        message = f"Invalid value: {error}"
    print(f"\nERROR: {message}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
