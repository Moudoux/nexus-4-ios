#!/usr/bin/env python3
"""Fetch what iOS last drew from the phone's RAM, after a run and before anything else uses the phone.

    python3 -I tools/screenshot.py OUTPUT

Writes OUTPUT-0.png and OUTPUT-1.png, the two buffers of xnu/display.c; the log says which one was on the screen. The
phone must be in the rescue image, where tools/run_image.sh leaves it. Only reads.
"""
import re
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
LAYOUT = {n: int(v, 0) for n, v in re.findall(r"^#define (FB_\w+) (\w+)", (HERE.parent / "xnu/layout.h").read_text(), re.MULTILINE)}


def png(pixels: bytes, width: int, height: int) -> bytes:
    def chunk(kind: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    rgb = bytearray(width * height * 3)
    for to, start in enumerate((2, 1, 0)):  # stored blue, green, red, unused
        rgb[to::3] = pixels[start::4]
    rows = b"".join(b"\0" + rgb[y * width * 3:(y + 1) * width * 3] for y in range(height))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")


def main(output: Path) -> None:
    width, height, size = LAYOUT["FB_WIDTH"], LAYOUT["FB_HEIGHT"], LAYOUT["FB_BYTES"]
    assert size == width * height * 4
    with tempfile.TemporaryDirectory() as folder:
        tool = Path(folder) / "peek"
        subprocess.run(["arm-none-eabi-gcc", "-Os", "-Wall", "-Wextra", "-Werror", "-marm", "-march=armv7-a", "-mfloat-abi=soft", "-ffreestanding",
                        "-fomit-frame-pointer", "-nostdlib", "-static", "-Wl,--build-id=none", HERE / "peek.c", "-o", tool], check=True)
        subprocess.run(["adb", "push", tool, "/tmp/peek"], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    subprocess.run(["adb", "shell", "chmod 755 /tmp/peek"], check=True)
    for n in range(2):
        data = subprocess.run(["adb", "exec-out", f"/tmp/peek {LAYOUT['FB_FIRST'] + n * size} {size}"], check=True, stdout=subprocess.PIPE).stdout
        assert len(data) == size, data[:200]
        path = output.with_name(f"{output.name}-{n}.png")
        path.write_bytes(png(data, width, height))
        print(f"{path}: {len({data[i:i + 4] for i in range(0, size, 4 * 97)})} different colours in a sample")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    main(Path(sys.argv[1]))
