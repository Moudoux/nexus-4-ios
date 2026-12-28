"""Draw through iOS's own OpenGL with Mesa behind it: user/gltest.c (in touchd) and our bundle (user/gl/gl_driver.c), on the kernel
part of a finished image.

    uv run --with unicorn probe/emulate_gl.py FOLDER TOUCHD BUNDLE TEST [--as=PROGRAM] [--fault=NAME]

FOLDER is the one xnu/build.py --gpu makes next to the image. The gl functions are Apple's own code out of dyld's cache, so they
take ours from the table where Apple looks for them. Stand-ins, from what we read in Apple's code (docs/NOTES.md, "Mesa behind
iOS's own OpenGL"): the Objective-C runtime, EAGLContext with GLEngine and libGFXShared (Loader), and IOSurface. So this doesn't
show whether Apple's code really does what the stand-ins do; only the phone can.
A surface smaller than a page starts 128 bytes into it. What lies around each surface has to stay as it is.
Faults: those of emulate.py for drawing, those of emulate_kernel.py for the processor's cache, and
  noflush   glFlush does nothing           refused   the kernel part doesn't let the program in
  missing   the bundle lacks a function    oldtable  +setCurrentContext: can't be replaced, so the first context keeps GLEngine's functions
"""
import struct
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
name = next((a[5:] for a in sys.argv if a.startswith("--as=")), "ptpd")
sys.argv = [a for a in sys.argv if not a.startswith("--as=")]
import emulate_mesa as m
from unicorn import UC_HOOK_CODE
from emulate import FAULT, set_word, uc, word
from emulate_mesa import check, k, now, said
from ios_process import LR, OWN, SP, R, Process, UcError, Wrong, text
from ios_stubs import Cache as Names

FOLDER, TOUCHD, BUNDLE, TEST = sys.argv[1:5]
SURFACES, GL = "/System/Library/PrivateFrameworks/IOSurface.framework/IOSurface", "/System/Library/Frameworks/OpenGLES.framework/OpenGLES"
CF, OBJC = "/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", "/usr/lib/libobjc.A.dylib"
IN_IOS = "/usr/standalone/update/Trek.Release.bbfw"  # tools/patch_rootfs.py
WANTED, COUNT = 0x34590134, 129  # the names libGFXShared asks for (0x22635620)
THINGS, ROOM = 0x5C000000, 0x400000
MARK = 0xA5
process = None


# ---- things of iOS, each with an address of its own ----
things, texts, free, live = {}, {}, {}, []


def thing(kind, size=64, **about):
    at = THINGS + things.setdefault("used", 0)
    things["used"] += size + 15 & ~15
    check(things["used"] <= ROOM, "more things than this has room for")
    things[at] = {"kind": kind, "uses": 1, **about}
    return at


def constant(at):
    """A CFString in the cache: its characters."""
    return text(word(at + 8))


def new_string(a):
    check(a[2] == 0x600, "an ASCII string")
    at = thing("string")
    set_word(at + 8, a[1])
    return at


def set_value(a):
    things[a[0]]["values"][constant(a[1])] = things[a[2]]["value"]


def hold(a):
    things[a[0]]["uses"] += 1
    return a[0]


def let_go(a):
    it = things[a[0]]
    check(it["uses"] > 0, "CFRelease of something that is gone")
    it["uses"] -= 1
    if it["kind"] == "surface" and not it["uses"]:
        around(it)
        live.remove(a[0])
        if not it.get("given"):
            free.setdefault(it["pages"], []).append(it["start"])


# ---- IOSurface ----
def new_surface(a):
    v = things[a[0]]["values"]
    row, height = v["IOSurfaceBytesPerRow"], v["IOSurfaceHeight"]
    check(v["IOSurfaceBytesPerElement"] == 4 and v["IOSurfacePixelFormat"] == 0x42475241 and row >= v["IOSurfaceWidth"] * 4, "a surface")
    size = row * height
    if given := v.get("IOSurfaceAddress"):  # made of the program's memory
        check(not given & 4095 and not size & 4095, "a surface of whole pages")
        at = thing("surface", start=given, pages=size >> 12, base=given, bytes=size, row=row, height=height, seed=1, given=True)
        live.append(at)
        return at
    inside = 128 if size + 256 <= 4096 else 0
    pages = 3 if inside else (size + 4095 >> 12) + 2  # one before and one after
    if free.get(pages):
        start = free[pages].pop()
    else:
        start = m.MEMORY + now["memory"]
        now["memory"] += pages * 4096
        check(now["memory"] <= m.MEMORY_BYTES, "more memory than this has: are surfaces given back?")
    uc.mem_write(start, bytes([MARK]) * (pages * 4096))
    at = thing("surface", start=start, pages=pages, base=start + 4096 + inside, bytes=size, row=row, height=height, seed=1)
    live.append(at)
    return at


def around(it):
    """Nobody may have written there. The program sees it through its cache, which the kernel part has flushed after each job."""
    memory = bytes(uc.mem_read(it["start"], it["pages"] * 4096))
    first = it["base"] - it["start"]
    check(not (memory[:first] + memory[first + it["bytes"]:]).strip(bytes([MARK])), "something was written around a surface")


def lock(a):
    check(a[1] in (0, 1), "IOSurfaceLock's options")


def unlock(a):
    if not a[1]:
        things[a[0]]["seed"] += 1


# ---- Objective-C: as much as an EAGLContext needs ----
methods = {}


def selector(a):
    what = text(a[0])
    if what not in texts:
        at = thing("selector")
        check(len(what) < 100, "a long selector")
        things["used"] += 64  # room for its characters
        uc.mem_write(at, what.encode() + b"\0")
        texts[what] = at
    return texts[what]


def eagl_class(a):
    return CLASS if text(a[0]) == "EAGLContext" else 0


def method(a):
    check(a[0] == CLASS, "a method of another class")
    what = text(a[1])
    return thing("method", name=what) if what in methods else 0


def set_method(a):
    what = things[a[0]]["name"]
    before, methods[what] = methods[what], a[1]
    return before


def send(a):
    what = text(a[1])
    if a[0] == CLASS:
        check(what in ("alloc", "setCurrentContext:"), f"+{what}")
        if what == "alloc":
            return thing("context", macro=0, group=None)
        process.jump = methods[what]
        return None
    if not a[0]:
        return 0
    it = things[a[0]]
    check(it["uses"] > 0, f"{what} to something that is gone")
    if what in ("initWithAPI:", "initWithAPI:sharegroup:"):
        it["group"] = things[a[3]] if what.endswith("sharegroup:") else None
        uc.reg_write(R[3], 0)
        what = "commonInitWithAPI:properties:"
    elif what == "sharegroup":
        return it["group"]["at"]
    elif what == "release":
        return end_context(it)
    check(what in methods, f"-{what}")
    process.jump = methods[what]
    return None


# ---- the EAGLContext's memory, GLEngine and libGFXShared: what they do with the bundle ----
gld, device = {}, {"queue": 0, "contexts": 0}
STATE, LAST = 0x6A0, 0x1080  # of GLEngine's context; the last place of the table is before that


def call(what, *arguments):
    """One of the bundle's functions, with as many arguments as it wants."""
    more = arguments[4:]
    sp = uc.reg_read(SP)
    below = sp - 256 & ~7
    uc.mem_write(below, struct.pack(f"<{len(more)}I", *more))
    uc.reg_write(SP, below)
    result = process.call(gld["_" + what], *arguments[:4])
    uc.reg_write(SP, sp)
    return result


def load():
    """libGFXShared, once: 0x22635620"""
    if "loaded" in device:
        return device["loaded"]
    device["loaded"] = False
    image = process.load_bundle(Path(BUNDLE), IN_IOS)
    # Mesa waits for its thread for shaders in there, so a picture mustn't come by (logs/m6-m-1.txt).
    waits = next(a for a, n in process.places if n == "_fd_set_debug_callback") & ~1
    uc.hook_add(UC_HOOK_CODE, lambda *_: device.update(queue=device["queue"] + 1), begin=waits, end=waits)
    d = Path(BUNDLE).read_bytes()
    at, count = 28, struct.unpack_from("<I", d, 16)[0]
    for _ in range(count):
        command, size = struct.unpack_from("<2I", d, at)
        if command == 0x80000022:
            start, length = struct.unpack_from("<2I", d, at + 40)
        at += size
    names = Names.__new__(Names)
    names.d = d[start:start + length] + bytes(16)
    gld.update({n: image.header + about[1] for n, about in names.trie(0).items()})
    if FAULT == "missing":
        del gld["_gldModifyQuery"]
    wanted = [process.wanted(i) for i in range(COUNT)]
    if missing := [n for n in wanted if "_" + n not in gld]:
        said.append(f"[libGFXShared: the bundle has no {' '.join(missing)}]")
        return False
    out = thing("numbers")
    call("gldInitializeLibrary")
    call("gldGetVersion", out, out + 4, out + 8, out + 12)
    version = struct.unpack("<4I", uc.mem_read(out, 16))
    if version[:3] != (4, 1, 16) or version[3] & ~0xFF00:
        said.append(f"[libGFXShared: version {version}]")
        return False
    if result := call("gldCreateDevice", out, 1, 0):
        said.append(f"[libGFXShared: gldCreateDevice says {result}]")
        return False
    device["it"], device["loaded"] = word(out), True
    check(call("gldPopulateRendererInfo", device["it"], thing("info", 160)) == 0, "gldPopulateRendererInfo")
    return True


def common_init(a):
    it, out = things[a[0]], thing("numbers")
    check(a[2] == 2, "OpenGL ES 2")
    if not load():
        return 0
    check(call("gldChoosePixelFormat", out, thing("attributes")) == 0, "gldChoosePixelFormat")
    form = word(out)
    check(word(form + 8) & 0x100 and word(form) == 0, "a pixel format for EAGLContext")
    if not it["group"]:
        at = thing("sharegroup", contexts=0)
        check(call("gldCreateShareGroup", device["it"], out, 0) == 0, "gldCreateShareGroup")
        it["group"] = things[at] | {"at": at, "driver": word(out)}
        things[at] = it["group"]
    it["group"]["contexts"] += 1
    it["engine"], limits = thing("engine", 0x2000), thing("limits", 512)
    it["macro"] = thing("private", LAST + 64) + 16
    if result := call("gldCreateContext", it["group"]["driver"], out, form, limits, it["engine"] + STATE, 0):
        said.append(f"[GLEngine: gldCreateContext says {result}]")
        return 0
    device["contexts"] += 1
    it["driver"] = word(out)
    check(uc.mem_read(limits + 154, 2) != b"\0\0" and word(limits + 448), "the limits")
    call("gldDestroyPixelFormat", form)
    set_word(it["macro"], it["engine"])
    uc.mem_write(it["macro"] + 4, struct.pack("<I", process.trap("glengine")) * ((LAST - 20) // 4))  # GLEngine's own functions
    return a[0]


def make_current(context):
    it = things[context] if context else None
    if it and FAULT == "noflush":
        set_word(it["macro"] - 16 + 380, process.trap("nothing"))  # glFlush's place: 0x22686e4a
    set_word((uc.reg_read(OWN) & ~3) + 120, it["macro"] - 16 if it else 0)
    return 1


def end_context(it):
    it["uses"] -= 1
    if it["uses"]:
        return
    call("gldDestroyContext", it["driver"])
    it["group"]["contexts"] -= 1
    if not it["group"]["contexts"]:
        call("gldDestroyShareGroup", it["group"]["driver"])


# ---- dyld ----
def find(a):
    what = "_" + text(a[1])
    return process.names[what][0] if what in process.names else 0


def open_library(a):
    path = text(a[0])
    if path == IN_IOS:  # the bundle's own, so that it stays
        check(a[1] & 0x80, "RTLD_NODELETE")
        return 2
    return 1 if path in process.libraries else 0


def leave(a):
    if a[0]:
        said.append(f"[_exit({a[0]})]")
    m.leave(a)


INSTEAD = {
    "__exit": leave, "_mprotect": k.protect, "_dlopen": open_library, "_dlsym": find, "_CFRetain": hold, "_CFRelease": let_go,
    "_CFDictionaryCreateMutable": lambda a: thing("dictionary", values={}), "_CFDictionarySetValue": set_value,
    "_CFStringCreateWithCString": new_string,
    "_CFNumberCreate": lambda a: thing("number", value=word(a[2])),
    "_IOSurfaceCreate": new_surface, "_IOSurfaceGetBaseAddress": lambda a: things[a[0]]["base"], "_IOSurfaceGetBytesPerRow": lambda a: things[a[0]]["row"],
    "_IOSurfaceGetHeight": lambda a: things[a[0]]["height"], "_IOSurfaceGetPlaneCount": lambda a: 0, "_IOSurfaceGetSeed": lambda a: things[a[0]]["seed"],
    "_IOSurfaceLock": lock, "_IOSurfaceUnlock": unlock,
    "_objc_getClass": eagl_class, "_sel_registerName": selector, "_class_getInstanceMethod": method, "_class_getClassMethod": lambda a: 0 if FAULT == "oldtable" else method(a), "_method_setImplementation": set_method, "_objc_msgSend": send,
}
if FAULT == "refused":
    INSTEAD["_IOServiceOpen"] = lambda a: 0xE00002C2


class Phone(Process):
    """With places of its own for what isn't in a library."""
    OWN_TRAPS = {
        "glengine": lambda a: check(False, f"GLEngine's own function was called, by {process.where(uc.reg_read(LR))}"), "nothing": lambda a: 0, "commonInit": common_init, "setCurrent": lambda a: make_current(a[2]),
        "getMacro": lambda a: things[a[0]]["macro"], "texImage": lambda a: check(False, "Apple's own texImageIOSurface was called"),
    }

    def replace(self, address, by):
        if address:
            super().replace(address, by)

    def wanted(self, i):
        d = self.cache
        return d.text(d.offset(struct.unpack_from("<I", d.d, d.offset(WANTED + 4 * i))[0]))


def main():
    global process, CLASS
    began, problem = time.monotonic(), ""
    k.call(k.symbols["gpu_prepare"])
    k.driver = k.new(k.DRIVER)
    check(k.call(k.method(k.DRIVER, 90), k.driver, 0) == 1, "the driver's start")
    uc.mem_map(THINGS, ROOM)
    CLASS = thing("class")
    process = Phone.__new__(Phone)
    try:
        process.__init__(Path(TOUCHD), m.TRAPS | INSTEAD, {"FD_MESA_DEBUG": "sysmem,serialc"}, name, (SURFACES, CF, OBJC, GL), Phone.OWN_TRAPS)
        methods.update({"commonInitWithAPI:properties:": process.trap("commonInit"), "getMacroContextPrivate": process.trap("getMacro"), "setCurrentContext:": process.trap("setCurrent"),
                        "texImageIOSurface:target:internalFormat:width:height:format:type:plane:invert:": process.trap("texImage")})
        process.main("--gltest", TEST)
        problem = "main came back"
    except m.Ended:
        problem = "" if now["ended"] == 0 else f"ended with {now['ended']}"
    except (Wrong, UcError) as error:
        problem = str(error) + process.callers()
    print("\n".join(said))
    if process.output:
        print("-- its output:\n" + process.output)
    try:
        check(not problem, problem)
        check(any(line.startswith(f"gltest: {TEST}: OK") for line in said[-1:]), "the test's own result")
        if bad := [line for line in said if any(w in line for w in ("MISSING", "REFUSED", "FAILED", "BAD JOB", "[no "))]:
            check(False, bad[0])
        if TEST == "surface":
            check(any("| GL_INVALID_ENUM in glEnable" in line for line in said), "the log doesn't say where an error comes from")
        if TEST == "fixed":
            check(k.read_only and not any("COPIED" in line for line in said), "the read-only surface was copied")
        check(device["queue"] <= 2 * device["contexts"], f"Mesa waited for its thread for shaders {device['queue']} times, with {device['contexts']} contexts")
        check(not k.hw.cp["unemptied"], f"the GPU's cache wasn't emptied before {k.hw.cp['unemptied']} lists")
        for at in live:
            around(things[at])
        report = k.good(k.ask(now["client"], k.INFO))
        check(report[k.FAULTS] == report[k.RESETS] == report[k.LOST] == 0, f"the kernel part's counts {report}")
        k.call(k.method(k.CLIENT, 212), now["client"])
        k.call(k.method(k.CLIENT, 91), now["client"], k.driver)
    except (Wrong, AssertionError) as error:
        sys.exit(f"RESULT: FAILED: {error}")
    print(f"RESULT: PASSED ({report[k.JOBS]} jobs, {k.flags['flushes']} flushes of everything, {k.flags.get('pages', 0)} of a page, {len(process.threads)} threads, {device['queue']} waits for the shaders' thread, "
          f"{len(live)} surfaces left, {word(process.helpers['heap']) - 0x60000000 >> 20} MB of heap, {time.monotonic() - began:.0f} s)")


if __name__ == "__main__":
    k.run(main)
