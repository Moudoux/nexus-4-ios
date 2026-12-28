#!/bin/bash
# Run the light's code of a finished image in the emulator (emulate_light.py), without a fault and with each one.
#
#   emulate_light_all.sh firmware/build/btn3 [IMAGE FROM BEFORE]
#
# The faults wrongaddress, staysdark and staysbright have to FAIL, everything else has to pass. With a second folder, the touch thread
# of both images has to do the same accesses in the same order.
set -euo pipefail
folder=$(realpath "$1")
before=${2:+$(realpath "$2")}
cd "$(dirname "$0")/.."
export folder
one() {
    local fault=() out=$folder/emulated-light-$1.txt wanted=PASSED result
    [ "$1" = none ] || fault=("--fault=$1")
    case $1 in wrongaddress | staysdark | staysbright) wanted=FAILED ;; esac
    timeout 300 uv run -q --with unicorn probe/emulate_light.py "$folder" "${fault[@]}" >"$out" 2>&1 || true
    result=$(grep -a -m 1 -E '^RESULT|Error' "$out" || echo 'no result')
    if [[ $result == "RESULT: $wanted"* ]]; then wanted=ok; else wanted=WRONG; fi
    printf '%-6s%-13s %s\n' "$wanted" "$1" "$result"
}
export -f one
printf '%s\n' none nack deaf halfway lost stuckbit delayed gone alreadyoff dim wrongaddress staysdark staysbright | xargs -P $(($(nproc) / 2 + 1)) -I{} bash -c 'one {}' | sort
[ -n "$before" ] || exit 0
for image in "$folder" "$before"; do
    uv run -q --with unicorn probe/emulate_light.py "$image" --touch >"$folder/touch-trace-$(basename "$image").txt" 2>"$folder/touch-trace-$(basename "$image").log" &
done
wait
a=$folder/touch-trace-$(basename "$folder").txt b=$folder/touch-trace-$(basename "$before").txt
if [ "$(wc -l <"$a")" -gt 10000 ] && cmp "$a" "$b"; then echo "ok    touch         the same $(wc -l <"$a") accesses as $(basename "$before")"; else echo "WRONG touch         $(wc -l <"$a") and $(wc -l <"$b") accesses"; fi
