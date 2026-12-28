"""Run the button thread of a finished image (xnu/buttons.c) on a model of the power chip's keypad, power key and pins.

    uv run --with unicorn probe/emulate_buttons.py FOLDER [--fault=NAME]

FOLDER is the one xnu/build.py makes next to the image. The model follows Linux's drivers (docs/NOTES.md, "Buttons: reading"): the keypad looks
every 32 ms, needs a state twice 15 ms apart, keeps the newest and the older one with a counter in gray code, and gives them only in read mode, two
cycles of 32 kHz after it was asked for, one row per read. How it behaves beyond that is a guess: the counter goes back to 0 when read mode ends.
Any write to a register or value that isn't on the list fails the test, and so does a setup in another order than Linux's.

Faults that the code has to live with: mute (every 50th transfer gets no answer), delayed (the thread sleeps 60 ms at a time), slowkey (the bootloader left a long
delay), poweroff (the reset setting is missing: the register must stay as it is). Faults of the model that have to be noticed: swapped, inverted, wrongline, deadpin.
"""
import struct
import subprocess
import sys
from pathlib import Path

from unicorn import UC_ARCH_ARM, UC_HOOK_CODE, UC_HOOK_MEM_WRITE, UC_MODE_THUMB, Uc
from unicorn import arm_const as arm

FOLDER = Path(sys.argv[1])
FAULT = next((a.split("=")[1] for a in sys.argv[2:] if a.startswith("--fault=")), None)
assert FAULT in (None, "mute", "delayed", "slowkey", "poweroff", "swapped", "inverted", "wrongline", "deadpin")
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
END = at + 1000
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
    if reg == 0x148:
        return registers[reg] | (0, 1, 3, 2)[min(keys.counter, 3)]
    if reg in (0x14B, 0x14C):
        check(keys.reading and time - keys.asked >= 61, "keypad data read too early")
        value = (keys.newest if reg == 0x14B else keys.older) if keys.row % 5 == 0 else 0xFF
        keys.row += 1
        return value
    if reg == 0x1C3:
        check(registers[0x1C0] == 6, "another block of lines")
        settled = power_since[0] if time - power_since[1] >= 15625 else 1 - power_since[0] if power_since[1] else 0
        return (settled | held["bounce"]) << (2 if FAULT == "wrongline" else 3)
    check(reg in registers, f"read of register {reg:#x}")
    return registers[reg]


def write(reg, value):
    writes.append((reg, value))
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
        check(reg == 0x1C0 and value == 6, f"write of {value:#x} to register {reg:#x}")
    registers[reg] = value


def command(uc, access, address, length, value, data):
    global transfers
    check(address == SSBI and length == 4, f"write to {address:#x}")
    transfers += 1
    advance(3)
    if FAULT == "mute" and transfers % 50 == 0:
        uc.mem_write(SSBI + 4, bytes(4))
        return
    reg = value >> 8 & 0x7FFF
    if value & 1 << 24:
        answer = read(reg)
    else:
        write(reg, value & 0xFF)
        answer = value & 0xFF
    uc.mem_write(SSBI + 4, struct.pack("<I", 1 << 27 | answer))


uc.hook_add(UC_HOOK_MEM_WRITE, command, begin=SSBI, end=SSBI + 0xFFF)


# ---- the kernel ----
over = []


def text(at_):
    return bytes(uc.mem_read(at_, 200)).split(b"\0")[0].decode()


def sleep(a):
    advance(a[0] * 1000 if FAULT != "delayed" else 60000)
    if time > END * 1000:
        over.append(1)
        uc.emu_stop()
    return 0


def start_thread(a):
    threads.append(a[0])
    uc.mem_write(a[2], struct.pack("<I", 0x88000000))
    return 0


STAND_INS = {SLEEP: sleep, DELAY: lambda a: advance(a[0]), THREAD: start_thread,
             symbols["put"] & ~1: lambda a: log.append(text(a[0])), symbols["put_number"] & ~1: lambda a: log.append(str(a[0])),
             symbols["put_hex"] & ~1: lambda a: log.append(f"{a[0]:08x}"), symbols["dgt"] & ~1: lambda a: int(time * 6.75)}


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
call(threads[0], 0, 0)
check(over, "the thread ended")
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
