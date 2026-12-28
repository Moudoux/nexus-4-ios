"""Run a program for iOS with Mesa in it (user/mesatest.c, from user/gl/build_program.py ios) on the kernel part of a finished image.

    uv run --with unicorn probe/emulate_mesa.py FOLDER PROGRAM TEST RECORDINGS|- [--debug=sysmem,serialc] [--fault=NAME]

FOLDER is the one xnu/build.py --gpu makes next to the image. ios_process.py runs the program with iOS's real libraries,
emulate_kernel.py the kernel part and emulate.py is the hardware. Mesa's own recordings of what it submits go to the folder
RECORDINGS, for tools/analysis/mesa_compare.py; here they are compared with what reached the kernel part. With - it records nothing,
and then the program must not read what the GPU wrote before the processor's cache was emptied (the recorder does that). Without sysmem in
--debug nothing is drawn, because emulate.py doesn't know the GPU's own memory: then only the commands count.
Faults: those of emulate.py for drawing, and unflushed (the processor's cache isn't emptied after a job).
A job is done as soon as it is submitted here, so this doesn't show what happens while one runs.
"""
import struct
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools/analysis"))
debug = next((a[8:] for a in sys.argv if a.startswith("--debug=")), "sysmem,serialc")
sys.argv = [a for a in sys.argv if not a.startswith("--debug=")]
import emulate_kernel as k
from emulate import set_word, uc, word
from emulate_cache import Cache
from ios_process import Process, UcError, Wrong, stack, text
from mesa_compare import Recording


MEMORY, MEMORY_BYTES, FRAMES = 0xC0000000, 0x400000, k.PHYS + 0x400000  # frame_page() spreads these pages over these frames
DRIVER, OTHER = 102, 101  # in the registry
now = {"memory": 0, "client": None, "iterator": [], "ended": None, "exits": False}
said, submitted = [], []


class Ended(Exception):
    pass


def check(good, what):
    if not good:
        raise Wrong(what)


# ---- memory that the program and the GPU share, through the processor's cache ----
k.programs_cache = Cache(uc, MEMORY, FRAMES, MEMORY_BYTES, k.frame_page)


def allocate(a):
    size = a[1] + 4095 & ~4095
    check(a[0] == 0 and stack(0) == 0xFFFFFFFF, "mmap's arguments")
    at = MEMORY + now["memory"]
    now["memory"] += size
    check(now["memory"] <= MEMORY_BYTES, "more memory than this has")
    return at


# ---- IOKit and the rest of iOS ----
def leave(a):
    now["ended"] = a[0]
    raise Ended


def by_name(a):
    name = text(a[0])
    if name == "kern.n4log":
        check(0 < stack(0) <= 128, "the size of a line")
        said.append(text(a[3]))
        return 0
    if name == "hw.pagesize":
        set_word(a[1], 4096)
        return 0
    if name in ("hw.ncpu", "hw.activecpu", "hw.logicalcpu"):
        set_word(a[1], 2)
        return 0
    if name == "hw.memsize":
        uc.mem_write(a[1], struct.pack("<Q", 0x72000000))
        return 0
    said.append(f"[no {name}]")
    return -1


def iterator(a):
    check(text(a[1]) == "IOService" and a[2] == 1, "IORegistryCreateIterator's arguments")
    now["iterator"] = [0, DRIVER, OTHER]
    set_word(a[3], 5)


def open_service(a):
    check(a[0] == DRIVER and not now["client"], "IOServiceOpen's arguments")
    now["client"] = k.open_program()
    set_word(a[3], 0x1001)


def call_method(a):
    check(a[0] == 0x1001 and stack(4) == stack(5) == 0, "IOConnectCallMethod's arguments")
    numbers = struct.unpack(f"<{a[3]}Q", uc.mem_read(a[2], 8 * a[3])) if a[3] else ()
    table, out, outs = bytes(uc.mem_read(stack(0), stack(1))) if stack(1) else b"", stack(2), stack(3)
    if a[1] == k.SUBMIT_LISTS:
        for address, words in struct.iter_unpack("<2I", table):
            submitted.append(((address, words), bytes(uc.mem_read(address, words * 4))))
    arguments = k.flags["next"]
    result, answers = k.ask(now["client"], a[1], *numbers, outs=word(outs), table=table)
    count = word(arguments + 44)
    check(result or count <= word(outs), "more answers than there is room for")
    if not result:
        if count:
            uc.mem_write(out, struct.pack(f"<{count}Q", *answers[:count]))
        set_word(outs, count)
    k.take_interrupts()
    return result


def map_memory(a):
    check(a[0] == 0x1001 and a[1] == 0 and stack(1) == 0x401, "IOConnectMapMemory's arguments")
    piece = k.flags["next"]
    k.flags["next"] += 0x100
    result = k.call(k.method(k.CLIENT, 218), now["client"], 0, piece + 4, piece)
    if not result:
        given = k.memories.pop(word(piece))
        set_word(a[3], given["address"])  # here the program sees it at its real address
        set_word(stack(0), given["size"])
    return result


TRAPS = {
    "__exit": leave, "_abort": lambda a: check(False, "abort"), "_mmap": allocate, "_sysctlbyname": by_name,
    "_IORegistryCreateIterator": iterator, "_IOIteratorNext": lambda a: now["iterator"].pop(), "_IOObjectRelease": lambda a: 0,
    "_IOObjectConformsTo": lambda a: a[0] == DRIVER and text(a[1]) == "SGXDriver543", "_IOServiceOpen": open_service,
    "_IOConnectCallMethod": call_method, "_IOConnectMapMemory": map_memory,
}


def compare_recordings(folder):
    """What reached the kernel part must be what Mesa wrote down itself."""
    lists = []
    for path in sorted(folder.glob("*.rd")):
        recording = Recording(str(path))
        lists += [(job, struct.pack(f"<{job[1]}I", *recording.words(*job))) for job in recording.jobs]
    check(lists == submitted, f"Mesa recorded {len(lists)} lists, {len(submitted)} arrived, and they aren't the same")
    return len(lists)


def main():
    folder, began = None if sys.argv[4] == "-" else Path(sys.argv[4]), time.monotonic()
    if folder:
        folder.mkdir(parents=True, exist_ok=True)
        for old in folder.glob("*.rd"):
            old.unlink()
    k.hw.DRAWS = "sysmem" in debug.split(",")
    k.call(k.symbols["gpu_prepare"])
    k.driver = k.new(k.DRIVER)
    check(k.call(k.method(k.DRIVER, 90), k.driver, 0) == 1, "the driver's start")
    environment = {"FD_MESA_DEBUG": debug} | ({"FD_RD_DUMP": "full", "FD_RD_DUMP_PATH": "/rd"} if folder else {}) | ({} if k.hw.DRAWS else {"NOTHING_DRAWN": "1"})
    process, problem = Process.__new__(Process), ""  # so that it is there when it can't start
    try:
        process.__init__(Path(sys.argv[2]), TRAPS, environment)
        process.folder = folder
        process.main(sys.argv[3])
        problem = "main came back"
    except Ended:
        problem = "" if now["ended"] == 0 else f"ended with {now['ended']}"
    except Wrong as error:
        problem = str(error) + process.callers()
    except UcError as error:
        problem = str(error) + process.callers()
    print("\n".join(said))
    if process.output:
        print("-- its output:\n" + process.output)
    recorded = "not recorded"
    try:
        check(not problem, problem)
        check(said[-1].startswith(f"mesatest: {sys.argv[3]}: OK"), "the test's own result")
        check(not k.hw.cp["unemptied"], f"the GPU's cache wasn't emptied before {k.hw.cp['unemptied']} lists")
        if folder:
            recorded = f"{compare_recordings(folder)} recorded"
        report = k.good(k.ask(now["client"], k.INFO))
        check(report[k.FAULTS] == report[k.RESETS] == report[k.LOST] == 0, f"the kernel part's counts {report}")
        k.call(k.method(k.CLIENT, 212), now["client"])
        k.call(k.method(k.CLIENT, 91), now["client"], k.driver)
    except (Wrong, AssertionError) as error:
        sys.exit(f"RESULT: FAILED: {error}")
    print(f"RESULT: PASSED ({len(submitted)} lists, {recorded}, {report[k.JOBS]} jobs, {k.flags['irqs']} interrupts, {k.flags['flushes']} flushes of everything, {k.flags.get('pages', 0)} of a page, {len(process.threads)} threads, "
          f"{word(process.helpers['heap']) - 0x60000000 >> 20} MB of heap, {time.monotonic() - began:.0f} s)")


if __name__ == "__main__":
    k.run(main)
