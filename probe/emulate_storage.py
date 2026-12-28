"""Start a finished boot image in the emulator, and read its root file system through the driver in it.

    uv run --with unicorn probe/emulate_storage.py IMAGE.img ON_THE_PHONE.hfsx WANTED.hfsx [--fault=NAME]

Puts the two parts of the image where the bootloader puts them (tools/mkboot.py) and runs our loader until it jumps to the
kernel. Then requests go to md_strategy (xnu/storage.c), as the kernel sends them for md0. The phone's storage is ON_THE_PHONE.hfsx,
what was written there; what comes back has to be WANTED.hfsx, from tools/patch_rootfs.py. The kernel's own functions are stand-ins.
Faults: shift (the blocks lie one further), last (the last one isn't known), first (the first one is said to lie elsewhere),
damaged (a bit of what the image brings along is wrong).
"""
import mmap
import random
import struct
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import emulate as hw
from emulate import set_word, uc, word
from unicorn import UC_HOOK_CODE, UcError
from unicorn import arm_const as arm

PAYLOAD, LOADER, ENTRY = 0x80240000, 0x80208000, 0xB00C70C8
VIRT, PHYS, STACK, OBJECT, DATA, RETURN = 0x80000000, 0xB0000000, 0x87000000, 0x87100000, 0x87200000, 0x87300000
BLOCK, READ, EROFS = 4096, 1, 30
ALL = [getattr(arm, f"UC_ARM_REG_R{i}") for i in range(4)]
request, stopped = {}, {}


def check(good, what):
    if not good:
        sys.exit(f"RESULT: FAILED: {what}")


def load(image):
    """As the bootloader, with the addresses from the image's own header."""
    raw = image.read_bytes()
    magic, kernel, kernel_at, disk, disk_at, _, _, _, page = struct.unpack_from("<8s8I", raw)
    check(magic == b"ANDROID!" and kernel_at == LOADER, "not one of our boot images")
    uc.mem_write(kernel_at, raw[page:page + kernel])
    start = page + (kernel + page - 1) // page * page
    uc.mem_write(disk_at, raw[start:start + disk])
    check(kernel_at + kernel <= disk_at, "the two parts of the image overlap")
    if hw.FAULT == "damaged":
        uc.mem_write(disk_at + disk // 2, bytes([raw[start + disk // 2] ^ 1]))
    line = b"androidboot.baseband=mdm\0\0\0\0"
    uc.mem_write(hw.TAGS, hw.tag(0x54410001, bytes(12)) + hw.tag(0x54410002, struct.pack("<II", 134 << 20, 0x80200000)) + hw.tag(0x54410009, line) + bytes(8))
    return disk


def on_stop(uc, address, size, data):
    stopped["at"] = address
    uc.emu_stop()


def run_loader():
    for at, size in ((0xA0000000, 0x800000), (0xD2500000, 0x1000), (0xDF200000, 0x10000), (0xE0000000, 0x10000)):
        uc.mem_map(at, size)
    uc.hook_add(UC_HOOK_CODE, on_stop, begin=ENTRY, end=ENTRY)
    uc.reg_write(ALL[2], hw.TAGS)
    uc.emu_start(LOADER, 0, timeout=60_000_000)
    check(stopped.get("at") == ENTRY, f"the loader doesn't jump to the kernel, {'reset' if hw.state['reset'] else hex(uc.reg_read(arm.UC_ARM_REG_PC))}")
    uc.mem_write(VIRT, bytes(uc.mem_read(PHYS, 0x4000000)))  # the kernel maps it there


def main():
    image, phone, wanted = (Path(a) for a in sys.argv[1:4])
    volumes = []
    for path in (phone, wanted):
        with path.open("rb") as f:
            volumes.append(mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ))
    phone, wanted = volumes
    carried, began = load(image), time.monotonic()
    run_loader()
    loaded = time.monotonic() - began
    symbols = {f[7]: int(f[1], 16) for line in subprocess.run(["arm-none-eabi-readelf", "-sW", image.with_suffix("") / "shim.elf"],
               capture_output=True, text=True, check=True).stdout.splitlines() if len(f := line.split()) == 8 and f[0][:-1].isdigit() and f[6] != "UND"}
    get = {n: word(symbols[n]) for n in ("root_first", "root_blocks", "overlay_count", "overlay_list", "overlay_data")}
    check(get["root_blocks"] * 512 == len(phone) and get["overlay_count"] * BLOCK == carried, "the driver's settings")
    changed = list(struct.unpack(f"<{get['overlay_count']}I", uc.mem_read(get["overlay_list"], 4 * get["overlay_count"])))
    if hw.FAULT == "shift":
        set_word(symbols["overlay_data"], get["overlay_data"] + BLOCK)
    if hw.FAULT == "last":
        set_word(symbols["overlay_count"], get["overlay_count"] - 1)
    if hw.FAULT == "first":
        set_word(get["overlay_list"], changed[0] - 1)
    set_word(symbols["tmr"], 0x0208A000)

    def emmc_read(a):
        check(get["root_first"] <= a[0] and a[0] + a[1] <= get["root_first"] + get["root_blocks"], "a read outside the root file system")
        at = (a[0] - get["root_first"]) * 512
        uc.mem_write(a[2], phone[at:at + a[1] * 512])
        return 0

    def emmc_write(a):
        check(False, "it writes")

    def buf_map(a):
        set_word(a[1], DATA)
        return 0

    stand_ins = {
        0x800DA9CC: lambda a: request["flags"], 0x800DA990: lambda a: request.update(error=a[1]), 0x800DA9F8: lambda a: request["bytes"],
        0x800DAA0C: lambda a: request.update(left=a[1]), 0x800DAC90: lambda a: request["block"], 0x800DACB8: lambda a: 1 << 24, 0x800DAD00: buf_map,
        0x800DAD54: lambda a: 0, 0x800DB15C: lambda a: request.update(done=request["done"] + 1), 0x800C0BF4: lambda a: a[0], 0x8032969C: lambda a: 0x10C,
        0x800C2AE8: lambda a: 0, 0x800C2B78: lambda a: 0, 0x80111C34: lambda a: 1, 0x800D4460: lambda a: check(False, "left to the kernel's own memory disk"),
        symbols["emmc_read"] & ~1: emmc_read, symbols["emmc_write"] & ~1: emmc_write, symbols["drivers_run"] & ~1: lambda a: 0,
        symbols["speed_test_start"] & ~1: lambda a: 0, symbols["shim_putc"] & ~1: lambda a: 0,
    }
    for address in [*stand_ins, RETURN]:
        uc.mem_write(address, b"\xfe\xe7")  # b . : the emulator may run on for a little before it stops
        uc.hook_add(UC_HOOK_CODE, on_stop, begin=address, end=address)
    set_word(0x8043D2BC + 16, 512)  # the kernel's table of memory disks: blocks of 512 bytes

    def ask(at, size, flags=READ):
        """A request for md0; both in blocks of 512 bytes."""
        request.update(flags=flags, block=at, bytes=size * 512, error=0, left=None, done=0)
        uc.mem_write(DATA - 4096, b"\xee" * (size * 512 + 8192))
        uc.reg_write(arm.UC_ARM_REG_CPSR, 0xD3)
        uc.reg_write(arm.UC_ARM_REG_SP, STACK)
        uc.reg_write(ALL[0], OBJECT)
        uc.reg_write(arm.UC_ARM_REG_LR, RETURN | 1)
        pc = symbols["md_strategy"]
        while True:
            stopped["at"] = None
            uc.emu_start(pc, 0, timeout=20_000_000)
            check(stopped["at"] is not None, f"no end, at {uc.reg_read(arm.UC_ARM_REG_PC):#x}")
            if stopped["at"] == RETURN:
                break
            result = stand_ins[stopped["at"]]([uc.reg_read(r) for r in ALL])
            uc.reg_write(ALL[0], (result or 0) & 0xFFFFFFFF)
            uc.reg_write(ALL[1], 0)  # the upper half of a 64-bit block number
            pc = uc.reg_read(arm.UC_ARM_REG_LR)
        check(request["done"] == 1, "a request that isn't finished once")
        check(bytes(uc.mem_read(DATA - 4096, 4096)) == bytes(uc.mem_read(DATA + size * 512, 4096)) == b"\xee" * 4096, "memory around the request has changed")
        return request["error"], bytes(uc.mem_read(DATA, size * 512))

    def compare(at, size):
        error, data = ask(at, size)
        check(not error and request["left"] == 0, f"error {error} at block {at}")
        check(data == wanted[at * 512:at * 512 + size * 512], f"wrong contents: {size} blocks of 512 bytes from {at}")

    # every block that the image brings along, in runs as iOS reads files; then edges of them, and all over the volume
    count, i = 0, 0
    while i < len(changed):
        n = 1
        while i + n < len(changed) and changed[i + n] == changed[i] + n and n < 32:
            n += 1
        compare(changed[i] * 8, n * 8)
        count, i = count + 1, i + n
    chance = random.Random(1)
    for _ in range(600):
        near = chance.choice(changed) * 8 + chance.randrange(-40, 40) if chance.random() < 0.7 else chance.randrange(get["root_blocks"])
        size = chance.choice((1, 2, 7, 8, 9, 64, 255, 256))
        at = min(max(near, 0), get["root_blocks"] - size)
        compare(at, size)
        count += 1
    compare(0, 8)
    compare(get["root_blocks"] - 8, 8)
    check(ask(changed[0] * 8, 8, 0)[0] == EROFS, "a write to the root isn't refused")
    differing = [n for n in range(len(wanted) // BLOCK) if phone[n * BLOCK:n * BLOCK + BLOCK] != wanted[n * BLOCK:n * BLOCK + BLOCK]]
    check(differing == changed, "the list isn't what differs")
    print(f"RESULT: PASSED (loader {loaded:.1f} s, {len(changed)} blocks brought along, {carried} bytes, {count + 2} requests)")


try:
    main()
except UcError as error:
    sys.exit(f"RESULT: FAILED: {error} at {uc.reg_read(arm.UC_ARM_REG_PC):#x}, called from {uc.reg_read(arm.UC_ARM_REG_LR):#x}")
