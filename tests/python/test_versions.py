"""The versions of the game in project.json; no game files are used."""
from __future__ import annotations

from pathlib import Path
import re
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import versions  # noqa: E402


class VersionTests(unittest.TestCase):
    def test_the_disc_says_its_version(self):
        self.assertEqual(versions.VERSIONS[0]["serial"], "SLES-54627")  # whose addresses the others are told from
        with tempfile.TemporaryDirectory() as temp:
            disc = Path(temp)
            self.assertIsNone(versions.of_disc(disc))
            (disc / "SYSTEM.CNF").write_bytes(b"BOOT2 = cdrom0:\\SLPM_667.39;1\r\nVER = 1.01\r\n")
            self.assertIsNone(versions.of_disc(disc))  # an extraction that stopped
            (disc / "SLPM_667.39").write_bytes(b"\x7fELF")
            self.assertEqual(versions.of_disc(disc)["region"], "Japan")
            (disc / "SYSTEM.CNF").write_bytes(b"BOOT2 = cdrom0:\\SLES_123.45;1\r\n")
            self.assertIsNone(versions.of_disc(disc))  # another game
            (disc / "SYSTEM.CNF").write_bytes(b"")
            self.assertIsNone(versions.of_disc(disc))  # a power cut

    def test_each_part_of_the_program_stays_whole_when_it_moves(self):
        for version in versions.VERSIONS:
            covered = 0
            for start, end, by in versions.ranges(version, "moved"):
                self.assertLess(start, end)
                self.assertEqual((versions.moved(version, start), versions.moved(version, end - 4)), (start + by, end - 4 + by))
                if start < 0x003BEB28:
                    covered += end - start
            # The parts only change places: together they fill the same room, but for the linker's 8 bytes of padding.
            if covered:
                places = sorted((start + by, end + by) for start, end, by in versions.ranges(version, "moved") if start < 0x003BEB28)
                self.assertLessEqual(places[-1][1] - places[0][0] - covered, 8)
                self.assertTrue(all(before[1] <= after[0] for before, after in zip(places, places[1:])))

    def test_the_function_map_and_the_vu_programs_follow(self):
        asia = versions.by_boot_path("slaj_250.94")
        text = ("Name,Start,End,Size\nchoose,0x001E4EE8,0x001E501C,308\ncaseD_2,0x001E4F3C,0x001E4F58,28\nnext,0x001E5030,0x001E5090,96\n"
                "libc,0x003A2278,0x003A2280,4\nsceMcInit,0x003B4E28,0x003B4E30,8\n")
        self.assertEqual(versions.moved_map(asia, text),
                         "Name,Start,End,Size\nchoose,0x001E4EE8,0x001E501C,308\nnext,0x001E5030,0x001E5090,96\n"
                         "sceMcInit,0x003A2198,0x003A21A0,8\nlibc,0x003A40F0,0x003A40F8,4\n")
        run = "image 0,10 1234 vu1\nrun 0 163 SLES_546.27 3056640\n"
        self.assertEqual(versions.moved_manifest(asia, run), "image 0,10 1234 vu1\nrun 0 163 SLAJ_250.94 3056656\n")
        self.assertEqual(versions.moved_manifest(versions.VERSIONS[0], run), run)

    def test_the_disc_says_which_languages_the_game_has(self):
        with tempfile.TemporaryDirectory() as temp:
            strings = Path(temp) / "LANGUAGE" / "STRINGS"
            strings.mkdir(parents=True)
            self.assertEqual(versions.languages(Path(temp)), [])
            for suffix in ("JA", "FR", "UK"):
                (strings / f"MAIN{suffix}.BIN").touch()
            self.assertEqual(versions.languages(Path(temp)), ["english", "french", "japanese"])
        lists = [re.search(start + r".*?\(\((.*?)\)\)" if start == "for suffix" else start + r".*?\{\{?(.*?)\}\}\)", text, re.S).group(1) for start, text in (
            ("for suffix", (ROOT / "tools" / "versions.py").read_text(encoding="utf-8")),
            ("&\\[suffix, language\\] :", (ROOT / "src" / "burnout_menu_art.cpp").read_text(encoding="utf-8")))]
        self.assertEqual(*[re.findall(r'"(\w+)", "(\w+)"', each) for each in lists])

    def test_the_runner_knows_the_same_versions(self):
        source = (ROOT / "src" / "burnout_overrides.cpp").read_text(encoding="utf-8")
        self.assertEqual(re.findall(r'^BURNOUT_VERSION\("[^"]+", "([^"]+)"', source, re.M),
                         [version["boot_path"] for version in versions.VERSIONS])
        table = re.search(r"kMovedInAsia\[\] = \{(.*?)\n\};", source, re.S).group(1)
        moved = [(int(start, 16), int(end, 16), int(by)) for start, end, by in re.findall(r"\{(0x\w+), (0x\w+), (-?\d+)\}", table)]
        in_asia = re.findall(r'^BURNOUT_VERSION\("[^"]+", "([^"]+)".*movedInAsia\)', source, re.M)
        for version in versions.VERSIONS:
            self.assertEqual(moved if version["boot_path"] in in_asia else [],
                             [part for part in versions.ranges(version, "moved") if part[0] < 0x003BEB28])


if __name__ == "__main__":
    unittest.main()
