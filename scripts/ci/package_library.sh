#!/usr/bin/env bash
# BambooMGL - scripts/ci/package_library.sh
# Copyright (c) 2026 Eurya0x13
# Licensed under the GNU Lesser General Public License v3.0:
#   https://www.gnu.org/licenses/gpl-3.0.txt
#   https://www.gnu.org/licenses/lgpl-3.0.txt
# SPDX-License-Identifier: LGPL-3.0-only
# End of Source File Header

# Keep the original build intact for CTest and symbolization.
set -euo pipefail
export LC_ALL=C
platform="${1:?expected linux-x86_64 or android-arm64-v8a}"
build="${2:?expected a CMake build directory}"
out="${3:-ci-artifacts}"
case "$platform" in
  linux-x86_64)
    strip=strip
    machine="Advanced Micro Devices X86-64"
    ;;
  android-arm64-v8a)
    strip="${ANDROID_NDK_HOME:?}/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip"
    machine=AArch64
    ;;
  *) echo "Unsupported package: $platform" >&2; exit 2 ;;
esac

stage=$(mktemp -d)
trap 'rm -r "$stage"' EXIT
lib="$stage/libMobileGL.so"
"$strip" --strip-unneeded -o "$lib" "$build/libMobileGL.so"
readelf -h "$lib" | grep -F "Machine:" | grep -F "$machine"
readelf -d "$lib" > "$stage/dynamic"
grep -F '(SONAME)' "$stage/dynamic" | grep -F '[libMobileGL.so]'
if grep -E 'NEEDED.*\[(libvulkan\.so|libc\+\+_shared\.so)' "$stage/dynamic"; then
  echo "Unexpected runtime dependency" >&2
  exit 1
fi
nm -D --defined-only "$lib" | awk '{print $NF}' > "$stage/exports"
for symbol in eglGetProcAddress eglMakeCurrent glDrawElements; do
  grep -Fx "$symbol" "$stage/exports"
done
rm "$stage/dynamic" "$stage/exports"
cp COPYING COPYING.LESSER "$stage/"
git rev-parse HEAD > "$stage/REVISION"
if [[ $platform == linux-x86_64 ]]; then
  ln -s libMobileGL.so "$stage/libGL.so"
  ln -s libMobileGL.so "$stage/libEGL.so"
fi
(cd "$stage" && sha256sum libMobileGL.so > SHA256SUMS)
mkdir -p "$out"
tar -C "$stage" -czf "$out/BambooMGL-$platform.tar.gz" .
