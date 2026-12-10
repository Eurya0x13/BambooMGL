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

    // Preferred DirectVulkan dispatch tier for the glMultiDraw* families. A preference,
    // never a demand: the renderer clamps it to what the device supports at device
    // creation, falling down the chain ext -> indirect -> unroll with one log line.
    enum class MultiDrawMode : Uint8 {
        Auto = 0, // unset: best supported tier
        Ext,      // VK_EXT_multi_draw: one vkCmdDrawMultiEXT / vkCmdDrawMultiIndexedEXT
        Indirect, // multiDrawIndirect feature: one vkCmdDraw*Indirect over a transient command array
        Unroll,   // one vkCmdDraw* per sub-draw
    };

    // Preferred DirectGLES emulation tier for glMultiDrawElements(BaseVertex). GLES has no
    // such entry point in core, so every tier below is an emulation; they differ only in
    // which driver capability they lean on and how many driver calls a batch costs. Like
    // the Magma knob this is a preference, clamped at resolution time to what the ES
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
        // MOBILEGL_MAGMA_INPASS_CLEAR: a wire-arm glClear / glClearBuffer* whose targets are the
        // attachments of the draw pass for the bound framebuffer is recorded inside that pass
        // (vkCmdClearAttachments) rather than in a render pass of its own built for the clear.
        // Auto is ON; ForceOff restores the standalone clear for every surface.
        QuirkOverride MagmaInPassClear = QuirkOverride::Auto;
        // MOBILEGL_MAGMA_INPASS_CLEAR_DEFAULT: the same for the default framebuffer. Auto is OFF
        // (an unexplained openra regression on Adreno 750, perf-p15/HANDOFF.md); ForceOn enables it.
        QuirkOverride MagmaInPassClearDefault = QuirkOverride::Auto;
        // MOBILEGL_MAGMA_PASS_CACHE: wire draw passes (render pass, framebuffer, views) are kept
        // across frames while their key's image epochs hold. Auto is ON; ForceOff drops every
        // cached pass whose last use completed at each frame begin, as before P15.
        QuirkOverride MagmaPassCache = QuirkOverride::Auto;
        // MOBILEGL_MAGMA_VERTEX_CONVERSION_CACHE: a wire vertex stream that needs a CPU format
        // conversion is converted once per frame slot per (buffer content, layout) and reused by
        // every draw that names it, instead of once per draw. Auto is ON; ForceOff converts per draw.
        QuirkOverride MagmaVertexConversionCache = QuirkOverride::Auto;
        // MOBILEGL_MAGMA_WRITE_RENAME: a glBufferSubData into a small wire store the GPU may still
        // be reading gives the store a fresh buffer filled from a host shadow, instead of a staged
        // copy that ends the render pass. Auto is ON; ForceOff keeps the staged copy.
        QuirkOverride MagmaWriteRename = QuirkOverride::Auto;
        // MOBILEGL_ESPRYT_VAO_SHADOW: DirectGLES emits a vertex attribute's enable flag, divisor and
        // pointer to the driver VAO only when they differ from what that VAO already holds (a
        // shadow on the VAO twin). Auto is ON; ForceOff re-emits the whole configuration per walk.
        QuirkOverride EsprytVaoShadow = QuirkOverride::Auto;
        // MOBILEGL_PIPE_VERTEX_ELEMENTS_DEDUP: a VAO configuration change whose vertex-elements
        // record is byte-identical to the one its handle last published (a glBindVertexBuffer
        // that only changed the buffer) re-publishes nothing. Auto is ON; ForceOff re-creates.
        QuirkOverride PipeVertexElementsDedup = QuirkOverride::Auto;
        // P15: the client reuses a bound framebuffer's built set_framebuffer_state while nothing it
        // reads has moved (MGPipeFramebufferEmitter::BuildBoundFramebufferState).
        QuirkOverride PipeFramebufferStateMemo = QuirkOverride::Auto;
        // MOBILEGL_ADVERTISE_FP64: add GL_ARB_gpu_shader_fp64 to the advertised extension
        // string. `double` in a shader always WORKS - it is narrowed to 32 bits before any
        // module reaches a backend (ShaderTranspiler::DemoteFloat64Pass) - but the extension
        // promises 64-bit precision, and that is the one thing the narrowing cannot deliver.
        // Off by default so an application that checks the string before using doubles keeps
        // its float path; on for measuring what the conformance suite makes of the demoted
        // precision. See the DemoteFloat64Pass header and the "fp64" POST row.
        Bool AdvertiseFp64 = false;
        // MOBILEGL_MAGMA_R11G11B10F_FALLBACK: use fallback format for R11G11B10F on Vulkan.
        Bool MagmaR11G11B10FFallback = false;
        // MOBILEGL_MAGMA_ALLOW_INVALID_SPIRV: hand a shader module that fails SPIR-V validation to
        // the driver anyway. Off by default: Magma declines such a program (no shader module, its
        // draws refused by name), because a driver that accepts invalid SPIR-V may fault the GPU
        // into device loss. For diagnosing a driver that copes with a specific module only.
        Bool MagmaAllowInvalidSpirv = false;
        // MOBILEGL_FRAMES_IN_FLIGHT (P15; MOBILEGL_MAGMA_FRAMESINFLIGHT is its deprecated alias):
        // how many frames may be queued ahead of the GPU, default 3, both backends.
        //   - Magma: its frame contexts (frame S+1 reuses S+1-N's), clamped to the surface.
        //   - Espryt: after presenting S the backend waits for S+1-N to complete (N = 1 is a full
        //     CPU/GPU sync; N >= 2 is what Android's own queueBuffer throttle already gives).
        //   - inproc / spawn / TCP: the present credit, how many presents the GL thread may run
        //     ahead of the server, is derived from it: max(1, N - 2), so the default 3 keeps the
        //     shipped credit of 1 and N = 4 is credit 2 (one more frame of latency).
        Uint32 FramesInFlight = 3;
        // MOBILEGL_MAGMA_EXTRA_SWAPCHAIN_IMAGES: swapchain images Magma asks for beyond the
        // surface's minimum (the frames-in-flight count still raises the request when it is
        // larger), clamped to the surface's maximum. With more images, the one the display has
        // just released is reused later, by when its release has usually signaled, so fewer
        // frames start their window pass behind it. Each image costs a full-size color buffer
        // plus the default framebuffer's depth/stencil buffer of the same size.
        Uint32 MagmaExtraSwapchainImages = 0;
        // MOBILEGL_MAGMA_MAX_DRAWS_PER_COMMAND_BUFFER: GL draws and dispatches Magma records into
        // one command buffer before it submits it and continues on a fresh one. 0 = unbounded.
        // Drivers back a command buffer with GPU memory that is only returned when the buffer is
        // freed; Adreno maps it into the process in 16 KiB chunks, so one ~1M-draw loading frame
        // exhausts vm.max_map_count. See VulkanRenderer::SplitOversizedRecording.
        Uint32 MagmaMaxDrawsPerCommandBuffer = 16384;
        // MOBILEGL_MAGMA_DESCRIPTOR_TRIM_FRAMES: how many consecutive frames (strictly, BeginFrame
        // epochs) a frame slot's descriptor pools must stay under a quarter full before Magma
        // hands the slot's whole set cache back and lets it re-grow. 0 = never trim. A loading
        // frame otherwise keeps its burst of sets (rd12: ~15k, where steady frames use a few dozen)
        // for the life of the process. See UniformManager::TrimFrameDescriptorPools.
        Uint32 MagmaDescriptorTrimFrames = 120;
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
        // MOBILEGL_DISABLE_LARGE_BUFFER_ADOPTION: keep mesh-arena-sized buffer stores
        // (>= 16MiB) on the CPU-shadow model instead of backing them with the backend's
        // persistently+coherently mapped storage at definition time (negative control /
        // escape hatch). Frontend-scoped: it engages only where the active backend
        // provides AcquirePersistentMap. With adoption on, an app SubData into a busy
        // 128MB arena lands GPU-ordered through the backend's resident-subdata op
        // (BufferObject::LandBytesIntoResidentStore, since 0ee3384b: an in-place write
        // tore the frames still reading the old bytes) - still no driver-mediated write
        // into the busy mutable store, which on this class of Mali driver stalls the
        // thread or ghost-copies the whole arena, and the arena stops costing its size
        // again in RAM.
        Bool DisableLargeBufferAdoption = false;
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
        // MOBILEGL_MAGMA_DISABLE_BLENDED_DEPTH_WRITE: overrides the DirectVulkan quirk that
        // strips depth writes from accumulation-blended pipelines (MIN/MAX or additive
        // ONE+ONE - the multi-pass depth-equality signature) on drivers without
        // cross-pipeline vertex position invariance. Sorted-transparency "over" blends,
        // gl_FragDepth writers, and fully color-masked attachments are exempt (see
        // PipelineFactory::ShouldSuppressDepthWrite). Auto detects Qualcomm.
        QuirkOverride MagmaDisableBlendedDepthWriteQuirk = QuirkOverride::Auto;
        // MOBILEGL_MAGMA_DISABLE_ROBUST_BUFFER_ACCESS: leave the Vulkan robustBufferAccess device
        // feature off. It is enabled by default to match GL's defined out-of-range fetch
        // behavior; this escape hatch exists to measure or dodge its GPU cost on a device.
        Bool MagmaDisableRobustBufferAccess = false;
        // MOBILEGL_MAGMA_MULTIDRAW_MODE: preferred DirectVulkan multi-draw dispatch tier
        // ("ext" | "indirect" | "unroll", see MultiDrawMode). Clamped to device support;
        // unset picks the best supported tier.
        MultiDrawMode MagmaMultiDrawMode = MultiDrawMode::Auto;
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
        // MOBILEGL_MAGMA_PRIMGEN_QUERY_REROUTE: DirectVulkan's GL_PRIMITIVES_GENERATED
        // reroute for draws made while transform feedback is INACTIVE. The stream query
        // (VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT primitivesNeeded) is defined to count
        // them, but a Mali driver - and lavapipe - answers 0 unless a capture span is
        // open, which is exactly the shape the CTS uses to measure the tessellator, so ~29
        // tessellation tests per tree size a capture buffer from the 0 and die on the
        // zero-length map. Auto defers to a device probe at renderer bring-up
        // (SelfTest::RunPrimitivesGeneratedNoXfbProbe), which measures two substitutes on
        // the same capture-less draws and arms the best proven one: the dedicated
        // VK_EXT_primitives_generated_query (exact semantics by definition; lavapipe passes
        // it, rasterizer discard included), else a clipping-invocations pipeline-statistics
        // pool (see the verdict vocabulary for its rasterizer-discard split). ForceOn pins
        // the reroute structurally wherever a pool can exist (the arming-observable lane,
        // immune to the probe's verdict moving), and ForceOff is the negative control that
        // replays the driver's silence.
        QuirkOverride MagmaPrimGenQueryReroute = QuirkOverride::Auto;
        // MOBILEGL_MAGMA_E5_RAW_READS: DirectVulkan's raw read route for E5B9G9R9 textures
        // (WireE5RawCopy.h). GL moves RGB9_E5 texel blocks bit-exactly (glGetTexImage with
        // UNSIGNED_INT_5_9_9_9_REV, glCopyImageSubData), but Adreno 750's transfer reads of
        // an E5B9G9R9 image larger than ~16x16 decode and re-encode, canonicalizing every
        // non-canonical shared exponent. Auto defers to a device probe at renderer bring-up
        // (RunWireE5TransferProbe: plain transfer read vs. a shader read through an R32_UINT
        // view) and arms the route only where the plain read changed words; ForceOn arms it
        // on any device (the host lanes exercise the route with it); ForceOff is the negative
        // control that replays the canonicalization.
        QuirkOverride MagmaE5RawReads = QuirkOverride::Auto;
        // MOBILEGL_MAGMA_SPLIT_SLICE_COPIES: DirectVulkan's per-slice split of a cross-format
        // glCopyImageSubData between a layered texture and a 3D one (WireCopySliceProbe.h).
        // Adreno 750 lands only the first slice of such a vkCmdCopyImage region. Auto defers to
        // a device probe at renderer bring-up (one region vs. per-slice regions); ForceOn splits
        // on any device; ForceOff is the negative control that replays the dropped slices.
        QuirkOverride MagmaSplitSliceCopies = QuirkOverride::Auto;
        // MOBILEGL_MAGMA_REEMIT_STATE_AFTER_DISCARD: DirectVulkan sets the dynamic state again after
        // every rasterizer-discard draw (WireDiscardStateProbe.h). On Adreno 750 a draw with a
        // rasterizerDiscardEnable pipeline drops the dynamic viewport/scissor, and later draws that
        // rely on it draw nothing. Auto defers to a device probe at renderer bring-up; ForceOn
        // re-emits on any device; ForceOff is the negative control that replays the lost state.
        QuirkOverride MagmaReemitStateAfterDiscard = QuirkOverride::Auto;
        // --- MGPipe (the disaggregation plan's explicit frontend/backend boundary) ---
        // MOBILEGL_PIPE_PUSH: per-subsystem bitmask selecting which state the frontend
        // PUSHES over MGPipe instead of leaving the backend to pull it out of GLContext.
        // 0 - the only shipped value until the migration lands - is "pull everything",
        // i.e. exactly today's behavior, and is the default of a PULL build, where the
        // knob is meaningless anyway. A PUSH build defaults to every subsystem migrated so
        // far (MG_Pipe::kMGPipeSubsystemsMigratedAtP5e = 0x3fff), so MOBILEGL_PIPE_PUSH=0 in
        // the environment is the all-pull control and 0x1fff (kMGPipeSubsystemsMigratedAtP4a)
        // is the "everything before P5e" control P5e's A/B is run against - each phase's
        // constant survives as the next phase's control, which is why none of them is ever
        // edited. Accepts decimal or 0x-prefixed hex, and operators pass it as hex, so the
        // bits are listed here (MG_Pipe/MGPipe.h owns them):
        //   0x01 render state (create/bind_render_state + set_dynamic_state)
        //   0x02 pixel pack        0x04 patch state      0x08 vertex attrib defaults
        //   0x10 residual values   0x20 Espryt slots     0x40 Magma vertex input
        //   0x80 resources (the resource_* family: the seven BufferBackendOps hooks)
        //   0x100 vertex input (vertex elements / vertex buffers / index buffer)
        //   0x200 framebuffer (set_framebuffer_state)              - requires 0x400
        //   0x400 texture resources (texture + renderbuffer resource_*,
        //         set_texture_params)                              - requires 0x80 AND 0x800
        //         (the built-in sampler CSO a set_texture_params record names is minted by
        //         the sampler family alone, ID-15; the four rows are MG_Impl/Pipe/PipeFill.cpp's
        //         kMGPipeP4aFamilyDependencies, mirrored bit for bit by Espryt's resolvers)
        //   0x800 samplers (sampler CSO, sampler view, set_sampler_views /
        //         bind_sampler_states / set_shader_images)         - requires 0x400
        //   0x1000 programs (shader CSO, set_draw/dispatch_program, global constants)
        //   0x2000 buffer binding points (set_shader_buffers, the three indexed binding-point
        //         classes and the dirty bits 15/16/17)             - requires 0x80
        //         (every MGPBufferRange::Res names a Buffer handle; P5e)
        //   A dependency that is not met is REFUSED with one ERROR naming both bits and the
        //   family runs its legacy arm; it is never half-run.
        //   1<<63 NOT a subsystem, a BEHAVIOR: turn OFF client-side content addressing of
        //         CSOs, so every pipeline-version change mints a fresh CSO and the map is
        //         never probed. The negative control the CSO design is measured against.
        //   P13 W3b (ID-P13-3): bits 0-13 are FIXED ON. Their pre-handle arms are gone, so a mask
        //   that clears one is refused by name at startup (Fatal{PipeSubsystemsFixedOn},
        //   ConfigLoader.cpp); bit 63 is the one switch left. Everything above about "refused,
        //   runs its legacy arm" describes code that is unreachable since then and goes in W6.
        Uint64 PipePush = 0;
        // MOBILEGL_PIPE_STATS: dump the boundary counters (bytes, calls, roundtrips,
        // texture pulls, upload shapes, residual-block bytes, index mirror bytes).
        Bool PipeStats = false;
        // MOBILEGL_PIPE_INDEX_MIRROR_MB: budget for the server-side index host mirror,
        // which is what lets primitive-restart rewriting and multi-draw flattening stay on
        // the server without shipping index bytes per draw. Over budget it degrades to
        // per-draw staging, counted separately in the stats.
        Uint32 PipeIndexMirrorMb = 64;
        // MOBILEGL_PIPE_STATS_PERIOD: frames per boundary-counter summary line. 120 is the
        // steady-state cadence; the device retrace harness never reaches the teardown dump
        // and a trimmed fixture (minecraft-1.21.1-neoforge-create-indirect-in-world-align1024)
        // is shorter than 120 frames, so a run that needs its numbers at all sets this low
        // enough to land at least one window.
        Uint32 PipeStatsPeriod = 120;
        // MOBILEGL_PIPE_STATS_FILE: where the boundary counters' teardown JSON dump goes.
        // Empty (the default) means no dump; the per-120-frame summary line still goes to
        // the log whenever PipeStats is on, so a device run needs no writable path.
        String PipeStatsFile;
    };
    extern FeaturesTable Features;

    struct RecordArmTable {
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
    extern RecordArmTable RecordArm;

    inline constexpr Bool DataArmIsRecord() {
        return true;
    }
} // namespace MobileGL::MG_Config
