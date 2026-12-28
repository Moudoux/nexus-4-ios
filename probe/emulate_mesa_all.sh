#!/bin/bash
# Run user/mesatest.c with Mesa for iOS in the emulator (emulate_mesa.py), and compare its commands with those Mesa makes on this computer.
#
#   emulate_mesa_all.sh firmware/build/gpuclient4 firmware/build/mesatest [FAULT...]
#
# The first is the folder xnu/build.py --gpu makes next to the image, the second is from user/gl/build_program.py ios.
# Without faults: every test, straight to memory (looks at the pictures) and through the GPU's own memory (only the commands), and once
# more without Mesa's recorder.
# With faults: the tests that can notice something, with each; every one of nocache leftover stale guarded half hole
# swap gap twice spill tint unflushed gpuline has to fail in at least one, except nocache and leftover.
# Everything goes to firmware/build/mesa-emulated.
set -euo pipefail
folder=$(realpath "$1") program=$(realpath "$2")
shift 2
cd "$(dirname "$0")/.."
out=$PWD/firmware/build/mesa-emulated
tests=(triangle triangle-ios many many-ios texture blend buffers)
export folder program out
emulate() { # test, debug, fault, name, recordings or -
    local fault=()
    [ "$3" = none ] || fault=("--fault=$3")
    [ "$5" = - ] || mkdir -p "$5"
    timeout 300 uv run -q --with unicorn probe/emulate_mesa.py "$folder" "$program" "$1" "$5" "--debug=$2" "${fault[@]}" >"$out/$4.txt" 2>&1 || true
    grep -a -m 1 -E '^RESULT|emulator:|Error' "$out/$4.txt" || echo 'no result'
}
plain() { # test, debug
    local name=$1-${2%%,*} host=$out/host-$1-${2%%,*} result same=''
    mkdir -p "$host"
    rm -f "$host"/*.rd
    NOTHING_DRAWN=1 FD_MESA_DEBUG=$2 FD_RD_DUMP=full FD_RD_DUMP_PATH=$host timeout 60 "$out/mesatest-host" "$1" >"$host.txt" 2>&1
    result=$(emulate "$1" "$2" none "$name" "$out/$name")
    local here=("$host"/*.rd) there=("$out/$name"/*.rd)
    [ ${#here[@]} = ${#there[@]} ] || same+=$'DIFFERENT: another number of recordings\n'
    for i in "${!here[@]}"; do
        same+=$(python3 -I tools/analysis/mesa_compare.py "${here[i]}" "${there[i]:-none}" 2>&1 | tail -1 | cut -c1-150)$'\n'
    done
    printf '%-20s %s\n' "$name" "$result"
    sort <<<"${same%$'\n'}" | cut -d: -f1 | uniq -c | sed 's/^ */                     commands: /'
    grep -m 3 DIFFERENT <<<"$same" || true
}
faulty() { # fault, test
    printf '%-10s %-13s %s\n' "$1" "$2" "$(emulate "$2" sysmem,serialc "$1" "$2-fault-$1" -)"
}
quiet() { # test
    printf '%-20s %s\n' "$1, no recorder" "$(emulate "$1" sysmem,serialc none "$1-quiet" -)"
}
export -f emulate plain quiet faulty
mkdir -p "$out"
jobs=$(($(nproc) / 2))
if [ $# = 0 ]; then
    python3 -I user/gl/build_program.py host "$out/mesatest-host" user/mesatest.c
    {
        printf 'plain %s sysmem,serialc\n' "${tests[@]}"
        printf 'plain %s gmem,serialc\n' "${tests[@]}"
        printf 'quiet %s\n' "${tests[@]}"
    } | xargs -P $jobs -L 1 bash -c '"$@"' run
else
    for fault in "$@"; do printf 'faulty %s %s\n' "$fault" triangle "$fault" triangle-ios "$fault" many "$fault" texture "$fault" blend; done |
        xargs -P $jobs -L 1 bash -c '"$@"' run | sort
fi
