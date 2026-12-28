#!/usr/bin/env python3
"""Build a program with Mesa in it, for iOS 9 or for this computer.

    python3 -I user/gl/build_program.py ios|host OUTPUT SOURCE.c... [-DNAME...]
    python3 -I user/gl/build_program.py bundle OUTPUT [-DNAME...]

ios needs user/gl/build_mesa.sh first. The linker refuses functions that iOS 9.3.5 doesn't have. Signed like touchd (user/build.py),
with OUTPUT.cdhash for the kernel's trust cache. host uses the libraries of firmware/build/mesa-host (docs/NOTES.md) and
tools/analysis/mesa_kernel.c as the kernel part. bundle makes the driver for iOS's own OpenGL (gl_driver.c, gl_glue.c). A SOURCE called drm.c is used in place of ours.
"""
import json
import os
import shlex
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BUILD, GL, MESA = ROOT / "firmware/build", ROOT / "user/gl", "firmware/build/mesa-src"
CACHE = ROOT / "firmware/n94-13G36/dyld_shared_cache_armv7"
CODESIGN = ROOT / "reference/m0xnu/tools/codesign.py"
LIBRARIES = """gallium/winsys/freedreno/drm/libfreedrenowinsys gallium/drivers/freedreno/libfreedreno freedreno/drm/libfreedreno_drm
    freedreno/ir2/libfreedreno_ir2 freedreno/ir3/libfreedreno_ir3 freedreno/isa/libir3encode freedreno/isa/libir3decode freedreno/fdl/libfreedreno_layout
    freedreno/common/libfreedreno_common freedreno/perfcntrs/libfreedreno_perfcntrs mesa/libmesa mesa/glapi/shared-glapi/libglapi mesa/glapi/glapi/libglapi_bridge
    gallium/auxiliary/libgallium compiler/glsl/libglsl compiler/glsl/glcpp/libglcpp compiler/glsl/libglsl_util compiler/spirv/libvtn compiler/nir/libnir
    compiler/libcompiler compiler/isaspec/libisaspec util/libxmlconfig util/libmesa_util util/libmesa_util_simd util/blake3/libblake3 util/libparson c11/impl/libmesa_util_c11""".split()
WARN = ["-O2", "-DNDEBUG", "-Wall", "-Wextra", "-Werror"]


def run(*command: object) -> str:
    done = subprocess.run([str(c) for c in command], check=False, stdout=subprocess.PIPE, text=True)
    return done.stdout if not done.returncode else sys.exit(f"{command[0]} failed")


def mesa_flags(mesa: Path) -> list[str]:
    commands = json.loads((mesa / "compile_commands.json").read_text())
    command = next(c for c in commands if c["file"].endswith("state_tracker/st_manager.c"))
    folder = Path(command["directory"])
    return [f"-I{(folder / f[2:]).resolve()}" if f[:2] == "-I" else f for f in shlex.split(command["command"]) if f[:2] in ("-I", "-D", "-U")]


def main(ios: bool, bundle: bool, output: Path, sources: list[Path], flags: list[str]) -> None:
    mesa = BUILD / ("mesa-ios" if ios else "mesa-host")
    os.environ["IOS_LIBS"] = str(BUILD / "ios-libs")
    cc, cxx = (GL / "ios-cc", GL / "ios-c++") if ios else ("clang", "clang++")
    ours = [*[GL / "drm.c"] * all(s.name != "drm.c" for s in sources), *([GL / "kernel_ios.c", GL / "missing.c"] if ios else [ROOT / "tools/analysis/mesa_kernel.c"]), *sources]
    plain = [f"-I{ROOT / 'xnu'}", f"-I{GL}", f"-I{GL / 'include'}", f"-I{ROOT / MESA / 'include'}", f"-I{ROOT / MESA / 'include/drm-uapi'}", f"-I{BUILD / 'libdrm-include'}", *flags]
    # Mesa's own headers with exactly the settings its own files got: some change what is in a struct.
    inside = [f"-I{GL}", f"-I{ROOT / MESA / 'src/gallium/winsys/freedreno/drm'}", f"-I{ROOT / MESA / 'src/gallium/drivers'}", *mesa_flags(mesa), *"""-Wno-unused-parameter
        -Wno-sign-compare -Wno-missing-field-initializers -Wno-initializer-overrides -Wno-gnu-variable-sized-type-not-at-end -Wno-unused-variable""".split()]
    with tempfile.TemporaryDirectory() as folder:
        if bundle:
            run(sys.executable, "-I", GL / "gl_table.py", CACHE, Path(folder) / "gl_table.h")
            inside.append(f"-I{folder}")
        objects, jobs = [], []
        for source, settings in [*((s, plain) for s in ours), (GL / "start.c", inside), *[(GL / "gl_glue.c", [*inside, "-fvisibility=hidden"])] * bundle]:
            objects.append(Path(folder) / f"{source.stem}.o")
            jobs.append(subprocess.Popen([str(c) for c in (cc, "-std=gnu11", *WARN, *settings, "-c", source, "-o", objects[-1])]))
        if max([job.wait() for job in jobs]):
            sys.exit("compiling failed")
        archives = [mesa / "src" / f"{name}.a" for name in LIBRARIES]
        if ios:
            kind = ["-bundle", "-Wl,-exported_symbol,_gld*", *(BUILD / "ios-libs" / n for n in ("IOSurface", "CoreFoundation", "libobjc.A.dylib"))] if bundle else ["-Wl,-pie"]
            run(cxx, "-o", output, *objects, *archives, BUILD / "ios-libs/IOKit", BUILD / "ios-libs/libz.1.dylib", "-Wl,-dead_strip", *kind, f"-Wl,-map,{output}.map")
            run("llvm-strip", "-x", output)
            output.with_suffix(".cdhash").write_text(run(
                sys.executable, "-I", CODESIGN, output, "--ident", f"nexus-4-ios.{output.stem}", "--ent", ROOT / "user/touchd.entitlements"))
        else:  # that Mesa isn't changed, so its mmap(), munmap() and lseek() are caught here
            run(cxx, "-o", output, *objects, "-Wl,--start-group", *archives, "-Wl,--end-group", "-Wl,--gc-sections",
                *(f"-Wl,--wrap={f}" for f in ("mmap", "mmap64", "munmap", "lseek", "lseek64")), mesa / "src/mesa/libmesa_sse41.a", "-lz", "-lzstd", "-lexpat", "-lSPIRV-Tools-shared", "-ldrm", "-lm", "-lpthread")
    print(f"{output}: {output.stat().st_size} bytes")


if __name__ == "__main__":
    bundle = sys.argv[1:2] == ["bundle"]
    if len(sys.argv) < 4 - bundle or sys.argv[1] not in ("ios", "host", "bundle"):
        sys.exit(__doc__)
    names = [GL / "gl_driver.c"] if bundle else [Path(s).resolve() for s in sys.argv[3:] if s[0] != "-"]
    main(sys.argv[1] != "host", bundle, Path(sys.argv[2]), names, [s for s in sys.argv[3:] if s[0] == "-"])
