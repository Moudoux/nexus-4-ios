#!/usr/bin/env python3
"""Make the volume for /private/var: journaled HFSX, filled from the root filesystem's own /private/var.

    python3 -I tools/make_var.py ROOTFS.hfsx VAR.hfsx [MIB]

mkfs.hfsplus makes the empty volume, this script writes the catalog into it (mounting would need root), and
fsck.hfsplus checks the result. SEEDS makes it the volume of a phone that has been set up: iOS would otherwise first
migrate its data and run the setup assistant, and both wait for services that can't work here. Files that are compressed in the root filesystem are stored plain, as 5420Xnu does.
"""
import plistlib
import struct
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent / "analysis"))
from hfs import Volume

FOLDER, FILE = 1, 2
HAS_ATTRIBUTES, HAS_SECURITY = 0x4, 0x8  # flags of a catalog record: extended attributes, which we don't copy
COMPRESSED = 0x20
# Folders the services want to write to, with owner, group and mode. The first is where containermanagerd was refused.
EXTRA = {"/root/Library/Logs": (0, 0, 0o777)}

# Services without their hardware, or only for Apple's servers. From m0xnu's horizon.c and 5420Xnu's mkrootfs.py (GPL-3.0).
# identityservicesd stays on: 5420Xnu saw other services loop without it.
DISABLED = ["BTServer", "CommCenter", "EscrowSecurityAlert", "adid", "aggregated", "apsd", "askpermissiond", "assistant_service", "assistantd", "atc", "awdd", "backupd", "bird", "cloudd", "coreduetd", "datamigrator", "duetexpertd", "fairplayd.H1", "familycircled", "gamed", "geod", "hangtracerd", "homed", "iaptransportd", "imagent", "itunescloudd", "itunesstored", "locationd", "lskdd", "lskdmsed", "misd", "mobileactivationd", "mobileassetd", "passd", "routined", "searchd", "sharingd", "suggestd", "symptomsd", "telephonyutilities.callservicesd", "usbptpd", "voiced", "wifiFirmwareLoader"]
BUILD, MOBILE = "13G36", 501
MIGRATED = {"LastSystemVersion": BUILD, "LastBuildVersion": BUILD}
# The hardware UUID in names of per-device settings: "NEXUS4IOS935MAKO" from build.py's nvram(), as it is and as a version 5
# UUID (m0xnu's files have that form), and zero. Which one iOS asks for hasn't been checked.
HOSTS = ("4E455855-5334-494F-5339-33354D414B4F", "4E455855-5334-594F-9339-33354D414B4F", "00000000-0000-0000-0000-000000000000")
SEEDS = {
    "/db/com.apple.xpc.launchd/disabled.plist": (0, {f"com.apple.{n}": True for n in DISABLED} | {"com.apple.identityservicesd": False}),
    "/mobile/Library/Preferences/com.apple.springboard.plist": (MOBILE, {
        "SBAutoLockTime": -1, "SBAutoDimTime": -1, "SBDontDimOrLockOnAC": True, "SBLastSystemVersion": BUILD}),
    "/mobile/Library/Preferences/.GlobalPreferences.plist": (MOBILE, {
        "AppleLanguages": ["en-US"], "AppleLanguagesDidMigrate": "9.3.5", "AppleLocale": "en_US"}),
    # The names are in SpringBoard and the dyld cache; the version is a guess.
    "/mobile/Library/Preferences/com.apple.purplebuddy.plist": (MOBILE, {
        "SetupDone": True, "SetupFinishedAllSteps": True, "SetupState": "SetupUsingAssistant", "SetupVersion": 11, "PaymentMiniBuddy3Ran": True}),
    "/root/Library/Lockdown/data_ark.plist": (0, {
        "-ActivationState": "FactoryActivated", "-ActivationStateAcknowledged": True, "-BrickState": False,
        "com.apple.mobile.chaperone-migrated": True, "com.apple.international-Language": "en-US", "com.apple.international-Locale": "en_US"}),
} | {f"{home}/Library/Preferences/{name}.plist": (owner, MIGRATED)
     for home, owner in (("/mobile", MOBILE), ("/root", 0))
     for name in ("com.apple.migration", *(f"ByHost/com.apple.migration.{host}" for host in HOSTS))}


class Entry:
    def __init__(self, kind: int, record: bytes, content: bytes = b"") -> None:
        self.kind, self.record, self.content = kind, bytearray(record), content
        self.children: dict[str, Entry] = {}
        self.number = 0


def read(source: Volume) -> Entry:
    children: dict[int, list[tuple[str, int]]] = {}
    for (parent, name), at in source.catalog.items():
        children.setdefault(parent, []).append((name, at))

    def entry(at: int) -> Entry:
        kind, = struct.unpack(">H", source.data[at:at + 2])
        if kind == FILE:
            return Entry(kind, source.data[at:at + 248], source.content(at)[0])
        made = Entry(kind, source.data[at:at + 88])
        for name, child in children.get(struct.unpack(">I", source.data[at + 8:at + 12])[0], []):
            made.children[name] = entry(child)
        return made

    root = entry(source.find("/private/var"))
    for path, (owner, group, mode) in EXTRA.items():
        *above, name = path.strip("/").split("/")
        parent = root
        for part in above:
            parent = parent.children[part]
        assert name not in parent.children
        made = parent.children[name] = Entry(FOLDER, parent.record)
        struct.pack_into(">II", made.record, 32, owner, group)
        struct.pack_into(">H", made.record, 42, 0o040000 | mode)
    seed(root)
    return root


def seed(root: Entry) -> None:
    def first_file(entry: Entry) -> Entry | None:
        return entry if entry.kind == FILE else next((f for c in entry.children.values() if (f := first_file(c))), None)

    template = first_file(root)
    assert template
    for path, (owner, settings) in SEEDS.items():
        *above, name = path.strip("/").split("/")
        parent = root
        for part in above:
            if part not in parent.children:
                folder = parent.children[part] = Entry(FOLDER, parent.record)
                struct.pack_into(">IIBBH", folder.record, 32, owner, owner, 0, 0, 0o040755)
            parent = parent.children[part]
        made = parent.children[name] = Entry(FILE, template.record, plistlib.dumps(settings, fmt=plistlib.FMT_BINARY))
        struct.pack_into(">IIBBHI", made.record, 32, owner, owner, 0, 0, 0o100644, 1)
        made.record[48:80] = bytes(32)  # the Finder's type, and a link's "slnk"


def key(parent: int, name: str) -> bytes:
    text = name.encode("utf-16-be")
    return struct.pack(">HIH", 6 + len(text), parent, len(text) // 2) + text


class Writer:
    def __init__(self, path: Path) -> None:
        self.f = path.open("r+b")
        self.header = bytearray(self.at(1024, 512))
        self.block, self.blocks = struct.unpack_from(">II", self.header, 40)

    def at(self, place: int, size: int) -> bytes:
        self.f.seek(place)
        return self.f.read(size)

    def put(self, place: int, data: bytes) -> None:
        self.f.seek(place)
        self.f.write(data)

    def allocate(self, count: int) -> int:
        """First fit, a single extent."""
        start = struct.unpack_from(">I", self.header, 112 + 16)[0] * self.block  # the bitmap's only extent
        bits = bytearray(self.at(start, (self.blocks + 7) // 8))
        run = 0
        for n in range(self.blocks):
            run = 0 if bits[n // 8] >> (7 - n % 8) & 1 else run + 1
            if run == count:
                for used in range(n - count + 1, n + 1):
                    bits[used // 8] |= 0x80 >> used % 8
                self.put(start, bits)
                free, = struct.unpack_from(">I", self.header, 48)
                struct.pack_into(">I", self.header, 48, free - count)
                return n - count + 1
        raise ValueError("volume full")


def journal_files(path: Path) -> list[tuple[bytes, bytes]]:
    """mkfs's records for the two files that hold the journal; the kernel looks them up."""
    fresh = Volume(path)
    size, = struct.unpack(">Q", fresh.data[1024 + 272:1024 + 280])
    assert size == fresh.catalog_fork[0]
    found = []
    for name, data, length in fresh.leaves(fresh.catalog_fork):
        if struct.unpack(">I", name[:4])[0] != 1 and struct.unpack(">H", fresh.data[data:data + 2])[0] in (FILE, FILE + 2):
            found.append((struct.pack(">H", len(name)) + name, fresh.data[data:data + length]))
    assert len(found) == 4, "two files with a thread record each expected"
    return found


def fsck(path: Path) -> list[str]:
    """What fsck.hfsplus reports, without the names."""
    output = subprocess.run(["fsck.hfsplus", "-n", "-f", path], check=False, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True).stdout
    return [line for line in output.splitlines() if str(path) not in line]


def catalog(volume: Writer, root: Entry, label: str, journal: list[tuple[bytes, bytes]]) -> tuple[list[tuple[bytes, bytes]], int, int, int]:
    """All records in order, the number of files and folders, and the next free number."""
    following, = struct.unpack_from(">I", volume.header, 64)
    records, files, folders = list(journal), len(journal) // 2, 0

    def add(entry: Entry, name: str, parent: int) -> None:
        nonlocal following, files, folders
        if entry is root:
            entry.number = 2
        else:
            entry.number, following = following, following + 1
        r = entry.record
        flags, = struct.unpack_from(">H", r, 2)
        struct.pack_into(">H", r, 2, flags & ~(HAS_ATTRIBUTES | HAS_SECURITY))
        struct.pack_into(">I", r, 8, entry.number)
        if entry.kind == FOLDER:
            folders += entry is not root
            struct.pack_into(">I", r, 4, len(entry.children) + (files if entry is root else 0))
            struct.pack_into(">I", r, 84, sum(c.kind == FOLDER for c in entry.children.values()))
            assert flags & 0x10, "folder count expected"
        else:
            files += 1
            r[41] &= ~COMPRESSED
            r[88:248] = bytes(160)
            if entry.content:
                count = -(-len(entry.content) // volume.block)
                first = volume.allocate(count)
                volume.put(first * volume.block, entry.content.ljust(count * volume.block, b"\0"))
                struct.pack_into(">QIIII", r, 88, len(entry.content), 0, count, first, count)
        records.append((key(parent, name), bytes(r)))
        records.append((key(entry.number, ""), struct.pack(">HH", entry.kind + 2, 0) + key(parent, name)[2:]))
        for child, below in entry.children.items():
            add(below, child, entry.number)

    add(root, label, 1)
    records.sort(key=lambda r: (r[0][2:6], r[0][8:]))  # HFSX: names compare as plain numbers
    return records, files, folders, following


def write_tree(volume: Writer, records: list[tuple[bytes, bytes]]) -> None:
    size, = struct.unpack_from(">Q", volume.header, 272)
    start, count = struct.unpack_from(">II", volume.header, 272 + 16)
    assert count * volume.block == size, "catalog in several pieces"
    start *= volume.block
    head = bytearray(volume.at(start, 512))
    node, = struct.unpack_from(">H", head, 32)
    head += volume.at(start + 512, node - 512)
    assert head[14 + 37] == 0xBC, "not case sensitive"
    total, = struct.unpack_from(">I", head, 14 + 22)

    def pack(level: list[tuple[bytes, bytes]]) -> list[list[tuple[bytes, bytes]]]:
        nodes, room = [], 0
        for record in level:
            need = len(record[0]) + len(record[1]) + 2
            if need > room:
                nodes.append([])
                room = node - 14 - 2
            nodes[-1].append(record)
            room -= need
        return nodes

    used, level, height, first_leaf, last_leaf = 1, records, 1, 0, 0
    while True:
        nodes = pack(level)
        numbers = range(used, used + len(nodes))
        used += len(nodes)
        assert used <= total
        if height == 1:
            first_leaf, last_leaf = numbers[0], numbers[-1]
        for i, content in zip(numbers, nodes, strict=True):
            raw = bytearray(node)
            struct.pack_into(">IIbBH", raw, 0, i + 1 if i != numbers[-1] else 0, i - 1 if i != numbers[0] else 0, -1 if height == 1 else 0, height, len(content))
            at = 14
            for n, (k, data) in enumerate(content):
                struct.pack_into(">H", raw, node - 2 * (n + 1), at)
                raw[at:at + len(k) + len(data)] = k + data
                at += len(k) + len(data)
            struct.pack_into(">H", raw, node - 2 * (len(content) + 1), at)
            volume.put(start + i * node, raw)
        if len(nodes) == 1:
            break
        level = [(content[0][0], struct.pack(">I", i)) for i, content in zip(numbers, nodes, strict=True)]
        height += 1
    struct.pack_into(">HIIII", head, 14, height, used - 1, len(records), first_leaf, last_leaf)
    struct.pack_into(">I", head, 14 + 26, total - used)
    bitmap, = struct.unpack_from(">H", head, node - 6)
    for i in range(used):
        head[bitmap + i // 8] |= 0x80 >> i % 8
    volume.put(start, head)


def main(source: Path, target: Path, mib: int) -> None:
    root = read(Volume(source))
    target.unlink(missing_ok=True)
    with target.open("wb") as f:
        f.truncate(mib << 20)
    subprocess.run(["mkfs.hfsplus", "-s", "-J", "-v", "Data", target], check=True)
    empty, journal = fsck(target), journal_files(target)
    volume = Writer(target)
    records, files, folders, following = catalog(volume, root, "Data", journal)
    write_tree(volume, records)
    struct.pack_into(">II", volume.header, 32, files, folders)
    struct.pack_into(">I", volume.header, 64, following)
    volume.put(1024, volume.header)
    volume.put((mib << 20) - 1024, volume.header)
    volume.f.close()
    print(f"{files} files, {folders} folders, {len(records)} records", flush=True)
    # This fsck wants a "minor repair" of the header of any volume with a journal, a fresh one and Apple's own
    # included (measured), so the measure is what it says about the empty volume.
    result = fsck(target)
    print("\n".join(result))
    assert result == empty, "fsck finds more than in an empty volume"
    print("fsck: the same as for the empty volume")


if __name__ == "__main__":
    if len(sys.argv) not in (3, 4):
        sys.exit(__doc__)
    main(Path(sys.argv[1]), Path(sys.argv[2]), int(sys.argv[3]) if len(sys.argv) == 4 else 2048)
