#!/bin/bash
# Compile, link and draw with the shaders that QuartzCore makes, in the Mesa of this computer, as an Adreno 320 would get them.
#
#   tools/analysis/quartz_shaders.sh firmware/build/gl2 firmware/build/touchd-gl2test
#
# The arguments are only for the emulator that runs QuartzCore's own code (probe/quartz_shaders.py). Every pair has to work, except
# fixed 48 (motion blur): it needs MOTION_BLUR_SAMPLES, which nothing in iOS 9.3.5 defines. Without the corrections of
# user/gl/apple_shader.h more have to fail, or this test shows nothing. Everything goes to firmware/build/quartz-shaders.
set -euo pipefail
folder=$(realpath "$1") touchd=$(realpath "$2")
cd "$(dirname "$0")/../.."
out=firmware/build/quartz-shaders
rm -rf "$out"
mkdir -p "$out/bad" "$out/bad-untouched"
uv run -q --with unicorn probe/quartz_shaders.py "$folder" "$touchd" "$out/all.bin"
python3 -I user/gl/build_program.py host "$out/compile" tools/analysis/quartz_shaders.c tools/analysis/mesa_egl.c >"$out/build.txt" 2>&1
export NOTHING_DRAWN=1 MESA_SHADER_CACHE_DISABLE=1 FD_MESA_DEBUG=sysmem
timeout 300 "$out/compile" "$out/all.bin" "$out/bad" >"$out/out.txt" 2>&1 || true
UNTOUCHED=1 timeout 300 "$out/compile" "$out/all.bin" "$out/bad-untouched" >"$out/untouched.txt" 2>&1 || true
echo "as Apple wrote them: $(tail -n 1 "$out/untouched.txt")"
echo "corrected: $(tail -n 1 "$out/out.txt")"
if [ "$(grep -c ': compiling: \|: linking: \|: drawing: ' "$out/out.txt")" = 1 ] && grep -q "^fixed 48: compiling: .*MOTION_BLUR_SAMPLES" "$out/out.txt" &&
    grep -q ' pairs, 1 bad$' "$out/out.txt" && [ "$(tail -n 1 "$out/untouched.txt")" != "$(tail -n 1 "$out/out.txt")" ]; then
    echo 'RESULT: PASSED'
else
    grep -m 10 ': compiling: \|: linking: \|: drawing: ' "$out/out.txt" || tail -n 5 "$out/out.txt"
    echo 'RESULT: FAILED'
    exit 1
fi
