#!/bin/bash
# Run user/gltest.c through iOS's own OpenGL and our bundle in the emulator (emulate_gl.py), every test.
#
#   emulate_gl_all.sh firmware/build/gl2 firmware/build/touchd-gl2test firmware/build/glbundle2 [FAULT...]
#
# The first is the folder xnu/build.py --gpu makes next to the image, the second is from user/build.py --gl, the third from
# user/gl/build_program.py bundle. Without faults every test has to pass, as our test program and as backboardd, and a program that isn't allowed has to be refused.
# With faults, each one has to fail in at least one test: gap gpuline guarded half hole spill stale swap tint twice unflushed nobefore
# noflush oldtable refused missing. `tint` changes only gradients, which gltest doesn't draw: mesatest notices that one.
# Everything goes to firmware/build/gl-emulated.
set -euo pipefail
folder=$(realpath "$1") touchd=$(realpath "$2") bundle=$(realpath "$3")
shift 3
cd "$(dirname "$0")/.."
out=$PWD/firmware/build/gl-emulated
tests=(surface layers copied fixed contexts many)
mkdir -p "$out"
export folder touchd bundle out
one() { # test, fault or none, program
    local options=("--as=$3")
    [ "$2" = none ] || options+=("--fault=$2")
    local to=$out/$1-$2-$3.txt
    timeout 300 uv run -q --with unicorn probe/emulate_gl.py "$folder" "$touchd" "$bundle" "$1" "${options[@]}" >"$to" 2>&1 || true
    local result
    result=$(grep -a -m 1 -E '^RESULT|^[A-Za-z.]*Error' "$to" || echo 'no result')
    if [ "$3" = SpringBoard ]; then
        result='RESULT: FAILED: should be refused'
        grep -a -q 'gldCreateDevice says 10015' "$to" && grep -a -q 'no EAGLContext' "$to" && result='RESULT: PASSED (refused, as it should)'
    fi
    printf '%-10s %-10s %-12s %s\n' "$2" "$1" "$3" "$result"
}
export -f one
if [ $# = 0 ]; then
    { printf '%s none ptpd\n' "${tests[@]}" && printf '%s none backboardd\n' "${tests[@]}" && echo surface none SpringBoard; } | xargs -P 6 -L 1 bash -c 'one "$@"' run | sort
else
    for fault in "$@"; do printf "%s $fault ptpd\n" surface layers fixed contexts; done | xargs -P "$(($(nproc) / 2))" -L 1 bash -c 'one "$@"' run | sort
fi
