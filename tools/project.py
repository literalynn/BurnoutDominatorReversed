#!/usr/bin/env python3
"""Portable, identity-locked build/generation workflow. Python 3.11+.

This script never treats a successful native build as proof of a playable port.
"""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys

import processes
import versions

ROOT = Path(__file__).resolve().parents[1]
AUGMENTER = ROOT / "tools" / "augment_function_map.py"
ISO_HINT = ("Drop the ISO on Installer.bat (Windows) or run: python tools/install.py --iso <ISO>. "
            "run --no-iso starts from the extracted files only (sector numbers differ from the disc).")


def work_root() -> Path:
    """Heavy local data (disc, analysis, generated C++, builds) may live outside
    the repository, e.g. when the checkout sits in a cloud-synced folder.
    Priority: BDR_WORK_DIR, then work.json (ignored by Git), then the checkout."""
    if os.environ.get("BDR_WORK_DIR"):
        return Path(os.environ["BDR_WORK_DIR"]).resolve()
    config = ROOT / "work.json"
    if config.is_file():
        return Path(json.loads(config.read_text(encoding="utf-8"))["work_dir"]).resolve()
    return ROOT


WORK = work_root()
LOCAL = WORK / "local"
GENERATED = WORK / "generated"
LOCK = versions.of_disc(LOCAL / "disc") or versions.VERSIONS[0]  # the version of the game in this work directory
VU_PROGRAMS = LOCAL / "vu-programs"  # VU1 programs recorded by `run --vu-capture`
VU_MANIFEST = ROOT / "data" / "vu_programs.manifest"
VU_SHIPPED = LOCAL / "vu-programs-shipped"  # the manifest's programs, taken from the extracted ELF
DEFAULT_PROFILE = "Default"
PROFILE_NAME = re.compile(r"[A-Za-z0-9][A-Za-z0-9 _-]{0,39}")


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for block in iter(lambda: f.read(1024 * 1024), b""):
            h.update(block)
    return h.hexdigest()


def write_json(path: Path, data) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def checked_elf() -> Path:
    elf = LOCAL / "disc" / LOCK["boot_path"]
    if not elf.is_file():
        raise RuntimeError("Extract the supplied ISO first: python tools/project.py extract --iso <path>")
    if elf.stat().st_size != LOCK["elf_size"] or sha256(elf) != LOCK["elf_sha256"]:
        raise RuntimeError(f"Wrong ELF build: {elf} is not the {LOCK['serial']} executable of project.json (SHA256)")
    return elf


def run(command: list[str], log_name: str, *, timeout: int | None = None, extra_env: dict | None = None) -> None:
    log = LOCAL / "logs" / log_name
    log.parent.mkdir(parents=True, exist_ok=True)
    # Windows environment names are case-insensitive; inherited duplicate
    # Path/PATH entries break MSBuild before the compiler is started.
    env = {key.upper(): value for key, value in os.environ.items()} if os.name == "nt" else os.environ.copy()
    if os.name == "nt":
        count = int(env.get("GIT_CONFIG_COUNT", "0"))
        env.update({"GIT_CONFIG_COUNT": str(count + 1), f"GIT_CONFIG_KEY_{count}": "core.longpaths", f"GIT_CONFIG_VALUE_{count}": "true"})
    env.update(extra_env or {})
    print("Running:", subprocess.list2cmdline(command), flush=True)
    with log.open("w", encoding="utf-8") as f:
        result = processes.run(command, cwd=ROOT, env=env, stdout=f, stderr=subprocess.STDOUT, timeout=timeout)
    print("Log:", log, flush=True)
    if result.returncode:
        # The console may not encode every byte of a French MSBuild log.
        sys.stdout.reconfigure(errors="replace")
        print(log.read_text(encoding="utf-8", errors="replace")[-12000:])
        raise RuntimeError(f"Command failed with exit code {result.returncode}")


def extract(args) -> None:
    from analyze_disc import run as inventory
    global LOCK
    LOCK = versions.of_iso(args.iso)
    if not LOCK:
        raise RuntimeError(f"{args.iso} is not a version of the game this project knows: {versions.names()}")
    metadata = inventory(args.iso, LOCAL, hash_iso=args.hash_iso, extract_all_disc=args.all)
    checked_elf()
    write_json(LOCAL / "paths.json", {"iso": str(args.iso.resolve()), "disc": str(LOCAL / "disc")})
    print(f"Extracted {len(metadata['binaries'])} binaries; inventoried {metadata['file_count']} files.")


def toml_string(value: str) -> str:
    return json.dumps(value, ensure_ascii=False)


def generate(args) -> None:
    elf = checked_elf()
    output = GENERATED
    if output.exists() and any(output.iterdir()):
        if not args.regenerate:
            raise RuntimeError("generated/ is nonempty. Use --regenerate to preserve it in local/backups/ before generating again.")
        backup = LOCAL / "backups" / ("generated-" + datetime.now(timezone.utc).strftime("%Y%m%d-%H%M%S-%f"))
        backup.parent.mkdir(parents=True, exist_ok=True)
        output.rename(backup)
    output.mkdir(parents=True, exist_ok=True)
    map_path = args.function_map.resolve() if args.function_map else None
    if map_path and not map_path.is_file():
        raise RuntimeError(f"Missing function map: {map_path}")
    if map_path and LOCK.get("moved"):
        text = versions.moved_map(LOCK, map_path.read_text(encoding="utf-8"))
        map_path = LOCAL / "analysis" / "ghidra" / f"functions.{LOCK['boot_path']}.csv"
        map_path.parent.mkdir(parents=True, exist_ok=True)
        map_path.write_text(text, encoding="utf-8")
    augmentation = None
    routed: list[str] = []
    if map_path and args.augment:
        # Ghidra misses code reached only through pointers (vtables, callbacks).
        # Written to the work directory, never next to a map kept in the checkout.
        augmented = LOCAL / "analysis" / "ghidra" / (map_path.stem + ".augmented.csv")
        augmented.parent.mkdir(parents=True, exist_ok=True)
        report = augmented.with_suffix(".json")
        run([sys.executable, str(AUGMENTER), str(elf), str(map_path),
             str(LOCAL / "analysis" / (LOCK["boot_path"] + ".json")), str(augmented), str(report)],
            "augment-function-map.log")
        details = json.loads(report.read_text(encoding="utf-8"))
        # Entry points inside a function: the recompiler gives that function a resume case for each.
        routed = details.get("routed", [])
        augmentation = {key: value for key, value in details.items() if key not in ("entries", "rejected", "routed")}
        augmentation["report"] = str(report)
        map_path = augmented
    cfg = LOCAL / "burnout.toml"
    cfg.parent.mkdir(parents=True, exist_ok=True)
    cfg.write_text(
        "# Literal guest translation: no forced success returns or skipped functions.\n[general]\n"
        f"input = {toml_string(elf.as_posix())}\n"
        f"ghidra_output = {toml_string(map_path.as_posix() if map_path else '')}\n"
        f"output = {toml_string(output.as_posix())}\n"
        "single_file_output = false\nlow_memory_mode = true\noutput_worker_threads = 1\n"
        "patch_syscalls = false\npatch_cop0 = false\npatch_cache = false\n"
        "stubs = []\nskip = []\n"
        f"entry_points = [{', '.join(toml_string(e) for e in ['entry@' + LOCK['entry']] + routed)}]\n",
        encoding="utf-8",
    )
    run([str(args.tool.resolve()), str(cfg)], "recompile.log")
    write_json(output / "generation.json", {
        "elf_sha256": LOCK["elf_sha256"], "ps2recomp_commit": LOCK["ps2recomp_commit"],
        "function_map": str(map_path) if map_path else None,
        "function_map_sha256": sha256(map_path) if map_path else None,
        "boundary_method": ("Ghidra export + pointer/gap entry points" if augmentation else "Ghidra export")
                           if map_path else "unverified native heuristics",
        "augmentation": augmentation,
        "augmenter_sha256": sha256(AUGMENTER) if augmentation else None,
        "tool_sha256": sha256(args.tool), "skip": [], "stubs": [],
        "patch_syscalls": False, "patch_cop0": False, "patch_cache": False,
        "playability": "unverified",
    })
    audit(args)


def audit(args) -> None:
    checked_elf()
    files = sorted(GENERATED.glob("*.cpp"))
    if not files:
        raise RuntimeError("No generated C++ to audit")
    addresses: set[int] = set()
    ranges = []
    blockers = []
    comments = re.compile(r"//\s*(?:Delay slot:\s*)?0x([0-9a-fA-F]+):\s*0x([0-9a-fA-F]+)")
    range_pattern = re.compile(r"// Address: 0x([0-9a-fA-F]+) - 0x([0-9a-fA-F]+)")
    for path in files:
        with path.open(encoding="utf-8", errors="replace") as f:
            for number, line in enumerate(f, 1):
                found = comments.search(line)
                if found:
                    addresses.add(int(found[1], 16))
                found = range_pattern.search(line)
                if found:
                    ranges.append({"start": int(found[1], 16), "end": int(found[2], 16), "source": path.name})
                if re.search(r"TODO_NAMED|Unsupported instruction|Unknown instruction|Unhandled .*instruction|Unhandled opcode|unimplemented instruction", line, re.IGNORECASE):
                    blockers.append({"source": path.name, "line": number, "text": line.strip()[:400]})
    report = json.loads((LOCAL / "analysis" / (LOCK["boot_path"] + ".json")).read_text(encoding="utf-8"))
    sections = []
    for section in report["code_sections"]:
        start, size = section["address"], section["size"]
        observed = sum(start <= address < start + size for address in addresses)
        sections.append({"name": section["name"], "address": start, "size": size,
                         "instruction_comments": observed, "aligned_words": size // 4,
                         "comment_coverage_percent": round(observed / (size // 4) * 100, 4) if size >= 4 else None})
    log = LOCAL / "logs" / "recompile.log"
    log_errors = []
    summary = {}
    if log.is_file():
        for line in log.read_text(encoding="utf-8", errors="replace").splitlines():
            if "[error]" in line:
                log_errors.append(line.strip())
            for field, pattern in [("reported_unhandled_instructions", r"Unhandled instructions: (\d+)"),
                                   ("reported_functions", r"Functions discovered: (\d+)"),
                                   ("reported_stubs", r"recompiled: \d+, stubs: (\d+)"),
                                   ("reported_skipped", r"stubs: \d+, skipped: (\d+)"),
                                   ("reported_warnings", r"Warnings: (\d+)"),
                                   ("reported_errors", r"Warnings: \d+, errors: (\d+)")]:
                found = re.search(pattern, line)
                if found:
                    summary[field] = int(found[1])
    write_json(LOCAL / "translation_audit.json", {
        "elf_sha256": LOCK["elf_sha256"], "cpp_files": len(files), "function_ranges": len(ranges),
        "unique_instruction_comment_addresses": len(addresses), "sections": sections,
        "possible_blockers": blockers, "recompiler_summary": summary,
        "recompiler_errors": log_errors, "ranges": ranges,
        "limitations": ["Counts are static output observations, not proof of semantic correctness or execution",
                        "Delay-slot and inline emission can omit instruction comments",
                        "SHF_EXECINSTR on .data does not establish that every data word is code",
                        "VU overlays and IOP modules are not EE C++ functions",
                        "Unknown indirect targets, runtime hardware behavior and playability remain separate checks"],
    })
    print(f"Generated {len(files)} C++ files, {len(ranges)} function ranges; {len(blockers)} unsupported/TODO markers; {len(log_errors)} reported errors.")


def configured_source(build_dir: Path) -> Path | None:
    """Source directory recorded in a build tree's CMakeCache.txt."""
    cache = build_dir / "CMakeCache.txt"
    if not cache.is_file():
        return None
    for line in cache.read_text(encoding="utf-8", errors="replace").splitlines():
        if line.startswith("CMAKE_HOME_DIRECTORY:"):
            return Path(line.partition("=")[2])
    return None


def foreign_build_tree(build_dir: Path) -> Path | None:
    """The other checkout a build tree was configured from (a moved checkout or a new clone)."""
    source = configured_source(build_dir)
    if source is None or os.path.normcase(os.path.abspath(source)) == os.path.normcase(os.path.abspath(ROOT)):
        return None
    return source


def follow_visual_studio_update(build_dir: Path) -> None:
    """CMake pins the Visual Studio instance version in the cache and refuses to
    regenerate the tree once Visual Studio updates itself in place."""
    cache = build_dir / "CMakeCache.txt"
    if not cache.is_file():
        return
    data = cache.read_bytes()
    entry = re.search(rb"^CMAKE_GENERATOR_INSTANCE:\w+=(.+),version=([^\r\n]+)", data, re.M)
    vswhere = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
    # An instance that is gone is left for CMake to report.
    if not entry or not Path(entry[1].decode()).is_dir() or not vswhere.is_file():
        return
    current = processes.run([str(vswhere), "-path", entry[1].decode(), "-property", "installationVersion"],
                             capture_output=True, text=True).stdout.strip()
    if re.fullmatch(r"[0-9.]+", current) and current.encode() != entry[2]:
        cache.write_bytes(data[:entry.start(2)] + current.encode() + data[entry.end(2):])
        print(f"Visual Studio was updated ({entry[2].decode()} -> {current}); build tree updated to match")


def default_cmake() -> str:
    """cmake on PATH, else the CMake the build tree was configured with (the
    installer uses the copy bundled with Visual Studio, not on PATH)."""
    if shutil.which("cmake"):
        return "cmake"
    cache = WORK / "build" / "CMakeCache.txt"
    if cache.is_file():
        for line in cache.read_text(encoding="utf-8", errors="replace").splitlines():
            if line.startswith("CMAKE_COMMAND:INTERNAL="):
                return line.split("=", 1)[1]
    return "cmake"


def shipped_vu_programs() -> Path | None:
    """The programs of data/vu_programs.manifest, read from the extracted ELF."""
    listing = VU_SHIPPED / "entries.txt"
    if not (LOCAL / "disc" / LOCK["boot_path"]).is_file():
        return None
    manifest = VU_SHIPPED / "programs.manifest"
    text = versions.moved_manifest(LOCK, VU_MANIFEST.read_text(encoding="utf-8"))
    # Expanded again only when the manifest changes: a new entries.txt recompiles them.
    if not listing.is_file() or not manifest.is_file() or manifest.read_text(encoding="utf-8") != text:
        VU_SHIPPED.mkdir(parents=True, exist_ok=True)
        manifest.write_text(text, encoding="utf-8")
        processes.run([sys.executable, str(ROOT / "tools" / "vu_program_manifest.py"), "expand",
                        "--manifest", str(manifest), "--game-root", str(LOCAL / "disc"),
                        "--output", str(VU_SHIPPED)], check=True)
    return VU_SHIPPED if listing.read_text().strip() else None


def configure(args) -> None:
    foreign = foreign_build_tree(args.build_dir)
    if foreign:
        # CMake refuses a cache made for another source directory, and every
        # object is rebuilt anyway since all source paths change.
        print(f"Build tree configured for {foreign}; configuring it again for {ROOT}")
        (args.build_dir / "CMakeCache.txt").unlink()
        shutil.rmtree(args.build_dir / "CMakeFiles", ignore_errors=True)
    command = [args.cmake, "-S", str(ROOT), "-B", str(args.build_dir.resolve()),
               "-DPS2X_BUILD_STUDIO=OFF", "-DPS2X_ENABLE_DEBUG_UI=OFF", "-DPS2X_BUILD_TEST=ON",
               "-DPS2X_IOP_BUILD_TESTS=ON", "-DPS2X_ENABLE_AGRESSIVE_LOGS=OFF",
               "-DPS2X_ENABLE_FFMPEG=" + ("OFF" if args.no_ffmpeg else "ON"),
               "-DCMAKE_BUILD_TYPE=Release", "-DBDR_BUILD_GAME=" + ("ON" if args.game else "OFF"),
               # LTO turns the link of ~49k generated functions into a very long
               # single step; keep it for distribution builds only.
               "-DPS2X_ENABLE_LTO=" + ("ON" if args.lto else "OFF"),
               "-DPS2X_SHOW_WINDOWS_CONSOLE=ON",
               # The interpreter that runs this script also runs the build's Python steps: a
               # portable installation has no other one.
               "-DPython3_EXECUTABLE=" + Path(sys.executable).as_posix()]
    # paraLLEl-GS (Vulkan) for the game; the CPU rasterizer stays as the
    # run-time fallback and for the tests.
    gs_backend = "PARALLEL_GS" if args.game and args.gs == "parallel" else "CPU"
    command.append("-DPS2X_GS_BACKEND=" + gs_backend)
    command.append("-DBDR_GENERATED_DIR=" + GENERATED.as_posix())
    # VU microprograms recorded by `run --vu-capture` are compiled to C++ with
    # the runtime (tools/compile_vu_programs.py); without them the VU
    # interpreter runs everything, about 20 times slower in a race. They come
    # from the game and stay local; without recordings, the shipped manifest
    # rebuilds the same programs from the user's own ELF.
    vu_programs = VU_PROGRAMS if (VU_PROGRAMS / "entries.txt").is_file() else shipped_vu_programs()
    command.append("-DPS2X_VU_PROGRAM_PROFILES=" + (vu_programs.as_posix() if vu_programs else ""))
    if os.name != "nt" and platform.machine().lower() in ("x86_64", "amd64"):
        # The runtime uses SSE4.1 intrinsics (_mm_extract_epi64...). MSVC accepts
        # them without flags; GCC and Clang need the target feature, as in
        # upstream's Linux CI.
        command += ["-DCMAKE_C_FLAGS=-msse4.1", "-DCMAKE_CXX_FLAGS=-msse4.1"]
    # Optional offline dependency cache: <work>/deps-src/<name>-src.
    deps = WORK / "deps-src"
    for name in ["elfio", "toml11", "fmt", "libdwarf", "rabbitizer", "nlohmann_json", "raylib", "parallel_gs"]:
        if (deps / f"{name}-src").is_dir():
            command.append(f"-DFETCHCONTENT_SOURCE_DIR_{name.upper()}={(deps / f'{name}-src').as_posix()}")
    if args.generator:
        command += ["-G", args.generator]
    if args.arch:
        command += ["-A", args.arch]
    follow_visual_studio_update(args.build_dir)
    run(command, "configure.log")


def set_work_dir(args) -> None:
    target = args.path.resolve()
    target.mkdir(parents=True, exist_ok=True)
    write_json(ROOT / "work.json", {"work_dir": str(target)})
    print(f"Work directory: {target}")


def find_msbuild() -> str:
    vswhere = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
    if not vswhere.is_file():
        raise RuntimeError("vswhere.exe was not found: install Visual Studio with the C++ workload")
    # An instance left incomplete by an interrupted update is skipped by -latest, although its
    # MSBuild and compiler still work.
    for scope in ("-latest", "-all"):
        found = processes.run([str(vswhere), scope, "-products", "*", "-requires", "Microsoft.Component.MSBuild",
                                "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-find", "MSBuild/**/Bin/MSBuild.exe"],
                               capture_output=True, text=True).stdout.split("\n")
        if found[0].strip():
            return found[0].strip()
    raise RuntimeError("MSBuild.exe was not found in an installed Visual Studio instance")


def msbuild(build_dir: Path, target: str, jobs: int) -> None:
    projects = list(build_dir.rglob(target + ".vcxproj"))
    if len(projects) != 1:
        raise RuntimeError(f"Expected one Visual Studio project for {target}; found {len(projects)}. Run configure first.")
    # run() gives MSBuild an environment without Path/PATH duplicates, which stop it before the compiler starts.
    run([find_msbuild(), str(projects[0]), "/p:Configuration=Release", "/p:Platform=x64", "/p:MultiProcessorCompilation=true",
         f"/m:{jobs}", "/nr:false", "/verbosity:minimal"], "native-build-" + target + ".log",
        extra_env={"_CL_": (os.environ.get("_CL_", "") + f" /MP{jobs}").strip()})


TOOLS_AND_TESTS = ["ps2_recomp", "ps2_analyzer", "ps2x_tests", "ps2_iop_cpu_tests", "ps2_iop_emulator_tests", "ps2_iop_import_tests",
                   "ps2_iop_compatibility_tests", "ps2_iop_import_version_tests", "ps2_iso9660_tests", "ps2_spu2_tests",
                   "burnout_overrides_tests", "vu1_native_tests"]


def build(args) -> None:
    foreign = foreign_build_tree(args.build_dir)
    if foreign:
        # Building it would compile the other checkout's sources.
        raise RuntimeError(f"{args.build_dir} was configured for another checkout ({foreign}). "
                           "Run configure first (tools/install.py does it).")
    targets = args.target or (["ps2EntryRunner"] if args.game else TOOLS_AND_TESTS)
    cache = args.build_dir / "CMakeCache.txt"
    if os.name == "nt" and cache.is_file() and "CMAKE_GENERATOR:INTERNAL=Visual Studio" in cache.read_text(encoding="utf-8", errors="replace"):
        follow_visual_studio_update(args.build_dir)
        for target in targets:
            msbuild(args.build_dir.resolve(), target, min(args.jobs, 64))
        return
    command = [args.cmake, "--build", str(args.build_dir.resolve()), "--config", "Release", "--parallel", str(args.jobs), "--target"]
    command += targets
    run(command, "native-build.log")


def verified_iso() -> Path:
    paths = LOCAL / "paths.json"
    recorded = json.loads(paths.read_text(encoding="utf-8")).get("iso") if paths.is_file() else None
    iso = Path(recorded) if recorded else None
    if not iso or not iso.is_file():
        raise RuntimeError(f"Original ISO not found{f' at {iso}' if iso else ''}. " + ISO_HINT)
    stat = iso.stat()
    stamp = {"path": str(iso), "size": stat.st_size, "mtime_ns": stat.st_mtime_ns}
    # Same record as tools/install.py. Hashing 4.6 GB on every launch is slow:
    # reuse a verification of the same file.
    cache = LOCAL / "iso_verified.json"
    if cache.is_file() and json.loads(cache.read_text(encoding="utf-8")) == {**stamp, "sha256": LOCK["iso_sha256"]}:
        return iso
    if stat.st_size == LOCK["iso_size"]:
        print("Checking the ISO SHA256 (once per file, a few minutes)...", flush=True)
    if stat.st_size != LOCK["iso_size"] or sha256(iso) != LOCK["iso_sha256"]:
        raise RuntimeError(f"{iso} does not match the ISO size and SHA256 in project.json. " + ISO_HINT)
    write_json(cache, {**stamp, "sha256": LOCK["iso_sha256"]})
    return iso


def default_exe() -> Path:
    built = [candidate for candidate in (WORK / "build" / "ps2xRuntime" / "Release" / "burnout_dominator.exe",  # Visual Studio
                                         WORK / "build" / "ps2xRuntime" / "burnout_dominator.exe",  # Ninja
                                         WORK / "build" / "ps2xRuntime" / "burnout_dominator") if candidate.is_file()]
    if not built:
        raise RuntimeError("Game executable not found; build it with: project.py build --game")
    return max(built, key=lambda candidate: candidate.stat().st_mtime)


def settings_file() -> Path:
    """Player settings: next to Play.bat, or where the launcher of a portable installation says
    (the project's folder is replaced by updates there). The game writes the defaults on first launch."""
    return Path(os.environ["BDR_SETTINGS"]) if os.environ.get("BDR_SETTINGS") else ROOT / "settings.ini"


def profiles_root() -> Path | None:
    """Where a portable installation keeps its save profiles: <folder>/save, in sight next to the program.
    None in a Git checkout, whose saves are in the work directory."""
    portable = os.environ.get("BDR_PORTABLE")
    return Path(portable) / "save" if portable else None


def profile_dir(profile: str | None, local: Path | None = None, root: Path | None = None) -> Path:
    """A save profile's folder: its memory cards ("saves", "saves_slot1") and its save states ("states").
    <folder>/save/<profile> in a portable installation. In a Git checkout the default profile is
    <work>/local, where saves were before profiles existed, and the others <work>/local/profiles/<profile>."""
    name = profile or DEFAULT_PROFILE
    if not PROFILE_NAME.fullmatch(name):
        raise RuntimeError(f"Profile name {name!r}: use letters, digits, spaces, - and _ (40 at most)")
    local, root = local or LOCAL, root or profiles_root()
    if root:
        return root / name
    return local if name == DEFAULT_PROFILE else local / "profiles" / name


def save_dir(profile: str | None) -> Path:
    """The memory card folder of a save profile; the game keeps its save states next to it."""
    return profile_dir(profile) / "saves"


def quick_state(profile: str | None = None) -> Path:
    """The save state of F5 and F7. A state only fits the version of the game that saved it: each has its own."""
    return profile_dir(profile) / "states" / ("quick.bdrstate" if LOCK == versions.VERSIONS[0] else f"quick-{LOCK['serial']}.bdrstate")


def adopt_saves(local: Path | None = None, root: Path | None = None) -> None:
    """Move the saves of a portable installation made before version 1.1.3, which kept them in the work
    directory, to <folder>/save. Nothing is replaced: a folder that is already there stays."""
    local, root = local or LOCAL, root or profiles_root()
    if not root:
        return
    moves = [(local / part, root / DEFAULT_PROFILE / part) for part in ("saves", "saves_slot1", "states")]
    moves += [(folder, root / folder.name) for folder in sorted((local / "profiles").glob("*"))]
    for source, target in moves:
        if source.is_dir() and not target.exists():
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.move(str(source), str(target))


def launch(args) -> None:
    elf = checked_elf()
    exe = args.exe.resolve() if args.exe else default_exe()
    command = [str(exe), str(elf)]
    if not args.no_iso:
        command += ["--iso", str(verified_iso())]
    saves = save_dir(args.profile)
    saves.mkdir(parents=True, exist_ok=True)
    command += ["--disc", str(LOCAL / "disc"), "--save", str(saves)]
    command += ["--settings", str(settings_file())]
    seconds = args.seconds or args.smoke_seconds
    if args.headless or args.smoke_seconds:
        command.append("--headless")
    if seconds:
        command += ["--seconds", str(seconds)]
    if args.status_ms:
        command += ["--status-ms", str(args.status_ms)]
    if args.dump_frames:
        command += ["--dump-frames", str(args.dump_frames.resolve()), "--dump-every-ms", str(args.dump_every_ms)]
    if args.trace_calls:
        command += ["--trace-calls", args.trace_calls]
    if args.trace_watch:
        command += ["--trace-watch", args.trace_watch]
    command += ["--state", str((args.state or quick_state(args.profile)).resolve())]
    if args.load_state:
        command += ["--load-state", str(args.load_state.resolve())]
    if args.save_state_at:
        command += ["--save-state-at", str(args.save_state_at)]
    log = LOCAL / "logs" / (args.log or ("smoke.log" if "--headless" in command else "run.log"))
    log.parent.mkdir(parents=True, exist_ok=True)
    print("Running:", subprocess.list2cmdline(command), flush=True)
    env = None
    if args.vu_capture:
        # Records every VU1 program the game starts, for `configure` to compile.
        VU_PROGRAMS.mkdir(parents=True, exist_ok=True)
        env = dict(os.environ, PS2_VU_PROGRAM_PROFILE=str(VU_PROGRAMS))
    with log.open("w", encoding="utf-8") as f:
        if args.echo:
            # The launcher shows the game's output as it comes.
            with processes.start(command, cwd=WORK, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env,
                                  encoding="utf-8", errors="replace") as game:
                for line in game.stdout:
                    f.write(line)
                    print(line, end="", flush=True)
            code = game.returncode
        else:
            try:
                result = processes.run(command, cwd=WORK, stdout=f, stderr=subprocess.STDOUT, env=env,
                                        timeout=seconds + 60 if seconds else None)
                code = result.returncode
            except subprocess.TimeoutExpired:
                code = "host-timeout"
    if not args.echo:
        tail = log.read_text(encoding="utf-8", errors="replace").splitlines()[-args.tail:]
        print("\n".join(tail))
    print(f"Log: {log}\nExit code: {code}")
    if code not in (0, 124):
        raise RuntimeError(f"Game exited with {code} (124 = time limit, 3 = missing function)")


def hex_list(text: str) -> str:
    """Comma-separated hexadecimal guest addresses, passed to the runner as given."""
    try:
        for item in text.split(","):
            int(item, 16)
    except ValueError:
        raise argparse.ArgumentTypeError(f"expected comma-separated hex addresses (0x1E5020,0x1E3910), got {text!r}") from None
    return text


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="action", required=True)
    p = sub.add_parser("workdir", help="Store local data outside the checkout (writes work.json)")
    p.add_argument("path", type=Path)
    p.set_defaults(func=set_work_dir)
    p = sub.add_parser("extract")
    p.add_argument("--iso", required=True, type=Path)
    p.add_argument("--all", action="store_true", help="Extract all disc files for runtime path opens")
    p.add_argument("--hash-iso", action="store_true")
    p.set_defaults(func=extract)
    p = sub.add_parser("generate")
    p.add_argument("--tool", required=True, type=Path)
    p.add_argument("--function-map", type=Path)
    p.add_argument("--augment", action="store_true",
                   help="Add pointer/gap entry points missing from the map (tools/augment_function_map.py)")
    p.add_argument("--regenerate", action="store_true")
    p.set_defaults(func=generate)
    p = sub.add_parser("audit")
    p.set_defaults(func=audit)
    for name, function in [("configure", configure), ("build", build)]:
        p = sub.add_parser(name)
        p.add_argument("--cmake", default=default_cmake())
        p.add_argument("--build-dir", default=WORK / "build", type=Path)
        p.add_argument("--game", action="store_true")
        if name == "configure":
            p.add_argument("--generator")
            p.add_argument("--arch")
            p.add_argument("--no-ffmpeg", action="store_true", help="Diagnostic build only; video becomes stub frames")
            p.add_argument("--lto", action="store_true", help="Whole-program optimization (slow link; distribution builds)")
            p.add_argument("--gs", choices=["parallel", "cpu"], default="parallel",
                           help="GS backend of the game: paraLLEl-GS on Vulkan (default) or the CPU rasterizer")
        else:
            p.add_argument("--jobs", default=4, type=int)
            p.add_argument("--target", action="append",
                           help="Build only this CMake target (repeatable); default: the game, or the tools and every test")
        p.set_defaults(func=function)
    p = sub.add_parser("run")
    p.add_argument("--exe", type=Path, help="Defaults to the game executable in <work>/build")
    p.add_argument("--headless", action="store_true", help="No window, audio device or presentation loop")
    p.add_argument("--no-iso", action="store_true",
                   help="Serve disc sectors from a virtual image of the extracted files instead of the original ISO")
    p.add_argument("--seconds", default=0, type=int, help="Stop after N seconds (exit code 124)")
    p.add_argument("--smoke-seconds", default=0, type=int, help="Same as --headless --seconds N")
    p.add_argument("--status-ms", default=0, type=int, help="Print a scheduler/IOP status line every N ms")
    p.add_argument("--dump-frames", type=Path, help="Save the presented GS frame as PNG periodically")
    p.add_argument("--dump-every-ms", default=1000, type=int)
    p.add_argument("--log", help="Log file name under <work>/local/logs")
    p.add_argument("--tail", default=40, type=int, help="Log lines printed after the run")
    p.add_argument("--trace-calls", type=hex_list, help="Log calls and returns of these guest functions (0xADDR,...)")
    p.add_argument("--trace-watch", type=hex_list, help="32-bit guest words printed with each trace line (0xADDR,...)")
    p.add_argument("--profile", help="Save profile: its own memory card and save states, under "
                                     "<work>/local/profiles/<name> (default: <work>/local/saves), "
                                     "or <folder>/save/<name> in a portable installation")
    p.add_argument("--echo", action="store_true", help="Print the game's output as it comes, not the log's tail")
    p.add_argument("--state", type=Path,
                   help="Save state slot: F5 saves it, F7 loads it (default <work>/local/states/quick.bdrstate)")
    p.add_argument("--load-state", type=Path, nargs="?", const=quick_state(),
                   help="Restore this save state before the game runs (default: the quick slot)")
    p.add_argument("--save-state-at", type=int, default=0, metavar="VSYNC",
                   help="Save to the --state slot once this VSync is reached")
    p.add_argument("--vu-capture", action="store_true",
                   help="Record the VU1 programs the game runs into <work>/local/vu-programs; "
                        "configure and build then compile them")
    p.set_defaults(func=launch)
    args = parser.parse_args()
    try:
        args.func(args)
        return 0
    except (RuntimeError, OSError, ValueError, subprocess.TimeoutExpired) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
