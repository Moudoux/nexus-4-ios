#!/usr/bin/env python3
"""Make stand-ins of iOS's own libraries to link against, with exactly the names that iOS 9.3.5 has.

    python3 -I tools/ios_stubs.py firmware/n94-13G36/dyld_shared_cache_armv7 FOLDER LIBRARY...

The names come from the export lists in dyld's shared cache, together with those of the libraries that each one passes
on (LC_REEXPORT_DYLIB). So the linker refuses a function that iOS doesn't have, instead of dyld doing so on the phone.
The stand-ins have no code. FOLDER/NAME.exports has the names, one per line.
"""
import mmap
import struct
import subprocess
import sys
from pathlib import Path

CLANG = ("clang", "--target=armv7-apple-ios9.0", "-c")
LINK = ("x86_64-apple-darwin-ld", "-arch", "armv7", "-ios_version_min", "9.0", "-dylib")
KERNEL = "/usr/lib/system/libsystem_kernel.dylib"  # the linker insists on a library to link to, except for this one
EXPORT_LISTS, REEXPORT = (0x22, 0x80000022), 0x8000001F


class Cache:
    def __init__(self, path: Path) -> None:
        with path.open("rb") as f:
            self.d = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
        assert self.d[:15] == b"dyld_v1   armv7", self.d[:16]
        maps, map_count, images, image_count = struct.unpack_from("<4I", self.d, 16)
        self.maps = [struct.unpack_from("<QQQ", self.d, maps + 32 * i) for i in range(map_count)]
        self.images = {}
        for i in range(image_count):
            address, _, _, path_at, _ = struct.unpack_from("<QQQII", self.d, images + 32 * i)
            self.images[self.text(path_at)] = self.offset(address)

    def text(self, at: int) -> str:
        return self.d[at:self.d.find(b"\0", at)].decode()

    def offset(self, address: int) -> int:
        return next(address - start + at for start, size, at in self.maps if start <= address < start + size)

    def number(self, at: int) -> tuple[int, int]:
        value = shift = 0
        while True:
            byte = self.d[at]
            at += 1
            value |= (byte & 127) << shift
            shift += 7
            if byte < 128:
                return value, at

    def trie(self, base: int) -> dict[str, tuple[int, int, int | str]]:
        """name: (flags, place in the library, address of its chooser), or (8, number of the library, its name there)"""
        names, todo = {}, [(0, b"")]
        while todo:
            node, name = todo.pop()
            size, at = self.number(base + node)
            if size:
                flags, place = self.number(at)
                value, place = self.number(place)
                other = self.text(place) if flags & 8 else self.number(place)[0] if flags & 16 else 0
                names[name.decode()] = flags, value, other
            at += size
            children = self.d[at]
            at += 1
            for _ in range(children):
                end = self.d.find(b"\0", at)
                child, after = self.number(end + 1)
                todo.append((child, name + self.d[at:end]))
                at = after
        return names

    def exports(self, library: str) -> dict[str, tuple]:
        """Names of the library and of those it passes on, each with the library it is in and what trie() says."""
        header = self.images[library]
        count, at, names = struct.unpack_from("<I", self.d, header + 16)[0], header + 28, {}
        for _ in range(count):
            command, size = struct.unpack_from("<II", self.d, at)
            if command in EXPORT_LISTS:
                start, length = struct.unpack_from("<II", self.d, at + 40)
                if length:
                    names = {n: (library, *about) for n, about in self.trie(start).items()} | names
            elif command == REEXPORT:
                names = self.exports(self.text(at + struct.unpack_from("<I", self.d, at + 8)[0])) | names
            at += size
        return names


def stub(folder: Path, library: str, names: set[str], link: list[Path]) -> Path:
    out = folder / Path(library).name
    source, code = out.with_suffix(".s"), out.with_suffix(".o")
    source.write_text(".text\n" + "".join(f'.globl "{n}"\n.p2align 2\n"{n}":\n.long 0\n' for n in sorted(names)))
    subprocess.run([*CLANG, source, "-o", code], check=True)
    subprocess.run([*LINK, "-install_name", library, "-o", out, code, *link], check=True)
    source.unlink()
    code.unlink()
    return out


def main(cache: Cache, folder: Path, libraries: list[str]) -> None:
    folder.mkdir(parents=True, exist_ok=True)
    first = stub(folder, KERNEL, {"nothing"}, [])
    for library in libraries:
        names = cache.exports(library)
        stub(folder, library, names, [first])
        (folder / f"{Path(library).name}.exports").write_text("".join(f"{n}\n" for n in sorted(names)))
        print(f"{library}: {len(names)} names")


if __name__ == "__main__":
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    main(Cache(Path(sys.argv[1])), Path(sys.argv[2]), sys.argv[3:])
