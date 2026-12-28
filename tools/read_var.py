#!/usr/bin/env python3
"""Copy /private/var from the phone's userdata partition, to look at what iOS wrote. Only reads.

    python3 -I tools/read_var.py OUTPUT.hfsx

Only the blocks in use are copied; the rest of OUTPUT is a hole. The journal isn't replayed, so the newest files can be
missing. The phone must be in the rescue image. Look into the result with tools/analysis/hfs.py.
"""
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from write_userdata import BLOCK, CHECK, FIRST, phone, push, runs

LAYOUT = (Path(__file__).parent.parent / "xnu/layout.h").read_text().split()
VAR_FIRST, VAR_BLOCKS = (int(LAYOUT[LAYOUT.index(n) + 1]) for n in ("VAR_FIRST", "VAR_BLOCKS"))
BASE = (VAR_FIRST - FIRST) // 8


def read(first: int, count: int) -> bytes:
    data = subprocess.run(["adb", "exec-out", f"/tmp/blockio r /dev/block/mmcblk0p26 {BASE + first} {count}"], check=True, stdout=subprocess.PIPE).stdout
    assert len(data) == count * BLOCK, data[-200:]
    return data


def main(output: Path) -> None:
    assert phone(f"{CHECK} && echo right") == "right", "not the unmounted userdata partition that was expected"
    with tempfile.TemporaryDirectory() as folder:
        tool = Path(folder) / "blockio"
        subprocess.run(["arm-none-eabi-gcc", "-Os", "-Wall", "-Wextra", "-Werror", "-marm", "-march=armv7-a", "-mfloat-abi=soft", "-ffreestanding",
                        "-fomit-frame-pointer", "-nostdlib", "-static", "-Wl,--build-id=none", Path(__file__).parent / "blockio.c", "-o", tool], check=True)
        push(tool, "/tmp/blockio")
    phone("chmod 755 /tmp/blockio")
    header = read(0, 1)[1024:1536]
    assert header[:2] == b"HX" and struct.unpack_from(">I", header, 40)[0] == BLOCK
    size, = struct.unpack_from(">Q", header, 112)
    extents = [struct.unpack_from(">II", header, 128 + 8 * i) for i in range(8)]
    bits = b"".join(read(s, n) for s, n in extents if n)[:size]
    blocks = [n for n in range(VAR_BLOCKS // 8) if bits[n // 8] >> (7 - n % 8) & 1]
    output.unlink(missing_ok=True)
    with output.open("wb") as f:
        f.truncate(VAR_BLOCKS * 512)
        for first, count in runs(blocks):
            for at in range(first, first + count, 4096):
                f.seek(at * BLOCK)
                f.write(read(at, min(4096, first + count - at)))
    print(f"{output}: {len(blocks) * BLOCK >> 20} MiB in use")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    main(Path(sys.argv[1]))
