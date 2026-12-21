#!/usr/bin/env python3
"""The launcher: the ISO, the installation, save profiles, the game with its console,
the settings and updates. It answers the commands of the launcher's window (tools/launcher/, which a portable
installation starts) and serves the same thing as a local page (launcher.html), shown in an app window or a browser.

Usage: BurnoutDominator.exe (portable installation), Launcher.bat, or  python3 tools/launcher.py
Python's standard library only: a portable installation runs it with the embeddable Python.

This file holds what the launcher knows and does. launcher_settings.py: settings.ini, the languages;
launcher_updates.py: the changelog, GitHub; launcher_server.py: the page and its requests.
"""
from __future__ import annotations

import argparse
import ctypes
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request
import webbrowser
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parent))  # the embeddable Python does not add it
import launcher_updates as updates  # noqa: E402
from launcher_updates import NO_WINDOW, PORTABLE, ROOT  # noqa: E402
if PORTABLE:  # before the imports below, which read these
    os.environ["BDR_WORK_DIR"] = str(PORTABLE / "work")
    os.environ["BDR_SETTINGS"] = str(PORTABLE / "settings.ini")
    if (PORTABLE / "git" / "cmd").is_dir():  # the Git the Windows file brought, for the build's dependencies
        os.environ["PATH"] = str(PORTABLE / "git" / "cmd") + os.pathsep + os.environ.get("PATH", "")
import discord_presence  # noqa: E402
import install  # noqa: E402
from launcher_server import BUILD, handler  # noqa: E402
from launcher_settings import LANGUAGES, apply_settings, default_settings, parse_settings, settings_table, translate  # noqa: E402
import portable_toolchain  # noqa: E402
from project import DEFAULT_PROFILE, PROFILE_NAME, adopt_saves, profile_dir, profiles_root, settings_file  # noqa: E402

SETTINGS = settings_file()
# The Discord application whose name a player's Discord profile shows while the game runs (Settings > Discord status):
# its "Application ID", from https://discord.com/developers/applications. Empty: the option is not offered.
DISCORD_APPLICATION_ID = "1572307995897888848"  # "Burnout Dominator Reversed"
CONSOLE_LINES = 5000
# How far a step is, in the lines it prints: Ninja's "[12/260] Building..." or install.py's "  12 %".
PROGRESS = re.compile(r"\[(\d+)/(\d+)\] |\s*(\d+) %\s*$")
PORTS = range(47800, 47810)  # a fixed first choice: the app window remembers its size per address


def work_dir() -> Path:
    """Where the game's files live: the installer's choice, known before the first installation."""
    return install.choose_work_dir(None, dict(os.environ), ROOT, Path.home())[0]


def install_status(work: Path, lock: dict) -> dict[str, bool]:
    """The steps of the installation, in order, and whether each is done."""
    local = work / "local"
    iso = install.recorded_iso(local)
    return {"ISO found": bool(iso and iso.is_file()),
            "Disc files extracted": (local / "disc" / lock["boot_path"]).is_file(),
            "Game code generated": (work / "generated" / "generation.json").is_file(),
            "Game built": install.find_game(work / "build") is not None}


def profiles(folder: Path) -> list[str]:
    """Save profiles: the default one, then the folders of `folder`."""
    names = sorted(p.name for p in folder.iterdir() if p.is_dir() and PROFILE_NAME.fullmatch(p.name)) if folder.is_dir() else []
    return [DEFAULT_PROFILE] + [name for name in names if name != DEFAULT_PROFILE]


def copy_saves(source: Path, profile: Path) -> None:
    """Copy the saves a player points at into a new profile's folder. `source` is a profile or work folder (it has
    "saves"), a memory card folder (it holds save folders) or one save folder (it holds icon.sys)."""
    if not source.is_dir():
        raise ValueError("This folder does not exist.")
    if (source / "saves").is_dir():
        for part in ("saves", "saves_slot1", "states"):
            if (source / part).is_dir():
                shutil.copytree(source / part, profile / part)
    elif (source / "icon.sys").is_file():
        shutil.copytree(source, profile / "saves" / source.name)
    elif any((entry / "icon.sys").is_file() for entry in source.iterdir() if entry.is_dir()):
        shutil.copytree(source, profile / "saves")
    else:
        raise ValueError("No PS2 save in this folder. Choose a save folder (it holds icon.sys), the folder above it, "
                         "or a profile's folder.")


def console_python() -> str:
    """python.exe next to the pythonw.exe that runs the launcher: children need their output."""
    exe = Path(sys.executable)
    console = exe.with_name(exe.name.lower().replace("pythonw", "python"))
    return str(console if console.is_file() else exe)


def windows_dialog(folder: bool, title: str, kinds: tuple[str, str]) -> str:
    """The PowerShell script of a file dialog, which prints the choice; `kinds` names the ISOs and all files."""
    # The dialog belongs to the launcher's window, where the click just came from: without an owner it
    # opens behind that window. Another program's window in front is left alone.
    user32, front = ctypes.windll.user32, ctypes.create_unicode_buffer(64)
    owner = user32.GetForegroundWindow()
    user32.GetWindowTextW(owner, front, 64)
    owner = owner if front.value.startswith("Burnout Dominator Reversed") else 0
    title, isos, files = (text.replace("'", "''") for text in (title, *kinds))  # inside PowerShell's '...'
    kind, setup, picked = (("FolderBrowserDialog", f"$dialog.Description = '{title}'", "SelectedPath") if folder else
                           ("OpenFileDialog", f"$dialog.Title = '{title}'; $dialog.Filter = '{isos} (*.iso)|*.iso|{files}|*.*'",
                            "FileName"))
    return ("Add-Type -AssemblyName System.Windows.Forms; $owner = New-Object System.Windows.Forms.NativeWindow;"
            f"$owner.AssignHandle([IntPtr]{owner});"
            f"$dialog = New-Object System.Windows.Forms.{kind}; {setup};"
            # ReleaseHandle: else .NET posts WM_CLOSE to the borrowed window as PowerShell ends (issue 10)
            f"$answer = $dialog.ShowDialog($owner); $owner.ReleaseHandle();"
            f"if ($answer -eq 'OK') {{ [Console]::OutputEncoding = [Text.Encoding]::UTF8; $dialog.{picked} }}")


def choose(folder: bool, words: dict[str, str]) -> str:
    """A native dialog for the ISO, or for a folder of saves, its titles in `words`' language; "" when cancelled or
    when the system has none we know."""
    title = translate("The folder that holds your saves" if folder else "Burnout Dominator ISO", words)
    if os.name == "nt":
        kinds = translate("ISO image", words), translate("All files", words)
        command = ["powershell", "-NoProfile", "-Command", windows_dialog(folder, title, kinds)]
    elif sys.platform == "darwin":
        prompt = title.replace("\\", "\\\\").replace('"', '\\"')
        command = ["osascript", "-e", f'POSIX path of (choose {"folder" if folder else "file"} with prompt "{prompt}")']
    elif shutil.which("zenity"):
        command = ["zenity", "--file-selection", f"--title={title}", "--directory" if folder else "--file-filter=*.iso"]
    elif shutil.which("kdialog"):
        command = ["kdialog", "--title", title,
                   *(["--getexistingdirectory", str(Path.home())] if folder else ["--getopenfilename", str(Path.home()), "*.iso"])]
    else:
        return ""
    result = subprocess.run(command, capture_output=True, encoding="utf-8", errors="replace", creationflags=NO_WINDOW)
    return result.stdout.strip()


def find_edge() -> str | None:
    for base in (os.environ.get("ProgramFiles(x86)"), os.environ.get("ProgramFiles"), os.environ.get("LocalAppData")):
        candidate = Path(base) / "Microsoft" / "Edge" / "Application" / "msedge.exe" if base else None
        if candidate and candidate.is_file():
            return str(candidate)
    return None


def open_window(url: str) -> None:
    """An app window without browser controls where Edge offers one, else a browser tab."""
    edge = find_edge() if os.name == "nt" else None
    if edge:
        subprocess.Popen([edge, f"--app={url}", "--window-size=1280,720"])  # the page sets this size itself the first time
    else:
        webbrowser.open(url)


class Launcher:
    """The state behind the page. Worker threads change it under `changed` and notify the page's event streams."""

    def __init__(self, token: str | None = None) -> None:
        self.project = install.read_json(ROOT / "project.json")
        self.work = work_dir()
        self.local = self.work / "local"
        self.root = profiles_root()  # <folder>/save in a portable installation, None in a Git checkout
        adopt_saves()
        self.token = token or secrets.token_hex(16)
        self.changed = threading.Condition()
        self.lines: list[str] = []  # the console; line number = first + index
        self.first = 0
        self.revision = 0  # bumped whenever the page should read the state again
        self.process: subprocess.Popen | None = None
        self.running = ""  # what self.process is, for the page
        self.updating = False  # a portable update is downloading: the launcher must not quit in the middle
        self.phase = ""  # the installer's last "==> ..." line: the step it is at
        self.progress = -1  # that step's percentage, -1 when it does not say
        self.updates: dict = {"note": "Not checked yet.", "behind": False, "new": []}
        self.clients = 0
        self.client_seen = time.monotonic()
        self.restart: list[str] | None = None  # set to the new launcher's arguments after an update
        self.front = 0  # bumped when the launcher's window is started again: the open one comes to the front
        self.compiler: dict = {}  # the offer to download the C++ compiler, when Windows has none
        self.game_started: float | None = None
        self.presence = discord_presence.Presence(DISCORD_APPLICATION_ID) if DISCORD_APPLICATION_ID else None
        self.check()

    def check(self) -> None:
        """What the installation lacks: `missing` for the page's alert, `compiler` for the offer to download it."""
        try:
            install.check_prerequisites(self.work, self.work / "build", 0)
            problems, compiler = [], False
        except install.SetupError as error:
            problems, compiler = getattr(error, "problems", [str(error)]), getattr(error, "compiler", False)
        self.missing = "\n".join(problems) + "\nInstall what is missing, then start the launcher again." if problems else ""
        if not compiler:
            self.compiler = {}
        elif not self.compiler:
            folder = self.work / "toolchain"
            self.compiler = {"text": f"No C++ compiler found. The launcher can download Microsoft's C++ Build Tools, CMake "
                                     f"and Ninja into {folder} (about {portable_toolchain.DOWNLOAD_MB} MB). Nothing is "
                                     "installed on the system; deleting the folder removes them.",
                             "hint": "Or install Visual Studio 2026 or 2022 with \"Desktop development with C++\" yourself, "
                                     "then start the launcher again.",
                             "licence": ""}
            threading.Thread(target=self.find_licence, daemon=True).start()

    def find_licence(self) -> None:
        """The link to Microsoft's licence terms, read from the same manifest as the download."""
        try:
            self.compiler["licence"] = portable_toolchain.licence()
        except (OSError, ValueError, KeyError, StopIteration) as error:
            self.compiler["hint"] = f"Microsoft's servers could not be reached ({error}). Start the launcher again to retry."
        self.touch()

    # --- State --------------------------------------------------------------

    def touch(self) -> None:
        with self.changed:
            self.revision += 1
            self.changed.notify_all()

    def write(self, text: str) -> None:
        with self.changed:
            self.lines.append(text)
            phase, progress = self.phase, self.progress
            if text.startswith("==> "):
                phase, progress = text[4:].strip(), -1
            elif match := PROGRESS.match(text):
                done, total, percent = match.groups()
                progress = int(percent) if percent else 100 * int(done) // max(int(total), 1)
            if (phase, progress) != (self.phase, self.progress):
                self.phase, self.progress = phase, progress
                self.revision += 1
            if len(self.lines) > CONSOLE_LINES:
                drop = CONSOLE_LINES // 5
                del self.lines[:drop]
                self.first += drop
            self.changed.notify_all()

    def saved(self) -> dict:
        try:
            return json.loads((self.local / "launcher.json").read_text(encoding="utf-8"))
        except (OSError, ValueError):
            return {}  # no choice remembered yet, or an unreadable file: the default profile

    def profiles(self) -> list[str]:
        return profiles(self.root or self.local / "profiles")

    def remember(self, **choices) -> None:
        """Keep the launcher's own choices in launcher.json, with the ones already there."""
        with self.changed:
            self.local.mkdir(parents=True, exist_ok=True)
            (self.local / "launcher.json").write_text(json.dumps({**self.saved(), **choices}, indent=2) + "\n", encoding="utf-8")

    def profile(self) -> str:
        name = self.saved().get("profile", DEFAULT_PROFILE)
        return name if name in self.profiles() else DEFAULT_PROFILE

    def language(self) -> str:
        """The launcher's language: the player's choice, else English."""
        code = self.saved().get("language")
        return code if code in LANGUAGES else "en"

    def words(self) -> dict[str, str]:
        """The launcher's texts in its language, by the English text."""
        return LANGUAGES[self.language()]["text"]

    def busy(self) -> str:
        """What runs, for the page; "" when nothing does."""
        return "Update" if self.updating else self.running if self.process else ""

    def settings(self) -> list[dict]:
        """The lines of settings.ini, and the launcher's own settings."""
        items = parse_settings(SETTINGS.read_text(encoding="utf-8")) if SETTINGS.is_file() else []
        # A setting newer than the player's settings.ini (the game writes the file only when F1 changes something) shows
        # with the game's default, and saving it adds its line. Without the file (before the game's first start), none.
        if present := {item["key"] for item in items if "key" in item}:
            items += [item for item in default_settings() if item["key"] not in present]
        # The launcher's own are kept in launcher.json: the game reports the keys of settings.ini it does not know.
        items.append({"key": "launcher_language", "value": LANGUAGES[self.language()]["name"], "launcher": True})
        if self.presence:
            items.append({"key": "discord", "value": str(self.saved().get("discord") is True).lower(), "launcher": True})
        return items

    def purge_offer(self, built: bool) -> str:
        """What freeing disk space would do; "" when there is nothing to delete, or no game to keep."""
        if not built or not ((self.work / "generated").is_dir() or (self.work / "build" / "CMakeCache.txt").is_file()):
            return ""
        return (f"Deletes the translated game code and the build files in {self.work} (about "
                f"{(install.TRANSLATION_BYTES + install.BUILD_BYTES) // install.GIB} GB). The game stays playable, but "
                "the next update has to translate and build the whole game again (30 to 90 minutes) instead of "
                "only what changed.")

    def state(self) -> dict:
        """What the page and the window show, in the launcher's language; `text` translates their own words."""
        words = self.words()
        say = lambda text: translate(text, words)
        steps = install_status(self.work, self.project)
        return {
            "iso": str(install.recorded_iso(self.local) or ""), "work": str(self.work),
            "steps": {say(step): done for step, done in steps.items()},
            # After a purge the game plays without its translated code; the next update makes it again.
            "ready": all(done for step, done in steps.items() if step != "Game code generated"),
            "purge": say(self.purge_offer(steps.get("Game built", False))),
            "missing": "\n".join(map(say, self.missing.split("\n"))),
            "compiler": {key: say(text) for key, text in self.compiler.items()},
            "running": say(self.busy()), "phase": say(self.phase) if self.process else "",
            "progress": self.progress if self.process else -1,
            "profiles": self.profiles(), "profile": self.profile(), "saves": str(self.root or ""),
            "settings": self.settings(), "settings_stamp": SETTINGS.stat().st_mtime_ns if SETTINGS.is_file() else 0,
            "table": settings_table(words), "language": self.language(), "text": words,
            "version": updates.installed_version(), "changelog": updates.changelog_entries(updates.installed_changelog()),
            "updates": dict(self.updates, note=say(self.updates["note"]),
                            new=[[words.get(text, text) for text in entry] for entry in self.updates["new"]]),
            "build": BUILD, "front": self.front}

    # --- Commands -----------------------------------------------------------

    def start(self, title: str, command: list[str], done=None) -> None:
        """Run one command at a time, its output in the console; done(exit code) follows."""
        if self.busy():
            raise ValueError(f"{self.busy()} is still running.")
        self.write(f"\n=== {title} ===\n")
        process = subprocess.Popen(command, cwd=ROOT, env=dict(os.environ, PYTHONUTF8="1"), stdin=subprocess.DEVNULL,
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, encoding="utf-8", errors="replace",
                                   creationflags=NO_WINDOW, start_new_session=os.name != "nt")
        self.process, self.running, self.phase, self.progress = process, title, "", -1

        def pump() -> None:
            for line in process.stdout:
                self.write(line)
            code = process.wait()
            self.write(f"=== finished, exit code {code} ===\n")
            self.process = None
            if done:
                done(code)
            self.touch()

        threading.Thread(target=pump, daemon=True).start()
        self.touch()

    def stop(self) -> None:
        """Stop the running command and everything it started (the game is a grandchild)."""
        process = self.process
        if not process or process.poll() is not None:
            return
        if os.name == "nt":
            subprocess.run(["taskkill", "/PID", str(process.pid), "/T", "/F"], capture_output=True, creationflags=NO_WINDOW)
        else:
            os.killpg(process.pid, signal.SIGTERM)

    def install(self, iso: str = "", download_compiler: bool = False) -> None:
        """The installation; with `download_compiler`, the player accepted Microsoft's licence terms."""
        self.start("Installation", [console_python(), "-u", str(ROOT / "tools" / "install.py"), "--iso", iso.strip()]
                   + ["--download-compiler"] * download_compiler, lambda code: self.check())

    def open_licence(self) -> None:
        webbrowser.open(self.licence())

    def licence(self) -> str:
        """The address of Microsoft's licence terms, which the player accepts by downloading the compiler."""
        if not self.compiler.get("licence"):
            raise ValueError("Microsoft's licence terms could not be read yet.")
        return self.compiler["licence"]

    def download_compiler(self, iso: str) -> None:
        self.licence()
        self.install(iso, download_compiler=True)

    def purge(self) -> None:
        self.start("Freeing disk space", [console_python(), "-u", str(ROOT / "tools" / "install.py"), "--purge"])

    def play(self, profile: str) -> None:
        if profile not in self.profiles():
            raise ValueError("Unknown save profile.")
        self.select(profile)
        started = time.time()
        self.start("Game", [console_python(), "-u", str(ROOT / "tools" / "project.py"), "run", "--echo", "--status-ms", "5000",
                            "--profile", profile], lambda code: self.show_presence())
        self.game_started = started
        self.show_presence()

    def show_presence(self) -> None:
        """Discord's "Playing" line while the game runs, when the player asked for it."""
        if self.presence:
            playing = self.process is not None and self.running == "Game" and self.saved().get("discord") is True
            self.presence.show(self.game_started if playing else None)

    def select(self, profile: str) -> None:
        if profile in self.profiles() and self.local.is_dir():
            self.remember(profile=profile)

    def new_profile(self, name: str, saves: str = "") -> None:
        """A new profile, empty or holding a copy of the saves in the folder `saves`."""
        name = name.strip()
        if not PROFILE_NAME.fullmatch(name) or name in self.profiles():
            raise ValueError("Use a new name made of letters, digits, spaces, - and _ (40 at most).")
        target = profile_dir(name, self.local, self.root)
        if saves.strip():
            try:
                copy_saves(Path(saves.strip().strip('"')), target)
            except (ValueError, OSError):
                shutil.rmtree(target, ignore_errors=True)  # no half-copied profile
                raise
        (target / "saves").mkdir(parents=True, exist_ok=True)
        self.select(name)

    def show_window(self) -> None:
        """The launcher was started again: its open window comes to the front."""
        self.front += 1
        self.touch()

    def open_profile(self, profile: str) -> None:
        if profile not in self.profiles():
            raise ValueError("Unknown save profile.")
        folder = profile_dir(profile, self.local, self.root)
        if folder == self.local:  # a Git checkout's default profile shares its folder with the work files
            folder = folder / "saves"
        folder.mkdir(parents=True, exist_ok=True)
        if os.name == "nt":
            os.startfile(folder)
        else:
            subprocess.Popen(["open" if sys.platform == "darwin" else "xdg-open", str(folder)])

    def save_settings(self, values: dict) -> None:
        clean = {str(key): str(value).replace("\n", " ").strip() for key, value in values.items()}
        own = {}  # the launcher's own, in launcher.json
        if "launcher_language" in clean:
            name = clean.pop("launcher_language")
            own["language"] = next((code for code, language in LANGUAGES.items() if language["name"] == name), self.language())
        if "discord" in clean:
            own["discord"] = clean.pop("discord") == "true"
        with self.changed:  # one request at a time reads the file and writes it back
            if own:
                self.remember(**own)
            if clean and SETTINGS.is_file():
                SETTINGS.write_text(apply_settings(SETTINGS.read_text(encoding="utf-8"), clean), encoding="utf-8")
        if own:
            self.show_presence()
            self.touch()  # every open window draws itself again, in the new language

    # --- Updates ------------------------------------------------------------

    def check_updates(self) -> None:
        found = updates.update_state()
        if "error" in found:
            self.updates = {"note": found["error"], "behind": False, "new": []}
        elif not found["behind"]:
            self.updates = {"note": "Up to date.", "behind": False, "new": []}
        else:
            entries = found["new"] or [("Technical changes", "Nothing a player would notice.")]
            self.updates = {"note": "An update is available.", "behind": True, "new": entries, "zip": found.get("zip", ""),
                            "exe": found.get("exe", "")}
        self.touch()

    def update(self) -> None:
        """Bring the project up to date, then let a new launcher (this file may have changed) rebuild the game."""
        if self.busy():
            raise ValueError(f"{self.busy()} is still running.")
        if (ROOT / ".git").exists():
            self.start("Update", ["git", "pull", "--ff-only"], lambda code: self.updated(code == 0))
            return
        archive, exe = self.updates.get("zip"), updates.launcher_exe()
        if not archive:
            raise ValueError("Check for updates first.")
        program = self.updates.get("exe", "") if exe else ""

        def download() -> None:
            self.write(f"\n=== Update ===\nDownloading {archive}\n" + (f"Downloading {program}\n" if program else ""))
            try:
                source, new_exe = updates.fetch(archive), updates.fetch(program) if program else b""  # both before anything changes
                if new_exe:
                    updates.replace_exe(new_exe, exe)  # first: it checks the download before it touches anything
                    self.write(f"{exe.name} replaced.\n")
                written, removed = updates.sync_zip(source, ROOT)
                self.write(f"{written} files changed, {removed} removed.\n")
                self.updated(True)
            except (OSError, ValueError, zipfile.BadZipFile) as error:
                self.write(f"The update did not go through: {error}\n")
            finally:
                self.updating = False
            self.touch()

        self.updating = True
        threading.Thread(target=download, daemon=True).start()
        self.touch()

    def replace_old_exe(self) -> None:
        """A BurnoutDominator.exe from before the launcher had a window of its own started this version: put this
        version's in place, as an update now does."""
        url = f"https://github.com/{updates.REPOSITORY}/releases/download/v{updates.installed_version()}/BurnoutDominator.exe"
        try:
            updates.replace_exe(updates.fetch(url), updates.launcher_exe())
            self.write("BurnoutDominator.exe was updated: from its next start, the launcher opens in a window of its own.\n")
        except (OSError, ValueError) as error:
            self.write(f"BurnoutDominator.exe could not be updated: {error}\n")

    def updated(self, success: bool) -> None:
        if success:
            self.restart = ["--install"] if install_status(self.work, self.project)["ISO found"] else []
            self.touch()

    # --- Requests -----------------------------------------------------------

    def command(self, name: str, body: dict) -> dict:
        """One request of the page; the answer is the new state, or {"error": text}."""
        given = lambda key: str(body.get(key, ""))
        commands = {
            "state": lambda: None,
            "browse": lambda: {"path": choose(False, self.words())},
            "browse-saves": lambda: {"path": choose(True, self.words())},
            "install": lambda: self.install(given("iso")),
            "download-compiler": lambda: self.download_compiler(given("iso")),
            "licence": self.open_licence,
            "purge": self.purge,
            "play": lambda: self.play(given("profile")),
            "stop": self.stop,
            "front": self.show_window,
            "select": lambda: self.select(given("profile")),
            "new-profile": lambda: self.new_profile(given("name"), given("saves")),
            "open-profile": lambda: self.open_profile(given("profile")),
            "settings": lambda: self.save_settings(dict(body.get("values", {}))),
            "check-updates": lambda: threading.Thread(target=self.check_updates, daemon=True).start(),
            "update": self.update,
        }
        if name not in commands:
            return {"error": f"Unknown command: {name}"}
        try:
            return commands[name]() or self.state()
        except (ValueError, OSError) as error:
            return {"error": translate(str(error), self.words())}


def session_file() -> Path:
    """Where a running launcher of this folder says how to reach it."""
    name = hashlib.sha256(str(PORTABLE or ROOT).encode("utf-8")).hexdigest()[:16]
    return Path(tempfile.gettempdir()) / f"bdr-launcher-{name}.json"


def running_instance() -> str | None:
    """The page address of a launcher already running for this folder."""
    try:
        session = json.loads(session_file().read_text(encoding="utf-8"))
        with urllib.request.urlopen(f"http://127.0.0.1:{session['port']}/ping", timeout=2) as response:
            if json.loads(response.read()).get("root") == str(PORTABLE or ROOT):
                return f"http://127.0.0.1:{session['port']}/?t={session['token']}"
    except (OSError, ValueError, KeyError):
        pass
    return None


def parse_arguments(arguments: list[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="The launcher of Burnout Dominator Reversed.")
    parser.add_argument("--no-window", action="store_true", help="only serve the page, until this program is stopped")
    parser.add_argument("--port", type=int, help=f"the page's port (default: the first free one from {PORTS[0]})")
    parser.add_argument("--token", help="what the page's address must hold; the launcher's window chooses it")
    # The launcher's window names its own file: it finds this launcher there when it opens again while the game runs.
    parser.add_argument("--session", type=Path, default=session_file(), help="the file that says how to reach this launcher")
    parser.add_argument("--install", action="store_true", help="start the installation at once, as after an update")
    # Not parse_args: the program that starts this file may be older or newer than it.
    return parser.parse_known_args(arguments)[0]


def listen(port: int | None, patient: bool) -> ThreadingHTTPServer | None:
    """A server on `port`, or on the first free one; `patient`: a launcher being replaced may still hold it."""
    for candidate in [port] if port is not None else [*PORTS, 0]:
        for _ in range(20 if patient else 1):
            try:
                return ThreadingHTTPServer(("127.0.0.1", candidate), BaseHTTPRequestHandler)
            except OSError:
                time.sleep(0.25)
    return None


def serve(arguments: argparse.Namespace) -> int:
    own_window = not arguments.no_window and not arguments.token  # with a token, the launcher's window started this
    existing = running_instance()
    if existing and own_window:
        open_window(existing)
        return 0
    app = Launcher(arguments.token)
    server = listen(arguments.port, patient=bool(arguments.token))
    if not server:
        return 1
    port = server.server_address[1]
    server.RequestHandlerClass = handler(app, port)
    server.daemon_threads = True
    arguments.session.write_text(json.dumps({"port": port, "token": app.token}), encoding="utf-8")
    threading.Thread(target=server.serve_forever, daemon=True).start()
    url = f"http://127.0.0.1:{port}/?t={app.token}"
    print(url, flush=True)
    if own_window:
        open_window(url)
    threading.Thread(target=app.check_updates, daemon=True).start()
    if updates.launcher_exe() and not os.environ.get("BDR_LAUNCHER_EXE") and updates.installed_version():
        threading.Thread(target=app.replace_old_exe, daemon=True).start()
    if arguments.install and install_status(app.work, app.project)["ISO found"]:
        app.install()
    started = time.monotonic()
    while True:
        time.sleep(0.5)
        if app.restart is not None:
            # The project changed under us: a new launcher takes over the same address and token,
            # so the open page just carries on (it reloads itself when it sees the new build).
            server.shutdown()
            server.server_close()
            subprocess.Popen([sys.executable, str(Path(__file__).resolve()), "--port", str(port), "--token", app.token,
                              "--session", str(arguments.session), *app.restart], cwd=ROOT, creationflags=NO_WINDOW)
            return 0
        idle = time.monotonic() - max(app.client_seen, started)
        seen = app.client_seen > started or app.clients
        if not arguments.no_window and not app.clients and not app.busy() and idle > (4 if seen else 90):
            arguments.session.unlink(missing_ok=True)
            return 0  # the window was closed


def main() -> int:
    try:
        return serve(parse_arguments(sys.argv[1:]))
    except install.SetupError as error:  # a work directory the installer refuses, an unreadable project file
        if os.name == "nt":
            ctypes.windll.user32.MessageBoxW(None, str(error), "Burnout Dominator Reversed", 0x10)
        print(error, file=sys.stderr)
        return 2  # BurnoutDominator.exe: already reported


if __name__ == "__main__":
    raise SystemExit(main())
