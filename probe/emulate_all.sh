#!/bin/bash
# Run a GPU test in the emulator, without a fault and with each fault given, all at the same time.
#
#   emulate_all.sh firmware/build/gpuqueue gpuline faultline ...
#
# The folder is the one build.py makes next to the image. One line per run; the whole output goes to FOLDER/emulated-FAULT.txt.
set -euo pipefail
folder=$(realpath "$1")
cd "$(dirname "$0")/.."
address() { arm-none-eabi-nm "$folder/gpurun.elf" | awk -v name="$1" '$3 == name {print $1}'; }
vectors=$(address vectors) count=$(address count)
export folder vectors count
one() {
    local fault=() out=$folder/emulated-$1.txt
    [ "$1" = none ] || fault=("--fault=$1")
    timeout 300 uv run -q --with unicorn probe/emulate.py "$folder/gpurun.bin" "$vectors" "--interrupts=$count" "${fault[@]}" >"$out" 2>&1 || true
    printf '%-13s %s\n' "$1" "$(grep -a -m 1 -E 'RESULT|STOPPED|EXCEPTION|emulator:|Error' "$out" || echo 'no result')"
}
export -f one
printf '%s\n' none "${@:2}" | xargs -P $(($(nproc) * 3 / 4 + 1)) -I{} bash -c 'one {}' | sort
