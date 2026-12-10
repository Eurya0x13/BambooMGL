# BambooMGL

BambooMGL is the desktop OpenGL renderer maintained for BambooLauncher. The project continues
MobileGL's OpenGL implementation in an independent repository, with development focused on game
compatibility, Android rendering performance, and launcher integration.
[BambooLauncher](https://github.com/Eurya0x13/BambooLauncher) ·
[Upstream MobileGL](https://github.com/MobileGL-Dev/MobileGL)

## Renderer support

Both backends expose OpenGL 4.6 Core Profile. Work on feature coverage and conformance is ongoing.

| Backend | `MOBILEGL_BACKEND_TYPE` | Native API |
| --- | --- | --- |
| Espryt | `DirectGLES` | EGL and OpenGL ES |
| Magma | `DirectVulkan` | Vulkan |

BambooLauncher builds an Android ARM64 monolith at API 29 and runs it with DirectGLES. Its native
build script selects the renderer revision and applies the launcher-specific presentation patches.
[Launcher build script](https://github.com/Eurya0x13/BambooLauncher/blob/main/scripts/android/mobilegl/build-mobilegl.sh)

Standalone builds also support Android renderer plugins, Linux EGL and GLX, Windows WGL, and an
experimental macOS route through CGL and NSOpenGL. Split builds can run the backend on another
thread or in a separate process. [Platform guide](userguide/README.md) ·
[Split rendering](docs/Disaggregated/README.md)

## Build from source

This Linux example builds the monolithic library with a C++23 Clang toolchain. Install CMake,
Ninja, Python 3, and the Vulkan, EGL, and GLES development packages.

```sh
GIT_LFS_SKIP_SMUDGE=1 git clone https://github.com/Eurya0x13/BambooMGL.git
cd BambooMGL
bash scripts/ci/checkout_submodules.sh library
(cd 3rdparty/glslang && python3 update_glslang_sources.py)

cmake -S . -B build -G Ninja \
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
  -DMOBILEGL_BUILD_TEST=OFF -DMOBILEGL_BUILD_BENCHMARK=OFF \
  -DMOBILEGL_BUILD_DISAGGREGATED=OFF -DMOBILEGL_BUILD_DISAGGREGATED_INPROC=OFF
cmake --build build --target MobileGL
```

The resulting library is `build/libMobileGL.so`. Git LFS stores the trace fixtures used by replay
tests. Run `git lfs pull` when you need those fixtures.
[Toolchains and build options](userguide/building.md) ·
[Android plugin build](userguide/android-plugin.md) ·
[Runtime configuration](userguide/configuration.md)

### macOS

Build with Clang and Ninja, and install the Vulkan loader and MoltenVK. A release build produces
`build-macos/libMobileGL.dylib`.

```sh
cmake -S . -B build-macos -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
  -DMOBILEGL_BUILD_TEST=OFF -DMOBILEGL_BUILD_BENCHMARK=OFF
cmake --build build-macos --target MobileGL
```

For Minecraft through a launcher that supports wrapper commands, use the stock GLFW/LWJGL
natives and add `-XstartOnFirstThread` to the JVM arguments. Set these variables in the wrapper so
they are active before GLFW creates the OpenGL context. Use the paths from your installation.

```sh
env DYLD_INSERT_LIBRARIES=/absolute/path/to/BambooMGL/build-macos/libMobileGL.dylib \
  MOBILEGL_BACKEND_TYPE=DirectVulkan \
  VK_ICD_FILENAMES=/opt/homebrew/etc/vulkan/icd.d/MoltenVK_icd.json
```

The Minecraft F3 screen reports the current renderer as MobileGL with the `Direct (Vulkan)`
backend when the library is active.

## Source layout

| Directory | Responsibility |
| --- | --- |
| [`MG_State`](MobileGL/MG_State) and [`MG_Impl`](MobileGL/MG_Impl) | OpenGL state tracking and OpenGL, EGL, GLX, WGL, CGL, and NSOpenGL entry points |
| [`MG_Backend`](MobileGL/MG_Backend) | Translate OpenGL operations to OpenGL ES or Vulkan |
| [`MG_Pipe`](MobileGL/MG_Pipe) and [`MG_Remote`](MobileGL/MG_Remote) | Renderer command stream and client/server transport |
| [`MG_Gbm`](MobileGL/MG_Gbm) | GBM buffers and dma-buf sharing for split Linux clients |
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
