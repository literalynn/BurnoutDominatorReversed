"""The project's folders, its changelog, and how the launcher brings both up to date from GitHub."""
from __future__ import annotations

import io
import json
import os
from pathlib import Path
import re
import subprocess
import urllib.request
import zipfile

ROOT = Path(__file__).resolve().parents[1]
# A portable installation: one folder holds the launcher's file, this project (source/), the work
# directory and the settings, so that the folder can be moved. BurnoutDominator.exe/.py sets it.
PORTABLE = Path(os.environ["BDR_PORTABLE"]).resolve() if os.environ.get("BDR_PORTABLE") else None
CHANGELOG = ROOT / "CHANGELOG.md"
REPOSITORY = "literalynn/BurnoutDominatorReversed"
LATEST_RELEASE = f"https://api.github.com/repos/{REPOSITORY}/releases/latest"
NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0)  # children never open a console window


def changelog_entries(text: str) -> list[tuple[str, str]]:
    """(heading, body) of each "## " section of CHANGELOG.md, newest first as in the file."""
    entries: list[tuple[str, str]] = []
    for line in text.splitlines():
        if line.startswith("## "):
            entries.append((line[3:].strip(), ""))
        elif entries:
            entries[-1] = (entries[-1][0], entries[-1][1] + line + "\n")
    return [(heading, body.strip()) for heading, body in entries]


def new_entries(local: str, remote: str) -> list[tuple[str, str]]:
    """The entries of the remote changelog that the installed one does not have."""
    known = {heading for heading, _ in changelog_entries(local)}
    return [entry for entry in changelog_entries(remote) if entry[0] not in known]


def installed_changelog() -> str:
    return CHANGELOG.read_text(encoding="utf-8") if CHANGELOG.is_file() else ""


def installed_version() -> str:
    """The version at the top of the installed CHANGELOG.md, "" without one."""
    entries = changelog_entries(installed_changelog())
    match = re.match(r"\d+(\.\d+)*", entries[0][0]) if entries else None
    return match.group(0) if match else ""


def version_key(version: str) -> tuple[int, ...]:
    return tuple(int(part) for part in re.findall(r"\d+", version))


def git(*arguments: str) -> subprocess.CompletedProcess:
    return subprocess.run(["git", *arguments], cwd=ROOT, capture_output=True, encoding="utf-8", errors="replace",
                          timeout=120, creationflags=NO_WINDOW)


def fetch(url: str) -> bytes:
    request = urllib.request.Request(url, headers={"User-Agent": "BurnoutDominatorReversed-launcher"})
    with urllib.request.urlopen(request, timeout=60) as response:
        return response.read()


def update_state(download=fetch) -> dict:
    """{"error": text}, or {"behind": whether GitHub has something newer, "new": its changelog entries,
    "zip" and "exe": the release's source archive and Windows program when there is no Git copy to pull into}."""
    local = installed_changelog()
    if (ROOT / ".git").exists():
        try:
            fetched = git("fetch", "--quiet")
            if fetched.returncode:
                return {"error": fetched.stderr.strip() or "git fetch failed"}
            behind = int(git("rev-list", "--count", "HEAD..@{u}").stdout.strip() or 0)
            remote = git("show", "@{u}:CHANGELOG.md").stdout if behind else ""
        except (OSError, subprocess.TimeoutExpired, ValueError) as error:
            return {"error": f"git: {error}"}
        return {"behind": behind > 0, "new": new_entries(local, remote)}
    if not PORTABLE or ROOT != PORTABLE / "source":
        return {"error": "Updates need the portable launcher (BurnoutDominator.exe) or a Git copy of the project."}
    try:
        release = json.loads(download(LATEST_RELEASE))
        tag = release["tag_name"]
        if version_key(tag) <= version_key(installed_version()):
            return {"behind": False, "new": []}
        archive = next(asset["browser_download_url"] for asset in release["assets"] if asset["name"] == "source.zip")
        program = next((asset["browser_download_url"] for asset in release["assets"] if asset["name"] == "BurnoutDominator.exe"), "")
        remote = download(f"https://raw.githubusercontent.com/{REPOSITORY}/{tag}/CHANGELOG.md").decode("utf-8")
    except (OSError, ValueError, KeyError, StopIteration) as error:
        return {"error": f"GitHub could not be read: {error}"}
    return {"behind": True, "new": new_entries(local, remote), "zip": archive, "exe": program}


def sync_zip(data: bytes, target: Path) -> tuple[int, int]:
    """Make `target` hold exactly the archive's files; return (files written, files removed).
    A file whose bytes did not change is left alone, so that the build only compiles what changed.
    Everything else in `target` is deleted: only for a folder that holds nothing but the project."""
    target = target.resolve()
    written, wanted = 0, set()
    with zipfile.ZipFile(io.BytesIO(data)) as archive:
        for entry in archive.infolist():
            if entry.is_dir():
                continue
            path = (target / entry.filename).resolve()
            if target not in path.parents:
                raise ValueError(f"unsafe path in the archive: {entry.filename}")
            wanted.add(path)
            content = archive.read(entry)
            if not path.is_file() or path.read_bytes() != content:
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(content)
                written += 1
    stale = [path for path in target.rglob("*") if path.is_file() and path not in wanted and "__pycache__" not in path.parts]
    for path in stale:
        path.unlink()
    return written, len(stale)


def launcher_exe() -> Path | None:
    """BurnoutDominator.exe of a portable installation on Windows: an update replaces it with the release's."""
    if not PORTABLE or os.name != "nt":
        return None
    exe = Path(os.environ.get("BDR_LAUNCHER_EXE") or PORTABLE / "BurnoutDominator.exe")  # older ones did not name themselves
    return exe if exe.is_file() else None


def replace_exe(data: bytes, exe: Path) -> None:
    """Put a new program in place of `exe`, which may be running: Windows lets a running program be renamed, not
    overwritten. The old one stays as <name>.old until the new one deletes it."""
    if not data.startswith(b"MZ"):
        raise ValueError("the downloaded BurnoutDominator.exe is not a program")
    new, old = exe.with_name(exe.name + ".new"), exe.with_name(exe.name + ".old")
    new.write_bytes(data)
    old.unlink(missing_ok=True)
    exe.replace(old)
    new.replace(exe)
