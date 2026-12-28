#!/usr/bin/env python3
"""Does iOS's libGFXShared find everything it wants in our OpenGL bundle?

    python3 -I tools/analysis/check_bundle.py firmware/n94-13G36/dyld_shared_cache_armv7 firmware/build/glbundle

The names it asks for come from its own list in dyld's cache. The linker has already refused functions that iOS doesn't have.
"""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from ios_stubs import Cache

WANTED, COUNT = 0x34590134, 129  # used at 0x22635620, _gfxInitializeLibrary
MOST = 20 << 20


def main(cache: Cache, path: Path) -> None:
    d = path.read_bytes()
    wrong = []
    magic, cpu, sub, kind, commands = struct.unpack_from("<5I", d)
    if (magic, cpu, sub & 0xFFFFFF, kind) != (0xFEEDFACE, 12, 9, 8):
        wrong.append("not a bundle for armv7")
    at, found, libraries = 28, {}, []
    trie = signature = False
    for _ in range(commands):
        command, size = struct.unpack_from("<2I", d, at)
        found[command] = at
        if command == 0xC:
            libraries.append(d[at + 24:d.index(b"\0", at + 24)].decode())
        at += size
    trie, signature = found.get(0x80000022), found.get(0x1D)
    wrong += [f"no {name}" for name, command in (("LC_UUID", 0x1B), ("code signature", 0x1D), ("lists for dyld", 0x80000022)) if command not in found]
    if trie and struct.unpack_from("<I", d, trie + 28)[0]:
        wrong.append("weak names, which other libraries could replace")
    exports = set()
    if trie:
        start, length = struct.unpack_from("<2I", d, trie + 40)
        mine = Cache.__new__(Cache)
        mine.d = d[start:start + length] + bytes(16)
        exports = set(mine.trie(0))
    names = []
    for i in range(COUNT):
        pointer = struct.unpack_from("<I", cache.d, cache.offset(WANTED + 4 * i))[0]
        names.append("_" + cache.text(cache.offset(pointer)))
    missing = [n for n in [*names, "_gldInitializeLibrary", "_gldTerminateLibrary"] if n not in exports]
    if missing:
        wrong.append(f"missing: {' '.join(missing)}")
    if other := [n for n in exports if not n.startswith("_gld")]:
        wrong.append(f"exports more than it should: {other[:5]}")
    if unknown := [name for name in libraries if name not in cache.images]:
        wrong.append(f"iOS has no {unknown}")
    if len(d) > MOST:
        wrong.append(f"{len(d)} bytes")
    print(f"{len(d)} bytes, {len(exports)} exported names, all {len(names)} wanted ones there: {not missing}\nneeds {' '.join(libraries)}")
    sys.exit("RESULT: FAILED: " + "; ".join(wrong) if wrong else print("RESULT: PASSED"))


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(Cache(Path(sys.argv[1])), Path(sys.argv[2]))
