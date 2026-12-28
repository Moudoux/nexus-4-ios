#!/usr/bin/env python3
"""Build and sign the programs of ours that run in iOS.

    python3 -I user/build.py OUTPUT [--gpu [--mesa=TEST,TEST... [--debug=sysmem,serialc/gmem]] [--gl=TEST,TEST...]]

Makes OUTPUT (touchd.c, for armv7 and iOS 9; with --gpu it also starts the GPU test, gputest.c) and OUTPUT.cdhash, the hash for the kernel's trust cache. Needs clang and
Apple's linker (package cctools). There is no SDK: the libraries are linked against stand-ins that only have the names.
Signed with m0xnu's codesign.py (GPL-3.0). With --mesa the GPU test then runs those tests of user/mesatest.c, which has to be in
the root file system (tools/patch_rootfs.py), with --debug as FD_MESA_DEBUG; several of these, with / between them, run all tests once with each.
--gl runs those of gltest.c, through iOS's own OpenGL and our bundle for it (user/gl/build_program.py bundle).
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
CODESIGN = HERE.parent / "reference/m0xnu/tools/codesign.py"
CLANG = ("clang", "--target=armv7-apple-ios9.0", "-mthumb", "-Os", "-Wall", "-Wextra", "-Werror", "-fno-stack-protector")
LINK = ("x86_64-apple-darwin-ld", "-arch", "armv7", "-ios_version_min", "9.0")
CF = "/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation"
IOKIT = "/System/Library/Frameworks/IOKit.framework/Versions/A/IOKit"
# The linker insists on a library to link to, except for this one, so the others get it.
FIRST = "/usr/lib/system/libsystem_kernel.dylib"
LIBRARIES = {
    FIRST: "nothing",
    "/usr/lib/libSystem.B.dylib": "dyld_stub_binder sysctlbyname usleep fork setsid setpriority memset memcpy _exit",
    CF: "kCFBooleanTrue kCFTypeDictionaryKeyCallBacks kCFTypeDictionaryValueCallBacks CFDictionaryCreateMutable CFDictionarySetValue "
        "CFDataCreate CFStringCreateWithCString CFNumberCreate",
    IOKIT: "IOHIDUserDeviceCreate IOHIDUserDeviceHandleReport",
}
GPU_LIBRARIES = {
    "/usr/lib/libSystem.B.dylib": " mach_task_self_ mmap mprotect kill waitpid mach_absolute_time mach_timebase_info execve __udivsi3 __umodsi3",
    IOKIT: " IOServiceMatching IOServiceGetMatchingService IORegistryCreateIterator IOIteratorNext IOObjectConformsTo IOServiceOpen "
           "IOConnectCallScalarMethod IOConnectMapMemory",
}


def run(*command: str | Path) -> str:
    return subprocess.run([str(c) for c in command], check=True, stdout=subprocess.PIPE, text=True).stdout


GL_LIBRARIES = {
    "/usr/lib/libSystem.B.dylib": " mach_task_self_ mmap mprotect dlopen dlsym dlerror getprogname vsnprintf strcmp pthread_create pthread_join __umodsi3",
    CF: " CFRelease",
}


def main(output: Path, gpu: bool, mesa: str, debug: str, gl: str) -> None:
    with tempfile.TemporaryDirectory() as folder:
        work = Path(folder)
        stubs: list[Path] = []
        for name, symbols in LIBRARIES.items():
            stub = work / Path(name).name
            names = [("" if s.startswith("dyld") else "_") + s for s in (symbols + GPU_LIBRARIES.get(name, "") * gpu + GL_LIBRARIES.get(name, "") * bool(gl)).split()]
            names = list(dict.fromkeys(names))
            stub.with_suffix(".s").write_text(".text\n" + "".join(f".globl {n}\n.p2align 2\n{n}:\n.long 0\n" for n in names))
            run(*CLANG[:2], "-c", stub.with_suffix(".s"), "-o", stub.with_suffix(".o"))
            run(*LINK, "-dylib", "-install_name", name, "-o", stub, stub.with_suffix(".o"), *stubs[:1])
            stubs.append(stub)
        objects = []
        for source in ["touchd", *["gputest"] * gpu, *["gltest"] * bool(gl)]:
            objects.append(work / f"{source}.o")
            tests = ["-DMESA_TESTS=" + ",".join(f'"{t}"' for t in mesa.split(",")), "-DMESA_DEBUG=" + ",".join(f'"{d}"' for d in debug.split("/"))] if mesa else []
            flags = ["-DGPUTEST"] * gpu + tests + ["-DGLTEST", "-DGL_TESTS=" + ",".join(f'"{t}"' for t in gl.split(","))] * bool(gl) + ["-fno-builtin"] * (source != "touchd")  # no loops turned into memset_pattern16
            run(*CLANG, *flags, f"-I{HERE.parent / 'xnu'}", "-c", HERE / f"{source}.c", "-o", objects[-1])
        run(*LINK, "-execute", "-pie", "-o", output, *objects, *stubs[1:])
    output.with_suffix(".cdhash").write_text(run(
        sys.executable, "-I", CODESIGN, output, "--ident", "nexus-4-ios.touchd", "--ent", HERE / "touchd.entitlements"))
    print(f"{output}: {output.stat().st_size} bytes, directory hash {output.with_suffix('.cdhash').read_text().strip()}")


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("output", type=Path)
    ap.add_argument("--gpu", action="store_true")
    ap.add_argument("--mesa", default="")
    ap.add_argument("--debug", default="sysmem,serialc")
    ap.add_argument("--gl", default="")
    a = ap.parse_args()
    assert a.gpu or not (a.mesa or a.gl), "--mesa and --gl need --gpu"
    main(a.output, a.gpu, a.mesa, a.debug, a.gl)
