#!/bin/bash
# Run the display code of a finished image in the emulator (emulate_display.py): every rule, offset, refresh rate and fault, all at once.
#
#   emulate_display_all.sh firmware/build/h1
#
# One line per run; the whole output goes to FOLDER/emulated-display-NAME.txt. The faults early, deaf, notick, wrongbuffer and forgotten have to
# FAIL (from btn3 on also soon and nolight), and without copying also oldentries, unflushed, unheld, ignored, wrongpage and wrongslot; everything else has to pass.
# An image from before step h2 only gets the runs that copy. JOBS=N runs so many at once, for two lists at the same time; ONLY=REGEX takes only those runs.
set -euo pipefail
folder=$(realpath "$1")
cd "$(dirname "$0")/.."
export folder
one() {
    local name=$1 out result wanted=PASSED
    shift
    out=$folder/emulated-display-$name.txt
    timeout 200 uv run -q --with unicorn probe/emulate_display.py "$folder" "$@" >"$out" 2>&1 || true
    result=$(grep -a -m 1 -E '^RESULT|Error' "$out" || echo 'no result')
    case $name in *early | *deaf | *notick | *wrongbuffer | *forgotten | *oldentries | *unflushed | *unheld | *ignored | *wrongpage | *wrongslot | *soon | *nolight) wanted=FAILED ;; esac
    if [[ $result == "RESULT: $wanted"* ]]; then wanted=ok; else wanted=WRONG; fi
    printf '%-6s%-24s %s | %s\n' "$wanted" "$name" "$result" "$(grep -a -m 1 '^late' "$out" || true) $(grep -a -m 1 'shown directly' "$out" || true)"
}
export -f one
{
    for offset in 0 2 4 6 8 10 12 14 16; do echo "offset$offset --rule=compare --offset=$offset"; done
    for period in 15900 16667 17400; do echo "period$period --rule=vsync --period=$period"; done
    for seed in 2 3 4; do echo "seed$seed --rule=compare --seed=$seed"; done
    echo "vsync --rule=vsync"
    echo "timer --rule=timer"
    for fault in noirq dies stuck nothing lost latelatch slow anywhere burst; do
        echo "$fault --rule=vsync --fault=$fault"
        echo "compare-$fault --rule=compare --fault=$fault"
    done
    for fault in early deaf notick wrongbuffer forgotten; do echo "$fault --rule=vsync --fault=$fault"; done
    if [[ $(arm-none-eabi-nm "$folder/shim.elf") == *" display_direct"* ]]; then
        for rule in direct turns; do
            echo "$rule --rule=$rule"
            for offset in 0 4 8 12 16; do echo "$rule-offset$offset --rule=$rule --offset=$offset"; done
            for seed in 2 3 4; do echo "$rule-seed$seed --rule=$rule --seed=$seed"; done
            for fault in noirq dies stuck nothing lost latelatch slow anywhere burst deadunits alreadyon noclock unitfault keeps oddrows offpage outside noprepare empty \
                early oldentries unflushed unheld ignored wrongpage wrongslot; do
                echo "$rule-$fault --rule=$rule --fault=$fault"
            done
        done
        for fault in deaf notick forgotten; do echo "direct-$fault --rule=direct --fault=$fault"; done
        for period in 15900 17400; do echo "direct-period$period --rule=direct --period=$period"; done
    fi
    if [[ $(arm-none-eabi-nm "$folder/shim.elf") == *" waking"* ]]; then
        for rule in vsync timer direct; do
            for seed in 1 2 3 4; do echo "sleep-$rule-seed$seed --rule=$rule --sleep=1 --seed=$seed"; done
            for fault in soon nolight latelatch slow; do echo "sleep-$rule-$fault --rule=$rule --sleep=1 --fault=$fault"; done
        done
        for fault in noirq dies stuck nothing lost anywhere burst unitfault deadunits oddrows; do echo "sleep-direct-$fault --rule=direct --sleep=1 --fault=$fault"; done
        for offset in 0 4 8 12 16; do echo "sleep-direct-offset$offset --rule=direct --sleep=1 --offset=$offset"; done
    fi
} | grep -E "${ONLY:-.}" | xargs -P "${JOBS:-$(($(nproc) * 2 / 3))}" -I{} bash -c 'one {}' | sort -k2
