"""Run the light's thread of a finished image (xnu/light.c, xnu/i2c.c) on a model of Qualcomm's I2C controller and the LM3530.

    uv run --with unicorn probe/emulate_light.py FOLDER [--fault=NAME]
    uv run --with unicorn probe/emulate_light.py FOLDER --touch      (a trace of the touch thread's accesses instead, to compare two images)

FOLDER is the one xnu/build.py makes next to the image. The controller follows Linux's i2c-qup.c and the chip TI's data sheet (docs/NOTES.md,
"Power button, light and display sleep"); it is a guess that both have no other ways. Any access to a register, pin or clock that isn't on the list
fails, and so does writing anything to the chip but its setup register, with 0 or the bootloader's value.

Faults that the code has to live with: nack (every 7th transfer isn't answered), deaf (no answer for 300 ms around every change), halfway (dark is taken, but
reading it back fails for 200 ms), lost (every 3rd write is answered but not taken), stuckbit (a bit that always reads 1), delayed (the thread sleeps 60 ms at a time),
gone (no answer at all: hands off), alreadyoff (the bootloader left it off: hands off), dim (brightness 0: hands off).
Faults of the model that have to be noticed: wrongaddress, staysdark (light isn't taken), staysbright (dark isn't).
"""
import struct
import subprocess
import sys
from pathlib import Path

from unicorn import UC_ARCH_ARM, UC_HOOK_CODE, UC_MODE_THUMB, Uc
from unicorn import arm_const as arm

FOLDER = Path(sys.argv[1])
FAULT = next((a.split("=")[1] for a in sys.argv[2:] if a.startswith("--fault=")), None)
TOUCH = "--touch" in sys.argv
HANDS_OFF = FAULT in ("gone", "alreadyoff", "dim")
assert FAULT in (None, "nack", "deaf", "halfway", "lost", "stuckbit", "delayed", "gone", "alreadyoff", "dim", "wrongaddress", "staysdark", "staysbright")
VIRT, PHYS, STACK, RETURN = 0x80000000, 0xB0000000, 0x8F000000, 0x8FF00000
CLOCKS, TLMM, SSBI = 0x00900000, 0x00800000, 0x00500000
R = [getattr(arm, f"UC_ARM_REG_R{i}") for i in range(4)]
ALL = [getattr(arm, f"UC_ARM_REG_R{i}") for i in range(13)] + [arm.UC_ARM_REG_SP, arm.UC_ARM_REG_LR, arm.UC_ARM_REG_CPSR]
BYTE = 9 / 0.384  # us on the bus
SETUP, BRIGHTNESS = 0x15, 0x30  # what a bootloader could leave; not Linux's values on purpose

uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
uc.mem_map(VIRT, 0x10000000)
raw = (FOLDER / "image.bin").read_bytes()
magic, size, base, *_ = struct.unpack_from("<4sII", raw, 0x80240000 - 0x80208000)
assert magic == b"XNU5"
uc.mem_write(base - PHYS + VIRT, raw[0x80240000 - 0x80208000 + 64:][:size])
symbols = {f[7]: int(f[1], 16) for line in subprocess.run(
    ["arm-none-eabi-readelf", "-sW", FOLDER / "shim.elf"], capture_output=True, text=True, check=True).stdout.splitlines()
    if len(f := line.split()) == 8 and f[0][:-1].isdigit() and f[6] != "UND"}
log, trace, threads = [], [], []
time = 0.0  # us


def check(good, what):
    if not good:
        print("".join(log)[-3000:])
        print(f"RESULT: FAILED: {what}, at {time / 1000:.2f} ms")
        sys.exit(1)


# ---- the devices ----
class Light:
    registers = {0x10: SETUP & ~1 if FAULT == "alreadyoff" else SETUP, 0xA0: 0 if FAULT == "dim" else BRIGHTNESS}
    address = 0x36 if FAULT == "wrongaddress" else 0x38
    transfers = writes = 0
    changes = []  # (ms, lit)

    def answers(self):
        self.transfers += 1
        if FAULT == "deaf" and any(0 <= time / 1000 - at < 300 for at, _ in EVENTS):
            return False
        return not (FAULT == "gone" or FAULT == "nack" and self.transfers % 7 == 0)

    def read(self, reg):
        check(reg in self.registers, f"the light's register {reg:#x} is read")
        if FAULT == "halfway" and not self.registers[0x10] & 1 and time / 1000 - self.changes[-1][0] < 200:
            return None
        return self.registers[reg] | (0x40 if FAULT == "stuckbit" and reg == 0x10 else 0)

    def write(self, reg, value):
        wanted = SETUP | (0x40 if FAULT == "stuckbit" else 0)
        check(reg == 0x10 and value in (0, wanted) and not HANDS_OFF, f"{value:#x} is written to the light's register {reg:#x}")
        self.writes += 1
        if FAULT == "lost" and self.writes % 3 == 0 or FAULT == "staysdark" and value or FAULT == "staysbright" and not value:
            return
        if (value ^ self.registers[reg]) & 1:
            self.changes.append((time / 1000, value & 1))
        self.registers[reg] = value & ~0x40


class Touch:
    """Enough of RMI4: the two functions that touch.c looks for, and one finger that comes and goes."""
    address = 0x20

    def answers(self):
        return True

    def read(self, reg):
        table = {0xE9: (0, 0, 0x30, 0x10, 0, 0x01), 0xE3: (0, 0, 0x40, 0x13, 0, 0x11)}
        for at, entry in table.items():
            if at <= reg < at + 6:
                return entry[reg - at]
        finger = int(time / 50000) % 2
        return {0x11: 0, 0x14: 4, 0x13: 0, 0x15: 0, 0x16: finger, 0x18: 0x20, 0x19: 0x30, 0x1A: 0x21, 0x46: 0, 0x47: 6, 0x48: 0, 0x49: 10}.get(reg, 0)

    def write(self, reg, value):
        pass


class Controller:
    """Qualcomm's QUP with 16 bits per entry, two entries in a word."""

    def __init__(self, name, number, pins, chip):
        self.name, self.clock, self.pins, self.chip = name, 0x29C0 + 0x20 * (number - 1), pins, chip
        self.state, self.out, self.come, self.error, self.done = 0, [], [], 0, 0.0
        self.registers = {}

    def ready(self):
        clock = clocks.get(self.clock + 12, 0)
        return (clocks.get(self.clock, 0) >> 4 & 1 and clocks.get(self.clock + 8) == 0x100FB and clock & 0xFF0FFF == 0xFC0000 | 0xB00 | 0x5B
                and all(pins.get(p) == 0xC4 for p in self.pins) and gsbis.get(self.name) == 0x20)

    def run(self):
        self.done, at, self.come, self.error = time, 0, [], 0
        entries, self.out = self.out, []
        reg = None
        while at < len(entries):
            tag, value = entries[at] >> 8, entries[at] & 0xFF
            at += 1
            self.done += BYTE
            if tag == 1:
                if value >> 1 != self.chip.address or not self.chip.answers():
                    self.error = 1 << 3  # no acknowledge
                    return
            elif tag in (2, 3):
                if reg is None:
                    reg = value
                else:
                    self.chip.write(reg, value)
                    reg += 1
            elif tag == 4:
                check(value == self.registers.get(0x208), "another number of bytes is expected")
                self.done += BYTE * (value - 1)
                for i in range(value):
                    byte = self.chip.read(reg + i)
                    if byte is None:
                        self.error = 1 << 3
                        return
                    self.come.append(byte)
            else:
                check(not entries[at - 1], f"entry {entries[at - 1]:#x}")

    def read(self, offset):
        busy = time < self.done
        if offset == 4:
            return self.state | 4 | 0x10
        if offset == 0x18:
            return (1 << 4 if busy or self.out else 0) | (1 << 5 if self.come and not busy else 0)
        if offset == 0x404:
            return (1 << 8 if busy else 0) | (0 if busy else self.error)
        if offset == 0x1C:
            return 0
        if offset == 0x218:
            check(self.come and not busy, "reading from an empty FIFO")
            word = self.come.pop(0)
            return word | (self.come.pop(0) << 16 if self.come else 0)
        check(False, f"{self.name}: read of {offset:#x}")

    def write(self, offset, value):
        if offset == 0xC:
            self.state, self.out, self.come, self.error, self.done = 0, [], [], 0, 0.0
        elif offset == 4:
            self.state = value & 3
            if self.state == 1 and self.out:
                self.run()
        elif offset == 0x110:
            check(self.state == 3, "the FIFO is filled while it runs")
            self.out += [value & 0xFFFF, value >> 16]
        else:
            check(offset in (0, 8, 0x18, 0x20, 0x208, 0x400, 0x404), f"{self.name}: {value:#x} to {offset:#x}")
            self.registers[offset] = value


clocks, pins, gsbis = {}, {}, {}
light, touch = Light(), Touch()
controllers = {0x12460000: Controller("GSBI1", 1, (20, 21), light), 0x16280000: Controller("GSBI3", 3, (8, 9), touch)}
ours = controllers[0x16280000 if TOUCH else 0x12460000]


def device(page, on_read, on_write):
    def reading(uc_, offset, size, data):
        value = on_read(offset) & 0xFFFFFFFF
        trace.append(f"r {page + offset:08x} {value:x}")
        return value

    def writing(uc_, offset, size, value, data):
        trace.append(f"w {page + offset:08x} {value:x}")
        on_write(offset, value)
    uc.mmio_map(page, 0x4000 if page in (CLOCKS, TLMM) else 0x1000, reading, None, writing, None)


def clock_write(offset, value):
    check(offset in (ours.clock, ours.clock + 8, ours.clock + 12), f"{value:#x} to the clocks' register {offset:#x}")
    clocks[offset] = value


def pin_read(offset):
    pin, what = (offset - 0x1000) // 16, offset % 16
    if TOUCH and what == 4 and pin == 6:
        return 0  # there is always something to read
    return check(False, f"pin {pin} is read") or 0


def pin_write(offset, value):
    pin, what = (offset - 0x1000) // 16, offset % 16
    check(pin in ours.pins and not what or TOUCH and pin == 33, f"{value:#x} to pin {pin}")
    pins[pin] = value


device(CLOCKS, lambda offset: clocks.get(offset, 0xA5 << 24 if offset == ours.clock + 12 else 0), clock_write)  # what we don't know has to stay
device(TLMM, pin_read, pin_write)
for page, controller in controllers.items():
    def set_gsbi(offset, value, c=controller):
        check(c is ours and not offset, f"{value:#x} to {c.name}")
        gsbis[c.name] = value

    def on_read(offset, c=controller):
        check(c is ours and c.ready(), f"{c.name}'s controller is read before its clock and pins are on")
        return c.read(offset)

    def on_write(offset, value, c=controller):
        check(c is ours and c.ready(), f"{c.name}'s controller is written before its clock and pins are on")
        c.write(offset, value)
    device(page, on_read, on_write)
    device(0x12440000 if controller.name == "GSBI1" else 0x16200000, lambda offset: check(False, "GSBI read"), set_gsbi)

if TOUCH:  # the power chip only says yes
    power = {}

    def power_write(offset, value):
        power["answer"] = (value & 0xFF) if not value >> 24 & 1 else power.get(value >> 8 & 0x7FFF, 0)
        if not value >> 24 & 1:
            power[value >> 8 & 0x7FFF] = value & 0xFF
    uc.mmio_map(SSBI, 0x1000, lambda *a: 1 << 27 | power.get("answer", 0), None, lambda u, offset, size, value, data: power_write(offset, value), None)

# ---- when iOS sleeps and wakes: (ms, light wanted) ----
EVENTS, at = [], 500
for length in (700, 1500, 900, 2500, 800):
    EVENTS += [(at, 0), (at + length, 1)]
    at += length + 1000
EVENTS += [(at, 0), (at + 3, 1), (at + 1000, 0)]  # changed its mind at once, and dark when the run ends
ENDS = at + 3000
SETTLED = {"deaf": 900, "halfway": 700, "delayed": 200, "nack": 200, "lost": 300}.get(FAULT, 30)

# ---- the kernel ----
stop = []


def text(at_):
    return bytes(uc.mem_read(at_, 200)).split(b"\0")[0].decode()


def pass_time(us):
    global time
    time += us


def start_thread(a):
    threads.append(a[0])
    uc.mem_write(a[2], struct.pack("<I", 0x88000000))
    return 0


SLEEP = 0x80328FD0
STAND_INS = {0x800C0BF4: lambda a: a[0], 0x80329110: lambda a: pass_time(a[0]), 0x80042C14: start_thread, SLEEP: None,
             symbols["put"] & ~1: lambda a: log.append(text(a[0])), symbols["put_number"] & ~1: lambda a: log.append(str(a[0])),
             symbols["put_hex"] & ~1: lambda a: log.append(f"{a[0]:08x}"), symbols["dgt"] & ~1: lambda a: int(time * 6.75)}
if TOUCH:
    STAND_INS |= {symbols["buttons_start"] & ~1: lambda a: 0, 0x802B3FA4: lambda a: 0}


def stand_in(uc_, address, length, data):
    a = [uc.reg_read(r) for r in R]
    if address == SLEEP:
        stop.append(a[0])
        uc.emu_stop()
        return
    result = STAND_INS[address](a)
    for i, register in enumerate(R):
        uc.reg_write(register, 0xDEAD0000 + i)
    uc.reg_write(R[0], (result or 0) & 0xFFFFFFFF)
    uc.reg_write(arm.UC_ARM_REG_PC, uc.reg_read(arm.UC_ARM_REG_LR))


for address in STAND_INS:
    uc.hook_add(UC_HOOK_CODE, stand_in, begin=address, end=address)


def call(function, *arguments):
    """Something that doesn't sleep, while the thread does."""
    saved = [uc.reg_read(r) for r in ALL]
    uc.reg_write(arm.UC_ARM_REG_SP, STACK - 0x10000)
    for register, value in zip(R, arguments):
        uc.reg_write(register, value)
    uc.reg_write(arm.UC_ARM_REG_LR, RETURN | 1)
    uc.emu_start(function | 1, RETURN)
    result = uc.reg_read(R[0])
    for register, value in zip(ALL, saved):
        uc.reg_write(register, value)
    return result


def run_thread(function, each_sleep, until):
    """Until the thread ends (True) or the time is up."""
    uc.reg_write(arm.UC_ARM_REG_SP, STACK)
    uc.reg_write(arm.UC_ARM_REG_LR, RETURN | 1)
    uc.reg_write(R[0], 0)
    uc.reg_write(R[1], 0)
    pc = function | 1
    while time < until * 1000:
        stop.clear()
        uc.emu_start(pc, RETURN)
        if not stop:
            return True
        pc = uc.reg_read(arm.UC_ARM_REG_LR)
        each_sleep(60 if FAULT == "delayed" else stop[0])
        for i, register in enumerate(R):
            uc.reg_write(register, 0xDEAD0000 + i)
    return False


if TOUCH:
    call(symbols["touch_start"])
    run_thread(threads[0], lambda ms: pass_time(ms * 1000), 1500)
    print("\n".join(trace))
    print("".join(log), file=sys.stderr)
    sys.exit(0)

state = STACK + 0x2000


def touches():
    """What give_touch would hand on of two fingers."""
    uc.mem_write(state, struct.pack("<II", 7, 2) + struct.pack("<3H", 1, 100, 200) * 2 + bytes(60))
    call(symbols["light_give"], state)
    return struct.unpack_from("<I", uc.mem_read(state, 8), 4)[0], sum(struct.unpack_from("<H", uc.mem_read(state + 8 + 6 * i, 2))[0] for i in range(5))


pending = list(EVENTS)
wanted, since = 1, 0
ended = False


def sleep(ms):
    global time, wanted, since, ended
    end = time + ms * 1000
    while time < end:
        upcoming = [end] + [at_ * 1000 for at_, _ in pending[:1]] + ([] if ended else [ENDS * 1000])
        time = max(time, min(upcoming))
        lit = light.registers[0x10] & 1
        if not HANDS_OFF and time / 1000 - since > SETTLED:
            check(lit == wanted, f"the light is {'on' if lit else 'off'} {time / 1000 - since:.0f} ms after iOS wanted it {'on' if wanted else 'off'}")
        if pending and pending[0][0] * 1000 <= time:
            since, wanted = pending.pop(0)
            call(symbols["light_want"], wanted)
            check(touches() == ((2, 2) if wanted else (0, 0)), "the fingers that iOS gets")
        if not ended and time >= ENDS * 1000:
            ended, since, wanted = True, ENDS, 1
            call(symbols["light_end"])
            call(symbols["light_end"])
            call(symbols["light_want"], 0)  # and nobody can turn it off any more
        if time >= end:
            break


call(symbols["light_start"])
call(symbols["light_start"])
check(len(threads) == 1, f"{len(threads)} threads")
finished = run_thread(threads[0], sleep, ENDS + 2000)
while pending:  # iOS goes on without the light's thread
    time = pending[0][0] * 1000.0
    call(symbols["light_want"], pending.pop(0)[1])
call(symbols["light_report"])
written = "".join(log)
check(finished == HANDS_OFF, "whether the thread ended")
if HANDS_OFF:
    check(not light.writes and "WON'T GO DARK" in written and "NOT OURS" in written, "the light wasn't left alone")
else:
    times = [sum(way == lit for _, way in light.changes) for lit in (0, 1)]
    check(times == [6, 6] or FAULT == "delayed" and times[0] == times[1] or times == [7, 7], f"dark {times[0]} times, light {times[1]} times")
    check(light.registers == {0x10: SETUP, 0xA0: BRIGHTNESS} or FAULT == "stuckbit" and light.registers[0x10] & ~0x40 == SETUP, f"what the run leaves: {light.registers}")
    # When an attempt at dark failed and iOS changes its mind, light is set again to be sure, which the chip doesn't notice.
    extra = (0, 1) if FAULT in ("nack", "deaf") else (0,)
    check(any(f"off {times[0]} times, on {times[1] + n} times" in written for n in extra) or FAULT in ("lost", "halfway"), "the numbers in the log")
print(written)
print(f"RESULT: PASSED: {light.transfers} transfers, {light.writes} writes")
