"""Run the display code (xnu/display.c) as it is in the finished image, on a model of the screen, the interrupt and the kernel's timer.

    uv run --with unicorn probe/emulate_display.py FOLDER [--rule=timer|vsync|compare|direct|turns] [--seconds=N] [--offset=MS] [--period=US] [--seed=N] [--sleep=1] [--fault=NAME]

FOLDER is the one xnu/build.py --display makes next to the image. The driver starts at display_start, the screen's interrupt comes in
through aic_read, as in iOS, and pictures through the driver's queue. The kernel's functions are stand-ins, so this finds mistakes of our
logic and of the compiled code, but not whether a kernel function does what its stand-in does, or when MDP really takes a new address.
--offset puts the screen's vsync that long after our timer's tick, --period sets the time between two. An image from before step h1
runs too, for comparison. --rule overrides what the image was built with.

--sleep=1 (from btn3 on): every 1.5 s iOS sleeps, with two empty swaps and then nothing for a while. The light has to be off once an empty swap is
completed, and on again soon after the next picture, but not before the screen has shown all of that.

Always checked: nothing is copied into a buffer while the screen reads it; each picture is completed once, in order, after a vsync since its
address was written, with the right pixels; iOS's vsync notice keeps coming, at the screen's or the timer's rate; an interrupt ends.
With the interrupt working, pictures have to be completed soon after the vsync, and the log's own numbers have to agree with the model.

Hardware that misbehaves, where the code has to go on: --fault=noirq (no interrupt ever), dies (none after half the time), stuck (the status can't be
cleared: then nobody can know when a vsync came, so only the interrupt has to end and iOS has to go on), nothing (the line is up without a reason), lost (every tenth vsync isn't reported), latelatch (MDP takes the address only at the
first line), slow (our thread often waits up to 40 ms), anywhere (the vsync comes at any instruction of ours), burst (two pictures at once).
Without copying (--rule=direct, or turns with copying): iOS's surfaces are scattered pages, MDP reads them through a table and remembers what it
found, and drawing stays in the processor's cache until that is flushed. The program draws into a surface again as soon as iOS has it back. Checked at every vsync:
all 960 pages are the right ones and in memory, we hold them, and no surface goes back while the screen reads it; at the end, that the buffers have the last picture.
Has to go on, by copying where needed: deadunits (nothing answers), alreadyon (a context is on), noclock, unitfault (a fault after half the time), keeps
(forgetting does nothing), oddrows, offpage, outside, noprepare (surfaces that can't be shown directly), empty (swaps without a surface).
Has to be noticed: oldentries (as keeps, but the units' answers are right), unflushed (the cache isn't), unheld (our hold doesn't count), ignored (the
screen doesn't use the table), wrongpage (it gets one page wrong), wrongslot (the table of the picture on the screen is changed).
Broken in a way that has to be noticed: early (the vsync is reported 8 ms too soon), deaf (the interrupt doesn't start our thread),
soon and nolight (with --sleep: the light comes one vsync too early, or never), notick (the timer never fires, and no interrupt), wrongbuffer (pictures go to the buffer on the screen), forgotten (a completed picture stays pending).
"""
import random
import re
import struct
import subprocess
import sys
from pathlib import Path

from unicorn import UC_ARCH_ARM, UC_HOOK_CODE, UC_HOOK_MEM_WRITE, UC_MODE_THUMB, Uc, UcError
from unicorn import arm_const as arm

FOLDER = Path(sys.argv[1])
options = dict(a[2:].split("=", 1) for a in sys.argv[2:])
FAULT, RULE = options.get("fault"), options.get("rule")
SECONDS, PERIOD = float(options.get("seconds", 12)), float(options.get("period", 16654))
OFFSET = float(options["offset"]) * 1000 if "offset" in options else None
dice = random.Random(int(options.get("seed", 1)))
assert FAULT in (None, "noirq", "dies", "stuck", "nothing", "lost", "latelatch", "slow", "anywhere", "burst", "early", "deaf", "notick", "wrongbuffer", "forgotten",
                 "deadunits", "alreadyon", "noclock", "unitfault", "keeps", "oddrows", "offpage", "outside", "noprepare", "empty",
                 "soon", "nolight", "oldentries", "unflushed", "unheld", "ignored", "wrongpage", "wrongslot")

VIRT, PHYS, TMR, GICD, GICC, MDP = 0x80000000, 0xB0000000, 0x0208A000, 0x02000000, 0x02002000, 0x05100000
BUFFERS, FB_BYTES, ROW, ROWS = 0xA0000000, 0x3C0000, 3072, 1280
STACK, OBJECTS, RETURN, STUBS = 0x8F000000, 0x88000000, 0x88F00000, 0x88F01000
SELF, GATE, CALL = OBJECTS, OBJECTS + 0x4000, OBJECTS + 0x4100
SURFACES, SURFACE_PA, PAGES = 5, 0xB5000000, 960
TABLE, SLOTS, SLOT_BYTES = 0xE1400000, 0xA0800000, 0x400000
UNITS, CLOCKS = 0x07500000, 0x04000000
PENDING, QUEUE, QUEUE_LAST = SELF + 0x918, SELF + 0x91C, SELF + 0x920
TICKS = 6.75  # per us: the DGT, and here the kernel's clock too
BLANK = 24 / 1312  # of a period: vsync to the first line
FRONT = 8 / 1312  # the last line to the vsync
R = [arm.UC_ARM_REG_R0, arm.UC_ARM_REG_R1, arm.UC_ARM_REG_R2, arm.UC_ARM_REG_R3]
ALL = [getattr(arm, f"UC_ARM_REG_R{i}") for i in range(13)] + [arm.UC_ARM_REG_SP, arm.UC_ARM_REG_LR, arm.UC_ARM_REG_PC, arm.UC_ARM_REG_CPSR]

uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
uc.mem_map(VIRT, 0x10000000)
uc.mem_map(BUFFERS, 2 * FB_BYTES)
uc.mem_map(TABLE, 0xC000)
uc.mem_write(TABLE, b"\xa7" * 0xC000)
raw = (FOLDER / "image.bin").read_bytes()
magic, size, base, *_ = struct.unpack_from("<4sII", raw, 0x80240000 - 0x80208000)
assert magic == b"XNU5"
uc.mem_write(base - PHYS + VIRT, raw[0x80240000 - 0x80208000 + 64:][:size])
symbols = {f[7]: int(f[1], 16) for line in subprocess.run(
    ["arm-none-eabi-readelf", "-sW", FOLDER / "shim.elf"], capture_output=True, text=True, check=True).stdout.splitlines()
    if len(f := line.split()) == 8 and f[0][:-1].isdigit() and f[6] != "UND"}
NEW = "display_irq" in symbols  # from step h1 on
DIRECT = RULE in ("direct", "turns")
assert not DIRECT or "display_direct" in symbols, "an image from before step h2"

SLEEPS = "sleep" in options
assert not SLEEPS or "waking" in symbols, "an image from before btn3"

log, notices, first_vsync, completed, submitted, excess = [], [], [], [], [], []
time = 0.0  # us
stop_at = None


def word(at): return struct.unpack("<I", uc.mem_read(at, 4))[0]
def set_word(at, value): uc.mem_write(at, struct.pack("<I", value & 0xFFFFFFFF))


def check(good, what):
    if not good:
        print("".join(log)[-3000:])
        print(f"RESULT: FAILED: {what}, at {time / 1000:.2f} ms")
        sys.exit(1)


# ---- the screen ----
class Screen:
    next = 5000.0        # the next vsync
    last = -PERIOD
    status = enable = 0
    address = latched = 0x88B00000  # the bootloader's picture
    written = 0.0        # when the address was
    vsyncs = 0
    reported = False     # for "early"


screen = Screen()
# iOS's side of the light: since when a picture is there after an empty swap, and when the screen has shown all of its lines
light = {"asleep": False, "asked": None, "begun": False, "whole": False, "dark": 0, "lit": 0}


def vsync():
    screen.last = screen.next
    screen.next += PERIOD
    screen.vsyncs += 1
    if FAULT != "latelatch":
        screen.latched = screen.address
    read_picture()
    if not (FAULT == "lost" and screen.vsyncs % 10 == 0) and not screen.reported:
        screen.status |= 0x80
    screen.reported = False
    if light["asked"] and screen.written >= light["asked"]:
        light["begun"], light["whole"] = True, light["begun"]


def advance(us):
    global time
    end = time + us
    while screen.next <= end:
        first = screen.last + BLANK * PERIOD
        if FAULT == "latelatch" and time < first:
            screen.latched = screen.address
            read_picture()
        time = max(time, screen.next)
        vsync()
    if FAULT == "latelatch" and time < screen.last + BLANK * PERIOD <= end:
        screen.latched = screen.address
        read_picture()
    time = end
    if FAULT == "early" and not screen.reported and screen.next - time < 8000:
        screen.status |= 0x80
        screen.reported = True


def reading():
    """The buffer that the screen reads now, or None between two pictures."""
    return screen.latched if screen.last + BLANK * PERIOD <= time < screen.next - FRONT * PERIOD else None


# ---- the display unit's memory protection: DMA_P reads through context 0 of the second unit ----
OWN = 0x101000  # that context, from UNITS on
registers, remembered, clocks = {}, {}, {}
hardware = {"faulted": False, "stalled": False, "on": 0.0}
on_screen = []  # the pages of the picture that the screen reads
surfaces = []   # filled below


def table_pages(address, count):
    """What the table says for some pages, None where there is nothing."""
    found, seconds = [], {}
    for page in range(address >> 12, (address >> 12) + count):
        section = page >> 8
        if section not in seconds:
            first = word((registers.get(OWN + 0x10, 0) & 0xFFFFC000) + section * 4)
            seconds[section] = struct.unpack("<256I", uc.mem_read(first & 0xFFFFFC00, 1024)) if first & 3 == 1 else [0] * 256
        entry = seconds[section][page & 0xFF]
        check(not entry or entry & 0xFFF == 0xC36, f"entry {entry:#x} in the table")
        found.append(entry & 0xFFFFF000 if entry else None)
    return found


def translate(address, count=PAGES):
    if not registers.get(OWN, 0) & 1 or FAULT == "ignored":
        return [address + i * 4096 for i in range(count)]
    pages = []
    for i, page in enumerate(table_pages(address, count)):
        page = remembered.setdefault(address + i * 4096, page)
        check(page is not None, f"the screen reads {address + i * 4096:#x}, which has no page")
        pages.append(page ^ (0x1000 if FAULT == "wrongpage" and address >= SLOTS and i == 500 else 0))
    return pages


def read_picture():
    """At a vsync: what the screen reads until the next one."""
    if screen.latched == 0x88B00000:
        check(not registers.get(OWN, 0) & 1, "the units are on while the bootloader's picture is shown")
        return
    on_screen[:] = translate(screen.latched)
    if FAULT == "stuck":
        return
    if screen.latched < SLOTS:
        check(on_screen == [screen.latched + i * 4096 for i in range(PAGES)], "a buffer's pages")
        return
    owner = next((s for s in surfaces if s.pages == on_screen), None)
    check(owner, "the pages on the screen aren't those of one surface in order")
    check(not owner.dirty, "the picture on the screen is still in the processor's cache")
    check(owner.held > 0, "we don't hold the memory that the screen reads")


def being_read():
    """What the screen reads now, or next: between a vsync and the first line nothing is read, and "latelatch" takes the address only then."""
    if FAULT == "latelatch" and time < screen.last + BLANK * PERIOD and screen.address >= SLOTS and registers.get(OWN, 0) & 1:
        return table_pages(screen.address, PAGES)
    if FAULT == "latelatch" and time < screen.last + BLANK * PERIOD:
        return [screen.address + i * 4096 for i in range(PAGES)]
    return on_screen


def unit_read(uc, offset, size, data):
    context, register = offset & 0x1FF000, offset & 0xFFF
    if FAULT == "deadunits":
        return 0
    check(clocks.get(8, 0) >> 15 & 1, "a unit is read without its clock")
    if register == 0 and context == 0x1000 and FAULT == "alreadyon":
        return 1
    if register == 0x20 and context == OWN and FAULT == "unitfault" and time > SECONDS * 5e5 and not hardware["faulted"]:
        hardware.update(faulted=True, stalled=True)
        registers[offset] = 1 << 30 | 2
    return registers.get(offset, 0)


def unit_write(uc, offset, size, value, data):
    context, register = offset & 0x1FF000, offset & 0xFFF
    if FAULT == "deadunits":
        return
    check(clocks.get(8, 0) >> 15 & 1, "a unit is written without its clock")
    if context & 0xFF000 >= 0x2000:
        return
    if register == 0x800:
        if context == OWN:
            if registers.get(OWN, 0) & 1 and reading() is not None and reading() >= SLOTS and FAULT != "stuck":
                check(table_pages(screen.latched, PAGES) == on_screen, "the table changes for the picture on the screen")
            if FAULT not in ("keeps", "oldentries"):
                remembered.clear()
    elif register == 0x810:
        if registers.get(context, 0) & 1:
            page = table_pages(value, 1)[0]
            page = remembered.get(value, page) if FAULT == "keeps" else page
            registers[context + 0x1C] = 1 if page is None else page
    elif register == 0x20:
        registers[offset] = registers.get(offset, 0) & ~value
    elif register == 0x820:
        hardware["stalled"] = False
    else:
        registers[offset] = value
        if offset == OWN and value & 1:
            hardware["on"] = time
            read_picture()  # it may be in the middle of one


def clock_read(uc, offset, size, data):
    if offset == 0x1D8:
        return 0 if clocks.get(0x18, 0) >> 23 & 1 and FAULT != "noclock" else 1 << 8
    if offset == 0x1DC:
        return 0 if clocks.get(8, 0) >> 15 & 1 else 1 << 22
    return clocks.get(offset, 0)


def clock_write(uc, offset, size, value, data):
    clocks[offset] = value


uc.mmio_map(UNITS, 0x200000, unit_read, None, unit_write, None)
uc.mmio_map(CLOCKS, 0x1000, clock_read, None, clock_write, None)


def time_passes(us):
    global time
    time += us


def mdp_read(uc, offset, size, data):
    return {0x54: screen.status, 0x50: screen.enable, 0x90000: 0x21BF, 0x90004: 1280 << 16 | 768, 0x90008: screen.address, 0xE0000: 1}.get(offset, 0)


def mdp_write(uc, offset, size, value, data):
    if offset == 0x58 and FAULT != "stuck":
        screen.status &= ~value
    elif offset == 0x50:
        screen.enable = value
    elif offset == 0x90008:
        when = dice.random() if FAULT == "anywhere" and time - screen.last > 3000 else 1
        if when < 0.1:  # the vsync just before the address
            screen.next = time
            advance(0)
        screen.address, screen.written = value, time
        if when > 0.9 and when < 1:  # and just behind it
            time_passes(0.01)
            screen.next = time
            advance(0)


# ---- the interrupt controller, for this one line ----
LINE = 107
controller = {"enabled": False, "active": False, "reads": 0, "target": 0, "edge": 0}


def line_up():
    if FAULT in ("noirq", "notick") or FAULT == "dies" and time > SECONDS * 5e5:
        return False
    up = screen.status & screen.enable or FAULT == "nothing" and screen.enable and time > 2e6
    return bool(up and controller["enabled"] and not controller["active"] and controller["target"] >> 24 & 1 and not controller["edge"] >> 22 & 2)


def controller_read(uc, offset, size, data):
    if offset == 0x200C:
        controller["reads"] += 1
        if controller["reads"] > 500:
            uc.emu_stop()
            return 1023
        if line_up():
            controller["active"] = True
            return LINE
        return 1023
    return controller["target"] if offset == 0x868 else controller["edge"] if offset == 0xC18 else 0


def controller_write(uc, offset, size, value, data):
    if offset == 0x10C and value >> 11 & 1:
        controller["enabled"] = True
    elif offset == 0x18C and value >> 11 & 1:
        controller["enabled"] = False
    elif offset == 0x868:
        controller["target"] = value
    elif offset == 0xC18:
        controller["edge"] = value
    elif offset == 0x2010:
        check(value & 0x3FF == LINE, "the end of an interrupt that wasn't there")
        controller["active"] = False


uc.mmio_map(GICD, 0x3000, controller_read, None, controller_write, None)
uc.mmio_map(MDP, 0xF1000 & ~0xFFF, mdp_read, None, mdp_write, None)


def timer_read(uc, offset, size, data):
    time_passes(0.02)  # or waiting loops never end
    return int(time * TICKS) & 0xFFFFFFFF if offset == 0x28 else 0


uc.mmio_map(TMR, 0x1000, timer_read, None, lambda *a: None, None)
for name, value in {"tmr": TMR, "gicd": GICD, "gicc": GICC}.items():
    set_word(symbols[name], value)


# ---- the kernel's timer and threads: one call of ours ----
class ThreadCall:
    queue = None  # None, "delayed", "pending"
    at = 0.0
    function = 0


ours = ThreadCall()


def patience():
    if FAULT == "anywhere" and dice.random() < 0.6:
        return dice.uniform(4000, 16000)
    if dice.random() < (0.3 if FAULT == "slow" else 0.03):
        return dice.uniform(2000, 40000 if FAULT == "slow" else 12000)
    return dice.uniform(20, 300)


def call_enter(a):
    ours.queue, ours.at = "delayed", (stack(0) | stack(1) << 32) / TICKS


def call_now(a):
    check(a[0] == CALL, "thread_call_enter1's call")
    if FAULT != "deaf" and ours.queue != "pending":
        ours.queue, ours.at = "pending", time + patience()


def allocate(a):
    ours.function = a[0]
    check(a[1] == SELF, "the thread call's argument")
    return CALL


def deadline_after(a):
    uc.mem_write(a[2], struct.pack("<Q", int((time + a[0] * a[1] / 1000) * TICKS)))


# ---- the driver ----
def swap_id(swap): return word(swap + 0x100)


def on_take(uc, access, address, size, value, data):
    """The driver takes a swap from the queue."""
    if not value:
        return
    if drawn_in[swap_id(value)] is None:
        light.update(asleep=True, asked=None, begun=False, whole=False)
    elif light["asleep"]:
        light.update(asleep=False, asked=time)


def on_light(uc, access, address, size, value, data):
    if value:
        check(not light["asleep"] and light["asked"] is not None, "light without a picture")
        check(FAULT == "stuck" or light["whole"], "light before the screen has shown the whole new picture")
        light.update(asked=None, begun=False, whole=False, lit=light["lit"] + 1)
    else:
        check(light["asleep"], "dark although iOS shows something")
        light["dark"] += 1


def check_light():
    if "waking" in symbols:
        check(light["asked"] is None or time - light["asked"] < (400_000 if FAULT in ("slow", "stuck") else 150_000), "it stays dark although iOS shows a picture")
        if word(symbols["waking"]) == 2 and FAULT in ("soon", "nolight"):
            set_word(symbols["waking"], FAULT == "soon")


if "waking" in symbols:
    uc.hook_add(UC_HOOK_MEM_WRITE, on_take, begin=PENDING, end=PENDING + 3)
    uc.hook_add(UC_HOOK_MEM_WRITE, on_light, begin=symbols["wanted"], end=symbols["wanted"] + 3)


def complete(a):
    swap = word(PENDING)
    check(a[0] == SELF and a[1] == 1 and swap, "a swap is completed that isn't there")
    number = swap_id(swap)
    check(number == len(completed), f"picture {number} is completed as number {len(completed)}")
    surface = drawn_in[number]
    if surface is not None or screen.latched >= SLOTS or screen.address >= SLOTS:
        check(screen.address != 0x88B00000 and screen.written > submitted[number], "completed before its address was written")
        check(screen.last >= screen.written or FAULT == "stuck", f"picture {number} is completed {(screen.next - time) / 1000:.1f} ms before the screen's vsync")
    check(surface is not None or "waking" not in symbols or not word(symbols["wanted"]), "still light after an empty swap")
    content = max(n for n in range(number + 1) if drawn_in[n] is not None)  # an empty swap leaves the picture before it
    check(shows(content), "the pixels")
    # iOS has the surface before this one back now, and may draw into it at once.
    global current
    if current is not None and current is not surface:
        check(being_read() != current.pages or FAULT == "stuck", "iOS gets a surface back while the screen reads it")
        current.free = time
    current = surface
    if surface is None or FAULT == "forgotten":
        completed.append(time)
        if FAULT != "forgotten":
            set_word(PENDING, 0)
        return
    left = screen.last
    while left - PERIOD >= screen.written and FAULT != "anywhere":
        left -= PERIOD
    completed.append(time)
    excess.append(time - left)
    if FAULT != "forgotten":
        set_word(PENDING, 0)


def shows(number):
    pages = translate(screen.address) if screen.address < SLOTS or FAULT == "ignored" else being_read()
    return all(word(ram(pages[at >> 12]) + (at & 0xFFF)) == number << 8 | i for i, at in enumerate(PLACES[:SEEN]))


def ram(pa):
    """Where the emulator has it: iOS's RAM is at the kernel's addresses."""
    return pa - PHYS + VIRT if PHYS <= pa < PHYS + 0x10000000 else pa


def begin():
    call(symbols["display_swap_begin"], SELF)
    check_light()


def gate(a):
    check(a[0] == GATE, "the gate")
    call(a[1], SELF, 0, 0, 0, args5=0)
    check_light()


def notify(a):
    check(a[1] == 16667000, "the time between two pictures")
    notices.append(time)
    first_vsync.append(screen.vsyncs)


def start_driver(a):
    call(symbols["display_start_hardware"], a[0], a[1])
    return 1


PLACES = [0, 640 * ROW, (ROWS - 1) * ROW]
SEEN = 2 if FAULT == "outside" else 3  # copying stops at that page too


class Surface:
    def __init__(self, number, pages):
        self.object, self.memory = OBJECTS + 0x5000 + number * 0x100, OBJECTS + 0x6000 + number * 0x100
        self.pages, self.free, self.dirty, self.held, self.retained = pages, 0.0, False, 0, 0  # free: since when, or None
        self.start, self.stride, self.list = 0, ROW, pages  # the whole memory, which may be more than the picture
        if number % 2 and FAULT == "oddrows":
            self.stride, self.list = ROW + 1024, pages + pages[:320]
        elif number % 2 and FAULT == "offpage":
            self.start, self.list = 1024, pages + pages[:1]
        elif number % 2 and FAULT == "outside":
            self.list = pages[:700] + [0x90000000] + pages[701:]


drawn_in = []    # the surface of each swap, None for an empty one
current = None   # the one iOS keeps until the next swap is completed
order = [SURFACE_PA + i * 4096 for i in range(SURFACES * PAGES)]
random.Random(5).shuffle(order)
surfaces += [Surface(i, order[i * PAGES:(i + 1) * PAGES]) for i in range(SURFACES)]


def owner_of(memory):
    return next(s for s in surfaces if s.memory == memory)


def prepare(a):
    if FAULT == "noprepare":
        return 0xE00002BC
    owner_of(a[0]).held += FAULT != "unheld"


def release_memory(a):
    s = owner_of(a[0])
    s.retained -= 1
    check(s.retained >= 0, "memory is released once too often")


def retain_memory(a):
    owner_of(a[0]).retained += 1


def memory_done(a):
    s = owner_of(a[0])
    s.held -= FAULT != "unheld"
    check(s.held >= 0, "complete without prepare")
    check(s.held or being_read() != s.pages or FAULT == "stuck", "our hold ends while the screen reads the memory")


def cache_flushed(a):
    advance(430)
    if FAULT != "unflushed":
        for s in surfaces:
            s.dirty = False


def submit(empty=False):
    """As iOS: a swap at the end of the queue, then the driver's method, under the gate."""
    free = [s for s in surfaces if s.free is not None]
    if not free:
        return False
    number = len(submitted)
    swap = OBJECTS + 0x10000 + number % 64 * 0x400
    surface = None if empty or FAULT == "empty" and number > 5 and dice.random() < 0.1 else max(free, key=lambda s: s.free)  # the one that came back last
    if surface and dice.random() < 0.3:  # or two surfaces would always meet the same two slots
        surface = dice.choice(free)
    if surface:
        surface.free, surface.dirty = None, True
        for i, at in enumerate(PLACES):
            at = surface.start + at // ROW * surface.stride
            set_word(ram(surface.list[at >> 12]) + (at & 0xFFF), number << 8 | i)
    drawn_in.append(surface)
    last = word(QUEUE_LAST)
    uc.mem_write(swap, bytes(0x400))
    set_word(swap + 16, last)
    set_word(swap + 20, surface.object if surface else 0)
    set_word(swap + 0x100, number)
    set_word(last, swap)
    set_word(QUEUE_LAST, swap + 12)
    submitted.append(time)
    begin()
    return True


# ---- running the image's code ----
def stack(n): return word(uc.reg_read(arm.UC_ARM_REG_SP) + 4 * n)


STAND_INS = {
    0x800C0BF4: lambda a: a[0], 0x8035A160: lambda a: a[0], 0x8035FC54: lambda a: a[0], 0x8035F954: lambda a: a[0],
    0x800456E8: allocate, 0x800465E8: call_enter, 0x80045A54: call_now, 0x8001EDBC: deadline_after,
    0x80D360B8: start_driver, 0x80D39A54: complete, 0x80D3A374: notify, STUBS + 0x100: gate,
    symbols["shim_putc"] & ~1: lambda a: log.append(chr(a[0] & 0x7F)),
    STUBS + 0x110: prepare, STUBS + 0x120: memory_done, STUBS + 0x130: retain_memory, STUBS + 0x140: release_memory,
    symbols["flush_whole_cache"] & ~1: cache_flushed,
} | {symbols[name] & ~1: lambda a: 0 for name in ("speed_report", "speed_up", "gpu_prepare", "touch_start", "light_start") if name in symbols}
DGT, SEGMENT = symbols["dgt"] & ~1, STUBS + 0x200
# getPhysicalSegment, from a list of pages: push {r4}; ldr r3, [r0, #4]; lsrs r4, r1, #12; lsls r4, r4, #2; ldr r3, [r3, r4]; lsls r1, r1, #20;
# lsrs r1, r1, #20; adds r3, r3, r1; rsb r1, r1, #4096; str r1, [r2]; mov r0, r3; pop {r4}; bx lr
uc.mem_write(SEGMENT, struct.pack("<14H", 0xB410, 0x6843, 0x0B0C, 0x00A4, 0x591B, 0x0509, 0x0D09, 0x185B, 0xF5C1, 0x5180, 0x6011, 0x4618, 0xBC10, 0x4770))
uc.mem_write(STUBS + 0x240, struct.pack("<2H", 0x6880, 0x4770))  # ldr r0, [r0, #8]; bx lr: the surface's memory
uc.mem_write(STUBS + 0x250, struct.pack("<2H", 0x6900, 0x4770))  # ldr r0, [r0, #16]; bx lr: its start
for i, s_ in enumerate(surfaces):
    set_word(s_.object, STUBS + 0x300)
    set_word(s_.object + 8, s_.memory)
    set_word(s_.object + 0x68, s_.stride)
    set_word(s_.object + 16, s_.start)
    set_word(s_.memory, STUBS + 0x400)
    set_word(s_.memory + 4, OBJECTS + 0x40000 + i * 0x2000)
    uc.mem_write(OBJECTS + 0x40000 + i * 0x2000, struct.pack(f"<{len(s_.list)}I", *s_.list))
set_word(STUBS + 0x300 + 0x64, STUBS + 0x240 | 1)
set_word(STUBS + 0x300 + 0x6C, STUBS + 0x250 | 1)
for method, stub in ((0x84, SEGMENT), (0x8C, STUBS + 0x110), (0x90, STUBS + 0x120), (0x10, STUBS + 0x130), (0x14, STUBS + 0x140)):
    set_word(STUBS + 0x400 + method, stub | 1)
set_word(GATE, STUBS + 0x500)
set_word(STUBS + 0x500 + 0x70, STUBS + 0x100 | 1)
set_word(SELF + 0x970, GATE)
set_word(QUEUE_LAST, QUEUE)


def masked(): return uc.reg_read(arm.UC_ARM_REG_CPSR) >> 7 & 1


def on_code(uc, address, size, data):
    global stop_at
    if address in STAND_INS or address == RETURN or address == DGT and line_up() and not masked():
        stop_at = address
        uc.emu_stop()


def on_segment(uc, address, size, data):
    global stop_at
    advance(3.5 if uc.reg_read(R[1]) & 4095 else 0.3)  # copying asks for each row, 3.6 ms in all; showing directly only for whole pages
    if line_up() and not masked():
        stop_at = address
        uc.emu_stop()


for address in [*STAND_INS, RETURN, DGT]:
    uc.hook_add(UC_HOOK_CODE, on_code, begin=address, end=address)
uc.hook_add(UC_HOOK_CODE, on_segment, begin=SEGMENT, end=SEGMENT)


def on_pixels(uc, access, address, size, value, data):
    buffer = BUFFERS + (address - BUFFERS) // FB_BYTES * FB_BYTES
    if reading() == buffer and FAULT != "stuck":
        tears.append(f"copying into the buffer that the screen reads (picture {len(submitted) - 1})")


tears = []
for buffer in (0, 1):
    for place in PLACES:
        at = BUFFERS + buffer * FB_BYTES + place
        uc.hook_add(UC_HOOK_MEM_WRITE, on_pixels, begin=at, end=at + 3)

# "anywhere": in each round of our thread the vsync comes at one instruction of ours, chosen at random. The hooks are only there until
# it has come, because calling Python for each instruction of the copying would take minutes.
trap = {"left": None, "hooks": []}


def on_ours(uc, address, size, data):
    global stop_at
    if trap["left"] is None:
        return
    trap["left"] -= 1
    if trap["left"] == 0:
        disarm()
        if time - screen.last > 3000:
            trap["come"] = trap.get("come", 0) + 1
            screen.next = time
            advance(0)
            if line_up() and not masked():
                stop_at = address
                uc.emu_stop()


OURS = {}
if FAULT == "anywhere":
    for line in subprocess.run(["arm-none-eabi-readelf", "-sW", FOLDER / "shim.elf"], capture_output=True, text=True, check=True).stdout.splitlines():
        if len(f := line.split()) == 8 and f[7] in ("vsync", "vsync_gated", "display_swap_begin", "display_irq", "show_directly", "show", "let_go", "leave_slot",
                                                         "direct_start", "direct_check"):
            OURS[int(f[1], 16) & ~1] = int(f[2])


def arm_trap():
    trap["left"] = dice.randrange(1, 400)
    trap["hooks"] = [uc.hook_add(UC_HOOK_CODE, on_ours, begin=at, end=at + length - 1) for at, length in OURS.items()]
    for at, length in OURS.items():
        uc.ctl_remove_cache(at, at + length)  # what is translated already doesn't know the hooks


def disarm():
    trap["left"] = None
    for hook in trap["hooks"]:
        uc.hook_del(hook)
    trap["hooks"] = []


def interrupts():
    for _ in range(100):
        if not line_up() or masked():
            return
        cpsr = uc.reg_read(arm.UC_ARM_REG_CPSR)
        uc.reg_write(arm.UC_ARM_REG_CPSR, cpsr | 0x80)
        controller["reads"] = 0
        check(call(symbols["aic_read"], 0, 0x2004) == 0 and controller["reads"] <= 500, "the interrupt never ends")
        uc.reg_write(arm.UC_ARM_REG_CPSR, cpsr)
        advance(3)
    check(False, "one interrupt after the other")


def call(function, *arguments, args5=None):
    global stop_at
    saved = [uc.reg_read(r) for r in ALL]
    check(function & 1, f"{function:#x} isn't Thumb code")
    sp = (saved[13] if saved[13] else STACK) - 0x800 & ~7
    uc.reg_write(arm.UC_ARM_REG_SP, sp)
    if args5 is not None:
        set_word(sp, args5)
    for register, value in zip(R, arguments):
        uc.reg_write(register, value)
    uc.reg_write(arm.UC_ARM_REG_LR, RETURN | 1)
    pc = function
    while True:
        stop_at = None
        uc.emu_start(pc, 0, timeout=20_000_000)
        at = stop_at
        if controller["reads"] > 500:
            check(False, "the interrupt never ends")
        check(at is not None, f"no end, at {uc.reg_read(arm.UC_ARM_REG_PC):#x}")
        check(not tears, " ".join(tears[:1]))
        if at == RETURN:
            break
        if at not in STAND_INS:  # only an interrupt
            pc = at | 1
            interrupts()
            continue
        interrupts()
        a, back = [uc.reg_read(r) for r in R], uc.reg_read(arm.UC_ARM_REG_LR)
        result = STAND_INS[at](a)
        advance(0.3)
        for i, register in enumerate(R):
            uc.reg_write(register, 0xDEAD0000 + i)
        uc.reg_write(R[0], (result or 0) & 0xFFFFFFFF)
        interrupts()  # and once more behind it
        pc = back
    result = uc.reg_read(R[0])
    check(uc.reg_read(arm.UC_ARM_REG_SP) == sp, "the stack isn't back")
    for register, value in zip(ALL, saved):
        uc.reg_write(register, value)
    return result


# ---- the run ----
def counter(name): return word(symbols[name]) if name in symbols else 0


def main():
    uc.reg_write(arm.UC_ARM_REG_CPSR, 0x33)
    advance(1000)
    if NEW and RULE:
        set_word(symbols["display_compare"], RULE == "compare")
    if "display_direct" in symbols and RULE:
        set_word(symbols["display_direct"], {"direct": 1, "turns": 2}.get(RULE, 0))
    call(symbols["display_start"], SELF, 0)
    if NEW and RULE == "timer":  # a turn that never ends
        set_word(symbols["display_compare"], 1)
        set_word(symbols["turn_at"], int(time * TICKS))
    if OFFSET is not None:  # ours.at is the first tick
        screen.next = ours.at + OFFSET - int((ours.at + OFFSET - time) / PERIOD) * PERIOD
    if FAULT == "wrongbuffer":
        shown, original = symbols["shown"], begin

        def wrong():
            if not word(PENDING):
                set_word(shown, word(shown) ^ 1)
            original()
        globals()["begin"] = wrong
    if FAULT == "wrongslot":
        slot, begin_ = symbols["slot"], begin

        def wrong_slot():
            if not word(PENDING) and word(symbols["directs"]) > 5:
                set_word(slot, word(slot) ^ 1)
            begin_()
        globals()["begin"] = wrong_slot
    end, drawn, nap = SECONDS * 1e6, 600_000.0, 1_500_000.0
    while time < end:
        interrupts()
        if RULE == "timer" and NEW:
            set_word(symbols["turn_at"], int(time * TICKS))
        if ours.queue == "delayed" and ours.at <= time and FAULT != "notick":
            ours.queue, ours.at = "pending", time + patience()
        if ours.queue == "pending" and ours.at <= time:
            ours.queue = None
            if FAULT == "anywhere":
                arm_trap()
            call(ours.function, SELF, 0)
            disarm()
            continue
        # The program draws for 20 to 50 ms once the queue has room; now and then it stops for a while.
        if SLEEPS and nap <= time and drawn <= time and not word(QUEUE) and time < end - 1_500_000:
            submit(empty=True)
            submit(empty=True)
            drawn, nap = time + dice.choice((0, 30_000, 250_000, 700_000)), time + 1_500_000
            continue
        if drawn <= time and not word(QUEUE) and time < end - 300_000:
            for _ in range(2 if FAULT == "burst" else 1):
                if not submit():
                    break
            drawn = time + (dice.uniform(300_000, 500_000) if dice.random() < 0.02 else dice.uniform(20_000, 50_000))
            continue
        upcoming = [screen.next, end] + [screen.next - 7999] * (FAULT == "early") + [t for t in (ours.at if ours.queue else 0, drawn) if t > time]
        advance(max(0.01, min(upcoming) - time))
    log.clear()
    if "display_end" in symbols:
        call(symbols["display_end"])
        number = max(n for n, s_ in enumerate(drawn_in) if s_ is not None)
        buffer = BUFFERS + word(symbols["shown"]) * FB_BYTES
        check(all(word(buffer + at) == number << 8 | i for i, at in enumerate(PLACES[:SEEN])), "the last picture isn't in the buffer for the screenshot")
    call(symbols["display_report"])
    text = "".join(log)
    print(text, end="")
    check(len(submitted) > SECONDS * 15 and len(completed) == len(submitted), f"{len(completed)} of {len(submitted)} pictures completed")
    longest = max(b - a for a, b in zip(notices, notices[1:])) / 1000
    share = len(notices) / (screen.vsyncs - first_vsync[0] + 1)
    print(f"{len(completed)} pictures; notices: {share:.3f} per vsync, longest gap {longest:.1f} ms")
    check(longest < (130 if FAULT in ("slow", "notick") else 85), "iOS's vsync notice stopped")
    check((0.75 if FAULT in ("slow", "anywhere") else 0.9) < share < 1.06, "the rate of iOS's vsync notice")
    excess.sort()
    middle, most = excess[len(excess) // 2], excess[int(len(excess) * 0.9)]
    late = counter("late") / len(completed)
    print(f"late {late:.2f}; from the vsync to completed: middle {middle / 1000:.2f} ms, nine of ten under {most / 1000:.2f} ms")
    if FAULT == "anywhere":
        print(f"{trap['come']} vsyncs at an instruction of ours")
        check(trap["come"] > SECONDS * 10, "too few of them")
    if SLEEPS or FAULT == "empty" and "waking" in symbols:
        print(f"dark {light['dark']} times, light {light['lit']} times")
        check(light["dark"] >= 5 and light["lit"] == light["dark"] and word(symbols["wanted"]), "how often it was dark and light")
    elif "waking" in symbols:
        check(not light["dark"] and not light["lit"], "the light was switched without an empty swap")
    if not NEW:
        print("RESULT: PASSED (an image from before step h1)")
        return
    broken = FAULT in ("noirq", "dies", "stuck", "nothing")
    check(("line OFF" in text) == broken, "whether the interrupt was given up")
    if RULE == "vsync" and FAULT not in ("noirq", "dies", "stuck", "nothing", "slow", "lost", "anywhere"):
        check(middle < 500 and most < 1000, "pictures aren't completed right after the vsync")
        check(counter("fallbacks") <= len(completed) * 0.02, "the timer had to step in")
    if RULE == "compare" and FAULT in (None, "latelatch", "burst"):
        rules = {m[0]: tuple(map(int, m[1:])) for m in re.findall(r"rule (timer|vsync): (\d+) pictures; .*?vsync (\d+), from there to completed (\d+)", text)}
        check(set(rules) == {"timer", "vsync"} and sum(r[0] for r in rules.values()) >= len(completed) * 0.9, "the numbers for both rules")
        own = sum(r[0] * r[2] for r in rules.values()) / sum(r[0] for r in rules.values())
        model = sum(excess) / len(excess)
        check(abs(own - model) < 0.1 * model + 50, f"the log says {own:.0f} us from the vsync to completed, the model {model:.0f}")
        check(rules["vsync"][2] < 1500 < rules["timer"][2] or OFFSET is None, "the two rules don't differ")
    if DIRECT:
        off = "direct: OFF" in text
        check(off == (FAULT in ("deadunits", "alreadyon", "noclock", "unitfault", "keeps")), "whether showing directly was given up")
        check(not hardware["stalled"], "the screen still waits after a fault")
        shown, refused = counter("directs"), counter("refused")
        fits = [s_ for s_ in surfaces if surfaces.index(s_) % 2 == 0 or FAULT not in ("oddrows", "offpage", "outside", "noprepare")]
        print(f"{shown} shown directly, {refused} refused; the units went on at {hardware['on'] / 1000:.0f} ms")
        if FAULT not in ("deadunits", "alreadyon", "noclock", "noprepare", "keeps", "unitfault", "noirq", "stuck", "dies", "nothing"):  # the last four: only with the interrupt
            possible = sum(s_ in fits for s_ in drawn_in) * (0.5 if RULE == "turns" else 1)
            check(shown > possible * (0.6 if RULE == "turns" else 0.9) - 10, f"only {shown} pictures of about {possible:.0f} are shown directly")
        check((refused > 0) == (FAULT in ("oddrows", "offpage", "outside", "noprepare", "keeps")), "refused surfaces")
        check(sum(s_.held for s_ in surfaces) <= 1 and all(s_.held == s_.retained for s_ in surfaces), "memory that we never let go")
        if RULE == "turns" and FAULT in (None, "latelatch", "burst", "empty"):
            took = {m[0]: int(m[1]) for m in re.findall(r"rule (copy|direct): .*? prepared, us each (\d+)", text)}
            check(set(took) == {"copy", "direct"} and 3000 < took["copy"] < 6000 and took["direct"] < 1500, f"the numbers for both ways: {took}")
    print("RESULT: PASSED")


try:
    main()
except UcError as error:
    print("".join(log)[-3000:])
    print(f"RESULT: FAILED: {error} at {uc.reg_read(arm.UC_ARM_REG_PC):#x}, called from {uc.reg_read(arm.UC_ARM_REG_LR):#x}")
    sys.exit(1)
