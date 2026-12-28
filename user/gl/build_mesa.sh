#!/bin/bash
# Build Mesa's freedreno driver as static libraries for iOS 9 on armv7.
#
#   user/gl/build_mesa.sh
#
# Uses a copy of reference/mesa (26.2.4) with mesa-ios.patch in firmware/build/mesa-src, and makes firmware/build/mesa-ios
# and the stand-ins of iOS's libraries in firmware/build/ios-libs. Needs clang, Apple's linker (cctools), meson, python-mako,
# python-yaml and zig (only its headers).
set -euo pipefail
cd "$(dirname "$0")/../.."
root=$PWD build=$PWD/firmware/build
export PATH=/usr/bin:/bin IOS_LIBS=$build/ios-libs
python3 -I tools/ios_stubs.py firmware/n94-13G36/dyld_shared_cache_armv7 "$IOS_LIBS" /usr/lib/libSystem.B.dylib /usr/lib/libc++.1.dylib /usr/lib/libz.1.dylib \
    /usr/lib/libobjc.A.dylib /System/Library/Frameworks/IOKit.framework/Versions/A/IOKit /System/Library/PrivateFrameworks/IOSurface.framework/IOSurface \
    /System/Library/Frameworks/CoreFoundation.framework/CoreFoundation 2> >(grep -v '^ld: warning: \(directory\|linking\)' >&2)
if [ ! -d "$build/mesa-src" ]; then
    mkdir "$build/mesa-src"
    git -C reference/mesa archive mesa-26.2.4 | tar -x -C "$build/mesa-src"
    patch -d "$build/mesa-src" -p1 <user/gl/mesa-ios.patch
fi
if [ ! -d "$build/mesa-ios" ]; then
    mkdir -p "$build/libdrm-include"
    cp /usr/include/xf86drm.h "$build/libdrm-include/" # only the declarations
    cat >"$build/libdrm.pc" <<EOF
Name: libdrm
Description: our stand-in, user/gl/drm.c
Version: 2.4.131
Cflags: -I$build/libdrm-include -I$root/user/gl/include -I$build/mesa-src/include/drm-uapi
EOF
    cat >"$build/ios9.cross" <<EOF
[binaries]
c = '$root/user/gl/ios-cc'
cpp = '$root/user/gl/ios-c++'
objc = '$root/user/gl/ios-cc'
ar = 'llvm-ar'
strip = 'llvm-strip'
pkg-config = 'pkg-config'
[properties]
pkg_config_libdir = '$build'
[host_machine]
system = 'darwin'
cpu_family = 'arm'
cpu = 'armv7'
endian = 'little'
EOF
    meson setup "$build/mesa-ios" "$build/mesa-src" --cross-file "$build/ios9.cross" --wrap-mode=nodownload \
        -Dbuildtype=release -Doptimization=2 -Db_ndebug=true -Dplatforms= -Dgallium-drivers=freedreno -Dfreedreno-kmds=msm -Dvulkan-drivers= \
        -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dopengl=false -Dgles1=disabled -Dgles2=enabled -Dllvm=disabled \
        -Dshader-cache=disabled -Dzstd=disabled -Dzlib=disabled -Dexpat=disabled -Dxmlconfig=disabled -Dvalgrind=disabled -Dlibunwind=disabled -Dlmsensors=disabled -Dtools=
fi
# Only the libraries: Mesa's own test programs need functions that iOS doesn't have.
mapfile -t libraries < <(ninja -C "$build/mesa-ios" -t targets all | sed -n 's/^\(src\/.*\.a\): .*/\1/p' | grep -v -E 'test|decode|gtest')
ninja -k 0 -C "$build/mesa-ios" "${libraries[@]}"
