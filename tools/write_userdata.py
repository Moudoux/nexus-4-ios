#!/usr/bin/env python3
"""Put a volume on the phone's userdata partition and compare it afterwards. OVERWRITES userdata, and only that.

    python3 -I tools/write_userdata.py root VOLUME.hfsx [OLD.hfsx]
    python3 -I tools/write_userdata.py var VOLUME.hfsx

root goes to the start of the partition, /private/var to VAR_FIRST (xnu/layout.h). With OLD, the volume that is there now,
only the blocks that differ are written. Of /private/var only the blocks in use are. The phone must be in the rescue
image; it checks the partition's name, start and size in the same command that writes.
"""
import hashlib
import mmap
import re
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent / "analysis"))
from hfs import Volume

BLOCK = 4096
PIECE = 64 << 20 >> 12  # blocks sent at a time, through the phone's RAM
FIRST, BLOCKS = 4100096, 26675200  # userdata, in blocks of 512 bytes
CHECK = f"""p=/sys/class/block/mmcblk0p26 d=/dev/block/mmcblk0p26
[ -b $d ] && [ "$(cat $p/start)" = {FIRST} ] && [ "$(cat $p/size)" = {BLOCKS} ] &&
grep -qx PARTNAME=userdata $p/uevent && ! grep -q mmcblk /proc/mounts"""


def phone(command: str) -> str:
    return subprocess.run(["adb", "exec-out", command], check=True, stdout=subprocess.PIPE, text=True).stdout.strip()


def push(path: Path, to: str) -> None:
    subprocess.run(["adb", "push", path, to], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def runs(blocks: list[int]) -> list[tuple[int, int]]:
    """Consecutive blocks as (first, count). Small gaps are filled: each run costs a round trip."""
    found: list[list[int]] = []
    for n in blocks:
        if found and n - found[-1][1] <= 64:
            found[-1][1] = n + 1
        else:
            found.append([n, n + 1])
    return [(a, b - a) for a, b in found]


def used(volume: Volume, data: mmap.mmap) -> list[int]:
    size, extents = volume.fork(data[1024 + 112:1024 + 192])
    bits = b"".join(data[s * BLOCK:(s + n) * BLOCK] for s, n in extents)[:size]
    return [n for n in range(len(data) // BLOCK) if bits[n // 8] >> (7 - n % 8) & 1]


def main(where: str, path: Path, old: Path | None) -> None:
    volume = Volume(path)
    data = volume.data
    assert volume.block == BLOCK and len(data) % BLOCK == 0
    layout = dict(re.findall(r"^#define (VAR_\w+) (\d+)", (Path(__file__).parent.parent / "xnu/layout.h").read_text(), re.MULTILINE))
    var_first, var_blocks = int(layout["VAR_FIRST"]), int(layout["VAR_BLOCKS"])
    assert FIRST < var_first and var_first + var_blocks <= FIRST + BLOCKS
    if where == "var":
        base, room = var_first - FIRST, var_blocks
        assert len(data) == room * 512, "not the size the kernel expects"
        blocks = used(volume, data)
    else:
        base, room = 0, var_first - FIRST
        blocks = list(range(len(data) // BLOCK))
        if old:
            before = Volume(old).data
            assert len(before) == len(data)
            blocks = [n for n in blocks if data[n * BLOCK:(n + 1) * BLOCK] != before[n * BLOCK:(n + 1) * BLOCK]]
    assert base % 8 == 0 and len(data) <= room * 512
    assert phone(f"{CHECK} && echo right") == "right", "not the unmounted userdata partition that was expected; nothing written"
    todo = runs(blocks)
    total = sum(n for _, n in todo) * BLOCK
    print(f"{time.strftime('%T')} writing {total} bytes in {len(todo)} pieces to userdata", flush=True)
    todo = [(at, min(PIECE, first + count - at)) for first, count in todo for at in range(first, first + count, PIECE)]
    with tempfile.TemporaryDirectory() as folder:
        tool, piece = Path(folder) / "blockio", Path(folder) / "piece"
        subprocess.run(["arm-none-eabi-gcc", "-Os", "-Wall", "-Wextra", "-Werror", "-marm", "-march=armv7-a", "-mfloat-abi=soft", "-ffreestanding",
                        "-fomit-frame-pointer", "-nostdlib", "-static", "-Wl,--build-id=none", Path(__file__).parent / "blockio.c", "-o", tool], check=True)
        push(tool, "/tmp/blockio")
        for first, count in todo:
            piece.write_bytes(data[first * BLOCK:(first + count) * BLOCK])
            push(piece, "/tmp/piece")
            answer = phone(f"chmod 755 /tmp/blockio; {CHECK} && /tmp/blockio w $d {base // 8 + first} {count} </tmp/piece 2>&1 && echo done")
            assert answer == "done", f"writing block {first}: {answer}"
    phone("rm /tmp/piece; sync; echo 3 >/proc/sys/vm/drop_caches")  # so that it reads the flash, not its memory
    for first, count in todo:
        want = hashlib.sha256(data[first * BLOCK:(first + count) * BLOCK]).hexdigest()
        got = phone(f"/tmp/blockio r /dev/block/mmcblk0p26 {base // 8 + first} {count} | sha256sum").split()[0]
        assert got == want, f"DIFFERENT at block {first}, {count} blocks"
    print(f"{time.strftime('%T')} same checksums")


if __name__ == "__main__":
    if not (len(sys.argv) in (3, 4) and sys.argv[1] in ("root", "var")) or (sys.argv[1] == "var" and len(sys.argv) == 4):
        sys.exit(__doc__)
    main(sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3]) if len(sys.argv) == 4 else None)
