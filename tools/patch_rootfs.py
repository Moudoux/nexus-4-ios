#!/usr/bin/env python3
"""Change the root filesystem for a normal boot: /private/var from md1, and a launchd that gets past its boot tasks.

    python3 -I tools/patch_rootfs.py ROOTFS.hfsx OUTPUT.hfsx [TOUCHD [PROGRAM [BUNDLE]]]

With TOUCHD (from user/build.py), launchd also starts our touch program, which takes the place of ptpd (pictures over
USB), SpringBoard skips the setup assistant and never sends the screen to sleep by itself, and the sound service doesn't
warm up the camera's HDR.
PROGRAM, for touchd to start, takes the place of a disk image that iOS only needs for updates.
BUNDLE (user/gl/build_program.py bundle), Mesa for iOS's OpenGL, takes the place of the modem's firmware, which nothing here
uses, and iOS looks for its OpenGL driver there. The kernel has to name it (xnu/build.py --gl).

All files are changed where they lie, so nothing else in the volume moves. Next to OUTPUT.hfsx goes OUTPUT.cdhash, the
new programs' hashes for the kernel's trust cache (xnu/build.py --normal-boot reads it). What to change in launchd comes
from 5420Xnu's scripts/mkrootfs.py (GPL-3.0); its iPad 2 launchd is the same file as ours (same UUID).
"""
import hashlib
import mmap
import plistlib
import struct
import subprocess
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent / "analysis"))
from hfs import Volume

FSTAB = b"/dev/md0 / hfs ro 0 0\n/dev/md1 /private/var hfs rw,nosuid,nodev 0 0\n"
TEXT = 0x4000
LAUNCHD = {
    0xF5BC: ("11d1", "11e0"),  # "not allowed to execute": run it anyway
    0x1BE84: ("00f0a280", "aff30080"),  # a service that isn't a platform program
    0x23FE2: ("00f06681", "aff30080"),  # the same for a boot task
}
# keybagd --init restarts into recovery without a system keybag. A program that doesn't exist is skipped.
KEYBAGD, NOTHING = b"<string>/usr/libexec/keybagd</string>", b"<string>/usr/libexec/keybagX</string>"
REPLACED = "/usr/libexec/ptpd"
TOUCH = f"<string>{REPLACED}</string>".encode().ljust(len(KEYBAGD))  # white space between elements is fine
PIECE = 65536
SPARE = "/usr/standalone/update/ramdisk/H4SURamDisk.dmg"  # 47 MB in one piece, not compressed; user/gputest.c starts it
MODEM = "/usr/standalone/update/Trek.Release.bbfw"  # 20 MB, the same
SPRINGBOARD = "/System/Library/CoreServices/SpringBoard.app/SpringBoard"
SPRINGBOARD_CHANGES = {
    # -[... brickedDevice], "not activated with Apple": no. Otherwise iOS starts the setup assistant whatever the
    # settings say.
    0xE1A3C: ("2056", "0020"),
    # -[SBSetupManager updateInSetupMode] asks two more times (BYSetupAssistantNeedsToRun). Take the way it has for a
    # system without Setup.app: not in setup mode.
    0x16B156: ("27d1", "00bf"),
    0x16B1A6: ("3dd0", "3de0"),
    # At its start it unlocks by itself if SBDontLockAfterCrash is set, and it is in the /private/var
    # that is on the phone (tools/make_var.py no longer sets it): ignore it.
    0x12F36: ("0843", "0846"),
    # -[SBBacklightController _userEventsDidIdle] does nothing: nobody touched the screen for a while, so dim it and
    # lock. The lock screen's own delay doesn't look at SBAutoDimTime. Only the power button does it.
    0x418518: ("f0b5", "7047"),
    # -[SBBacklightController allowIdleSleep] does nothing. It runs 1 s after the screen went dark and gives up the assertion
    # that keeps the whole system awake; the kernel could then stop the processor, which we have no way back from.
    0x418870: ("80b5", "7047"),
}
CACHE = "/System/Library/Caches/com.apple.dyld/dyld_shared_cache_armv7"  # all of Apple's libraries in one file
CACHE_TEXT = 0x20000000
CACHE_CHANGES = {
    # -[_UIGlintyStringView addGlintyAnimations] does nothing: the shine that moves over "slide to unlock". The text
    # stays. Drawn without a GPU it takes 90 % of the processor, all the time.
    0x253A160C: ("f0b5", "7047"),
    # -[_UIScreenEdgePanRecognizer setShouldUseGrapeFlags:] always keeps "no". Otherwise swipes from the edges need a mark that a real
    # iPhone's touch controller puts on a touch that came over the edge, and that a HID report can't have. Without it the place counts.
    0x2537D814: ("09d0", "09e0"),
}
OLD_PATH, NEW_PATH = b"/System/Library/Extensions/%s.bundle/%s\0", MODEM.rsplit("/", 1)[0].encode() + b"/%s\0"
GL_PATH = {0x2263B4FB: (OLD_PATH.hex(), NEW_PATH.ljust(len(OLD_PATH), b"\0").hex())}  # in libGFXShared; both %s are the bundle's name
# mediaserverd (sound) warms up the camera's HDR at its start if a camera here supports it. That needs OpenGL, and without
# a GPU driver the plug-in throws and takes the whole service down, again and again (docs/NOTES.md, "Touch").
CAMERAS = "/System/Library/Frameworks/MediaToolbox.framework/N94/AVCaptureSession.plist"


def without_hdr(old: bytes) -> bytes:
    """The camera list with hdrSupported off, in the same length: its value in the binary plist is a reference to an
    object "true" that other settings share, so refer to an object "false" instead."""
    wanted = plistlib.loads(old)
    on = [camera for camera in wanted["AVCaptureDevices"] if camera.get("hdrSupported")]
    assert len(on) == 1
    on[0]["hdrSupported"] = False
    size, width = old[-26], old[-25]
    count, table = (struct.unpack_from(">Q", old, len(old) - n)[0] for n in (24, 8))
    places = [int.from_bytes(old[table + i * size:table + (i + 1) * size], "big") for i in range(count)]
    true, false = ([i.to_bytes(width, "big") for i, at in enumerate(places) if old[at] == kind] for kind in (9, 8))
    for reference in true:
        at = -1
        while (at := old.find(reference, at + 1, table)) >= 0:
            new = old[:at] + false[0] + old[at + width:]
            try:
                if plistlib.loads(new) == wanted:
                    return new
            except (plistlib.InvalidFileException, ValueError):
                pass  # those bytes weren't a reference
    raise ValueError("no single reference turns hdrSupported off")


def edit(name: str, program: bytearray, changes: dict[int, tuple[str, str]], base: int = TEXT) -> None:
    """Change code of a program that is mapped at base, after checking its signature and the old code."""
    untouched = bytearray(program)
    sign(name, untouched)
    assert untouched == program, "the hashes of the original should already be right"
    for va, (old, new) in changes.items():
        at = va - base
        assert program[at:at + len(old) // 2].hex() == old, f"{name} {va:#x}"
        program[at:at + len(new) // 2] = bytes.fromhex(new)


def sign(name: str, data: bytearray) -> bytes:
    """Correct the hashes of the changed pages in the signature. Returns the hash of its directory."""
    if data.startswith(b"dyld_v1"):
        start, = struct.unpack_from("<Q", data, 40)
    else:
        at = 28
        for _ in range(struct.unpack_from("<I", data, 16)[0]):
            command, size = struct.unpack_from("<II", data, at)
            if command == 0x1D:
                break
            at += size
        else:
            raise ValueError("no signature")
        start, = struct.unpack_from("<I", data, at + 8)
    magic, _, count = struct.unpack_from(">III", data, start)
    assert magic == 0xFADE0CC0
    places = dict(struct.unpack_from(">II", data, start + 12 + 8 * i) for i in range(count))
    directory = start + places[0]
    magic, length, _, flags, hashes, _, _, pages, limit = struct.unpack_from(">9I", data, directory)
    size, kind, _, shift = struct.unpack_from("4B", data, directory + 36)
    assert (magic, size, kind, shift) == (0xFADE0C02, 20, 1, 12)
    assert flags & 2, "not ad hoc: the kernel would ask amfid"
    changed = 0
    for i in range(pages):
        new = hashlib.sha1(data[i << 12:min((i + 1) << 12, limit)]).digest()
        place = directory + hashes + 20 * i
        changed += data[place:place + 20] != new
        data[place:place + 20] = new
    print(f"{name}: {changed} of {pages} pages have a new hash")
    return hashlib.sha1(data[directory:directory + length]).digest()


def replace(volume: Volume, data: mmap.mmap, path: str, program: bytes) -> tuple[bytes, set[int]]:
    """New content for a file that is compressed in pieces in its resource fork. The length stays the same, filled up with
    zeros, and so the number of pieces; only the pieces change. Returns the content and the blocks it may lie in."""
    entry = volume.find(path)
    length = len(volume.content(entry)[0])
    assert len(program) <= length, f"{path}: {len(program)} bytes, room for {length}"
    program = program.ljust(length, b"\0")
    fork = volume.fork(volume.data[entry + 168:entry + 248])
    (first, blocks), = fork[1]
    base = first * volume.block
    start, map_at, _, _ = struct.unpack(">4I", data[base:base + 16])
    start += base + 4
    count, = struct.unpack("<I", data[start:start + 4])
    pieces = [zlib.compress(program[i:i + PIECE], 9) for i in range(0, length, PIECE)]
    assert count == len(pieces)
    table, at = struct.pack("<I", count), 4 + 8 * count
    for piece in pieces:
        table += struct.pack("<II", at, len(piece))
        at += len(piece)
    room = base + map_at - start
    assert at <= room, f"{at} bytes, room for {room}"
    data[start:start + room] = (table + b"".join(pieces)).ljust(room, b"\0")
    return program, set(range(first, first + blocks))


def main(source: Path, target: Path, touch: Path | None, extra: Path | None, bundle: Path | None) -> None:
    before = Volume(source)
    subprocess.run(["cp", "--reflink=auto", source, target], check=True)
    with target.open("r+b") as f:
        data = mmap.mmap(f.fileno(), 0)

    # fstab: the compressed text is in an attribute, behind a 16 byte header with the unpacked size.
    entry = before.find("/private/etc/fstab")
    place, room = before.attributes(struct.unpack(">I", before.data[entry + 8:entry + 12])[0])["com.apple.decmpfs"]
    packed = zlib.compress(FSTAB, 9)
    assert struct.unpack("<4sI", data[place:place + 8]) == (b"fpmc", 3) and 16 + len(packed) <= room
    data[place + 8:place + room] = struct.pack("<Q", len(FSTAB)) + packed.ljust(room - 16, b"\0")

    entry = before.find("/sbin/launchd")
    program = bytearray(before.content(entry)[0])
    edit("launchd", program, LAUNCHD)
    assert program.count(KEYBAGD) == 1
    program[:] = program.replace(KEYBAGD, TOUCH if touch else NOTHING)
    trusted = [sign("launchd", program).hex()]
    replaced = {"/sbin/launchd": bytes(program)}
    if touch:
        replaced[REPLACED] = touch.read_bytes()
        trusted.append(touch.with_suffix(".cdhash").read_text().strip())
    allowed = {place // before.block}
    for path, content in replaced.items():
        replaced[path], blocks = replace(before, data, path, content)
        allowed |= blocks
    if touch:  # SpringBoard isn't compressed and lies in one piece
        entry = before.find(SPRINGBOARD)
        program = bytearray(before.content(entry)[0])
        (first, blocks), = before.fork(before.data[entry + 88:entry + 168])[1]
        assert before.data[first * before.block:first * before.block + len(program)] == program
        edit("SpringBoard", program, SPRINGBOARD_CHANGES)
        trusted.append(sign("SpringBoard", program).hex())
        data[first * before.block:first * before.block + len(program)] = bytes(program)
        replaced[SPRINGBOARD] = bytes(program)
        allowed |= set(range(first, first + blocks))

        content, blocks = replace(before, data, CAMERAS, without_hdr(before.content(before.find(CAMERAS))[0]))
        replaced[CAMERAS] = content
        allowed |= blocks

        entry = before.find(CACHE)
        old = before.content(entry)[0]
        program = bytearray(old)
        edit("dyld cache", program, CACHE_CHANGES | (GL_PATH if bundle else {}), CACHE_TEXT)
        trusted.append(sign("dyld cache", program).hex())
        replaced[CACHE] = bytes(program)
        number, = struct.unpack(">I", before.data[entry + 8:entry + 12])
        at = 0
        for first, blocks in before.extents(number, 0, before.fork(before.data[entry + 88:entry + 168])):
            piece = program[at:at + blocks * before.block]
            if piece != old[at:at + len(piece)]:
                data[first * before.block:first * before.block + len(piece)] = bytes(piece)
            allowed |= set(range(first, first + blocks))
            at += len(piece)
    for path, new, mode in ((SPARE, extra, b"\x81\xed"), (MODEM, bundle, b"\x81\xa4")):  # at the start of the file; what follows the signature isn't looked at, as with the zeros behind touchd
        if not new:
            continue
        program = new.read_bytes()
        entry = before.find(path)
        size, extents = before.fork(before.data[entry + 88:entry + 168])
        (first, blocks), = extents
        assert program[:4] == b"\xce\xfa\xed\xfe" and len(program) <= size and not before.data[entry + 41], path
        assert before.data[entry + 42:entry + 44] == b"\x81\xa4", "not the mode -rw-r--r--"
        data[first * before.block:first * before.block + len(program)] = program
        data[entry + 42:entry + 44] = mode  # -rwxr-xr-x for a program
        replaced[path] = program + before.data[first * before.block + len(program):first * before.block + size]
        allowed |= set(range(first, first + blocks)) | {(entry + 42) // before.block}
        trusted.append(new.with_suffix(".cdhash").read_text().strip())
    data.flush()

    after = Volume(target)
    assert after.content(after.find("/private/etc/fstab"))[0] == FSTAB
    for path, content in replaced.items():
        assert after.content(after.find(path))[0] == content, path
    size = before.block
    changed = [n for n in range(len(data) // size) if data[n * size:n * size + size] != before.data[n * size:n * size + size]]
    assert allowed.issuperset(changed), "something else changed"
    target.with_suffix(".cdhash").write_text("\n".join(trusted) + "\n")
    print(f"{target}: {len(changed)} blocks of {size} changed; trusted {' '.join(trusted)}")


if __name__ == "__main__":
    if len(sys.argv) not in (3, 4, 5, 6):
        sys.exit(__doc__)
    main(Path(sys.argv[1]), Path(sys.argv[2]), *(Path(sys.argv[i]) if sys.argv[i:] else None for i in (3, 4, 5)))
