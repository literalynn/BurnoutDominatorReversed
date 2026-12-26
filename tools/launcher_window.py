"""The launcher's own window (tools/launcher/) for a Git copy on Windows. A portable installation comes with it
(BurnoutDominator.exe); here it is built with the game's compiler, in the background, and opens from the next start.
Until then, and wherever it cannot be built or opened, the launcher is a page.

    python tools/launcher_window.py      builds it now into <work>/launcher; the log is <work>/local/logs/launcher-window.log
"""
from __future__ import annotations

import ctypes
import os
from pathlib import Path
import shutil
import sys

from launcher_paths import PORTABLE, ROOT
from launcher_updates import replace_exe
import processes

NAME = "BurnoutDominator.exe"
SOURCES = ("tools/launcher/*", "tools/portable/BurnoutDominator.*", "ps2xRuntime/src/lib/host_settings.cpp",
           "ps2xRuntime/include/runtime/host_settings.h")
RESTART = 3  # the window's exit code when an update changed its program


def program(work: Path) -> Path:
    return work / "launcher" / NAME


def outdated(work: Path) -> bool:
    """This copy wants a window, and has none or one older than its sources."""
    if os.name != "nt" or PORTABLE:
        return False
    built = program(work)
    return not built.is_file() or built.stat().st_mtime < max(
        file.stat().st_mtime for pattern in SOURCES for file in ROOT.glob(pattern))


def show(work: Path) -> bool:
    """Opens the window and waits until it closes; False when there is none, or when it could not open."""
    code = RESTART if os.name == "nt" and not PORTABLE and program(work).is_file() else None
    while code == RESTART:
        code = processes.run([str(program(work)), "--python", sys.executable, "--script", str(ROOT / "tools" / "launcher.py")]).returncode
    return code == 0


def build(work: Path) -> None:
    import install  # not at the top: the launcher only needs this in the program that builds
    import portable_toolchain
    import project

    tree = work / "launcher-build"
    if project.configured_source(tree) not in (None, ROOT / "tools" / "launcher"):
        shutil.rmtree(tree, ignore_errors=True)  # another copy of the project made it, and CMake refuses it
    tools = install.check_prerequisites(work, tree, 0)
    if tools["fresh"]:
        shutil.rmtree(tree, ignore_errors=True)  # made with another compiler
    environment = portable_toolchain.environment(tools["portable"], os.environ.get("PATH", "")) if tools["portable"] else {}
    options = [{"--generator": "-G", "--arch": "-A"}.get(option, option) for option in tools["generator"]]
    # raylib as the game's build already has it, instead of one more download
    raylib = next((folder for folder in (work / "deps-src" / "raylib-src", work / "build" / "_deps" / "raylib-src")
                   if (folder / "CMakeLists.txt").is_file()), None)
    if raylib:
        options.append(f"-DFETCHCONTENT_SOURCE_DIR_RAYLIB={raylib.as_posix()}")
    for command in ([tools["cmake"], "-S", str(ROOT / "tools" / "launcher"), "-B", str(tree), "-DCMAKE_BUILD_TYPE=Release", *options],
                    [tools["cmake"], "--build", str(tree), "--config", "Release", "--parallel", "4"]):
        project.run(command, "launcher-window.log", extra_env=environment)
    built = next(file for file in (tree / "Release" / NAME, tree / NAME) if file.is_file())
    program(work).parent.mkdir(parents=True, exist_ok=True)
    replace_exe(built.read_bytes(), program(work))  # the window may be open


def main() -> int:
    import install
    if os.name == "nt":  # a player may start the game meanwhile: the compiler inherits this
        kernel32, below_normal = ctypes.windll.kernel32, 0x4000
        kernel32.SetPriorityClass(ctypes.c_void_p(kernel32.GetCurrentProcess()), below_normal)
    try:
        build(install.choose_work_dir(None, dict(os.environ), ROOT, Path.home())[0])
        return 0
    except (install.SetupError, RuntimeError, OSError) as error:
        print(error, file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
