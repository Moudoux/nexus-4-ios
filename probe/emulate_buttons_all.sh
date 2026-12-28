#!/bin/bash
# Run the button code of a finished image in the emulator (emulate_buttons.py), without a fault and with each one.
#
#   emulate_buttons_all.sh firmware/build/btn1
#
# The faults swapped, inverted, wrongline and deadpin have to FAIL by a wrong count of presses, everything else has to pass.
set -euo pipefail
folder=$(realpath "$1")
cd "$(dirname "$0")/.."
export folder
one() {
    local fault=() out=$folder/emulated-buttons-$1.txt wanted=PASSED result
    [ "$1" = none ] || fault=("--fault=$1")
    case $1 in swapped | inverted | wrongline | deadpin) wanted='FAILED: presses' ;; esac
    timeout 300 uv run -q --with unicorn probe/emulate_buttons.py "$folder" "${fault[@]}" >"$out" 2>&1 || true
    result=$(grep -a -m 1 -E '^RESULT|Error' "$out" || echo 'no result')
    if [[ $result == "RESULT: $wanted"* ]]; then wanted=ok; else wanted=WRONG; fi
    printf '%-6s%-10s %s\n' "$wanted" "$1" "$result"
}
export -f one
printf '%s\n' none mute delayed slowkey poweroff swapped inverted wrongline deadpin | xargs -P $(($(nproc) / 2 + 1)) -I{} bash -c 'one {}' | sort
