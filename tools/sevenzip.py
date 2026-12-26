"""Reads .7z archives with the standard library alone, which has their compression (lzma) but not their format."""
from __future__ import annotations

from collections.abc import Iterator
import lzma
from pathlib import Path
from typing import BinaryIO
import zlib

COPY, LZMA, LZMA2 = b"\x00", b"\x03\x01\x01", b"\x21"
END, HEADER, PACK, UNPACK, SUBSTREAMS, SIZES, CRCS, FOLDERS, UNPACK_SIZES, COUNTS = 0, 1, 6, 7, 8, 9, 10, 11, 12, 13
EMPTY, NAMES, ENCODED = 14, 17, 23
CHUNK = 1 << 20


class ArchiveError(ValueError):
    """Not a .7z archive, a damaged one, or one that uses what this reader leaves out."""


class Fields:
    """The archive's header, read from start to end."""

    def __init__(self, data: bytes) -> None:
        self.data, self.at = data, 0

    def take(self, size: int) -> bytes:
        if size > len(self.data) - self.at:
            raise ArchiveError("The archive's header is cut.")
        self.at += size
        return self.data[self.at - size:self.at]

    def number(self) -> int:
        """1 to 9 bytes: the first one's leading ones say how many follow, low bytes first."""
        first, value, mask = self.take(1)[0], 0, 0x80
        for index in range(8):
            if not first & mask:
                return value | (first & (mask - 1)) << 8 * index
            value |= self.take(1)[0] << 8 * index
            mask >>= 1
        return value

    def bits(self, count: int) -> list[bool]:
        data = self.take((count + 7) // 8)
        return [bool(data[index // 8] & 0x80 >> index % 8) for index in range(count)]

    def crcs(self, count: int) -> list[int | None]:
        known = [True] * count if self.take(1)[0] else self.bits(count)
        return [int.from_bytes(self.take(4), "little") if there else None for there in known]

    def expect(self, kind: int) -> None:
        if self.number() != kind:
            raise ArchiveError("The archive's header is not one this reader knows.")


def streams(fields: Fields) -> list[dict]:
    """The compressed blocks: where each is, how to read it and the sizes and checksums of the files in it."""
    fields.expect(PACK)
    start, count = fields.number() + 32, fields.number()
    fields.expect(SIZES)
    packed = [fields.number() for _ in range(count)]
    if (kind := fields.number()) == CRCS:
        fields.crcs(count)
        kind = fields.number()
    if kind != END:
        raise ArchiveError("The archive's header is not one this reader knows.")
    fields.expect(UNPACK)
    fields.expect(FOLDERS)
    blocks = []
    if fields.number() != count or fields.take(1) != b"\0":
        raise ArchiveError("The archive uses a compression this reader leaves out.")
    for size in packed:
        # shortcut: one method a block, without a filter or a password; add them when a mod's archive needs one
        coders, flags = fields.number(), fields.take(1)[0]
        method = fields.take(flags & 15)
        if coders != 1 or flags & 0x10 or method not in (COPY, LZMA, LZMA2):
            raise ArchiveError("The archive uses a compression this reader leaves out.")
        blocks.append({"at": start, "packed": size, "method": method, "options": fields.take(fields.number()) if flags & 0x20 else b""})
        start += size
    fields.expect(UNPACK_SIZES)
    for block in blocks:
        block["sizes"], block["crcs"] = [fields.number()], [None]
    if (kind := fields.number()) == CRCS:
        for block, crc in zip(blocks, fields.crcs(count)):
            block["crcs"] = [crc]
        kind = fields.number()
    if kind == END:
        kind = fields.number()
    if kind == SUBSTREAMS:
        kind = fields.number()
        if kind == COUNTS:
            for block in blocks:
                files, whole = fields.number(), block["sizes"][0]
                if files != 1:
                    block["crcs"] = [None] * files
                block["sizes"] = [0] * files if files != 1 else [whole]
                block["whole"] = whole
            kind = fields.number()
        for block in blocks:
            if len(block["sizes"]) > 1:
                block["sizes"] = [fields.number() for _ in block["sizes"][1:]] if kind == SIZES else []
                block["sizes"].append(block["whole"] - sum(block["sizes"]))
        if kind == SIZES:
            kind = fields.number()
        if kind == CRCS:
            missing = [(block, index) for block in blocks for index, crc in enumerate(block["crcs"]) if crc is None]
            for (block, index), crc in zip(missing, fields.crcs(len(missing))):
                block["crcs"][index] = crc
            kind = fields.number()
        if kind == END:
            fields.expect(END)
    return blocks


def unpacked(file: BinaryIO, block: dict) -> Iterator[bytes]:
    """A block's contents, a part at a time."""
    options = block["options"]
    if block["method"] == LZMA:
        filters = [{"id": lzma.FILTER_LZMA1, "lc": options[0] % 9, "lp": options[0] // 9 % 5, "pb": options[0] // 45,
                    "dict_size": int.from_bytes(options[1:5], "little")}]
    elif block["method"] == LZMA2:
        filters = [{"id": lzma.FILTER_LZMA2, "dict_size": (2 | options[0] & 1) << options[0] // 2 + 11}]
    decoder = None if block["method"] == COPY else lzma.LZMADecompressor(lzma.FORMAT_RAW, filters=filters)
    file.seek(block["at"])
    left = block["packed"]
    while left:
        data = file.read(min(CHUNK, left))
        if not data:
            raise ArchiveError("The archive is cut.")
        left -= len(data)
        try:
            yield decoder.decompress(data) if decoder and not decoder.eof else b"" if decoder else data
        except lzma.LZMAError as error:
            raise ArchiveError(f"The archive is damaged: {error}") from None


def files(path: Path) -> Iterator[tuple[str, bytes]]:
    """Each file of the archive, its name (with "/") and its contents, checked."""
    with path.open("rb") as file:
        start = file.read(32)
        if start[:6] != b"7z\xbc\xaf\x27\x1c" or zlib.crc32(start[12:32]) != int.from_bytes(start[8:12], "little"):
            raise ArchiveError("This is not a .7z archive.")
        offset, size, crc = (int.from_bytes(start[a:b], "little") for a, b in ((12, 20), (20, 28), (28, 32)))
        file.seek(32 + offset)
        header = file.read(size)
        while zlib.crc32(header) == crc and header[:1] == bytes([ENCODED]):  # the header itself is compressed
            block = streams(Fields(header[1:]))[0]
            header = b"".join(unpacked(file, block))[:block["sizes"][0]]
            crc = block["crcs"][0]
        fields = Fields(header)
        if zlib.crc32(header) != crc or fields.take(1) != bytes([HEADER]):
            raise ArchiveError("The archive's header is damaged.")
        fields.expect(4)  # the main streams
        blocks = streams(fields)
        fields.expect(5)  # the files
        count = fields.number()
        names, empty = [], [False] * count
        while (kind := fields.number()) != END:
            part = Fields(fields.take(fields.number()))
            if kind == EMPTY:
                empty = part.bits(count)
            elif kind == NAMES:
                names = part.data[1:].decode("utf-16-le").split("\0")[:count]
        full = iter([name for name, without in zip(names, empty) if not without])  # the others are folders and empty files
        for block in blocks:
            data, held = unpacked(file, block), bytearray()
            for size, crc in zip(block["sizes"], block["crcs"]):
                while len(held) < size:
                    if (more := next(data, None)) is None:
                        raise ArchiveError("The archive is cut.")
                    held += more
                contents = bytes(held[:size])
                del held[:size]
                if crc is not None and zlib.crc32(contents) != crc:
                    raise ArchiveError("The archive is damaged.")
                yield next(full), contents
