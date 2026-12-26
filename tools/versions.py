"""The versions of the game this project builds (project.json). A work directory holds one of them: its disc's.

They all hold the same code. The Asian and Korean ones were linked later, with the libraries of Sony's SDK in another
order: their "moved" ranges say how far each part is from its place in the European version, whose addresses the function
map, the VU programs' manifest and src/burnout_overrides.cpp use. "changed" are the functions that differ.
"""
from __future__ import annotations

import csv
import io
import json
from pathlib import Path
import re

from iso9660 import DiscError, ISO9660, parse_boot2

ROOT = Path(__file__).resolve().parents[1]


def load(text: str) -> list[dict]:
    """One dictionary for each version, with what they share. The first one is the European version."""
    shared = json.loads(text)
    return [{**shared, **version} for version in shared.pop("versions")]


VERSIONS = load((ROOT / "project.json").read_text(encoding="utf-8"))


def names() -> str:
    return ", ".join(f"{version['region']} ({version['serial']})" for version in VERSIONS)


def by_boot_path(boot_path: str) -> dict | None:
    return next((version for version in VERSIONS if version["boot_path"] == boot_path.upper()), None)


def of_iso(iso: Path) -> dict | None:
    """The version on this disc image, None for another game. DiscError: not a disc image."""
    with ISO9660(iso) as disc:
        return by_boot_path(parse_boot2(disc.read(disc.lookup("SYSTEM.CNF"))))


def of_disc(folder: Path) -> dict | None:
    """The version whose files were extracted into this folder."""
    system = folder / "SYSTEM.CNF"
    try:
        version = by_boot_path(parse_boot2(system.read_bytes())) if system.is_file() else None
    except DiscError:  # an extraction that a power cut or a full disk stopped: to do again
        return None
    return version if version and (folder / version["boot_path"]).is_file() else None


def languages(folder: Path) -> list[str]:
    """The languages of the game whose files were extracted into this folder, by their names in settings.ini
    (loadMenuArt in src/burnout_menu_art.cpp has the same list)."""
    return [language for suffix, language in (("UK", "english"), ("US", "english"), ("FR", "french"), ("GE", "german"),
                                              ("SP", "spanish"), ("IT", "italian"), ("JA", "japanese"))
            if (folder / "LANGUAGE" / "STRINGS" / f"MAIN{suffix}.BIN").is_file()]


def ranges(version: dict, key: str) -> list[tuple[int, ...]]:
    return [(int(start, 16), int(end, 16), *rest) for start, end, *rest in version.get(key, [])]


def moved(version: dict, address: int) -> int:
    """Where this version has what the European one has at `address`."""
    return address + next((by for start, end, by in ranges(version, "moved") if start <= address < end), 0)


def moved_map(version: dict, text: str) -> str:
    """The European function map (CSV text) for this version. What the map says inside a changed function is dropped:
    augment_function_map.py finds that function's own entry points."""
    changed, lines = ranges(version, "changed"), []
    for row in csv.DictReader(io.StringIO(text)):
        start = int(row["Start"], 16)
        if not any(first < start < end for first, end in changed):
            address = moved(version, start)
            end = address + int(row["End"], 16) - start  # not Size: Ghidra leaves out of it what it gave to another function
            lines.append((address, f"{row['Name']},0x{address:08X},0x{end:08X},{row['Size']}\n"))
    return "Name,Start,End,Size\n" + "".join(line for _, line in sorted(lines, key=lambda item: item[0]))


def moved_manifest(version: dict, text: str) -> str:
    """The VU programs' manifest for this version: another file, and the offsets in it (0x1000 is at 0x100000)."""
    return re.sub(rf"{re.escape(VERSIONS[0]['boot_path'])} (\d+)",
                  lambda run: f"{version['boot_path']} {moved(version, int(run[1]) + 0xFF000) - 0xFF000}", text)
