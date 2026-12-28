#!/usr/bin/env python3
"""Compare what Mesa sent to the GPU in two recordings (FD_RD_DUMP=full), apart from where its buffers lie.

    python3 -I tools/analysis/mesa_compare.py ONE.rd OTHER.rd

Goes through the lists and those they call, word by word. Two different words are only the same if both are addresses of the same
place in the same buffer (counted in the order in which they are first used); then the shaders, corners and textures that lie there are
compared as well.
"""
import gzip
import struct
import sys
from pathlib import Path

GPUADDR, COMMANDS, CONTENTS = 3, 6, 12  # rd_sect_type in freedreno/common/redump.h
# RB_Z_CLAMP_MIN: fd3_emit.c turns -16777215.0 into an unsigned number, which C leaves open: x86 makes this of it and ARM 0. (command, word): (x86, ARM)
BY_PROCESSOR = {(0x00012114, 1): (0xFF000001, 0)}


class Recording:
    def __init__(self, path: str) -> None:
        raw = Path(path).read_bytes()
        raw = gzip.decompress(raw) if raw[:2] == b"\x1f\x8b" else raw
        self.buffers, self.jobs, self.order, at, address = {}, [], [], 0, None
        while at + 8 <= len(raw):
            kind, size = struct.unpack_from("<2I", raw, at)
            body = raw[at + 8:at + 8 + size]
            at += 8 + size
            if kind == 0xFFFFFFFF:
                continue
            if kind == GPUADDR:
                low, length, high = struct.unpack("<3I", body[:12].ljust(12, b"\0"))
                address = (low | high << 32, length)
                self.buffers[address[0]] = b"\0" * length
            elif kind == CONTENTS:
                assert address and len(body) == address[1]
                self.buffers[address[0]] = body
            elif kind == COMMANDS:
                low, words, high = struct.unpack("<3I", body[:12].ljust(12, b"\0"))
                self.jobs.append((low | high << 32, words))
        assert self.jobs, f"{path}: no commands"

    def place(self, address: int) -> tuple[int, int] | None:
        for start, body in self.buffers.items():
            if start <= address < start + len(body):
                return start, address - start
        return None

    def words(self, address: int, count: int) -> tuple[int, ...]:
        found = self.place(address)
        assert found, f"{address:x} isn't in a buffer"
        body = self.buffers[found[0]][found[1]:found[1] + count * 4]
        return struct.unpack(f"<{len(body) // 4}I", body)


class Compare:
    def __init__(self, one: Recording, other: Recording) -> None:
        self.one, self.other, self.same, self.count, self.addresses, self.read, self.looked, self.written = one, other, {}, 0, 0, 0, set(), set()

    def address(self, a: int, b: int, words: int = 0) -> bool:
        """The same place in the same buffer? Some registers hold an address divided by 2 or with flags in its lowest bits."""
        for shift, flags in ((0, 0), (0, 31), (1, 0), (5, 0)):
            if a & flags != b & flags:
                continue
            p, q = self.one.place((a & ~flags) << shift), self.other.place((b & ~flags) << shift)
            if p and q and p[1] == q[1] and self.same.setdefault(p[0], q[0]) == q[0]:
                self.addresses += 1
                if words:
                    self.contents((a & ~flags) << shift, (b & ~flags) << shift, words)
                return True
        return False

    def contents(self, a: int, b: int, words: int) -> None:
        if (a, b, words) in self.looked:
            return
        self.looked.add((a, b, words))
        if a in self.written:
            return
        for n, (i, j) in enumerate(zip(self.one.words(a, words), self.other.words(b, words), strict=True)):
            assert i == j or self.address(i, j), f"what lies at {a:x} and {b:x} differs in word {n}: {i:x} {j:x}"
            self.read += 1

    @staticmethod
    def reads(head: int, n: int, first: int) -> int:
        """How many words the GPU reads at the address in word n of a command. Not what it writes: a recording may be from before that."""
        if head >> 30 == 0:
            register = (head & 0x7FFF) + n - 1
            return 24 if 0x2247 <= register < 0x2266 and register & 1 else 0  # VFD_FETCH: three corners of eight numbers
        if head >> 30 == 3 and head >> 8 & 0xFF == 0x30:  # CP_LOAD_STATE
            if n == 2 and first >> 16 & 7 == 4:
                return (first >> 22) * 8  # a shader
            return 256 if n == 3 and first >> 19 & 7 == 3 else 0  # where a texture lies
        return 0

    def list(self, a: tuple[int, int], b: tuple[int, int], depth: int = 0) -> None:
        assert a[1] == b[1], f"lists of {a[1]} and {b[1]} words"
        x, y, at = self.one.words(*a), self.other.words(*b), 0
        while at < len(x):
            head = x[at]
            assert head == y[at], f"another command at word {at} of a list: {head:x} {y[at]:x}"
            size, op = 0 if head >> 30 == 2 else (head >> 16 & 0x3FFF) + 1, head >> 8 & 0xFF
            for n in range(at + 1, at + 1 + size):
                if BY_PROCESSOR.get((head, n - at)) in ((x[n], y[n]), (y[n], x[n])):
                    continue
                assert self.address(x[n], y[n], self.reads(head, n - at, x[at + 1])) or x[n] == y[n], f"word {n - at} of command {head:x}: {x[n]:x} {y[n]:x}"
            if head >> 30 == 3 and op == 0x3D:  # CP_MEM_WRITE: the numbers are in the list, and only one recording may have them in place
                self.written.add(x[at + 1])
            if head >> 30 == 3 and op in (0x37, 0x3F):
                self.list((x[at + 1], x[at + 2]), (y[at + 1], y[at + 2]), depth + 1)
            at += 1 + size
        self.count += len(x)


def main(one: Recording, other: Recording) -> None:
    c = Compare(one, other)
    assert len(one.jobs) == len(other.jobs), f"{len(one.jobs)} and {len(other.jobs)} lists"
    for a, b in zip(one.jobs, other.jobs, strict=True):
        c.list(a, b)
    print(f"the same: {len(one.jobs)} lists, {c.count} words with those they call, {c.addresses} addresses, {c.read} words that lie there")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    try:
        main(Recording(sys.argv[1]), Recording(sys.argv[2]))
    except AssertionError as e:
        sys.exit(f"DIFFERENT: {e}")
