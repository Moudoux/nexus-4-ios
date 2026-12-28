#!/bin/bash
# Test user/gl/drm.c on this computer: by itself, and under Mesa with a pretended kernel part that draws nothing.
#
#   tools/analysis/mesa_drm_test.sh
#
# 1. mesa_drm_test.c, also with mistakes built into drm.c, each of which must be noticed.
# 2. Mesa's commands for the triangles of mesa_triangle.c must be those recorded with Mesa's own pretended Linux driver.
# 3. user/mesatest.c, past the GPU's own memory and through it: no memory may change while a job still uses it.
# Needs firmware/build/mesa-host and mesa-triangle (docs/NOTES.md). Everything goes to firmware/build/mesa-drm.
set -euo pipefail
cd "$(dirname "$0")/../.."
out=firmware/build/mesa-drm
rm -rf "$out"
mkdir -p "$out"
export out MESA_SHADER_CACHE_DISABLE=1

includes=(-Ixnu -Iuser/gl -Iuser/gl/include -Itools/analysis -Ifirmware/build/mesa-src/include/drm-uapi -Ifirmware/build/libdrm-include)
unit() { # name, sed's change to drm.c
    mkdir -p "$out/$1"
    sed "$2" user/gl/drm.c >"$out/$1/drm.c"
    if [ "$1" != good ] && cmp -s user/gl/drm.c "$out/$1/drm.c"; then
        echo "$1: the change doesn't fit any more"
        return
    fi
    clang -w -O1 -g -fsanitize=address,undefined "${includes[@]}" "$out/$1/drm.c" tools/analysis/mesa_kernel.c tools/analysis/mesa_drm_test.c \
        -Wl,--wrap=mmap,--wrap=mmap64,--wrap=munmap,--wrap=lseek,--wrap=lseek64 -o "$out/$1/unit" 2>"$out/$1/clang.txt" || {
            echo "by itself, $1: doesn't compile, see $out/$1/clang.txt"; return
        }
    timeout 60 "$out/$1/unit" >"$out/$1/unit.txt" 2>&1 || true
    printf 'by itself, %-10s %s\n' "$1:" "$(grep -m 1 -E 'RESULT|WRONG|runtime error|ERROR' "$out/$1/unit.txt" || echo 'no result')"
}
{
    unit good '' &
    unit reuse 's/if (after(b->job, ended)) state.late++;/if (0) {}/' &
    unit busy 's/return wait_for(job, 0) ? fail(EBUSY) : 0;/return 0;/' &
    unit dirty 's/memset(cpu, 0, count \* PAGE);//' &
    unit forever 's/!buffers\[i\].users \&\& !after/0 \&\& !after/' &
    unit nowait 's/if (number) wait_for(number, 1000000);//' &
    unit overlap 's/if (free == count) return i + 1 - count;/if (free) return i;/' &
    unit unchecked 's/unknown = after(number, last)/unknown = 0/' &
    wait
} | sort

build() { python3 -I user/gl/build_program.py host "$@" >"$1.build.txt" 2>&1 || {
    echo "$1 doesn't build:"
    head -n 5 "$1.build.txt"
}; }
build "$out/triangle" tools/analysis/mesa_triangle.c tools/analysis/mesa_egl.c &
build "$out/mesatest" user/mesatest.c &
wait
for what in plain gradient; do
    mkdir "$out/$what"
    FD_MESA_DEBUG=sysmem,serialc FD_RD_DUMP=full FD_RD_DUMP_PATH="$out/$what" timeout 30 "$out/triangle" "$what" >"$out/$what/out.txt" 2>&1
    echo "commands, $what: $(python3 -I tools/analysis/mesa_compare.py firmware/build/mesa-triangle/$what/*.rd "$out/$what"/*.rd 2>&1)"
done
echo "commands, one against the other (must differ): $(python3 -I tools/analysis/mesa_compare.py "$out"/plain/*.rd "$out"/gradient/*.rd 2>&1)"

mesa() { # mode, test, program
    local log="$out/$1-$2-$3.txt"
    [ "$3" = mesatest ] || export WRITTEN_EARLY=1 # must be noticed
    NOTHING_DRAWN=1 FD_MESA_DEBUG=$1 timeout 60 "$out/mesatest" "$2" >"$log" 2>&1 || true
    printf '%-8s %-7s %-13s %s\n' "$3" "$1" "$2" "$(grep -m 1 -E 'WRONG|OK' "$log" || tail -n 1 "$log")"
}
export -f mesa
for mode in sysmem gmem; do
    for test in triangle triangle-ios many many-ios texture blend buffers; do echo "$mode $test mesatest"; done
    echo "$mode buffers early"
done | xargs -P "$(($(nproc) / 2 + 1))" -L 1 bash -c 'mesa "$@"' _ | sort
