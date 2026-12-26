from __future__ import annotations

import hashlib
import io
import json
import lzma
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest import mock
import zlib

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import launcher_mods  # noqa: E402
import sevenzip  # noqa: E402


def number(value: int) -> bytes:
    return bytes([value]) if value < 0x80 else b"\xff" + struct.pack("<Q", value)


def archive(files: dict[str, bytes], packed_header: bool = False) -> bytes:
    """A .7z of these files in one LZMA2 block, as 7-Zip writes one."""
    filters = [{"id": lzma.FILTER_LZMA2, "dict_size": 1 << 20}]
    lzma2, crc = b"\x21\x21\x01\x10", lambda data: struct.pack("<I", zlib.crc32(data))  # 1 MB of dictionary

    def block(at: int, data: bytes, size: int, more: bytes) -> bytes:
        return (b"\x06" + number(at) + b"\x01\x09" + number(len(data)) + b"\x00\x07\x0b\x01\x00\x01" + lzma2 +
                b"\x0c" + number(size) + more + b"\x00")

    whole = b"".join(files.values())
    data = lzma.compress(whole, lzma.FORMAT_RAW, filters=filters)
    names = b"\x00" + "".join(name + "\0" for name in ("a folder", *files)).encode("utf-16-le")
    streams = (b"\x08\x0d" + number(len(files)) + b"\x09" + b"".join(number(len(one)) for one in list(files.values())[:-1]) +
               b"\x0a\x01" + b"".join(map(crc, files.values())) + b"\x00")
    header = (b"\x01\x04" + block(0, data, len(whole), b"\x00" + streams) + b"\x05" + number(len(files) + 1) +
              b"\x0e\x01\x80\x11" + number(len(names)) + names + b"\x00\x00")
    if packed_header:
        packed = lzma.compress(header, lzma.FORMAT_RAW, filters=filters)
        header = b"\x17" + block(len(data), packed, len(header), b"\x0a\x01" + crc(header) + b"\x00")
        data += packed
    start = struct.pack("<QQI", len(data), len(header), zlib.crc32(header))
    return b"7z\xbc\xaf\x27\x1c\x00\x04" + crc(start) + start + data + header


FILES = {"SLUS-21596/replacements/UI/1f-2e-00005dd3.dds": b"DDS one", "../../escaped-00005dd3.dds": b"DDS two",
         "SLUS-21596/run.exe": b"MZ", "3a-4b-00005dd3-mip1.dds": b"DDS three" * 1000}


class ModsTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.folder = Path(temp.name) / "mods"

    def test_an_archive_gives_its_files_back(self):
        path = self.folder.with_name("a.7z")
        for packed in (False, True):
            data = archive(FILES, packed)
            path.write_bytes(data)
            self.assertEqual(dict(sevenzip.files(path)), FILES)
            for broken in (b"PK" + data[2:], data[:40] + bytes([data[40] ^ 1]) + data[41:], data[:-1]):
                path.write_bytes(broken)
                with self.assertRaises(sevenzip.ArchiveError):
                    list(sevenzip.files(path))

    def install(self, data: bytes, **changes) -> None:
        mod = {"id": "pack", "name": "Pack", "author": "Someone", "description": "Textures.", "page": "https://example.invalid/page",
               "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest(), "unpacked": 9000} | changes
        page = b'<a href="https://download12.mediafire.com/abc/pack.7z">'

        def opened(request):
            answer = io.BytesIO(data if "download12." in request.full_url else page)
            answer.url = request.full_url
            return answer

        with mock.patch.object(launcher_mods.portable_toolchain, "opened", opened), mock.patch("builtins.print"):
            launcher_mods.install(mod, self.folder)

    def test_a_download_brings_its_textures_and_nothing_else(self):
        self.install(archive(FILES))
        self.assertEqual({path.relative_to(self.folder).as_posix() for path in self.folder.parent.rglob("*") if path.is_file()},
                         {"pack/mod.json", *("pack/textures/" + name for name in ("1f-2e-00005dd3.dds", "escaped-00005dd3.dds", "3a-4b-00005dd3-mip1.dds"))})
        found = launcher_mods.mods(self.folder)
        self.assertEqual((found[0]["name"], found[0]["author"], found[0]["installed"], found[0]["on"]), ("Pack", "Someone", True, True))
        with self.assertRaises(ValueError):  # never over a mod that is there
            self.install(archive(FILES))

    def test_another_file_than_the_known_one_installs_nothing(self):
        data = archive(FILES)
        with self.assertRaisesRegex(ValueError, "Nothing was installed"):
            self.install(data, sha256="0" * 64)
        self.assertEqual(list(self.folder.iterdir()), [])
        with self.assertRaises(ValueError):
            launcher_mods.direct_link("<html>File removed</html>")

    def test_a_mod_is_a_folder_and_turns_off_and_on(self):
        (self.folder / "By hand").mkdir(parents=True)
        (self.folder / ".download").mkdir()
        (self.folder / "README.md").touch()
        self.assertEqual([(mod["id"], mod["installed"], mod["on"]) for mod in launcher_mods.mods(self.folder)],
                         [("By hand", True, True), *((mod["id"], False, False) for mod in launcher_mods.CATALOG)])
        launcher_mods.turn("By hand", False, self.folder)
        self.assertFalse(launcher_mods.mods(self.folder)[0]["on"])
        launcher_mods.turn("By hand", True, self.folder)
        self.assertTrue(launcher_mods.mods(self.folder)[0]["on"])
        for name in ("..", ".download", "hd-textures", "README.md"):
            with self.assertRaises(ValueError):
                launcher_mods.turn(name, False, self.folder)
        (self.folder / "By hand" / "mod.json").write_text(json.dumps(["not", "an", "object"]), encoding="utf-8")
        self.assertEqual(launcher_mods.mods(self.folder)[0]["name"], "By hand")
        (self.folder / "a pack").mkdir()
        self.assertEqual(launcher_mods.mods(self.folder)[0]["id"], "a pack")  # capitals do not count in the order


if __name__ == "__main__":
    unittest.main()
