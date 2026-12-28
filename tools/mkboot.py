#!/usr/bin/env python3
"""Wrap a bare program in an Android boot image for `fastboot boot` on the Nexus 4.

    mkboot.py PROGRAM.bin BOOT.img [RAMDISK]
"""
import hashlib
import struct
import sys
from pathlib import Path

BASE = 0x80200000
PAGE = 2048
# Same option as the bootloader's own, see docs/NOTES.md.
CMDLINE = b"lge.kcal=0|0|0|x"


def main(source: str, target: str, disk: str | None = None) -> None:
    kernel = Path(source).read_bytes()
    ramdisk = Path(disk).read_bytes() if disk else bytes(PAGE)  # some bootloaders refuse an empty one
    digest = hashlib.sha1()
    for part in (kernel, ramdisk, b""):
        digest.update(part + struct.pack("<I", len(part)))
    header = struct.pack(
        "<8s10I16s512s32s", b"ANDROID!",
        len(kernel), BASE + 0x8000, len(ramdisk), BASE + 0x1600000,
        0, BASE + 0xF00000, BASE + 0x100, PAGE, 0, 0,
        b"probe", CMDLINE, digest.digest(),
    )
    Path(target).write_bytes(b"".join(p + bytes(-len(p) % PAGE) for p in (header, kernel, ramdisk)))


if __name__ == "__main__":
    if len(sys.argv) not in (3, 4):
        sys.exit(__doc__)
    main(*sys.argv[1:])
