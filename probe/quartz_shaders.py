"""Write out the shaders that QuartzCore draws iOS's screen with, for tools/analysis/quartz_shaders.sh.

    uv run --with unicorn probe/quartz_shaders.py FOLDER TOUCHD OUTPUT

QuartzCore puts most of them together while it runs. This calls its own two functions for that in the emulator: 0x22f3ee48 for corners
(key 0: one for everything) and 0x22f24688 for pixels, with many keys. What a key holds was read from those functions: byte 0 the function,
1-4 what each image is, 5-8 how it is read, halfwords from 8 their targets, 30 flags, 32 the way of blending, 33 a bit for each image,
and three numbers at 312, 316 and 320 (-1: none). Some keys may be ones that QuartzCore never makes.
The fixed ones come from its tables. OUTPUT: name, corners, pixels, each ended by a zero byte.
"""
import struct
import sys
from pathlib import Path

OUTPUT = Path(sys.argv.pop(3))
sys.argv += ["triangle", "-"]
import emulate_mesa as m
from emulate import uc
from ios_process import C_TABLE, KERNEL_TABLE, Process, UcError, Wrong, text

QUARTZ = "/System/Library/Frameworks/QuartzCore.framework/QuartzCore"
CORNERS, PIXELS = 0x22F3EE49, 0x22F24689  # Thumb
IMAGES, FIXED, FIXED_CORNERS, WHICH = 0x34627278, 0x34629F50, 0x3462A084, 0x2306E510
FIRST, LAST = 36, 51  # the fixed ones for pixels
TEXTURE_2D = 0x0DE1


def main() -> None:
    p = Process(Path(sys.argv[2]), m.TRAPS, {}, "quartz", (QUARTZ,))
    path = p.string("/quartz")
    apple = p.words(p.string("executable_path=/quartz"), 0)
    variables = p.words(p.program.header, *(p.words(v) for v in (1, p.words(path, 0), p.environment, p.string("quartz"))))
    p.call(p.names["___libkernel_init"][0], KERNEL_TABLE, p.environment, apple, variables)
    p.call(p.names["__libc_initializer"][0], C_TABLE, p.environment, apple, variables)
    word = lambda at: struct.unpack("<I", uc.mem_read(at, 4))[0]
    images = [word(word(IMAGES) + 4 * f) for f in range(55)]
    room = p.words(*[0] * 160)
    this = p.words(*[0] * 512)
    everything = text(p.call(CORNERS, 0, 0))
    found: dict[tuple[str, str], str] = {}
    failed: dict[str, int] = {}

    def generated(name: str, function: int, kinds=(1, 1, 1, 1), reads=(0, 0, 0, 0), flags=0, blend=0, bits=0, numbers=None) -> None:
        n = 0 if kinds[0] in (7, 8, 9) else images[function]  # those are computed, without a texture
        there = 16 <= function <= 25 or function in (53, 54)  # these blend, so they always read what is there: image n
        numbers = numbers or ((n, 1, -1) if there else (-1, 0, -1))
        key = bytearray(584)
        key[0] = function
        key[1:5], key[5:9] = bytes(kinds), bytes(reads)
        struct.pack_into("<9H", key, 8, *[TEXTURE_2D] * 9)
        struct.pack_into("<H", key, 30, flags)
        key[32], key[33] = blend, bits
        struct.pack_into("<3i", key, 312, *numbers)
        uc.mem_write(room, bytes(key))
        try:
            pixels = p.call(PIXELS, this, room, room + 600)
            if not pixels:
                return
            corners = text(p.call(CORNERS, 0, room))
            found.setdefault((corners, text(pixels)), name)
            if kinds == (1, 1, 1, 1) and not (flags or bits):
                found.setdefault((everything, text(pixels)), name + " for all")
        except (Wrong, UcError) as error:
            failed[str(error).splitlines()[0][:100]] = failed.get(str(error).splitlines()[0][:100], 0) + 1

    ours = [f for f in range(55) if not FIRST <= f <= LAST]
    for f in ours:
        for kind in range(18):
            generated(f"function {f}, kind {kind}", f, (kind,) * 4)
        for read in (1, 2) if f == 33 else (1,):  # 2 needs a corner's normal, which only 33 has
            generated(f"function {f}, read {read}", f, reads=(read,) * 4)
        for bit in range(16):
            generated(f"function {f}, flag {1 << bit:x}", f, flags=1 << bit)
        n = images[f]
        for number in ((n, 1, -1), (n, 1, n + 1), *[(-1, 0, n)] * (not 16 <= f <= 25 and f < 53)):
            generated(f"function {f}, numbers {number}", f, numbers=number)
        generated(f"function {f}, bits", f, bits=15)
    for blend in range(48):  # as many as its table has, 0x2306caf0
        for f in (0, 1, 2, 5):
            generated(f"function {f}, blend {blend:x}", f, blend=blend)
            generated(f"function {f}, blend {blend:x} with what is there", f, blend=blend, numbers=(images[f], 1, -1))
    for f in range(FIRST, LAST + 1):
        which = word(WHICH + 4 * f)
        corners = text(word(FIXED_CORNERS + 4 * which)) if which else everything
        found.setdefault((corners, text(word(FIXED + 4 * f)).replace("2DRect", "2D    ")), f"fixed {f}")
    prefix = "#define NOISE_SIZE 32\n#define DITHER_SCALE 128\n\n"
    OUTPUT.write_bytes(b"".join(f"{name}\0{prefix}{a}\0{prefix}{b}\0".encode() for (a, b), name in found.items()))
    print(f"{len(found)} different pairs, images per function {images}")
    for what, times in failed.items():
        print(f"{times} times: {what}")


main()
