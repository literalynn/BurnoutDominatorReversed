import contextlib
import io
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import unittest
import urllib.error
import urllib.request
import zipfile
from http.server import ThreadingHTTPServer
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import launcher  # noqa: E402
import launcher_app  # noqa: E402
import launcher_settings  # noqa: E402
import launcher_updates as updates  # noqa: E402
import launcher_window  # noqa: E402
import project  # noqa: E402
import unlock_save  # noqa: E402

SETTINGS = """# Burnout Dominator Reversed settings.

# Picture shape: 4:3, 16:9 or stretch.
# Second line of the same comment.
aspect = 4:3
smooth_scaling = true

# Sound volume in percent.
volume = 20
gamepad_mappings =
"""


def archive(files: dict[str, str]) -> bytes:
    data = io.BytesIO()
    with zipfile.ZipFile(data, "w") as output:
        for name, text in files.items():
            output.writestr(name, text)
    return data.getvalue()


class LauncherTests(unittest.TestCase):
    def setUp(self):
        # A launcher of its own: an empty work folder.
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        patch = mock.patch.object(launcher_app, "work_dir", lambda: Path(work.name))
        patch.start()
        self.addCleanup(patch.stop)

    def test_settings_are_read_in_file_order_with_their_comments(self):
        items = launcher_settings.parse_settings(SETTINGS)
        self.assertEqual(items[0]["comment"], "Burnout Dominator Reversed settings.")
        self.assertEqual(items[1]["comment"], "Picture shape: 4:3, 16:9 or stretch. Second line of the same comment.")
        self.assertEqual([(i["key"], i["value"]) for i in items if "key" in i],
                         [("aspect", "4:3"), ("smooth_scaling", "true"), ("volume", "20"), ("gamepad_mappings", "")])

    def test_saving_changes_values_and_keeps_everything_else(self):
        text = launcher_settings.apply_settings(SETTINGS, {"aspect": "16:9", "volume": "55"})
        self.assertEqual(text, SETTINGS.replace("aspect = 4:3", "aspect = 16:9").replace("volume = 20", "volume = 55"))
        self.assertEqual(launcher_settings.apply_settings(SETTINGS, {}), SETTINGS)
        # A setting newer than the file gets a line at its end.
        self.assertEqual(launcher_settings.apply_settings(SETTINGS, {"language": "french"}), SETTINGS + "language = french\n")

    def test_a_setting_the_file_lacks_shows_with_its_default(self):
        with tempfile.TemporaryDirectory() as temp:
            settings = Path(temp) / "settings.ini"
            settings.write_text("aspect = 4:3\n", encoding="utf-8")
            with mock.patch.object(launcher_app, "SETTINGS", settings):
                app = launcher.Launcher("token")
                self.assertIn({"key": "language", "value": "english"}, app.state()["settings"])
                app.save_settings({"language": "german"})
                self.assertEqual(settings.read_text(encoding="utf-8"), "aspect = 4:3\nlanguage = german\n")
                self.assertIn({"key": "language", "value": "german"}, app.state()["settings"])
                with mock.patch.object(launcher_app.versions, "languages", return_value=["japanese"]):
                    state = app.state()  # the game speaks what its disc has
                self.assertIn({"key": "language", "value": "japanese"}, state["settings"])
                self.assertEqual([row["select"] for column in state["table"]["columns"] for group in column
                                  for row in group["rows"] if row["key"] == "language"], [["japanese"]])

    def test_the_gamepads_buttons_change_places(self):
        source = (ROOT / "ps2xRuntime" / "src" / "lib" / "host_settings.cpp").read_text(encoding="utf-8")
        names = re.search(r"&gamepadButtonNames\(\)\s*\{.*?names = \{(.*?)\};", source, re.S).group(1)
        self.assertEqual(re.findall(r'"(\w+)"', names), launcher_settings.GAMEPAD_BUTTONS)
        with tempfile.TemporaryDirectory() as temp:
            settings = Path(temp) / "settings.ini"
            settings.write_text("aspect = 4:3\nswap_triggers = true\n", encoding="utf-8")  # 1.7.0's
            with mock.patch.object(launcher_app, "SETTINGS", settings):
                app = launcher.Launcher("token")
                self.assertIn({"key": "pad_r1", "value": "RT"}, app.state()["settings"])
                app.save_settings({"pad_cross": "RT"})  # R1's: R1 takes the cross's A
                self.assertEqual(settings.read_text(encoding="utf-8"),
                                 "aspect = 4:3\npad_l1 = LT\npad_r1 = A\npad_l2 = LB\npad_r2 = RB\npad_cross = RT\n")

    def test_settings_saved_at_the_same_moment_are_all_kept(self):
        # The page saves each change with a request of its own, and the server answers requests in parallel.
        with tempfile.TemporaryDirectory() as temp:
            file = Path(temp) / "settings.ini"
            keys = [f"key{number}" for number in range(24)]
            file.write_text("".join(f"{key} = old\n" for key in keys), encoding="utf-8")
            with mock.patch.object(launcher_app, "SETTINGS", file):
                app = launcher.Launcher("token")
                threads = [threading.Thread(target=app.save_settings, args=({key: "new"},)) for key in keys]
                for thread in threads:
                    thread.start()
                for thread in threads:
                    thread.join()
            self.assertEqual(file.read_text(encoding="utf-8"), "".join(f"{key} = new\n" for key in keys))

    def test_update_shows_the_changelog_entries_the_installed_version_lacks(self):
        local = "# Changelog\n\n## 1.0.0 (November 10, 2026)\n\n- The launcher.\n"
        remote = "# Changelog\n\n## 1.1.0 (December 1, 2026)\n\n- Faster.\n- Nicer.\n\n## 1.0.0 (November 10, 2026)\n\n- The launcher.\n"
        self.assertEqual(updates.new_entries(local, remote), [("1.1.0 (December 1, 2026)", "- Faster.\n- Nicer.")])
        self.assertEqual(updates.new_entries(remote, remote), [])
        self.assertLess(updates.version_key("1.9.0"), updates.version_key("v1.10.0"))

    def test_profiles_have_their_own_save_folders(self):
        with tempfile.TemporaryDirectory() as temp:
            local = Path(temp)
            self.assertEqual(launcher_app.profiles(local / "profiles"), ["Default"])
            (local / "profiles" / "Second run" / "saves").mkdir(parents=True)
            (local / "profiles" / "bad;name").mkdir()
            self.assertEqual(launcher_app.profiles(local / "profiles"), ["Default", "Second run"])
        self.assertEqual(project.save_dir(None), project.LOCAL / "saves")
        self.assertEqual(project.save_dir("Default"), project.LOCAL / "saves")
        self.assertEqual(project.save_dir("Second run"), project.LOCAL / "profiles" / "Second run" / "saves")
        with self.assertRaises(RuntimeError):
            project.save_dir("../elsewhere")

    def test_a_portable_installation_keeps_its_saves_in_its_save_folder(self):
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp).resolve()
            local, root = folder / "work" / "local", folder / "save"
            with mock.patch.dict("os.environ", {"BDR_PORTABLE": str(folder)}):
                self.assertEqual(project.profiles_root(), root)
                self.assertEqual(project.save_dir(None), root / "Default" / "saves")
                self.assertEqual(project.save_dir("Second run"), root / "Second run" / "saves")
            # Saves from before the save folder existed move into it, once; what is already there stays.
            for name in ("saves/BESLES-54627-BD/progress", "states/quick.bdrstate", "profiles/Second run/saves/BESLES-54627-BD/progress"):
                (local / name).parent.mkdir(parents=True, exist_ok=True)
                (local / name).write_text(name, encoding="utf-8")
            (root / "Second run").mkdir(parents=True)
            project.adopt_saves(local, root)
            self.assertEqual((root / "Default" / "saves" / "BESLES-54627-BD" / "progress").read_text(encoding="utf-8"),
                             "saves/BESLES-54627-BD/progress")
            self.assertTrue((root / "Default" / "states" / "quick.bdrstate").is_file())
            self.assertFalse((local / "saves").exists())
            self.assertTrue((local / "profiles" / "Second run" / "saves" / "BESLES-54627-BD" / "progress").is_file())
            self.assertEqual(launcher_app.profiles(root), ["Default", "Second run"])
            project.adopt_saves(local, root)
            project.adopt_saves(local, None)  # a Git checkout: nothing moves
            self.assertEqual(sorted(path.name for path in root.iterdir()), ["Default", "Second run"])

    def test_a_new_profile_can_start_with_a_copy_of_saves(self):
        with tempfile.TemporaryDirectory() as temp:
            temp = Path(temp)
            save = temp / "elsewhere" / "local" / "saves" / "BESLES-54627-BD"
            save.mkdir(parents=True)
            (save / "icon.sys").write_bytes(b"icon")
            (save / "BESLES-54627-BD").write_bytes(b"progress")
            (temp / "elsewhere" / "local" / "states").mkdir()
            (temp / "elsewhere" / "local" / "states" / "quick.bdrstate").write_bytes(b"state")
            # What a player may point at: another installation's local folder, a memory card folder, one save.
            for number, source in enumerate((save.parents[1], save.parent, save)):
                launcher_app.copy_saves(source, temp / f"profile{number}")
                self.assertEqual((temp / f"profile{number}" / "saves" / "BESLES-54627-BD" / "BESLES-54627-BD").read_bytes(), b"progress")
            self.assertTrue((temp / "profile0" / "states" / "quick.bdrstate").is_file())
            self.assertFalse((temp / "profile1" / "states").exists())
            with self.assertRaises(ValueError):
                launcher_app.copy_saves(temp / "elsewhere", temp / "profile9")
            self.assertTrue((save / "icon.sys").is_file())  # copied, not moved

            app = launcher.Launcher("token")
            app.local = temp / "local"
            app.local.mkdir()
            app.new_profile("Imported", f'"{save.parent}"')  # as Explorer's "Copy as path" gives it
            self.assertEqual(app.profile(), "Imported")
            self.assertTrue((app.local / "profiles" / "Imported" / "saves" / "BESLES-54627-BD" / "icon.sys").is_file())
            with self.assertRaises(ValueError):
                app.new_profile("Broken", str(temp / "nowhere"))
            with self.assertRaises(ValueError):
                app.new_profile("imported", str(save))  # the same folder on Windows
            self.assertTrue((app.local / "profiles" / "Imported" / "saves" / "BESLES-54627-BD" / "icon.sys").is_file())
            self.assertEqual(app.profiles(), ["Default", "Imported"])

    def test_a_new_profile_can_have_everything_unlocked(self):
        def progress(save: bytes, slot: int) -> tuple:
            at = unlock_save.SLOTS[slot] + unlock_save.PROGRESS
            return struct.unpack_from("<I", save, at)[0], save[at + 4:at + 92], save[at + 0x103:at + 0x106], save[at + 0x108:at + 0x10C], \
                save[at + 0x15C:at + 0x164], struct.unpack_from("<50Q", save, at + 0x3700)
        self.assertEqual(unlock_save.track_id("RK_25_V1"), 0xB21CBE5B6B9D4000)  # as in the game's memory
        # A file with a profile in its first and third places, the first with two awards and a track already met.
        met = unlock_save.track_id("RK_04_V2")
        save = bytearray(unlock_save.HEADER[1])
        struct.pack_into("<4I", save, 0, *unlock_save.HEADER)
        for slot in (0, 2):
            struct.pack_into("<I", save, unlock_save.SLOTS[slot], 0x2F)
        struct.pack_into("<Q", save, unlock_save.SLOTS[0] + unlock_save.PROGRESS + 0x128, 0b11)
        struct.pack_into("<Q", save, unlock_save.SLOTS[0] + unlock_save.PROGRESS + 0x3700, met)
        with self.assertRaises(ValueError):
            unlock_save.unlock(bytes(save))  # its checksums are wrong
        for at, start, end in ((0x10, 0x1C, 0xDC), (0x14, 0xDC, None), (0x18, 0, 0x18)):
            struct.pack_into("<I", save, at, unlock_save.checksum(save[start:end]))
        with tempfile.TemporaryDirectory() as temp:
            app = launcher.Launcher("token")
            app.local = Path(temp) / "local"
            app.local.mkdir()
            with self.assertRaisesRegex(ValueError, "no save of the game"):
                app.new_profile("Too soon", "", True)
            with self.assertRaisesRegex(ValueError, "folder does not exist"):
                app.new_profile("Mistyped", str(Path(temp) / "nowhere"), True)
            card = app.local / "saves" / "BESLES-54627-BD"
            card.mkdir(parents=True)
            (app.local / "states").mkdir()
            (card / "icon.sys").write_bytes(b"icon")
            (card / card.name).write_bytes(save)
            app.command("new-profile", {"name": "All", "saves": "", "unlocked": "true"})
            self.assertEqual(app.profiles(), ["Default", "All"])
            self.assertEqual((card / card.name).read_bytes(), save)  # the player's own is as it was
            self.assertFalse((app.local / "profiles" / "All" / "states").exists())
            made = (app.local / "profiles" / "All" / "saves" / card.name / card.name).read_bytes()
        self.assertTrue(unlock_save.is_save(made))
        for slot, points in ((0, 7540), (2, 7500)):
            self.assertEqual(struct.unpack_from("<I", made, unlock_save.SLOTS[slot] + 0x38F8)[0], unlock_save.slot_sum(made, unlock_save.SLOTS[slot]))
            total, events, shown, cars, tracks, ids = progress(made, slot)
            self.assertEqual((total, events, shown, cars, tracks), (points, b"\x06" * 88, bytes((75, 88, 88)), b"\xff\xff\xff\x3f", b"\xff\xff\xff" + bytes(5)))
            self.assertEqual(set(ids), {0, *map(unlock_save.track_id, unlock_save.TRACKS)})
        self.assertEqual(progress(made, 0)[5][0], met)  # the list keeps its order
        self.assertEqual(made[unlock_save.SLOTS[1]:unlock_save.SLOTS[2]], bytes(unlock_save.SLOT_SIZE))  # no profile there

    @unittest.skipUnless(shutil.which("git"), "needs git")
    def test_update_check_reads_a_real_git_remote(self):
        def git(folder, *arguments):
            subprocess.run(["git", "-c", "user.name=test", "-c", "user.email=test@example.invalid", *arguments],
                           cwd=folder, check=True, capture_output=True)

        with tempfile.TemporaryDirectory() as temp:
            origin, local = Path(temp) / "origin", Path(temp) / "local"
            origin.mkdir()
            git(origin, "init", "--quiet", "--initial-branch=main")
            (origin / "CHANGELOG.md").write_text("# Changelog\n\n## 1.0.0\n\n- First.\n", encoding="utf-8")
            git(origin, "add", ".")
            git(origin, "commit", "--quiet", "-m", "one")
            git(temp, "clone", "--quiet", str(origin), str(local))
            with mock.patch.object(updates, "ROOT", local), mock.patch.object(updates, "CHANGELOG", local / "CHANGELOG.md"):
                self.assertEqual(updates.update_state(), {"behind": False, "new": []})
                (origin / "CHANGELOG.md").write_text("# Changelog\n\n## 1.1.0\n\n- Second.\n\n## 1.0.0\n\n- First.\n", encoding="utf-8")
                git(origin, "commit", "--quiet", "-am", "two")
                self.assertEqual(updates.update_state(), {"behind": True, "new": [("1.1.0", "- Second.")]})
                git(local, "pull", "--quiet", "--ff-only")  # what the Update button runs
                self.assertEqual(updates.update_state(), {"behind": False, "new": []})

    def test_portable_update_check_reads_the_latest_release(self):
        with tempfile.TemporaryDirectory() as temp:
            portable = Path(temp).resolve()
            source = portable / "source"
            source.mkdir()
            (source / "CHANGELOG.md").write_text("# Changelog\n\n## 1.0.0\n\n- First.\n", encoding="utf-8")
            pages = {updates.LATEST_RELEASE: json.dumps({"tag_name": "v1.1.0", "assets": [
                         {"name": "BurnoutDominator.exe", "browser_download_url": "https://example.invalid/exe"},
                         {"name": "source.zip", "browser_download_url": "https://example.invalid/source.zip"}]}).encode(),
                     f"https://raw.githubusercontent.com/{updates.REPOSITORY}/v1.1.0/CHANGELOG.md":
                         b"# Changelog\n\n## 1.1.0\n\n- Second.\n\n## 1.0.0\n\n- First.\n"}
            with mock.patch.object(updates, "ROOT", source), mock.patch.object(updates, "CHANGELOG", source / "CHANGELOG.md"), \
                    mock.patch.object(updates, "PORTABLE", portable):
                self.assertEqual(updates.update_state(pages.__getitem__),
                                 {"behind": True, "new": [("1.1.0", "- Second.")], "zip": "https://example.invalid/source.zip",
                                  "exe": "https://example.invalid/exe"})
                pages[updates.LATEST_RELEASE] = json.dumps({"tag_name": "v1.0.0", "assets": []}).encode()
                self.assertEqual(updates.update_state(pages.__getitem__), {"behind": False, "new": []})
                self.assertIn("error", updates.update_state(lambda url: (_ for _ in ()).throw(OSError("offline"))))
            # A copy that is neither a Git checkout nor a portable installation is not replaced file by file.
            with mock.patch.object(updates, "ROOT", source), mock.patch.object(updates, "PORTABLE", None):
                self.assertIn("error", updates.update_state(pages.__getitem__))

    def test_an_update_rewrites_only_the_files_that_changed(self):
        with tempfile.TemporaryDirectory() as temp:
            target = Path(temp) / "source"
            self.assertEqual(updates.sync_zip(archive({"a.txt": "one", "tools/b.py": "two", "old.txt": "x"}), target), (3, 0))
            kept = (target / "a.txt").stat().st_mtime_ns
            (target / "tools" / "__pycache__").mkdir()
            (target / "tools" / "__pycache__" / "b.pyc").write_bytes(b"cache")
            self.assertEqual(updates.sync_zip(archive({"a.txt": "one", "tools/b.py": "three", "new.txt": "n"}), target), (2, 1))
            self.assertEqual((target / "a.txt").stat().st_mtime_ns, kept)
            self.assertEqual((target / "tools" / "b.py").read_text(), "three")
            self.assertFalse((target / "old.txt").exists())
            self.assertTrue((target / "tools" / "__pycache__" / "b.pyc").exists())
            with self.assertRaises(ValueError):
                updates.sync_zip(archive({"../outside.txt": "no"}), target)
            self.assertFalse((Path(temp) / "outside.txt").exists())

    def test_an_update_that_stops_halfway_is_not_taken_for_installed(self):
        with tempfile.TemporaryDirectory() as temp:
            target = Path(temp) / "source"
            updates.sync_zip(archive({"CHANGELOG.md": "## 1.0.0", "tools/b.py": "one"}), target)
            with mock.patch.object(Path, "write_bytes", side_effect=OSError(28, "No space left on device")), \
                    self.assertRaises(OSError):
                updates.sync_zip(archive({"CHANGELOG.md": "## 1.1.0", "tools/b.py": "two"}), target)
            order = []
            with mock.patch.object(Path, "write_bytes", lambda path, data: order.append(path.name)):
                updates.sync_zip(archive({"CHANGELOG.md": "## 1.1.0", "tools/b.py": "two"}), target)
            self.assertEqual(order, ["b.py", "CHANGELOG.md"])

    def test_a_portable_update_replaces_the_program_and_the_source(self):
        with tempfile.TemporaryDirectory() as temp:
            portable = Path(temp).resolve()
            source, exe = portable / "source", portable / "BurnoutDominator.exe"
            source.mkdir()
            exe.write_bytes(b"MZ old")
            pages = {"https://example.invalid/source.zip": archive({"CHANGELOG.md": "## 1.1.0\n"}), "https://example.invalid/exe": b"MZ new"}
            app = launcher.Launcher("token")
            app.updates |= {"behind": True, "zip": "https://example.invalid/source.zip", "exe": "https://example.invalid/exe"}
            downloads = threading.Event()  # held until the test has looked at the state during the download
            with mock.patch.object(launcher_app, "ROOT", source), mock.patch.object(updates, "launcher_exe", lambda: exe), \
                    mock.patch.object(updates, "fetch", lambda url: downloads.wait(10) and pages[url]), \
                    mock.patch.object(launcher_app, "install_status", lambda work: {"ISO found": False}):
                app.update()
                self.assertEqual(app.state()["running"], "Update")  # the launcher does not quit while it downloads
                with self.assertRaises(ValueError):
                    app.start("Game", ["no command"])
                downloads.set()
                for _ in range(200):
                    if not app.job:
                        break
                    threading.Event().wait(0.05)
            self.assertIsNone(app.job)
            self.assertEqual(app.restart, [])
            self.assertEqual((source / "CHANGELOG.md").read_text(), "## 1.1.0\n")
            self.assertEqual(exe.read_bytes(), b"MZ new")
            self.assertEqual(exe.with_name("BurnoutDominator.exe.old").read_bytes(), b"MZ old")
            # A download that is not a program changes nothing.
            with self.assertRaises(ValueError):
                updates.replace_exe(b"<html>", exe)
            self.assertEqual(exe.read_bytes(), b"MZ new")

    def test_a_launcher_finishes_an_update_that_did_not_build_the_game(self):
        with tempfile.TemporaryDirectory() as temp:
            changelog, app = Path(temp) / "CHANGELOG.md", launcher.Launcher("token")
            game = app.work / "build" / "ps2xRuntime" / "burnout_dominator.exe"
            game.parent.mkdir(parents=True)
            game.write_bytes(b"")
            changelog.write_text("## 1.1.0\n", encoding="utf-8")
            os.utime(changelog, (game.stat().st_mtime + 60,) * 2)  # the update came after the build
            exits = []
            with mock.patch.object(updates, "CHANGELOG", changelog), mock.patch.object(launcher_app, "PORTABLE", Path(temp)), \
                    mock.patch.object(launcher_app, "install_status", lambda work: {"ISO found": True}), \
                    mock.patch.object(app, "build_window"), \
                    mock.patch.object(app, "start", lambda title, command, done: done(exits.pop(0))):
                with mock.patch.object(launcher_app, "PORTABLE", None):
                    self.assertFalse(app.finish_update())  # a Git copy: the player's own business
                exits = [1]
                self.assertTrue(app.finish_update())
                self.assertFalse(app.finish_update())  # it failed: not again by itself
                self.assertIn("Build again", app.failure["text"])
                exits = [0]
                app.install()
                self.assertFalse(app.update_unfinished())
                changelog.write_text("## 1.2.0\n", encoding="utf-8")
                exits = [0]
                self.assertTrue(app.finish_update())
                self.assertFalse(app.finish_update())

    def test_the_launcher_that_an_update_starts_builds_the_game(self):
        class Installs(Exception):
            pass
        with tempfile.TemporaryDirectory() as temp, contextlib.redirect_stdout(io.StringIO()), \
                mock.patch.object(launcher, "install_status", autospec=True, return_value={"ISO found": True}), \
                mock.patch.object(launcher.Launcher, "check_updates"), mock.patch.object(launcher.Launcher, "replace_old_exe"), \
                mock.patch.object(launcher.Launcher, "install", side_effect=Installs), \
                mock.patch.object(launcher, "listen", return_value=mock.Mock(server_address=("127.0.0.1", 1))):
            arguments = ["--port", "0", "--token", "token", "--session", str(Path(temp) / "session.json"), "--install"]
            with self.assertRaises(Installs):
                launcher.serve(launcher.parse_arguments(arguments))

    def test_the_one_file_downloads_the_project_next_to_itself_and_starts_its_launcher(self):
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp).resolve() / "game"
            folder.mkdir()
            shutil.copy(ROOT / "tools" / "portable" / "BurnoutDominator.py", folder)
            # A stand-in for the project: its launcher only notes where it was told to keep everything.
            release = Path(temp) / "source.zip"
            release.write_bytes(archive({"tools/launcher.py": "import os, pathlib\n"
                                         "pathlib.Path(os.environ['BDR_PORTABLE'], 'started.txt').write_text(os.environ['BDR_PORTABLE'])\n"}))
            run = subprocess.run([sys.executable, str(folder / "BurnoutDominator.py")], capture_output=True, text=True,
                                 env={**__import__("os").environ, "BDR_SOURCE_URL": release.as_uri()})
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertEqual((folder / "started.txt").read_text(), str(folder))
            self.assertTrue((folder / "source" / "tools" / "launcher.py").is_file())

    def test_the_launcher_keeps_its_own_choices_together_and_out_of_settings_ini(self):
        app = launcher.Launcher("token")
        with tempfile.TemporaryDirectory() as temp:
            settings = Path(temp) / "settings.ini"
            settings.write_text("aspect = 4:3\n", encoding="utf-8")
            (app.local / "profiles" / "Second" / "saves").mkdir(parents=True)
            with mock.patch.object(launcher_app, "SETTINGS", settings):
                app.select("Second")
                app.save_settings({"launcher_language": "Français", "discord": "true", "aspect": "16:9"})
                self.assertEqual(settings.read_text(encoding="utf-8"), "aspect = 16:9\n")
                self.assertEqual(json.loads((app.local / "launcher.json").read_text(encoding="utf-8")),
                                 {"profile": "Second", "language": "fr", "discord": True})
                state = app.state()
            self.assertEqual(app.profile(), "Second")
            self.assertEqual((state["language"], state["text"]["Play"]), ("fr", "Jouer"))
            self.assertEqual(list(state["steps"])[0], "ISO trouvée")
            self.assertEqual(state["table"]["columns"][1][-1]["rows"][0]["label"], "Langue du lanceur")
            self.assertEqual(state["table"]["columns"][1][-1]["rows"][0]["select"],
                             ["English", "Français", "Deutsch", "Español", "Italiano", "日本語"])  # the game's languages
            self.assertEqual(state["table"]["buttons"][4], ["cross", "✕ Croix", "accélérer, valider"])
            self.assertEqual([item for item in state["settings"] if item.get("launcher")],
                             [{"key": "launcher_language", "value": "Français", "launcher": True},
                              {"key": "discord", "value": "true", "launcher": True}])
            app.save_settings({"launcher_language": "English"})
            self.assertEqual(app.saved(), {"profile": "Second", "language": "en", "discord": True})
            self.assertEqual(app.command("play", {"profile": "nobody"}), {"error": "Unknown save profile."})

    def test_the_launcher_speaks_english_until_the_player_chooses(self):
        app = launcher.Launcher("token")
        self.assertEqual(app.language(), "en")
        self.assertEqual(app.command("play", {"profile": "nobody"})["error"], "Unknown save profile.")
        app.remember(language="fr")
        self.assertEqual(app.command("play", {"profile": "nobody"})["error"], "Profil de sauvegarde inconnu.")
        app.remember(language="xx")  # a language a later version dropped
        self.assertEqual(app.language(), "en")

    def test_a_translation_falls_back_to_english_and_fills_in_what_changes(self):
        words = {"Game": "Jeu", "{} is still running.": "{} en cours : attendez la fin.", "Deleting {}": "Suppression de {}",
                 "Deleting {}, except the game in {}": "Suppression de {}, sauf le jeu dans {}"}
        self.assertEqual(launcher_settings.translate("Game", words), "Jeu")
        self.assertEqual(launcher_settings.translate("Not in the table.", words), "Not in the table.")
        self.assertEqual(launcher_settings.translate("", words), "")
        self.assertEqual(launcher_settings.translate("Game is still running.", words), "Jeu en cours : attendez la fin.")
        self.assertEqual(launcher_settings.translate("Deleting C:\\w\\build, except the game in C:\\w\\game", words),
                         "Suppression de C:\\w\\build, sauf le jeu dans C:\\w\\game")
        self.assertEqual(launcher_settings.translate("Deleting C:\\$1", words), "Suppression de C:\\$1")

    def test_every_translation_is_of_a_text_the_launcher_shows(self):
        # The tables are keyed by the English text: a line whose English changed would stop translating unnoticed.
        tools = ROOT / "tools"
        sources = "".join(path.read_text(encoding="utf-8") for path in (
            *sorted(tools.glob("launcher*.py")), tools / "launcher.html", *sorted((tools / "launcher").glob("*.cpp")), tools / "launcher_settings.json", tools / "launcher_mods.json",
            tools / "install.py"))
        sources = re.sub(r'"\s*\n\s*f?"', "", sources).replace('\\"', '"').replace("\\\\", "\\")  # literals as the program sees them
        table = json.loads((tools / "launcher_settings.json").read_text(encoding="utf-8"))  # options show capitalized
        sources += "".join(option[:1].upper() + option[1:] + "\n" for column in table["columns"] for group in column
                           for row in group["rows"] for option in row.get("choice", []) + row.get("select", []))
        every = set().union(*(language["text"] for language in launcher_settings.LANGUAGES.values()))
        for code, language in launcher_settings.LANGUAGES.items():
            if code != "en":  # a language may leave out the words it shares with English
                self.assertLessEqual(every - set(language["text"]), {"Console", "Installation"}, code)
            for english, translated in language["text"].items():
                self.assertEqual(english.count("{}"), translated.count("{}"), f"{code}: {english}")
                for piece in english.split("{}"):
                    self.assertIn(piece, sources, f"{code}: {english}")

    def test_every_list_of_values_has_its_unit(self):
        # The page writes a value and its unit side by side: without one it shows "90undefined".
        table = json.loads((ROOT / "tools" / "launcher_settings.json").read_text(encoding="utf-8"))
        for row in (row for column in table["columns"] for group in column for row in group["rows"]):
            if "select" in row or "range" in row:
                self.assertIn("unit", row, row["key"])

    def test_the_installation_says_how_far_its_step_is(self):
        job, seen = launcher_app.Job("Installation"), []
        for line in ("==> Work directory: C:/bdr-work\n", "==> Checking the ISO (only once, one to three minutes)\n", "  7 %\n", "  100 %\n",
                     "==> Building the game (2 to 15 minutes depending on the processor)\n", "-- Configuring done\n",
                     "[1/200] Building CXX object a.obj\n", "[3/200] Building CXX object b.obj\n", "[200/200] Linking\n"):
            job.read(line)
            seen.append((job.step(), job.progress))
        self.assertEqual(seen, [(-1, -1), (0, -1), (0, 7), (0, 100), (3, -1), (3, -1), (3, 0), (3, 1), (3, 100)])
        state = launcher.Launcher("token").state()  # nothing runs
        self.assertEqual((state["running"], state["phase"], state["progress"], state["step"]), ("", "", -1, -1))
        # Each step is told by the beginning of a line install.py prints.
        installer = (ROOT / "tools" / "install.py").read_text(encoding="utf-8")
        for start in (start for starts in launcher_app.STEPS.values() for start in starts):
            self.assertIn(f'"{start}', installer)

    def test_a_job_that_failed_says_why_until_the_next_one(self):
        app = launcher.Launcher("token")

        def run(code: str) -> dict:
            app.start("Installation", [sys.executable, "-c", code])
            with self.assertRaises(ValueError):
                app.start("Game", [sys.executable, "-c", ""])  # one at a time
            for _ in range(200):
                if not app.job:
                    break
                threading.Event().wait(0.05)
            return app.state()["failure"]

        self.assertEqual(run("print('ERROR: first\\nmore\\nERROR: Missing:\\n  - Git'); raise SystemExit(1)"),
                         {"title": "Installation", "text": "Missing:\n  - Git"})
        self.assertEqual(run(""), {"title": "", "text": ""})
        app.start("Installation", [sys.executable, "-c", "import time; time.sleep(30)"])
        app.stop()
        for _ in range(200):
            if not app.job:
                break
            threading.Event().wait(0.05)
        self.assertEqual(app.state()["failure"], {"title": "", "text": ""})  # the player stopped it

    def test_nothing_the_launcher_starts_opens_a_console_window(self):
        # One file starts programs for the launcher and for what it runs in its own process.
        tools = ROOT / "tools"
        for file in (*tools.glob("launcher*.py"), tools / "install.py", tools / "project.py", tools / "portable_toolchain.py",
                     tools / "discord_presence.py"):
            self.assertNotRegex(file.read_text(encoding="utf-8"), r"subprocess\.(run|Popen|call|check_\w+|getoutput|getstatusoutput)\(|os\.(system|popen|spawn)",
                                f"{file.name}: use processes.run or processes.start")

    @unittest.skipUnless(sys.platform == "win32", "Windows' console windows")
    def test_a_program_without_a_console_starts_console_programs_hidden(self):
        # As the launcher under pythonw: this Python has no console (DETACHED_PROCESS), its child must get a hidden one.
        child = "import ctypes, sys; sys.exit(ctypes.windll.user32.IsWindowVisible(ctypes.windll.kernel32.GetConsoleWindow()))"
        parent = (f"import sys; sys.path.insert(0, {str(ROOT / 'tools')!r}); import processes; "
                  f"code = processes.run([sys.executable, '-c', {child!r}]).returncode; sys.exit(code or 5 * (processes._flags() == 0))")
        self.assertEqual(subprocess.run([sys.executable, "-c", parent], creationflags=subprocess.DETACHED_PROCESS).returncode, 0)

    @unittest.skipUnless(sys.platform == "win32", "a Git copy's window is for Windows")
    def test_a_git_copy_builds_its_window_when_the_sources_are_newer(self):
        with tempfile.TemporaryDirectory() as temp:
            work = Path(temp)
            with mock.patch.object(launcher_window, "PORTABLE", None):
                self.assertFalse(launcher_window.show(work))  # the page, until there is one
                self.assertTrue(launcher_window.outdated(work))
                program = launcher_window.program(work)
                program.parent.mkdir()
                updates.replace_exe(b"MZ", program)
                self.assertFalse(launcher_window.outdated(work))
                __import__("os").utime(program, (0, 0))
                self.assertTrue(launcher_window.outdated(work))
            with mock.patch.object(launcher_window, "PORTABLE", work):  # it came with its own
                self.assertFalse(launcher_window.outdated(work) or launcher_window.show(work))

    def test_installation_steps_follow_the_files(self):
        with tempfile.TemporaryDirectory() as temp:
            work = Path(temp)
            self.assertEqual(list(launcher_app.install_status(work).values()), [False, False, False, False])
            (work / "generated").mkdir()
            (work / "generated" / "generation.json").write_text("{}", encoding="utf-8")
            self.assertEqual(launcher_app.install_status(work)["Game code generated"], True)

    def test_the_purge_is_offered_while_build_files_remain_and_the_game_stays_playable(self):
        with tempfile.TemporaryDirectory() as temp:
            app = launcher.Launcher("token")
            app.work = Path(temp)
            done = {"ISO found": True, "Disc files extracted": True, "Game code generated": False, "Game built": True}
            with mock.patch.object(launcher_app, "install_status", lambda work: done):
                self.assertEqual((app.state()["ready"], app.state()["purge"]), (True, ""))
                (app.work / "generated").mkdir()
                self.assertIn("translate and build the whole game again", app.state()["purge"])
                done["Game built"] = False
                self.assertEqual((app.state()["ready"], app.state()["purge"]), (False, ""))

    def test_the_page_and_its_commands_need_the_token_and_our_address(self):
        app = launcher.Launcher("secret")
        server = ThreadingHTTPServer(("127.0.0.1", 0), launcher.BaseHTTPRequestHandler)
        port = server.server_address[1]
        server.RequestHandlerClass = launcher.handler(app, port)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)

        def get(path, **headers):
            try:
                with urllib.request.urlopen(urllib.request.Request(f"http://127.0.0.1:{port}{path}", headers=headers), timeout=10) as response:
                    return response.status, response.read()
            except urllib.error.HTTPError as error:
                return error.code, b""

        def post(command, token, body):
            request = urllib.request.Request(f"http://127.0.0.1:{port}/api/{command}", data=json.dumps(body).encode(),
                                             headers={"X-BDR-Token": token}, method="POST")
            try:
                with urllib.request.urlopen(request, timeout=10) as response:
                    return response.status, json.loads(response.read())
            except urllib.error.HTTPError as error:
                return error.code, {}

        self.assertEqual(get("/")[0], 403)
        self.assertEqual(get("/?t=wrong")[0], 403)
        self.assertEqual(get("/?t=secret", Host="evil.example")[0], 403)
        status, page = get("/?t=secret")
        self.assertEqual(status, 200)
        self.assertIn(b'const TOKEN = "secret"', page)
        self.assertEqual(post("state", "wrong", {})[0], 403)
        status, state = post("state", "secret", {})
        self.assertEqual(status, 200)
        self.assertEqual(list(state["steps"]), ["ISO found", "Disc files extracted", "Game code generated", "Game built"])
        # Both windows draw the Settings tab from launcher_settings.json, which comes with the state.
        self.assertEqual(state["table"]["buttons"][0], ["up", "Up", "menus"])
        rows = [row for column in state["table"]["columns"] for group in column for row in group["rows"]]
        self.assertTrue(all(row["key"] and row["label"] for row in rows))
        self.assertNotIn(b"const SETTINGS", page)
        self.assertIn("error", post("play", "secret", {"profile": "no such profile"})[1])
        self.assertIn("error", post("new-profile", "secret", {"name": "../x"})[1])
        self.assertIn("error", post("no-such-command", "secret", {})[1])
        # A second start of the window asks the open one to come to the front.
        self.assertEqual(state["front"], 0)
        self.assertEqual(post("front", "secret", {})[1]["front"], 1)


if __name__ == "__main__":
    unittest.main()
