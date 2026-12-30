#!/usr/bin/env python3
"""Build the boot image: our loader, and the patched iPhone 4S kernel behind it.

    build.py OUTPUT.img [--ramdisk FILE [--storage-test | --speed-test]] [--seconds N] [--panic] [--args "BOOT ARGUMENTS"]
    build.py OUTPUT.img --emmc-root VOLUME.hfsx [--overlay VOLUME.hfsx] [--normal-boot] [--display [--fast] [--uncached] [--gpu]] [--seconds N] [--args "BOOT ARGUMENTS"]
    build.py OUTPUT.img --checks [--ramdisk FILE]
    build.py OUTPUT.img --collect
    build.py OUTPUT.img --emmc-test
    build.py OUTPUT.img --emmc-write-test
    build.py OUTPUT.img --gpu-test
    build.py OUTPUT.img --gpu-memory-test
    build.py OUTPUT.img --gpu-table-test
    build.py OUTPUT.img --gpu-queue-test
    build.py OUTPUT.img --gpu-client-test
    build.py OUTPUT.img --gpu-draw-test
    build.py OUTPUT.img --mdp-table-test

The kernel runs for N seconds, then the phone resets; with --panic the kernel panics
first, to test that its report reaches the log. --ramdisk takes a raw HFS+ image and makes
it the root file system. With --storage-test every read of it also reads the phone's
storage and compares that with checksums of backup/; the log has the count.
--speed-test makes the processor and its L2 cache faster while the RAM disk's programs run, and compares checksums
(xnu/speed.c). It goes without the phone's storage.
--emmc-root makes the start of the phone's userdata partition the root file system, read
only. VOLUME.hfsx is what was written there; only its size is used. With --overlay the image brings the blocks along in
which the other volume differs, in the place of a RAM disk, and the driver reads them instead. --normal-boot is for
a volume from tools/patch_rootfs.py: launchd runs its boot tasks instead of the restore
environment and mounts md1, /private/var, which the kernel can WRITE (VAR_FIRST in layout.h).
--compare-vsync completes pictures by our own timer and by the screen's interrupt in turns of 2 s, with numbers for each.
--direct shows iOS's pictures where they are, through a page table for the display unit, instead of copying them (xnu/screen_table.c).
--compare-direct does that and copying in turns of 2 s, with numbers for each.

--display lets iOS draw on the screen (xnu/display.c) and gives it a stand-in for the iPhone's
key store (xnu/keystore.c). --fast runs the processor at 1026 MHz instead of 918, below 60 degrees (xnu/speed.c).
--uncached leaves the memory that programs draw in uncached, as on the iPhone, to compare speeds.
--gpu lets programs use the GPU (xnu/gpu_client.c), hidden from iOS's own graphics. The test program is in user/gputest.c.
--gl shows it to iOS's OpenGL, which then loads our bundle: it has to be in the overlay (tools/patch_rootfs.py).
--checks makes a loader that tests the phone and doesn't start the kernel.
--collect makes the image that fetches the kernel's log after a run.
--emmc-test makes one that reads the phone's storage without the kernel and compares it
with backup/. It holds checksums of the backup and prints only whether they match.
--emmc-write-test OVERWRITES 4 MiB at the end of the /private/var range in userdata and
reads them back.
--gpu-test makes one that switches the GPU's clocks on, at speeds the present voltage allows, and checks that it
answers (xnu/gpu_test.c). It stops if the GPU's power switch is off.
--gpu-memory-test loads the GPU's microcode and lets it read commands from memory and write numbers to it
(xnu/gpu_memory_test.c). It stops before that if the memory protection units don't answer.
--gpu-table-test does it through a page table, with scattered pages, and ends with a wrong address (xnu/gpu_table_test.c).
--gpu-queue-test tries what the kernel part needs: the GPU's and the protection's interrupts, two page tables taking
turns, and a reset when the GPU is stuck (xnu/gpu_queue_test.c).
--gpu-client-test runs the kernel part itself (xnu/gpu_client.c) without the kernel, for the emulator.
--gpu-draw-test draws triangles into memory with Mesa's own commands and checks every pixel (xnu/gpu_draw_test.c).
--mdp-table-test lets the screen show pictures from scattered pages, through a page table (xnu/mdp_table_test.c).
The result contains Apple's kernel, so it belongs in firmware/.

The patch sites come from ios-jflte and 5420Xnu (GPL-3.0), except for KRAIT.
"""
import argparse
import hashlib
import os
import re
import struct
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
PROJECT = HERE.parent
PROBE = PROJECT / "probe"
FIRMWARE = PROJECT / "firmware/n94-13G36"

DEFINES = {name: int(value, 0) for name, value in
           re.findall(r"^#define (\w+) (\w+)", (HERE / "layout.h").read_text(), re.MULTILINE)}
VIRT, PHYS, MEMSIZE, SHIM_DATA = (DEFINES[n] for n in ("VIRT", "PHYS", "MEMSIZE", "SHIM_DATA"))
LOADER_VA, PAYLOAD_VA = 0x80208000, DEFINES["PAYLOAD"]
RAMDISK_VA = DEFINES["RAMDISK"]
OVERLAY_MOST = 8192  # blocks of 4096 bytes. They travel in the RAM disk's slot, which has carried 40 MB
ENTRY = 0x800C70C8

NOP, THUMB_NOP = bytes.fromhex("00f020e3"), bytes.fromhex("00bf")
SHIM_TEXT = (0x800C5110, 0x800C6000)  # zeros between two functions
# The code of AppleVXE380, the iPhone's video encoder. It only starts for a device tree
# entry compatible with "vxe,...", which device_tree() removes, and no other driver uses it.
DRIVER_AREA = (0x81100A48, 0x81124EF8)
DRIVER_AREA_HASH = 0xE64B45DF

# Address: (original bytes, new bytes).
PATCHES = {
    # The kernel's physical and virtual base differ here: use the virtual one.
    0x800BE3A4: ("dbf80000", "5bf8040c"),
    # Don't wait 30 s for a clock chip driver.
    0x8027BB8A: ("4af600410546cff623410622", "44f240210546c0f20f010022"),
    0x8054C5C2: ("59d0", "00bf"),
    # AMFI: read its boot arguments although the kernel says debugging isn't allowed.
    0x80764FEC: ("71d0", "00bf"),
}
# Cortex-A9 registers that Krait doesn't have, or where the bits mean something else.
KRAIT = {
    0x800BE318: ("1fee304f24f088740fee304f", THUMB_NOP * 6),  # c15,c0,1
    0x800BD408: ("01ee305f", THUMB_NOP * 2),  # ACTLR around sleep
    0x800BD438: ("01ee305f", THUMB_NOP * 2),
}
# For --display, from m0xnu's mkxnu.py (GPL-3.0). Without the iPhone's key hardware, AppleKeyStore would wait forever or
# refuse; without its video memory, IOSurface would wait forever.
DISPLAY = {
    0x80FA0986: ("00f0f9fc", "002000bf"),  # keep the "effaceable" keys in software
    0x80FA125C: ("15f002fc", "002000bf"),  # don't wait for IOAESAccelerator
    0x80FA1B10: ("90b5", "7047"),  # don't wait for the system keybag
    0x80FA24B4: ("0020", "0420"),  # lock state (selector 7): unlocked since boot
    0x80FA2504: ("fdf7a0ff", "002000bf"),
    0x80FA36BE: ("58b9", "0be0"),  # six more waits for the keybag
    0x80FA36D4: ("f4d0", "00bf"),
    0x80FA374C: ("f4d0", "00bf"),
    0x80FA37D2: ("f4d0", "00bf"),
    0x80FA38B0: ("f4d0", "00bf"),
    0x80FA3ECC: ("72d0", "00bf"),
    0x80FA3FCA: ("f4d0", "00bf"),
    # Holding and releasing the "don't lock" assertion (selectors 26 and 27) fails without a key bag, and a program that
    # needs it asks forever. There is no passcode, so nothing locks: say yes.
    0x80FA1EFC: ("fef7d0f8", "002000bf"),
    0x80FA1FAC: ("fef778f8", "002000bf"),
    # Protection classes of files: say yes instead of ENOTSUP on a volume without them.
    0x8026BFA6: ("2d26", "0026"),
    0x8026C0D4: ("2d25", "0025"),
    0x8028D554: ("2d20", "0020"),
    0x8028D616: ("2d20", "0020"),
    0x80616806: ("d0b1", "1ae0"),  # IOSurface: no /vram and no /arm-io/edram
    0x80616850: ("e0b1", "1ce0"),
}
# IOSurface: every surface is cached, whatever its creator asks for. backboardd asks for uncached memory (0x100) for the
# screen and write-combined memory (0x400) for the programs' surfaces, because on the iPhone the GPU draws. Here the
# processor does, and it reads those surfaces to blend. Nothing but the processor uses them.
CACHED = {0x80612D20: ("00f4e060", "002000bf")}
# For --gl: the bundle that iOS's OpenGL loads, IOGLESBundleName in the PowerVR driver's description. iOS looks for it where
# tools/patch_rootfs.py has put ours; the name is as long as Apple's.
GL = {0x81211F1F: (b"IMGSGX543GLDriver".hex(), b"Trek.Release.bbfw".hex())}
DISPLAY_HOOKS = {
    0x80F9FEF0: ("b0b502af83b0bd68", "keystore_device_state"),
    0x80FAF5A4: ("f0b503af82b01546", "keystore_configuration"),
    0x80FA1234: ("f0b503af05462c46", "keystore_find_aes"),
    0x80F9F35C: ("f0b503af2de9000d", "keystore_aes"),
    0x80FA0DEC: ("f0b503af2de90005", "keystore_wrap"),
    0x80FA0FFC: ("f0b503af2de90005", "keystore_unwrap"),
}
# Method tables: IOMobileFramebuffer, and AppleCLCD and AppleMobileCLCD (with their method 270, as a check), which get the
# base class's methods back wherever theirs touch the iPhone's hardware.
FB_METHODS = 0x80D43700
CLCD_METHODS = {0x80D6A2F0: 0x80D4BEB5, 0x80D6A9E4: 0x80D4D959}
CLCD_BASE = (43, 122, 139, 211, 221, *range(236, 312))
CLCD_OURS = {90: "display_start", 146: 0x80D37099, 262: 0x80D3CEB9, 263: 0x80D3CEB9, 270: "display_start_hardware",
             272: "display_swap_begin", 275: "display_verify_swap", 278: "display_init_surfaces", 312: "display_nothing"}

# For --gpu: Apple's PowerVR driver object and its user client. Slot: (original, new). Besides the methods that ours
# replaces, all that use fields only Apple's start fills get the base class's back. The comparison of both tables with
# their base classes is in docs/NOTES.md.
GPU_METHODS = {
    0x80E012B8: {  # SGXDriver543
        40: (0x80DF29AD, 0x8032DBA9),  # copyProperty
        43: (0x80DF2F99, 0x8032DAB5),  # setProperties
        90: (0x80DF1651, "gpu_driver_start"),
        91: (0x80DF26F5, 0x80332409),  # stop
        116: (0x80DF52D5, 0x80333951),  # getWorkLoop
        146: (0x80DF51B1, 0x803397C1),  # newUserClient
        192: (0x80DF37F1, 0x803455C1),  # setPowerState
    },
    0x80E01CC4: {  # IMGSGXSharedUserClient
        13: (0x80DE0AB5, 0x8036E0CD),  # free
        90: (0x80DE0A35, "gpu_client_start"),
        91: (0x80DE0B09, "gpu_client_stop"),
        208: (0x80DE128D, "gpu_client_method"),
        212: (0x80DE0BA1, "gpu_client_close"),
        218: (0x8036E199, "gpu_client_memory"),
    },
}

ENTRY_A9 = (0x800C7380, 0x800C73B8)  # ACTLR and c15 setup in the entry code

# AMFI's list of programs that count as Apple's own starts with this pointer. The kernel
# clears it at the start (the first address); each entry: next, 16 bytes of ID, count,
# hashes (read from the lookup at 0x8076598c).
TRUST_CACHE = (0x807650DA, 0x80780C08)

# Functions replaced as a whole (or tapped) by a jump into the shim.
HOOKS = {
    0x803891BC: ("b0b502af04464df2", "shim_putc"),
    0x800287BC: ("b0b502af4df69e65", "tap_conslog"),
    0x80020EC0: ("83b0f0b503af4df8", "tap_panic"),
    0x800CE390: ("b0b502af48f24e10", "cons_putc"),
    0x80366E40: ("b0b502af05460c46", "cpu_signal"),
    0x80364C94: ("80b56f4682b043f6", "get_gmt"),
    0x80364CC4: ("014643f61e30c0f2", "set_gmt"),
    0x80363C08: ("b0b502af0d460168", "get_utc"),
    0x80363C20: ("0268d2f888231047", "set_utc"),
    0x8055189C: ("f0b503af4df8048d", "get_utc"),
    0x80551938: ("b0b502af87b01748", "set_utc"),
    0x80364390: ("f0b503af2de9000d", "halt_restart"),
}
# The same for ARM code: cleaning, or cleaning and invalidating, the whole data cache.
ARM_HOOKS = {va: ("0000a0e3" + first, "flush_whole_cache") for va, first in {
    0x800BD12C: "5a0f07ee", 0x800BD154: "5a0f07ee", 0x800BD1D4: "5e0f07ee", 0x800BD1FC: "5e0f07ee"}.items()}
# Pointers in tables: (original, shim function).
POINTERS = {
    0x80F0C420: (0x80F0B5A9, "aic_read"),
    0x80F0C424: (0x80F0B5C1, "aic_write"),
    0x80404908: (0x800D4461, "md_strategy"),  # mdevbdevsw
    0x80410038: (0x800D4829, "md_read"),  # mdevcdevsw
    0x8041003C: (0x800D4829, "md_write"),
    0x80579038: (0x8054CB9D, "cpu_quiesce"),
    0x8057903C: (0x8054CBCD, "cpu_start"),
    0x803E6048: (0x800C6048, "undef_entry"),
    0x803E604C: (0x800C61C0, "swi_entry"),
    0x803E6050: (0x800C651C, "pabt_entry"),
    0x803E6054: (0x800C6690, "dabt_entry"),
    0x803E605C: (0x800C68E0, "irq_entry"),
    # tbd_ops; the first one is for the fast interrupt, which never comes.
    0x803F5794: (0x800C8BE0, "get_timebase"),
    0x803F5798: (0x800C8C0C, "get_decrementer"),
    0x803F579C: (0x800C8C20, "set_decrementer"),
}
TIMER_INIT = (0x80388958, "42f214016ff00042425042f210010122425042f21801002c4250")
USER_FAULT = (0x800CCBC2, 0x800792C5)  # bl vm_fault for user addresses
TICK = (0x800C6C08, 0x800CB74C)  # blx rtclock_intr in the decrementer handler

DT_SET = {
    ("cpu0", "timebase-frequency"): 6_750_000,
    ("cpu0", "fixed-frequency"): 6_750_000,
    ("cpu0", "clock-frequency"): 1_512_000_000,
    ("cpu0", "bus-frequency"): 400_000_000,
    ("cpu0", "memory-frequency"): 533_000_000,
    ("cpu0", "peripheral-frequency"): 100_000_000,
    ("arm-io", "ranges"): (0, DEFINES["FAKE_IO"], 0x10000000),
    ("pram", "reg"): (DEFINES["PRAM"], 0x10000),
    ("chosen", "display-scale"): 2,
    ("clcd", "dot-pitch"): 318,
    ("chosen", "board-id"): 8,
    ("chosen", "chip-id"): 0x8940,
    ("chosen", "unique-chip-id"): (0x4D414B4F, 0x34),
}
# Properties that make the kernel use hardware we don't have.
DT_HIDE = {("device-tree", "secure-root-prefix"), ("arm-io", "bus-timeout")} | {
    (f"cpu{n}", f"function-{f}") for n in range(2) for f in ("cpu_idle", "platform_cache", "enable_core")}
ARM_IO_KEEP = {"aic", "uart0"}
TOP_OFF = {"buttons", "dock", "charger", "baseband", "backlight", "sacm"}


def segments(m: bytes) -> list[tuple[int, int, int, int]]:
    """(virtual address, size, file offset, file size) of each loaded segment."""
    assert struct.unpack_from("<II", m) == (0xFEEDFACE, 12), "not a 32-bit ARM Mach-O"
    found, off = [], 28
    for _ in range(struct.unpack_from("<I", m, 16)[0]):
        cmd, size = struct.unpack_from("<II", m, off)
        if cmd == 1:
            va, vs, fo, fs = struct.unpack_from("<IIII", m, off + 24)
            if vs:
                found.append((va, vs, fo, min(fs, vs)))
        off += size
    return sorted(found)


class Image:
    """The kernel as it lies in memory."""

    def __init__(self, macho: bytes):
        segs = segments(macho)
        self.base = segs[0][0]
        self.data = bytearray(max(va + vs for va, vs, _, _ in segs) - self.base)
        for va, _, fo, fs in segs:
            self.put(va, macho[fo:fo + fs])

    @property
    def end(self) -> int:
        return self.base + len(self.data)

    def put(self, va: int, data: bytes) -> None:
        at = va - self.base
        assert at >= 0
        self.data += bytes(max(0, at + len(data) - len(self.data)))
        self.data[at:at + len(data)] = data

    def patch(self, va: int, old: bytes | str, new: bytes | str) -> None:
        old, new = (bytes.fromhex(x) if isinstance(x, str) else x for x in (old, new))
        at = va - self.base
        found = bytes(self.data[at:at + len(old)])
        assert found == old, f"{va:#x}: expected {old.hex()}, found {found.hex()}"
        assert len(new) <= len(old), f"{va:#x}: patch too long"
        self.data[at:at + len(new)] = new


def fnv(data: bytes) -> int:
    h = 0x811C9DC5
    for word in memoryview(data).cast("I"):
        h = (h ^ word) * 0x01000193 & 0xFFFFFFFF
    return h


def align(x: int, a: int) -> int:
    return (x + a - 1) & -a


def thumb_bl(site: int, target: int) -> bytes:
    off = (target & ~1) - (site + 4)
    assert target & 1 and -(1 << 24) <= off < (1 << 24)
    s, i1, i2 = off >> 24 & 1, off >> 23 & 1, off >> 22 & 1
    return struct.pack("<HH", 0xF000 | s << 10 | off >> 12 & 0x3FF,
                       0xD000 | (i1 ^ s ^ 1) << 13 | (i2 ^ s ^ 1) << 11 | off >> 1 & 0x7FF)


def arm_blx(site: int, target: int) -> bytes:
    """ARM code calling Thumb code. Bit 24 is the halfword part of the offset."""
    off = (target & ~1) - (site + 8)
    assert -(1 << 25) <= off < (1 << 25)
    return struct.pack("<I", 0xFA000000 | (off >> 1 & 1) << 24 | off >> 2 & 0xFFFFFF)


# From linux-firmware, commit 6569e83c.
MICROCODE = {"a300_pm4.fw": "f78c57e879e96a2c0ceeea31dbd30f7f1d4526f9c876e80481c654f08daaecd3",
             "a300_pfp.fw": "b6e66400d46d52dc343d370b94362d564a765994bda47dc026961dd47a9ca7a9"}


def microcode() -> str:
    """The flag that lets gpu_run.c find it, after checking it."""
    for name, digest in MICROCODE.items():
        assert hashlib.sha256((PROJECT / "firmware/adreno" / name).read_bytes()).hexdigest() == digest, name
    return f"-Wa,-I,{PROJECT / 'firmware/adreno'}"


def run(*command: object) -> str:
    return subprocess.run([str(c) for c in command], check=True, stdout=subprocess.PIPE, text=True).stdout


CFLAGS = ["-Os", "-march=armv7-a", "-mfloat-abi=soft", "-mno-unaligned-access", "-ffreestanding", "-nostdlib",
          "-fno-pic", "-fno-stack-protector", "-fno-tree-loop-distribute-patterns", "-Wall", "-Wextra", "-Werror",
          "-Wl,--build-id=none", "-Wl,--no-warn-rwx-segments", f"-I{PROBE}", f"-I{HERE}"]


def bare_program(work: Path, name: str, sources: list[str], *flags: str) -> bytes:
    """A program that starts right from the bootloader, on top of the probe's code."""
    elf, raw = work / f"{name}.elf", work / f"{name}.bin"
    run("arm-none-eabi-gcc", *CFLAGS, *flags, "-marm", f"-Wl,-T,{HERE / 'loader.ld'}", PROBE / "start.S", *(HERE / s for s in sources),
        HERE / "flush.S", PROBE / "board.c", PROBE / "ramlog.c", "-lgcc", "-o", elf)
    run("arm-none-eabi-objcopy", "-O", "binary", elf, raw)
    return raw.read_bytes()


def shim(work: Path, gpu: bool) -> tuple[bytes, bytes, bytes, dict[str, int]]:
    elf = work / "shim.elf"
    flags = [*CFLAGS, "-mthumb", "-fcall-used-r9", "-fno-builtin"]
    driver = []
    for name in ("storage", "emmc", "display", "screen_table", "keystore", "caches", "processes", "speed", "touch", "buttons", "i2c", "light", "battery"):
        driver.append(work / f"{name}.o")
        run("arm-none-eabi-gcc", *flags, "-c", HERE / f"{name}.c", "-o", driver[-1])
    for name in ("gpu", "gpu_run", "gpu_queue", "gpu_client") if gpu else ():
        driver.append(work / f"{name}.o")
        run("arm-none-eabi-gcc", *flags, "-DGPU_CLIENT", "-DGPU_IN_KERNEL", microcode(), "-c", HERE / f"{name}.c", "-o", driver[-1])
    run("arm-none-eabi-gcc", *flags, f"-Wl,-T,{HERE / 'shim.ld'}", f"-Wl,--defsym=DRIVER_BASE={DRIVER_AREA[0]:#x}",
        "-Wl,--orphan-handling=error", f"-Wl,--defsym=TEXT_BASE={SHIM_TEXT[0]:#x}", f"-Wl,--defsym=DATA_BASE={SHIM_DATA:#x}",
        "-Wl,-e,0", HERE / "vectors.S", HERE / "shim.c", *driver, "-lgcc", "-o", elf)
    parts = []
    for section in ("text", "driver", "data"):
        raw = work / f"shim.{section}"
        run("arm-none-eabi-objcopy", "-O", "binary", "-j", f".{section}", elf, raw)
        parts.append(raw.read_bytes())
    symbols = {f[7]: int(f[1], 16) for line in run("arm-none-eabi-readelf", "-sW", elf).splitlines()
               if len(f := line.split()) == 8 and f[0][:-1].isdigit() and f[6] != "UND"}
    return parts[0], parts[1], parts[2], symbols


def differences(old: Path, new: Path) -> dict[int, bytes]:
    """The 4096 byte blocks of `new` that differ from `old`, by number."""
    changed = {}
    with old.open("rb") as f, new.open("rb") as g:
        assert old.stat().st_size == new.stat().st_size
        for start in range(0, old.stat().st_size, 1 << 20):
            a, b = f.read(1 << 20), g.read(1 << 20)
            if a != b:
                changed |= {(start + i) // 4096: b[i:i + 4096] for i in range(0, len(b), 4096) if a[i:i + 4096] != b[i:i + 4096]}
    assert 0 < len(changed) <= OVERLAY_MOST, f"{len(changed)} blocks differ"
    return changed


def partition(name: str) -> tuple[int, int]:
    """First block and number of blocks, from the backed up partition table."""
    with (PROJECT / "backup/mmcblk0-first-152MiB.img").open("rb") as f:
        data = f.read(34 * 512)
    table, entries, size = struct.unpack_from("<QII", data, 512 + 72)
    for i in range(entries):
        entry = data[table * 512 + i * size:][:size]
        if entry[56:128].decode("utf-16le").rstrip("\0") == name:
            first, last = struct.unpack_from("<QQ", entry, 32)
            return first, last - first + 1
    raise ValueError(f"no partition {name}")


def check_writable(userdata: tuple[int, int]) -> None:
    """The driver may only write inside userdata, behind the root file system (at most 2 GiB)."""
    first, blocks = DEFINES["VAR_FIRST"], DEFINES["VAR_BLOCKS"]
    assert userdata[0] + (2 << 30) // 512 <= first and first + blocks <= sum(userdata), "the driver could write outside userdata"


def backup_regions() -> list[tuple[str, int, int, int]]:
    """(name, first block, blocks, checksum) of everything in the backup, by its partition table."""
    data = memoryview((PROJECT / "backup/mmcblk0-first-152MiB.img").read_bytes())
    assert bytes(data[512:520]) == b"EFI PART"
    table, entries, size = struct.unpack_from("<QII", data, 512 + 72)
    parts = []
    for i in range(entries):
        entry = data[table * 512 + i * size:][:size]
        first, last = struct.unpack_from("<QQ", entry, 32)
        if last and last * 512 < len(data):
            parts.append((bytes(entry[56:128]).decode("utf-16le").rstrip("\0"), first, last + 1))
    regions, at = [], 0
    for name, first, end in [*sorted(parts, key=lambda p: p[1]), ("", len(data) // 512, 0)]:
        if first > at:
            regions.append(("partition table" if not at else "unused", at, first))
        if name:
            regions.append((name, first, end))
        at = end
    return [(name, a, b - a, fnv(data[a * 512:b * 512])) for name, a, b in regions]


def test_blocks(count: int) -> tuple[int, bytes]:
    """Where to read in --storage-test, and a checksum for each block: the part of the modem's
    firmware with the fewest equal blocks, so that a read from a wrong place shows."""
    _, first, blocks, _ = next(r for r in backup_regions() if r[0] == "modem")
    with (PROJECT / "backup/mmcblk0-first-152MiB.img").open("rb") as f:
        f.seek(first * 512)
        data = memoryview(f.read(blocks * 512))
    pieces = [bytes(data[i:i + 512]) for i in range(0, len(data), 512)]
    best = max(range(0, blocks - count + 1, 1024), key=lambda at: len(set(pieces[at:at + count])))
    different = len(set(pieces[best:best + count]))
    print(f"storage test: {count} blocks from {first + best}, {different} of them different")
    assert different > count * 0.9
    return first + best, struct.pack(f"<{count}I", *(fnv(p) for p in pieces[best:best + count]))


def entry_code(work: Path) -> bytes:
    """In place of the A9 setup: leave a mark in RAM. The MMU is still off; r5 and r11 are free."""
    mark = SHIM_DATA - VIRT + PHYS + DEFINES["LOG_STAGE"]
    source, obj, raw = work / "entry.S", work / "entry.o", work / "entry.bin"
    source.write_text(f"""
        .arch armv7-a
        movw r5, #{mark & 0xFFFF:#x}
        movt r5, #{mark >> 16:#x}
        mov r11, #{DEFINES["STAGE_ENTRY"]:#x}
        str r11, [r5]
        dsb
    """)
    run("arm-none-eabi-as", source, "-o", obj)
    run("arm-none-eabi-objcopy", "-O", "binary", obj, raw)
    room = ENTRY_A9[1] - ENTRY_A9[0]
    code = raw.read_bytes()
    assert len(code) <= room
    return code + NOP * ((room - len(code)) // 4)


def nvram(n: int) -> bytes:
    """An empty NVRAM with the one variable the kernel wants."""
    def part(signature: int, size: int, name: bytes, body: bytes = b"") -> bytes:
        h = bytearray(struct.pack("<BBH12s", signature, 0, size // 16, name))
        c = h[0]
        for b in h[2:]:
            c += b
            c = (c & 0xFF) + (c >> 8)
        h[1] = c
        return bytes(h) + body + bytes(size - 16 - len(body))
    half = n // 2 & ~15
    return part(0x70, half, b"common", b"platform-uuid=NEXUS4IOS935MAKO\0") + part(0x7F, n - half, b"wwwwwwwwwwww")


def device_tree(source: bytes, disk: tuple[int, int] | None, keep: set[str]) -> bytes:
    dt = bytearray(source)
    done = set()

    def node(off: int, parent: str) -> int:
        count, children = struct.unpack_from("<II", dt, off)
        off += 8
        props = {}
        for _ in range(count):
            key = dt[off:off + 32].split(b"\0")[0].decode()
            size = struct.unpack_from("<I", dt, off + 32)[0] & 0x7FFFFFFF  # the top bit marks a placeholder
            struct.pack_into("<I", dt, off + 32, size)
            props[key] = (off + 36, size)
            off += 36 + align(size, 4)
        at, size = props["name"]
        name = dt[at:at + size].split(b"\0")[0].decode()

        def fill(key: str, value: bytes) -> None:
            at, size = props[key]
            assert len(value) == size, f"{name}.{key}: {size} bytes, not {len(value)}"
            dt[at:at + size] = value

        for (where, key), value in DT_SET.items():
            if where == name:
                fill(key, struct.pack(f"<{len(value)}I", *value) if isinstance(value, tuple) else struct.pack("<I", value))
                done.add((where, key))
        if name == "chosen":
            fill("random-seed", os.urandom(props["random-seed"][1]))
            fill("nvram-proxy-data", nvram(props["nvram-proxy-data"][1]))
        if name == "memory-map" and disk:
            fill("MemoryMapReserved-0", struct.pack("<II", *disk))
            at = props["MemoryMapReserved-0"][0] - 36
            dt[at:at + 32] = b"RAMDisk".ljust(32, b"\0")
            done.add("RAMDisk")
        for where, key in DT_HIDE:
            if where == name and key in props:
                at = props[key][0] - 36
                dt[at:at + 32] = f"x-{key}".encode().ljust(32, b"\0")
                done.add((where, key))
        if (parent == "arm-io" and name not in keep) or (parent == "device-tree" and name in TOP_OFF):
            for key in ["compatible"] if "compatible" in props else ["device_type", "name"]:
                if key in props:
                    size = props[key][1]
                    fill(key, b"disabled"[:max(0, size - 1)].ljust(size, b"\0"))
        for _ in range(children):
            off = node(off, name)
        return off

    assert node(0, "") <= len(dt)
    assert b"vxe," not in dt, "the driver whose code we replace could start"
    missing = (set(DT_SET) | DT_HIDE | ({"RAMDisk"} if disk else set())) - done
    assert not missing, f"not in the device tree: {sorted(missing)}"
    return bytes(dt)


def boot_args(top: int, dt_va: int, dt_size: int, line: str) -> bytes:
    assert len(line) < 256
    # No video: the shim has its own log, and the kernel can't draw 24-bit pixels.
    return struct.pack("<HHIIII6IIII256sII", 1, 2, VIRT, PHYS, MEMSIZE, top, *[0] * 6, 0, dt_va, dt_size, line.encode(), 0, MEMSIZE)


def kernel(work: Path, line: str, settings: dict[str, int], disk_size: int, storage_test: bool, root_size: int, trusted: list[bytes], overlay: dict[int, bytes], display: bool, uncached: bool, speed_test: bool, gpu: bool) -> tuple[Image, int, int]:
    """The kernel, and where its boot arguments and the RAM disk go."""
    image = Image((FIRMWARE / "kernelcache.n94.macho").read_bytes())
    text, driver, data, symbols = shim(work, gpu)
    if storage_test:
        data += bytes(-len(data) % 4)
        count = disk_size // 512
        first, hashes = test_blocks(count)
        settings = settings | {"test_first": first, "test_blocks": count, "test_hashes": SHIM_DATA + len(data)}
        data += hashes
    if overlay:
        data += bytes(-len(data) % 4)
        settings = settings | {"overlay_count": len(overlay), "overlay_list": SHIM_DATA + len(data)}
        data += struct.pack(f"<{len(overlay)}I", *overlay)
    if trusted:
        data += bytes(-len(data) % 4)
        image.patch(TRUST_CACHE[0], "c0f80080", "aff30080")  # str.w r8, [r0]
        image.patch(TRUST_CACHE[1], bytes(4), struct.pack("<I", SHIM_DATA + len(data)))
        data += struct.pack("<I16sI", 0, b"nexus-4-ios", len(trusted)) + b"".join(sorted(trusted))
    room = SHIM_TEXT[1] - SHIM_TEXT[0]
    assert len(text) <= room, f"shim code: {len(text)} bytes, room for {room}"
    image.patch(SHIM_TEXT[0], bytes(room), text)
    area = bytes(image.data[DRIVER_AREA[0] - image.base:DRIVER_AREA[1] - image.base])
    assert fnv(area) == DRIVER_AREA_HASH, f"{fnv(area):#x}"
    image.patch(DRIVER_AREA[0], area, driver)
    for va, (old, new) in (PATCHES | KRAIT | (DISPLAY if display else {}) | (CACHED if display and not uncached else {}) | (GL if "gpu_for_ios" in settings else {})).items():
        image.patch(va, old, new)
    a9 = bytes(image.data[ENTRY_A9[0] - image.base:ENTRY_A9[1] - image.base])
    assert a9[:4].hex() == "30bf11ee" and a9[-4:].hex() == "30bf0fee"
    image.patch(ENTRY_A9[0], a9, entry_code(work))
    for va, (old, name) in (HOOKS | (DISPLAY_HOOKS if display else {})).items():
        assert va % 4 == 0
        image.patch(va, old, bytes.fromhex("dff800f0") + struct.pack("<I", symbols[name]))  # ldr.w pc, [pc]
    for va, (old, name) in ARM_HOOKS.items():
        image.patch(va, old, bytes.fromhex("04f01fe5") + struct.pack("<I", symbols[name]))  # ldr pc, [pc, #-4]
    for va, (old, name) in POINTERS.items():
        image.patch(va, struct.pack("<I", old), struct.pack("<I", symbols[name]))
    if display:
        def method(table: int, n: int) -> int:
            return struct.unpack_from("<I", image.data, table + 4 * n - image.base)[0]
        for table, check in CLCD_METHODS.items():
            assert method(table, 270) == check
            for n in CLCD_BASE:
                image.put(table + 4 * n, struct.pack("<I", method(FB_METHODS, n)))
            for n, target in CLCD_OURS.items():
                image.put(table + 4 * n, struct.pack("<I", symbols[target] if isinstance(target, str) else target))
    for table, slots in GPU_METHODS.items() if gpu else ():
        for n, (old, target) in slots.items():
            image.patch(table + 4 * n, struct.pack("<I", old), struct.pack("<I", symbols[target] if isinstance(target, str) else target))
    va, old = TIMER_INIT
    image.patch(va, old, thumb_bl(va, symbols["timer_init"]) + THUMB_NOP * 9 + bytes.fromhex("002c") + THUMB_NOP)
    image.patch(TICK[0], arm_blx(*TICK), arm_blx(TICK[0], symbols["tick"]))
    image.patch(USER_FAULT[0], thumb_bl(*USER_FAULT), thumb_bl(USER_FAULT[0], symbols["user_fault"]))

    dt_va = align(image.end, 0x1000)
    disk_va = align(SHIM_DATA + len(data), 0x1000)
    if overlay:  # the loader puts the blocks there, in place of a RAM disk
        settings = settings | {"overlay_data": disk_va}
    # For a root on the eMMC the address means nothing: md_strategy never looks there.
    disk = (disk_va - VIRT + PHYS, root_size or disk_size) if root_size or disk_size else None
    dt = device_tree((FIRMWARE / "DeviceTree.n94ap.bin").read_bytes(), disk, ARM_IO_KEEP | ({"clcd"} if display else set()) | ({"sgx"} if gpu else set()))
    args_va = align(dt_va + len(dt), 0x1000)
    assert args_va + 0x1000 <= SHIM_DATA
    image.put(dt_va, dt)
    image.put(SHIM_DATA, data)
    for name, value in settings.items():
        image.put(symbols[name], struct.pack("<I", value))
    top = align(disk_va + disk_size, 0x4000)
    if speed_test:
        image.put(symbols["speed_test_area"], struct.pack("<I", top))
        top += 4 << 20
    assert top <= VIRT + MEMSIZE
    image.put(args_va, boot_args(top - VIRT + PHYS, dt_va, len(dt), line))
    image.data += bytes(disk_va - image.end)
    print(f"shim code {len(text)} of {room} bytes, driver {len(driver)} of {len(area)}, data {len(data)}; device tree {dt_va:#x}, boot arguments {args_va:#x}, RAM disk {disk_va:#x}, end {top:#x}")
    return image, args_va, disk_va


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("output", type=Path)
    ap.add_argument("--checks", action="store_true")
    ap.add_argument("--collect", action="store_true")
    ap.add_argument("--emmc-test", action="store_true")
    ap.add_argument("--emmc-write-test", action="store_true")
    ap.add_argument("--gpu-test", action="store_true")
    ap.add_argument("--gpu-memory-test", action="store_true")
    ap.add_argument("--gpu-table-test", action="store_true")
    ap.add_argument("--gpu-queue-test", action="store_true")
    ap.add_argument("--gpu-client-test", action="store_true")
    ap.add_argument("--gpu-draw-test", action="store_true")
    ap.add_argument("--mdp-table-test", action="store_true")
    ap.add_argument("--seconds", type=int, default=30)
    ap.add_argument("--panic", action="store_true")
    ap.add_argument("--ramdisk", type=Path)
    ap.add_argument("--storage-test", action="store_true")
    ap.add_argument("--speed-test", action="store_true")
    ap.add_argument("--emmc-root", type=Path)
    ap.add_argument("--overlay", type=Path)
    ap.add_argument("--normal-boot", action="store_true")
    ap.add_argument("--display", action="store_true")
    ap.add_argument("--fast", action="store_true")
    ap.add_argument("--uncached", action="store_true")
    turns = ap.add_mutually_exclusive_group()
    turns.add_argument("--compare-vsync", action="store_true")
    turns.add_argument("--direct", action="store_true")
    turns.add_argument("--compare-direct", action="store_true")
    ap.add_argument("--gpu", action="store_true")
    ap.add_argument("--gl", action="store_true")
    ap.add_argument("--args", default="-v cpus=1 debug=0x8 serial=3 jtag=1 pld=0")
    a = ap.parse_args()
    output = a.output.resolve()
    work = output.with_suffix("")
    work.mkdir(parents=True, exist_ok=True)
    disk = a.ramdisk.read_bytes() if a.ramdisk else b""
    assert disk or not a.storage_test, "--storage-test needs --ramdisk"
    assert not (disk and a.emmc_root), "one root file system only"
    assert not a.speed_test or disk and not a.storage_test, "--speed-test needs --ramdisk, without the phone's storage"
    root_size = a.emmc_root.stat().st_size if a.emmc_root else 0
    userdata = partition("userdata")
    check_writable(userdata)
    assert len(disk) % 4096 == 0, "the RAM disk isn't a whole number of pages"
    assert not a.fast or a.display and not a.speed_test, "--fast needs --display"
    assert not a.uncached or a.display, "--uncached needs --display"
    assert not a.gpu or a.display, "--gpu needs --display"
    assert not a.compare_vsync or a.display, "--compare-vsync needs --display"
    assert not (a.direct or a.compare_direct) or a.display, "--direct and --compare-direct need --display"
    assert not a.gl or a.gpu and a.overlay, "--gl needs --gpu, and the bundle in the overlay"
    if a.collect:
        program = bare_program(work, "collect", ["collect.c"])
    elif a.emmc_test:
        regions = backup_regions()
        (work / "regions.h").write_text("".join(f'{{"{n}", {first}, {blocks}, {h:#x}}},\n' for n, first, blocks, h in regions))
        program = bare_program(work, "emmc", ["emmc_test.c", "emmc.c"], f"-I{work}")
    elif a.emmc_write_test:
        program = bare_program(work, "emmcw", ["emmc_write_test.c", "emmc.c"])
    elif a.gpu_test:
        program = bare_program(work, "gpu", ["gpu_test.c", "gpu.c"])
    elif a.mdp_table_test:  # named as the GPU's, for probe/emulate_all.sh
        program = bare_program(work, "gpurun", ["mdp_table_test.c", "screen_table.c", "gpu.c"])
    elif a.gpu_memory_test or a.gpu_table_test or a.gpu_queue_test or a.gpu_client_test or a.gpu_draw_test:
        sources, flags = ["gpu_memory_test.c"], [microcode()]
        if a.gpu_table_test:
            sources = ["gpu_table_test.c"]
        elif a.gpu_queue_test:
            sources = ["gpu_queue_test.c", "gpu_queue.c"]
        elif a.gpu_draw_test:
            sources = ["gpu_draw_test.c", "gpu_queue.c"]
        elif a.gpu_client_test:
            sources = ["gpu_client_test.c", "gpu_client.c", "gpu_queue.c"]
            flags += ["-DGPU_CLIENT", "-DJOB_LIMIT_MS=100"]
        program = bare_program(work, "gpurun", [*sources, "gpu.c", "gpu_run.c"], *flags)
    else:
        assert a.emmc_root or not a.normal_boot, "--normal-boot needs --emmc-root"
        assert a.emmc_root or not a.overlay, "--overlay needs --emmc-root"
        source = a.overlay or a.emmc_root
        trusted = [bytes.fromhex(h) for h in source.with_suffix(".cdhash").read_text().split()] if a.normal_boot else []
        assert all(len(h) == 20 for h in trusted)
        overlay = differences(a.emmc_root, a.overlay) if a.overlay else {}
        disk = disk or b"".join(overlay.values())
        # launchd takes rd=md0 for the restore environment; both options name the root.
        line = a.args + f" {'rootdev' if a.normal_boot else 'rd'}=md0 cs_enforcement_disable=1 amfi_get_out_of_my_way=1" * bool(disk or root_size)
        settings = {"build_time": int(time.time()), "run_seconds": a.seconds, "end_in_panic": a.panic, "speed_fast": a.fast, "display_compare": a.compare_vsync, "display_direct": 2 if a.compare_direct else int(a.direct)} | ({"gpu_for_ios": 1} if a.gl else {})
        if root_size:
            first, blocks = userdata
            assert root_size % 4096 == 0 and root_size <= min(blocks * 512, 0xFFFFF000)
            settings |= {"root_first": first, "root_blocks": root_size // 512, "var_on": a.normal_boot}
        image, args_va, disk_va = kernel(
            work, line, settings, len(disk), a.storage_test, root_size, trusted, overlay, a.display, a.uncached, a.speed_test, a.gpu)
        image.data += bytes(-len(image.data) % 32)
        code = bare_program(work, "loader", ["loader.c"], *["-DCHECKS"] * a.checks)
        header = struct.pack("<4s8I28x", b"XNU5", len(image.data), image.base - VIRT + PHYS, fnv(image.data),
                             ENTRY - VIRT + PHYS, args_va - VIRT + PHYS, len(disk), disk_va - VIRT + PHYS, fnv(disk))
        assert len(code) <= PAYLOAD_VA - LOADER_VA
        program = code.ljust(PAYLOAD_VA - LOADER_VA, b"\0") + header + image.data
        assert LOADER_VA + len(program) <= RAMDISK_VA, "runs into the ramdisk"
    raw = work / "image.bin"
    raw.write_bytes(program)
    (work / "disk.bin").write_bytes(disk)
    run(sys.executable, "-I", PROJECT / "tools/mkboot.py", raw, output, *[work / "disk.bin"] * bool(disk))
    print(f"{output}: {output.stat().st_size} bytes")


if __name__ == "__main__":
    main()
