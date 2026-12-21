// MobileGL - MobileGL/Config.h
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once
#include <Includes.h>
#include <BackendCaps.h>

namespace MobileGL::MG_Config {
    inline const String ProjectName = "MobileGL";
    inline const String CoreName = "MobileGL Core";
    inline const String CoreVendor = "MobileGL-Dev (BZLZHH, Swung0x48, Tungsten)";
    inline const Version CoreVersion = {26, 11, 0, "-dev", VersionType::Development};
    inline const VersionStringFormatAttrib DefaultVersionStringFormatAttrib = {2, 2, 0, true, true};
    inline const Uint64 CacheVersion = 0;

    extern BackendType ActiveBackendType;
    extern Bool AutoSelectBackend;

    // Tri-state override for device-specific quirks: Auto lets the detected device decide,
    // ForceOn/ForceOff bypass the detection in either direction. ForceOn only bypasses the
    // device gate - each quirk keeps its structural safety checks.
    enum class QuirkOverride : Uint8 {
        Auto = 0,
        ForceOn,
        ForceOff,
    };

    // Preferred DirectGLES emulation tier for glMultiDrawElements(BaseVertex). GLES has no
    // such entry point in core, so every tier below is an emulation; they differ only in
    // which driver capability they lean on and how many driver calls a batch costs. The
    // preferred mode is clamped at resolution time to what the ES
    // driver actually supports, with one log line when it falls back.
    enum class GLESMultiDrawMode : Uint8 {
        Auto = 0,      // unset: best supported tier
        Ext,           // one glMultiDrawElementsBaseVertexEXT
        MultiIndirect, // one glMultiDrawElementsIndirectEXT over a scratch command buffer
        Indirect,      // one glDrawElementsIndirect per sub-draw over that same buffer
        BaseVertex,    // one glDrawElementsBaseVertex per sub-draw
        DrawElements,  // baseVertex folded into a scratch index buffer on the CPU, then plain
                       // glDrawElements per sub-draw (for drivers with no base-vertex draw at all)
        Compute,       // a compute shader flattens every sub-draw into one rebased index buffer,
                       // drawn by a single glDrawElements
    };

    // Feature toggles parsed once from environment variables in MG_ConfigLoader::Init()
    // (ConfigLoader.cpp), before the accepted-env map is destroyed. All Bool fields share
    // one truthy rule: the variable is set, non-empty, not "0", and not "false"
    // (case-insensitive).
    //
    // Env variables intentionally NOT mirrored here (kept as live std::getenv at their
    // call sites):
    //   - DISPLAY: X11 session variable, not MobileGL configuration.
    //   - MOBILEGL_LOG_FILE_PATH: log-file init runs before MG_ConfigLoader::Init
    //     (see MG_Util/Debug/Log.cpp).
#ifdef _WIN32
    inline constexpr Bool DefaultBatchTextureUploads = true;
    inline constexpr Bool DefaultDisableUnpackRing = true;
#else
    inline constexpr Bool DefaultBatchTextureUploads = false;
    inline constexpr Bool DefaultDisableUnpackRing = false;
#endif

    struct FeaturesTable {
        // MOBILEGL_DISABLE_TIMERQUERY: do not advertise or use GPU timer queries.
        Bool DisableTimerQuery = false;
        // MOBILEGL_ESPRYT_ENABLE_TEXTURE_VIEW: advertise GL_ARB_texture_view on DirectGLES when
        // the host ES driver has EXT/OES_texture_view. Off by default: the host extension is
        // present on Adreno 830 and the functional half of KHR-GL4{2,3}.texture_view still fails
        // there, because the view's ES internalformat is normalized independently of the storage
        // it aliases (see BackendObject_DirectGLES::BuildAdvertisedExtensions). The flag exists
        // so that work can be done without editing the gate.
        Bool EsprytEnableTextureView = false;
        // MOBILEGL_ENABLE_SPIRV_VALIDATION: validate generated and transformed SPIR-V.
        // Disabled by default because validation is a diagnostics-only cost.
        Bool EnableSpirvValidation = false;
        // MOBILEGL_ESPRYT_USE_ANGLE: load ANGLE EGL/GLES libraries.
        Bool EsprytUseAngle = false;
#if defined(MOBILEGL_TRACE_ANGLE_VARIANTS)
        // MOBILEGL_TRACE_ANGLE_VARIANT: signed trace-APK ANGLE build short hash.
        String TraceAngleVariant;
#endif
        // MOBILEGL_SUBGROUP_EMULATION: how either backend implements GL_KHR_shader_subgroup
        // (MG_Backend/SubgroupImplementation.h). Auto (the default) uses the driver's own subgroup
        // operations natively whenever it has them, at whatever width (8/16/32/64/128 lanes), and
        // otherwise emulates the compute stage on a 32-lane VIRTUAL subgroup in workgroup-shared
        // memory (ShaderTranspiler::EmulateSubgroupsPass). ForceOn emulates even over native
        // support, so the emulation can be exercised on any device; ForceOff never emulates,
        // leaving a driver without subgroups without the extension.
        QuirkOverride SubgroupEmulation = QuirkOverride::Auto;
        // MOBILEGL_ITRP_FIX: the iterationRP shaderpack's two compute-shader bugs, repaired by
        // fingerprint-gated passes that leave every other module byte-identical
        // (MG_Backend/SubgroupImplementation.h):
        //   * FixIterationRPSubgroupScratchPass - the pack declares `shared vec2
        //     prefixSumCache[32]` for a 512-invocation reduction indexed by gl_SubgroupID, so a
        //     sub-16-lane device (8-lane lavapipe -> 64 subgroups) writes shared memory out of
        //     bounds; the array grows to what the native width needs (inert at >= 16 lanes, and
        //     under the 32-lane emulation);
        //   * FixIterationRPBarrierPass - Program 203's second reduction overwrites that scratch
        //     without a workgroup rendezvous after the first one's readers.
        // Auto and ForceOn apply both; ForceOff replays the pack's bugs verbatim.
        QuirkOverride IterationRPFix = QuirkOverride::Auto;
        // MOBILEGL_ESPRYT_VAO_SHADOW: DirectGLES emits a vertex attribute's enable flag, divisor and
        // pointer to the driver VAO only when they differ from what that VAO already holds (a
        // shadow on the VAO twin). Auto is ON; ForceOff re-emits the whole configuration per walk.
        QuirkOverride EsprytVaoShadow = QuirkOverride::Auto;
        Bool AdvertiseFp64 = false;
        // Maximum number of submitted frames in flight before waiting for a fence.
        Uint32 FramesInFlight = 3;
        // MOBILEGL_ESPRYT_AVOID_SAMPLER_MIPMAP_MIN_FILTER: avoid mipmap min filters in samplers,
        // resolves certain rendering bugs on ANGLE + llvmpipe.
        Bool EsprytAvoidSamplerMipmapMinFilter = false;
        // MOBILEGL_ESPRYT_AVOID_EXPLICIT_LOD_BIAS: leave an already-explicit LOD argument alone when
        // emulating GL_TEXTURE_LOD_BIAS, instead of adding the bias uniform to it. Injecting
        // the uniform turns a compile-time-constant LOD into a runtime expression, which
        // sends ANGLE + llvmpipe down a mip-selection path that dereferences a NULL
        // descriptor and kills the process. Deviates from spec (Vulkan adds the bias to
        // OpImageSampleExplicitLod), so it is an avoidance for that stack only.
        Bool EsprytAvoidExplicitLodBias = false;
        // MOBILEGL_ESPRYT_UNLOCATED_IO_BLOCKS: emit a tessellation/geometry program's
        // inter-stage interface blocks WITHOUT their layout(location=) qualifier, letting ES
        // match them by block name and member sequence instead. The Mali ES driver delivers
        // nothing at all through a located block once a tessellation or geometry stage is in
        // the pipeline; the driver POST measures that and turns this on by itself, so Auto is
        // the right setting everywhere. ForceOn exists so the emulation can be exercised on a
        // healthy driver - which is what the integration lane does, since llvmpipe and
        // lavapipe carry a located block correctly and would otherwise never run this code -
        // and ForceOff is the negative control. See StripIoBlockLocationsPass.
        QuirkOverride EsprytUnlocatedIoBlocks = QuirkOverride::Auto;
        // MOBILEGL_ESPRYT_DEFER_GEOMETRY_EMITS: DirectGLES moves a geometry shader's
        // EmitVertex()/EndPrimitive() behind its memory writes (DeferGeometryEmitsPass). The
        // Adreno ES driver silently drops storage writes a geometry invocation makes after
        // emitting; the driver POST measures that and arms this by itself, so Auto is right
        // everywhere. ForceOn exercises the rewrite on a healthy driver; ForceOff is the
        // negative control that replays the lost writes.
        QuirkOverride EsprytDeferGeometryEmits = QuirkOverride::Auto;
        // MOBILEGL_ESPRYT_ATOMIC_SUBGROUP_SCRATCH: DirectGLES's subgroup emulation reads its
        // workgroup scratch back through atomic loads (EmulateSubgroupsPass). The Adreno ES
        // compiler treats ordinary shared-memory loads as pure and merges or reorders them
        // across stores and barrier(), so an emulated subgroup operation would see the lanes of
        // an earlier one; the driver POST measures that and arms this by itself, so Auto is
        // right everywhere. ForceOn exercises the atomic reads on a healthy driver; ForceOff is
        // the negative control.
        QuirkOverride EsprytAtomicSubgroupScratch = QuirkOverride::Auto;
        // MOBILEGL_ESPRYT_INVALID_IMAGE_PLACEHOLDER: DirectGLES binds an image unit GL 4.6 8.26
        // calls invalid (a level the texture does not have) to a zeroed 1x1 texture of the bind's
        // shape instead of leaving it empty. The Adreno ES driver answers a load through an EMPTY
        // unit with alpha 1 where GL says 0, and ANGLE faults on any use of an empty unit; the
        // driver POST measures the first and Auto arms this on ANGLE without probing, so Auto is
        // right everywhere. The placeholder's one texel is real, so a store
        // through such a unit can be read back through the same unit in the same pass - which is
        // why a healthy driver keeps the empty unit. ForceOn exercises the placeholder on a
        // healthy driver; ForceOff is the negative control.
        QuirkOverride EsprytInvalidImagePlaceholder = QuirkOverride::Auto;
        // MOBILEGL_POINT_SIZE_DEMOTION: demote gl_PointSize out of tessellation/geometry
        // stages into an ordinary varying (ShaderCompiler::
        // DemoteTessellationGeometryPointSizeForProgram) instead of declining such programs
        // on a device that advertises neither EXT/OES_tessellation_point_size /
        // geometry_point_size (DirectGLES) nor shaderTessellationAndGeometryPointSize
        // (DirectVulkan). Auto arms it exactly where the detection says the capability is
        // absent, which is the right setting everywhere. ForceOn exists so the demotion can
        // be exercised on a healthy driver - llvmpipe and lavapipe host the built-in
        // natively and would otherwise never run this code, which is what the pinned
        // integration lane uses - and ForceOff restores the plain declines (escape hatch /
        // negative control). Cross-backend by design: the demotion runs in the shared
        // phase-B chain, so one switch covers both. See DemotePointSizePass.
        QuirkOverride PointSizeDemotion = QuirkOverride::Auto;
        // MOBILEGL_CLIP_DISTANCE_EMULATION: lower gl_ClipDistance to ordinary varyings plus a
        // fragment discard (ShaderCompiler::EmulateClipDistanceForProgram) on a backend that
        // cannot clip natively - no GL_EXT_clip_cull_distance or a driver the POST clip probe
        // caught misbehaving (DirectGLES), shaderClipDistance == VK_FALSE (DirectVulkan).
        // Auto arms it exactly there. ForceOn exercises it on a healthy driver (the pinned
        // integration lane); ForceOff restores the native-or-nothing answer, which reports
        // GL_MAX_CLIP_DISTANCES = 0 on a device without native support.
        QuirkOverride ClipDistanceEmulation = QuirkOverride::Auto;
        // MOBILEGL_COHERENT_AS_FLUSH: app-compat for engines (e.g. Flywheel) that write
        // GPU-read data through persistent GL_MAP_FLUSH_EXPLICIT_BIT maps they never
        // flush. Persistent FLUSH_EXPLICIT map requests are rewritten to coherent
        // semantics: writes reach the backend without glFlushMappedBufferRange, and
        // flush calls on rewritten maps become error-free no-ops. Non-persistent maps
        // keep spec FLUSH_EXPLICIT behavior.
        Bool CoherentAsFlush = false;
        // MOBILEGL_ESPRYT_DISABLE_UBO_RING: force the DirectGLES global-UBO upload back to the
        // per-draw glBufferSubData path instead of the persistent-mapped ring allocator
        // (negative control / driver-bug escape hatch).
        Bool EsprytDisableUboRing = false;
        // MOBILEGL_ESPRYT_DISABLE_UNPACK_RING uses client pointers for texture uploads.
        // Batched updates use a CPU staging page when the unpack ring is disabled.
        Bool EsprytDisableUnpackRing = DefaultDisableUnpackRing;
        Bool EsprytBatchTextureUploads = DefaultBatchTextureUploads;
        // MOBILEGL_ESPRYT_DISABLE_UPLOAD_RING: force DirectGLES app buffer updates
        // (glBufferSubData / map flushes) back to the immediate driver upload instead
        // of queueing them for the staged-copy flush through the persistent-mapped
        // upload ring (negative control / driver-bug escape hatch; the immediate
        // upload stalls on drivers that resolve the WAR hazard on the CPU, e.g. Mali).
        Bool EsprytDisableUploadRing = false;
        // MOBILEGL_ESPRYT_DISABLE_INVALIDATE_FLUSH: skip the glMapBufferRange(WRITE |
        // INVALIDATE_RANGE) tier of the DirectGLES pending-range flush and go straight
        // to the upload ring's staged glCopyBufferSubData (negative control / escape
        // hatch for a driver whose range-invalidating map misbehaves). The map tier is
        // what keeps a partial write into a large in-flight buffer priced by the RANGE:
        // on Mali both the immediate glBufferSubData and a staged copy into a busy
        // mutable store ghost the whole destination on the CPU.
        Bool EsprytDisableInvalidateFlush = false;
        // Use mutable CPU-shadow storage for automatic mesh-arena allocation.
        Bool DisableLargeBufferAdoption = false;
        // Keep the arena immutable and unmapped where mapped destinations lose ordering.
        QuirkOverride EsprytAvoidPersistentLargeBufferAdoption = QuirkOverride::Auto;
        QuirkOverride EsprytComputeArenaCopy = QuirkOverride::Auto;
        // MOBILEGL_ESPRYT_FORCE_DS_READBACK_EMULATION: make DirectGLES skip the native ES
        // depth/stencil reads and always go through the shader-sampling emulation. Core GL
        // ES has no depth or stencil readback, but some drivers accept it anyway (llvmpipe does,
        // Adreno does not), which means the emulation is dead code on exactly the stack the
        // headless suite runs on. This forces it live so the scenarios and the CTS can
        // exercise the path, and gives the device an A/B lever over the same choice.
        Bool EsprytForceDepthStencilReadbackEmulation = false;
        // MOBILEGL_RELAXED_SEMANTICS: relax strict core-profile rules (e.g. VAO-0 draws,
        // texture-name reuse after delete) even on contexts that explicitly requested a core
        // profile. Without it, relaxed semantics still apply to every context that did not
        // explicitly request a core profile via EGL_CONTEXT_OPENGL_PROFILE_MASK / a >=3.1
        // version request.
        Bool RelaxedSemantics = false;
        // MOBILEGL_ESPRYT_MULTIDRAW_MODE: preferred DirectGLES glMultiDrawElements emulation
        // tier ("ext" | "multiindirect" | "indirect" | "basevertex" | "drawelements" |
        // "compute", see GLESMultiDrawMode). Clamped to driver support; unset picks the best
        // supported tier, which never includes "compute" - see the note on its resolution.
        GLESMultiDrawMode EsprytMultiDrawMode = GLESMultiDrawMode::Auto;
        // MOBILEGL_ASYNC_SHADER_COMPILE: overrides asynchronous shader compilation. Unset
        // keeps the built-in default (MG_Util::Async::kAsyncShaderCompileDefault); falsy
        // forces every glCompileShader/glLinkProgram to run synchronously on the calling
        // thread AND withdraws GL_KHR_parallel_shader_compile, so the single switch reverts
        // both the threading and the application-visible behavior change.
        QuirkOverride AsyncShaderCompile = QuirkOverride::Auto;
        // MOBILEGL_ASYNC_SHADER_COMPILE_THREADS: shader-compile worker count. 0 (unset) means
        // auto, which is min(4, big cores); an explicit value is honored as given.
        Uint32 AsyncShaderCompileThreads = 0;
        // MOBILEGL_DISABLE_SHADER_PREWARM: skip the glslang built-in table prewarm in
        // Initialize(), which moves ~20-100 ms of table building from the first shader compiles
        // into eglInitialize. For short-lived processes that would never repay it, such as the
        // CI test runners; applications keep the default.
        Bool DisableShaderPrewarm = false;
        // MOBILEGL_ASYNC_OPTIMISTIC_SHADER_STATUS: while a compile job is still in flight,
        // glGetShaderiv(GL_COMPILE_STATUS) answers GL_TRUE and the shader info log reads
        // empty, WITHOUT joining the job (latched per compile - see
        // ShaderObject::TakeOptimisticCompileAnswer). A deliberate, bounded spec violation:
        // a real failure still fails the program link with the compile log quoted. It
        // exists for applications that compile hundreds of shaders serially and read the
        // status right after each glCompileShader - Iris's shader-pack load - where those
        // per-shader joins are what serializes the batch on its main path (Iris's gbuffer
        // phase issues no program-level query between programs; program-level LINK_STATUS
        // and the program info log still join truthfully, so paths that check each link
        // immediately stay serial by their own construction). Off by default; never
        // advertise it.
        QuirkOverride AsyncOptimisticShaderStatus = QuirkOverride::Auto;
        // MOBILEGL_SHADER_CACHE: the three-level, in-memory shader translation memo
        // (MG_Util/ShaderTranspiler/TranslationCache.h). The levels follow the GL
        // entry points - L1c memoizes one glCompileShader's PARSE VERDICT, L1 a
        // linked program's whole front end, L2 DirectGLES's emitted ESSL. Auto is
        // ON; ForceOff turns ALL THREE off and makes every translation run from
        // scratch. The escape hatch exists because a wrong cache hit is a silently
        // miscompiled shader: if a device ever renders differently with the cache
        // on, one run with this falsy says so.
        QuirkOverride ShaderTranslationCache = QuirkOverride::Auto;
        // MOBILEGL_ESPRYT_PROGRAM_BINARY_CACHE: persistent driver program binary cache using
        // glGetProgramBinary / glProgramBinary. Auto requires a writable cache directory.
        QuirkOverride EsprytProgramBinaryCache = QuirkOverride::Auto;
        // MOBILEGL_PROGRAM_BINARY_CACHE_DIR: optional directory override for persisted GLES
        // program binaries. Empty uses the platform default cache directory.
        String ProgramBinaryCacheDir;
        // MOBILEGL_ESPRYT_FBO_INVALIDATE controls forwarding explicit framebuffer discards.
        QuirkOverride EsprytFboInvalidate = QuirkOverride::Auto;
        // MOBILEGL_ESPRYT_FORCE_VIEWPORT_ARRAY_EMULATION: DirectGLES' gl_ViewportIndex routing
        // emulation - the builtin becomes a flat varying, the fragment stage gets a
        // per-pass gate, and a routed draw is REPLAYED once per distinct viewport state
        // with the real glViewport/glScissor/glDepthRangef set for it. Auto is ON, and
        // it is ON even where the driver advertises GL_OES_viewport_array, because that
        // extension only ever gave the SHADER a compilable name: MobileGL has never
        // programmed a driver's INDEXED viewport state (SyncRenderState pushes index 0
        // and nothing else), so on an extension-capable driver every index rasterized as
        // index 0 exactly as it did without one. ForceOff returns to that behavior -
        // the pre-emulation path, extension passthrough where it exists and
        // LowerViewportIndexPass' demote-to-a-plain-global where it does not - and is
        // the negative control the emulation is measured against.
        QuirkOverride EsprytViewportArrayEmulation = QuirkOverride::Auto;
        // MOBILEGL_ESPRYT_WIDEN_PACKED16_STORAGE: DirectGLES stores GL_RGB565/GL_RGB5(A1)/GL_RGBA4
        // images as 8-bit-per-channel ES storage (GL_RGB8/GL_RGBA8) instead of the driver's
        // native 16-bit packed formats. Auto defers to a POST driver-bug probe
        // (SelfTest::CopyImageMirrorsPacked16FieldOrder): some Mali drivers store SOME
        // packed16 allocations with a MIRRORED field order (allocation-scoped and
        // shape/context dependent - the failing 30x30x12 GL_TEXTURE_2D_ARRAYs are mirrored
        // at every level), so glCopyImageSubData - a raw texel-block move - lands R/G/B/A
        // reversed whenever exactly one endpoint sits in a mirrored allocation
        // (KHR-GL4x.copy_image.functional rgb5/rgb5_a1/rgba4 x every *2d_array* pair).
        // With no 16-bit packed ES image left there is no field order to disagree about; the
        // client word still round-trips exactly, because the canonical shadow is already
        // UNorm8 and an n-bit field encodes to UNorm8 and back losslessly for n <= 8.
        // ForceOn widens on any driver (the llvmpipe suites use it to exercise the widened
        // path); ForceOff keeps the native narrow storage even where the probe fires - the
        // negative control that replays the corruption. Costs 2x the memory of the affected
        // formats where it engages, which is why Auto is probe-gated rather than always-on.
        QuirkOverride EsprytWidenPacked16Storage = QuirkOverride::Auto;
    };
    extern FeaturesTable Features;

    struct PersistentMapSettings {
        // MOBILEGL_IPC_PERSISTENT_HASH_SUPPRESS: 1 = the persistent-map push ships only
        // blocks whose xxHash64 changed since the last push, instead of the whole mapped
        // range every verb. 0 restores the whole-range push (A/B control).
        Uint32 PersistentHashSuppress = 1;
        // MOBILEGL_PIPE_PERSISTENT_MPROTECT (P13 W5): 1 (default) = the persistent-map push finds
        // written pages through mprotect and a chained SIGSEGV handler where the platform has
        // one (Linux, Android); 0 = no handler is ever installed and every persistent write map
        // takes the hash scan. The switch exists for the hosts whose own SIGSEGV use the
        // chained handler has not met yet - FCL is a JVM, whose implicit null checks fault on
        // purpose - so a bring-up can rule the handler out without a rebuild.
        Uint32 PersistentMprotect = 1;
    };
    extern PersistentMapSettings PersistentMaps;

} // namespace MobileGL::MG_Config
