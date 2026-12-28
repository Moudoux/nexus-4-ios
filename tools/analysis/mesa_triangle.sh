#!/bin/bash
# Record Mesa's commands for our triangles as text, in firmware/build/mesa-triangle. Needs Mesa built in
# firmware/build/mesa-host (docs/NOTES.md, "Drawing a triangle"). No GPU is used, not even this computer's.
set -euo pipefail
cd "$(dirname "$0")/../.."
mesa=$PWD/firmware/build/mesa-host out=$PWD/firmware/build/mesa-triangle
libraries=$mesa/src/egl:$mesa/src/gbm:$mesa/src/mesa/glapi/es2api:$mesa/src/gallium/targets/dri
mkdir -p "$out"
gcc -O1 -Wall -Wextra -Ireference/mesa/include tools/analysis/mesa_triangle.c -o "$out/draw" \
    -L"$mesa/src/egl" -L"$mesa/src/mesa/glapi/es2api" -lEGL -lGLESv2 -Wl,-rpath-link,"$libraries"
for what in plain gradient; do
    mkdir -p "$out/$what" # the files of an earlier run are overwritten
    LD_LIBRARY_PATH=$libraries LD_PRELOAD=$mesa/src/freedreno/drm-shim/libfreedreno_noop_drm_shim.so \
        MESA_LOADER_DRIVER_OVERRIDE=msm FD_GPU_ID=320 FD_MESA_DEBUG=sysmem,serialc MESA_SHADER_CACHE_DISABLE=1 IR3_SHADER_DEBUG=vs,fs \
        FD_RD_DUMP=full FD_RD_DUMP_PATH="$out/$what" timeout 30 "$out/draw" "$what" >"$out/$what/shaders.txt" 2>&1 ||
        {
            cat "$out/$what/shaders.txt"
            exit 1
        }
    for record in "$out/$what"/*.rd; do
        # The decoder doesn't know the stand-in's chip number (RD_CHIP_ID), only the name 320 (RD_GPU_ID).
        zcat "$record" | python3 -Ic '
import struct, sys
data = sys.stdin.buffer.read()
assert data[:8] == struct.pack("<II", 14, 8)
sys.stdout.buffer.write(struct.pack("<III", 13, 4, 320) + data[16:])' >"${record%.rd}.raw"
        "$mesa/src/freedreno/decode/cffdump" --no-color --verbose "${record%.rd}.raw" >"${record%.rd}.txt"
    done
done
ls -l "$out"/*/
