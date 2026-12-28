#!/usr/bin/env python3
"""Look into an HFSX volume without mounting it (mounting needs root).

    python3 -I tools/analysis/hfs.py VOLUME ls PATH
    python3 -I tools/analysis/hfs.py VOLUME info PATH          where its data lies, and its compression
    python3 -I tools/analysis/hfs.py VOLUME get PATH OUTPUT

Reads only. Layout from Apple's TN1150 and xnu's decmpfs.h.
"""
import mmap
import stat
import struct
import sys
import zlib
from itertools import pairwise
from pathlib import Path


class Volume:
    def __init__(self, path: Path) -> None:
        with path.open("rb") as f:
            self.data = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
        header = self.data[1024:1536]
        assert header[:2] in (b"HX", b"H+"), "not an HFS+ volume"
        self.block = struct.unpack(">I", header[40:44])[0]
        forks = [self.fork(header[at:at + 80]) for at in (112, 192, 272, 352, 432)]  # allocation, extents, catalog, attributes, startup
        self.overflow: dict[tuple[int, int], list[tuple[int, int, int]]] = {}
        for key, at, _ in self.leaves(forks[1]):
            kind, _, number, start = struct.unpack(">BBII", key)
            self.overflow.setdefault((number, kind), []).append((start, *(at, 0)))
        self.catalog: dict[tuple[int, str], int] = {}
        self.catalog_fork, self.attributes_fork = forks[2], forks[3]
        for key, at, _ in self.leaves(forks[2]):
            parent, length = struct.unpack(">IH", key[:6])
            if struct.unpack(">H", self.data[at:at + 2])[0] in (1, 2):
                self.catalog[parent, key[6:6 + 2 * length].decode("utf-16-be")] = at

    def fork(self, raw: bytes) -> tuple[int, list[tuple[int, int]]]:
        size = struct.unpack(">Q", raw[:8])[0]
        extents = [struct.unpack(">II", raw[16 + 8 * i:24 + 8 * i]) for i in range(8)]
        return size, [e for e in extents if e[1]]

    def extents(self, number: int, kind: int, fork: tuple[int, list[tuple[int, int]]]) -> list[tuple[int, int]]:
        size, found = fork[0], list(fork[1])
        for _, at, _ in sorted(self.overflow.get((number, kind), [])):
            found += [e for e in (struct.unpack(">II", self.data[at + 8 * i:at + 8 * i + 8]) for i in range(8)) if e[1]]
        assert sum(n for _, n in found) * self.block >= size
        return found

    def where(self, extents: list[tuple[int, int]], offset: int) -> int:
        """The place in the volume of an offset in a fork."""
        for start, count in extents:
            if offset < count * self.block:
                return start * self.block + offset
            offset -= count * self.block
        raise ValueError("behind the end")

    def leaves(self, fork: tuple[int, list[tuple[int, int]]]):
        """Every record of a B-tree: key, place of the data in the volume, its length."""
        size, extents = fork
        if not size:
            return
        at = self.where(extents, 0)
        node = struct.unpack(">H", self.data[at + 32:at + 34])[0]
        current = struct.unpack(">I", self.data[at + 24:at + 28])[0]
        while current:
            # A node may be larger than a block, but an extent never splits one here.
            at = self.where(extents, current * node)
            assert self.where(extents, current * node + node - 1) == at + node - 1, "split node"
            current, _, kind, _, records = struct.unpack(">IIbBH", self.data[at:at + 12])
            assert kind == -1
            places = struct.unpack(f">{records + 1}H", self.data[at + node - 2 * (records + 1):at + node])[::-1]
            for first, last in pairwise(places):
                length = struct.unpack(">H", self.data[at + first:at + first + 2])[0]
                begin = first + 2 + length + (length & 1)
                yield self.data[at + first + 2:at + first + 2 + length], at + begin, last - begin

    def find(self, path: str) -> int:
        number, at = 2, 0
        for part in path.strip("/").split("/"):
            at = self.catalog[number, part]
            number = struct.unpack(">I", self.data[at + 8:at + 12])[0]
        return at

    def attributes(self, number: int) -> dict[str, tuple[int, int]]:
        """Inline extended attributes of a file: place and length."""
        found = {}
        for key, at, _ in self.leaves(self.attributes_fork):
            _, owner, _, length = struct.unpack(">HIIH", key[:12])
            if owner == number:
                kind, _, _, size = struct.unpack(">IIII", self.data[at:at + 16])
                assert kind == 0x10, "attribute isn't inline"
                found[key[12:12 + 2 * length].decode("utf-16-be")] = (at + 16, size)
        return found

    def content(self, at: int) -> tuple[bytes, str]:
        """A file's bytes and a description of how they are stored."""
        number = struct.unpack(">I", self.data[at + 8:at + 12])[0]
        def read(offset: int, kind: int) -> tuple[bytes, list[tuple[int, int]]]:
            fork = self.fork(self.data[at + offset:at + offset + 80])
            extents = self.extents(number, kind, fork)
            return b"".join(self.data[s * self.block:(s + n) * self.block] for s, n in extents)[:fork[0]], extents
        data, extents = read(88, 0)
        if not self.data[at + 41] & 0x20:  # UF_COMPRESSED
            return data, f"plain, extents {extents}"
        place, size = self.attributes(number)["com.apple.decmpfs"]
        head = self.data[place:place + size]
        magic, kind, length = struct.unpack("<4sIQ", head[:16])
        assert magic == b"fpmc" and kind in (3, 4), f"compression {kind}"
        text = f"compression {kind}, attribute at {place:#x}, {size} bytes, {length} unpacked"
        if kind == 3:
            return (head[17:] if head[16] == 0xFF else zlib.decompress(head[16:]))[:length], text
        fork, extents = read(168, 0xFF)
        start = struct.unpack(">I", fork[:4])[0] + 4
        out = b""
        for i in range(struct.unpack("<I", fork[start:start + 4])[0]):
            offset, count = struct.unpack("<II", fork[start + 4 + 8 * i:start + 12 + 8 * i])
            piece = fork[start + offset:start + offset + count]
            out += piece[1:] if piece[0] & 0xF == 0xF else zlib.decompress(piece)
        assert len(out) == length
        return out, f"{text}, resource fork {len(fork)} bytes, extents {extents}"


def main() -> None:
    volume, action, path = Volume(Path(sys.argv[1])), sys.argv[2], sys.argv[3]
    if action == "ls":
        folder = struct.unpack(">I", volume.data[(at := volume.find(path)) + 8:at + 12])[0]
        for (parent, name), at in volume.catalog.items():
            if parent == folder:
                mode = struct.unpack(">H", volume.data[at + 42:at + 44])[0]
                size = struct.unpack(">Q", volume.data[at + 88:at + 96])[0] if volume.data[at + 1] == 2 else 0
                print(stat.filemode(mode), *struct.unpack(">II", volume.data[at + 32:at + 40]), size, name)
        return
    data, text = volume.content(volume.find(path))
    print(f"{path}: {len(data)} bytes, {text}")
    if action == "get":
        Path(sys.argv[4]).write_bytes(data)


if __name__ == "__main__":
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    main()
