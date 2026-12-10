# BambooMGL

BambooMGL is the desktop OpenGL renderer maintained for BambooLauncher. The project continues
MobileGL's OpenGL implementation in an independent repository, with development focused on game
compatibility, Android rendering performance, and launcher integration.
[BambooLauncher](https://github.com/Eurya0x13/BambooLauncher) ·
[Upstream MobileGL](https://github.com/MobileGL-Dev/MobileGL)

## Renderer support

BambooMGL exposes desktop OpenGL through the DirectGLES backend. BambooLauncher builds
the Android ARM64 library at API 29 and loads it in the game process.
[Launcher build script](https://github.com/Eurya0x13/BambooLauncher/blob/main/scripts/android/mobilegl/build-mobilegl.sh)

## Build from source

This Linux example builds the library with a C++23 Clang toolchain. Install CMake,
Ninja, Python 3, and the EGL and GLES development packages.

```sh
GIT_LFS_SKIP_SMUDGE=1 git clone https://github.com/Eurya0x13/BambooMGL.git
cd BambooMGL
bash scripts/ci/checkout_submodules.sh library
(cd 3rdparty/glslang && python3 update_glslang_sources.py)

cmake -S . -B build -G Ninja \
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
  -DMOBILEGL_BUILD_TEST=OFF -DMOBILEGL_BUILD_BENCHMARK=OFF
cmake --build build --target MobileGL
```

The resulting library is `build/libMobileGL.so`. Git LFS stores the trace fixtures used by replay
tests. Run `git lfs pull` when you need those fixtures.
[Linux and Android build instructions](userguide/building.md)

## Source layout

| Directory | Responsibility |
| --- | --- |
| [`MG_State`](MobileGL/MG_State) and [`MG_Impl`](MobileGL/MG_Impl) | OpenGL state tracking and OpenGL, EGL, GLX, WGL, CGL, and NSOpenGL entry points |
| [`MG_Backend`](MobileGL/MG_Backend) | Translate OpenGL operations to OpenGL ES |
| [`MG_Pipe`](MobileGL/MG_Pipe) | Local renderer command and state interface |
| [`MG_Util`](MobileGL/MG_Util) | Shader translation, backend loading, and shared utilities |

## Contributing

Use `BambooMGL_<Module>` for top-level C++ module namespaces and nest subsystems within their
module, as in `BambooMGL_Backend::DirectGLES`. The CMake library target is `MobileGL`, and runtime settings use the
`MOBILEGL_*` prefix. [Contribution guide](CONTRIBUTING.md)

## License and credits

BambooMGL is licensed under the GNU Lesser General Public License, version 3 only. The original
MobileGL copyright and license notices are retained.
[License notice](LICENSE) · [LGPL text](COPYING.LESSER) · [GPL text](COPYING)

The repository includes third-party components under their own licenses, including
SPIRV-Cross and glslang from Khronos Group, DiligentCore from Diligent Graphics, and
`flat_hash_map` by Malte Skarupke.
[SPIRV-Cross](https://github.com/KhronosGroup/SPIRV-Cross) ·
[glslang](https://github.com/KhronosGroup/glslang) ·
[DiligentCore](https://github.com/DiligentGraphics/DiligentCore) ·
[flat_hash_map](https://github.com/MobileGL-Dev/flat_hash_map)
