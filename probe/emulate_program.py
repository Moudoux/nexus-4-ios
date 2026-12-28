"""Run the GPU's test program for iOS (user/gputest.c), as finished by user/build.py --gpu, on the kernel part of a finished image.

    uv run --with unicorn probe/emulate_program.py FOLDER PROGRAM [--fault=NAME]

FOLDER is the one xnu/build.py --gpu makes next to the image. emulate_kernel.py runs the kernel part and emulate.py is the hardware;
here are stand-ins for what the program calls in iOS. So this finds mistakes in the program and shows that its checks notice the
faults. It can't show what iOS does: a forked process runs to its end before its parent goes on, so nothing runs at the same time.
One that would run until it is killed ends after three jobs, or while its job is stuck.
"""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import emulate_kernel as k
from emulate_cache import Cache
from emulate import set_word, state, uc, word
from unicorn import UC_HOOK_CODE
from unicorn import arm_const as arm

MEMORY, MEMORY_BYTES, FRAMES = 0xC0000000, 0x400000, k.PHYS + 0x400000  # frame_page() spreads these pages over these frames
STACK, STACK_BYTES, CALLS = 0xD0000000, 0x20000, 0xD0100000
DRIVER, OTHER = 102, 101  # in the registry
said, ports, matching = [], {}, {}


def check(good, what):
    if not good:
        print("\n".join(said))
        k.check(False, what)


# ---- the program, as dyld would load it, at the address it was linked for ----
program = Path(sys.argv[2]).read_bytes()
magic, _, _, _, commands = struct.unpack_from("<5I", program)
assert magic == 0xFEEDFACE
at, sections, segments, symbols = 28, [], [], []
for _ in range(commands):
    command, size = struct.unpack_from("<2I", program, at)
    if command == 1:
        address, bytes_, offset, length, _, _, count, _ = struct.unpack_from("<8I", program, at + 24)
        if bytes_ and program[at + 8:at + 18] not in (b"__PAGEZERO", b"__LINKEDIT"):
            uc.mem_map(address, bytes_)
            uc.mem_write(address, program[offset:offset + length])
            segments.append((address, bytes_))
        sections += [struct.unpack_from("<9I", program, at + 56 + 68 * n + 32) for n in range(count)]
    elif command == 2:
        table, count, strings, _ = struct.unpack_from("<4I", program, at + 8)
        for n in range(count):
            name, _, _, flags_, value = struct.unpack_from("<IBBHI", program, table + 12 * n)
            symbols.append((program[strings + name:program.index(b"\0", strings + name)].decode()[1:], value | (flags_ >> 3 & 1)))
    elif command == 0xB:
        indirect = struct.unpack_from("<I", program, at + 56)[0]
    at += size
names = []
uc.mem_map(CALLS, 0x1000)
for address, size, _, _, _, _, flags_, first, _ in sections:
    if flags_ & 0xFF in (6, 7):  # pointers that dyld fills in
        for n in range(size // 4):
            names.append(symbols[struct.unpack_from("<I", program, indirect + 4 * (first + n))[0]][0])
            set_word(address + 4 * n, CALLS + 4 * (len(names) - 1) | 1)
places = dict(symbols)

k.programs_cache = Cache(uc, MEMORY, FRAMES, MEMORY_BYTES, k.frame_page)
uc.mem_map(STACK - STACK_BYTES, STACK_BYTES)
DATA = segments[-1]

# ---- processes ----
parents, statuses = [], {}
now = {"pid": 1, "memory": 0, "port": None, "jobs left": None, "iterator": []}


def leave(status):
    """The process ends: back to its parent, where fork returns."""
    global now
    if now["port"]:
        client = ports.pop(now["port"])
        k.call(k.method(k.CLIENT, 212), client)
        k.call(k.method(k.CLIENT, 91), client, k.driver)
    check(parents, "the first process ended")
    registers, data, stack, parent = parents.pop()
    statuses[now["pid"]] = status
    uc.mem_write(DATA[0], data)
    uc.mem_write(STACK - STACK_BYTES, stack)
    for register, value in zip(k.ALL, registers):
        uc.reg_write(register, value)
    pid, now = now["pid"], parent
    return pid


def fork(a):
    global now
    parents.append(([uc.reg_read(r) for r in k.ALL], bytes(uc.mem_read(*DATA)), bytes(uc.mem_read(STACK - STACK_BYTES, STACK_BYTES)), now))
    now = {"pid": 100 + len(statuses), "memory": 0, "port": None, "jobs left": None, "iterator": []}
    return 0


def waitpid(a):
    status = statuses[a[0]]
    if status is None:
        check(a[2] == 1, "waits for a program that never ends")  # WNOHANG
        return 0
    if a[1]:
        set_word(a[1], status)
    return a[0]


def kill(a):
    check(statuses[a[0]] is None and a[1] == 9, "kill of a program that has ended")
    statuses[a[0]] = 9


def allocate(a):
    size = a[1] + 4095 & ~4095
    check(a[0] == 0 and k.stack(0) == 0xFFFFFFFF, "mmap's arguments")
    at = MEMORY + now["memory"]
    now["memory"] += size
    check(now["memory"] <= MEMORY_BYTES, "more memory than this has")
    uc.mem_write(at, bytes(size))
    k.read_only.difference_update(range(at, at + size, 4096))
    return at


def ticks(a):  # 24 a microsecond, 64 bits
    now_ = state["reads"] // 8 * 206 * 4 // 27 * 24
    return now_ & 0xFFFFFFFF, now_ >> 32


def timebase(a):
    uc.mem_write(a[0], struct.pack("<2I", 125, 3))


def log_line(a):
    check(k.text(a[0]) == "kern.n4log" and k.stack(0) == 128, "sysctlbyname's arguments")
    said.append(k.text(a[3]))


def execute(a):
    """Another program (user/mesatest.c, which emulate_mesa.py runs): only how it is started counts here."""
    names, settings = ([k.text(word(at + 4 * i)) for i in range(8) if not any(word(at + 4 * n) == 0 for n in range(i + 1))] for at in a[1:3])
    said.append(f"[starts {k.text(a[0])} as {' '.join(names)}, with {' '.join(settings)}]")
    return leave(0)


# ---- IOKit ----
def iterator(a):
    now["iterator"] = [0, DRIVER, OTHER]
    set_word(a[3], 5)


def matches(a):
    matching[len(matching) + 1] = k.text(a[0])
    return len(matching)


def open_service(a):
    check(a[0] == DRIVER and not now["port"], "IOServiceOpen's arguments")
    now["port"] = 0x1000 + now["pid"]
    ports[now["port"]] = k.open_program()
    set_word(a[3], now["port"])


def call_method(a):
    numbers = struct.unpack(f"<{a[3]}Q", uc.mem_read(a[2], 8 * a[3])) if a[3] else ()
    out, outs = k.stack(0), k.stack(1)
    if a[1] == k.SUBMIT and now["jobs left"] is not None:
        now["jobs left"] -= 1
        if now["jobs left"] < 0:
            return leave(None)
    if a[1] == k.WAIT and numbers[1] == 60000:
        return leave(None)
    arguments = k.flags["next"]
    result, answers = k.ask(ports[a[0]], a[1], *numbers, outs=word(outs))
    count = word(arguments + 44)
    check(result or count <= word(outs), "more answers than there is room for")
    if not result:
        uc.mem_write(out, struct.pack(f"<{count}Q", *answers[:count]))
        set_word(outs, count)
    return result


def map_memory(a):
    check(a[1] == 0 and k.stack(1) == 0x401, "IOConnectMapMemory's arguments")
    piece = k.flags["next"]
    k.flags["next"] += 0x100
    result = k.call(k.method(k.CLIENT, 218), ports[a[0]], 0, piece + 4, piece)
    if not result:
        given = k.memories.pop(word(piece))
        set_word(a[3], given["address"])  # here the program sees it at its real address
        set_word(k.stack(0), given["size"])
    return result


CALLED = {
    "fork": fork, "_exit": lambda a: leave(a[0] << 8), "waitpid": waitpid, "kill": kill, "execve": execute, "mmap": allocate, "mprotect": k.protect, "mach_absolute_time": ticks,
    "mach_timebase_info": timebase, "__udivsi3": lambda a: a[0] // a[1], "__umodsi3": lambda a: a[0] % a[1],
    "usleep": lambda a: 0, "sysctlbyname": log_line, "IOServiceMatching": matches,
    "IOServiceGetMatchingService": lambda a: matching[a[1]] == "IOPlatformExpertDevice" or matching[a[1]] == "IOAcceleratorES" and bool(k.registered), "IORegistryCreateIterator": iterator,
    "IOIteratorNext": lambda a: now["iterator"].pop(), "IOObjectConformsTo": lambda a: a[0] == DRIVER and k.text(a[1]) == "SGXDriver543",
    "IOServiceOpen": open_service, "IOConnectCallScalarMethod": call_method, "IOConnectMapMemory": map_memory,
}


def on_call(uc, address, size, data):
    k.stopped["at"] = address
    uc.emu_stop()


def on_endless(uc, address, size, data):
    now["jobs left"] = 3


def main():
    k.call(k.symbols["gpu_prepare"])
    k.driver = k.new(k.DRIVER)
    check(k.call(k.method(k.DRIVER, 90), k.driver, 0) == 1, "the driver's start")
    uc.hook_add(UC_HOOK_CODE, on_call, begin=CALLS, end=CALLS + 4 * len(names) - 1)
    uc.hook_add(UC_HOOK_CODE, on_endless, begin=places["to_be_killed"] & ~1, end=places["to_be_killed"] & ~1)
    uc.reg_write(arm.UC_ARM_REG_CP_REG, (15, 0, 0, 1, 0, 0, 2, 0xF << 20))  # NEON, which iOS has on for programs
    uc.reg_write(arm.UC_ARM_REG_FPEXC, 1 << 30)
    uc.reg_write(arm.UC_ARM_REG_SP, STACK - 64)
    uc.reg_write(arm.UC_ARM_REG_LR, k.RETURN | 1)
    pc = places["gputest"]
    check(pc & 1, "gputest isn't Thumb code")
    while True:
        k.stopped["at"] = None
        uc.emu_start(pc, 0, timeout=20_000_000)
        at = k.stopped["at"]
        check(at is not None, f"no end, at {uc.reg_read(arm.UC_ARM_REG_PC):#x}")
        if at == k.RETURN:
            break
        name = names[(at - CALLS) // 4]
        check(name in CALLED, f"{name} is called")
        result = CALLED[name]([uc.reg_read(r) for r in k.R])
        for i, register in enumerate(k.R):
            uc.reg_write(register, 0xDEAD0000 + i)
        if isinstance(result, tuple):
            result, high = result
            uc.reg_write(k.R[1], high)
        uc.reg_write(k.R[0], int(result or 0) & 0xFFFFFFFF)
        pc = uc.reg_read(arm.UC_ARM_REG_LR)
    print("\n".join(said))
    check(not k.hw.cp["unemptied"], f"the GPU's cache wasn't emptied before {k.hw.cp['unemptied']} jobs")
    good = said[-1] == "gputest: RESULT PASSED"
    print(f"RESULT: {'PASSED' if good else 'FAILED'} ({k.flags['irqs']} interrupts, {k.flags['flushes']} flushes of everything, {k.flags.get('pages', 0)} of a page)")
    sys.exit(not good)


k.run(main)
