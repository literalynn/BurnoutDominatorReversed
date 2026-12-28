"""What the launcher knows and does: the installation, the game, the save profiles, the settings and the updates."""
from __future__ import annotations

from dataclasses import dataclass
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import signal
import subprocess
import sys
import threading
import time
import webbrowser
import zipfile

from launcher_paths import PORTABLE, ROOT  # first: install.py and project.py read the environment it sets
import discord_presence
import install
import launcher_desktop as desktop
from launcher_server import BUILD
from launcher_settings import (LANGUAGES, apply_settings, current_settings, default_settings, parse_settings, settings_table,
                               swap_buttons, translate)
import launcher_mods
import launcher_updates as updates
import launcher_window
import portable_toolchain
import processes
from project import DEFAULT_PROFILE, PROFILE_NAME, adopt_saves, profile_dir, profiles_root, settings_file
from unlock_save import unlock_card
import versions

SETTINGS = settings_file()
# The Discord application whose name a player's Discord profile shows while the game runs (Settings > Discord status):
# its "Application ID", from https://discord.com/developers/applications. Empty: the option is not offered.
DISCORD_APPLICATION_ID = "1572307995897888848"  # "Burnout Dominator Reversed"
CONSOLE_LINES = 5000
# How far a step is, in the lines it prints: Ninja's "[12/260] Building..." or install.py's "  12 %".
PROGRESS = re.compile(r"\[(\d+)/(\d+)\] |\s*(\d+) %\s*$")
# The steps of the installation, in order, each with how install.py's "==> " lines start while it is at it.
STEPS = {"ISO found": ("Checking the ISO", "ISO already checked", "New ISO location"),
         "Disc files extracted": ("Extracting the disc", "Disc already extracted"),
         "Game code generated": ("The existing build", "Configuring the tools", "Building the translator", "Updating the translator",
                                 "Translating the game", "Deleting an interrupted", "Game code already"),
         "Game built": ("Building the game",)}


def work_dir() -> Path:
    """Where the game's files live: the installer's choice, known before the first installation."""
    return install.choose_work_dir(None, dict(os.environ), ROOT, Path.home())[0]


def install_status(work: Path) -> dict[str, bool]:
    """Whether each step of the installation is done."""
    local, iso = work / "local", install.recorded_iso(work / "local")
    return dict(zip(STEPS, (bool(iso and iso.is_file()),
                            versions.of_disc(local / "disc") is not None,
                            (work / "generated" / "generation.json").is_file(),
                            install.find_game(work / "build") is not None)))


def profiles(folder: Path) -> list[str]:
    """Save profiles: the default one, then the folders of `folder`."""
    names = sorted(p.name for p in folder.iterdir() if p.is_dir() and PROFILE_NAME.fullmatch(p.name)) if folder.is_dir() else []
    return [DEFAULT_PROFILE, *(name for name in names if name != DEFAULT_PROFILE)]


NO_SAVE_TO_UNLOCK = "There is no save of the game to unlock. Start the game, create a profile there and let it save, then try again."


def copy_saves(source: Path, profile: Path, unlocked: bool = False) -> None:
    """Copy the saves a player points at into a new profile's folder. `source` is a profile or work folder (it has
    "saves"), a memory card folder (it holds save folders) or one save folder (it holds icon.sys). `unlocked`: with
    every event, car and track, and without the save states, which would bring the old progress back."""
    if not source.is_dir():
        raise ValueError("This folder does not exist.")
    if (source / "saves").is_dir():
        for part in ("saves", "saves_slot1", "states")[:2 if unlocked else 3]:
            if (source / part).is_dir():
                shutil.copytree(source / part, profile / part)
    elif (source / "icon.sys").is_file():
        shutil.copytree(source, profile / "saves" / source.name)
    elif any(source.glob("*/icon.sys")):
        shutil.copytree(source, profile / "saves")
    else:
        raise ValueError("No PS2 save in this folder. Choose a save folder (it holds icon.sys), the folder above it, "
                         "or a profile's folder.")
    if unlocked and not unlock_card(profile / "saves"):
        raise ValueError(NO_SAVE_TO_UNLOCK)


def tool(name: str, *arguments: str) -> list[str]:
    """The command of one of the project's tools, run by the python.exe next to the launcher's pythonw.exe: it prints."""
    exe = Path(sys.executable)
    console = exe.with_name(exe.name.lower().replace("pythonw", "python"))
    return [str(console if console.is_file() else exe), "-u", str(ROOT / "tools" / name), *arguments]


@dataclass
class Job:
    """The one thing that runs: an installation, the game, an update."""
    title: str
    process: subprocess.Popen | None = None  # None: a thread of the launcher does it
    phase: str = ""  # the installer's last "==> ..." line
    progress: int = -1  # that phase's percentage, -1 when it does not say
    error: str = ""  # what it said went wrong
    stopped: bool = False  # by the player: no failure to report

    def read(self, line: str) -> bool:
        """What a line of its output says; True when that is something the page shows."""
        before = self.phase, self.progress
        if line.startswith("==> "):
            self.phase, self.progress = line[4:].strip(), -1
        elif match := PROGRESS.match(line):
            done, total, percent = match.groups()
            self.progress = int(percent) if percent else 100 * int(done) // max(int(total), 1)
        elif line.startswith("ERROR: "):
            self.error = line[7:]
        elif self.error and self.error.count("\n") < 8:  # a message of several lines
            self.error += line
        return before != (self.phase, self.progress)

    def step(self) -> int:
        """The installation's step it is at, -1 for none."""
        return next((index for index, starts in enumerate(STEPS.values()) if self.phase.startswith(starts)), -1)


class Launcher:
    """The state behind the page and the window. Worker threads change it under `changed` and notify the event streams."""

    def __init__(self, token: str | None = None) -> None:
        self.work = work_dir()
        self.local = self.work / "local"
        self.root = profiles_root()  # <folder>/save in a portable installation, None in a Git checkout
        adopt_saves()
        self.token = token or secrets.token_hex(16)
        self.changed = threading.Condition()
        self.lines: list[str] = []  # the console; line number = first + index
        self.first = 0
        self.revision = 0  # bumped whenever the page should read the state again
        self.job: Job | None = None
        self.failure = {"title": "", "text": ""}  # the last job's, until the next one starts
        self.updates: dict = {"note": "Not checked yet.", "behind": False, "new": []}
        self.clients = 0
        self.client_seen = time.monotonic()
        self.restart: list[str] | None = None  # set to the new launcher's arguments after an update
        self.front = 0  # bumped when the launcher is started again: the open window comes to the front
        self.missing = ""  # what the installation lacks, for the page's alert
        self.mod = ""  # the last one asked for
        self.compiler: dict = {}  # the offer to download the C++ compiler, when Windows has none
        self.components: list[dict] = []  # what builds the game on Windows, and whether it is there
        self.window_build = threading.Lock()  # one at a time
        self.game_started: float | None = None
        self.presence = discord_presence.Presence(DISCORD_APPLICATION_ID, report=lambda text: self.write(text + "\n")) if DISCORD_APPLICATION_ID else None
        self.check()

    def check(self) -> None:
        """What the installation lacks, `missing` and `compiler`, and its `components`."""
        folder, tools = self.work / "toolchain", {}
        try:
            tools = install.check_prerequisites(self.work, self.work / "build", 0)
            problems, compiler = [], False
        except install.SetupError as error:
            problems, compiler = getattr(error, "problems", [str(error)]), getattr(error, "compiler", False)
        if os.name == "nt":
            self.components = [
                {"name": "Microsoft's C++ Build Tools", "ready": not compiler,
                 "text": f"The C++ library and the Windows SDK, about {portable_toolchain.DOWNLOAD_MB} MB." if compiler else
                         "Those of Visual Studio." if tools.get("studio") else f"In {folder}."},
                {"name": "Clang and Ninja", "ready": portable_toolchain.clang_ready(self.work / "clang"),
                 "text": f"They build the game in minutes, about {portable_toolchain.CLANG_MB} MB."}]
        self.missing = "\n".join([*problems, "Install what is missing, then start the launcher again."]) if problems else ""
        if not compiler:
            self.compiler = {}
        elif not self.compiler:
            self.compiler = {"text": f"No C++ compiler found. The launcher can download Microsoft's C++ Build Tools and CMake "
                                     f"into {folder}. Nothing is installed on the system; deleting the folder removes them.",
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
        """A line of the console."""
        with self.changed:
            self.lines.append(text)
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

    def remember(self, **choices) -> None:
        """Keep the launcher's own choices in launcher.json, with the ones already there."""
        with self.changed:
            self.local.mkdir(parents=True, exist_ok=True)
            (self.local / "launcher.json").write_text(json.dumps({**self.saved(), **choices}, indent=2) + "\n", encoding="utf-8")

    def profiles(self) -> list[str]:
        return profiles(self.root or self.local / "profiles")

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

    def settings(self) -> list[dict]:
        """The lines of settings.ini, and the launcher's own settings."""
        items = parse_settings(current_settings(SETTINGS.read_text(encoding="utf-8"))) if SETTINGS.is_file() else []
        # A setting newer than the player's settings.ini (the game writes the file only when F1 changes something) shows
        # with the game's default, and saving it adds its line. Without the file (before the game's first start), none.
        if present := {item["key"] for item in items if "key" in item}:
            items += [item for item in default_settings() if item["key"] not in present]
        for item in items:  # a language the disc lacks is its first one in the game
            if item.get("key") == "language" and (spoken := versions.languages(self.local / "disc")) and item["value"] not in spoken:
                item["value"] = spoken[0]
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
                f"the next update has to translate and build the whole game again ({'5-30' if os.name == 'nt' else '30-90'} minutes) instead of "
                "only what changed.")

    def state(self) -> dict:
        """What the page and the window show, in the launcher's language; `text` translates their own words."""
        words = self.words()
        steps, job = install_status(self.work), self.job or Job("")

        def say(text: str) -> str:
            return translate(text, words)

        return {
            "iso": str(install.recorded_iso(self.local) or ""), "work": str(self.work),
            "steps": {say(step): done for step, done in steps.items()}, "step": job.step(),
            # After a purge the game plays without its translated code; the next update makes it again.
            "ready": all(done for step, done in steps.items() if step != "Game code generated"),
            "purge": say(self.purge_offer(steps.get("Game built", False))),
            "missing": "\n".join(map(say, self.missing.split("\n"))),
            "compiler": {key: say(text) for key, text in self.compiler.items()},
            "components": [{"name": say(part["name"]), "text": say(part["text"]), "ready": part["ready"]} for part in self.components],
            "running": say(job.title), "phase": say(job.phase), "progress": job.progress,
            "playing": job.title == "Game", "failure": {key: say(text) for key, text in self.failure.items()},
            "profiles": self.profiles(), "profile": self.profile(), "saves": str(self.root or ""),
            "settings": self.settings(), "settings_stamp": SETTINGS.stat().st_mtime_ns if SETTINGS.is_file() else 0,
            "table": settings_table(words, versions.languages(self.local / "disc")), "language": self.language(), "text": words,
            "mods": [mod | {"text": say(mod["text"]), "size": say(mod.get("size", "")), "coming": job.title == "Mod download" and mod["id"] == self.mod} for mod in launcher_mods.mods()],
            "mods_folder": str(launcher_mods.FOLDER),
            "version": updates.installed_version(), "changelog": updates.changelog_entries(updates.installed_changelog()),
            "updates": self.updates | {"note": say(self.updates["note"]),
                                       "new": [[words.get(text, text) for text in entry] for entry in self.updates["new"]]},
            "build": BUILD, "front": self.front, "windows": os.name == "nt"}  # where Clang makes the build short

    # --- Jobs ---------------------------------------------------------------

    def begin(self, title: str) -> Job:
        """One job at a time."""
        with self.changed:
            if self.job:
                raise ValueError(f"{self.job.title} is still running.")
            self.failure = {"title": "", "text": ""}
            self.job = job = Job(title)
        self.write(f"\n=== {title} ===\n")
        self.touch()
        return job

    def end(self, job: Job, success: bool) -> None:
        if not success and not job.stopped:
            self.failure = {"title": job.title, "text": job.error.strip()}
        self.job = None
        self.touch()

    def start(self, title: str, command: list[str], done=None) -> None:
        """Run a command, its output in the console; done(exit code) follows."""
        job = self.begin(title)
        try:
            job.process = processes.start(command, apart=True, cwd=ROOT, env=dict(os.environ, PYTHONUTF8="1"), stdin=subprocess.DEVNULL,
                                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, encoding="utf-8", errors="replace")
        except OSError:
            self.end(job, True)  # the caller reports it
            raise

        def pump() -> None:
            with job.process as process:
                for line in process.stdout:
                    if job.read(line):
                        self.touch()
                    self.write(line)
            code = process.returncode
            self.write(f"=== finished, exit code {code} ===\n")
            self.end(job, code == 0)
            if done:
                done(code)
                self.touch()

        threading.Thread(target=pump, daemon=True).start()

    def stop(self) -> None:
        """Stop the running command and everything it started (the game is a grandchild)."""
        job = self.job
        if not job or not job.process or job.process.poll() is not None:
            return
        job.stopped = True
        if os.name == "nt":
            processes.run(["taskkill", "/PID", str(job.process.pid), "/T", "/F"], capture_output=True)
        else:
            os.killpg(job.process.pid, signal.SIGTERM)

    # --- Commands -----------------------------------------------------------

    def install(self, iso: str = "", download_compiler: bool = False) -> None:
        """The installation; with `download_compiler`, the player accepted Microsoft's licence terms."""
        version = updates.installed_version()

        def done(code: int) -> None:
            self.remember(**{"built" if code == 0 else "tried": version})
            self.check()
            threading.Thread(target=self.build_window, daemon=True).start()  # the compiler may have come with it

        self.start("Installation", tool("install.py", "--iso", iso.strip(), *["--download-compiler"] * download_compiler), done)

    def update_unfinished(self) -> bool:
        """Whether the game is still the one from before an update: this launcher is new, but nothing built the game since."""
        game, saved = install.find_game(self.work / "build"), self.saved()
        if not PORTABLE or not game:
            return False  # in a Git copy, the player pulls and builds when they want to
        if "built" in saved:
            return saved["built"] != updates.installed_version()
        return game.stat().st_mtime < updates.CHANGELOG.stat().st_mtime  # built before the launcher kept the version

    def finish_update(self) -> bool:
        """Build the game an update left behind, once: an installation that failed or was stopped waits for the player."""
        if not self.update_unfinished() or not install_status(self.work)["ISO found"]:
            return False  # without its disc the page asks for it, and Install builds the new game
        if self.saved().get("tried") != updates.installed_version():
            self.install()
            return True
        self.failure = {"title": "Installation", "text": "The game is still the one from before the update: press Build again."}
        return False

    def licence(self) -> str:
        """The address of Microsoft's licence terms, which the player accepts by downloading the compiler."""
        if not self.compiler.get("licence"):
            raise ValueError("Microsoft's licence terms could not be read yet.")
        return self.compiler["licence"]

    def open_licence(self) -> None:
        webbrowser.open(self.licence())

    def download_compiler(self, iso: str) -> None:
        self.licence()
        self.install(iso, download_compiler=True)

    def install_components(self) -> None:
        """Download what builds the game, and nothing else; the page shows Microsoft's licence terms before."""
        if self.compiler:
            self.licence()
        self.start("System components", tool("install.py", "--components", *["--download-compiler"] * bool(self.compiler)),
                   lambda _code: self.check())

    def purge(self) -> None:
        self.start("Freeing disk space", tool("install.py", "--purge"))

    def play(self, profile: str) -> None:
        self.known(profile)
        self.select(profile)
        started = time.time()
        self.start("Game", tool("project.py", "run", "--echo", "--status-ms", "5000", "--profile", profile), lambda code: self.show_presence())
        self.game_started = started
        self.show_presence()

    def show_presence(self) -> None:
        """Discord's "Playing" line while the game runs, when the player asked for it."""
        if self.presence:
            job = self.job
            playing = job is not None and job.title == "Game" and self.saved().get("discord") is True
            self.presence.show(self.game_started if playing else None)

    def known(self, profile: str) -> None:
        if profile not in self.profiles():
            raise ValueError("Unknown save profile.")

    def select(self, profile: str) -> None:
        if profile in self.profiles() and self.local.is_dir():
            self.remember(profile=profile)

    def new_profile(self, name: str, saves: str = "", unlocked: bool = False) -> None:
        """A new profile, empty or holding a copy of the saves in the folder `saves`; `unlocked`, with everything
        unlocked in the copy, of the selected profile's saves when `saves` is empty."""
        name = name.strip()
        # Whatever the case: on Windows, "max" is the folder of "Max".
        if not PROFILE_NAME.fullmatch(name) or name.casefold() in map(str.casefold, self.profiles()):
            raise ValueError("Use a new name made of letters, digits, spaces, - and _ (40 at most).")
        target = profile_dir(name, self.local, self.root)
        source = Path(saves.strip().strip('"')) if saves.strip() else profile_dir(self.profile(), self.local, self.root) if unlocked else None
        if source and not saves.strip() and not (source / "saves").is_dir():
            raise ValueError(NO_SAVE_TO_UNLOCK)
        if source:
            try:
                copy_saves(source, target, unlocked)
            except (ValueError, OSError):
                shutil.rmtree(target, ignore_errors=True)  # no half-copied profile
                raise
        (target / "saves").mkdir(parents=True, exist_ok=True)
        self.select(name)

    def open_profile(self, profile: str) -> None:
        self.known(profile)
        folder = profile_dir(profile, self.local, self.root)
        # A Git checkout's default profile shares its folder with the work files.
        desktop.open_folder(folder / "saves" if folder == self.local else folder)

    def show_window(self) -> None:
        """The launcher was started again: its open window comes to the front."""
        self.front += 1
        self.touch()

    def save_settings(self, values: dict) -> None:
        clean = {str(key): str(value).replace("\n", " ").strip() for key, value in values.items()}
        own = {}  # the launcher's own, in launcher.json
        if name := clean.pop("launcher_language", None):
            own["language"] = next((code for code, language in LANGUAGES.items() if language["name"] == name), self.language())
        if discord := clean.pop("discord", None):
            own["discord"] = discord == "true"
        with self.changed:  # one request at a time reads the file and writes it back
            if own:
                self.remember(**own)
            if clean and SETTINGS.is_file():
                clean = swap_buttons(clean, self.settings())
                SETTINGS.write_text(apply_settings(current_settings(SETTINGS.read_text(encoding="utf-8")), clean), encoding="utf-8")
        if own:
            self.show_presence()
            self.touch()  # every open window draws itself again, in the new language

    # --- Mods ---------------------------------------------------------------

    def download_mod(self, name: str) -> None:
        if name not in (mod["id"] for mod in launcher_mods.CATALOG):
            raise ValueError(f"Unknown mod: {name}")
        # A download that was stopped did not tidy up after itself.
        self.start("Mod download", tool("launcher_mods.py", "--install", name),
                   lambda _code: shutil.rmtree(launcher_mods.FOLDER / launcher_mods.PARTS, ignore_errors=True))
        self.mod = name

    def turn_mod(self, name: str, on: bool) -> None:
        launcher_mods.turn(name, on)
        self.touch()

    # --- Updates ------------------------------------------------------------

    def check_updates(self) -> None:
        found = updates.update_state()
        if "error" in found:
            self.updates = {"note": found["error"], "behind": False, "new": []}
        elif not found["behind"]:
            self.updates = {"note": "Up to date.", "behind": False, "new": []}
        else:
            self.updates = {"zip": "", "exe": "", **found, "note": "An update is available.",
                            "new": found["new"] or [("Technical changes", "Nothing a player would notice.")]}
        self.touch()

    def update(self) -> None:
        """Bring the project up to date, then let a new launcher (this file may have changed) rebuild the game."""
        if (ROOT / ".git").exists():
            self.start("Update", ["git", "pull", "--ff-only"], lambda code: self.updated() if code == 0 else None)
            return
        if not self.updates.get("zip") and not self.job:
            raise ValueError("Check for updates first.")
        threading.Thread(target=self.download_update, args=(self.begin("Update"),), daemon=True).start()

    def download_update(self, job: Job) -> None:
        archive, exe = self.updates["zip"], updates.launcher_exe()
        program = self.updates["exe"] if exe else ""
        success = False
        try:
            self.write(f"Downloading {archive}\n" + (f"Downloading {program}\n" if program else ""))
            source, new_exe = updates.fetch(archive), updates.fetch(program) if program else b""  # both before anything changes
            if new_exe:
                updates.replace_exe(new_exe, exe)  # first: it checks the download before it touches anything
                self.write(f"{exe.name} replaced.\n")
            written, removed = updates.sync_zip(source, ROOT)
            self.write(f"{written} files changed, {removed} removed.\n")
            self.updated()
            success = True
        except (OSError, ValueError, zipfile.BadZipFile) as error:
            self.write(f"The update did not go through: {error}\n")
            job.error = str(error)
        finally:
            self.end(job, success)

    def updated(self) -> None:
        self.restart = ["--install"] if install_status(self.work)["ISO found"] else []

    def replace_old_exe(self) -> None:
        """A BurnoutDominator.exe from before the launcher had a window of its own started this version: put this
        version's in place, as an update now does."""
        url = f"https://github.com/{updates.REPOSITORY}/releases/download/v{updates.installed_version()}/BurnoutDominator.exe"
        try:
            updates.replace_exe(updates.fetch(url), updates.launcher_exe())
            self.write("BurnoutDominator.exe was updated: from its next start, the launcher opens in a window of its own.\n")
        except (OSError, ValueError) as error:
            self.write(f"BurnoutDominator.exe could not be updated: {error}\n")

    def build_window(self) -> None:
        """A Git copy's own window (launcher_window.py), when its sources are newer than it: ready for the next start."""
        with self.window_build:
            if self.missing or self.compiler or not launcher_window.outdated(self.work):
                return
            built = processes.run(tool("launcher_window.py"), env=dict(os.environ, BDR_WORK_DIR=str(self.work), PYTHONUTF8="1"),
                                  stdin=subprocess.DEVNULL, capture_output=True, encoding="utf-8", errors="replace")
        self.write("The launcher's own window is built: it opens from the next start.\n" if built.returncode == 0 else
                   f"The launcher's own window could not be built: {self.local / 'logs' / 'launcher-window.log'}\n")

    # --- Requests -----------------------------------------------------------

    def command(self, name: str, body: dict) -> dict:
        """One request of the page; the answer is the new state, or {"error": text}."""
        def given(key: str) -> str:
            return str(body.get(key, ""))

        commands = {
            "state": lambda: None,
            "browse": lambda: {"path": desktop.choose(False, self.words())},
            "browse-saves": lambda: {"path": desktop.choose(True, self.words())},
            "install": lambda: self.install(given("iso")),
            "download-compiler": lambda: self.download_compiler(given("iso")),
            "components": self.install_components,
            "licence": self.open_licence,
            "purge": self.purge,
            "play": lambda: self.play(given("profile")),
            "stop": self.stop,
            "front": self.show_window,
            "select": lambda: self.select(given("profile")),
            "new-profile": lambda: self.new_profile(given("name"), given("saves"), given("unlocked") == "true"),
            "open-profile": lambda: self.open_profile(given("profile")),
            "settings": lambda: self.save_settings(dict(body.get("values", {}))),
            "download-mod": lambda: self.download_mod(given("mod")),
            "turn-mod": lambda: self.turn_mod(given("mod"), given("on") == "true"),
            "open-mods": lambda: desktop.open_folder(launcher_mods.FOLDER),
            "check-updates": lambda: threading.Thread(target=self.check_updates, daemon=True).start(),
            "update": self.update,
        }
        if name not in commands:
            return {"error": f"Unknown command: {name}"}
        try:
            return commands[name]() or self.state()
        except (ValueError, OSError) as error:
            return {"error": translate(str(error), self.words())}
