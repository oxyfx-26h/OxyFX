#!/usr/bin/env bash
# Build libmyfx.so and package a flashable Magisk/KernelSU zip.
#
# Preferred: Android NDK r25+ (LLVM toolchain, arm64 + armv7):
#   ANDROID_NDK_HOME=~/Android/Sdk/ndk/27.*  ./build.sh
#
# Fallback (no NDK): aarch64-linux-gnu-gcc from apt
#   sudo apt-get install gcc-aarch64-linux-gnu libc6-dev-arm64-cross
#   ./build.sh
# The fallback links with -nostdlib: the .so has no DT_NEEDED and resolves
# libc/libm symbols (calloc, powf, ...) from the audioserver process at
# dlopen time, which is how AOSP effect libs work anyway.
#
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
NDK="${ANDROID_NDK_HOME:-${ANDROID_NDK_ROOT:-}}"
SRC=("$ROOT/src/myfx_dsp.c" "$ROOT/src/myfx_effect.c")
COMMON=(-shared -fPIC -O2 -std=c11 -Wall -Wextra -Wno-override-init
        -Wl,-soname,libmyfx.so -Wl,-z,max-page-size=16384
        -DMYFX_PRESET_FILE='"/data/misc/audio/oxyfx_preset"')
mkdir -p "$ROOT/out/arm64-v8a" "$ROOT/out/armeabi-v7a"

if [ -n "$NDK" ] && [ -d "$NDK/toolchains/llvm" ]; then
    HOST_TAG="linux-x86_64"
    [ -d "$NDK/toolchains/llvm/prebuilt/darwin-x86_64" ] && HOST_TAG="darwin-x86_64"
    BIN="$NDK/toolchains/llvm/prebuilt/$HOST_TAG/bin"
    API=30
    echo "[build] NDK: $NDK"
    "$BIN/aarch64-linux-android${API}-clang" "${COMMON[@]}" \
        -o "$ROOT/out/arm64-v8a/libmyfx.so" "${SRC[@]}" -lm
    "$BIN/armv7a-linux-androideabi${API}-clang" "${COMMON[@]}" \
        -o "$ROOT/out/armeabi-v7a/libmyfx.so" "${SRC[@]}" -lm
    "$BIN/llvm-strip" --strip-unneeded "$ROOT/out/arm64-v8a/libmyfx.so" 2>/dev/null || true
    "$BIN/llvm-strip" --strip-unneeded "$ROOT/out/armeabi-v7a/libmyfx.so" 2>/dev/null || true
elif command -v aarch64-linux-gnu-gcc >/dev/null 2>&1; then
    echo "[build] fallback: aarch64-linux-gnu-gcc -nostdlib (arm64 only)"
    # The fallback uses glibc headers + -nostdlib, so the .so has no DT_NEEDED.
    # On Android the dynamic linker only resolves undefined math/libc symbols
    # from libraries already loaded in the namespace; audioserver does NOT
    # guarantee libm is loaded.  Link against empty stubs whose SONAMEs are
    # the real Android names (libc.so / libm.so) so DT_NEEDED is present and
    # bionic loads its own libm before resolving sinf/cosf/expf/powf/...
    STUB="$ROOT/build/stubs"
    mkdir -p "$STUB"
    for L in libc.so libm.so; do
        [ -f "$STUB/$L" ] || aarch64-linux-gnu-gcc -shared -nostdlib \
            -Wl,-soname,"$L" -x c /dev/null -o "$STUB/$L"
    done
    aarch64-linux-gnu-gcc "${COMMON[@]}" -nostdlib -fno-stack-protector \
        -fno-asynchronous-unwind-tables -fno-unwind-tables \
        -fno-builtin-sinf -fno-builtin-cosf -fno-builtin-sincosf \
        -Wl,--no-as-needed -o "$ROOT/out/arm64-v8a/libmyfx.so" "${SRC[@]}" \
        "$STUB/libm.so" "$STUB/libc.so"
    aarch64-linux-gnu-strip --strip-unneeded "$ROOT/out/arm64-v8a/libmyfx.so" || true
else
    echo "Neither NDK nor aarch64-linux-gnu-gcc found." >&2
    echo "  apt-get install gcc-aarch64-linux-gnu libc6-dev-arm64-cross" >&2
    exit 1
fi

# stage into the Magisk module tree
cp -f "$ROOT/out/arm64-v8a/libmyfx.so" "$ROOT/module/system/vendor/lib64/soundfx/libmyfx.so"
[ -f "$ROOT/out/armeabi-v7a/libmyfx.so" ] && \
    cp -f "$ROOT/out/armeabi-v7a/libmyfx.so" "$ROOT/module/system/vendor/lib/soundfx/libmyfx.so"

# package: module.prop MUST be at the zip root for Magisk/KernelSU installers
VER=$(grep '^version=' "$ROOT/module/module.prop" | cut -d= -f2)
ZIP="$ROOT/out/oxyfx-${VER}.zip"
rm -f "$ZIP"
( cd "$ROOT/module" && zip -qr9 "$ZIP" module.prop post-fs-data.sh patcher.awk patcher_aidl.awk oxyfx.sh \
      action.sh preset.conf uninstall.sh diag.sh webroot system )
echo "[ok] $ZIP"
unzip -l "$ZIP" | sed -n '1,20p'
echo "[next] flash out/oxyfx-${VER}.zip in Magisk/KernelSU, reboot, then:"
echo "       su -c 'sh /data/adb/modules/oxyfx/oxyfx.sh status'"