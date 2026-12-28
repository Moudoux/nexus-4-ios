#!/bin/bash
# Build the probe: out/probe.img, and out/probe-hang.img which tests the watchdog.
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p out
flags=(-Os -marm -march=armv7-a -mfloat-abi=soft -mno-unaligned-access -ffreestanding -nostdlib
    -fno-pic -fno-stack-protector -fno-tree-loop-distribute-patterns -Wall -Wextra -Werror
    "-Wl,-T,probe.ld" "-Wl,--build-id=none" "-Wl,--no-warn-rwx-segments")
build() {
    local name=$1
    shift
    arm-none-eabi-gcc "${flags[@]}" "$@" start.S main.c board.c ramlog.c -lgcc -o "out/$name.elf"
    arm-none-eabi-objcopy -O binary "out/$name.elf" "out/$name.bin"
    python3 -I ../tools/mkboot.py "out/$name.bin" "out/$name.img"
    stat -c '%n %s bytes' "out/$name.bin"
}
build probe
build probe-hang -DTEST_HANG
