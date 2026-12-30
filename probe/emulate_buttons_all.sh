#!/bin/bash
# Run the button code of a finished image in the emulator (emulate_buttons.py), without a fault and with each one.
#
#   emulate_buttons_all.sh firmware/build/btn1
#
# The faults swapped, inverted, wrongline and deadpin have to FAIL by a wrong count of presses, everything else has to pass. From bat1 on also
# 200 s with a battery: there reversed, wrongchannel, nocable and loose have to FAIL by what iOS is told.
set -euo pipefail
folder=$(realpath "$1")
cd "$(dirname "$0")/.."
export folder
one() {
    local name=${1#battery-} fault=() out=$folder/emulated-buttons-$1.txt wanted=PASSED result
    [ "$name" = none ] || fault=("--fault=$name")
    [ "$name" = "$1" ] || fault+=(--battery)
    case $name in
    swapped | inverted | wrongline | deadpin) wanted='FAILED: presses' ;;
    reversed | wrongchannel | loose) wanted='FAILED: [0-9]* % at' ;;
    nocable) wanted='FAILED: at [0-9]* s iOS knows' ;;
    esac
    timeout 300 uv run -q --with unicorn probe/emulate_buttons.py "$folder" "${fault[@]}" >"$out" 2>&1 || true
    result=$(grep -a -m 1 -E '^RESULT|Error' "$out" || echo 'no result')
    if grep -q "^RESULT: $wanted" <<<"$result"; then wanted=ok; else wanted=WRONG; fi
    printf '%-6s%-22s %s\n' "$wanted" "$1" "$result"
}
export -f one
{
    printf '%s\n' none mute delayed slowkey poweroff swapped inverted wrongline deadpin
    if [[ $(arm-none-eabi-nm "$folder/shim.elf") == *" battery_step"* ]]; then
        printf 'battery-%s\n' none mute delayed stuckvoltage stuckcurrent nonsense noservice noattach noparent slowios torn silent \
            reversed wrongchannel nocable loose
    fi
} | xargs -P $(($(nproc) / 2 + 1)) -I{} bash -c 'one {}' | sort -k2
