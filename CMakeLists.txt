cmake_minimum_required(VERSION 3.22.1)

project("MobileGL")

set(MOBILEGL_BACKEND "GLES" CACHE STRING "Renderer backend")
set_property(CACHE MOBILEGL_BACKEND PROPERTY STRINGS GLES)
if (NOT MOBILEGL_BACKEND STREQUAL "GLES")
    message(FATAL_ERROR "BambooMGL supports only MOBILEGL_BACKEND=GLES")
endif()
set(MOBILEGL_HAS_DIRECT_GLES 1)
set(MOBILEGL_HAS_DIRECT_VULKAN 0)

option(MOBILEGL_BUILD_TEST "Build MobileGL tests" OFF)
option(MOBILEGL_BUILD_BENCHMARK "Build MobileGL benchmarks" OFF)
# Headless end-to-end GPU scenarios (MobileGL/MG_IntegrationTest). They need a
# real GPU/ICD to do anything, so they are off by default for CI; every scenario
# skips cleanly where there is none. Registered under the `integration-gpu`
# ctest label so a run can select or exclude them.
option(MOBILEGL_BUILD_INTEGRATION_TEST "Build MobileGL headless GPU integration tests" OFF)
option(MOBILEGL_FORCE_RELEASE_OPT "Enable Release optimization flags in Debug build" ON )
option(MOBILEGL_ENABLE_TRACY      "Enable tracy for profiling"                       OFF)
option(MOBILEGL_BUILD_TRACE_REPLAY "Build desktop apitrace replay runner"            OFF)
option(MOBILEGL_TRACE_ANGLE_VARIANTS "Enable signed trace-APK ANGLE variant loading" OFF)
option(MOBILEGL_IOS               "Build MobileGL for iOS instead of macOS when APPLE is set" OFF)
# The PipeInputs strangler (ARCHITECTURE.md 9.2) is finished: since P13 every build pushes, and
# there is neither an option nor a macro for it (W3a removed the option, W3b the `#if` guards and
# the definition). A -DMOBILEGL_PIPE_PUSH=OFF (or the OFF that every pre-P13 build tree holds in its
# cache, the old default) is named and dropped rather than honored: a warning, not an error, so an
# existing tree reconfigures. The RUNTIME MOBILEGL_PIPE_PUSH environment bitmask is unrelated.
if (DEFINED CACHE{MOBILEGL_PIPE_PUSH} AND NOT "$CACHE{MOBILEGL_PIPE_PUSH}")
    message(WARNING "MobileGL: MOBILEGL_PIPE_PUSH=OFF asks for the pull build, which P13 retired; "
                    "ignored - every build pushes now")
endif()
unset(MOBILEGL_PIPE_PUSH CACHE)
# Track H's old-versus-new arm (ARCHITECTURE.md 9.6) - MOBILEGL_PIPE_LEGACY_MEMOS - retired with the
# pull path in P13 W3b: the pre-handle memo arm is no longer compiled anywhere. Named and dropped,
# like MOBILEGL_PIPE_PUSH=OFF above (every pre-P13 tree holds the old default ON in its cache).
if (DEFINED CACHE{MOBILEGL_PIPE_LEGACY_MEMOS} AND "$CACHE{MOBILEGL_PIPE_LEGACY_MEMOS}")
    message(WARNING "MobileGL: MOBILEGL_PIPE_LEGACY_MEMOS=ON asks for the pre-handle memo arm, "
                    "which P13 retired; ignored")
endif()
unset(MOBILEGL_PIPE_LEGACY_MEMOS CACHE)
set(MOBILEGL_LOG_ACTIVE_LEVEL "MOBILEGL_LOG_LEVEL_INFO" CACHE STRING "MobileGL active log level macro")

if (ANDROID)
    set(MOBILEGL_BUILD_TEST       OFF CACHE BOOL "Build MobileGL tests"      FORCE)
    set(MOBILEGL_BUILD_BENCHMARK  OFF CACHE BOOL "Build MobileGL benchmarks" FORCE)

    # ------- Android API level policy: minimum 26, decided here and only here -------
    # MobileGL ships against API 26: the codebase must not use any API introduced
    # after 26. That usage constraint is enforced where it is real - the shipping
    # gradle build compiles at minSdk 26, where a newer API is simply undeclared
    # and fails to compile. Configuring at a HIGHER level is therefore allowed
    # (nothing in the tree may rely on it), but a LOWER level would change the
    # libc contract underneath the shipped library and is refused.
    #
    # This has to live at configure time because the level cannot be corrected
    # from a source header. A `#define __ANDROID_API__ 26` in a common header
    # only rewrites the macro for the bionic headers that happen to be included
    # after it; any libc++ header pulled in earlier has already latched its
    # feature macros at the real configure-time level. libc++ and bionic then
    # disagree about which symbols exist - libc++ calls e.g.
    # pthread_cond_clockwait while bionic, re-read at the lowered level, has
    # hidden its declaration. MobileGL/Defines.h carried exactly that pin from
    # the first commit until it was removed; this guard is what replaces it.
    #
    # Read the level back from the compiler target triple first. Its trailing
    # number (aarch64-none-linux-android26) is precisely what clang turns into
    # __ANDROID_API__, so it cannot disagree with the compile itself, and it is
    # already past every NDK normalization step - codename aliases, "latest",
    # and per-ABI minimum pull-ups. ANDROID_PLATFORM_LEVEL is the fallback for
    # generators/languages where the triple variable is not populated.
    #
    # Note CMAKE_SYSTEM_VERSION is deliberately NOT consulted: it holds the API
    # level only under the NDK's newer toolchain path, and is a meaningless 1
    # when ANDROID_USE_LEGACY_TOOLCHAIN_FILE is on (which is what AGP has been
    # defaulting to). Reading it would fail every legacy-mode build.
    set(MOBILEGL_ANDROID_API_LEVEL 26)

    set(_mobilegl_android_api "")
    foreach (_mobilegl_api_triple "${CMAKE_CXX_COMPILER_TARGET}"
                                  "${CMAKE_C_COMPILER_TARGET}")
        if (NOT _mobilegl_android_api AND
            _mobilegl_api_triple MATCHES "-android([0-9]+)$")
            set(_mobilegl_android_api "${CMAKE_MATCH_1}")
        endif()
    endforeach()

    foreach (_mobilegl_api_var ANDROID_PLATFORM_LEVEL ANDROID_NATIVE_API_LEVEL
                               ANDROID_PLATFORM)
        if (NOT _mobilegl_android_api AND ${_mobilegl_api_var})
            string(REGEX REPLACE "^android-" ""
                   _mobilegl_android_api "${${_mobilegl_api_var}}")
        endif()
    endforeach()

    if (NOT _mobilegl_android_api MATCHES "^[0-9]+$")
        message(FATAL_ERROR
            "MobileGL: could not determine the Android API level (got "
            "\"${_mobilegl_android_api}\"). Configure with the NDK toolchain "
            "file and -DANDROID_PLATFORM=android-${MOBILEGL_ANDROID_API_LEVEL}.")
    elseif (_mobilegl_android_api LESS MOBILEGL_ANDROID_API_LEVEL)
        message(FATAL_ERROR
            "MobileGL requires at least Android API ${MOBILEGL_ANDROID_API_LEVEL}, "
            "but this build resolved to API ${_mobilegl_android_api}.\n"
            "Configure with -DANDROID_PLATFORM=android-${MOBILEGL_ANDROID_API_LEVEL} "
            "(gradle builds get this from minSdk ${MOBILEGL_ANDROID_API_LEVEL}, so "
            "check that minSdk instead of adding an override).")
    elseif (_mobilegl_android_api GREATER MOBILEGL_ANDROID_API_LEVEL)
        # A higher level is a separate artifact of the SAME source (gradle -Pmobilegl.androidApi=29:
        # native ELF TLS instead of emulated TLS). Any post-${MOBILEGL_ANDROID_API_LEVEL} API use must
        # sit behind a compile-time __ANDROID_API__ gate and never replace the API
        # ${MOBILEGL_ANDROID_API_LEVEL} path; the minSdk-${MOBILEGL_ANDROID_API_LEVEL} build stays the
        # enforcing compile.
        message(STATUS
            "MobileGL: configuring at Android API ${_mobilegl_android_api} "
            "(> shipping minimum ${MOBILEGL_ANDROID_API_LEVEL}): a separate artifact; "
            "post-${MOBILEGL_ANDROID_API_LEVEL} APIs only behind a compile-time __ANDROID_API__ gate.")
    endif()

    message(STATUS "MobileGL: Android API level ${_mobilegl_android_api}")

    unset(_mobilegl_android_api)
    unset(_mobilegl_api_var)
    unset(_mobilegl_api_triple)
endif()

option(MOBILEGL_ENABLE_LTO "Build with ThinLTO/IPO and the release optimization flags" OFF)

if ((NOT CMAKE_BUILD_TYPE STREQUAL "Debug" OR MOBILEGL_FORCE_RELEASE_OPT) AND MOBILEGL_ENABLE_LTO)
    # Check if ThinLTO or LTO is suppported
    include(CheckIPOSupported)
    include(CheckCCompilerFlag)
    include(CheckCXXCompilerFlag)
    include(CheckLinkerFlag)

    check_ipo_supported(RESULT LTOSupported OUTPUT LTOError)

    check_c_compiler_flag("-flto" HAS_LTO_C)
    check_cxx_compiler_flag("-flto" HAS_LTO_CXX)

    if (LTOSupported OR (HAS_LTO_C AND HAS_LTO_CXX))
        # Check ThinLTO
        check_c_compiler_flag("-flto=thin" HAS_THINLTO_C)
        check_cxx_compiler_flag("-flto=thin" HAS_THINLTO_CXX)
        if (HAS_THINLTO_C AND HAS_THINLTO_CXX)
            message(STATUS "ThinLTO supported, using -flto=thin")

            add_compile_options(-flto=thin)
            add_link_options(-flto=thin)
        else()
            # ThinLTO is not supported
            message(STATUS "ThinLTO not available, fallback to CMAKE IPO")
            set(CMAKE_INTERPROCEDURAL_OPTIMIZATION TRUE)
        endif()
    else()
        message(STATUS "IPO not supported: ${LTOError}")
    endif()

    # Every flag below is probed first, so a compiler or linker without it simply goes without.
    # add_compile_options/add_link_options set directory properties, so they act from a function.
    function(mobilegl_add_compile_flag_if_supported flag)
        string(MAKE_C_IDENTIFIER "MGL_HAS_C${flag}" c_var)
        string(MAKE_C_IDENTIFIER "MGL_HAS_CXX${flag}" cxx_var)
        check_c_compiler_flag("${flag}" ${c_var})
        check_cxx_compiler_flag("${flag}" ${cxx_var})
        if (${c_var} AND ${cxx_var})
            add_compile_options("${flag}")
        endif()
    endfunction()
    function(mobilegl_add_link_flag_if_supported flag)
        string(MAKE_C_IDENTIFIER "MGL_HAS_LINK${flag}" link_var)
        check_linker_flag(CXX "${flag}" ${link_var})
        if (${link_var})
            add_link_options("${flag}")
        endif()
    endfunction()

    if (MSVC)
        # One COMDAT per function (/Gy) and per datum (/Gw), so /OPT:REF can drop the unreferenced
        # ones and /OPT:ICF fold the identical ones - the sections/gc/icf trio below, MSVC-spelled.
        add_compile_options(/Gy /Gw)
        add_link_options(/OPT:REF /OPT:ICF)
    elseif (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        add_compile_options(-O3)
        mobilegl_add_compile_flag_if_supported(-ffunction-sections)
        mobilegl_add_compile_flag_if_supported(-fdata-sections)
        # Hidden visibility and -Bsymbolic-functions already keep the library's calls inside it;
        # this lets the optimizer rely on that and inline across what it would otherwise have to
        # treat as interposable definitions.
        mobilegl_add_compile_flag_if_supported(-fno-semantic-interposition)
        if (APPLE)
            mobilegl_add_link_flag_if_supported(LINKER:-dead_strip)
        elseif (NOT WIN32)
            mobilegl_add_link_flag_if_supported(LINKER:--gc-sections)
            # Calls into libc and the GPU driver load their target from the GOT instead of going
            # through a PLT stub. Bionic binds everything at load time anyway.
            mobilegl_add_compile_flag_if_supported(-fno-plt)
            # Identical code folding (lld, gold). Safe mode never folds a function whose address
            # is taken, so function-pointer identity holds.
            mobilegl_add_link_flag_if_supported(LINKER:--icf=safe)
        endif()
    else ()
        add_compile_options(-O2)
    endif()
endif()

if (CMAKE_CXX_COMPILER_ID MATCHES "MSVC")
    add_compile_options(/Zc:preprocessor)
    add_compile_options(/Zc:__cplusplus)
endif()

enable_language(CXX)

set(CMAKE_CXX_STANDARD 23)

set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if (MSVC)
    set(CMAKE_CXX_FLAGS "/EHsc ${CMAKE_CXX_FLAGS}")
endif()

# Generate MGGitHash.h
#
# RESULT_VARIABLE, WHICH THIS CALL DID NOT HAVE (CONTRACT-P6 4.2). Without it a failed
# `git rev-parse` yields "" and nothing says so. Verified live: building this worktree from WSL
# produces an EMPTY hash, because the worktree's `.git` is a file holding a WINDOWS path that
# WSL's git cannot resolve - so two builds from different commits got IDENTICAL ABI
# fingerprints and the stamp silently stopped doing its documented job.
execute_process(
    COMMAND git rev-parse HEAD
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    OUTPUT_VARIABLE GIT_COMMIT_HASH_FULL
    OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE MOBILEGL_GIT_STAMP_RESULT
    ERROR_QUIET
)

string(SUBSTRING "${GIT_COMMIT_HASH_FULL}" 0 7 GIT_COMMIT_HASH_SHORT)

configure_file(
    ${CMAKE_SOURCE_DIR}/MobileGL/MG_Util/Miscellany/MGGitHash.h.in
    ${CMAKE_BINARY_DIR}/generated/MGGitHash.h
    @ONLY
)

include_directories(${CMAKE_BINARY_DIR}/generated)

set(ENABLE_RTTI                ON  CACHE BOOL "Enables RTTI (will be took by glslang)" FORCE)

set(ENABLE_GLSLANG_BINARIES    OFF CACHE BOOL "Enable glslangValidator/spirv-remap" FORCE)
set(ENABLE_SPVREMAPPER         OFF CACHE BOOL "Enable SPVRemapper" FORCE)
set(ENABLE_OPT                 ON  CACHE BOOL "Enable SPIRV-Tools opt usage in glslang" FORCE)
set(BUILD_EXTERNAL             ON  CACHE BOOL "Build external deps in External/" FORCE)
set(ENABLE_GLSLANG_INSTALL     OFF CACHE BOOL "Install glslang targets" FORCE)
set(SPIRV_SKIP_EXECUTABLES     ON  CACHE BOOL "Skip building SPIRV-Tools executables" FORCE)

set(SPIRV_CROSS_C_API          ON  CACHE BOOL "Enable C API" FORCE)
set(SPIRV_CROSS_ENABLE_GLSL    ON  CACHE BOOL "Enable GLSL backend" FORCE)
set(SPIRV_CROSS_ENABLE_HLSL    OFF CACHE BOOL "Disable HLSL backend" FORCE)
set(SPIRV_CROSS_ENABLE_MSL     OFF CACHE BOOL "Disable MSL backend" FORCE)
set(SPIRV_CROSS_ENABLE_CPP     OFF CACHE BOOL "Disable C++ API target" FORCE)
set(SPIRV_CROSS_CLI            OFF CACHE BOOL "Disable CLI binary" FORCE)
set(SPIRV_CROSS_STATIC         ON  CACHE BOOL "Prefer static libs" FORCE)

set(SPIRV_REFLECT_EXECUTABLE     OFF CACHE BOOL "Build spirv-reflect executable" FORCE)
set(SPIRV_REFLECT_STATIC_LIB     ON  CACHE BOOL "Build a SPIRV-Reflect static library" FORCE)
set(SPIRV_REFLECT_BUILD_TESTS    OFF CACHE BOOL "Build the SPIRV-Reflect test suite" FORCE)
set(SPIRV_REFLECT_ENABLE_ASSERTS OFF CACHE BOOL  "Enable asserts for debugging" FORCE)
set(SPIRV_REFLECT_ENABLE_ASAN    OFF CACHE BOOL "Use address sanitization" FORCE)
set(SPIRV_REFLECT_INSTALL        OFF CACHE BOOL "Whether to install" FORCE)

# add_subdirectory(3rdparty/DiligentCore)
add_subdirectory(3rdparty/glslang)
add_subdirectory(3rdparty/SPIRV-Cross)
add_subdirectory(3rdparty/SPIRV-Reflect)

set(XXHASH_BUILD_XXHSUM OFF)
option(BUILD_SHARED_LIBS OFF)
add_subdirectory(3rdparty/xxHash/build/cmake xxhash_build EXCLUDE_FROM_ALL)

set(TRACY_ENABLE ${MOBILEGL_ENABLE_TRACY} CACHE BOOL "Enable Tracy, this is an internal variable" FORCE)

if (TRACY_ENABLE)
    set(TRACY_ON_DEMAND            ON  CACHE BOOL "Enable profiling only connected" FORCE)
    set(TRACY_NO_EXIT              OFF CACHE BOOL "Don't exit Tracy until connected" FORCE)
    set(TRACY_DELAYED_INIT         ON  CACHE BOOL "Don't init Tracy on library load" FORCE)
    set(TRACY_MANUAL_LIFETIME      ON  CACHE BOOL "Manually control Tracy lifetime" FORCE)
    set(TRACY_NO_CRASH_HANDLER     ON  CACHE BOOL "Disable crash handling" FORCE)

    add_subdirectory(3rdparty/tracy)
endif ()

set(SOURCE_FILES
    MobileGL/Init.cpp
    MobileGL/GlobalObjects.cpp
    MobileGL/ConfigLoader.cpp

    MobileGL/MG_Util/Debug/Log.cpp
    MobileGL/MG_Util/X11/DisplayGuard.cpp

    MobileGL/MG_Util/Async/JobNode.cpp
    MobileGL/MG_Util/Async/ShaderCompilePool.cpp

    MobileGL/MG_Util/Math/VectorTypes.cpp
    MobileGL/MG_Util/Metrics/TextureMetrics.cpp

    MobileGL/MG_Util/Metrics/BufferMetrics.cpp

    MobileGL/MG_Util/Metrics/PipeStats.cpp

    MobileGL/MG_Util/Converters/GLToStr/GLEnumConverter.cpp
    MobileGL/MG_Util/Converters/EGLToStr/EGLEnumConverter.cpp
    MobileGL/MG_Util/Converters/MGToStr/DataTypeConverter.cpp
    MobileGL/MG_Util/Converters/MGToStr/RenderStateEnumConverter.cpp
    MobileGL/MG_Util/Converters/MGToStr/GLExtensionConverter.cpp
    MobileGL/MG_Util/Converters/MGToStr/BufferEnumConverter.cpp
    MobileGL/MG_Util/Converters/MGToStr/FramebufferEnumConverter.cpp
    MobileGL/MG_Util/Converters/MGToStr/TextureEnumConverter.cpp
    MobileGL/MG_Util/Converters/GLToGlslang/ProgramEnumConverter.cpp
    MobileGL/MG_Util/Converters/MGToGL/ErrorCodeConverter.cpp
    MobileGL/MG_Util/Converters/MGToGL/BufferEnumConverter.cpp
    MobileGL/MG_Util/Converters/MGToGL/FramebufferEnumConverter.cpp
    MobileGL/MG_Util/Converters/MGToGL/TextureEnumConverter.cpp
    MobileGL/MG_Util/Converters/MGToGL/DataTypeConverter.cpp
    MobileGL/MG_Util/Converters/MGToGL/RenderStateEnumConverter.cpp
    MobileGL/MG_Util/Converters/MGToGL/ProgramEnumConverter.cpp
    MobileGL/MG_Util/Converters/GLToMG/BufferEnumConverter.cpp
    MobileGL/MG_Util/Converters/GLToMG/FramebufferEnumConverter.cpp
    MobileGL/MG_Util/Converters/GLToMG/TextureEnumConverter.cpp
    MobileGL/MG_Util/Converters/GLToMG/DataTypeConverter.cpp
    MobileGL/MG_Util/Converters/GLToMG/RenderStateEnumConverter.cpp
    MobileGL/MG_Util/Converters/GLToMG/ProgramEnumConverter.cpp
    MobileGL/MG_Util/Converters/MGToMG/TextureEnumConverter.cpp

    MobileGL/MG_Util/Classifiers/TextureEnumClassifier.cpp

    MobileGL/MG_Util/ShaderTranspiler/CompileEnv.cpp
    MobileGL/MG_Util/ShaderTranspiler/ShaderCompiler.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpvcSession.cpp
    MobileGL/MG_Util/ShaderTranspiler/ShaderSourceProcessor.cpp
    MobileGL/MG_Util/ShaderTranspiler/TranslationCache.cpp
    MobileGL/MG_Util/ShaderTranspiler/glslang/TMglGlslIoResolver.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/FlattenInterfaceStructPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/StripCompatPerVertexMembersPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/EliminateFloatEqualsZeroPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/RenameSamplerFunctionParameterPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/RenameBuiltinShadowingFunctionsPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/DecomposeWorkgroupVec3Pass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/DecoratePositionInvariantPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/DemoteFloat64Pass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/FlattenFloat64StorageBlockPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/LowerDrawParametersPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/LowerViewportIndexPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/DeferGeometryEmitsPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/RetainGeometryOutputsPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/PackDoubleVertexInputsPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/FlattenXfbInterfaceBlocksPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/UniquifyIoBlockNamesPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/StripIoBlockLocationsPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/SplitArrayVertexInputsPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/RebaseInstanceIndexPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/ZeroBaseVertexPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/ExtendNarrowIntegerVertexInputsPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/NarrowIntegerRuntimeWidths.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/LowerPixelCenterIntegerPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/ZeroLayerOutputPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/FullCoverageSampleMaskPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/DeriveNumSubgroupsPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/FixIterationRPBarrierPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/FixIterationRPSubgroupScratchPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/EmulateSubgroupsPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/NormalizeRectCoordinatesPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/DeduplicateImageTypesPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/Lower1DArrayImagesPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/Lower1DSampledImagesPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/BakeImageFormatsPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/WidenImageFormatsPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/ClampMultisampleFetchPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/PrivateToEntryLocalPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/StripUniformLocationsPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/StripUboMemberRelaxedPrecisionPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/StripNoPerspectivePass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/EmulateNoPerspectivePass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/LegalizeFragmentOutputIndexPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/LegalizeResourceArrayIndexPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/FlattenAtomicCounterBlockPass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/DemotePointSizePass.cpp
    MobileGL/MG_Util/ShaderTranspiler/SpirvPasses/EmulateClipDistancePass.cpp

    MobileGL/MG_Util/BackendLoaders/OpenGL/Loader.cpp

    MobileGL/MG_Util/SelfTest/PersistentBufferOrderingProbe.cpp
    MobileGL/MG_Util/SelfTest/DriverPost.cpp
    MobileGL/MG_Util/SelfTest/DriverBugProbes.cpp
    MobileGL/MG_Util/SelfTest/DriverPostClipDistance.cpp
    MobileGL/MG_Util/SelfTest/DriverPostIterationRPWitness.cpp
    MobileGL/MG_Util/SelfTest/PrimitivesGeneratedNoXfbProbe.cpp

    MobileGL/MG_Util/Texture/PixelStoreProcessor.cpp
    MobileGL/MG_Util/Texture/TextureFormatProcessor.cpp
    MobileGL/MG_Util/Texture/EtcDecoder.cpp

    MobileGL/MG_Impl/GLXImpl/Exporting/Definitions.cpp
    MobileGL/MG_Impl/GLXImpl/Exporting/GlvndVendor.cpp
    MobileGL/MG_Impl/GLXImpl/GLXImpl.cpp
    MobileGL/MG_Impl/GLXImpl/X11Present.cpp
    MobileGL/MG_Impl/GLXImpl/X11PresentXcb.cpp
    MobileGL/MG_Impl/GLXImpl/LookUp/LookUp.cpp

    MobileGL/MG_Impl/EGLImpl/Exporting/Definitions.cpp

    MobileGL/MG_Impl/EGLImpl/Exporting/GlvndVendor.cpp
    MobileGL/MG_Impl/EGLImpl/EGLImpl.cpp
    MobileGL/MG_Impl/EGLImpl/WaylandWindow.cpp
    
    # @INSERTION_POINT:SOURCE_FILE_GLIMPL@ #
    MobileGL/MG_Impl/GLImpl/Sampler/Validators.cpp
    MobileGL/MG_Impl/GLImpl/Sampler/GL_Sampler.cpp
    MobileGL/MG_Impl/GLImpl/Drawing/GL_Drawing.cpp
    MobileGL/MG_Impl/GLImpl/RenderState/GL_RenderState.cpp
    MobileGL/MG_Impl/GLImpl/Framebuffer/Validators.cpp
    MobileGL/MG_Impl/GLImpl/Framebuffer/GL_Framebuffer.cpp
    MobileGL/MG_Impl/GLImpl/Framebuffer/GL_FramebufferMultiview.cpp
    MobileGL/MG_Impl/GLImpl/Program/GL_Program.cpp
    MobileGL/MG_Impl/GLImpl/Program/GL_ShaderObjectsARB.cpp
    MobileGL/MG_Impl/GLImpl/Program/ProgramInterface.cpp
    MobileGL/MG_Impl/GLImpl/Program/GL_ProgramPipeline.cpp
    MobileGL/MG_Impl/GLImpl/Texture/GL_Texture.cpp
    MobileGL/MG_Impl/GLImpl/Debug/GL_Debug.cpp
    MobileGL/MG_Impl/GLImpl/Texture/Validators.cpp
    MobileGL/MG_Impl/GLImpl/Texture/ProxyTexture.cpp
    MobileGL/MG_Impl/GLImpl/VertexArray/GL_VertexArray.cpp
    MobileGL/MG_Impl/GLImpl/VertexArray/Validators.cpp
    MobileGL/MG_Impl/GLImpl/Buffer/GL_Buffer.cpp
    MobileGL/MG_Impl/GLImpl/Buffer/Validators.cpp
    MobileGL/MG_Impl/GLImpl/Exporting/Definitions.cpp
    MobileGL/MG_Impl/GLImpl/Getter/GL_Getter.cpp
    MobileGL/MG_Impl/GLImpl/Sync/GL_Sync.cpp
    MobileGL/MG_Impl/GLImpl/Query/GL_Query.cpp

    MobileGL/MG_Impl/Init.cpp
    MobileGL/MG_Impl/GetProcAddress.cpp

    MobileGL/MG_Backend/Init.cpp
    MobileGL/MG_Backend/BackendObject.cpp
    MobileGL/MG_Backend/EGLSurfaceRegistry.cpp
    MobileGL/MG_Backend/BackendFunctions.cpp
    MobileGL/MG_Backend/FormatCapabilities.cpp
    MobileGL/MG_Backend/ClientReadback.cpp
    MobileGL/MG_Backend/GpuHangWatch.cpp

    MobileGL/MG_Backend/DirectGLES/DirectGLES.cpp
    MobileGL/MG_Backend/DirectGLES/DirectGLESBind.cpp
    MobileGL/MG_Backend/DirectGLES/DirectGLESBlit.cpp
    MobileGL/MG_Backend/DirectGLES/DirectGLESBuffers.cpp
    MobileGL/MG_Backend/DirectGLES/DirectGLESContext.cpp
    MobileGL/MG_Backend/DirectGLES/DirectGLESCopy.cpp
    MobileGL/MG_Backend/DirectGLES/DirectGLESDraw.cpp
    MobileGL/MG_Backend/DirectGLES/DirectGLESReadback.cpp
    MobileGL/MG_Backend/DirectGLES/DirectGLESSharedImage.cpp
    MobileGL/MG_Backend/DirectGLES/DirectGLESState.cpp
    MobileGL/MG_Backend/DirectGLES/DirectGLESSync.cpp
    MobileGL/MG_Backend/DirectGLES/DirectGLESTextures.cpp
    MobileGL/MG_Backend/DirectGLES/BackendObject_DirectGLES.cpp
    MobileGL/MG_Backend/DirectGLES/Utils.cpp
    MobileGL/MG_Backend/DirectGLES/Managers.cpp
    MobileGL/MG_Backend/DirectGLES/ManagersBuffers.cpp
    MobileGL/MG_Backend/DirectGLES/ManagersFramebuffers.cpp
    MobileGL/MG_Backend/DirectGLES/ManagersPrograms.cpp
    MobileGL/MG_Backend/DirectGLES/ManagersSamplers.cpp
    MobileGL/MG_Backend/DirectGLES/ManagersTextureSync.cpp
    MobileGL/MG_Backend/DirectGLES/PackedTextureUploader.cpp
    MobileGL/MG_Backend/DirectGLES/ManagersTextures.cpp
    MobileGL/MG_Backend/DirectGLES/ManagersVertexArrays.cpp
    MobileGL/MG_Backend/DirectGLES/MultiDraw.cpp
    MobileGL/MG_Backend/DirectGLES/NarrowIntegerSeeds.cpp

    MobileGL/MG_State/GLState/Core.cpp
    MobileGL/MG_State/GLState/ShareGroupState.cpp
    MobileGL/MG_State/EGLState/Core.cpp
    MobileGL/MG_State/GLState/ErrorState/Error.cpp
    MobileGL/MG_State/GLState/BufferState/BufferState.cpp
    MobileGL/MG_State/GLState/BufferState/BufferObject.cpp
    MobileGL/MG_State/GLState/VertexArrayState/VertexArrayState.cpp
    MobileGL/MG_State/GLState/VertexArrayState/VertexArrayObject.cpp
    MobileGL/MG_State/GLState/TextureState/MipmapStorage.cpp
    MobileGL/MG_State/GLState/TextureState/TextureObject.cpp
    MobileGL/MG_State/GLState/TextureState/TextureObject1D.cpp
    MobileGL/MG_State/GLState/TextureState/TextureObject2D.cpp
    MobileGL/MG_State/GLState/TextureState/TextureObject2DCube.cpp
    MobileGL/MG_State/GLState/TextureState/TextureObject3D.cpp
    MobileGL/MG_State/GLState/TextureState/TextureObjectBuffer.cpp
    MobileGL/MG_State/GLState/TextureState/TextureObjectView.cpp
    MobileGL/MG_State/GLState/TextureState/TextureUnit.cpp
    MobileGL/MG_State/GLState/TextureState/TextureState.cpp
    MobileGL/MG_State/GLState/ProgramState/ProgramObject.cpp
    MobileGL/MG_State/GLState/ProgramState/ProgramLinkTask.cpp
    MobileGL/MG_State/GLState/ProgramState/ProgramTranslationCache.cpp
    MobileGL/MG_State/GLState/ProgramState/ProgramSpirvTask.cpp
    MobileGL/MG_State/GLState/ProgramState/ShaderCompileTask.cpp
    MobileGL/MG_State/GLState/ProgramState/ShaderObject.cpp
    MobileGL/MG_State/GLState/ProgramState/ShaderPreprocessCache.cpp
    MobileGL/MG_State/GLState/ProgramState/ShaderCompileAdoptionMap.cpp
    MobileGL/MG_State/GLState/ProgramState/ProgramState.cpp
    MobileGL/MG_State/GLState/RenderState/RenderState.cpp
    MobileGL/MG_State/GLState/FramebufferState/FramebufferObject.cpp
    MobileGL/MG_State/GLState/FramebufferState/FramebufferState.cpp
    MobileGL/MG_State/GLState/SamplerState/SamplerObject.cpp
    MobileGL/MG_State/GLState/SamplerState/SamplerState.cpp
    MobileGL/MG_State/GLState/RenderbufferState/RenderbufferObject.cpp
    MobileGL/MG_State/GLState/RenderbufferState/RenderbufferState.cpp
)

list(APPEND SOURCE_FILES
    MobileGL/MG_Backend/MGPipe/PipeInputs.cpp
    MobileGL/MG_Impl/Pipe/PipeFill.cpp
    # P2's contract: the chunk table and its subset hash, the in-process applier, and
    # the client's {slot, gen} allocator. All three are push-only, which is how the
    # pull build gains no symbol from P2 (G1) - a declaration emits nothing.
    MobileGL/MG_Pipe/MGPipeRenderStateSpans.cpp
    MobileGL/MG_Pipe/PipeApply.cpp
    MobileGL/MG_Pipe/PipeDeviceLossKnobs.cpp
    MobileGL/MG_Pipe/PipeResidentBuffer.cpp
    MobileGL/MG_Impl/Pipe/SlotAllocator.cpp
    # P4a's contract: the reflection-archive serializer over ProgramArtifacts.h's
    # VisitFields tables. Push-only for the same G1 reason as the three above - in
    # monolith the archive never crosses (create_shader_state hands the two structs over
    # by pointer beside the record), so the codec is live code only in the VERIFY lane,
    # where the applier serializes, deserializes and field-compares before storing.
    MobileGL/MG_State/GLState/ProgramState/ProgramArtifactsCodec.cpp
    # P5's contract (integrator ruling R-17, package c1): the MONOLITH arm of the
    # client->wire routing - the thirty-seven adapters that install gMGPipeScreen /
    # gMGPipeContext over the MGPipeApply* entry points, and the reply mailbox the four
    # acceptance rows answer through. Push-only for the same G1 reason as the five above:
    # the two tables are inline variables that are zero in a pull build and nothing there
    # can reach a thunk.
    MobileGL/MG_Pipe/PipeRoute.cpp
)

list(APPEND SOURCE_FILES
    MobileGL/MG_State/GLState/BufferState/PersistentMapTracker.cpp
    MobileGL/MG_Impl/Pipe/Verb/VerbPort.cpp
    MobileGL/MG_Impl/Pipe/Verb/GpuWriteSet.cpp
    MobileGL/MG_Backend/Record/RecordVerbSink.cpp
)

if (APPLE AND NOT MOBILEGL_IOS)
    list(APPEND SOURCE_FILES
        MobileGL/MG_Impl/CGLImpl/CGLImpl.cpp
        MobileGL/MG_Impl/CGLImpl/Exporting/Definitions.cpp
        MobileGL/MG_Impl/DyldInterpose/DyldInterpose.cpp
        MobileGL/MG_Impl/NSOpenGLImpl/NSOpenGLImpl.cpp
    )
endif()

if (ANDROID)
    list(APPEND SOURCE_FILES
        MobileGL/MG_Util/SelfTest/DriverPostJni.cpp
        MobileGL/MG_Util/SelfTest/DriverBenchJni.cpp
        MobileGL/AndroidTestScenes.cpp
    )
endif()

if (WIN32)
    list(APPEND SOURCE_FILES
        MobileGL/MG_Impl/WGLImpl/WGLImpl.cpp
        MobileGL/MG_Impl/WGLImpl/Exporting/Definitions.cpp
    )
endif()

find_package(Threads REQUIRED)

set(MOBILEGL_LINK_LIBRARIES
        glslang::glslang
        spirv-cross-c
        SPIRV-Tools-opt
        SPIRV-Tools
        xxHash::xxhash

        spirv-reflect-static
        Threads::Threads
)

set(MOBILEGL_COMPILE_DEF
        -DMOBILEGL_HAS_DIRECT_GLES=${MOBILEGL_HAS_DIRECT_GLES}
        -DMOBILEGL_HAS_DIRECT_VULKAN=${MOBILEGL_HAS_DIRECT_VULKAN}
        # Header-only Asio, no Boost, no deprecated interfaces. Set on the definition list
        # rather than per-target so the shared library and the _s static target agree.
        -DASIO_STANDALONE
        -DASIO_NO_DEPRECATED
)

message(STATUS "MOBILEGL_COMPILE_DEF=${MOBILEGL_COMPILE_DEF}")

set(MOBILEGL_INCLUDE_DIR
        ${CMAKE_SOURCE_DIR}/include
        ${CMAKE_SOURCE_DIR}/MobileGL
        # The MGPipe boundary headers. They are reachable as <MG_Pipe/MGPipe.h> through the
        # line above too; this entry allows short include paths
        # as <MGPipe.h> once MG_Pipe stops being a leaf of the frontend tree.
        ${CMAKE_SOURCE_DIR}/MobileGL/MG_Pipe
        ${spirv-tools_SOURCE_DIR}
        ${spirv-tools_SOURCE_DIR}/include
        ${spirv-tools_BINARY_DIR}
        ${SPIRV-Headers_SOURCE_DIR}/include
        # Header-only submodule: no add_subdirectory, no link target. Only
        # MG_Util/Async/ShaderCompilePool.cpp includes it, and it stays behind that file's
        # pimpl so no consumer target needs this path.
        ${CMAKE_SOURCE_DIR}/3rdparty/asio/include
)

list(APPEND MOBILEGL_INCLUDE_DIR ${CMAKE_SOURCE_DIR}/3rdparty/glvnd/include)

add_library(mgl_build_iface INTERFACE)
target_include_directories(mgl_build_iface INTERFACE ${MOBILEGL_INCLUDE_DIR})
target_link_libraries(mgl_build_iface INTERFACE ${MOBILEGL_LINK_LIBRARIES})
target_compile_definitions(mgl_build_iface INTERFACE
        ${MOBILEGL_COMPILE_DEF}
        MOBILEGL_LOG_ACTIVE_LEVEL=${MOBILEGL_LOG_ACTIVE_LEVEL}
        $<$<BOOL:${MOBILEGL_TRACE_ANGLE_VARIANTS}>:MOBILEGL_TRACE_ANGLE_VARIANTS=1>
)

set(MGL_MODULES util pipe backend frontend)
foreach(MGL_MODULE IN LISTS MGL_MODULES)
    set(MGL_MODULE_SOURCES_${MGL_MODULE})
endforeach()
foreach(MGL_SOURCE IN LISTS SOURCE_FILES)
    if (MGL_SOURCE MATCHES "^MobileGL/MG_(Impl|State)/")
        list(APPEND MGL_MODULE_SOURCES_frontend ${MGL_SOURCE})
    elseif (MGL_SOURCE MATCHES "^MobileGL/MG_Backend/")
        list(APPEND MGL_MODULE_SOURCES_backend ${MGL_SOURCE})
    elseif (MGL_SOURCE MATCHES "^MobileGL/MG_Pipe/")
        list(APPEND MGL_MODULE_SOURCES_pipe ${MGL_SOURCE})
    else()
        list(APPEND MGL_MODULE_SOURCES_util ${MGL_SOURCE})
    endif()
endforeach()

set(MGL_MODULE_OBJECTS)
foreach(MGL_MODULE IN LISTS MGL_MODULES)
    if (NOT MGL_MODULE_SOURCES_${MGL_MODULE})
        continue()
    endif()
    add_library(mg_${MGL_MODULE} OBJECT ${MGL_MODULE_SOURCES_${MGL_MODULE}})
    target_link_libraries(mg_${MGL_MODULE} PUBLIC mgl_build_iface)
    set_target_properties(mg_${MGL_MODULE} PROPERTIES POSITION_INDEPENDENT_CODE ON)
    if (CMAKE_BUILD_TYPE STREQUAL "Debug")
        set_target_properties(mg_${MGL_MODULE} PROPERTIES
            C_VISIBILITY_PRESET default CXX_VISIBILITY_PRESET default VISIBILITY_INLINES_HIDDEN OFF)
    else()
        set_target_properties(mg_${MGL_MODULE} PROPERTIES
            C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
    endif()
    list(APPEND MGL_MODULE_OBJECTS $<TARGET_OBJECTS:mg_${MGL_MODULE}>)
endforeach()

add_library(${CMAKE_PROJECT_NAME} SHARED
    ${MGL_MODULE_OBJECTS}
)

if (WIN32)
    # The wgl* entry points are exported via .def (see the comment in wgl.def);
    # only the shared library links it.
    target_sources(${CMAKE_PROJECT_NAME} PRIVATE
        MobileGL/MG_Impl/WGLImpl/Exporting/wgl.def
    )
endif()

if (CMAKE_BUILD_TYPE STREQUAL "Debug")
    set_target_properties(${CMAKE_PROJECT_NAME} PROPERTIES
        C_VISIBILITY_PRESET default
        CXX_VISIBILITY_PRESET default
        VISIBILITY_INLINES_HIDDEN OFF
    )
else()
    set_target_properties(${CMAKE_PROJECT_NAME} PROPERTIES
        C_VISIBILITY_PRESET hidden
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
    )
endif()

target_link_libraries(${CMAKE_PROJECT_NAME} PUBLIC mgl_build_iface)

if(UNIX AND NOT APPLE AND NOT ANDROID)
    foreach(MOBILEGL_LOADER_ALIAS
            libEGL.so libEGL.so.1 libGL.so libGL.so.1 libGLX_mobilegl.so.0)
        add_custom_command(TARGET ${CMAKE_PROJECT_NAME} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E create_symlink
                    "$<TARGET_FILE_NAME:${CMAKE_PROJECT_NAME}>"
                    "$<TARGET_FILE_DIR:${CMAKE_PROJECT_NAME}>/${MOBILEGL_LOADER_ALIAS}"
            COMMENT "Creating ${MOBILEGL_LOADER_ALIAS} alias for Linux GL/EGL loaders"
        )
    endforeach()
endif()

if(WIN32)
    # Drop-in for the classic GL loader path: a copy named opengl32.dll placed
    # next to a host executable is what LoadLibrary("opengl32.dll") and gdi32's
    # pixel-format forwarding will resolve.
    add_custom_command(TARGET ${CMAKE_PROJECT_NAME} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:${CMAKE_PROJECT_NAME}>"
                "$<TARGET_FILE_DIR:${CMAKE_PROJECT_NAME}>/opengl32.dll"
        COMMENT "Creating opengl32.dll drop-in copy"
    )
endif()

if(NOT ANDROID)
    add_library(${CMAKE_PROJECT_NAME}_s STATIC
        ${MGL_MODULE_OBJECTS}
    )

    if (CMAKE_BUILD_TYPE STREQUAL "Debug")
        set_target_properties(${CMAKE_PROJECT_NAME}_s PROPERTIES
            C_VISIBILITY_PRESET default
            CXX_VISIBILITY_PRESET default
            VISIBILITY_INLINES_HIDDEN OFF
        )
    else()
        set_target_properties(${CMAKE_PROJECT_NAME}_s PROPERTIES
            C_VISIBILITY_PRESET hidden
            CXX_VISIBILITY_PRESET hidden
            VISIBILITY_INLINES_HIDDEN ON
        )
    endif()

    target_link_libraries(${CMAKE_PROJECT_NAME}_s PUBLIC mgl_build_iface)
endif()

if (TRACY_ENABLE)
    target_link_libraries(mgl_build_iface INTERFACE Tracy::TracyClient)
    target_compile_definitions(mgl_build_iface INTERFACE -DTRACY_ENABLE)
endif ()

# GLVND, AND WHY THIS IS A LINKER FLAG RATHER THAN A VISIBILITY ONE.
#
# MobileGL can serve as a glvnd EGL vendor - the library the system's libEGL.so.1 dispatches to -
# and a vendor must hand glvnd ITS OWN entry points: glvnd calls whatever address it is given, so
# an address that resolves to another libEGL in the process is a call back into the dispatcher.
# With default visibility every reference inside this library resolves against the whole process,
# and a process that loaded the system libEGL first wins.  Marking the entry points protected says
# the same thing in the source, except the platform's own GL/EGL headers declare them default and
# the two visibilities do not mix; this flag is that promise made by the linker instead.
if (UNIX AND NOT APPLE)
    target_link_options(${CMAKE_PROJECT_NAME} PRIVATE "LINKER:-Bsymbolic-functions")
endif()

if (ANDROID)
    target_link_libraries(${CMAKE_PROJECT_NAME} PUBLIC
        android
        log
    )
endif()

if (APPLE AND NOT MOBILEGL_IOS)
    # MobileGL statically embeds glslang, SPIRV-Tools, and SPIRV-Cross. When
    # this dylib is injected with DYLD_INSERT_LIBRARIES, exporting those C++
    # symbols interposes incompatible copies embedded by host libraries such
    # as shaderc. Keep only the public GL/EGL/CGL loader surface globally
    # visible; GetProcAddress can still return pointers to hidden internals.
    set(MOBILEGL_MACOS_EXPORTED_SYMBOLS
        "${CMAKE_CURRENT_SOURCE_DIR}/MobileGL/MG_Impl/DyldInterpose/ExportedSymbols.txt")
    target_link_options(${CMAKE_PROJECT_NAME} PRIVATE
        "LINKER:-exported_symbols_list,${MOBILEGL_MACOS_EXPORTED_SYMBOLS}")
    set_property(TARGET ${CMAKE_PROJECT_NAME} APPEND PROPERTY
        LINK_DEPENDS "${MOBILEGL_MACOS_EXPORTED_SYMBOLS}")

    target_link_libraries(${CMAKE_PROJECT_NAME} PUBLIC
        "-framework Cocoa"
        "-framework CoreVideo"
        "-framework QuartzCore"
        "-framework Foundation"
        "-framework OpenGL"
        objc)
    if(TARGET ${CMAKE_PROJECT_NAME}_s)
        target_link_libraries(${CMAKE_PROJECT_NAME}_s PUBLIC
            "-framework Cocoa"
            "-framework CoreVideo"
            "-framework QuartzCore"
            "-framework Foundation"
            "-framework OpenGL"
            objc)
    endif()
endif()

if (APPLE AND MOBILEGL_IOS)
    target_compile_definitions(mgl_build_iface INTERFACE MOBILEGL_IOS=1 _LIBCPP_DISABLE_AVAILABILITY)
    target_link_libraries(${CMAKE_PROJECT_NAME} PUBLIC
        "-framework CoreGraphics"
        "-framework Foundation"
        "-framework QuartzCore"
        objc)

    if(TARGET ${CMAKE_PROJECT_NAME}_s)
        target_link_libraries(${CMAKE_PROJECT_NAME}_s PUBLIC
            "-framework CoreGraphics"
            "-framework Foundation"
            "-framework QuartzCore"
            objc)
    endif()
endif()

# Discover gtest cases when ctest starts, one binary after another, instead of in a post-build
# step. The post-build discovery of the CMake releases that never pass the target name down
# writes every binary's `--gtest_output=json` result to ONE per-directory file
# (cmake_test_discovery_<hash of an empty name>.json), so binaries linked in parallel in the same
# directory overwrite and delete each other's list: the registered count then differs between
# runs of the same tree and a binary ends up with none or only some of its cases. The pre-test
# mode reads the list from stdout, serially, and also works when the binary is cross-built.
if (NOT DEFINED CMAKE_GTEST_DISCOVER_TESTS_DISCOVERY_MODE)
    set(CMAKE_GTEST_DISCOVER_TESTS_DISCOVERY_MODE PRE_TEST)
endif()

if (NOT ANDROID)
    # Enable testing in the top-level scope so a CTestTestfile.cmake is emitted
    # at the build-tree root. This lets `ctest` be invoked from the top-level
    # build directory (IDE "run all tests", CI) and discover every test in the
    # subdirectories below, instead of having to descend into each
    # MG_Test/MG_Benchmark subdirectory. Tests are tagged with CTest labels
    # (unit / benchmark / integration), so e.g. `ctest -L unit` selects just
    # the unit suite.
    enable_testing()

    if (MOBILEGL_BUILD_TEST)
        add_subdirectory(MobileGL/MG_Test)
    endif()

    # After MG_Test so googletest is already available when the unit tests are
    # built; the module fetches its own copy when they are not.
    if (MOBILEGL_BUILD_INTEGRATION_TEST)
        add_subdirectory(MobileGL/MG_IntegrationTest)
    endif()

    if (MOBILEGL_BUILD_BENCHMARK)
        add_subdirectory(MobileGL/MG_Benchmark)
    endif()

    if (MOBILEGL_BUILD_TRACE_REPLAY)
        add_subdirectory(tools/trace_replay)
    endif()
endif()

# The integration binary is also useful as a standalone adb-shell executable.
# Android cannot use the desktop-only MobileGL_s target, so its CMake module
# links libMobileGL.so and creates an AImageReader-backed window instead.
if (ANDROID AND MOBILEGL_BUILD_INTEGRATION_TEST)
    add_subdirectory(MobileGL/MG_IntegrationTest)
endif()

# The replay runner also builds for Android: an adb-shell executable that can
# dial a render server on the device (unix or TCP) without any Activity.
if (ANDROID AND MOBILEGL_BUILD_TRACE_REPLAY)
    add_subdirectory(tools/trace_replay)
endif()
