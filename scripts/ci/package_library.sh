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
platform="${1:?expected a library package platform}"
build="${2:?expected a CMake build directory}"
out="${3:-ci-artifacts}"
case "$platform" in
  linux-x86_64)
    strip=strip
    machine="Advanced Micro Devices X86-64"
    ;;
  android-arm64-v8a|android-arm64-v8a-diagnostics)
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
symbols=(eglGetProcAddress eglMakeCurrent glDrawElements)
if [[ $platform == android-arm64-v8a* ]]; then
  symbols+=(MobileGL_SetAndroidWindowSwapHook MobileGL_SetAndroidSwapIntervalObserver)
  cp MobileGL/MG_Backend/AndroidWindowSwap.h "$stage/"
  diagnostics=(MobileGL_SetAndroidWindowSwapObserver MobileGL_SetAndroidFrameTraceSample)
  markers=(DRAW_PATH BUFFER_UPLOAD TEXTURE_CONVERT TEXTURE_SYNC DRIVER_DRAW DRIVER_BUFFER DRIVER_TEXTURE)
  if [[ $platform == android-arm64-v8a-diagnostics ]]; then
    symbols+=("${diagnostics[@]}")
    for marker in "${markers[@]}"; do
      grep -aFq "BAMBOO_MGL_$marker" "$lib" || { echo "Missing trace marker: $marker" >&2; exit 1; }
    done
  else
    for symbol in "${diagnostics[@]}"; do
      if grep -Fxq "$symbol" "$stage/exports"; then
        echo "Unexpected diagnostic export: $symbol" >&2
        exit 1
      fi
    done
    if grep -aFq "BAMBOO_MGL_" "$lib"; then
      echo "Unexpected frame trace marker in the standard library" >&2
      exit 1
    fi
  fi
  alignments=$(readelf -lW "$lib" | awk '$1 == "LOAD" {print $NF}')
  test -n "$alignments"
  for alignment in $alignments; do
    if (( alignment < 16384 )); then
      echo "Android LOAD segment alignment below 16 KiB: $alignment" >&2
      exit 1
    fi
  done
fi
for symbol in "${symbols[@]}"; do
  grep -Fx "$symbol" "$stage/exports"
done
rm "$stage/dynamic" "$stage/exports"
cp LICENSE COPYING COPYING.LESSER README.md "$stage/"
git rev-parse HEAD > "$stage/REVISION"
printf '%s/%s/commit/%s\n' "${GITHUB_SERVER_URL:-https://github.com}" \
  "${GITHUB_REPOSITORY:-Eurya0x13/BambooMGL}" "$(cat "$stage/REVISION")" > "$stage/SOURCE.txt"
if [[ $platform == linux-x86_64 ]]; then
  ln -s libMobileGL.so "$stage/libGL.so"
  ln -s libMobileGL.so "$stage/libEGL.so"
fi
(cd "$stage" && sha256sum libMobileGL.so > SHA256SUMS)
mkdir -p "$out"
tar -C "$stage" -czf "$out/BambooMGL-$platform.tar.gz" .
