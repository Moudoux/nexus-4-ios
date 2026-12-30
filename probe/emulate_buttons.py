"""Run the button thread of a finished image (xnu/buttons.c) on a model of the power chip's keypad, power key and pins.

    uv run --with unicorn probe/emulate_buttons.py FOLDER [--fault=NAME]

FOLDER is the one xnu/build.py makes next to the image. The model follows Linux's drivers (docs/NOTES.md, "Buttons: reading"): the keypad looks
every 32 ms, needs a state twice 15 ms apart, keeps the newest and the older one with a counter in gray code, and gives them only in read mode, two
cycles of 32 kHz after it was asked for, one row per read. How it behaves beyond that is a guess: the counter goes back to 0 when read mode ends.
Any write to a register or value that isn't on the list fails the test, and so does a setup in another order than Linux's.

Faults that the code has to live with: mute (every 50th transfer gets no answer), delayed (the thread sleeps 60 ms at a time), slowkey (the bootloader left a long
delay), poweroff (the reset setting is missing: the register must stay as it is). Faults of the model that have to be noticed: swapped, inverted, wrongline, deadpin.

Images from bat1 on also have xnu/battery.c in it: the same thread measures the battery, a second one tells iOS. Both run here in turns, each until it
sleeps. --battery goes on for 200 s with a battery that is used, charged, unplugged and nearly empty; the level has to be the one of LG's table, taken from the
kernel's source. Only the buttons' thread may use the chip, only the other one may call iOS, and AtCriticalLevel or AtWarnLevel fail the test.
Its faults: mute, delayed, stuckvoltage and stuckcurrent (no result for 20 s), nonsense (the references are the same for 20 s), noservice, noattach, noparent,
slowios (iOS takes 300 ms each time), torn (iOS's thread comes in between), silent (the current converter's control never answers).
To be noticed: reversed (current the other way round), wrongchannel (1.25 V instead of the battery), nocable, loose (25 % wrong resistance).
How long the converters take and that a finished one stays finished until the next start is a guess.
"""
import random
import re
import struct
import subprocess
import sys
from pathlib import Path

from unicorn import UC_ARCH_ARM, UC_HOOK_CODE, UC_HOOK_MEM_WRITE, UC_MODE_THUMB, Uc
from unicorn import arm_const as arm

FOLDER = Path(sys.argv[1])
FAULT = next((a.split("=")[1] for a in sys.argv[2:] if a.startswith("--fault=")), None)
assert FAULT in (None, "mute", "delayed", "slowkey", "poweroff", "swapped", "inverted", "wrongline", "deadpin", "stuckvoltage", "stuckcurrent", "nonsense", "noservice",
                 "noattach", "noparent", "slowios", "torn", "silent", "reversed", "wrongchannel", "nocable", "loose")
LONG = "--battery" in sys.argv
VIRT, PHYS, SSBI, STACK, RETURN = 0x80000000, 0xB0000000, 0x00500000, 0x8F000000, 0x8FF00000
SLEEP, DELAY, THREAD = 0x80328FD0, 0x80329110, 0x80042C14
R = [getattr(arm, f"UC_ARM_REG_R{i}") for i in range(4)]
COLUMN, ROW = [0x85, 0x90, 0xA4, 0xB0, 0xC0, 0xD0], [0x85, 0x9A, 0xAA, 0xBC, 0xC4, 0xD0]

uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
uc.mem_map(VIRT, 0x10000000)
uc.mem_map(SSBI, 0x1000)
raw = (FOLDER / "image.bin").read_bytes()
magic, size, base, *_ = struct.unpack_from("<4sII", raw, 0x80240000 - 0x80208000)
assert magic == b"XNU5"
uc.mem_write(base - PHYS + VIRT, raw[0x80240000 - 0x80208000 + 64:][:size])
symbols = {f[7]: int(f[1], 16) for line in subprocess.run(
    ["arm-none-eabi-readelf", "-sW", FOLDER / "shim.elf"], capture_output=True, text=True, check=True).stdout.splitlines()
    if len(f := line.split()) == 8 and f[0][:-1].isdigit() and f[6] != "UND"}
uc.mem_write(symbols["ssbi"], struct.pack("<I", SSBI))
BATTERY = "battery_step" in symbols
assert BATTERY or not LONG, "this image doesn't read the battery"

log, writes, threads = [], [], []
time = 0.0  # us


def check(good, what):
    if not good:
        print("".join(log)[-3000:])
        print(f"RESULT: FAILED: {what}, at {time / 1000:.2f} ms")
        sys.exit(1)


# ---- what the user does: (ms, button, down) ----
script, at = [], 400
for name in ("power", "up", "down"):
    for length in (60, 90, 150, 400, 900):  # five short presses each
        script += [(at, name, 1), (at + length, name, 0)]
        at += length + 250
script += [(at, "up", 1), (at + 100, "down", 1), (at + 300, "up", 0), (at + 400, "down", 0)]  # both, one after the other
at += 700
script += [(at, "power", 1), (at + 100, "down", 1), (at + 250, "power", 0), (at + 400, "down", 0)]
END = 200000 if LONG else at + 1000
bounces = [s for s in script if s[1] == "power" and not s[2]]
EXPECTED = {n: sum(1 for s in script if s[1] == n and s[2]) for n in ("power", "up", "down")}
# Behind every power press what run m5-j-1 had once: 18 ms later 9 ms more. The model's chip lets that through, as the real one did.
script = sorted(script + [(at + after, "bounce", down) for at, _, _ in bounces for after, down in ((18, 1), (27, 0))])
held = {"power": 0, "up": 0, "down": 0, "bounce": 0}


# ---- the power chip ----
class Keypad:
    on = reading = 0
    newest = older = 0x1F
    counter = 0      # events since the last reading
    seen, since, look = 0x1F, 0.0, 0.0
    asked = 0.0
    row = 0


keys = Keypad()
registers = {0x01C: 0xF8, 0x01E: 0x01, 0x01F: 0x0B, 0x10A: 0x05, 0x148: 0x00, 0x149: 0x00, 0x1C0: 0x00}
# ---- the battery and the two converters ----
board = subprocess.run(["git", "-C", Path(__file__).parent.parent / "reference/mako-kernel", "show", "HEAD:arch/arm/mach-msm/lge/mako/board-mako-pmic.c"],
                       capture_output=True, text=True, check=True).stdout
board = board[board.index("batt_2100_pc_temp_ocv = {"):]
PERCENT = [int(n) for n in re.search(r"\.percent = \{([^}]*)\}", board)[1].split(",")]
OCV = [int(row.split(",")[2]) for row in re.findall(r"\{(\d+, \d+, \d+, \d+, \d+)\}", board)[:len(PERCENT)]]  # at 25 degrees
assert len(OCV) == 29 and OCV[0] == 4327 and OCV[-1] == 3000


def level_at(mv):
    for (high, a), (low, b) in zip(zip(PERCENT, OCV), zip(PERCENT[1:], OCV[1:])):
        if mv >= b:
            return low + (high - low) * min(1, (mv - b) / (a - b))
    return 0


# from second, mV at rest, mA into the battery, USB, the chip says fast charging; what iOS has to know at the end of it: plugged in, charging
PHASES = [(0, 3809, -500, 1, 0, (1, 0)), (50, 3809, 400, 1, 1, (1, 1)), (90, 3800, -800, 0, 0, (0, 0)),
          (125, 3895, 300, 1, 0, (1, 1)), (160, 3501, -300, 0, 0, (0, 0))]
chance = random.Random(1)


def phase():
    return next(p for p in reversed(PHASES) if time >= p[0] * 1e6)


def volts_code(volts):  # a converter that is a little off, as a real one
    return round(0x6000 + 150 + volts / 97.656e-6 * 1.012)


def current_code(microvolts):
    return round(0xC000 - 1010 + microvolts / 5.42535 * 0.97)


class Converter:
    def __init__(self, first, last, control, takes):
        self.registers = {n: 0 for n in range(first, last + 1)}
        self.control, self.takes = control, takes
        self.done = self.code = None

    def sample(self):
        noise = chance.gauss(0, 100)
        _, rest, ma, *_ = phase()
        broken = 20e6 <= time < 40e6
        if self.control == 0x197:
            check((self.registers[0x19A], self.registers[0x199], self.registers[0x19B]) == (0xA0, 0xA0, 0x96), "the voltage converter isn't set up")
            channel = self.registers[0x198]
            check(channel in (0x10, 0xC0, 0xD0), f"voltage channel {channel:#x}")
            if FAULT == "stuckvoltage" and broken:
                return None
            if channel == 0x10 and FAULT != "wrongchannel":
                resistance = 0.219 * (3 if FAULT == "loose" else 1)
                return volts_code((rest + (ma + noise) * resistance) / 3000)
            return volts_code(0.625 if channel == 0xC0 or FAULT == "nonsense" and broken else 1.25)
        what = tuple(self.registers[n] for n in (0x193, 0x194, 0x192))
        check(what in ((0xE3, 0x40, 0x1B), (0xE3, 0x80, 0x1B), (0xA3, 0x10, 0x1A)), f"the current converter is set to {what}")
        if FAULT == "stuckcurrent" and broken:
            return None
        return current_code({0x40: 0, 0x80: 25000, 0x10: (ma + noise) * 10 * (-1 if FAULT == "reversed" else 1)}[what[1]])

    def write(self, reg, value):
        if reg != self.control:
            check(reg in ((0x198, 0x199, 0x19A, 0x19B) if self.control == 0x197 else (0x192, 0x193, 0x194)), f"write of {value:#x} to register {reg:#x}")
            check(not self.registers[self.control] & 0x80, "a converter is set up while it measures")
        elif value & 0x80:
            check(value == (0x81 if reg == 0x197 else 0x83) and self.registers[reg] == value & 3 and self.enabled >= 2, f"start with {value:#x}, enabled {self.enabled} times")
            self.code = self.sample()
            self.done = time + self.takes if self.code is not None else None
        else:
            check(value in ((0, 1) if reg == 0x197 else (0, 3)), f"write of {value:#x} to register {reg:#x}")
            self.enabled = self.enabled + 1 if value and value == self.registers[reg] else 1
            self.done = self.code = None
        self.registers[reg] = value

    def read(self, reg):
        ready = self.done is not None and time >= self.done
        if reg == self.control:
            return self.registers[reg] & ~0x80 | 0x40 if ready else self.registers[reg]
        high, low = (0x19C, 0x19D) if self.control == 0x197 else (0x195, 0x196)
        if reg in (high, low):
            check(ready, "a result is read before it is there")
            return self.code >> 8 if reg == high else self.code & 0xFF
        return self.registers[reg]


voltage, current = Converter(0x197, 0x19D, 0x197, 3000), Converter(0x190, 0x196, 0x190, 20000)
voltage.registers[0x19B] = 0x06
converters = {n: c for c in (voltage, current) for n in c.registers}
if BATTERY:
    registers[0x224] = 0x81


def battery_lines(block):
    _, _, _, usb, fast, _ = phase()
    if FAULT == "nocable":
        usb = 0
    return {1: 0x20 | usb << 7, 2: fast << 1, 5: 0}[block]


if FAULT == "slowkey":
    registers[0x01C] = 0xFD
if FAULT == "poweroff":
    registers[0x01C] = 0xF5
pins = {n: [0] * 6 for n in range(1, 45)}
power_since = [0, 0.0]
transfers = 0


def columns():
    ready = all(pins[n] == COLUMN for n in range(1, 6)) and pins[9] == ROW
    if not ready or FAULT == "deadpin":
        return 0x1F
    down, up = (2, 1) if FAULT == "swapped" else (1, 2)
    state = 0x1F & ~(down * held["down"] | up * held["up"])
    return state ^ 0x1F if FAULT == "inverted" else state


def advance(us):
    global time
    end = time + us
    while time < end:
        time = min(end, time + 1000)
        while script and script[0][0] * 1000 <= time:
            _, name, down = script.pop(0)
            held[name] = down
        if held["power"] != power_since[0]:
            power_since[:] = [held["power"], time]
        if keys.on and not keys.reading and time >= keys.look:  # debounce: seen twice, 15 ms apart; else a pause of 32 ms
            now = columns()
            if now == keys.newest:
                keys.seen, keys.look = now, time + 32000
            elif now != keys.seen:
                keys.seen, keys.look = now, time + 15000
            else:
                keys.older, keys.newest, keys.look = keys.newest, now, time + 32000
                keys.counter += 1


def read(reg):
    if BATTERY and reg in converters:
        return converters[reg].read(reg)
    if reg == 0x148:
        return registers[reg] | (0, 1, 3, 2)[min(keys.counter, 3)]
    if reg in (0x14B, 0x14C):
        check(keys.reading and time - keys.asked >= 61, "keypad data read too early")
        value = (keys.newest if reg == 0x14B else keys.older) if keys.row % 5 == 0 else 0xFF
        keys.row += 1
        return value
    if reg == 0x1C3:
        if BATTERY and registers[0x1C0] in (1, 2, 5):
            return battery_lines(registers[0x1C0])
        check(registers[0x1C0] == 6, "another block of lines")
        settled = power_since[0] if time - power_since[1] >= 15625 else 1 - power_since[0] if power_since[1] else 0
        return (settled | held["bounce"]) << (2 if FAULT == "wrongline" else 3)
    check(reg in registers, f"read of register {reg:#x}")
    return registers[reg]


def write(reg, value):
    writes.append((reg, value))
    if BATTERY and reg in converters:
        return converters[reg].write(reg, value)
    if reg == 0x01C:
        check(FAULT == "slowkey" and value == 0xF8, f"power key's register set to {value:#x}")
    elif reg == 0x148:
        check(value in (0, 0x80), f"keypad control {value:#x}")
        if value:
            check(registers[0x149] == 0xAC, "keypad on before its times are set")
            check(pins[9] == ROW and all(pins[n] == COLUMN for n in range(1, 6)), "keypad on before its pins are set")
            keys.on, keys.look = 1, time
        else:
            check(not any(r in range(0x148, 0x17C) for r, _ in writes[:-1]), "the keypad's control isn't written first")
    elif reg == 0x149:
        check(value & 0xFE == 0xAC, f"scan setting {value:#x}")
        if value & 1:
            check(keys.on, "reading while off")
            keys.reading, keys.asked, keys.row = 1, time, 0
        elif keys.reading:
            check(keys.row and keys.row % 5 == 0 or FAULT == "mute", f"{keys.row} rows read")
            keys.reading = keys.counter = 0
    elif 0x150 <= reg < 0x17C:
        pin, bank = reg - 0x150 + 1, value >> 4 & 7
        check(pin in (1, 2, 3, 4, 5, 9) and value & 0x80 and not keys.on, f"pin {pin} set to {value:#x}")
        pins[pin][bank] = value
        return
    else:
        check(reg == 0x1C0 and (value == 6 or BATTERY and value in (1, 2, 5)), f"write of {value:#x} to register {reg:#x}")
    registers[reg] = value


def command(uc, access, address, length, value, data):
    global transfers
    check(address == SSBI and length == 4, f"write to {address:#x}")
    check(running in (None, 0), "another thread uses the power chip")
    transfers += 1
    advance(3)
    if FAULT == "mute" and transfers % 50 == 0:
        uc.mem_write(SSBI + 4, bytes(4))
        return
    reg = value >> 8 & 0x7FFF
    if FAULT == "silent" and reg == 0x190 and value & 1 << 24:
        uc.mem_write(SSBI + 4, bytes(4))
        return
    if value & 1 << 24:
        answer = read(reg)
    else:
        write(reg, value & 0xFF)
        answer = value & 0xFF
    uc.mem_write(SSBI + 4, struct.pack("<I", 1 << 27 | answer))


uc.hook_add(UC_HOOK_MEM_WRITE, command, begin=SSBI, end=SSBI + 0xFFF)


# ---- the kernel ----


def text(at_):
    return bytes(uc.mem_read(at_, 200)).split(b"\0")[0].decode()


REGISTERS = [getattr(arm, f"UC_ARM_REG_R{i}") for i in range(4, 13)] + [arm.UC_ARM_REG_SP]
running = None      # number of the thread
parked = {}         # number: (when it goes on, where, its registers)
pause = None
slowest = 0.0       # us from waking to sleeping, of the buttons' thread
woken = 0.0


def sleep(a):
    """Ends the thread's turn; the loop below goes on with whoever wakes first."""
    global slowest
    ms = 60 if FAULT == "delayed" and running == 0 else a[0]
    if running == 0:
        slowest = max(slowest, time - woken)
    park(ms)
    return 0


def park(ms):
    parked[running] = (time + ms * 1000, uc.reg_read(arm.UC_ARM_REG_LR), [uc.reg_read(r) for r in REGISTERS])
    uc.emu_stop()


def start_thread(a):
    threads.append(a[0])
    number = len(threads) - 1
    stack = STACK - 0x10000 * (number + 1)
    parked[number] = (time, a[0] | 1, [0] * 9 + [stack])
    uc.mem_write(a[2], struct.pack("<I", 0x88000000 + number))
    return 0


# ---- iOS's battery service ----
SOURCE, PARENT = 0x88100000, 0x88200000
source, told, service = {}, [], []


def ios(name):
    def called(a):
        check(running == 1, f"{name} from thread {running}")
        if name == "new":
            check("new" not in service, "a second service")
            service.append(name)
            return 0 if FAULT == "noservice" else SOURCE
        check(a[0] == SOURCE, f"{name} of {a[0]:#x}")
        if name == "attach":
            check(a[1] == PARENT and source.get("installed") == 1, "attached to something else, or before it has values")
            service.append(name)
            return 0 if FAULT == "noattach" else 1
        if name == "register":
            check(service == ["new", "attach"], "registered before it is attached")
            service.append(name)
        elif name == "update":
            check(service == ["new", "attach", "register"], "an update without a service")
            told.append((time / 1e6, dict(source)))
            if FAULT == "slowios":
                park(300)
        else:
            source[name] = a[1] - (1 << 32) if a[1] >> 31 else a[1]
        return 0
    return called


def forbidden(a):
    check(False, "the critical or warning level is set")


IOS = {0x8034AA8C: "new", 0x8034AD6C: "update", 0x8034AE60: "external", 0x8034AEBC: "can", 0x8034AF18: "installed", 0x8034AF74: "charging", 0x8034B088: "capacity",
       0x8034B0DC: "most", 0x8034B130: "time", 0x8034B188: "ma", 0x8034B1E0: "mv", 0x803326DC: "attach", 0x80333000: "register"}
STAND_INS = {SLEEP: sleep, DELAY: lambda a: advance(a[0]), THREAD: start_thread,
             symbols["put"] & ~1: lambda a: log.append(text(a[0])), symbols["put_number"] & ~1: lambda a: log.append(str(a[0])),
             symbols["put_hex"] & ~1: lambda a: log.append(f"{a[0]:08x}"), symbols["dgt"] & ~1: lambda a: int(time * 6.75)}


STAND_INS |= {address: ios(name) for address, name in IOS.items()} | {0x8034AFD0: forbidden, 0x8034B02C: forbidden}


def stand_in(uc, address, length, data):
    result = STAND_INS[address]([uc.reg_read(r) for r in R])
    for i, register in enumerate(R):
        uc.reg_write(register, 0xDEAD0000 + i)
    uc.reg_write(R[0], (result or 0) & 0xFFFFFFFF)
    uc.reg_write(arm.UC_ARM_REG_PC, uc.reg_read(arm.UC_ARM_REG_LR))


for address in STAND_INS:
    uc.hook_add(UC_HOOK_CODE, stand_in, begin=address, end=address)


def call(function, *arguments):
    uc.reg_write(arm.UC_ARM_REG_SP, STACK)
    for register, value in zip(R, arguments):
        uc.reg_write(register, value)
    uc.reg_write(arm.UC_ARM_REG_LR, RETURN | 1)
    uc.emu_start(function | 1, RETURN)


call(symbols["buttons_start"])
call(symbols["buttons_start"])
check(len(threads) == 1, f"{len(threads)} threads")
if BATTERY and FAULT != "noparent":
    call(symbols["battery_parent_is"], PARENT)
    call(symbols["battery_parent_is"], 0x1234)  # only the first counts
while parked and time < END * 1000:
    running = min(parked, key=lambda n: parked[n][0])
    when, where, kept = parked.pop(running)
    advance(max(0, when - time))
    if running == 0:
        woken = time
    for register, value in zip(REGISTERS, kept):
        uc.reg_write(register, value)
    for register in R:
        uc.reg_write(register, 0)
    uc.reg_write(arm.UC_ARM_REG_LR, RETURN | 1)
    between = FAULT == "torn" and running == 1 and 60e6 < time < 80e6
    if between:
        seen = len(told)
        number = struct.unpack("<I", uc.mem_read(symbols["changing"], 4))[0]
        uc.mem_write(symbols["changing"], struct.pack("<I", number | 1))
    uc.emu_start(where | 1, RETURN)
    if between:
        check(len(told) == seen, "iOS is told while the values change")
        uc.mem_write(symbols["changing"], struct.pack("<I", number))
    check(running in parked or running == 1, "the buttons' thread ended")
running = None
check(time >= END * 1000, "the threads ended")
check(len(threads) == (2 if BATTERY and FAULT != "silent" else 1), f"{len(threads)} threads")
call(symbols["buttons_report"])

counts = {n: [sum(f"button: {name} {way} " in line for line in "".join(log).splitlines()) for way in ("down", "up")]
          for n, name in (("power", "power"), ("up", "volume up"), ("down", "volume down"))}
check(all(counts[n] == [EXPECTED[n]] * 2 for n in EXPECTED), f"presses {counts}, made {EXPECTED}")
state = STACK + 0x2000
call(symbols["buttons_give"], state)
fields = bytes(uc.mem_read(state, 8 + 6 * 5 + 2 + 8 + 16))  # struct touch_state
changes = struct.unpack_from("<I", fields, 44)[0]
history = [fields[48 + n % 16] for n in range(changes - 16, changes)]
check(changes == 2 * sum(EXPECTED.values()) and history[-8:] == [2, 6, 4, 0, 1, 5, 4, 0], f"what touchd gets: {changes} changes, the last {history}")
check(not any(r in (0x01E, 0x01F, 0x10A) for r, _ in writes), "a reset register written")
check(registers[0x01C] == (0xF5 if FAULT == "poweroff" else 0xF8), f"power key's register {registers[0x01C]:#x}")

if LONG:
    lines = "".join(log).splitlines()
    print("\n".join(l for l in lines if "battery" in l))
    if FAULT in ("noservice", "noattach", "noparent", "silent"):
        check(not told, "iOS is told without a service")
        check(FAULT == "noparent" or any(w in l for l in lines for w in ("NO SERVICE", "ATTACHED", "LEFT ALONE")), "nothing in the log about it")
    else:
        check(told and told[0][0] > 3, "iOS is told too early or never")
        for n, (start, rest, ma, usb, fast, wanted) in enumerate(PHASES):
            end = PHASES[n + 1][0] if n + 1 < len(PHASES) else END / 1000
            at_end = [v for t, v in told if t < end][-1]
            check(abs(at_end["capacity"] - level_at(rest)) <= 2, f"{at_end['capacity']} % at {end} s, the battery has {level_at(rest):.1f}")
            check((at_end["external"], at_end["charging"]) == wanted and at_end["can"] == wanted[0], f"at {end} s iOS knows {at_end}, right is {wanted}")
            if n and wanted != PHASES[n - 1][5]:
                first = next(t for t, v in told if t > start and (v["external"], v["charging"]) == wanted)
                check(first - start < (8 if FAULT not in ("mute", "delayed") else 25), f"the change at {start} s takes {first - start:.1f} s")
        check(all(v["most"] == 100 and v["installed"] == 1 and v["time"] == 0 and 0 <= v["capacity"] <= 100 for _, v in told), "a fixed value is wrong")
        check(all(abs(v["mv"] - 3700) < 400 and abs(v["ma"]) < 1500 for _, v in told), "voltage or current is far off")
        steady = [v["capacity"] for t, v in told if 35 < t < 50]
        check(len(set(steady)) <= 2, f"the level jumps: {steady}")
        check(len(told) < 120, f"iOS is told {len(told)} times")
        print(f"iOS told {len(told)} times, first at {told[0][0]:.1f} s with {told[0][1]['capacity']} %: " + ", ".join(f"{t:.0f} s {v['capacity']} %" for t, v in told))
    if FAULT != "silent":  # without an answer a transfer takes 1 ms, and then the step is over
        step = int(re.findall(r"longest step (\d+) us", "".join(log))[-1])
        check(step < (1100 if FAULT == "mute" else 40), f"the battery's longest step takes {step} us")
if BATTERY and FAULT in ("stuckvoltage", "stuckcurrent", "nonsense"):
    where = "not believed " if FAULT == "nonsense" else "no result "
    check(int(re.search(where + r"(\d+)", "".join(log))[1]) >= 5, "the fault isn't in the report")
if BATTERY:
    print(f"longest round of the buttons' thread: {slowest:.0f} us")

# ---- the swipe from the bottom edge ----
trace = next(v for n, v in symbols.items() if n.split(".")[0] == "trace_edge")
before = len(log)


def finger(down, x, y):
    global time
    uc.mem_write(STACK + 0x1000, struct.pack("<IIHHH", 0, down, down, x, y) + bytes(24))
    call(trace, STACK + 0x1000)
    time += 8000


for swipe in ([(700, 2540 - 40 * i) for i in range(20)], [(100, 2300), (100, 2290)], [(700, 1000 + 80 * i) for i in range(19)]):
    for x, y in swipe:
        finger(1, x, y)
    finger(0, *swipe[-1])
found = "".join(log[before:]).splitlines()
check(len(found) == 2 and "700,2540,0 700,2500,8 " in found[0] and found[0].endswith("700,2180,72 ...")
      and found[1].endswith("100,2300,0 100,2290,8 up"), f"the trace of the swipes: {found}")

print("".join(log))
print(f"RESULT: PASSED: {sum(EXPECTED.values())} presses, {transfers} transfers in {END} ms")
