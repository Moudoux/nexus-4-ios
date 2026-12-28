#!/bin/bash
# Run a test image from RAM, wait until the phone is back in its bootloader, then
# start the rescue image and save the log the test left in RAM. Writes nothing to
# the phone's storage.
#
#   run_image.sh IMAGE LOG [SECONDS TO WAIT FOR THE RESET [COLLECT IMAGE]]
#
# The collect image runs after the test and turns a log in our own format into one
# the rescue image can read (xnu/collect.c).
set -euo pipefail
image=$1 log=$2 limit=${3:-40} collect=${4:-}
rescue=$(dirname "$0")/../firmware/twrp/rescue.img

say() { printf '%s %s\n' "$(date +%T)" "$*"; }
in_fastboot() { [ -n "$(timeout 3 fastboot devices 2>/dev/null)" ]; }
in_adb() { [[ $(timeout 3 adb devices 2>/dev/null) == *recovery* ]]; }
wait_for() { # CHECK SECONDS
    local end=$((SECONDS + $2))
    until "$1"; do
        ((SECONDS < end)) || return 1
        sleep 0.3
    done
}
boot() { timeout 20 fastboot boot "$1" 2>&1 | grep -E 'OKAY|FAILED|error' || true; }

if ! in_fastboot; then
    in_adb || {
        timeout 3 adb kill-server || true
        wait_for in_adb 5
    } || {
        say "phone not found"
        exit 1
    }
    say "restarting into the bootloader"
    # `adb reboot bootloader` once started Android instead. This does what the
    # kernel would: set the power chip to reset rather than switch off, leave the
    # code for "fastboot", drop PS_HOLD. Nothing is mounted, so nothing is lost.
    # shellcheck disable=SC2016 # expanded on the phone
    timeout 5 adb shell '
        update() {
            devmem 0x00500000 32 $((1 << 24 | $1 << 8))
            old=$(($(devmem 0x00500004 32) & 0xff))
            devmem 0x00500000 32 $(($1 << 8 | old | $2))
        }
        update 0x10A 0x04
        update 0x01C 0xF8
        devmem 0x2A03F65C 32 0x77665500
        devmem 0x00800820 32 0' || true
    wait_for in_fastboot 25 || {
        say "bootloader didn't appear"
        exit 1
    }
fi
run() { # IMAGE SECONDS
    say "starting $1"
    boot "$1"
    local start=$SECONDS
    sleep 2
    wait_for in_fastboot "$2" || {
        say "no reset within $2 s"
        exit 2
    }
    say "back in the bootloader after about $((SECONDS - start)) s"
}
run "$image" "$limit"
[ -z "$collect" ] || run "$collect" 30
boot "$rescue"
if ! wait_for in_adb 20; then
    timeout 3 adb kill-server || true
    wait_for in_adb 10 || {
        say "rescue image didn't answer"
        exit 3
    }
fi
timeout 10 adb exec-out cat /proc/last_kmsg | sed -E 's/(serialno=)[^ ]+/\1(masked)/' >"$log"
say "log: $(wc -c <"$log") bytes in $log"
