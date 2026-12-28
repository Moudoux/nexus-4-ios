#!/usr/bin/env python3
"""Make a "rescue" image from an official TWRP image for the Nexus 4.

TWRP's main program mounts cache and userdata and writes logs and settings to
them. This disables that one service. The kernel and the root shell over USB
(adbd, started by init on its own) stay as they are, so nothing on the phone's
storage is mounted or written.

    make_rescue.py TWRP.img RESCUE.img
"""
import hashlib
import struct
import sys
import zlib
from pathlib import Path

# Same length, so the cpio headers stay valid.
OLD = (
    b"# For starting recovery on 5.0 and newer\n"
    b"service recovery /sbin/recovery\n"
    b"    seclabel u:r:recovery:s0\n"
)
NEW = b"service recovery /sbin/recovery\n    disabled\n    seclabel u:r:recovery:s0\n"
NEW = b"#" * (len(OLD) - len(NEW) - 1) + b"\n" + NEW

HEADER = "<8s10I16s512s32s"


def main(source: str, target: str) -> None:
    image = Path(source).read_bytes()
    fields = list(struct.unpack_from(HEADER, image))
    magic, kernel_size, ramdisk_size, second_size, page = (
        fields[0], fields[1], fields[3], fields[5], fields[8],
    )
    if magic != b"ANDROID!" or second_size:
        sys.exit("not a boot image of the expected kind")

    def pad(data: bytes) -> bytes:
        return data + bytes(-len(data) % page)

    kernel = image[page:page + kernel_size]
    start = page + len(pad(kernel))
    ramdisk = zlib.decompress(image[start:start + ramdisk_size], 31)
    if len(OLD) != len(NEW) or ramdisk.count(OLD) != 1:
        sys.exit("the recovery service isn't where it was expected")
    patched = ramdisk.replace(OLD, NEW)

    packer = zlib.compressobj(9, zlib.DEFLATED, 31)
    packed = packer.compress(patched) + packer.flush()
    fields[3] = len(packed)
    digest = hashlib.sha1()
    for part in (kernel, packed, b""):
        digest.update(part + struct.pack("<I", len(part)))
    fields[13] = digest.digest().ljust(32, b"\0")
    header = struct.pack(HEADER, *fields)
    # Keep the rest of the header page (extra command line) as it was.
    header += image[len(header):page]
    Path(target).write_bytes(header + pad(kernel) + pad(packed))


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(*sys.argv[1:])
