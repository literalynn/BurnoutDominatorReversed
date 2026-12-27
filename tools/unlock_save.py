"""Everything unlocked in a save of the game: the 88 events with their gold medal, every car and every track.

    python tools/unlock_save.py <save file> <new file>

A save file is <memory card>/<name>/<name>, BESLES-54627-BD for the European disc; its layout, the same on every disc,
is in docs/FINDINGS.md (E035). The launcher does this to the copy a new profile starts from."""
import struct
import sys
from pathlib import Path

HEADER = (0x4D433032, 43996, 0xC0, 0xAB00)  # its second word is the file's size
SLOTS, SLOT_SIZE = (0xDC, 0x39DC, 0x72DC), 0x3900  # the three profiles a file holds
PROGRESS = 0x60  # in a slot, after its version and the settings
EVENTS, GOLD, CARS = 88, 6, 0x3FFFFFFF
POINTS, AWARD, SHEET, SHORTCUT = 88 * 75 + 30 * 30, 20, 200, 50
SHEETS = [0x7F << first for first in range(0, 35, 7)]
TRACKS = [f"RK_{place}_V{way}" for place in ("25", "01", "02", "03", "04", "07", "08", "11", "12", "15", "22", "27") for way in "12"]


def table_entry(value: int) -> int:
    for _ in range(8):
        value = value << 1 ^ (0x104C11DB7 if value >> 31 else 0)
    return value


CRC = [table_entry(byte << 24) for byte in range(256)]


def checksum(data: bytes) -> int:
    """The game's (0x3916D0): CRC-32's polynomial, but most significant bit first and started with the first four bytes."""
    value = ~int.from_bytes(data[:4], "big") & 0xFFFFFFFF
    for byte in data[4:]:
        value = (value << 8 | byte) & 0xFFFFFFFF ^ CRC[value >> 24]
    return ~value & 0xFFFFFFFF


def track_id(name: str) -> int:
    value = 0
    for letter in name.ljust(12):
        value = value * 40 + " -/0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ_".index(letter)
    return value


def is_save(data: bytes) -> bool:
    return len(data) == HEADER[1] and struct.unpack_from("<4I", data) == HEADER and \
        struct.unpack_from("<3I", data, 16) == (checksum(data[0x1C:0xDC]), checksum(data[0xDC:]), checksum(data[:0x18]))


def slot_sum(save: bytes, slot: int) -> int:
    return sum(struct.unpack_from("<3646I", save, slot)) & 0xFFFFFFFF


def unlock(data: bytes) -> bytes:
    """The save with everything unlocked in each of its profiles."""
    if not is_save(data):
        raise ValueError("This is not a save of Burnout Dominator, or it is damaged.")
    save = bytearray(data)
    used = [slot for slot in SLOTS if struct.unpack_from("<I", save, slot)[0] == 0x2F]
    for slot in used:
        at = slot + PROGRESS
        save[at + 4:at + 4 + EVENTS] = bytes([GOLD]) * EVENTS
        save[at + 0x104:at + 0x106] = bytes([EVENTS]) * 2  # gold medals, medals: what the driver's page shows
        struct.pack_into("<I", save, at + 0x108, CARS)
        # A track's bit is its place in the profile's own list of tracks, which the game fills as it meets them.
        ids, tracks = list(struct.unpack_from("<50Q", save, at + 0x3700)), 0
        for wanted in map(track_id, TRACKS):
            if wanted not in ids:
                ids[ids.index(0)] = wanted
            tracks |= 1 << ids.index(wanted)
        struct.pack_into("<Q", save, at + 0x15C, tracks)
        struct.pack_into("<50Q", save, at + 0x3700, *ids)
        # The points of the awards and shortcuts the player already has stay.
        awards, shortcuts = struct.unpack_from("<Q", save, at + 0x128)[0], int.from_bytes(save[at + 0x148:at + 0x15C], "little")
        points = POINTS + AWARD * awards.bit_count() + SHEET * sum(awards & sheet == sheet for sheet in SHEETS) + SHORTCUT * shortcuts.bit_count()
        struct.pack_into("<I", save, at, points)
        save[at + 0x103] = points // 100  # percent of the 10,000
        struct.pack_into("<I", save, slot + SLOT_SIZE - 8, slot_sum(save, slot))
    if not used:
        raise ValueError("This save holds no profile yet.")
    struct.pack_into("<I", save, 0x14, checksum(save[0xDC:]))
    struct.pack_into("<I", save, 0x18, checksum(save[:0x18]))
    return bytes(save)


def unlock_card(card: Path) -> bool:
    """The same, in place, for the game's saves on a memory card's folder; False when it has none."""
    found = False
    for file in card.glob("*/*"):
        if file.name == file.parent.name and is_save(data := file.read_bytes()):
            file.write_bytes(unlock(data))
            found = True
    return found


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    try:
        unlocked = unlock(Path(sys.argv[1]).read_bytes())
        with open(sys.argv[2], "xb") as file:  # never over an existing file
            file.write(unlocked)
    except (OSError, ValueError) as error:
        sys.exit(f"error: {error}")
