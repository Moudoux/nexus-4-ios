#!/bin/bash
# Run the kernel part of a finished image in the emulator (emulate_kernel.py), without a fault and with each fault given, all at once.
#
#   emulate_kernel_all.sh firmware/build/gpuclient2 [--program=firmware/build/touchd-gpu2] gpuline faultline ...
#
# The folder is the one build.py --gpu makes next to the image. With --program the test program for iOS runs on top of it
# (emulate_program.py). One line per run; the whole output goes to FOLDER/emulated-FAULT.txt or FOLDER/emulated-program-FAULT.txt.
set -euo pipefail
folder=$(realpath "$1") script=probe/emulate_kernel.py program='' name=emulated
shift
if [[ ${1:-} == --program=* ]]; then
    program=$(realpath "${1#*=}") script=probe/emulate_program.py name=emulated-program
    shift
fi
cd "$(dirname "$0")/.."
export folder script program name
one() {
    local fault=() out=$folder/$name-$1.txt
    [ "$1" = none ] || fault=("--fault=$1")
    timeout 300 uv run -q --with unicorn "$script" "$folder" ${program:+"$program"} "${fault[@]}" >"$out" 2>&1 || true
    printf '%-13s %s\n' "$1" "$(grep -a -m 1 -E '^RESULT|emulator:|Error' "$out" || echo 'no result')"
}
export -f one
printf '%s\n' none "$@" | xargs -P $(($(nproc) / 2 + 1)) -I{} bash -c 'one {}' | sort
