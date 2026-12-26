"""The mods: a folder each in mods/, and those the launcher can download (launcher_mods.json).

    python tools/launcher_mods.py --install ID    # what the page's Download button runs

What a mod can hold is in mods/README.md. One is off while its folder has a file named "off", which the game reads too
(ps2xRuntime/src/lib/texture_pack.cpp).
"""
from __future__ import annotations

import argparse
import hashlib
import http.client
import json
from pathlib import Path, PurePosixPath
import re
import shutil
import sys
import urllib.request

from launcher_paths import PORTABLE, ROOT
import portable_toolchain

FOLDER = (PORTABLE or ROOT) / "mods"  # not in a portable installation's source/, which an update makes anew
OFF = "off"
PARTS = ".download"  # what is not whole yet; the game and the list leave out the folders whose name starts with a dot
CATALOG = json.loads(Path(__file__).with_name("launcher_mods.json").read_text(encoding="utf-8"))
MIB, GIB = 1 << 20, 1 << 30
TEXTURE = re.compile(r"[\w-]+\.dds", re.I | re.A)


def mods(folder: Path = FOLDER) -> list[dict]:
    """The mods in the folder, then those of the catalog it lacks: {"id", "name", "author", "text", "installed", "on"}."""
    found = {}
    # In the order the game gives them, which on Linux too leaves capitals out of it.
    for path in sorted(folder.iterdir(), key=lambda path: (path.name.lower(), path.name)) if folder.is_dir() else ():
        if path.is_dir() and not path.name.startswith("."):
            try:
                about = json.loads((path / "mod.json").read_text(encoding="utf-8"))
            except (OSError, ValueError):
                about = {}
            about = about if isinstance(about, dict) else {}
            found[path.name] = {"id": path.name, "name": str(about.get("name") or path.name), "author": str(about.get("author", "")),
                                "text": str(about.get("description", "")), "installed": True, "on": not (path / OFF).exists()}
    return [*found.values(), *({"id": mod["id"], "name": mod["name"], "author": mod["author"], "text": mod["description"], "installed": False,
                                "on": False, "size": f"{mod['bytes'] / 1e6:.0f} MB to download, {mod['unpacked'] / 1e9:.1f} GB on the disk."}
                               for mod in CATALOG if mod["id"] not in found)]


def turn(name: str, on: bool, folder: Path = FOLDER) -> None:
    if name not in (mod["id"] for mod in mods(folder) if mod["installed"]):
        raise ValueError("This mod is not in the mods folder.")
    if on:
        (folder / name / OFF).unlink(missing_ok=True)
    else:
        (folder / name / OFF).touch()


def direct_link(page: str) -> str:
    """The file's address on its page: MediaFire makes another one at each visit."""
    found = re.search(r'https://download\d+\.mediafire\.com/[^"\'\s<>]+', page)
    if not found:
        raise ValueError("The download page has no link to the file: the file may be gone, or the page may have changed.")
    return found[0]


def asked(url: str) -> urllib.request.Request:
    return urllib.request.Request(url, headers={"User-Agent": "Mozilla/5.0"})


def install(mod: dict, folder: Path = FOLDER) -> None:
    """Download a mod of the catalog, check that it is the file the catalog knows, and unpack its textures."""
    import sevenzip  # here: some Pythons on Linux are built without lzma, and only this needs it
    target, parts = folder / mod["id"], folder / PARTS
    if target.exists():
        raise ValueError(f"{target} is already there.")
    shutil.rmtree(parts, ignore_errors=True)  # of a download that was stopped
    parts.mkdir(parents=True)
    try:
        needed = mod["bytes"] + mod["unpacked"]
        if shutil.disk_usage(parts).free < needed + GIB:
            raise ValueError(f"This mod needs {(needed + GIB) / 1e9:.1f} GB of free disk space.")
        print(f"==> Downloading {mod['name']}", flush=True)
        with portable_toolchain.opened(asked(mod["page"])) as response:
            link = direct_link(portable_toolchain.read_all(response).decode("utf-8", "replace"))
        archive, digest, done, percent = parts / "archive", hashlib.sha256(), 0, -1
        with portable_toolchain.opened(asked(link)) as response, archive.open("wb") as file:
            while (data := response.read(MIB)) and done <= mod["bytes"]:
                file.write(data)
                digest.update(data)
                done += len(data)
                if percent != (percent := min(100, 100 * done // mod["bytes"])):
                    print(f"  {percent} %", flush=True)
        if digest.hexdigest() != mod["sha256"]:
            raise ValueError(f"The downloaded file is not the one the launcher knows ({done} bytes instead of {mod['bytes']}). Nothing was installed. "
                             "Try again; if it stays so, its author changed it.")
        print(f"==> Installing {mod['name']}", flush=True)
        textures = parts / mod["id"] / "textures"
        textures.mkdir(parents=True)
        done, percent = 0, -1
        for name, data in sevenzip.files(archive):
            name = PurePosixPath(name).name  # nothing goes anywhere else, whatever the archive says
            if TEXTURE.fullmatch(name):
                (textures / name).write_bytes(data)
            done += len(data)
            if percent != (percent := min(100, 100 * done // mod["unpacked"])):
                print(f"  {percent} %", flush=True)
        (textures.parent / "mod.json").write_text(json.dumps({key: mod[key] for key in ("name", "author", "description", "page")}, indent=2) + "\n",
                                                  encoding="utf-8")
        textures.parent.rename(target)
    finally:
        shutil.rmtree(parts, ignore_errors=True)
    print(f"{mod['name']} is in {target}.")


def main(arguments: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Downloads a mod of the launcher's list into the mods folder.")
    parser.add_argument("--install", metavar="ID", required=True, choices=[mod["id"] for mod in CATALOG])
    wanted = parser.parse_args(arguments).install
    try:
        install(next(mod for mod in CATALOG if mod["id"] == wanted))
    except (OSError, ValueError, ImportError, http.client.HTTPException) as error:
        print(f"ERROR: {error}", flush=True)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
