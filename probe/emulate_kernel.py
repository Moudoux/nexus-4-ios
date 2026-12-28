"""Run the GPU's kernel part as it is in the finished image, on emulate.py's model of the hardware.

    uv run --with unicorn probe/emulate_kernel.py FOLDER [--fault=NAME]

emulate_program.py runs user/gputest.c on top of this. FOLDER is the one xnu/build.py --gpu makes next to the image. The patched kernel lies at its real addresses, and everything
starts at the methods in Apple's tables, as IOKit would call them. The kernel's own functions don't run: each has a
stand-in here, at its address. So this finds a wrong table, a wrong address of ours, wrongly passed arguments and mistakes
of the Thumb code, but not whether a kernel function really does what its stand-in does.

The processor's cache, page by page: `dirty` has the pages a program wrote since they were flushed, `changed` those the GPU wrote. The GPU
may not touch a dirty page, a program may not read a changed one, and iOS gets back neither. Nothing may be flushed, waited for or
asked of iOS with the driver's lock. Faults: --fault=nobefore (no flush before a job), unflushed (none after it), early (none before pages go back
to iOS), onepage (one page in 64 is left out), firstmap (only a program's first memory is flushed).
"""
import struct
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
FOLDER = Path(sys.argv[1])
import emulate as hw
from emulate import set_word, uc, word
from unicorn import UC_HOOK_CODE, UcError
from unicorn import arm_const as arm

VIRT, PHYS, TMR, GICD, GICC = 0x80000000, 0xB0000000, 0x0208A000, 0x02000000, 0x02002000
SLICES, SLICE, WINDOW = 0xE2000000, 0x3800000, 0x91000000
INFO, SUBMIT, WAIT, MAP, UNMAP, SUBMIT_LISTS = range(6)  # the calls (gpu_abi.h)
DRIVER, CLIENT = 0x80E012B8, 0x80E01CC4
STACK, OBJECTS, RETURN, METHODS = 0x88100000, 0x88200000, 0x88300000, 0x88301000
R = [arm.UC_ARM_REG_R0, arm.UC_ARM_REG_R1, arm.UC_ARM_REG_R2, arm.UC_ARM_REG_R3]
ALL = [getattr(arm, f"UC_ARM_REG_R{i}") for i in range(13)] + [arm.UC_ARM_REG_SP, arm.UC_ARM_REG_LR, arm.UC_ARM_REG_PC, arm.UC_ARM_REG_CPSR]

raw = (FOLDER / "image.bin").read_bytes()
magic, size, base, *_ = struct.unpack_from("<4sII", raw, 0x80240000 - 0x80208000)
assert magic == b"XNU5"
hw.NTH = 100  # there are fewer writes here than in the bare tests
start = 0x80240000 - 0x80208000 + 64
uc.mem_write(base - PHYS + VIRT, raw[start:start + size])
symbols = {f[7]: int(f[1], 16) for line in subprocess.run(
    ["arm-none-eabi-readelf", "-sW", FOLDER / "shim.elf"], capture_output=True, text=True, check=True).stdout.splitlines()
    if len(f := line.split()) == 8 and f[0][:-1].isdigit() and f[6] != "UND"}  # as build.py: nm hides the Thumb bit
for name, value in {"tmr": TMR, "gicd": GICD, "gicc": GICC}.items():  # what timer_init maps; here every mapping is 1:1
    set_word(symbols[name], value)

log, terminated, registered, memories = [], [], [], {}
read_only = set()  # pages that the program can't write
flags = {"locked": False, "waiting": None, "woken": False, "flushes": 0, "properties": {}, "next": OBJECTS, "irqs": 0, "call": None}
dirty, changed, mistakes = set(), set(), []
programs_cache = None  # emulate_program.py and emulate_mesa.py put a Cache here (emulate_cache.py), which then counts instead of the two sets


def check(good, what):
    if not good:
        print("".join(log))
        sys.exit(f"RESULT: FAILED: {what}")


def text(at):
    return bytes(uc.mem_read(at, 200)).split(b"\0")[0].decode()


def new(methods, **about):
    at = flags["next"]
    flags["next"] += 0x100
    set_word(at, methods)
    memories[at] = about
    return at


def frame_page(address):
    return PHYS + 0x400000 + ((address >> 12) * 389 + 17) % 1024 * 4096


# ---- the processor's cache ----
def without_lock(what):
    check(not flags["locked"], f"{what} with the lock")


def flushed(pages):
    """pages: None for all."""
    at = flags["call"]
    if hw.FAULT == "nobefore" and at in (SUBMIT, SUBMIT_LISTS) or hw.FAULT == "unflushed" and at == WAIT or hw.FAULT == "early" and at in (UNMAP, None):
        return
    if programs_cache:
        for page_ in programs_cache.page_of if pages is None else pages:
            if not (hw.FAULT == "onepage" and page_ >> 12 & 63 == 5):
                programs_cache.flush(page_)
    for pages_ in (dirty, changed):
        for page_ in list(pages_) if pages is None else pages:
            if not (hw.FAULT == "onepage" and page_ >> 12 & 63 == 5):
                pages_.discard(page_)


def flush(a):
    without_lock("flushing everything")
    flags["flushes"] += 1
    flushed(None)


def flush_page(uc, address, size, data):
    """Its own code runs too, but does nothing here. Stopping for each page as for the kernel's functions would take most of the time."""
    a = [uc.reg_read(arm.UC_ARM_REG_R0)]
    if flags["locked"]:
        mistakes.append("flushing with the lock")
    if not PHYS + 0x400000 <= a[0] < PHYS + 0x800000 or a[0] & 4095:
        mistakes.append(f"flushing {a[0]:#x}, a page that no program has")
        return
    flags["pages"] = flags.get("pages", 0) + 1
    if hw.FAULT == "firstmap":
        mine = [m for m in memories.values() if m.get("held") and not m["physical"]]
        if len(mine) > 1 and any(frame_page(m["address"] + i) == a[0] for m in mine[1:] for i in range(0, m["size"], 4096)):
            return
    flushed([a[0]])


physical, memory_write, picture_write = hw.physical, hw.memory_write, hw.picture_write


def gpu_touches(address, reading=False, writing=False):
    at = physical(address, reading, writing)
    if not programs_cache and at & ~4095 in dirty and not mistakes:
        mistakes.append(f"the GPU uses page {at & ~4095:#x}, which the program wrote and nobody flushed")
    return at


def gpu_writes(original):
    def write_(address, value):
        original(address, value)
        at = physical(address)
        if not programs_cache and PHYS + 0x400000 <= at < PHYS + 0x800000:
            changed.add(at & ~4095)
    return write_


hw.physical, hw.memory_write, hw.picture_write = gpu_touches, gpu_writes(memory_write), gpu_writes(picture_write)


# ---- the kernel's functions: (registers and stack) -> r0 ----
def stack(n):
    return word(uc.reg_read(arm.UC_ARM_REG_SP) + 4 * n)


def lock_take(a):
    check(a[0] == 0x10C and not flags["locked"], "deadlock")
    flags["locked"] = True


def lock_give(a):
    check(a[0] == 0x10C and flags["locked"], "the lock wasn't taken")
    flags["locked"] = False


def assert_wait(a):
    check(a[0] == symbols["job"] and a[1] == 0 and a[3] == 1000000 and flags["waiting"] is None, "assert_wait_timeout's arguments")
    flags.update(waiting=a[2], woken=False)
    return 0


def wakeup(a):
    check(a[0] == symbols["job"] and a[1:3] == [0, 0], "thread_wakeup's arguments")
    flags["woken"] = True
    return 0


def block(a):
    check(a[0] == 0 and flags["waiting"] is not None, "thread_block without assert_wait")
    without_lock("waiting for the GPU")
    ms, flags["waiting"] = flags["waiting"], None
    for _ in range(ms):
        hw.state["reads"] += 6750 * 8 // 206 + 1
        hw.look_again()
        take_interrupts()
        if flags["woken"]:
            return 0
    return 1


def memory_at(a):
    check(a[2] == 3, "withPhysicalAddress's direction")
    return new(METHODS, address=a[0], size=a[1], physical=True, held=0)


def memory_of(a):
    address, length = a[0] | a[1] << 32, a[2] | a[3] << 32
    check(stack(0) in (2, 3) and stack(1) == 0x7A5C, "withAddressRange's direction and task")
    return new(METHODS, address=address, size=length, physical=False, held=0, direction=stack(0))


def memory_map(a):
    check(memories[a[0]]["physical"] and a[1] == 0x400, "a mapping that isn't write-combined")
    return a[0]


def release(a):
    check(not memories.pop(a[0])["held"], "released while held")


def page(a):
    m = memories[a[0]]
    check(m["held"] == 1 and a[1] < m["size"], "a page that isn't held")
    set_word(a[2], 4096 - (a[1] & 4095))
    return frame_page(m["address"] + a[1])


def hold(a):
    m = memories[a[0]]
    check(a[1] == m["direction"], "prepare's direction")
    without_lock("asking iOS for pages")
    if a[1] == 3 and any(m["address"] + i in read_only for i in range(0, m["size"], 4096)):
        return 2  # KERN_PROTECTION_FAILURE: 0x800971d4
    m["held"] += 1
    return 0


def protect(a):
    """The programs' mprotect."""
    check(not (a[0] | a[1]) & 4095 and a[2] == 1, "mprotect's arguments")
    read_only.update(range(a[0], a[0] + a[1], 4096))
    return 0


def let_go(a):
    check(a[1] == 3 and memories[a[0]]["held"] == 1, "complete without prepare")
    without_lock("giving pages back")
    m = memories[a[0]]
    pages = {frame_page(m["address"] + i) for i in range(0, m["size"], 4096)}
    check(not (any(any(programs_cache.state(p)) for p in pages) if programs_cache else pages & (dirty | changed)), "pages go back to iOS before they are flushed")
    memories[a[0]]["held"] -= 1
    return 0


def set_property(a):
    flags["properties"][a[0], text(a[1])] = text(a[2])
    return 1


def panic(a):
    check(False, "panic: " + text(a[0]))


STAND_INS = {
    0x800C0BF4: lambda a: a[0], 0x8032969C: lambda a: 0x10C, 0x800C2AE8: lock_take, 0x800C2B78: lock_give, 0x8002BBBC: assert_wait,
    0x8002C8D8: block, 0x8002CA10: wakeup, 0x8003F97C: lambda a: 0x7A5C, 0x8035A160: memory_at, 0x8035A048: memory_of,
    0x8035FC54: memory_map, 0x8035F954: lambda a: memories[a[0]]["address"], 0x8032E298: set_property,
    0x803362D8: lambda a: terminated.append(a[0]) or 1, 0x80020EC0: panic, 0x80333000: lambda a: registered.append(tuple(a[:2])),
    symbols["flush_whole_cache"] & ~1: flush, symbols["shim_putc"] & ~1: lambda a: log.append(chr(a[0] & 0x7F)),
}
for slot, method in {5: release, 33: page, 35: hold, 36: let_go}.items():
    set_word(METHODS + 4 * slot, METHODS + 0x100 + 4 * slot | 1)
    STAND_INS[METHODS + 0x100 + 4 * slot] = method
DGT = symbols["dgt"] & ~1
stopped = {"at": None}


def on_code(uc, address, size, data):
    if address in STAND_INS or address == RETURN or address == DGT and not flags["masked"] and hw.lines():
        stopped["at"] = address
        uc.emu_stop()


flags["masked"] = False
if "flush_page" in symbols:
    uc.hook_add(UC_HOOK_CODE, flush_page, begin=symbols["flush_page"] & ~1, end=symbols["flush_page"] & ~1)
for address in [*STAND_INS, RETURN, DGT]:
    uc.hook_add(UC_HOOK_CODE, on_code, begin=address, end=address)


def call(function, *arguments):
    """Run a function of the image to its end, and return r0."""
    saved = [uc.reg_read(r) for r in ALL]
    check(function & 1, f"{function:#x} isn't Thumb code")
    # An interrupt has a stack of its own.
    uc.reg_write(arm.UC_ARM_REG_SP, saved[13] - 0x1000 & ~7 if saved[13] else STACK)
    kept = [0x11110000 + i for i in range(8)]
    for i, value in enumerate(kept):
        if i + 4 != 9:
            uc.reg_write(ALL[i + 4], value)
    for register, value in zip(R, arguments):
        uc.reg_write(register, value)
    uc.reg_write(arm.UC_ARM_REG_LR, RETURN | 1)
    top, pc, passed = uc.reg_read(arm.UC_ARM_REG_SP), function, None
    while True:
        stopped["at"] = None
        uc.emu_start(pc, 0, timeout=20_000_000)
        at = stopped["at"]
        check(at is not None, f"no end, at {uc.reg_read(arm.UC_ARM_REG_PC):#x}")
        if at == RETURN:
            break
        if at == DGT and at != passed:
            take_interrupts()
            # go on behind this place: the hook would stop here again
            flags["masked"], pc, passed = bool(hw.lines()), at | 1, None
            continue
        a = [uc.reg_read(r) for r in R]
        back = uc.reg_read(arm.UC_ARM_REG_LR)
        result = STAND_INS[at](a)
        for i, register in enumerate(R):  # the kernel may change these
            uc.reg_write(register, 0xDEAD0000 + i)
        uc.reg_write(R[0], (result or 0) & 0xFFFFFFFF)
        pc = back
    result = uc.reg_read(R[0])
    check(uc.reg_read(arm.UC_ARM_REG_SP) == top, "the stack isn't back")
    check(all(uc.reg_read(ALL[i + 4]) == v for i, v in enumerate(kept) if i + 4 != 9), "a register that has to be kept has changed")
    for register, value in zip(ALL, saved):
        uc.reg_write(register, value)
    return result


def take_interrupts():
    """As Apple's interrupt controller driver: ask ours until nothing is left."""
    for _ in range(50):
        if not hw.lines():
            return
        flags["irqs"] += 1
        flags["masked"] = True
        check(call(symbols["aic_read"], 0, 0x2004) == 0, "an interrupt for the kernel")
        flags["masked"] = False


# ---- IOKit's side ----
def method(table, slot):
    return word(table + 4 * slot)


def open_program():
    program = new(CLIENT)
    check(call(method(CLIENT, 90), program, driver) == 1, "the client's start")
    return program


def ask(program, number, *numbers, outs=16, table=b""):
    arguments, into, out, inside = (flags["next"] + i for i in (0, 0x40, 0x80, 0x100))
    check(len(table) <= 4096, "iOS doesn't hand over so much inside a call")  # 0x20b50f8a in its IOKit library
    uc.mem_write(into, struct.pack(f"<{len(numbers)}Q", *numbers))
    uc.mem_write(inside, table)
    uc.mem_write(arguments, struct.pack("<16I", 2, number, 0, 0, 0, into, len(numbers), inside if table else 0, len(table), 0, out, outs, 0, 0, 0, 0))
    flags["call"] = number
    result = call(method(CLIENT, 208), program, number, arguments, 0)
    flags["call"] = None
    check(not mistakes, " ".join(mistakes))
    check(not flags["locked"], "the lock is still taken")
    return result, struct.unpack("<16Q", uc.mem_read(out, 128))


def good(answer):
    check(answer[0] == 0, f"a call failed: {answer[0]:#x}")
    return answer[1]


PROGRAMS, PAGES, JOBS, INTERRUPTS, FAULTS, RESETS, EARLY, LOST = range(3, 11)


def write(address, value):
    return [3 << 30 | 1 << 16 | 0x3D << 8, address, value]


def submit(program, words):
    piece = good(ask(program, INFO))[1]
    uc.mem_write(piece, struct.pack(f"<{len(words)}I", *words))
    return good(ask(program, SUBMIT, piece, len(words)))[0]


def main():
    global driver
    call(symbols["gpu_prepare"])
    driver = new(DRIVER)
    check(call(method(DRIVER, 90), driver, 0) == 1, "the driver's start")
    check(registered == [(driver, 0)] * (word(symbols["gpu_for_ios"]) if "gpu_for_ios" in symbols else 0), "registerService, only with --gl")
    check(bytes(uc.mem_read(0x81211F1F, 17)) == (b"Trek.Release.bbfw" if registered else b"IMGSGX543GLDriver"), "the bundle's name")
    check(flags["properties"] == {(driver, "IOUserClientClass"): "IMGSGXSharedUserClient"}, "the driver's property")
    one, two = open_program(), open_program()
    before = len(memories)
    uses = {p: (good(ask(p, MAP, address, 0x8000))[0], address, good(ask(p, INFO))[1]) for p, address in ((one, 0x500000), (two, 0x908000))}
    check([u[0] for u in uses.values()] == [WINDOW] * 2, "both have the same address in the window")
    for turn in range(20):
        dirty.update(frame_page(address + i * 4096) for _, address, _ in uses.values() for i in range(8))
        jobs = {p: submit(p, sum((write(at + i * 0x1010, turn << 8 | i) for i in range(8)), write(piece + 0x100000, turn)))
                for p, (at, _, piece) in uses.items()}
        for p, job in jobs.items():
            _, address, piece = uses[p]
            check(good(ask(p, WAIT, job, 1000))[0] == 0, "a job")
            check(not changed & {frame_page(address + i * 4096) for i in range(8)}, "the program would read what was there before the job")
            check(all(word(frame_page(address + i * 0x1010) + i * 0x10) == turn << 8 | i for i in range(8)), "the numbers")
            check(word(piece + 0x100000) == turn, "the number in its piece")
    second = good(ask(one, MAP, 0x600000, 0x3000))[0]
    dirty.update(frame_page(0x600000 + i * 4096) for i in range(3))
    check(good(ask(one, WAIT, submit(one, write(second + 0x2000, 9)), 1000))[0] == 0 and word(frame_page(0x602000)) == 9, "a second memory")
    check(not dirty | changed, "what isn't flushed")
    big = good(ask(one, MAP, 0x640000, 0x120000))[0]  # with the others more than 256 pages
    dirty.update(frame_page(0x640000 + i * 4096) for i in range(0x120))
    count = flags["flushes"]
    check(good(ask(one, WAIT, submit(one, write(big + 0x11F000, 10)), 1000))[0] == 0 and flags["flushes"] == count + 2, "much memory is flushed as a whole")
    submit(one, write(second, 11))  # and not waited for
    good(ask(one, UNMAP, second))
    good(ask(one, UNMAP, big))
    # memory that the program can only read
    read_only.update((0x700000, 0x701000))
    fixed = good(ask(one, MAP, 0x700000, 0x2000))[0]
    set_word(frame_page(0x701000) + 0x10, 0x5EA1)
    words = [3 << 30 | 4 << 16 | 0x3C << 8, 0x13, fixed + 0x1010, 0x5EA1, 0xFFFFFFFF, 1] + write(uses[one][0], 12)
    check(good(ask(one, WAIT, submit(one, words), 1000))[0] == 0 and word(frame_page(0x500000)) == 12, "the GPU reads read-only memory")
    answer = good(ask(one, WAIT, submit(one, write(fixed + 0x1010, 13) + write(uses[one][0], 14)), 1000))
    check(answer[:2] == (2, fixed + 0x1010) and word(frame_page(0x701000) + 0x10) == 0x5EA1 and word(frame_page(0x500000)) == 14, "writing to read-only memory")
    good(ask(one, UNMAP, fixed))
    # several lists as one job; each waits for the number of the one before it
    piece, table = uses[one][2], b""
    set_word(piece + 0x100000, 0)
    for i in range(512):
        words = [3 << 30 | 4 << 16 | 0x3C << 8, 0x13, piece + 0x100000, i, 0xFFFFFFFF, 1] + write(piece + 0x100000, i + 1)
        uc.mem_write(piece + i * 64, struct.pack("<9I", *words))
        table += struct.pack("<2I", piece + i * 64, len(words))
    check(good(ask(one, WAIT, good(ask(one, SUBMIT_LISTS, table=table))[0], 1000))[0] == 0 and word(piece + 0x100000) == 512, "512 lists in one job")
    check(ask(one, SUBMIT_LISTS)[0] == ask(one, SUBMIT_LISTS, table=table[:12])[0] == ask(one, SUBMIT_LISTS, 1, table=table)[0] == 0xE00002C2, "wrong tables")
    answer = good(ask(one, WAIT, submit(one, write(WINDOW + 0x9000, 1) + write(WINDOW, 0x600D)), 1000))
    check(answer[:2] == (2, WINDOW + 0x9000) and word(frame_page(0x500000)) == 0x600D, "a wrong address")
    stuck = submit(two, [3 << 30 | 4 << 16 | 0x3C << 8, 0x13, uses[two][2] + 0x2000, 0x12345678, 0xFFFFFFFF, 1])
    check(good(ask(two, WAIT, stuck, 10))[0] == 1 and good(ask(two, WAIT, stuck, 5000))[0] == 8, "a stuck job")
    check(good(ask(one, WAIT, submit(one, write(WINDOW, 7)), 1000))[0] == 0 and word(frame_page(0x500000)) == 7, "after the reset")
    # one's result is still there after 70 jobs of two (logs/m6-k-1.txt)
    late = submit(one, write(WINDOW + 0x9000, 1))
    for i in range(70):
        check(good(ask(two, WAIT, submit(two, write(uses[two][2] + 0x100000, i)), 1000))[0] == 0, "one of many jobs")
    answer = ask(one, WAIT, late, 1000)
    check(answer[0] == 0 and answer[1][:2] == (2, WINDOW + 0x9000), f"a result after 70 jobs of another program: {answer[0]:#x}")
    check(ask(two, WAIT, late, 1000)[0] == 0xE00002C2, "another program's result")
    check(ask(one, MAP, 0x1001, 4096)[0] == 0xE00002C2 and ask(one, 9)[0] == 0xE00002C2, "wrong arguments")
    piece = flags["next"]
    set_word(piece, 0)
    flags["next"] += 0x100
    check(call(method(CLIENT, 218), one, 0, piece + 4, piece) == 0, "clientMemoryForType")
    given = memories.pop(word(piece))
    check((given["address"], given["size"]) == (SLICES, SLICE), "the piece of memory")
    check(call(method(CLIENT, 212), two) == 0 and terminated == [two], "clientClose")
    call(method(CLIENT, 91), two, driver)
    check(good(ask(one, INFO))[PROGRAMS:PAGES + 1] == (1, 8), "the closed program is gone")
    good(ask(one, UNMAP, WINDOW))
    counts = good(ask(one, INFO))
    check(counts[PAGES] == 0 and len(memories) == before, "all memory is given back")
    check((counts[JOBS], counts[INTERRUPTS], counts[FAULTS], counts[RESETS], counts[EARLY], counts[LOST]) == (120, 119, 3, 1, 0, 0), f"the counts {counts}")
    check(hw.cp["writes"] > hw.NTH, "too few writes for the faults")
    check(not mistakes, " ".join(mistakes[:3]))
    call(symbols["gpu_report"])
    print("".join(log).splitlines()[-1])
    check(not hw.cp["unemptied"], f"the GPU's cache wasn't emptied before {hw.cp['unemptied']} jobs")
    print(f"RESULT: PASSED ({flags['irqs']} interrupts, {flags['flushes']} flushes of everything, {flags.get('pages', 0)} of a page)")


def run(what):
    try:
        what()
    except UcError as error:
        print("".join(log))
        sys.exit(f"RESULT: FAILED: {error} at {uc.reg_read(arm.UC_ARM_REG_PC):#x}, called from {uc.reg_read(arm.UC_ARM_REG_LR):#x}")


if __name__ == "__main__":
    run(main)
