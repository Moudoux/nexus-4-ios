"""A program for iOS 9.3.5 on the emulator, with iOS's own libraries out of dyld's shared cache.

emulate_mesa.py uses this. The libraries' real code runs, from strings and printf to C++; only what needs iOS's kernel is
replaced: memory, locks and threads by ios_helpers.c, and what the user of this class gives as `traps`. A system call that
isn't known here ends the run, so nothing is missed silently. The program is loaded as dyld would, away from its own address;
a trap can load a bundle later (load_bundle), and with `jump` it goes on somewhere else, as objc_msgSend does.
"""
import mmap
import struct
import subprocess
import sys
import tempfile
from bisect import bisect_right
from collections.abc import Callable
from pathlib import Path
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from emulate import set_word, state, uc, word
from ios_stubs import Cache
from unicorn import UC_HOOK_CODE, UC_HOOK_INTR, UC_PROT_ALL, UcError
from unicorn import arm_const as arm

CACHE = ROOT / "firmware/n94-13G36/dyld_shared_cache_armv7"
PROGRAM, BUNDLE, TRAPS, HELPERS, HEAP, HEAP_BYTES, STACK = 0x50000000, 0x54000000, 0x5E000000, 0x5F000000, 0x60000000, 0x10000000, 0x7F000000
LIBRARIES = "/usr/lib/libc++.1.dylib", "/usr/lib/libSystem.B.dylib", "/System/Library/Frameworks/IOKit.framework/Versions/A/IOKit"
KERNEL_TABLE, C_TABLE = 0x3437409C, 0x343740DC  # what libSystem's start-up (0x20029a84) gives to those of libsystem_kernel and libsystem_c
IMAGE_HANDLER = 0x204B7611  # in libdyld: what dyld calls for new images; it makes thread-local variables work
R = [arm.UC_ARM_REG_R0, arm.UC_ARM_REG_R1, arm.UC_ARM_REG_R2, arm.UC_ARM_REG_R3]
SP, LR, PC, CPSR, OWN = arm.UC_ARM_REG_SP, arm.UC_ARM_REG_LR, arm.UC_ARM_REG_PC, arm.UC_ARM_REG_CPSR, arm.UC_ARM_REG_C13_C0_3

SYSCTL = {3: 2, 25: 2, 7: 4096}  # of hw: how many processors there are, how many may be used, the size of a page


class Wrong(Exception):
    pass


def text(at: int) -> str:
    out = b""
    while b"\0" not in out:
        out += bytes(uc.mem_read(at + len(out), 64))
    return out.split(b"\0")[0].decode(errors="replace")


def stack(n: int) -> int:
    return word(uc.reg_read(SP) + 4 * n)


class Process:
    def __init__(self, program: Path, traps: dict[str, Callable[[list[int]], int | None]], environment: dict[str, str], name: str = "mesatest", libraries: tuple[str, ...] = (), own: dict[str, Callable] | None = None) -> None:
        self.name, self.more, self.loaded, self.jump = name, libraries, [], None
        self.names, self.places = {}, []
        self.files, self.folder, self.output, self.waits, self.ends = {}, None, "", 0, {}
        self.threads, self.now, self.stopped = [None], 0, None
        self.microseconds = 0
        self.load_cache()
        self.dyld = {"__NSGetExecutablePath": self.path, "_dladdr": self.about, "__dyld_register_func_for_add_image": lambda a: 0}  # the latter: __chk_init, only for checks
        self.traps = {"trap_yield": self.change, "trap_time": lambda a: self.time(), "trap_thread": self.new_thread, "trap_wrong": self.wrong, **self.dyld, **traps, **(own or {})}  # own: for no function of a library, only through trap()
        self.numbers = [*self.traps, "RETURN"]
        uc.mem_map(TRAPS, 0x1000)
        uc.hook_add(UC_HOOK_CODE, self.on_trap, begin=TRAPS, end=TRAPS + 4 * len(self.numbers) - 1)
        uc.hook_add(UC_HOOK_INTR, self.on_system_call)
        state["undefined"] = 100  # emulate.py's way of handling unknown instructions is for the bare tests
        self.registers()
        self.load_helpers()
        for name in (*self.dyld, *traps):
            self.replace(self.names[name][0], self.trap(name))
        self.choose()
        self.program = self.load(program, PROGRAM, f"/{name}")
        # memory for strings
        self.at = STACK
        uc.mem_map(STACK, 0x10000)
        self.environment = self.words(*[self.string(f"{k}={v}") for k, v in environment.items()], 0)

    # ---- memory ----
    def string(self, s: str) -> int:
        at = self.at
        self.at += len(s) + 4 & ~3
        uc.mem_write(at, s.encode() + b"\0")
        return at

    def words(self, *values: int) -> int:
        at = self.at
        self.at += 4 * len(values)
        uc.mem_write(at, struct.pack(f"<{len(values)}I", *values))
        return at

    def registers(self) -> None:
        uc.reg_write(arm.UC_ARM_REG_CP_REG, (15, 0, 0, 1, 0, 0, 2, 0xF << 20))  # NEON, which iOS has on for programs
        uc.reg_write(arm.UC_ARM_REG_FPEXC, 1 << 30)
        uc.reg_write(arm.UC_ARM_REG_FPSCR, 0x03000000)  # as iOS starts a thread: tiny numbers count as 0
        uc.mem_map(STACK - 0x100000, 0x100000)
        uc.reg_write(SP, STACK - 64)

    # ---- the libraries ----
    def load_cache(self) -> None:
        self.cache = cache = Cache(CACHE)
        uc.mem_unmap(0x2A03F000, 0x1000)  # hardware that only the bare tests use
        with CACHE.open("rb") as f:
            self.copy = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_COPY)  # changes stay in this process
        import ctypes
        host = ctypes.addressof(ctypes.c_char.from_buffer(self.copy))
        self.start = cache.maps[0][0]
        for start, size, at in cache.maps:
            uc.mem_map_ptr(start, size, UC_PROT_ALL, host + at)
        uc.mem_map(0xFFFF4000, 0x1000)  # what iOS's kernel shows all programs; 0x20: the processor can do
        uc.mem_write(0xFFFF4020, struct.pack("<I", 0x02000000 | 2 << 16 | 1 << 8 | 1 << 9 | 1 << 10))  # two of them, NEON, VFP; the rest is only for speed
        for at, value in {0x22: 2, 0x24: 12, 0x37: 12}.items():  # and pages of 1 << 12 bytes: 0x20578700 and 0x20578738
            uc.mem_write(0xFFFF4000 + at, bytes([value]))
        self.libraries, self.images = {}, {}
        for library in (*LIBRARIES, *self.more):
            self.exports(library)

    def exports(self, library: str) -> dict[str, tuple[int, int]]:
        """name: (address, its chooser's or 0); a chooser picks the function that fits the processor"""
        if library in self.libraries:
            return self.libraries[library]
        found = self.libraries[library] = {}
        for name, (where, flags, place, other) in self.cache.exports(library).items():
            base = self.images.get(where) or self.images.setdefault(where, self.address(where))
            if flags & 8:
                source = self.reexported(where, place)
                found[name] = self.exports(source).get(other or name) if source else None
            else:
                found[name] = place + (0 if flags & 3 == 2 else base), base + other if flags & 16 else 0
        for name, about in found.items():
            if about:
                self.names.setdefault(name, about)
        self.places = sorted({(a & ~1, n) for n, (a, _) in self.names.items()})
        return found

    def address(self, library: str) -> int:
        offset = self.cache.images[library]
        return next(start + offset - at for start, size, at in self.cache.maps if at <= offset < at + size)

    def reexported(self, library: str, number: int) -> str | None:
        d, at = self.cache.d, self.cache.images[library]
        count, at = struct.unpack_from("<I", d, at + 16)[0], at + 28
        for _ in range(count):
            command, size = struct.unpack_from("<II", d, at)
            if command in (0xC, 0x80000018, 0x8000001F, 0x20, 0x80000023):
                number -= 1
                if not number:
                    return self.cache.text(at + struct.unpack_from("<I", d, at + 8)[0])
            at += size
        return None

    def choose(self) -> None:
        """Fill in the pointers to functions that are chosen when they are first used: their own, then those of the libraries that use them."""
        chosen = {}
        for name, (address, chooser) in self.names.items():
            if chooser and name not in self.replaced and "dispatch" not in name and "voucher" not in name:
                code = struct.unpack("<4I", uc.mem_read(address, 16))
                if code[:3] != (0xE59FC004, 0xE08FC00C, 0xE59CF000):
                    raise Wrong(f"{name} isn't a stub")
                chosen[name] = self.call(chooser)
                set_word(address + 12 + code[3], chosen[name])
        chosen |= {name: address for name, address in self.replaced.items() if self.names[name][1]}
        d = self.cache.d
        for library in self.images:
            at = self.cache.images[library]
            count, at, segments = struct.unpack_from("<I", d, at + 16)[0], at + 28, []
            for _ in range(count):
                command, size = struct.unpack_from("<II", d, at)
                if command == 1:
                    segments.append(struct.unpack_from("<I", d, at + 24)[0])
                elif command == 0x80000022:
                    start, length = struct.unpack_from("<2I", d, at + 32)
                    for place, name, _, _ in self.bindings(d[start:start + length], segments):
                        if name in chosen:
                            set_word(place, chosen[name])
                at += size

    # ---- ios_helpers.c ----
    def trap(self, name: str) -> int:
        return TRAPS + 4 * self.numbers.index(name) | 1

    def load_helpers(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            elf, raw = Path(folder) / "helpers.elf", Path(folder) / "helpers.bin"
            subprocess.run(["arm-none-eabi-gcc", "-std=gnu2x", "-mthumb", "-mcpu=cortex-a9", "-mfloat-abi=soft", "-mlong-calls", "-O2", "-Wall", "-Wextra", "-Werror", "-ffreestanding",
                            "-fno-builtin", "-fno-tree-loop-distribute-patterns", "-nostdlib", "-Wl,-N,-e,0", f"-Wl,-Ttext={HELPERS:#x}", "-Wl,--no-warn-rwx-segments",
                            *(f"-Wl,--defsym={n}={self.trap(n):#x}" for n in ("trap_yield", "trap_time", "trap_thread", "trap_wrong")),
                            "-o", elf, ROOT / "probe/ios_helpers.c"], check=True)
            subprocess.run(["arm-none-eabi-objcopy", "-O", "binary", elf, raw], check=True)
            lines = subprocess.run(["arm-none-eabi-readelf", "-sW", elf], check=True, capture_output=True, text=True).stdout.splitlines()
            self.helpers = {f[7]: int(f[1], 16) for line in lines if len(f := line.split()) == 8 and f[4] == "GLOBAL"}
            uc.mem_map(HELPERS, 0x10000)
            uc.mem_write(HELPERS, raw.read_bytes())
        uc.mem_map(HEAP, HEAP_BYTES)
        set_word(self.helpers["heap"], HEAP)
        set_word(self.helpers["heap_end"], HEAP + HEAP_BYTES)
        self.replaced = {}
        for name, address in self.helpers.items():
            if name.startswith("ios_"):
                self.replaced["_" + name[4:]] = address
                self.replace(self.names["_" + name[4:]][0], address)
        uc.reg_write(OWN, self.call(self.helpers["new_thread"]) + 44 * 4)

    def replace(self, address: int, by: int) -> None:
        """Write a jump over the start of a function."""
        at = address & ~1
        if address & 1:
            code = (b"\x00\xbf" if at % 4 else b"") + bytes.fromhex("dff800f0") + struct.pack("<I", by)
        else:
            code = bytes.fromhex("04f01fe5") + struct.pack("<I", by)
        uc.mem_write(at, code)

    # ---- the program, as dyld loads it ----
    def load(self, path: Path, base: int, name: str) -> SimpleNamespace:
        """name: its path in iOS"""
        d, entry, end = path.read_bytes(), 0, 0
        magic, _, _, _, commands = struct.unpack_from("<5I", d)
        assert magic == 0xFEEDFACE
        at, segments, libraries, info, starts, first = 28, [], [], None, [], None
        for _ in range(commands):
            command, size = struct.unpack_from("<2I", d, at)
            if command == 1:
                address, room, offset, length, _, _, count, _ = struct.unpack_from("<8I", d, at + 24)
                segments.append(address)
                if d[at + 8:at + 18] != b"__PAGEZERO":
                    first = address if first is None else first
                    uc.mem_map(base + address, room + 0xFFF & ~0xFFF)
                    uc.mem_write(base + address, d[offset:offset + length])
                    end = max(end, base + address + room)
                starts += [struct.unpack_from("<2I", d, at + 56 + 68 * n + 32) for n in range(count) if d[at + 56 + 68 * n + 56] == 9]
            elif command == 0xC:
                libraries.append(d[at + 24:d.index(b"\0", at + 24)].decode())
            elif command == 0x80000022:
                info = struct.unpack_from("<10I", d, at + 8)
            elif command == 0x80000028:
                entry = struct.unpack_from("<Q", d, at + 8)[0]
            at += size
        starts = [word(base + a + 4 * i) + base for a, s in starts for i in range(s // 4)]
        segments = [base + s for s in segments]
        for place in self.places_of(d[info[0]:info[0] + info[1]], segments):
            set_word(place, word(place) + base)
        exports = [self.exports(name) for name in libraries]
        for start, size in (info[2:4], info[6:8]):
            for place, name, library, plus in self.bindings(d[start:start + size], segments):
                known = exports[library - 1].get(name)
                if not known:
                    raise Wrong(f"{name} isn't in {libraries[library - 1]}")
                set_word(place, known[0] + plus)
        assert not info[5], "weak names"
        map_ = Path(f"{path}.map")
        lines = map_.read_text(errors="replace").split("# Symbols:")[1].splitlines() if map_.exists() else []
        self.places = sorted(self.places + [(base + int(f[0], 16), f[3]) for line in lines if (f := line.split("\t", 2)) and len(f) == 3
                                            and f[0].startswith("0x") and (f := [f[0], f[1], "", f[2].split("] ", 1)[-1]])])
        image = SimpleNamespace(header=base + first, end=end, entry=base + first + entry, starts=starts, name=name)
        self.loaded.append(image)
        return image

    def begin(self, image: SimpleNamespace) -> None:
        """What dyld does with a new one: thread-local variables, then its constructors."""
        self.call(IMAGE_HANDLER, 40, 1, self.words(image.header, self.string(image.name), 0))
        for function in image.starts:
            self.call(function, *self.arguments)

    def load_bundle(self, path: Path, name: str) -> SimpleNamespace:
        image = self.load(path, BUNDLE, name)
        self.begin(image)
        return image

    @staticmethod
    def leb(d: bytes, at: int, signed: bool = False) -> tuple[int, int]:
        value = shift = 0
        while True:
            value |= (d[at] & 127) << shift
            shift += 7
            at += 1
            if d[at - 1] < 128:
                return value - (1 << shift) * (signed and d[at - 1] >> 6 & 1), at

    def places_of(self, d: bytes, segments: list[int]) -> list[int]:
        """The words that hold addresses of the program itself."""
        places, at, place = [], 0, 0
        while at < len(d):
            op, small = d[at] & 0xF0, d[at] & 15
            at += 1
            count = skip = 0
            if op == 0x00:
                break
            if op == 0x20:
                more, at = self.leb(d, at)
                place = segments[small] + more
            elif op == 0x30:
                more, at = self.leb(d, at)
                place = place + more & 0xFFFFFFFF
            elif op == 0x40:
                place += 4 * small
            elif op == 0x50:
                count = small
            elif op == 0x60:
                count, at = self.leb(d, at)
            elif op == 0x70:
                count = 1
                skip, at = self.leb(d, at)
            elif op == 0x80:
                count, at = self.leb(d, at)
                skip, at = self.leb(d, at)
            else:
                assert op == 0x10 and small == 1, "only pointers"
            for _ in range(count):
                places.append(place)
                place = place + 4 + skip & 0xFFFFFFFF
        return places

    def bindings(self, d: bytes, segments: list[int]) -> list[tuple[int, str, int, int]]:
        found, at, place, name, library, plus = [], 0, 0, "", 0, 0
        while at < len(d):
            op, small = d[at] & 0xF0, d[at] & 15
            at += 1
            count, skip = 0, 0
            if op == 0x10:
                library = small
            elif op == 0x20:
                library, at = self.leb(d, at)
            elif op == 0x30:  # the program itself, or anywhere
                library = 0
            elif op == 0x40:
                end = d.index(b"\0", at)
                name, at = d[at:end].decode(), end + 1
            elif op == 0x60:
                plus, at = self.leb(d, at, True)
            elif op == 0x70:
                more, at = self.leb(d, at)
                place = segments[small] + more
            elif op == 0x80:
                more, at = self.leb(d, at)
                place = place + more & 0xFFFFFFFF
            elif op == 0x90:
                count = 1
            elif op == 0xA0:
                count = 1
                skip, at = self.leb(d, at)
            elif op == 0xB0:
                count, skip = 1, small * 4
            elif op == 0xC0:
                count, at = self.leb(d, at)
                skip, at = self.leb(d, at)
            else:
                assert op in (0x00, 0x50), f"binding {op:#x}"
            for _ in range(count):
                found.append((place, name, library, plus))
                place = place + 4 + skip & 0xFFFFFFFF
        return found

    def where(self, address: int) -> str:
        i = bisect_right(self.places, (address & ~1, "~")) - 1
        plus = (address & ~1) - self.places[i][0]
        return f"{address:#x} ({self.places[i][1]}+{plus:#x})" if i >= 0 and plus < 1 << 20 else f"{address:#x}"

    def callers(self) -> str:
        """iOS's own code and ours keep a chain of frames in r7."""
        found, frame = [self.where(uc.reg_read(PC)), self.where(uc.reg_read(LR))], uc.reg_read(arm.UC_ARM_REG_R7)
        while len(found) < 16 and frame and not frame & 3:
            try:
                frame, back = word(frame), word(frame + 4)
            except UcError:
                break
            found.append(self.where(back))
        registers = " ".join(f"{n}={uc.reg_read(getattr(arm, f'UC_ARM_REG_{n.upper()}')):x}" for n in [*(f"r{i}" for i in range(13)), "sp"])
        return "".join(f"\n    {f}" for f in [*found, registers])

    # ---- running ----
    def on_trap(self, uc, address, size, data) -> None:
        self.stopped = address
        uc.emu_stop()

    def call(self, function: int, *arguments: int) -> int:
        """Run a function to its end, with all threads that it starts."""
        for register, value in zip(R, arguments):
            uc.reg_write(register, value)
        uc.reg_write(LR, self.trap("RETURN"))
        pc = function
        while True:
            self.stopped, self.problem = None, None
            uc.emu_start(pc, 0, timeout=100_000_000)
            if self.problem:
                raise Wrong(self.problem)
            if self.stopped is None:
                raise Wrong(f"no end, at {self.where(uc.reg_read(PC))}")
            name = self.numbers[(self.stopped - TRAPS) // 4]
            if name == "RETURN":
                return uc.reg_read(R[0])
            pc = uc.reg_read(LR)
            if name not in ("trap_yield", "trap_time"):
                self.waits = 0
            thread = self.now
            result = self.traps[name]([uc.reg_read(r) for r in R])
            if self.jump:  # with the registers as they are
                pc, self.jump = self.jump, None
                continue
            if thread != self.now:  # another one goes on
                pc = self.next
                continue
            uc.reg_write(R[0], (result or 0) & 0xFFFFFFFF)

    def main(self, *arguments: str) -> int:
        path = f"/{self.name}"
        names = self.words(*[self.string(a) for a in (path, *arguments)], 0)
        count, apple = 1 + len(arguments), self.words(self.string(f"executable_path={path}"), 0)
        variables = self.words(self.program.header, *(self.words(v) for v in (count, names, self.environment, self.string(self.name))))
        self.arguments = count, names, self.environment, apple
        self.call(self.names["___libkernel_init"][0], KERNEL_TABLE, self.environment, apple, variables)
        self.call(self.names["__libc_initializer"][0], C_TABLE, self.environment, apple, variables)
        assert uc.mem_read(IMAGE_HANDLER & ~1, 2) == b"\xf0\xb5"
        self.begin(self.program)
        return self.call(self.program.entry, *self.arguments)

    def time(self) -> int:
        return self.microseconds + state["reads"] // 8 * 206 * 4 // 27 & 0xFFFFFFFF

    # ---- threads: each runs until it has to wait ----
    def change(self, a: list[int]) -> None:
        self.microseconds += a[0] + 1
        self.waits += 1
        if self.waits > 100000:
            raise Wrong("all threads wait: " + ", ".join(self.where(t[1]) for t in self.threads if t) + f", {self.where(uc.reg_read(LR))}")
        if len(self.threads) > 1:
            self.threads[self.now] = uc.context_save(), uc.reg_read(LR)
            self.now = (self.now + 1) % len(self.threads)
            context, self.next = self.threads[self.now]
            uc.context_restore(context)

    def new_thread(self, a: list[int]) -> None:
        here = uc.context_save()
        uc.reg_write(SP, a[2])
        uc.reg_write(OWN, a[0])
        uc.reg_write(arm.UC_ARM_REG_FPSCR, 0x03000000)
        self.threads.append((uc.context_save(), a[1]))
        uc.context_restore(here)

    def path(self, a: list[int]) -> int:
        uc.mem_write(a[0], f"/{self.name}\0".encode())
        return 0

    def about(self, a: list[int]) -> int:
        """dladdr: whose address this is"""
        for image in self.loaded:
            if image.header <= a[0] < image.end:
                uc.mem_write(a[1], struct.pack("<4I", self.string(image.name), image.header, 0, 0))
                return 1
        return 0

    def wrong(self, a: list[int]) -> None:
        raise Wrong(f"{text(a[0])}: {a[1]:#x}, by {self.where(uc.reg_read(LR))}, SP {uc.reg_read(SP):#x}")

    # ---- iOS's kernel, as far as the libraries ask it ----
    def on_system_call(self, uc, number, data) -> None:
        what = uc.reg_read(arm.UC_ARM_REG_R12)
        a = [uc.reg_read(r) for r in R]
        result, error = self.system_call(what if what < 1 << 31 else what - (1 << 32), a)
        uc.reg_write(R[0], (error or result) & 0xFFFFFFFF)
        cpsr = uc.reg_read(CPSR)
        uc.reg_write(CPSR, cpsr | 1 << 29 if error else cpsr & ~(1 << 29))

    def system_call(self, number: int, a: list[int]) -> tuple[int, int]:
        if number in (4, 397):  # write
            data = bytes(uc.mem_read(a[1], a[2]))
            if a[0] in (1, 2):
                self.output += data.decode(errors="replace")
            elif a[0] in self.files:
                self.files[a[0]].write(data)
            else:
                return 0, 9
            return a[2], 0
        if number in (5, 398):  # open; only below /rd/, which is self.folder
            path = text(a[0])
            if path == "/dev/null":
                self.files[3 + len(self.files)] = open(path, "wb")
                return 2 + len(self.files), 0
            if self.folder and path.startswith("/rd/") and "/" not in path[4:]:
                self.files[3 + len(self.files)] = (self.folder / path[4:]).open("wb")
                return 2 + len(self.files), 0
            self.output += f"[no file {path}]\n"
            return 0, 2
        if number in (6, 399):  # close
            self.files[a[0]].close()
            return 0, 0
        if number in (92, 406) and a[0] in self.files and a[1] in (0, 1, 2, 3, 4, 67):  # fcntl: another number for the same file, or flags
            if a[1] not in (0, 67):
                return 0, 0
            self.files[3 + len(self.files)] = self.files[a[0]]
            return 2 + len(self.files), 0
        if number == 46:  # sigaction: all as at the start
            if a[2]:
                uc.mem_write(a[2], bytes(12))
            return 0, 0
        if number == 199:  # lseek: only to where it is
            uc.reg_write(R[1], 0)
            return self.files[a[0]].tell(), 0
        if number == 20:
            return 100, 0
        if number == -18:  # mach_port_deallocate
            return 0, 0
        if number in (24, 25, 43, 47, 327):  # getuid and the like: touchd runs as root; issetugid
            return 0, 0
        if number == 194 and a[0] & 0xFFF == 8:  # getrlimit: how many files a program may open
            uc.mem_write(a[1], struct.pack("<2Q", 256, 256))
            return 0, 0
        if number in (54, 189, 339, 33):  # ioctl, fstat, access: not for these
            return 0, 25
        if number == -3:  # mach_absolute_time, 24 a microsecond
            ticks = self.time() * 24
            uc.reg_write(R[1], ticks >> 32)
            return ticks & 0xFFFFFFFF, 0
        if number == -89:
            uc.mem_write(a[0], struct.pack("<2I", 125, 3))
            return 0, 0
        if number == -31 and word(a[0] + 20) in (206, 3418):  # mach_msg: the C library asks for a clock and a semaphore
            uc.mem_write(a[0], struct.pack("<10I", 0x80001200, 40, 0, word(a[0] + 12), 0, word(a[0] + 20) + 100, 1, 0x1F03, 0, 17 << 16))
            return 0, 0
        if number == -31:
            self.problem = f"message {word(a[0] + 20)} to the kernel"
            uc.emu_stop()
            return 0, 0
        if number in (-26, -27, -28, -29):  # ports: for answers, the thread, the program, the computer
            return -number << 8 | 3, 0
        if number in (-10, -15) and not a[3]:  # mach_vm_allocate, mach_vm_map
            unit = max(4096, uc.reg_read(arm.UC_ARM_REG_R4) + 1 if number == -15 else 0)
            at = word(self.helpers["heap"]) + unit - 1 & ~(unit - 1)
            set_word(self.helpers["heap"], at + (a[2] + 4095 & ~4095))
            uc.mem_write(a[1], struct.pack("<Q", at))
            return 0, 0
        if number == 202 and a[1] == 2 and word(a[0]) == 6 and word(a[0] + 4) in SYSCTL:
            set_word(a[2], SYSCTL[word(a[0] + 4)])
            return 0, 0
        self.problem = f"system call {number} ({', '.join(hex(v) for v in a)}) from {self.where(uc.reg_read(LR))}"
        uc.emu_stop()
        return 0, 0


__all__ = ["Process", "UcError", "Wrong", "stack", "text"]
