# Building BambooMGL

## Dependencies

Use a C++23 compiler, CMake, Ninja, and Python 3. On Linux, install the EGL and
OpenGL ES development libraries. Use the Android NDK toolchain for Android.

```sh
bash scripts/ci/checkout_submodules.sh library
(cd 3rdparty/glslang && python3 update_glslang_sources.py)
```

## Linux

```sh
cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
  -DMOBILEGL_BUILD_TEST=ON
cmake --build build
ctest --test-dir build -L unit --output-on-failure
```

The shared library is `build/libMobileGL.so`. The optional
`MOBILEGL_BUILD_INTEGRATION_TEST=ON` setting builds the headless GLES suite.

## Android ARM64

```sh
cmake -S . -B build-android -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 \
  -DANDROID_STL=c++_static -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
  -DMOBILEGL_BUILD_TEST=OFF -DMOBILEGL_ENABLE_LTO=ON
cmake --build build-android --target MobileGL
```

BambooLauncher packages `build-android/libMobileGL.so` through its native
renderer build. [Launcher build script](https://github.com/Eurya0x13/BambooLauncher/blob/main/scripts/android/mobilegl/build-mobilegl.sh)

## Trace replay

Use `bash scripts/ci/checkout_submodules.sh retrace` for the replay dependencies.
Configure with `MOBILEGL_BUILD_TRACE_REPLAY=ON` and build `mobilegl_trace_replay`.
Git LFS stores the replay fixtures. [Trace replay guide](../tools/trace_replay/README.md)

## CI packages

The Test workflow builds Release libraries for Linux x86-64 and Android
arm64-v8a (API 29, static C++ runtime). Download the corresponding
`BambooMGL-*` artifact from the run, unpack its `.tar.gz` file, and run
`sha256sum -c SHA256SUMS` in the extracted directory. Check `REVISION`
against the expected commit. The Linux archive includes the GL and EGL
loader aliases. BambooLauncher consumes the Android `libMobileGL.so`.

The Android library includes the native window swap hook, swap result forwarding,
and swap interval observer used by the launcher. The optional frame timeline
instrumentation stays in the launcher's diagnostic build.

An annotated version tag on main publishes both archives and their `.sha256`
files from a successful Test run for the tagged commit. Missing or expired
packages trigger a new validation run before publication. Verify the downloaded
archive with `sha256sum -c BambooMGL-android-arm64-v8a.tar.gz.sha256` before
extracting it. Each archive includes license notices and a `SOURCE.txt` link.
