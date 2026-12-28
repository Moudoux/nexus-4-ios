"""Names for the "hot" lines of a log (xnu/processes.c): where backboardd spends its time.

    python3 -I tools/analysis/hot.py LOG CACHE [ADDRESSES] [--image=firmware/build/NAME] [--bundle=firmware/build/BUNDLE]

CACHE is /System/Library/Caches/com.apple.dyld/dyld_shared_cache_armv7 (hfs.py gets it). With ADDRESSES it also shows that
many of the busiest addresses. iOS shifts its libraries by another amount at every boot. The return addresses give it away:
only with the right shift is there a call in front of nearly all of them.
--image names our own part of the kernel, from the folder next to the image that ran. --bundle names Mesa, from the bundle in it
and its .map; its place is found the same way.
"""
import bisect
import mmap
import re
import struct
import subprocess
import sys
from collections import Counter


class Cache:
    def __init__(self, path: str) -> None:
        with open(path, "rb") as f:
            self.data = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
        assert self.data[:15] == b"dyld_v1   armv7"
        at, count, self.images, self.image_count = struct.unpack_from("<4I", self.data, 16)
        self.maps = [struct.unpack_from("<3Q", self.data, at + 32 * i) for i in range(count)]
        self.local, = struct.unpack_from("<Q", self.data, 72)
        self.start, self.text = self.maps[0][0], self.maps[0][1]
        self.end = max(a + s for a, s, _ in self.maps)
        self.names: dict[int, tuple[list[int], list[str], str]] = {}

    def offset(self, va: int) -> int:
        return next(va - a + o for a, s, o in self.maps if a <= va < a + s)

    def string(self, at: int) -> str:
        return self.data[at:self.data.find(b"\0", at)].decode("latin1")

    def called_before(self, back: int) -> bool:
        """Is there a call in front of this return address?"""
        at = back & ~1
        if not self.start + 4 <= at < self.start + self.text:
            return False
        first, second = struct.unpack_from("<HH", self.data, at - 4 - self.start)
        if back & 1:
            return first & 0xF800 == 0xF000 and second & 0xC000 == 0xC000 or second & 0xFF87 == 0x4780
        word = second << 16 | first
        return back & 2 == 0 and (word >> 24 & 0xF == 0xB or word >> 25 == 0x7D or word & 0x0FFFFFF0 == 0x012FFF30)

    def image(self, va: int) -> int | None:
        """The offset of the library that holds this address."""
        best = None
        for i in range(self.image_count):
            start, = struct.unpack_from("<Q", self.data, self.images + 32 * i)
            if start <= va and (best is None or start > best):
                best = start
        return self.offset(best) if best else None

    def symbols(self, head: int) -> tuple[list[int], list[str], str]:
        found: dict[int, str] = {}

        def read(table: int, strings: int, count: int) -> None:
            for i in range(count):
                name, kind, _, _, value = struct.unpack_from("<IBBHI", self.data, table + 12 * i)
                if kind & 0xEE == 0x0E and (text := self.string(strings + name)) != "<redacted>":
                    found.setdefault(value & ~1, text)

        library, at = "?", head + 28
        for _ in range(struct.unpack_from("<I", self.data, head + 16)[0]):
            command, size = struct.unpack_from("<II", self.data, at)
            if command == 2:
                table, count, strings, _ = struct.unpack_from("<4I", self.data, at + 8)
                read(table, strings, count)
            if command == 13:
                library = self.string(at + struct.unpack_from("<I", self.data, at + 8)[0]).split("/")[-1]
            at += size
        if self.local:
            table, _, strings, _, entries, count = struct.unpack_from("<6I", self.data, self.local)
            for i in range(count):
                place, first, number = struct.unpack_from("<3I", self.data, self.local + entries + 12 * i)
                if place == head:
                    read(self.local + table + 12 * first, self.local + strings, number)
        places = sorted(found)
        text = "\n".join(found[a] for a in places)
        names = subprocess.run(["c++filt", "-_"], input=text, capture_output=True, text=True, check=True).stdout.split("\n")
        return places, names, library

    def name(self, va: int) -> str:
        head = self.image(va)
        if head is None:
            return "?"
        if head not in self.names:
            self.names[head] = self.symbols(head)
        places, names, library = self.names[head]
        i = bisect.bisect_right(places, va | 15) - 1  # va is the start of a 16 byte piece
        return f"{library}: {names[i] if i >= 0 else '?'}"


class Ours:
    """Names for the code we built ourselves."""
    def __init__(self, image: str | None, bundle: str | None, callers: Counter[int]) -> None:
        self.kernel, self.mesa, self.by, self.text = [], [], 0, range(0)
        if image:
            out = subprocess.run(["llvm-nm", "-S", f"{image}/shim.elf"], capture_output=True, text=True, check=True).stdout
            self.kernel = sorted((int(f[0], 16) & ~1, int(f[1], 16), f[3]) for line in out.splitlines() if len(f := line.split()) == 4 and f[2] in "tT")
        if bundle:
            with open(f"{bundle}.map", encoding="latin1") as f:
                sections, names = f.read().split("# Sections:")[1].split("# Symbols:")
            start, size = next((int(f[0], 16), int(f[1], 16)) for line in sections.splitlines() if (f := line.split())[-1:] == ["__text"])
            self.mesa = sorted((int(f[0], 16), int(f[1], 16), f[2].split("] ", 1)[-1]) for line in names.splitlines() if len(f := line.split("\t", 2)) == 3 and f[0][:2] == "0x")
            self.text = range(start, start + size)
            with open(bundle, "rb") as f:
                code = f.read()

            def called(at: int) -> bool:  # the file's first segment starts at 0, so an address in it is a place in the file
                if at - 4 not in self.text:
                    return False
                first, second = struct.unpack_from("<HH", code, (at & ~1) - 4)
                return first & 0xF800 == 0xF000 and second & 0xC000 == 0xC000 or second & 0xFF87 == 0x4780
            low = [a for a in callers if a & 1 and 0x10000 < a < 0x1F000000]
            scores = Counter({s: sum(called(a - s) for a in low) for s in range(0, 0x10000000, 4096)})
            (self.by, score), (_, following) = scores.most_common(2)
            print(f"the bundle at {self.by:#x}: a call in front of {score} of {len(low)} different return addresses, next best place {following}")
            if score < 2 * following:
                sys.exit("that isn't clear enough to name the bundle's code")

    def name(self, at: int) -> str | None:
        for label, places, address in (("our kernel part", self.kernel, at), ("Mesa", self.mesa, at - self.by)):
            i = bisect.bisect_right(places, (address | 15, 1 << 32)) - 1  # address is often the start of a 16 byte piece
            if i >= 0 and address < places[i][0] + places[i][1]:
                return f"{label}: {places[i][2]}"
        return None


def shift(cache: Cache, callers: Counter[int]) -> int:
    """Each address counts once: a few busy ones would decide it otherwise."""
    room = 0x40000000 - cache.end  # the shared region ends there
    scores = Counter({s: sum(cache.called_before(a - s) for a in callers) for s in range(0, room, 4096)})
    (best, score), (_, next_score) = scores.most_common(2)
    inside = sum(cache.start <= a < 0x40000000 for a in callers)
    print(f"libraries shifted by {best:#x}: a call in front of {score} of {inside} different return addresses, next best shift {next_score}")
    if score < 2 * next_score or score < inside / 2:
        sys.exit("that isn't clear enough to name anything")
    return best


def main(log: str, path: str, most: int, image: str | None, bundle: str | None) -> None:
    periods, callers = [], Counter()
    with open(log, encoding="latin1") as f:
        for line in f:
            if m := re.match(r"\[shim\] hot: (.*)", line):
                periods.append([m[1], {}])
            elif (m := re.match(r"\[shim\] (?:hot )?(code|callers|entries|entry callers|idle|early timers):(.*)", line)) and periods:
                places = Counter({int(a, 16): int(n) for a, n in re.findall(r"([0-9a-f]{8}):(\d+)", m[2])})
                periods[-1][1][m[1]] = places
                if m[1] == "callers":
                    callers += places
    if not callers:
        sys.exit("no samples in this log")
    cache = Cache(path)
    by, ours = shift(cache, callers), Ours(image, bundle, callers)

    def name(at: int) -> str:
        if known := ours.name(at):
            return known
        if at >= 0x80000000:
            return f"kernel {at:#x}"
        return cache.name(at - by) if cache.start <= at - by < cache.end else "backboardd itself or its stack"

    for title, lists in periods:
        total = int(title.split()[0])
        print(f"\n== {title}")
        for kind, label in (("code", "in"), ("callers", "called from"), ("entries", "while it waits for or is in the kernel, called or faulted at"),
                            ("entry callers", "and that was called from"), ("idle", "samples of the kernel itself and idling"),
                            ("early timers", "kernel timer set to a time that is over, return addresses")):
            functions: Counter[str] = Counter()
            for at, n in lists.get(kind, {}).items():
                functions[name(at)] += n
            if not functions:
                continue
            if kind in ("idle", "early timers"):
                print(f"  {label}: " + " ".join(f"{text.split()[-1]}:{n}" for text, n in functions.most_common(16)))
                continue
            print(f"  {label} ({100 * sum(functions.values()) // total} % of the samples are listed)")
            for text, n in functions.most_common(16):
                print(f"  {100 * n / total:5.1f} %  {text[:170]}")
        for at, n in lists.get("code", Counter()).most_common(most):
            print(f"  {n:5}  {at if at >= 0x80000000 else at - by:#x}  {name(at)[:120]}")


if __name__ == "__main__":
    options = dict(a[2:].split("=", 1) for a in sys.argv[1:] if a.startswith("--") and "=" in a)
    rest = [a for a in sys.argv[1:] if not a.startswith("--")]
    if len(rest) not in (2, 3) or set(options) - {"image", "bundle"}:
        sys.exit(__doc__)
    main(rest[0], rest[1], int(rest[2]) if rest[2:] else 0, options.get("image"), options.get("bundle"))
