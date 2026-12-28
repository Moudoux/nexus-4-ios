#!/usr/bin/env python3
"""Make the functions that take GLEngine's place in the table of iOS's OpenGL contexts.

    python3 -I user/gl/gl_table.py firmware/n94-13G36/dyld_shared_cache_armv7 OUTPUT.h

EAGLContext's private memory has a table with a pointer for every OpenGL function; Apple's gl...() and QuartzCore both jump through it, with
GLEngine's context as an extra first argument. Where each function's pointer lies is read from the code of Apple's own gl...() in
OpenGLES.framework, the arguments come from Khronos's registry in Mesa. The result is compared with 5420Xnu's table, and with the
places that QuartzCore uses.
"""
import re
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from ios_stubs import Cache

SRC, MESA = ROOT / "firmware/build/mesa-src/src/mesa/glapi/glapi", ROOT / "firmware/build/mesa-ios/src/mesa/glapi"
THEIRS = ROOT / "reference/5420Xnu/gpu/ios-gl/gl_disp_entries.h"
OPENGL = "/System/Library/Frameworks/OpenGLES.framework/OpenGLES"
QUARTZ = "/System/Library/Frameworks/QuartzCore.framework/QuartzCore"
ENGINE = 16  # where GLEngine's context is in the private memory, right before the table
TLS = 120    # the thread's current EAGLContext memory
# Not simply Mesa's function of that name; gl_glue.c has them.
OURS = """Flush Finish FramebufferParameteriAPPLE GetError GetString DeleteProgram ShaderSource CompileShader LinkProgram TexImage2D TexSubImage2D BindTexture DeleteTextures
    GenFencesAPPLE DeleteFencesAPPLE SetFenceAPPLE IsFenceAPPLE TestFenceAPPLE FinishFenceAPPLE TestObjectAPPLE FinishObjectAPPLE
    FenceSync ClientWaitSync WaitSync DeleteSync IsSync GetSynciv""".split()
# Only names for a debugger, so nothing to do.
NOTHING = "InsertEventMarkerEXT PushGroupMarkerEXT PopGroupMarkerEXT LabelObjectEXT GetObjectLabelEXT".split()
SUFFIXES = ("OES", "EXT", "APPLE")
# Different functions in one place, which ours has to tell apart. Any other pair stops the build.
TOGETHER = {"DeleteProgram": {"DeleteShader"}, "DiscardFramebufferEXT": {"InvalidateFramebuffer"}, "InvalidateFramebuffer": {"DiscardFramebufferEXT"}}


def code(cache: Cache, address: int, size: int) -> list[tuple[int, str, str]]:
    with tempfile.NamedTemporaryFile() as f:
        at = cache.offset(address)
        f.write(cache.d[at:at + size])
        f.flush()
        text = subprocess.run(["arm-none-eabi-objdump", "-D", "-b", "binary", "-m", "arm", "-M", "force-thumb", f"--adjust-vma={address:#x}", f.name],
                              check=True, capture_output=True, text=True).stdout
    lines = (line.split("\t") for line in text.splitlines())
    return [(int(c[0].strip(" :"), 16), c[2].split(".")[0], c[3].split("@")[0].strip() if len(c) > 3 else "") for c in lines if len(c) > 2]


def address_of(cache: Cache, offset: int) -> int:
    return next(start + offset - at for start, size, at in cache.maps if at <= offset < at + size)


LOAD = re.compile(r"(\w+), \[(\w+)(?:, (?:#(\d+)|(\w+)))?\]")


def load(args: str, numbers: dict[str, int]) -> tuple[str, str, int] | None:
    """What an ldr puts where: register, from which register, offset. Above 4095 the offset is itself in a register."""
    m = LOAD.fullmatch(args)
    offset = m and (int(m[3] or 0) if not m[4] else numbers.get(m[4]))
    return None if offset is None else (m[1], m[2], offset)


def remember(op: str, args: str, numbers: dict[str, int]) -> None:
    to, _, value = args.partition(", #")
    numbers.pop(args.split(",")[0], None)
    if op in ("mov", "movw") and value.isdecimal():
        numbers[to] = int(value)


def places(cache: Cache) -> dict[str, int]:
    """Offset in the private memory for every gl...() of Apple's."""
    header = cache.images[OPENGL]
    start = address_of(cache, header)
    names = {name: start + value[2] & ~1 for name, value in cache.exports(OPENGL).items() if re.match(r"_gl[A-Z]", name) and value[0] == OPENGL}
    found, limits = {}, sorted(names.values())
    for name, address in names.items():
        after = next((a for a in limits if a > address), address + 0x80)
        memory, at, numbers = None, set(), {}
        for _, op, args in code(cache, address, min(after - address, 0x100)):
            m = load(args, numbers) if op == "ldr" else None
            if m and m[2] == TLS:
                memory = m[0]
            elif m and m[1] == memory and m[2] > ENGINE:
                at.add(m[2])
            elif not m and op[:3] != "str":
                remember(op, args, numbers)
        if len(at) == 1:
            found[name[3:]] = at.pop()
        else:
            print(f"{name}: no single place, {sorted(at)}")
    return found


def registry() -> dict[str, tuple[str, list[tuple[str, str]]]]:
    """Result and arguments (type, name) of every function."""
    known = {}
    for command in ET.parse(SRC / "registry/gl.xml").getroot().find("commands"):
        proto = command.find("proto")
        name = proto.find("name").text
        whole = "".join(proto.itertext())
        arguments = []
        for p in command.findall("param"):
            text, own = "".join(p.itertext()).strip(), p.find("name").text
            arguments.append((text[:text.rindex(own)].strip(), own))
        known[name[2:]] = (whole[:whole.rindex(name)].strip(), arguments)
    # Apple's own, not in the registry
    known["FramebufferParameteriAPPLE"] = "void", [("GLenum", "target"), ("GLenum", "pname"), ("GLint", "param")]
    known["GetFramebufferParameteriAPPLE"] = "void", [("GLenum", "target"), ("GLenum", "pname"), ("GLint *", "params")]
    return known


def mesa_names() -> set[str]:
    out = subprocess.run(["llvm-nm", "--defined-only", MESA / "shared-glapi/libglapi.a", MESA / "glapi/libglapi_bridge.a"], check=True, capture_output=True, text=True).stdout
    return {n[3:] for n in re.findall(r" T (_gl[A-Z]\w*)", out)}


def quartz_places(cache: Cache) -> set[int]:
    """Offsets from the private memory that QuartzCore's GLContext jumps to: its field 1576 points to that memory + ENGINE."""
    header = cache.images[QUARTZ]
    size, at, text = 0, header + 28, None
    for _ in range(int.from_bytes(cache.d[header + 16:header + 20], "little")):
        kind, size = (int.from_bytes(cache.d[at + 4 * i:at + 4 * i + 4], "little") for i in (0, 1))
        if kind == 1 and cache.d[at + 8:at + 14] == b"__TEXT":
            text = [int.from_bytes(cache.d[at + 24 + 4 * i:at + 28 + 4 * i], "little") for i in range(2)]
        at += size
    used, holder, numbers = set(), set(), {}
    for _, op, args in code(cache, text[0], text[1]):
        to = args.split(",")[0]
        if op == "push" or op == "pop" and "pc" in args:
            holder.clear()
        m = load(args, numbers) if op == "ldr" else None
        if m:
            if m[1] in holder and m[2]:
                used.add(m[2] + ENGINE)
            holder.discard(to)
            if m[2] == 1576:
                holder.add(to)
        elif op[:2] not in ("bl", "st", "cm", "ts", "vs", "cb", "it", "vm") and op[:1] != "b":  # another value in that register
            holder.discard(to)
        if op[:2] == "bl":  # a call keeps only these
            holder &= {"r4", "r5", "r6", "r8", "sl", "fp"}
        elif op[:2] not in ("st", "cm"):
            remember(op, args, numbers)
    return used


def main(cache_path: Path, output: Path) -> None:
    cache = Cache(cache_path)
    here, types, mesa = places(cache), registry(), mesa_names()
    theirs = {m[2]: int(m[1], 16) for m in re.finditer(r"\{ (0x\w+), .*/\* _gl(\w+) \*/", THEIRS.read_text())}
    different = {n: (here.get(n), at) for n, at in theirs.items() if here.get(n) != at}
    print(f"{len(here)} functions, {len(set(here.values()))} places; 5420Xnu has {len(theirs)}, different: {different or 'none'}")
    extra = {n: at for n, at in here.items() if at not in theirs.values()}
    print(f"places 5420Xnu leaves to GLEngine: {extra or 'none'}")

    lines, table, missing = [], {}, []
    for name, at in sorted(here.items(), key=lambda x: (x[1], x[0].endswith(SUFFIXES), x[0])):
        if at in table:  # the same function under another name
            plain = {next((n[:-len(s)] for s in SUFFIXES if n.endswith(s)), n) for n in (name, table[at])}
            if len(plain) > 1 and name not in TOGETHER.get(table[at], ()):
                sys.exit(f"{name} and {table[at]} are in the same place, {at}")
            continue
        base = next((name[:-len(s)] for s in SUFFIXES if name.endswith(s) and name not in OURS), name)
        target = f"our_{base if base in OURS else name}" if {base, name} & set(OURS) else next((f"gl{n}" for n in (name, base) if n in mesa), None)
        result, arguments = types.get(name) or types[base]
        passed = ", ".join(n for _, n in arguments)
        if target is None and name not in NOTHING:
            missing.append(name)
        lines.append(f"static {result} t_{name}(void *engine{''.join(f', {t} {n}' for t, n in arguments)}) {{")
        if name in NOTHING:
            lines += [f"    (void){n};" for _, n in [("", "engine"), *arguments]]
        else:
            nothing = "return;" if result == "void" else f"return ({result})0;"
            lines.append(f"    if (!enter(engine)) {nothing}")
            if target:
                lines.append(f"    {'' if result == 'void' else 'return '}{target}({passed});")
            else:
                lines += [f"    (void){n};" for _, n in arguments]
                lines += [f'    not_there("{name}");'] + ([] if result == "void" else [f"    {nothing}"])
        lines.append("}")
        table[at] = name
    quartz = quartz_places(cache)
    unknown = {at for at in quartz if at not in table}
    print(f"QuartzCore uses {len(quartz)} places, not in the table: {sorted(unknown) or 'none'}, there but empty: {sorted(table[a] for a in quartz if a in table and table[a] in missing) or 'none'}")
    print(f"those: {' '.join(sorted(table[a] for a in quartz))}")
    print(f"not in Mesa: {', '.join(missing) or 'none'}")
    lines.append("static const struct { uint16_t at; void *function; } table[] = {")
    lines += [f"    {{{at}, (void *)t_{name}}}," for at, name in sorted(table.items())] + ["};"]
    output.write_text("/* Made by user/gl/gl_table.py: a function for every place in the table of an EAGLContext. */\n" + "\n".join(lines) + "\n")
    print(f"{output}: {len(table)} functions")
    if different or unknown:
        sys.exit("the tables don't agree")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(Path(sys.argv[1]), Path(sys.argv[2]))
