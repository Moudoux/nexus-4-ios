"""Run the probe or the loader in an emulator with fake registers, and check its RAM log independently.

    uv run --with unicorn emulate.py out/probe.bin VECTORS_ADDRESS [screen.ppm] [--interrupts=ADDRESS] [--fault=NAME]

Interrupts are only delivered with --interrupts, and only those of the GPU and its protection units. ADDRESS is that of
count(), which every waiting loop calls: there the program can be interrupted.

It also has a model of the GPU's clocks, scratch registers and counters for xnu/gpu_test.c. --fault=switch, --fault=clock or
--fault=scratch at the end breaks one of them, to see the test fail.
For xnu/gpu_memory_test.c it also has the memory protection units, the microcode memory and the command reader:
--fault=protection (nothing answers), closed (it translates, but registers read 0), stuck (it stays on), microcode (a word changes), read (commands aren't fetched), write (numbers don't arrive),
stray (one lands elsewhere), lost (one of many is missing).
For xnu/gpu_table_test.c the GPU goes through page tables: --fault=untranslated (the GPU ignores them), walk (one page is
translated wrongly), tlb (a flush does nothing), silent (a wrong address isn't reported), noresume (the GPU stays stuck after it).
For xnu/gpu_queue_test.c: gpuline (the GPU's interrupt doesn't arrive), faultline (the units' don't), secureline (theirs come
as the secure ones), table (a new table is ignored), nobyhand (writing
FSRRESTORE does nothing), reset (a reset doesn't help a stuck GPU), oldjob (the stuck job still ends after it), highmemory
(the GPU doesn't reach the last megabyte), readsilent (a wrong read isn't reported), nowait (it doesn't wait).
For jobs of several lists: secondlist (the second one is left out), order (the first two change places).
For memory that a program can only read: readonly (the GPU writes there all the same). Only the tests with such memory notice it.
The same faults work for xnu/gpu_client_test.c, except nobyhand, secureline, oldjob, highmemory and readsilent.
For xnu/gpu_draw_test.c there is a small model of drawing: --fault=stale (emptying the cache does nothing), nocache (there is none; has
to pass), guarded (commands may not change the clock control), half (drawn half a pixel off), hole (one pixel missing), swap (red and
blue), gap and twice (an edge belongs to no triangle, or to both), spill (a pixel behind the picture), tint (the gradient is off by 3),
leftover (whole lines of 64 bytes are written, with what the cache knew of them, and the third corner is always read anew; only noted by the bare test, so it has to pass).
For xnu/mdp_table_test.c the screen reads a picture at each vsync, page by page, through context 0 of the second of its protection units. protection, walk,
tlb, silent, noresume and untranslated work there too; more: otherunit (it reads through the first one; has to pass), already (a context
is on from the start), underrun (forgetting the table while the screen reads disturbs it), novsync, noclock (MDP's bus clock stays off).
What a user would see is listed at the end, one line for each change of the colours.
"""
import struct
import sys
import time
from pathlib import Path

from unicorn import UC_ARCH_ARM, UC_HOOK_CODE, UC_HOOK_INSN_INVALID, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_MODE_ARM, Uc, UcError
from unicorn.arm_const import (
    UC_ARM_REG_CPSR, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_SPSR,
)

FAULT = sys.argv.pop().split("=")[1] if sys.argv[-1].startswith("--fault=") else None
NTH = 700  # the write that "lost" and "stray" spoil
DRAWS = True  # emulate_mesa.py can switch it off, for what this doesn't know
COUNT = int(sys.argv.pop().split("=")[1], 16) if sys.argv[-1].startswith("--interrupts=") else None
LOAD, TAGS, LOG, FB = 0x80208000, 0x80200100, 0x88700000, 0x88B00000
BARE = __name__ == "__main__"  # emulate_kernel.py only takes the hardware from here
VECTORS = int(sys.argv[2], 16) if BARE else 0
LIMIT = 100  # seconds
SERIAL = b"0123456789abcdef"

uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
uc.mem_map(0x80200000 if BARE else 0x80000000, 0x9000000)
uc.mem_map(0xB0000000, 0x4000000)  # where the loader copies the kernel
uc.mem_map(0x91000000, 0x100000)  # GPU_WINDOW in layout.h
uc.mem_map(0xE1000000, 0x1D000000)  # the GPU's memory
if BARE:
    uc.mem_map(0xA0000000, 0x2000000)  # the screen's buffers, and where it sees pictures through a table
for base in (0x00500000, 0x02000000, 0x0200A000, 0x0208A000, 0x00903000, 0x00800000, 0x2A03F000, 0x05100000, 0x05190000, 0x051E0000):
    size = 0x3000 if base == 0x02000000 else 0x1000
    uc.mem_map(base, size)
for address, value in {
    0x05100000: 0x04040306, 0x05190000: 0x21BF, 0x05190004: 0x05000300, 0x05190008: FB,
    0x0519000C: 0x900, 0x051E0000: 1, 0x02000004: 0x0000FC28,
}.items():
    uc.mem_write(address, struct.pack("<I", value))


def tag(kind, body):
    return struct.pack("<II", 2 + len(body) // 4, kind) + body


line = b"console=x androidboot.serialno=" + SERIAL + b" androidboot.baseband=mdm\0"
line += bytes(-len(line) % 4)
if BARE:
    uc.mem_write(TAGS, tag(0x54410001, bytes(12)) + tag(0x54410002, struct.pack("<II", 134 << 20, 0x80200000))
                 + tag(0x54410009, line) + bytes(8))
    uc.mem_write(LOG, b"\xa5" * 0x3E000)  # leftovers, as on the phone
    uc.mem_write(LOAD, Path(sys.argv[1]).read_bytes())
pmic = {0x10A: 0x01, 0x01C: 0x10}  # as the bootloader leaves it: switch off on PS_HOLD
state = {"gpt": 0, "reads": 0, "reset": False, "pets": 0}


def on_read(uc, access, address, size, value, data):
    # Eight reads per tick, so "two equal reads" succeeds; 206 DGT ticks per GPT tick.
    look_again()
    if address == 0x0208A008:
        state["reads"] += 1
        uc.mem_write(address, struct.pack("<I", state["reads"] // 8))
    elif address == 0x0208A028:
        state["reads"] += 1
        uc.mem_write(address, struct.pack("<I", state["reads"] // 8 * 206 & 0xFFFFFFFF))


def on_write(uc, access, address, size, value, data):
    if address == 0x00500000:
        reg = value >> 8 & 0x7FFF
        if not value >> 24 & 1:
            pmic[reg] = value & 0xFF
        uc.mem_write(0x00500004, struct.pack("<I", 1 << 27 | pmic[reg]))
    if address == 0x00800820:
        state["reset"] = "reset" if pmic[0x01C] & 8 and pmic[0x10A] & 4 else "SWITCHED OFF"
        uc.emu_stop()
    if address == 0x0208A038:
        state["pets"] += 1
    if address & (size - 1):
        print(f"UNALIGNED write {address:#x}")


# ---- the GPU: speed worked out from the registers as the clock's tables define them (clock-8960.c, clock-local.h) ----
MM, GPU = 0x04000000, 0x04300000
for base, size in ((MM, 0x1000), (GPU, 0x20000), (0x07C00000, 0x100000), (0x07D00000, 0x100000)):
    uc.mem_map(base, size)
uc.mem_map(0x00108000, 0x1000)  # the power processor's status
uc.mem_write(0x00108000, struct.pack("<I", 3))
uc.mem_write(MM + 0x188, struct.pack("<I", 0x20 if FAULT == "switch" else 0x100))
uc.mem_write(MM + 0x08C, struct.pack("<I", 0x00FFFFFF))  # leftovers the test has to clear
uc.mem_write(MM + 0x210, struct.pack("<I", 1 << 12))
uc.mem_write(0x00903158, struct.pack("<I", 1 << 16))
pmic[0x1E0] = 0x98


def word(address):
    return struct.unpack("<I", uc.mem_read(address, 4))[0]


def gpu_hz():
    cc, ns = word(MM + 0x80), word(MM + 0x8C)
    if cc & 5 != 5 or not word(MM + 0x18) >> 24 & 1 or not word(MM + 0x244) >> 25 & 1 or word(MM + 0x210) >> 12 & 1:
        return 0
    bank = cc >> 11 & 1
    source = ns >> (0 if bank else 3) & 7
    hz = {0: 27e6, 1: 800e6, 2: 384e6}.get(source, 0)
    if cc >> (5 if bank else 8) & 1:  # the M/N counter: M/N of the source
        md = word(MM + (0x88 if bank else 0x84))
        m, n_field = md >> 4 & 15, ns >> (14 if bank else 18) & 15
        n = (~n_field & 15) + m
        good = cc >> (6 if bank else 9) & 3 == 2 and md & 15 == ~n & 15 and not ns >> (22 if bank else 23) & 1
        hz = hz * m / n if good else 0
    return hz / 2 if FAULT == "clock" else hz


# ---- the GPU's command reader ----
FILES = Path(__file__).resolve().parent.parent / "firmware/adreno"
ucode = {name: [0] * 4096 for name in ("pm4", "pfp")}
at = {"pm4": 0, "pfp": 0, "pm4 read": 0}
cp = {"rptr": 0, "init": False, "writes": 0, "stalled": 0, "waiting": None, "dead": False, "ghost": False, "number": 0, "lists": [], "in job": 0, "held back": None, "writes left": [], "emptied": False, "unemptied": 0}
tlb = {}
fsr = {}  # by context; a bit goes away when it is written


class Stall(Exception):
    pass


used = {}


def walk(context, address):
    """The physical page, plus 1 if it can't be written, or None. Remembers what it finds, as the units do."""
    page = address >> 12
    if (context, page) not in tlb:
        table = word(context + 0x10)
        if FAULT == "table":  # the first one that is used stays
            table = used.setdefault(context, table)
        first = word((table & 0xFFFFC000) + (address >> 20) * 4)
        entry = word((first & 0xFFFFFC00) + (page & 0xFF) * 4) if first & 3 == 1 else 0
        if entry & 2 == 0:
            return None
        if entry & 0x30 != 0x30:
            print(f"no access to {address:#x}")
        tlb[context, page] = entry & 0xFFFFF000 | entry >> 9 & 1  # AP2
        if FAULT == "walk" and page in (0xB2105, 0x91005, 0xA0805):
            tlb[context, page] ^= 0x1000
    return tlb[context, page]


def physical(address, reading=False, writing=False):
    context = SMMUS[address >> 6 & 1]  # either unit; streams 0-15, so context 0
    if not word(context) & 1 or FAULT == "untranslated":
        return address
    page = walk(context, address)
    refused = page is not None and page & 1 and writing and FAULT != "readonly"
    if page is None or refused:
        if FAULT != "silent" and not (reading and FAULT == "readsilent"):
            fsr[context] = 1 << (3 if refused else 1) | 1 << 30  # APF or TF, and SS
            set_word(context + 0x28, address)
        cp["stalled"] = context
        raise Stall
    return page & ~1 | address & 0xFFF


def set_word(address, value):
    uc.mem_write(address, struct.pack("<I", value & 0xFFFFFFFF))


def interrupt(bits):
    set_word(GPU + 0x64 * 4, word(GPU + 0x64 * 4) | bits)


def memory_write(address, value):
    cp["writes"] += 1
    if FAULT == "write" or FAULT == "lost" and cp["writes"] == NTH:
        return
    if FAULT == "highmemory" and physical(address, writing=True) >= 0xFDF00000:
        return
    set_word(physical(address, writing=True) + (0x9000 if FAULT == "stray" and cp["writes"] == NTH else 0), value)


def commands(wptr):
    base, control = word(GPU + 0x1C0 * 4), word(GPU + 0x1C1 * 4)
    size = 2 << (control & 63)
    loaded = all(ucode[n][:len(w)] == w for n in ucode for w in [list(struct.unpack(f"<{(FILES / f'a300_{n}.fw').stat().st_size // 4}I",
                 (FILES / f"a300_{n}.fw").read_bytes()))[1:]])
    if FAULT == "read" or not loaded or word(GPU + 0x1F6 * 4) >> 28 & 1:
        print("the GPU doesn't run: microcode loaded", loaded)
        return

    def take(on=True):
        if cp["lists"]:  # the innermost one; it is left with its last word, so before it can call another
            address, left = cp["lists"].pop()
            value = word(physical(address))
            if left > 1:
                cp["lists"].append((address + 4, left - 1))
            return value
        value = word(physical(base + cp["rptr"] * 4))
        cp["rptr"] = (cp["rptr"] + on) % size
        return value

    if cp["stalled"] or cp["waiting"] or cp["dead"]:
        return
    set_word(GPU + 0x30 * 4, 1 << 31)
    try:
        while cp["writes left"] or cp["rptr"] != wptr or cp["lists"]:
            if cp["writes left"]:  # of a drawing; one to a wrong address is gone once RESUME is written
                address, values = cp["writes left"].pop()
                picture_write(address, values)
            else:
                execute(take, bool(cp["lists"]))
    except Stall:
        return
    set_word(GPU + 0x30 * 4, 1)
    set_word(GPU + 0x1C4 * 4, cp["rptr"])


def execute(take, listed=False):
    header = take()
    if header >> 30 == 2:  # does nothing, one word
        return
    body = [take() for _ in range((header >> 16 & 0x3FFF) + 1)]
    op = header >> 8 & 0xFF
    if header >> 30 == 0 and cp["init"]:
        for i, value in enumerate(body):
            register_write((header & 0x7FFF) + i, value)
    elif op == 0x21 and cp["init"]:
        register_write(body[0], word(GPU + body[0] * 4) & body[1] | body[2])
    elif header >> 30 != 3 or not cp["init"] and op != 0x48:
        print(f"bad command {header:#x}")
        interrupt(1 << 9)
    elif op == 0x48:
        assert len(body) == 17
        cp["init"] = True
    elif op == 0x3D:
        for i, value in enumerate(body[1:]):
            memory_write(body[0] + i * 4, value)
    elif op == 0x46 and body[0] & 0xFF == 4:
        set_word(physical(body[1], writing=True), body[2])
        if not listed:  # the end of a job; the lists of programs write numbers of their own
            cp.update({"number": body[2], "emptied": False, "in job": 0})
        interrupt(1 << 20 if body[0] >> 31 else 0)
    elif op == 0x3C:  # wait until memory & mask == value
        assert body[0] == 0x13 and len(body) == 5
        cp["waiting"] = (body[1], body[2], body[3])
        if not still_waiting():
            return
        raise Stall
    elif op == 0x37 and not listed:
        cp["unemptied"] += not cp["emptied"]  # lists that may read old vertices or shaders from the cache
        cp["in job"] += 1
        if FAULT == "secondlist" and cp["in job"] == 2:
            return
        if FAULT == "order" and cp["in job"] == 1 and take(False) >> 8 & 0xFF == 0x37:  # another one follows
            cp["held back"] = (body[0], body[1])
            return
        if cp["held back"]:
            cp["lists"].append(cp["held back"])
            cp["held back"] = None
        cp["lists"].append((body[0], body[1]))  # may be interrupted by a wrong address or a wait, so it isn't a loop here
    elif op == 0x3F and listed:
        assert len(cp["lists"]) < 3, "lists within lists within lists"
        cp["lists"].append((body[0], body[1]))
    elif op == 0x30 and listed:
        load_state(body)
    elif op == 0x22 and listed:
        assert body[0] == 0 and body[1] in (0x4084, 0x4088), "neither triangles nor rectangles"  # as Mesa has them
        if DRAWS:
            cp["writes left"] = draw("triangles" if body[1] == 0x4084 else "rectangle", body[2])
    elif op not in (0x46, 0x26, 0x10, 0x3B, 0x4C):  # 0x4C: which part of the picture comes next; for drawing by parts
        print(f"unknown command {header:#x}")
        interrupt(1 << 9)


# ---- drawing, as far as gpu_draw_test.c and Mesa in user/mesatest.c use it: straight to memory, 32 bits per pixel ----
cached, loaded_state, written_lines = {}, {}, {}


def picture_write(address, values):
    """Within 64 bytes."""
    at_ = physical(address, writing=True)
    if FAULT == "leftover":
        line, first = at_ & ~63, (at_ & 63) // 4
        words = written_lines.setdefault(line, list(struct.unpack("<16I", uc.mem_read(line, 64))))
        words[first:first + len(values)] = values
        at_, values = line, words
    uc.mem_write(at_, struct.pack(f"<{len(values)}I", *values))


def register_write(n, value):
    """By a command, so not every register may be written (CP_PROTECT)."""
    ranges = [word(GPU + (0x460 + i) * 4) for i in range(16)] if word(GPU + 0x45E * 4) & 1 else []
    if any(r >> 30 & 1 and n >> (r >> 24 & 31) == (r >> 2 & 0x7FFF) >> (r >> 24 & 31) for r in ranges) or FAULT == "guarded" and n == 0x10:
        print(f"a command may not write register {n:#x}")
        interrupt(1 << 16)
        return
    set_word(GPU + n * 4, value)
    if n == 0xEA1 and value == 0x90000000 and FAULT != "stale":
        cached.clear()
        written_lines.clear()
        cp["emptied"] = True


def fetch(address):
    """A word through the GPU's cache, lines of 32 bytes."""
    line = address & ~31
    third = FAULT == "leftover" and address >> 5 == 0x91001040 >> 5  # run m6-f-1: two old corners and a new third one
    if line not in cached or FAULT == "nocache" or third:
        cached[line] = struct.unpack("<8I", uc.mem_read(physical(line, True), 32))
    return cached[line][(address & 31) // 4]


def load_state(body):
    place, source, block, units, kind = body[0] & 0xFFFF, body[0] >> 16 & 7, body[0] >> 19 & 7, body[0] >> 22, body[1] & 3
    if source == 4:
        assert kind == 0
        loaded_state[block, "code"] = [fetch(body[1] + i * 4) for i in range(units * 8)]
    elif block in (2, 3):  # the pixel shader's sampler, texture and where that lies
        what, words, start = {(2, 0): ("sampler", 2, 0), (2, 1): ("texture", 4, 8), (3, 1): ("texture's place", 1, 16)}[block, kind]
        assert source == 0 and place == word(GPU + 0x2342 * 4) >> start & (0xFF if start < 16 else 0xFFFF) and len(body) == 2 + units * words
        loaded_state[what] = body[2:]
    else:
        assert source == 0 and kind == 1 and len(body) == 2 + units * 2, "constants in the list, four words for two units"
        loaded_state[block, "constants"] = body[2:]


def as_float(value):
    return struct.unpack("<f", struct.pack("<I", value))[0]


def shader_steps(pixel):
    """What the pixel shader puts into its registers: a constant, a value between the corners', or a texture's colour."""
    steps = {}
    for low, high in zip(pixel[::2], pixel[1::2]):
        if high in (0x03000000, 0x13000000):
            return steps
        if high & 0xFFFFFF00 == 0x202CC000:  # mov.u32u32 rX, cY
            steps[high & 0xFF] = "constant", as_float(loaded_state[6, "constants"][low])
        elif high & 0xFFFF7F00 == 0x47300000 and low >> 8 == 0x20:  # bary.f rX, place, r0.x
            steps[high & 0xFF] = "between", low & 0xFF
        elif (high, low) == (0xA0C01F04, 5):  # sam (f32)(xyzw)r1.x, r0.z, s#0, t#0
            steps.update({4 + c: ("texel", (steps[2][1], steps[3][1], c)) for c in range(4)})
        else:
            assert high in (0, 0x500) and not low, f"instruction {high:#x} {low:#x}"
    raise AssertionError("a pixel shader without an end")


def in_order(colour, swap):
    """For the picture: red, green, blue, alpha as the bytes in memory, or back. 0 as they are, 1 blue first (a3xx_color_swap, WZYX and WXYZ from the top)."""
    assert swap in (0, 1), "RGBA or BGRA"
    return [colour[2], colour[1], colour[0], colour[3]] if swap else list(colour)


def texel(u, v):
    """The nearest one: red, green, blue, alpha from 0 to 255."""
    assert loaded_state["sampler"] == [0x240, 0x8000], "nearest, and the last one goes on over the edge"
    how, size, pitch, _ = loaded_state["texture"]
    assert how & ~0xFFF0 == 0x4CC00000 and not pitch & 0xC0000FFF, f"four times 8 bits, in rows, not {how:#x} {pitch:#x}"
    row = pitch >> 12
    assert not row & 31 and not loaded_state["texture's place"][0] & 31, "rows and the start at a multiple of 32 bytes"
    height, width = size & 0x3FFF, size >> 14 & 0x3FFF
    x, y = (min(max(int(p * n // 1), 0), n - 1) for p, n in ((u, width), (v, height)))
    there = fetch(loaded_state["texture's place"][0] + y * row + x * 4).to_bytes(4, "little")
    return [there[how >> 4 + 3 * c & 7] for c in range(4)]  # which byte each colour is; blue first in BGRA


def draw(kind, count):
    """What has to be written: [(address, words)], each within 64 bytes."""
    regs = {n: word(GPU + n * 4) for n in (0x20C0, 0x20C1, 0x20C4, 0x20C5, 0x20C6, 0x20C7, 0x2040, 0x2070, 0x2074, 0x2075, 0x2079, 0x207A, 0x2240, 0x22F0)}
    assert regs[0x20C0] & 0x80 and regs[0x20C5] & 0x43FF == 8 and regs[0x20C4] >> 24 & 15 == 15, "straight to memory, R8G8B8A8, all channels"
    assert not regs[0x2070] & 3, "nothing culled"
    swap = regs[0x20C5] >> 10 & 3
    mixing = regs[0x20C4] & 0x38
    assert not mixing or mixing == 0x38 and regs[0x20C7] in (0x27060706, 0x27010701), "by the source's alpha, or that is already in its colours"
    whole = regs[0x20C7] == 0x27010701  # as QuartzCore's layers
    drawn = {}  # by the triangles before, in this call
    base, pitch = regs[0x20C6] << 1, (regs[0x20C5] >> 17) * 32
    left, top = max(regs[0x2074] & 0x7FFF, regs[0x2079] & 0x7FFF), max(regs[0x2074] >> 16 & 0x7FFF, regs[0x2079] >> 16 & 0x7FFF)
    right, bottom = min(regs[0x2075] & 0x7FFF, regs[0x207A] & 0x7FFF), min(regs[0x2075] >> 16 & 0x7FFF, regs[0x207A] >> 16 & 0x7FFF)
    xo, xs, yo, ys = (as_float(word(GPU + (0x2048 + i) * 4)) for i in range(4))
    vertex, steps = loaded_state[4, "code"], shader_steps(loaded_state[6, "code"])
    assert vertex[:2] == [0, 0x03000000], "a vertex shader that does something"
    inputs = []
    for i in range(regs[0x2240] >> 22 & 31):
        how, at_ = word(GPU + (0x2246 + i * 2) * 4), word(GPU + (0x2247 + i * 2) * 4)
        floats = {15: 4, 11: 3}[how & 0x7F]
        inputs.append([[as_float(fetch(at_ + v * (how >> 7 & 0x1FF) + c * 4)) for c in range(floats)] + [1.0] * (4 - floats) for v in range(count)])
    out = regs[0x22F0] & 0xFF
    colour = [steps[out + c] for c in range(4)]
    kinds = {how for how, _ in colour}
    assert len(kinds) == 1

    def pack(shade):
        bytes_ = [min(max(int(c * 255 + 0.5), 0), 255) for c in shade]
        bytes_ = in_order(bytes_, swap ^ (FAULT == "swap"))
        return int.from_bytes(bytes(bytes_), "little")

    plain = [v for _, v in colour] if kinds == {"constant"} else None
    writes = []

    def write_row(y, first, words, hole=None):
        """Without the word number `hole`."""
        for start, end in ((0, len(words)),) if hole is None else ((0, hole), (hole + 1, len(words))):
            while start < end:
                n = min(16 - (first + start) % 16, end - start)
                writes.append((base + y * pitch + (first + start) * 4, words[start:start + n]))
                start += n

    def between(row, x, c):
        return sum((w + s * x) * v[c] for w, s, v in row)

    if kind == "rectangle":  # from two corners; Mesa clears with it
        assert count == 2 and plain and not mixing
        (x0, x1), (y0, y1) = (sorted(v[c] * scale + offset for v in inputs[0]) for c, scale, offset in ((0, xs, xo), (1, ys, yo)))
        columns = [x for x in range(left, right + 1) if x0 <= x < x1]
        for y in range(top, bottom + 1):
            if columns and y0 <= y < y1:
                write_row(y, columns[0], [pack(plain)] * len(columns))
        return writes[::-1]

    assert kind == "triangles" and not count % 3
    missing = FAULT == "hole"
    for corner in range(0, count, 3):
        places = inputs[0][corner:corner + 3]
        if not all(abs(p) < 100 and v[3] == 1 for v in places for p in v):
            continue
        shift = 8 if FAULT == "half" else 0  # places in sixteenths of a pixel; a pixel is where its number says (the offset is 127.5)
        points = [(round((v[0] * xs + xo) * 16) + shift, round((v[1] * ys + yo) * 16) + shift) for v in places]
        values = inputs[1][corner:corner + 3] if len(inputs) > 1 else None

        def edge(a, b, x, y):
            return (b[0] - a[0]) * (y - a[1]) - (b[1] - a[1]) * (x - a[0])

        area = edge(points[0], points[1], *points[2])
        if not area:
            continue
        order = (0, 1, 2) if area > 0 else (0, 2, 1)
        points, area = [points[i] for i in order], abs(area)
        values = [values[i] for i in order] if values else None
        sides = [(points[1], points[2]), (points[2], points[0]), (points[0], points[1])]
        owns = [(b[1] < a[1] or b[1] == a[1] and b[0] > a[0]) for a, b in sides]  # left and top edges
        owns = {"gap": [False] * 3, "twice": [True] * 3}.get(FAULT, owns)
        slopes = [-(b[1] - a[1]) * 16 for a, b in sides]
        for y in range(max(top, min(p[1] for p in points) // 16), min(bottom, max(p[1] for p in points) // 16 + 1) + 1):
            weights = [edge(a, b, 0, y * 16) for a, b in sides]
            first, last = left, right
            for w, slope, own in zip(weights, slopes, owns, strict=True):  # w + slope * x has to be > 0, or >= 0 on an edge of its own
                least = 0 if own else 1
                if slope > 0:
                    first = max(first, -((w - least) // slope))
                elif slope < 0:
                    last = min(last, (w - least) // -slope)
                elif w < least:
                    last = -1
            if first > last:
                continue

            row = [*zip(weights, slopes, values, strict=True)] if values else []
            if plain:
                shades = [plain] * (last - first + 1)
            elif kinds == {"between"}:
                tint = 3 / 255 if FAULT == "tint" else 0
                shades = [[between(row, x, c) / area + (tint if n < 3 else 0) for n, (_, c) in enumerate(colour)] for x in range(first, last + 1)]
            else:
                u, v, _ = colour[0][1]
                assert [c for _, (_, _, c) in colour] == [0, 1, 2, 3]
                shades = [[b / 255 for b in texel(between(row, x, u) / area, between(row, x, v) / area)] for x in range(first, last + 1)]
            if mixing:
                below = [in_order((drawn[y, x] if (y, x) in drawn else word(physical(base + y * pitch + x * 4))).to_bytes(4, "little"), swap) for x in range(first, last + 1)]
                shades = [[c * (1 if whole else s[3]) + b / 255 * (1 - s[3]) for c, b in zip(s, under, strict=True)] for s, under in zip(shades, below, strict=True)]
            words = [pack(plain)] * len(shades) if plain and not mixing else [pack(s) for s in shades]
            if mixing and count > 3:
                drawn |= {(y, x): w for x, w in enumerate(words, first)}
            hole = 20 if missing and len(words) > 40 else None
            missing = missing and hole is None
            write_row(y, first, words, hole)
    if FAULT == "spill":
        writes.append((base + (bottom + 1) * pitch + 40, [0x01010101]))
    return writes[::-1]


def still_waiting():
    address, value, mask = cp["waiting"]
    waiting, cp["waiting"] = cp["waiting"], None  # a wrong address ends the wait, once RESUME is written
    if word(physical(address, True)) & mask != value and FAULT != "nowait":
        cp["waiting"] = waiting
    return cp["waiting"] is not None


def look_again():
    if cp["waiting"] and not word(GPU + 0x1F6 * 4) >> 28 & 1 and not still_waiting():
        commands(word(GPU + 0x1C5 * 4))


def on_gpu_write(uc, access, address, size, value, data):
    n, value = address - GPU >> 2, value & 0xFFFFFFFF
    if n == 0x18 and value & 1:
        for register, start in ((0x1C4, 0), (0x1C5, 0), (0x1F6, 1 << 28), (0x64, 0)):
            set_word(GPU + register * 4, start)
        set_word(GPU + 0x63 * 4, 0)
        cp["dead"] = FAULT == "reset" and cp["waiting"] is not None
        cp.update({"writes left": [], "lists": [], "in job": 0, "held back": None}, rptr=0, init=False, waiting=None, ghost=cp["waiting"] is not None)
    elif n == 0x1F6 and not value >> 28 & 1 and cp["ghost"] and FAULT == "oldjob":
        set_word(0xE1008000, cp["number"] + 1)  # GPU_FENCE
        cp["ghost"] = False
    elif n == 0x61:
        set_word(GPU + 0x64 * 4, word(GPU + 0x64 * 4) & ~value)
    elif n == 0x1F8:
        at["pm4"] = value
    elif n == 0x1F9:
        at["pm4 read"] = value
    elif n == 0x1C9:
        at["pfp"] = value
    elif n in (0x1FA, 0x1CA):
        name = "pm4" if n == 0x1FA else "pfp"
        ucode[name][at[name]] = value ^ (FAULT == "microcode" and at[name] == 100)
        at[name] += 1
    elif n == 0x1C5:
        commands(value)


SMMUS = (0x07C00000, 0x07D00000)


def on_protection(uc, access, address, size, value, data):
    offset = address & 0xFFFFF
    if FAULT == "protection":
        return
    context, register = address & ~0xFFF, offset & 0xFFF
    if offset >= 0x3000:
        return
    if register == 0x810 and word(context) & 1:
        how = word(context + 4) >> 16 & 3
        page = walk(context, value & 0xFFFFF000) if how == 3 else None
        if how:  # 1 looks only at what it remembers: "TLB miss"
            set_word(context + 0x1C, page if page is not None else 0x3 if how == 3 else 0x11)
    if context in MDP_CONTEXTS and not word(MM + 8) >> 15 & 1:
        print(f"display unit written without its clock: {address:#x}")
    if register == 0x800 and FAULT == "underrun" and context == display["context"]:
        display["status"] |= 0x100
    if register == 0x820 and display["stalled"] == address & ~0xFFF and FAULT != "noresume":
        display["stalled"] = 0
        display_reads()
    if register == 0x800 and FAULT != "tlb":
        for key in [k for k in tlb if k[0] == context]:
            del tlb[key]
    if register == 0x20:
        fsr[context] = fsr.get(context, 0) & ~value
    if register == 0x24 and value and FAULT != "nobyhand":
        fsr[context] = fsr.get(context, 0) | value
    if register == 0x820 and cp["stalled"] == context and FAULT != "noresume":
        cp["stalled"] = 0
        commands(word(GPU + 0x1C5 * 4))


# ---- the screen: MDP's DMA_P, as far as mdp_table_test.c uses it ----
MDP, MDP_UNITS = 0x05100000, (0x07500000, 0x07600000)
MDP_CONTEXTS = [unit + c * 0x1000 for unit in MDP_UNITS for c in range(2)]
VSYNC = 16654 * 6.75  # DGT ticks
display = {"status": 0, "next": VSYNC, "context": MDP_UNITS[FAULT != "otherunit"], "stalled": 0, "left": [], "seen": [], "colours": []}


def display_reads():
    """The rest of the picture, until a page is missing: then the unit holds the access until RESUME, as for the GPU."""
    context = display["context"]
    while display["left"]:
        address = display["left"].pop(0)
        at_ = address
        if word(context) & 1 and FAULT != "untranslated":
            page = walk(context, address)
            if page is None:
                if FAULT != "silent":
                    fsr[context] = 1 << 1 | 1 << 30
                    set_word(context + 0x28, address)
                display["stalled"] = context
                display["status"] |= 0x100
                return
            at_ = page & ~1 | address & 0xFFF
        # The colour, without how bright it is; the bootloader's 24-bit pixels are the text.
        value = word(at_ & ~3)
        display["colours"].append("text" if not word(MDP + 0x90000) >> 26 & 1 else "".join(n for n, shift in (("red", 16), ("green", 8), ("blue", 0)) if value >> shift & 0xFF) or "black")


def display_vsync():
    runs = sorted(set(display["colours"]))
    if runs and (not display["seen"] or display["seen"][-1][0] != runs):
        display["seen"].append([runs, 0])
    if runs:
        display["seen"][-1][1] += 1
    if display["stalled"] or display["left"]:
        display["status"] |= 0x100
    display["colours"] = []
    if FAULT != "novsync":
        display["status"] |= 0x80
    if display["stalled"]:
        return
    start, stride = word(MDP + 0x90008), word(MDP + 0x9000C)
    display["left"] = [start] + list(range((start | 0xFFF) + 1, start + 1280 * stride, 4096))
    display_reads()


def on_display_read(uc, access, address, size, value, data):
    now = state["reads"] // 8 * 206
    while now >= display["next"]:
        display["next"] += VSYNC
        display_vsync()
    set_word(MDP + 0x54, display["status"])


def on_display_write(uc, access, address, size, value, data):
    display["status"] &= ~value


def on_protection_read(uc, access, address, size, value, data):
    offset = address & 0xFFFFF
    if address & ~0xFFF in MDP_CONTEXTS and not word(MM + 8) >> 15 & 1:
        print(f"display unit read without its clock: {address:#x}")
    if offset < 0x2000 and offset & 0xFFF == 0x20:
        set_word(address, fsr.get(address & ~0xFFF, 0))
    # On the phone, context 2 and CR read 0 (run m6-b-1).
    if FAULT == "protection" or FAULT == "closed" and offset & 0xFFF != 0x1C or offset >> 12 == 2 or offset == 0xFFF80:
        set_word(address, 0)
    elif FAULT == "stuck" and offset < 0x2000 and not offset & 0xFFF:
        set_word(address, 1)


def on_gpu_read(uc, access, address, size, value, data):
    n = address - GPU >> 2
    if n in (0x1FA, 0x1CA):
        name, pointer = ("pm4", "pm4 read") if n == 0x1FA else ("pfp", "pfp")
        set_word(address, ucode[name][at[pointer]])
        at[pointer] += 1
    if not word(MM + 8) >> 3 & 1 or not gpu_hz():
        print(f"GPU register {n:#x} read without its clocks")
    if n in (0x90, 0xEA):
        uc.mem_write(address, struct.pack("<I", int(state["reads"] // 8 * 206 * gpu_hz() / 6.75e6) & 0xFFFFFFFF))
    if n == 0x57B and FAULT == "scratch":
        uc.mem_write(address, bytes(4))


def on_halt_read(uc, access, address, size, value, data):
    cc, en = word(MM + 0x80), word(MM + 0x18)
    uc.mem_write(MM + 0x1C8, struct.pack("<I", 0 if cc & 5 == 5 else 1 << 4))
    uc.mem_write(MM + 0x1D8, struct.pack("<I", (0 if en >> 24 & 1 else 1 << 6) | (0 if en >> 23 & 1 and FAULT != "noclock" else 1 << 8)))
    uc.mem_write(MM + 0x1DC, struct.pack("<I", (0 if word(MM + 8) >> 3 & 1 else 1 << 4) | (0 if word(MM + 8) >> 15 & 1 else 1 << 22)))
    uc.mem_write(MM + 0x240, struct.pack("<I", 0 if word(MM + 0x244) >> 25 & 1 else 1 << 30))


def on_undefined(uc, data):
    # The emulator doesn't take exceptions itself: enter undefined mode like the hardware.
    pc, cpsr = uc.reg_read(UC_ARM_REG_PC), uc.reg_read(UC_ARM_REG_CPSR)
    state["undefined"] = state.get("undefined", 0) + 1
    if state["undefined"] > 20:
        return False
    uc.reg_write(UC_ARM_REG_CPSR, cpsr & ~0x1F | 0x9B)
    uc.reg_write(UC_ARM_REG_SPSR, cpsr)
    uc.reg_write(UC_ARM_REG_LR, pc + 4)
    uc.reg_write(UC_ARM_REG_PC, VECTORS + 4)
    return True


# ---- the interrupt controller, as far as gpu_queue_test.c uses it ----
GICD, GICC = 0x02000000, 0x02002000
enabled, active = set(), []


def lines():
    """The lines that are raised now. They stay up until the source is cleared."""
    up = []
    if word(GPU + 0x64 * 4) & word(GPU + 0x63 * 4) and FAULT != "gpuline":
        up.append(112)
    for unit, normal, secure in ((0, 102, 101), (1, 243, 242)):
        if any(fsr.get(SMMUS[unit] + c * 0x1000, 0) and word(SMMUS[unit] + c * 0x1000 + 4) >> 1 & 1 for c in range(2)):
            up += {"faultline": [], "secureline": [secure]}.get(FAULT, [normal])
    good = []
    for n in up:
        priority, target = uc.mem_read(GICD + 0x400 + n, 1)[0], uc.mem_read(GICD + 0x800 + n, 1)[0]
        level = not word(GICD + 0xC00 + n // 16 * 4) >> n % 16 * 2 & 2
        if n in enabled and n not in active and target & 1 and level and priority < word(GICC + 4):
            good.append((priority, n))
    return [n for _, n in sorted(good)] if word(GICD) & 1 and word(GICC) & 1 else []


def on_controller_write(uc, access, address, size, value, data):
    offset, value = address - GICD, value & 0xFFFFFFFF
    numbers = {(offset & 0x7F) * 8 + bit for bit in range(32) if value >> bit & 1}
    if 0x100 <= offset < 0x180:
        enabled.update(numbers)
    elif 0x180 <= offset < 0x200:
        enabled.difference_update(numbers)
    elif address == GICC + 0x10:
        active.remove(value & 0x3FF)


def on_controller_read(uc, access, address, size, value, data):
    offset = address - GICD
    if 0x100 <= offset < 0x200:
        set_word(address & ~3, sum(1 << n % 32 for n in enabled if n // 32 == (offset & 0x7F) // 4))
    elif address == GICC + 0xC:
        up = lines()
        set_word(address, up[0] if up else 1023)
        active.extend(up[:1])


def on_count(uc, address, size, data):
    if not uc.reg_read(UC_ARM_REG_CPSR) >> 7 & 1 and lines():
        state["interrupt"] = True
        uc.emu_stop()


if COUNT or not BARE:
    for offset, value in {0: 1, 0x2000: 1, 0x2004: 0xF0}.items():  # as the bootloader leaves it (docs/NOTES.md)
        set_word(GICD + offset, value)
    if BARE:
        uc.hook_add(UC_HOOK_CODE, on_count, begin=COUNT, end=COUNT)
    uc.hook_add(UC_HOOK_MEM_WRITE, on_controller_write, begin=GICD, end=GICC + 0xFFF)
    uc.hook_add(UC_HOOK_MEM_READ, on_controller_read, begin=GICD, end=GICC + 0xFFF)
uc.hook_add(UC_HOOK_INSN_INVALID, on_undefined)
uc.hook_add(UC_HOOK_MEM_READ, on_read, begin=0x0208A000, end=0x0208AFFF)
uc.hook_add(UC_HOOK_MEM_READ, on_gpu_read, begin=GPU, end=GPU + 0x1FFFF)
uc.hook_add(UC_HOOK_MEM_WRITE, on_gpu_write, begin=GPU, end=GPU + 0x1FFFF)
uc.hook_add(UC_HOOK_MEM_WRITE, on_protection, begin=SMMUS[0], end=SMMUS[1] + 0xFFFFF)
uc.hook_add(UC_HOOK_MEM_READ, on_protection_read, begin=SMMUS[0], end=SMMUS[1] + 0xFFFFF)
uc.hook_add(UC_HOOK_MEM_READ, on_halt_read, begin=MM + 0x1C8, end=MM + 0x243)
if BARE:
    uc.mem_map(MDP_UNITS[0], 0x200000)
    for at_ in MDP_CONTEXTS:  # what may be left in the registers, but off
        for n_ in (4, 0x10, 0x18, 0x34, 0x38):
            set_word(at_ + n_, 0xA5A5A5A5)
    set_word(MDP_CONTEXTS[1], FAULT == "already")  # one that this screen does not use, or its table would have to be real
    uc.hook_add(UC_HOOK_MEM_WRITE, on_protection, begin=MDP_UNITS[0], end=MDP_UNITS[1] + 0xFFFFF)
    uc.hook_add(UC_HOOK_MEM_READ, on_protection_read, begin=MDP_UNITS[0], end=MDP_UNITS[1] + 0xFFFFF)
    uc.hook_add(UC_HOOK_MEM_READ, on_display_read, begin=MDP + 0x54, end=MDP + 0x57)
    uc.hook_add(UC_HOOK_MEM_WRITE, on_display_write, begin=MDP + 0x58, end=MDP + 0x5B)
# Not the screen and the 19 MB copy, for speed. Below and between are only the programs of emulate_program.py and emulate_mesa.py.
for first_, last_ in ((0x100000, 0x1FFFFFFF), (0x80000000, FB - 1)) if not BARE else ((0x100000, FB - 1),):
    uc.hook_add(UC_HOOK_MEM_WRITE, on_write, begin=first_, end=last_)

def main():
    uc.reg_write(UC_ARM_REG_R0, 0)
    uc.reg_write(UC_ARM_REG_R1, 0x1234)
    uc.reg_write(UC_ARM_REG_R2, TAGS)
    began = time.monotonic()
    try:
        pc = LOAD
        while True:
            state["interrupt"] = False
            left = LIMIT - (time.monotonic() - began)  # for the whole run: it starts again after each interrupt
            if left > 0:
                uc.emu_start(pc, 0, timeout=int(left * 1e6))
            if not state["interrupt"]:
                if left <= 0 or time.monotonic() - began >= LIMIT:
                    print(f"emulator: no end after {LIMIT} s, at {uc.reg_read(UC_ARM_REG_PC):#x}, called from {uc.reg_read(UC_ARM_REG_LR):#x}")
                break
            state["interrupts"] = state.get("interrupts", 0) + 1
            cpsr = uc.reg_read(UC_ARM_REG_CPSR)
            uc.reg_write(UC_ARM_REG_CPSR, cpsr & ~0x1F | 0x92)
            uc.reg_write(UC_ARM_REG_SPSR, cpsr)
            uc.reg_write(UC_ARM_REG_LR, COUNT + 4)
            pc = VECTORS + 0x18
    except UcError as error:
        print("emulator:", error, "at", hex(uc.reg_read(UC_ARM_REG_PC)))
    print(f"reset: {state['reset']}, watchdog pets: {state['pets']}, interrupts: {state.get('interrupts', 0)}, "
          f"reason: {struct.unpack('<I', uc.mem_read(0x2A03F65C, 4))[0]:#x}")

    if display["seen"] and display["context"] and "MDP TABLE TEST" in bytes(uc.mem_read(LOG, 0x3E000)).decode("latin-1"):
        print("on the screen:", ", ".join(f"{n} x {'+'.join(c)}" for c, n in display["seen"]))
    # Independent check: every codeword must be zero at a^0..a^15.
    region = bytes(uc.mem_read(LOG, 0x3E000))
    sig, start, size = struct.unpack_from("<III", region)
    raw = 0x3E000 - 12
    blocks = -(-(raw - 16) // 144)
    data_size = raw - (blocks + 1) * 16
    exp, x = [], 1
    for _ in range(255):
        exp.append(x)
        x = x << 1 ^ (0x11D if x & 0x80 else 0)
    log = {v: i for i, v in enumerate(exp)}


    def valid(word):
        for root in range(16):
            total = 0
            for byte in word:
                total = (exp[(log[total] + root) % 255] if total else 0) ^ byte
            if total:
                return False
        return True


    body, parity = region[12:12 + data_size], region[12 + data_size:]
    good = sum(valid(body[b * 128:b * 128 + 128] + parity[b * 16:b * 16 + 16]) for b in range(-(-size // 128)))
    print(f"signature ok: {sig == 0x43474244}, start == size: {start == size}, blocks {good}/{-(-size // 128)} valid, "
          f"header valid: {valid(region[:12] + parity[blocks * 16:blocks * 16 + 16])}, serial leaked: {SERIAL in region}")
    print("-----\n" + body[:size].decode("ascii", "replace"))
    if len(sys.argv) > 3:
        bgr = bytes(uc.mem_read(FB, 768 * 1280 * 3))
        rgb = bytearray(bgr)
        rgb[0::3], rgb[2::3] = bgr[2::3], bgr[0::3]
        Path(sys.argv[3]).write_bytes(b"P6 768 1280 255\n" + rgb)


if BARE:
    main()
