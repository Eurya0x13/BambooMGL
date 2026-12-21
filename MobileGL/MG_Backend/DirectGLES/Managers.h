// MobileGL - MobileGL/MG_Backend/DirectGLES/Managers.h
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once
#include <Includes.h>
#include <atomic>
#include <mutex>
#include <span>
#include "DirectGLES.h"
#include "MG_State/GLState/SamplerState/SamplerObject.h"
#include "MG_State/GLState/TextureState/TextureEnum.h"
#include <MG_State/GLState/TextureState/TextureObject.h>
#include <MG_State/GLState/Core.h>
#include <MG_Util/Converters/MGToGL/TextureEnumConverter.h>
#include "NarrowIntegerSeeds.h"

namespace MobileGL::MG_Backend::DirectGLES {
    String EmulateBaseInstanceInVertexShader(String source, GLenum shaderType);
    String PromoteDrawParameterGlobalsToUniforms(String source, GLenum shaderType);

    // The ESSL half of the gl_ViewportIndex routing emulation, in the order a program's stages
    // meet it. Both are pure String -> String rewrites over what SPIRV-Cross emitted once
    // LowerViewportIndexPass has demoted the builtin to the plain global `mg_ViewportIndex`.
    //
    // The producing stage's global becomes an ordinary flat varying; true when there was one to
    // promote, which is also the answer to "does this program route viewports at all".
    Bool PromoteViewportIndexGlobalToVarying(String& source);
    // The fragment stage grows a matching flat input, the mg_ViewportPassMask uniform the draw
    // path writes, and a wrapper entry point that discards every fragment whose primitive routed
    // to an index the current replay pass is not drawing. False when the stage has no entry point
    // to wrap, which leaves the program renderable but unrouted.
    Bool InjectViewportIndexPassGate(String& source);

    // Whether a vertex shader may declare a storage block at all, given what the host driver
    // reports for GL_MAX_VERTEX_SHADER_STORAGE_BLOCKS. Pure, and separated from the capability
    // global purely so the decision can be tested without one.
    //
    // The indirect half of the gl_BaseInstance lowering in PromoteDrawParameterGlobalsToUniforms
    // is the only thing that needs this, and it needs exactly one block. A driver reporting 0 is
    // conformant - the minimum is 0 in GL 4.6 table 23.64 and ES 3.2 table 21.44 - and ARM's
    // GLES driver does report 0, so this is a live path, not a defensive one.
    Bool VertexStageStorageBlockUsable(Int maxVertexShaderStorageBlocks);

    // True once the process has entered exit(): past that point the EGL library and
    // the driver may already be unloaded, so a backend twin's destructor must not
    // call into g_GLESFuncs (the observed crash is a jump through an unmapped driver
    // pointer from __run_exit_handlers) nor touch statics in other TUs (cross-TU
    // destruction order is unspecified). Deliberate leak: the process is exiting and
    // the driver reclaims GPU objects. The flag is set by a std::atexit handler that
    // EnsureProcessTeardownSentinel() registers lazily on first registry use - by
    // then every static everywhere has finished constructing, so this handler is
    // guaranteed to run BEFORE any static destructor (atexit is LIFO). A destructor
    // hook on the registry itself was tried first and is WRONG: tests and cache
    // resets destroy temporary registry instances mid-run, which would latch the
    // flag while the process is very much alive.
    Bool InProcessTeardown();
    void EnsureProcessTeardownSentinel();
    // The exit() half of InProcessTeardown alone, for an object whose release needs only the
    // display, not a current context (an EGLImage): a server session's twin teardown has no
    // context current but a live display, and skipping the release there would leak the image.
    Bool InProcessExit();

    // Generation of the backend ES context that owns the driver ids currently handed
    // out. Bumped exactly once per DestroyEGLContext. Every backend twin that owns a
    // driver name (texture, framebuffer, renderbuffer, sampler) stamps this at
    // construction and compares it in its destructor: a twin outliving its context
    // must NOT glDelete* its id, because a successor context may already have recycled
    // that name and the delete would take out a live object of the new context.
    extern Uint g_backendContextGeneration;

    // Which optional pieces of state a draw needs synchronized before it is issued.
    // Index/indirect buffer syncs and the instancing-related work are skipped for
    // draws that provably cannot read them.
    enum class DrawSyncBit : Uint32 {
        None = 0,
        IndexBuffer = 1 << 0,
        IndirectBuffer = 1 << 1,
        Instancing = 1 << 2
    };
    // Deliberately the shared Flags<> rather than hand-written operators for this enum:
    // a namespace-local operator| here would hide MobileGL::operator|(Bit, Bit) from
    // every other scoped-enum flag set used inside this namespace.
    using DrawSyncFlags = Flags<DrawSyncBit>;

    // The GL-defined indirect command layouts, byte-identical to what the driver reads
    // out of a GL_DRAW_INDIRECT_BUFFER. Also the staging layout the multi-draw emulation
    // synthesizes commands into.
    struct DrawElementsIndirectCommand {
        Uint32 count = 0;
        Uint32 instanceCount = 0;
        Uint32 firstIndex = 0;
        Int32 baseVertex = 0;
        Uint32 baseInstance = 0;
    };

    struct DrawArraysIndirectCommand {
        Uint32 count = 0;
        Uint32 instanceCount = 0;
        Uint32 first = 0;
        Uint32 baseInstance = 0;
    };

    // Brings the whole draw-relevant frontend state onto the native ES context and binds
    // the program; every GL draw entry point calls it exactly once before issuing draws.
    void PrepareForDraw(DrawSyncFlags syncBits);
    // What an indexed draw has to do about primitive restart before it can be issued.
    //
    // Desktop GL restarts on an application-chosen index (glPrimitiveRestartIndex under
    // GL_PRIMITIVE_RESTART); GLES core restarts only on the all-ones value of the index type
    // (GL_PRIMITIVE_RESTART_FIXED_INDEX), which the render-state push enables for BOTH caps.
    // That leaves three cases, and the difference between the last two is not cosmetic - one
    // adds restarts, the other has to take away restarts the driver would otherwise make.
    enum class RestartSubstitutionKind : Uint8 {
        // Nothing to do: restart is off, the fixed-index cap is on, or the application's
        // restart index already IS the type's all-ones value. The overwhelmingly common answer.
        None,
        // The application's index is representable in this index type and differs from the
        // all-ones value: the index DATA has to be rewritten so the driver restarts where the
        // application asked.
        RewriteIndices,
        // The application's index cannot be held by this index type at all. GL 4.6 core 10.3.6
        // compares the fetched index, zero-extended, against the full 32-bit
        // PRIMITIVE_RESTART_INDEX, so no index can match and the draw restarts NOWHERE - but the
        // render-state push has already enabled the driver's fixed-index restart, so the
        // all-ones value has to be un-restarted for the duration of the draw.
        SuppressRestart,
    };
    RestartSubstitutionKind ResolveRestartSubstitution(GLenum indexType);

    // Turns the driver's fixed-index restart off for one draw and back on afterwards, for the
    // SuppressRestart case above. Separate from the substitution below because the multi-draw
    // tiers need it on its own: they rewrite the index stream themselves and only ever need the
    // cap half. Inert for every other kind, and it never touches the render-state shadow - it
    // puts the driver back exactly where SyncRenderState left it.
    class ScopedSuppressedPrimitiveRestart {
    public:
        explicit ScopedSuppressedPrimitiveRestart(RestartSubstitutionKind kind);
        ~ScopedSuppressedPrimitiveRestart();
        ScopedSuppressedPrimitiveRestart(const ScopedSuppressedPrimitiveRestart&) = delete;
        ScopedSuppressedPrimitiveRestart& operator=(const ScopedSuppressedPrimitiveRestart&) = delete;

    private:
        Bool m_suppressed = false;
    };

    // Swaps in a scratch element array buffer holding a copy of the index data in which the
    // application's restart index has been replaced by the value GLES restarts on. Inert
    // (and free) unless ResolveRestartSubstitution asks for it. The swap lives for the
    // object's lifetime, so it covers every pass of a viewport-routed draw, and the previous
    // GL_ELEMENT_ARRAY_BUFFER name is restored on destruction - which matters beyond tidiness,
    // because the VAO twin memoises that it already synced that binding.
    //
    // The copy may be WIDER than the source (see IndexType): when the source already contains
    // the type's all-ones value as an ordinary vertex index, that value cannot double as the
    // restart sentinel, and widening is the only way to keep both meanings. Callers must
    // therefore take the index type from this object, not from their own argument.
    class ScopedRestartIndexSubstitution {
    public:
        // count/indices describe the draw's index range when the CPU knows it. Pass
        // Nullopt for an indirect draw, whose count lives in GPU memory: the whole bound
        // element array buffer is rewritten instead, so every element keeps its position and
        // a GPU-resident firstIndex - an ELEMENT index, so it survives widening too - still
        // addresses the index it named.
        ScopedRestartIndexSubstitution(GLenum indexType, Optional<GLsizei> count, const void* indices);
        ~ScopedRestartIndexSubstitution();
        ScopedRestartIndexSubstitution(const ScopedRestartIndexSubstitution&) = delete;
        ScopedRestartIndexSubstitution& operator=(const ScopedRestartIndexSubstitution&) = delete;

        // False only when a substitution was needed and could not be made. The draw must
        // then be skipped: issuing it would let the driver silently drop every restart and
        // weld the primitives on either side together, which is worse than drawing nothing.
        Bool DrawIsValid() const { return m_valid; }
        // The element-array offset (or client pointer) the draw must use. Identical to what
        // was passed in unless a substitution was made.
        const void* Indices() const { return m_indices; }
        // The index type the draw must be issued with. Identical to the constructor's unless
        // the copy had to be widened to keep an all-ones vertex index distinguishable from the
        // restart sentinel.
        GLenum IndexType() const { return m_indexType; }

    private:
        // Declared before m_capOverride so it is initialized first (members initialize in
        // declaration order): the whole decision is made once, and both the cap override and the
        // constructor body read the same answer.
        RestartSubstitutionKind m_kind = RestartSubstitutionKind::None;
        ScopedSuppressedPrimitiveRestart m_capOverride;
        const void* m_indices = nullptr;
        GLenum m_indexType = 0;
        Uint m_previousBinding = 0;
        Bool m_substituted = false;
        Bool m_valid = true;
    };

    // Drops the scratch element array buffer the substitution above stages through. Like
    // MultiDrawImpl's scratch names it is abandoned rather than deleted: the name belongs to
    // the dead ES context, and deleting it would target whatever its successor handed out.
    void OnRestartSubstitutionContextDestroyed();
    // Feed the current program's gl_BaseInstance / gl_DrawID / gl_BaseVertex emulation
    // uniforms. All are no-ops when the program does not read the corresponding builtin.
    void SetCurrentBaseInstance(Uint32 baseInstance);
    void SetCurrentDrawID(Uint32 drawId);
    // GL's gl_BaseVertex is the base-vertex parameter of an indexed draw and zero for every
    // command that has none - including all the DrawArrays forms - so every draw path that
    // does not carry one must leave this at zero rather than inherit the last draw's value.
    void SetCurrentBaseVertex(Int32 baseVertex);
    // True when the current program actually reads gl_DrawID, i.e. when a batched
    // (single driver call) multi-draw tier would have to feed it one value for the whole
    // batch and would therefore be wrong.
    Int TextureBackendSampleCount(const MG_State::GLState::ITextureObject* texture);

    Bool CurrentProgramReadsDrawID();
    // Same question for gl_BaseVertex: a batched multi-draw tier cannot give each sub-draw
    // its own base vertex through a uniform either.
    Bool CurrentProgramReadsBaseVertex();
    // Both of the above, conservatively, for a caller that must decide BEFORE PrepareForDraw
    // has synced the program - where "does not read it" is indistinguishable from "cannot be
    // asked yet". Answers true whenever the backend twin is missing or predates the current
    // link.
    Bool CurrentProgramMayNeedPerSubDrawBuiltins(Bool batchCarriesBaseVertices);

    // ---- gl_ViewportIndex routing emulation, draw half ---------------------------------------
    //
    // GLES has ONE viewport, ONE scissor rectangle and ONE depth range; GL 4.1 has sixteen of
    // each, selected per primitive by gl_ViewportIndex. There is no ES entry point to program the
    // other fifteen with (GL_OES_viewport_array exists but Adreno 830 does not have it, verified
    // three ways), so the only way to rasterize a primitive against index i's rectangle is to
    // make index i's rectangle THE viewport for the duration of a draw - which means issuing the
    // draw once per distinct viewport state and letting the fragment stage throw away the
    // primitives that belong to the other indices (the gate Managers.cpp injects).
    //
    // Indices whose whole state tuple (viewport rectangle, scissor rectangle, scissor-test enable,
    // depth range) is identical share ONE pass, so the overwhelmingly common case - every index
    // still holding what glViewport/glScissor/glDepthRange broadcast to all sixteen - collapses
    // to a single pass with an all-ones gate mask, i.e. one draw and no behavior change at all.
    //
    // Whether emulation runs. Off only under MOBILEGL_ESPRYT_FORCE_VIEWPORT_ARRAY_EMULATION falsy, which
    // restores the pre-emulation path as a negative control.
    Bool ViewportArrayEmulationEnabled();
    // Whether ANY program built in this process has come out with a viewport gate. Sticky once
    // true; it exists so that BeginViewportRoutingPasses - which runs on every draw of every
    // workload - can answer with one static load in the case that matters, which is every
    // application that has never heard of gl_ViewportIndex.
    extern Bool g_anyProgramRoutesViewportIndex;
    // Number of times the current draw has to be issued. Always >= 1, and exactly 1 - with no
    // state touched - whenever the current program does not route viewports, whenever every
    // configured index shares one state, and whenever replaying would multiply a side effect the
    // fragment gate cannot undo (transform feedback, rasterizer discard). Also seeds the pass
    // mask uniform for that single-pass case, so a gated fragment shader never runs against the
    // zero every GLSL uniform starts at - which would discard the whole draw.
    Uint BeginViewportRoutingPasses();
    // Push pass `pass`'s viewport / scissor / scissor-test / depth range onto the ES context and
    // set the gate mask to the indices it serves. Only called when the count above exceeds 1.
    void ApplyViewportRoutingPass(Uint pass);
    // Restore the gate mask and mark the render-state shadow dirty, so the next ordinary draw
    // re-pushes index 0's state. Takes the count so it can do nothing at all in the common case.
    void EndViewportRoutingPasses(Uint passCount);

    namespace TextureImpl {
        struct SampledTextureBinding;
        void NoteDrawTextureReads();
    } // namespace TextureImpl

    // Issue one draw, replayed once per viewport-routing pass. Every application-visible draw
    // entry point wraps its native glDraw* call in this; the internal blit and clear helpers
    // deliberately do not, because they bind their own programs, which never route.
    template <typename IssueDraw>
    inline void ForEachViewportRoutingPass(IssueDraw&& issue) {
        TextureImpl::NoteDrawTextureReads();
        const Uint passCount = BeginViewportRoutingPasses();
        for (Uint pass = 0; pass < passCount; ++pass) {
            if (passCount > 1) {
                ApplyViewportRoutingPass(pass);
            }
            issue();
        }
        EndViewportRoutingPasses(passCount);
    }

    namespace BufferImpl {
        const GLenum TempBufferTarget = GL_ARRAY_BUFFER;

        // --- Buffer-mutation epoch -------------------------------------------------
        // Manager-wide monotonic counter: it moves whenever ANY buffer resource may
        // have gone from draw-clean to dirty. Draw-path memos read it once per pass
        // (CurrentBufferMutationEpoch, acquire), re-run their IsBufferDrawClean
        // probes only when it moved, and stamp the PRE-pass value after a pass in
        // which every probe came up clean - so a concurrent bump lands strictly
        // after the stamped value and forces a re-probe on the next pass no matter
        // how the probe interleaved with the mutation. Conservative-correct: a bump
        // never skips work, it only re-runs the probes once.
        //
        // Every clean->dirty transition path bumps it (BumpBufferMutationEpoch,
        // release, AFTER the mutation lands so an acquire reader that still sees
        // the old epoch cannot have missed the mutation):
        //   * the frontend BufferBackendOps table - Respecify, SubData,
        //     FlushMappedRange, AcquirePersistentMap, ReadbackFromGpu, OnDestroy -
        //     which every frontend change-serial bump and every pending-range
        //     queueing reaches while ops are registered (upload, orphan/respecify,
        //     map flush/unmap writeback, persistent-map adoption, delete/pooling);
        //   * backend-initiated shadow writebacks that bump the frontend change
        //     serial without an op: transform-feedback capture readback
        //     (XfbImpl::ReadbackCapturedRanges and the scatter path) and every
        //     pack-PBO WritebackFromBackend site (glReadPixels/glGetTexImage);
        //   * RegisterBufferBackendOps/UnregisterBufferBackendOps - while ops are
        //     unregistered, frontend writes advance serials silently, so both edges
        //     of that window re-open every memo;
        //   * OnBackendContextDestroyed - the buffer context generation moved, so
        //     every previously clean resource is invalid.
        // NOT bumped (cleanliness provably unchanged): MarkGpuWritten (the backend
        // copy is authoritative; IsBufferDrawClean does not consult it),
        // NotifyContentWrite on a GPU-resident buffer (persistent-mapped resources
        // are clean by construction), and EnsureBufferResource itself (it only
        // repairs toward clean). A non-persistent map (draws on it are GL errors
        // the frontend rejects) sets IsMapped without an op; persistent maps reach
        // AcquirePersistentMap or (FLUSH_EXPLICIT) publish only via FlushMappedRange.
        inline constexpr Uint8 kBufferDrawRoleVertex = 1u << 0;
        inline constexpr Uint8 kBufferDrawRoleIndex = 1u << 1;
        inline constexpr Uint8 kBufferDrawRoleUniform = 1u << 2;
        inline constexpr Uint8 kBufferDrawRoleIndexedBatch = 1u << 3;
        inline constexpr Uint8 kBufferDrawRoleAll =
            kBufferDrawRoleVertex | kBufferDrawRoleIndex | kBufferDrawRoleUniform | kBufferDrawRoleIndexedBatch;

        Uint64 CurrentBufferMutationEpoch();
        Uint64 CurrentVertexBufferMutationEpoch();
        Uint64 CurrentIndexBufferMutationEpoch();
        Uint64 CurrentUniformBufferMutationEpoch();
        Uint64 CurrentIndexedBatchBufferMutationEpoch();
        void BumpBufferMutationEpoch();
        // P5e (vi), CONTRACT-P5E §5.1's first pin: how many bumps came from a thread other than
        // the apply thread WHILE an apply thread was running, under a live transport. The
        // record arm's clean gate stamps this counter and skips its probes while the stamp
        // holds, so "who may move it" is a question the phase has to answer with a number
        // rather than with a reading of the call graph. Expected 0 for any session; the bump
        // itself is Fatal on that path under the strict lane, and the answer at this head is
        // that the only non-apply-thread bump in the tree happens at bring-up, BEFORE the apply
        // thread exists (BackendObject_DirectGLES::Initialize's RegisterBufferBackendOps), and
        // is therefore not counted here.
        Uint64 BufferMutationEpochBumpsOffTheApplyThread();

        // The DirectGLES storage behind one frontend buffer. Owned (refcounted) by
        // the frontend BufferObject; immediate BufferBackendOps keep it current, so
        // draw-time "sync" reduces to ensuring the storage exists.
        class GLESBufferResource : public MG_State::GLState::BackendBufferResource {
        public:
            Uint id = 0;
            SizeT storageSize = 0;
            Bool storageInitialized = false;
            // ES context generation this resource's id belongs to; ids from a
            // destroyed context are invalid and must not be deleted or reused.
            Uint contextGeneration = 0;
            // Frontend change serial the backend storage reflects. When immediate
            // ops cannot run (ops unregistered, no current context), this lags and
            // EnsureBufferResource falls back to a full re-upload. Atomic: read on
            // the context-owning thread while ops on other threads may update it.
            std::atomic<Uint64> syncedChangeSerial{0};
            // Ops that arrived while no ES context was current on the calling thread
            // (or before storage existed); replayed by EnsureBufferResource. The ES
            // context migrates between app threads, so deferring ops can race with
            // the owning thread replaying them: guard both fields with pendingMutex.
            Bool pendingRespecify = false;
            VecRange1D pendingRanges;
            // App bytes for an ADOPTED store, awaiting their GPU-ordered landing (ring
            // stage + glCopyBufferSubData at the next sync; see
            // BufferBackendOps::ResidentSubData). The frontend keeps such writes out of
            // the coherent mapping - an in-place host write tears the in-flight frames
            // still reading the old bytes. Guarded by pendingMutex like pendingRanges.
            struct PendingResidentWrite {
                SizeT offset = 0;
                Vector<Uint8> bytes;
            };
            Vector<PendingResidentWrite> pendingResidentWrites;
            mutable std::mutex pendingMutex;
            // Mirrors whether any mutex-guarded pending state may exist, letting draw-clean
            // probes skip pendingMutex on steady-state buffers.
            mutable std::atomic<Bool> hasPendingWork{true};
            // Sticky bitmask of draw roles (vertex/index/uniform) this resource has entered, so
            // mutations bump only the role epochs that may hold a clean stamp for it.
            std::atomic<Uint8> drawRoleMask{0};
            std::atomic<Uint64> drawMutationSerial{0};
            // Buffer-mutation epoch (see CurrentBufferMutationEpoch) at which this
            // resource last probed IsBufferDrawClean == true, 0 = never (epochs start
            // at 1). Written only on the draw thread; per-draw resource consumers
            // (the UBO binding walk) skip the probe while their pre-pass epoch read
            // matches, exactly like the per-VAO memo stamps.
            Uint64 drawCleanEpoch = 0;
            static constexpr Uint64 NeverMutatedFrame = ~Uint64{0};
            std::atomic<Uint64> lastMutatedFrame{NeverMutatedFrame};
            // Frame serial whose completion retires the last glCopyBufferSubData the upload
            // ring staged INTO this store (the flush ladder's ring tier: FlushPendingRangesNow
            // on the pull arm, FlushPendingRangesFrom on the push arm); 0 = none. Until it
            // retires, both keep every partial range off the range-invalidating map: on
            // Adreno 830 that map, on a store with a queued copy, loses the copy (see
            // FlushPendingRangesNow and InvalidateFlushAccessFor). Draw thread only, like the
            // flush.
            Uint64 ringCopyRetireSerial = 0;
            // Zero-copy coherent persistent map (EXT_buffer_storage): the GL store is
            // immutable, persistently+coherently mapped, and persistentPtr is what the app
            // (and the frontend PipeResource) write into directly. While set, draw-time
            // sync is a no-op and no per-draw glBufferSubData is issued. Cleared on ES
            // context loss.
            Bool persistentMapped = false;
            void* persistentPtr = nullptr;
            // The GL store behind `id` was created with glBufferStorageEXT and is
            // therefore IMMUTABLE - glBufferData cannot respecify it and it must never be
            // recycled through the size-keyed buffer pool. Tracked separately from
            // persistentMapped because the two come apart: a glMapBufferRange that fails
            // after its glBufferStorageEXT succeeded leaves immutable storage behind with
            // no map, and a respecification then has to retire the id rather than hand it
            // to glBufferData, which the driver would silently refuse.
            Bool immutableStorage = false;
            TwinKey owner{};
            SharedPtr<std::atomic<Bool>> mapLifetime;
        };

        inline Bool MarkBufferDrawRole(GLESBufferResource* resource, Uint8 roles) {
            if (!resource || (resource->drawRoleMask.load(std::memory_order_relaxed) & roles) == roles) return false;
            resource->drawRoleMask.fetch_or(roles, std::memory_order_release);
            return true;
        }

        inline Bool CanCacheIndexedBuffer(const GLESBufferResource& resource, Uint64 frame) {
            const Uint64 lastMutation = resource.lastMutatedFrame.load(std::memory_order_acquire);
            return lastMutation == GLESBufferResource::NeverMutatedFrame ||
                   (frame > lastMutation && frame - lastMutation >= 2);
        }

        inline Bool IsIndexedBatchBuffer(const GLESBufferResource& resource) {
            return (resource.drawRoleMask.load(std::memory_order_acquire) & kBufferDrawRoleIndexedBatch) != 0;
        }

        GLESBufferResource* FindBufferResource(const MG_State::GLState::BufferObject* buffer);
        GLESBufferResource* EnsureBufferResource(MG_State::GLState::BufferObject* buffer);
        Bool IsBufferDrawClean(const MG_State::GLState::BufferObject* buffer, const GLESBufferResource* resource);
        Bool SyncIndexedUniformBuffer(const MG_State::GLState::BufferObject& buffer, GLESBufferResource& resource);
        const Uint8* ReadBufferBytes(MG_State::GLState::BufferObject* buffer);
        Uint CurrentBufferContextGeneration();

        // TIER 1 OF THE THREE-TIER FLUSH LADDER, AS A PURE FUNCTION (P5 b1).
        //
        // `GL_MAP_INVALIDATE_RANGE_BIT` is not a hint, it is an ASSERTION THAT THE OLD BYTES
        // ARE DEAD - and it is only true of the bytes this call is about to rewrite from the
        // authoritative shadow. ManagersBuffers.cpp's FlushPendingRangesFrom records what happens when it is not:
        // widening the map to page bounds "looked free and was not - the widened bytes
        // clobbered GPU-written data (an SSBO counter beside the app's SubData) with the stale
        // shadow". It fails SILENTLY, unlike tier 3, which only stalls.
        //
        // WHY IT IS A FUNCTION NOW, AND WHY IT TAKES THE MAP RANGE SEPARATELY FROM THE QUEUED
        // ONE. Under split the bytes are not re-read at every use any more: the server may not
        // hold a pointer into the client's shadow at all (R-11), so `hostBase` becomes a
        // SNAPSHOT taken into SEG_STAGE at emission, and the window between the snapshot and
        // the apply is new. A snapshot that covers less than the map does is exactly the
        // widening that drew blood, with a thread boundary instead of a page alignment as the
        // cause - so the two extents are separate parameters and a disagreement returns 0
        // ("do not take tier 1"), which drops the range onto the staging ring and costs a copy
        // rather than a corruption.
        //
        // `ringCopyInFlight`: the store still has an upload-ring glCopyBufferSubData queued that the
        // GPU may not have run (GLESBufferResource::ringCopyRetireSerial not yet retired).
        //
        // Returns the glMapBufferRange access bits, or 0 when tier 1 must not be taken.
        inline constexpr SizeT kEsprytInvalidateRangeMinBytes = 128u * 1024u;
        constexpr GLbitfield InvalidateFlushAccessFor(SizeT queuedStart, SizeT queuedEnd, SizeT mapStart, SizeT mapEnd,
                                                      SizeT limit, SizeT storageSize, Bool ringCopyInFlight) {
            if (mapEnd <= mapStart) return 0u;
            // THE WIDENING REFUSAL. Not >=, not "covers": exactly, in both directions. A map
            // narrower than the queued range leaves bytes unwritten inside a range it has just
            // declared dead, which is the same corruption read the other way round.
            if (mapStart != queuedStart || mapEnd != queuedEnd) return 0u;
            const SizeT size = mapEnd - mapStart;
            const Bool wholeBuffer = mapStart == 0 && mapEnd == limit && limit == storageSize;
            // A partial range below the threshold goes to the ring instead: the map's
            // page-substitution fast path needs a page-coverable range to engage, and below it
            // the driver falls back to waiting out the WAR hazard on the CPU.
            if (!wholeBuffer && size < kEsprytInvalidateRangeMinBytes) return 0u;
            // A partial range-invalidating map must not overtake a ring copy into this store the GPU
            // has not run yet. Adreno 830 answers such a map on a store with a copy still queued by
            // losing the copy (dev f973008c, the pull arm's FlushPendingRangesNow: create-instancing
            // drew whole Embeddium terrain sections empty, SSIM 0.870). The range goes to the ring
            // instead, GPU-ordered behind the copies. The whole-buffer orphan-map is exempt: it
            // rewrites every byte from the shadow the queued copies were taken from.
            if (!wholeBuffer && ringCopyInFlight) return 0u;
            return GL_MAP_WRITE_BIT | (wholeBuffer ? GL_MAP_INVALIDATE_BUFFER_BIT : GL_MAP_INVALIDATE_RANGE_BIT);
        }

        // P15: WRITE RENAMING FOR A SMALL STORE. The draw-time drain sends a partial range below
        // the tier-1 threshold through the upload ring, and every such range is one
        // glCopyBufferSubData: a GPU copy job the driver builds on the render thread (FCL MC 1.21.5
        // monolith on Adreno 830: 0.08 of the drain's 0.105 ms/frame) and then runs on the GPU
        // timeline. Minecraft's immediate-mode batches rewrite a small per-format vertex buffer from
        // offset 0 before each draw, so these ranges are partial writes of tiny stores (the
        // 1.21.5 in-world trace: ~122 a frame, 81 of them into 288-byte stores). For such a store
        // the drain rewrites the WHOLE store from the host bytes instead, which is tier 1's
        // whole-buffer orphan-map: draws already recorded keep the old storage, draws after read the
        // new one, and no copy job is recorded - the rename Magma's RenameBusyWireStore makes under
        // the same 64 KiB bound.
        //
        // The bytes the rename moves that the queue did not ask for are bounded by
        // kEsprytWholeStoreRenameMaxExtraBytes: a 128-byte write into a 53 KiB index store stays a
        // ring copy rather than becoming a 53 KiB memcpy. On that trace the bound keeps 108 of the
        // 122 renames for 101 KiB of extra host copying a frame; renaming every store up to 64 KiB
        // would copy 811 KiB.
        //
        // Widening a map past the queued range is the edge that already drew blood (the note on
        // InvalidateFlushAccessFor): it is only exact when the host bytes ARE the store, byte for
        // byte, outside the queued ranges too. So every way the store can hold bytes the host
        // copy does not is a refusal, and the caller passes them in as one flag: a shader write
        // since the last whole readback (serverGpuWritten), queued resident writes, a coherent or
        // imported store, immutable storage. `hostBytesCoverStore` is the host copy's own extent:
        // the frontend shadow on monolith, the staged coverage under split. `mapUsable` is tier 1's
        // own gate - without the map the whole range would just be a bigger ring copy.
        //
        // `queuedBytes` is the sum of the queued ranges clamped to the store (VecRange1D keeps them
        // disjoint).
        inline constexpr SizeT kEsprytWholeStoreRenameMaxBytes = 64u * 1024u;
        inline constexpr SizeT kEsprytWholeStoreRenameMaxExtraBytes = 8u * 1024u;
        constexpr Bool WholeStoreRenameApplies(SizeT storageSize, SizeT frontendSize, SizeT queuedBytes,
                                               Bool hostBytesCoverStore, Bool storeHoldsBytesTheHostDoesNot,
                                               Bool mapUsable) {
            if (!mapUsable || !hostBytesCoverStore || storeHoldsBytesTheHostDoesNot) return false;
            if (storageSize == 0 || storageSize > kEsprytWholeStoreRenameMaxBytes) return false;
            if (frontendSize != storageSize || queuedBytes == 0 || queuedBytes > storageSize) return false;
            return storageSize - queuedBytes <= kEsprytWholeStoreRenameMaxExtraBytes;
        }

        // Registered as the frontend's BufferBackendOps at backend init and on
        // every MakeCurrent (the ES context can be destroyed and recreated, e.g.
        // by the trace replayer's probe context).
        void RegisterBufferBackendOps();
        void UnregisterBufferBackendOps();
        // The ES context died: unregister ops, invalidate all outstanding GL ids
        // (they belonged to the dead context) and drop deferred deletes.
        // P14: a server session ended while another session's native context is still alive (one
        // process-wide share group): drops only the ending session's own staged bytes.
        void OnBackendContextDestroyed();
        void OnShareGroupDestroyed(Uint64 sessionKey, Uint64 shareGroupToken);
        void RevokeResidentBuffersForCurrentSession();

        // Deletes GL buffers whose owning frontend objects died (possibly on a
        // thread without a current ES context). Called from draw-time sync.
        void ProcessDeferredBufferReleases();

        // glBindBuffer with a redundant-bind cache for GL_ARRAY_BUFFER.
        void BindBufferId(GLenum target, Uint id);
        void InvalidateArrayBufferBindingCache();
        // Redundant-bind caches for the driver-level GL_PIXEL_PACK/UNPACK_BUFFER
        // bindings. Every backend readback (glReadPixels / pack-PBO map) and pixel
        // upload site routes its binding through these so the shadow always matches
        // the driver; the resting state between operations is 0, which keeps any
        // path that implicitly assumes "no PBO bound" correct. Scrubbed when a
        // buffer id is deleted/pooled (GL resets a deleted buffer's bindings to 0,
        // and a recycled name matching the shadow would false-skip the rebind) and
        // invalidated on MakeCurrent (context may reset).
        void BindPixelPackBufferId(Uint id);
        void BindPixelUnpackBufferId(Uint id);
        void InvalidatePixelBufferBindingCaches();
        // A GL buffer id is being deleted by code outside BufferImpl (e.g. the VAO
        // client-attribute staging buffers): scrub every buffer-binding shadow that
        // could false-skip when the name is recycled.
        void DeleteRawBufferId(Uint& id);
        // Bumped whenever a live GLESBufferResource's driver id is retired and re-minted
        // while its frontend buffer stays alive (persistent-map adoption, immutable-store
        // retire). The VAO twins' baked glVertexAttribPointer / element-array bindings
        // key on FRONTEND versions, which a backend-side re-mint does not move - without
        // this generation the driver VAO would keep fetching through the deleted id (or
        // its retained store) forever. Compared and stamped by
        // BackendVertexArrayObject::SyncToBackend.
        extern Uint64 g_bufferBackendIdGeneration;
        void BindBufferBaseCached(GLenum glTarget, Uint index, Uint id);
        void BindBufferRangeCached(GLenum glTarget, Uint index, Uint id, GLintptr offset, GLsizeiptr size);
        void InvalidateIndexedBufferBindingCache();
        // The transform feedback capture points are per-transform-feedback-OBJECT state, so
        // every glBindTransformFeedback swaps all of them under the shadow above. XfbImpl
        // calls this on each bind/delete.
        void InvalidateTransformFeedbackBindingShadows();
        // Re-issues the GL_ATOMIC_COUNTER_BUFFER binding points a program's shaders declare as
        // GL_SHADER_STORAGE_BUFFER bindings at the reserved slots the transpiled ESSL was built
        // against (BackendProgramObjectImpl::GetAtomicCounterBindings /
        // GetAtomicCounterEsslBindingTop). ES has no counter-buffer target at all, so without
        // this the shader reads a storage block nobody ever bound a buffer to and the buffer the
        // application bound never reaches the driver.
        void SyncAtomicCounterBuffers(const Vector<Int>& glBindings, Int esslBindingTop);
        // Buffer-storage pool maintenance. TrimBufferPool evicts over-budget entries
        // (called once per frame from Present); ClearBufferPool drops all pooled ids
        // without glDeleteBuffers (called when the ES context is going away).
        void TrimBufferPool();
        void ClearBufferPool();

        // --- Global-UBO ring ------------------------------------------------------
        // One persistently+coherently mapped buffer (EXT_buffer_storage) shared by
        // every program's lowered default-uniform block. Each content change is
        // bump-allocated into a fresh slot and bound with glBindBufferRange, so the
        // CPU never rewrites bytes the GPU may still be reading — the per-draw
        // glBufferSubData into one static UBO forced Adreno to resolve that
        // write-after-read hazard on every uniform-dirtying draw (MC dirties
        // uniforms every draw). Reclamation rides the Present() frame-fence
        // watermark; no ring bytes are recycled before their frame's GPU work
        // completed.
        //
        // A program's cached slot, reusable within one frame while the frontend UBO
        // content version is unchanged. Cross-frame reuse is intentionally not
        // attempted: later same-frame allocations may recycle bytes of completed
        // frames, so re-referencing them would need per-bind pinning — rewriting
        // GetUBOSize() bytes once per program per frame is far cheaper.
        struct UboRingAllocation {
            Uint32 contentVersion = ~0u;     // frontend UBO content version held at `offset`
            Uint32 ringGeneration = 0;       // ring identity the slot lives in (0 = never valid)
            Uint64 frameSerial = ~Uint64{0}; // frame the slot was written in
            SizeT offset = 0;
        };
        // False when the feature is disabled, EXT_buffer_storage / fences are
        // missing, the ES context is not current, or ring creation already failed
        // under this context (callers then take the legacy glBufferSubData path).
        Bool UboRingAvailable();
        // Bump-allocate `size` bytes aligned to GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT.
        // Grows the ring (new GL store, generation bump) when the in-flight span
        // would be overrun. Returns false when storage (re)creation fails.
        Bool UboRingAllocate(SizeT size, SizeT& outOffset);
        // The per-draw slot dance in ONE ring lookup (the ring is per native context, and each
        // lookup of it is a thread-local probe): Unavailable when the ring cannot serve (the
        // caller takes the in-place upload), Reused when `slot` already holds this content in
        // this frame and ring generation, Allocated when a fresh slot was carved (`outWrite`
        // is where its bytes go), Failed when allocation failed. `outBufferId` names the ring
        // store for Reused and Allocated.
        enum class UboRingSlotState : Uint8 {
            Unavailable,
            Reused,
            Allocated,
            Failed
        };
        struct PersistentRing;
        UboRingSlotState UboRingPrepareSlot(UboRingAllocation& slot, Uint32 contentVersion, Uint64 frameSerial,
                                            SizeT bindSize, void*& outWrite, Uint& outBufferId);
        // The indexed batch guarantees the native context, its ring node and the frame stay current.
        PersistentRing* PrepareIndexedDrawUboRing();
        UboRingSlotState UboRingPrepareSlot(PersistentRing* ring, UboRingAllocation& slot, Uint32 contentVersion,
                                            Uint64 frameSerial, SizeT bindSize, void*& outWrite, Uint& outBufferId);
        void* UboRingMappedPtr();
        Uint UboRingBufferId();
        Uint32 UboRingGeneration();
        // Present()-time upkeep: records the frame's high-water mark for reclamation
        // and deletes grown-away ring stores once the GPU is done with them.
        void UboRingOnPresent();

        // --- Texture unpack-PBO ring ----------------------------------------------
        // The same persistent-mapped bump allocator, staging TEXTURE UPLOADS. A
        // glTexSubImage from client memory hands the driver a pointer it must read
        // before the call returns, so the copy has to be ordered against whatever GPU
        // work still reads the destination texture: Mali resolves that by BLOCKING the
        // calling thread (osup_sync_object_wait) instead of ghosting, and Minecraft
        // re-uploads animated atlas sprites and the lightmap every tick into textures
        // the in-flight frame is still sampling. Staging the bytes into a
        // GPU-visible unpack PBO and passing an OFFSET instead lets the driver queue
        // the copy in the command stream with no CPU wait at all.
        //
        // Same reclamation contract as the UBO ring: no ring bytes are recycled before
        // the frame that referenced them completed on the GPU, so a staged block stays
        // intact for as long as the queued transfer can still be reading it. The store
        // therefore settles at roughly (bytes staged per frame) x (frames in flight),
        // which is what to watch if this ring ever shows up in an RSS regression: it
        // grows on demand from 4 MiB and is capped, not unbounded.
        //
        // False when the feature is disabled (MOBILEGL_ESPRYT_DISABLE_UNPACK_RING),
        // EXT_buffer_storage / fences are missing, the ES context is not current, or
        // ring creation already failed under this context. Callers then upload from
        // the client pointer exactly as before.
        Bool UnpackRingAvailable();
        // Bump-allocate `size` bytes aligned to 64 (a PBO-sourced glTexSubImage only
        // owes the driver the pixel type's own alignment). Grows the ring when the
        // in-flight span would be overrun; false when the request exceeds the ring's
        // size cap or storage (re)creation fails.
        Bool UnpackRingAllocate(SizeT size, SizeT& outOffset);
        void* UnpackRingMappedPtr();
        Uint UnpackRingBufferId();
        // Largest single staging request the ring can ever satisfy.
        SizeT UnpackRingMaxBytes();
        void UnpackRingOnPresent();

        // --- Buffer upload ring ---------------------------------------------------
        // The same persistent-mapped bump allocator, staging APP BUFFER UPDATES
        // (glBufferSubData / non-persistent map flushes) whose destination store may
        // still be referenced by in-flight GPU work. Mali resolves that WAR hazard by
        // BLOCKING the calling glBufferSubData (osup_sync_object_wait) until every
        // referencing job retires - Minecraft 26.3 rewrites its chunk-section and
        // dynamic-transform UBOs and streams chunk meshes with per-frame SubData, and
        // each such call serialized against the whole GPU queue (~1 fps while chunks
        // stream in, and again on every camera pan). App SubData ranges are queued on
        // the resource instead (the frontend shadow already holds the bytes) and
        // draw-time sync drains them: bytes staged into this ring, then one
        // glCopyBufferSubData per merged range - the copy is ordered on the GPU
        // timeline, so the hazard costs no CPU wait. Reclamation contract identical
        // to the other two rings. MOBILEGL_ESPRYT_DISABLE_UPLOAD_RING restores the
        // historical immediate-upload path (negative control / escape hatch).
        void UploadRingOnPresent();
    } // namespace BufferImpl

    namespace VertexArrayImpl {
        class BackendVertexArrayObject {
        public:
            BackendVertexArrayObject();
            ~BackendVertexArrayObject();
            using Frontend = MG_State::GLState::VertexArrayObject;
            using Buffer = MG_State::GLState::BufferObject;
            void Sync(const Frontend& vao, const IntegerAttributePlan& plan, Uint32 baseInstance, Buffer* index);
            void Bind() const;
            Bool SyncIndexedBindings(const Frontend& vao, Uint32 changedBindings, const Buffer* changedIndex,
                                     Bool& cacheAcrossPreparations);
            Uint GetBackendVertexArrayId() const { return m_backendVAOId; }
            Uint64 BufferIdGeneration() const { return m_bufferIdGeneration; }
            Bool CanBindForNativeIndexedDraw() const {
                return m_backendVAOId && m_plain && m_indexId && !m_retypeMask && !m_baseInstance;
            }
            void RetireContext();

            struct ResolvedDrawBuffers {
                struct Entry {
                    Buffer* frontend = nullptr;
                    BufferImpl::GLESBufferResource* resource = nullptr;
                    Uint64 mutationSerial = 0;
                };
                Bool valid = false;
                Uint64 configVersion = 0;
                Uint count = 0;
                Uint64 vboCleanEpoch = 0;
                Uint64 iboCleanEpoch = 0;
                Uint64 indexLifetime = 0;
                BufferImpl::GLESBufferResource* iboResource = nullptr;
                Uint64 iboMutationSerial = 0;
                Array<Entry, Frontend::MAX_VERTEX_ATTRIBS> entries;
            };
            ResolvedDrawBuffers& GetResolvedDrawBuffersMemo() { return m_resolvedDrawBuffers; }

            struct PendingAttribValueMask {
                Bool valid = false;
                Uint64 configVersion = 0;
                Uint32 activeMask = 0;
                Uint32 pendingMask = 0;
            };
            PendingAttribValueMask& GetPendingAttribValueMaskMemo() { return m_pendingAttribValueMask; }
            Uint32 GetDisabledEnabledAttribMask() const { return m_disabledEnabledAttribMask; }

        private:
            Bool SyncConvertedAttribute(Uint index, const MG_State::GLState::VertexAttribute& attribute, Buffer& buffer,
                                        Uint32 baseInstance);
            Bool SyncSeparateBindings(const Frontend& vao, Uint32 baseInstance, Uint32 retypeMask);
            void HostSetEnabled(Uint index, Bool enabled);
            void HostSetDivisor(Uint index, Uint32 divisor);
            void HostForgetAll();
            void ReleaseDriverObjects(Bool contextDead);

            struct AttributeFormat {
                GLint size = 0;
                GLenum type = 0;
                Bool normalized = false;
                Bool integer = false;
                Uint relativeOffset = 0;
                Uint binding = 0;
                bool operator==(const AttributeFormat&) const = default;
            };
            struct VertexBinding {
                Uint id = 0;
                SizeT offset = 0;
                GLint stride = -1;
                Uint divisor = ~0u;
            };
            struct ConvertedAttributeStream {
                Uint64 sourceLifetime = 0;
                Uint64 sourceChangeSerial = 0;
                SizeT sourceOffset = 0;
                SizeT sourceStride = 0;
                DataType sourceType = DataType::Float32;
                SizeT componentCount = 0;
                SizeT elementCount = 0;
                Bool valid = false;
                Bool bgra = false;
            };

            Uint m_backendVAOId = 0;
            Uint m_indexId = 0;
            Uint64 m_nativeContextSerial = 0;
            TwinKey m_owner{};
            Uint64 m_bufferIdGeneration = 0;
            Uint64 m_configVersion = 0;
            Uint32 m_baseInstance = 0;
            Uint32 m_retypeMask = 0;
            Uint32 m_disabledEnabledAttribMask = 0;
            Uint32 m_hostEnabledMask = 0;
            Uint32 m_hostEnabledKnownMask = 0;
            Uint32 m_hostDivisorKnownMask = 0;
            Bool m_synced = false;
            Bool m_plain = false;
            Uint32 m_activeSeparateBindings = 0;
            Bool m_separate = false;
            Bool m_conversion = false;
            Bool m_client = false;
            PendingAttribValueMask m_pendingAttribValueMask;
            ResolvedDrawBuffers m_resolvedDrawBuffers;
            Array<AttributeFormat, Frontend::MAX_VERTEX_ATTRIBS> m_formats{};
            Array<VertexBinding, Frontend::MAX_VERTEX_ATTRIB_BINDINGS> m_bindings{};
            Array<Uint32, Frontend::MAX_VERTEX_ATTRIBS> m_hostDivisor{};
            Array<Uint, Frontend::MAX_VERTEX_ATTRIBS> m_convertedAttributeBufferIds{};
            Array<ConvertedAttributeStream, Frontend::MAX_VERTEX_ATTRIBS> m_convertedAttributeStreams{};
        };

        BackendVertexArrayObject* GetVaoTwin(const MG_State::GLState::VertexArrayObject* vao);
        MG_State::GLState::BufferObject* BoundIndexBuffer();
        void OnNativeContextDestroyed(Uint64 contextSerial);
        void OnShareGroupDestroyed(const TwinKey& key);
        void BindBackendVAOId(Uint id);
        void InvalidateVAOBindingCache();
        void NoteVAOIdDeleted(Uint id);
        Bool BackendUsesNativeBaseInstance();
    } // namespace VertexArrayImpl

    namespace TextureImpl {
        // Drives the actual unpack save/restore helper without needing a texture upload.
        void ExerciseDefaultUnpackScopeForTesting();
        inline Bool IsSupportedTextureTarget(TextureTarget target) {
            // Every desktop-only target is stored on an ES one; see MapToBackendTextureTarget.
            (void)target;
            return true;
        }

        // ES has none of the desktop-only targets: 1D textures are stored as 2D (height 1), 1D
        // arrays as 2D arrays (height 1, layers in depth), and rectangle textures as plain 2D -
        // they are single-level and already clamp, so only the non-normalized coordinates differ.
        // Must match the shader-side emulation: SPIRV-Cross handles 1D/1D-array itself, and
        // ShaderCompiler::LowerRectImages rewrites rectangle images (declining any module
        // whose lookups are not integer-coordinate, which SPIRV-Cross then still rejects).
        inline TextureTarget MapToBackendTextureTarget(TextureTarget target) {
            switch (target) {
            case TextureTarget::Texture1D:
            case TextureTarget::TextureRectangle:
            case TextureTarget::External:
                return TextureTarget::Texture2D;
            case TextureTarget::Texture1DArray:
                return TextureTarget::Texture2DArray;
            default:
                return target;
            }
        }

        inline GLenum ConvertTextureTargetToBackendGLEnum(TextureTarget target) {
            return MG_Util::ConvertTextureTargetToGLEnum(MapToBackendTextureTarget(target));
        }

        inline GLenum ConvertTextureUploadTargetToBackendGLEnum(TextureUploadTarget uploadTarget) {
            switch (uploadTarget) {
            case TextureUploadTarget::Texture1D:
            case TextureUploadTarget::TextureRectangle:
                return GL_TEXTURE_2D;
            case TextureUploadTarget::Texture1DArray:
                return GL_TEXTURE_2D_ARRAY;
            default:
                return MG_Util::ConvertTextureUploadTargetToGLEnum(uploadTarget);
            }
        }

        // 1D arrays store layers in the state-side height; the ES 2D-array image keeps height 1 and
        // moves the layer count into depth.
        inline IntVec3 GetBackendUploadSize(TextureTarget stateTarget, const IntVec3& texelSize) {
            if (stateTarget == TextureTarget::Texture1DArray) {
                return {texelSize.x(), 1, texelSize.y()};
            }
            return texelSize;
        }

        inline Bool IsMultisampleTextureTarget(TextureTarget target) {
            return target == TextureTarget::Texture2DMultisample || target == TextureTarget::Texture2DMultisampleArray;
        }

        inline Bool SupportsWrapR(TextureTarget target) {
            return target == TextureTarget::Texture3D || target == TextureTarget::TextureCubeMap;
        }

        // Components per texel the frontend format's client data carries, for the three-channel
        // formats that can be widened to a four-channel color-renderable target; 0 for everything
        // else. See PrepareChannelWidenedUpload.
        Uint GetWidenableClientComponentCount(TextureInternalFormat format);

        // True when a widenable format's components are integer rather than normalized, which is
        // what decides the synthetic alpha's value: GL_RGB8I and GL_RGB8_SNORM are both uploaded
        // as GL_BYTE, but their 1.0 is 1 and 0x7F respectively.
        Bool IsIntegerWidenableFormat(TextureInternalFormat format);

        // Repacks three-component client data as four components with an alpha of 1.0 in
        // `uploadType`, for a format the backend widened to keep a color attachment renderable.
        // Returns `data` untouched when no widening applies. Pure CPU and context-free so a unit
        // test can exercise the exact packing the driver is handed; `widenedData` is the caller's
        // scratch buffer and has to outlive the returned pointer.
        // `alphaOneCodeOverride`, when non-zero, replaces the value written into the synthetic
        // alpha channel: an image carrier that holds a NORMALIZED format's channel CODES has to
        // pad alpha with that channel's saturated CODE (65535, 32767, 3), which neither of the
        // transfer type's own "ones" is.
        const void* PrepareChannelWidenedUpload(Uint componentCount, const IntVec3& texelSize, const void* data,
                                                SizeT byteSize, GLenum uploadType, Vector<Uint8>& widenedData,
                                                Bool integerData = false, Uint32 alphaOneCodeOverride = 0u);

        // Splits a GL_UNSIGNED_INT_2_10_10_10_REV shadow (rgb10_a2, rgb10_a2ui) into the four
        // GL_UNSIGNED_SHORT channel CODES its GL_RGBA16UI image carrier is uploaded as: red in
        // bits 0-9, green 10-19, blue 20-29, alpha 30-31. Pure CPU and context-free so a unit test
        // can pin the exact fields; `widenedData` is the caller's scratch and has to outlive the
        // returned pointer.
        const void* PreparePackedIntWidenedUpload(const IntVec3& texelSize, const void* data, SizeT byteSize,
                                                  Vector<Uint8>& widenedData);

        struct StateTextureBasicInfo { // Used for tracking texture state changes
            TextureInternalFormat internalFormat = TextureInternalFormat::Unknown;
            SizeT width = 0;
            SizeT height = 0;
            SizeT depth = 0;
            SizeT mipmapLevels = 0;
            Uint bufferExternalIndex = 0;
            Int samples = 0;
            Bool fixedSampleLocations = true;

            bool operator==(const StateTextureBasicInfo& other) const {
                return internalFormat == other.internalFormat && width == other.width && height == other.height &&
                       depth == other.depth && mipmapLevels == other.mipmapLevels &&
                       bufferExternalIndex == other.bufferExternalIndex && samples == other.samples &&
                       fixedSampleLocations == other.fixedSampleLocations;
            }

            bool operator!=(const StateTextureBasicInfo& other) const { return !(*this == other); }
        };

        inline const Uint TempTextureUnit = 0;
        class BackendTextureObject {
        public:
            BackendTextureObject();
            // Deletes the GL texture (frontend glDeleteTextures used to leak every
            // backend id for the context lifetime) and scrubs the binding/scratch-FBO
            // shadows so a recycled name or heap address cannot false-skip a rebind.
            ~BackendTextureObject();
            BackendTextureObject(const BackendTextureObject&) = delete;
            BackendTextureObject& operator=(const BackendTextureObject&) = delete;
            void SyncMipmapsToBackend(MG_State::GLState::ITextureObject& texture);
            void SyncTextureViewToBackend(const MG_State::GLState::ITextureObject& view);
            // The storage half of the sync for a texture created by glTextureView. Instead of
            // allocating storage and replaying uploads, it makes this object's ES name BE a view
            // of the storage texture's ES name (EXT/OES_texture_view), which is what gives the
            // two names one image and independent per-texture parameters at the same time. The
            // parameter and sampler halves are unchanged and run on this name as on any other.
            void SyncBuiltinSamplerToBackend(const MG_State::GLState::ITextureObject& stateTextureObject);
            void SyncTextureParamsToBackend(const MG_State::GLState::ITextureObject& stateTextureObject);
            void RequireImageBindableStorage(MG_State::GLState::ITextureObject& texture);
            // Whether this texture's ES storage was minted in an image carrier rather than in the
            // frontend format's own layout - the readback has to ask, because for a NORMALIZED
            // carrier the storage is an integer texture holding codes and glGetTexImage still owes
            // the application floats.
            Bool RequiresImageBindableStorage() const { return m_imageBindableStorageRequired; }
            // See m_driverMayHoldGpuWrites. Callers holding the STATE texture use
            // NoteDriverSideTextureWrite, which also reaches the storage behind a view.
            void NoteDriverSideWrite() { m_driverMayHoldGpuWrites = true; }
            Bool CpuShadowStale() const { return m_cpuShadowStale; }
            void MarkCpuShadowStale() { m_cpuShadowStale = true; }
            Bool OwnsCurrentNamespace() const;
            Bool HasBackendStorage() const { return m_isInitialized; }
            void Bind(GLenum target, Uint unit = TempTextureUnit);
            Uint GetBackendTextureId() const;
            static void BatchSampledTextureUploads(std::span<const SampledTextureBinding> textures);

            // The id to hand glBindImageTexture for a SPLIT buffer image, or 0 when this texture
            // takes no split. See m_bufferImageSplitViewId.
            Uint GetBufferImageSplitViewId() const { return m_bufferImageSplitViewId; }

            // Aggregate first-level clean gate for the per-draw trio
            // SyncTextureParamsToBackend + SyncBuiltinSamplerToBackend +
            // SyncMipmapsToBackend: EXACTLY the conjunction of their own early-outs
            // (params version == synced params version; builtin-sampler version ==
            // synced sampler version; and SyncMipmapsToBackend's cheap gate - stamped
            // trio + content version + Mipmap storage). True means each of the three
            // would provably return without work, so the caller may skip the calls;
            // false only falls through to the three calls, whose own gates re-decide
            // individually - this gate must never be MORE permissive than they are.
            // `contextId`/`samplingGeneration` are the frontend context's current
            // values, hoisted by the caller so a per-draw list walk reads them once
            // instead of per texture. `t` must be the live frontend texture.
            // True while a driver-side re-mint has left the parameter caches describing a texture
            // that no longer exists; SyncTextureObjectToBackend re-pushes them in the same sync.
            Bool NeedsParameterResync() const { return m_forceTextureParamsResync || m_forceSamplerResync; }

            Bool IsStorageSyncClean(const MG_State::GLState::ITextureObject& texture) const {
                return m_isInitialized && texture.GetStorageType() == TextureStorageType::Mipmap &&
                       m_syncedShapeVersion == texture.GetShapeVersion() &&
                       m_syncedContentVersion == texture.GetContentVersion();
            }

            Bool IsDrawSyncClean(const MG_State::GLState::ITextureObject& texture) const;

        private:
            void RecreateBackendTexture();
            // SyncMipmapsToBackend's packed path for storage that is unchanged and not sampled in
            // the current draw batch. It commits every eligible level or leaves them all pending.
            void TryPackedLevelUploads(MG_State::GLState::TextureObjectMipmap* textureMipmapObject,
                                       TextureTarget target, const Vector<TextureUploadTarget>& uploadTargets,
                                       TextureInternalFormat storageFormat, GLenum glInternalFormat, GLenum glFormat,
                                       GLenum glType);

            TwinKey m_owner{};
            Uint m_backendTextureId = 0;
            // A SECOND buffer-texture name over the SAME buffer object, viewed in the split's
            // single-channel base format, used only as the glBindImageTexture target.
            //
            // The split needs the view to say r32f where the application said rg32f, but a buffer
            // texture that is image-bound may ALSO be read through a samplerBuffer - and the
            // sampler side is not subscript-rewritten, so re-describing the application's own
            // texture broke it: texelFetch(s, i) returned component 2i of the base view instead of
            // texel i's pair. That is exactly and only
            // KHR-GL42/43.shader_image_load_store.advanced-sync-imageAccess, which image-stores
            // into a GL_RG32F buffer texture and then reads the same texture through both an
            // imageBuffer and a samplerBuffer in one shader, comparing the two.
            //
            // Two names over one buffer cost nothing and alias exactly: a buffer texture owns no
            // storage, so both views are the application's bytes, and the split's whole premise is
            // that the two describe the same memory. The application's own name therefore keeps
            // the format it asked for - rg32f IS a legal SAMPLED buffer-texture format in ES 3.2,
            // it is only the IMAGE binding ES cannot spell - and the private name below carries
            // the split the shader was rewritten against. 0 when this texture takes no split.
            Uint m_bufferImageSplitViewId = 0;
            // For a texture created by glTextureView: the ES name of the storage texture this
            // one was last made a view OF. EXT_texture_view may be called only once per name, so
            // a storage texture that got re-minted underneath (RecreateBackendTexture) has to be
            // detected here and answered with a fresh name for the view as well - otherwise the
            // view would keep aliasing storage that no longer exists.
            Uint m_viewSourceBackendTextureId = 0;
            // For a texture created by glTextureView: the ES name of the storage texture this
            // one was last made a view OF. EXT_texture_view may be called only once per name, so
            // a storage texture that got re-minted underneath (RecreateBackendTexture) has to be
            // detected here and answered with a fresh name for the view as well - otherwise the
            // view would keep aliasing storage that no longer exists.
            // ES context generation the id was created under; a dtor running after
            // that context died must not delete a foreign (recycled) name.
            Uint m_contextGeneration = 0;
            Bool m_isInitialized = false;
            Bool m_imageBindableStorageRequired = false;
            Bool m_backendStorageImmutable = false;
            // Once a framebuffer, image binding, copy, or mipmap generation may write this texture,
            // the CPU shadow can be stale. Upload only the texels the client wrote from then on.
            Bool m_driverMayHoldGpuWrites = false;
            Bool m_cpuShadowStale = false;
            // Retry the packed path when the texture's storage changes.
            Bool m_packedUploadRejected = false;
            SharedPtr<const Uint64> m_packedUploadIdentity;

            const SharedPtr<const Uint64>& PackedUploadIdentity();
            void InvalidatePackedUploadIdentity();
            // Latches the "this driver has no buffer textures" report to once per texture. The
            // report is emitted from the respecify path, which bails before recording the state
            // it was asked to apply - so without the latch the texture stays permanently dirty
            // and every draw of every frame logs the same line.
            Bool m_bufferTextureUnsupportedReported = false;
            SizeT m_bufferRangeOffset = 0;
            SizeT m_bufferRangeSize = 0;
            Bool m_wholeBufferRange = false;
            StateTextureBasicInfo m_prevTextureInfo;
            // Frontend content version at the last completed mipmap sync. The per-draw
            // clean probe compares this before rebuilding shape info and scanning
            // per-level dirty flags; 0 never matches a real version (they start at 1).
            Uint64 m_syncedContentVersion = 0;
            // First-level clean gate for SyncMipmapsToBackend, checked before even the
            // IsComplete()/shape-probe walk. Valid only as a trio with the content and
            // texture-params versions: the context's sampling-resolution generation moves on
            // EVERY texture-shape mutation (BumpShapeVersion is the only writer of shape and
            // unconditionally bumps it), the content version on every CPU pixel mutation, and
            // the params version covers SetSamples/SetFixedSampleLocations, which bump neither
            // of the other two but feed the shape probe. The context id pins the generation to
            // the context that produced it - generations restart at 0 with a new context, so the
            // id is part of the key. IT IS NOT AN OWNERSHIP CLAIM: a texture belongs to a SHARE
            // GROUP (P14 S3/S6 - share groups ARE implemented, `ShareGroupState` holds the object
            // tables and the twin tables are keyed by {session, share group}), so two contexts of
            // one group both legitimately mutate this texture. What the id buys is only the
            // cheaper half of the gate: a mutation made under a context sharing this texture
            // stamps a different id and re-derives the shape, which is a spurious re-derivation
            // (safe, and only on a shape mutation) rather than a missed one - the per-mutation
            // versions below are what actually catch a change, and they are group-independent.
            // 0 = never stamped (real context ids start at 1). Backend-side invalidation rides on
            // m_isInitialized: RequireImageBindableStorage and RecreateBackendTexture clear it.
            Uint64 m_syncedShapeVersion = 0;
            SamplerParameters m_cacheSamplerParameters;
            UintVec2 m_cacheLodRange = {0, 1000};
            // All three representations plus the form, because none of them alone identifies the
            // border color the driver texture is holding: two integer borders can share one float
            // (anything differing above 2^24), and a Float -> Int transition can leave every number
            // unchanged while still needing a different driver entry point.
            FloatVec4 m_cacheBorderColor = {0.0f, 0.0f, 0.0f, 0.0f};
            IntVec4 m_cacheBorderColorI = {0, 0, 0, 0};
            UintVec4 m_cacheBorderColorUI = {0, 0, 0, 0};
            BorderColorForm m_cacheBorderColorForm = BorderColorForm::Float;
            Vec4<TextureSwizzleParam> m_cacheSwizzleParams = {TextureSwizzleParam::Red, TextureSwizzleParam::Green,
                                                              TextureSwizzleParam::Blue, TextureSwizzleParam::Alpha};
            // GL_DEPTH_STENCIL_TEXTURE_MODE. GL_DEPTH_COMPONENT is the GL and ES default, so a
            // texture that never asks for the stencil aspect never emits the call. The
            // depth/stencil readback and replicate-blit emulations also write this parameter
            // raw, but only ever on their own scratch textures (never on an application
            // texture), so they cannot desynchronize this cache.
            GLenum m_cacheDepthStencilTextureMode = GL_DEPTH_COMPONENT;
            Uint64 m_syncedSamplerVersion = 0;
            Bool m_paramsSynced = false;
            Bool m_samplerSynced = false;
            Uint16 m_syncedTextureParamsVersion = 0;
            // Set when the driver texture underneath was regenerated and has therefore lost every
            // parameter already pushed onto it: the params-version early-out has to be overridden
            // once, or an unchanged version would skip the re-push forever.
            Bool m_forceTextureParamsResync = false;
            // The same problem for the FILTER state, which lives in m_cacheSamplerParameters and
            // is gated on the frontend sampler's version rather than on the params version. A
            // re-mint leaves that cache describing values the new driver texture never received,
            // and an unchanged sampler version would then skip re-pushing them forever. This
            // matters more than mis-filtering: ES makes a texture INCOMPLETE when its filters do
            // not suit its level set (any integer texture with a non-NEAREST filter, or a
            // single-level texture with a mipmapping filter), and an incomplete texture samples
            // (0, 0, 0, 1) rather than its contents.
            Bool m_forceSamplerResync = false;
            // ---- P4a's handle arm: the two prologues that decide WHETHER there is work and
            // WHERE the values come from. Both answer null for "nothing to do", which covers
            // three cases the caller treats identically and the callee names individually in
            // the log: the record's serial has not moved, this texture has no record at all,
            // or its params name a sampler CSO the applier does not hold.
            //
            // NEITHER FALLS BACK TO THE FRONTEND. On this arm the texture family is switched
            // over, and quietly re-reading the object would hide a missing record behind a
            // picture that still looks right - which is precisely what the subsystem A/B exists
            // to expose (MarkBufferGpuWritten's note, P3a).
            //
            // P5e (tx2): the HANDLE comes from m_pushedSyncHandle when the caller adopted this
            // twin by handle, and only then from the client allocator - which is what retires
            // the two `HandleOf` probes this pair used to make on every feature path. The record
            // is resolved once by ResolveOwnRecord below and passed to the sampler half rather
            // than looked up twice.
            // Hands back the whole RECORD rather than its Params, because the parameter push
            // reads two things from beside them: Desc.InternalFormat, which decides the two
            // channel-widening swizzle compositions, and Params.BuiltinSampler, which is where
            // the border color lives (it is sampler state, GL 4.6 table 23.18, and P4a does
            // not duplicate it onto MGPTextureParams).


            // The resource record's Serial at the last completed mipmap sync. It replaces the
            // whole cheap-gate trio (m_syncedShapeContextId / m_syncedShapeGeneration /
            // m_syncedShapeParamsVersion) AND m_syncedContentVersion: the applier bumps it on
            // every respecify and every sub-data it applies to this resource, which is exactly
            // the union those four covered, without the coarse "any texture's churn re-opens
            // every gate" behavior the sampling-resolution generation had.
            // The record's ParamsSerial at the last SyncTextureParamsToBackend. Replaces
            // m_syncedTextureParamsVersion; MGPTextureParams::ForceResync replaces
            // m_forceTextureParamsResync and is consumed the same way - read, acted on, and
            // NOT written back, because the client never clears a server flag and the server
            // never clears the client's (D-E2, the D-D5 inversion applied to two bits).
            // The BuiltinSampler CSO record's Serial at the last SyncBuiltinSamplerToBackend,
            // plus the handle it was read through - a texture whose params name a DIFFERENT
            // CSO than last time has had its sampling state replaced wholesale even if the new
            // CSO's serial happens to match, which is a real sequence under content addressing
            // (two textures sharing one CSO, then one of them diverging).

        };

        void ActivateTextureUnit(Uint unit);
        void UnbindTexture(Uint unit, GLenum target);

        // P5e (id), CONTRACT-P5E §4.1 / §4.2: THE TEXTURE TWIN BY HANDLE - the handle a record
        // carried (`BoundSamplerViews[u].Texture`, `BoundShaderImages[u].Res`, a framebuffer
        // record's `MGPSurface::Res`, `VerbMipRes`, `VerbCopyTexDst`, `MGPCopyImage`'s two
        // endpoints), never `Find(textureObject.get())`. Same shape and the same three
        // absences as VertexArrayImpl::ResolveVaoTwin: record first, no frontend touch, no
        // allocator probe, and NO SYNC - the three texture syncs and the clean condition that
        // gates them are the tx2 package's.
        //
        // The by-value twin copy plus second Find that SyncTextureObjectToBackend pays today
        // (the registry's Find could relocate its own return) is not reproduced here: the slot
        // table's answer is an array element and only a GetOrCreate that GROWS the table moves
        // it, which this function has already done by the time it returns.
        const SharedPtr<BackendTextureObject>& SyncTexture(MG_State::GLState::ITextureObject& texture,
                                                           Bool imageBindable = false);
        void NoteDriverSideTextureWrite(MG_State::GLState::ITextureObject& texture, Bool followsInShadow = false);
        BackendTextureObject* FindTextureTwin(const MG_State::GLState::ITextureObject* texture);
        const SharedPtr<BackendTextureObject>& EnsureTextureTwin(MG_State::GLState::ITextureObject& texture);
        void OnShareGroupDestroyed(TwinKey owner);

        // ---- P5e SEAM (the contract §4.2, §5.2; declared by c0e, bodied by
        // id/tx2) --------------------------------------------------------------------------
        //
        // EVERY DRAW-PATH TEXTURE ENTRY, BY HANDLE. The caller holds a Texture handle - a
        // sampler view's Texture, an image unit's Res, a framebuffer surface's Res, VerbMipRes,
        // VerbCopyTexDst, a copy-image endpoint - and the sync resolves the RECORD first and the
        // twin by GetOrCreateByHandle, so nothing on the apply thread dereferences a frontend
        // ITextureObject. The frontend overload above stays as the monolith-glue half.
        //
        // ResolveTextureTwin is the lookup without the sync, for the callers that need the twin
        // to answer a shape question (an image bind's target and storage format come off the
        // twin, not off a new wire field) after tx2's sync has already run this frame.
        // NoteDriverSideTextureWrite's HANDLE ARM, for the same paths when the caller holds a
        // Texture handle (a framebuffer surface's Res, an image unit's Res, VerbMipRes,
        // VerbCopyTexDst, a copy-image endpoint): the twin the handle's record names is marked, or
        // its storage owner's (Desc.ViewOf) for a view. Nothing on the apply thread reads a
        // frontend object for it.
        //
        // P8-E: under a transport the same storage owner's staged store is marked driver-written

        // bytes the driver has since overwritten - unless `storeFollowsTheWrite`, which only
        // glCopyImageSubData passes: it tries FollowCopyImageInTextureShadow first and marks the store
        // itself when that fails.
        // P8-E: make glCopyImageSubData's texel-block move in the server's staged

        // content. Box in each image's own texel grid. False when the store cannot follow: a cube
        // map or 1D array endpoint (copy-image puts faces / layers on z, the store does not), a view,
        // two different internal formats, a level whose bytes did not all cross, a source the
        // driver has written, or a monolith arm.
        Bool FollowCopyImageInTextureShadow(MG_State::GLState::ITextureObject& source, Uint32 sourceLevel,
                                            const IntVec3& sourceOrigin, MG_State::GLState::ITextureObject& destination,
                                            Uint32 destinationLevel, const IntVec3& destinationOrigin,
                                            const IntVec3& size);
        // A re-upload into storage the driver already holds is a copy the driver may run on a path
        // of its own that the next shader's image loads and stores do not wait for. On Adreno, a
        // compute dispatch that imageStore()s over a texture whose re-upload the same Prepare had
        // just issued read back with up to 2.4k of 4096 texels wrong, while the same dispatch over
        // freshly created textures was exact (KHR-GL43.compute_shader.resource-image). The two
        // differ in exactly two ways: the fresh ones are allocated and filled from client memory,
        // the re-uploads go through the unpack ring as a buffer-to-texture copy; and the fresh
        // ones were never used by the GPU. Both are covered - every in-place level upload is
        // noted, ring-sourced or not.
        //
        // GL orders a texture update ahead of every later shader access without a barrier, so
        // the application has nothing to fix this with - and its own barriers could not reach it
        // anyway: the upload is applied lazily, at the dispatch that consumes it, after any
        // barrier the application issued. So the shader-access sites that can see such a texture
        // through an image unit - every dispatch, and a draw whose image units were just
        // re-synced - issue ONE barrier ahead of the shader, and only when an in-place upload was
        // issued since the last one. Sampled access from a draw does not take it: that is the
        // order every driver keeps on its own, and it is the per-draw hot path.
        void NoteInPlaceTextureUpload();
        void NoteDrawTextureFramebuffer(Uint framebuffer);
        void DeleteDrawTextureFramebuffer(Uint framebuffer);
        void EndDrawTextureBatch();
        void ReclaimPackedDrawFramebuffers();
        void PackedUploadFramePresented();
        Bool WasTextureReadInDrawBatch(Uint64 storageLifetime);
        // The barrier bits owed for the uploads noted since the last call (0 when none), and
        // the note cleared: the caller issues them, folded into any barrier of its own.
        GLbitfield TakeInPlaceTextureUploadBarrierBits();
        // Brings every texture the next draw reads - the touched units' bindings and the draw
        // FBO's texture attachments - onto the backend, through the two borrowed-pair memos
        // documented at their definitions. Declared here so tests can drive those memos directly.
        void SyncNeccessaryTextures();
        extern Array<Array<BackendTextureObject*, (SizeT)TextureTarget::TextureTargetCount>,
                     MG_State::GLState::TextureState::MAX_TEXTURE_IMAGE_UNITS>
            g_boundTexturesCache;
        extern Array<Uint16, MG_State::GLState::TextureState::MAX_TEXTURE_IMAGE_UNITS> g_boundTextureTargetsMask;
        extern Array<Uint64, MG_State::GLState::TextureState::UNIT_BITMASK_WORDS> g_nonEmptyTextureUnitsMask;
        extern Uint64 g_boundTexturesCacheVersion;
        extern Uint g_activeTextureUnit;

        void ClearBoundTextureCacheSlot(Uint unit, TextureTarget target);
        void ResetBoundTexturesCache();
        void RebuildBoundTexturesCacheTracking();
    } // namespace TextureImpl

    namespace FramebufferImpl {
        using MG_State::GLState::FramebufferAttachmentObject;
        using MG_State::GLState::FramebufferObject;

        class BackendFramebufferObject {
        public:
            explicit BackendFramebufferObject(const FramebufferObject& framebuffer);
            ~BackendFramebufferObject();
            BackendFramebufferObject(const BackendFramebufferObject&) = delete;
            BackendFramebufferObject& operator=(const BackendFramebufferObject&) = delete;
            Bool OwnsCurrentContext() const;
            void SyncToBackend(FramebufferTarget target);
            Bool AttachmentsCurrent() const;
            static Bool ReuseBoundDepthForClear();
            void ApplyDrawFormatMasks() const;
            Bool ReadyForIndexedDraw() const;
            Bool DetachTexture(GLuint name);
            Uint GetBackendFramebufferId() const { return m_backendFBOId; }
            void Bind(FramebufferTarget target) const;
            GLenum GetBackendAttachmentType(FramebufferAttachmentType frontendAtt) const;

        private:
            struct NativeAttachment {
                Uint64 Lifetime = 0;
                GLuint Name = 0;
                Int Level = 0;
                Int Layer = 0;
                Int Views = 0;
                TextureUploadTarget UploadTarget = TextureUploadTarget::Unknown;
                Bool Layered = false;
                Bool Texture = false;
                bool operator==(const NativeAttachment&) const = default;
            };

            static constexpr Uint ColorSlots = static_cast<Uint>(FramebufferAttachmentType::Color31) -
                                               static_cast<Uint>(FramebufferAttachmentType::Color0) + 1;

            Bool RecomputeBackendColorSlots(const FramebufferObject::FramebufferAttachmentArray& drawBuffers);
            void SyncReadBuffer();
            void SyncAttachments(FramebufferTarget target, Uint64 version, Uint64 sharedVersion);
            void UpdateDrawFormatMasks();

            const FramebufferObject& m_framebuffer;
            Uint m_backendFBOId = 0;
            Uint64 m_nativeContextSerial = 0;
            Uint m_contextGeneration = 0;
            FramebufferObject::FramebufferAttachmentArray m_frontendDrawBuffers{};
            Array<GLenum, FramebufferObject::MAX_DRAW_BUFFERS> m_backendDrawBuffers{GL_COLOR_ATTACHMENT0};
            GLenum m_backendColorSlots[ColorSlots]{};
            GLenum m_backendReadBuffer = GL_COLOR_ATTACHMENT0;
            Array<std::optional<NativeAttachment>, ColorSlots + 2> m_physicalAttachments{};
            Array<Int, 5> m_syncedDefaults{};
            Uint64 m_syncedReadVersion = ~Uint64{0};
            Uint64 m_drawVersion = ~Uint64{0};
            Uint64 m_attachmentVersion = ~Uint64{0};
            Uint64 m_sharedAttachmentVersion = ~Uint64{0};
            Uint64 m_syncedBackendIdGeneration = ~Uint64{0};
            Uint32 m_snormMask = 0;
            Uint32 m_unormMask = 0;
            Uint32 m_widenedAlphaMask = 0;
            Uint32 m_integerMask = 0;
        };

        BackendFramebufferObject* FindFramebufferTwin(const FramebufferObject* framebuffer);
        BackendFramebufferObject& EnsureFramebufferTwin(const FramebufferObject& framebuffer);
        const FramebufferObject* BoundFramebuffer(FramebufferTarget target);
        void SyncAndBindFramebuffer(const FramebufferObject* framebuffer, FramebufferTarget target);
        void ForEachFramebufferTwin(const std::function<void(BackendFramebufferObject&)>& callback);
        void OnNativeContextDestroyed(Uint64 serial);
        void DrainRetiredFramebuffers();
        Bool AttachTextureSurface(GLenum target, GLenum attachment, const FramebufferAttachmentObject& surface,
                                  TextureImpl::BackendTextureObject& texture);
        SizeT ColorAttachmentCount();

        // True when the read buffer names a fixed-point (norm/snorm) attachment that the
        // backend actually stores in a floating-point format. GL clamps a read from a
        // fixed-point color buffer to [0,1] (GL_CLAMP_READ_COLOR defaults to
        // GL_FIXED_ONLY); the substituted float storage would not, so the readback path
        // has to apply the clamp itself.
        Bool IsFixedPointFallbackReadAttachment();

        // True when the read buffer names a three-channel attachment the backend actually stores
        // in a four-channel format (the color-renderable widening). A format without alpha reads
        // back as 1.0, so the readback path has to overwrite the alpha the draw left behind -
        // unconditionally, since this is the format's own semantics rather than the
        // GL_CLAMP_READ_COLOR rule the clamp above implements.
        Bool IsAlphaWidenedFallbackReadAttachment();

        // The same mask for whatever is currently bound to GL_DRAW_FRAMEBUFFER, recomputed by
        // SyncCurrentFBO (BackendFramebufferObject::SyncToBackend for the DRAW target, and reset
        // to 0 on the default framebuffer). Read by the draw/clear state sync, so it is only
        // trustworthy after SyncCurrentFBO has run in the same entry point.
        //
        // WHY IT EXISTS (the dst-alpha discipline). A widened attachment has a real alpha channel
        // the application's format does not, and GL says a missing channel reads as 1.0. Readback
        // can paper over that (ForceWideReadAlphaToOne), but GL_DST_ALPHA /
        // GL_ONE_MINUS_DST_ALPHA blending and glBlitFramebuffer read the STORED alpha inside the
        // driver where no interception is possible. So the stored alpha is kept at 1.0 instead:
        // a clear touching a widened buffer writes alpha 1.0, and every draw into it has its
        // alpha write mask forced off, so nothing can ever move it again. The application's own
        // color mask is untouched - glGet(GL_COLOR_WRITEMASK) still reports what it set.
        extern Uint32 g_alphaWidenedDrawBufferMask;

        // Bit i set = DRAW BUFFER i of the framebuffer bound as DRAW resolves to a color
        // attachment with an INTEGER format. Recomputed beside the mask above and for its sake:
        // glClearBufferfv on an integer color buffer is GL_INVALID_OPERATION, so the
        // per-draw-buffer clear route the widening needs has to stand down when one is present.
        // (glClear on an integer color buffer is left undefined by ES in the first place, and
        // an application that wants a defined answer has to call glClearBufferuiv/iv - which does
        // carry the widened alpha substitution.)
        extern Uint32 g_integerColorDrawBufferMask;

        // The color a clear has to hand the driver for one draw buffer: the application's value,
        // except that a widened attachment's alpha is replaced by the 1.0 its three-channel
        // format implies. `one` is 1.0 encoded in the clear call's own component type - the
        // integer clears carry the integer 1, the float clear carries 1.0f.
        //
        // Returns `value` itself when nothing is substituted, so the ordinary path allocates and
        // copies nothing; `scratch` is the caller's buffer and has to outlive the returned
        // pointer. Free of GL state on purpose, so the substitution can be unit-tested exactly as
        // the driver sees it.
        template <typename T>
        const T* SubstituteWidenedClearAlpha(const T* value, Bool widened, T one, T (&scratch)[4]) {
            if (!widened || value == nullptr) {
                return value;
            }
            scratch[0] = value[0];
            scratch[1] = value[1];
            scratch[2] = value[2];
            scratch[3] = one;
            return scratch;
        }

        // A native texture can be recreated without changing which frontend object is attached.
        extern Uint64 g_attachmentBackendIdGeneration;

        // Driver-level READ/DRAW framebuffer-binding shadow. Every backend
        // glBindFramebuffer routes through BindFramebufferId so scoped helpers can
        // save/restore the current binding without a glGetIntegerv round-trip (that
        // query forces a driver pipeline sync) and so redundant rebinds no-op.
        // Starts unknown; the first CurrentFramebufferBinding() query pins it from
        // the driver once. Invalidated on MakeCurrent (context may reset).
        // GL_FRAMEBUFFER binds both targets.
        void BindFramebufferId(GLenum fbTarget, Uint id);
        Uint CurrentFramebufferBinding(FramebufferTarget target);
        void InvalidateFramebufferBindingCache();
        // A driver framebuffer id is about to be deleted: ES reverts every target that
        // currently binds it to 0, so the binding shadow has to follow or the next
        // BindFramebufferId(0) would be deduped away and leave the deleted name bound.
        void NoteFramebufferIdDeleted(Uint id);
    } // namespace FramebufferImpl

    // Shared scratch framebuffers for the readback/copy/blit emulation paths, with a
    // driver-side attachment shadow: repeated uses skip redundant detach/attach GL
    // calls, and an attachment left by one use (e.g. a depth copy's DEPTH_STENCIL
    // texture) is detached exactly when a later use of another aspect would
    // otherwise inherit it (stale cross-aspect attachments made the shared temp FBO
    // incomplete and silently degraded later readbacks).
    namespace ScratchFBOImpl {
        struct ScratchFramebuffer {
            Uint id = 0;
            // false => attachment state unknown; scrub every point on next use.
            // A fresh FBO starts with nothing attached, so creation sets it true.
            Bool attachmentsKnown = false;
            Uint colorTex = 0;
            GLenum colorTarget = 0;
            GLint colorLevel = 0;
            GLint colorLayer = -1; // >= 0 => attached via glFramebufferTextureLayer
            Uint depthTex = 0;
            GLenum depthTarget = 0;
            GLint depthLevel = 0;
            // >= 0 => attached via glFramebufferTextureLayer.
            GLint depthLayer = -1;
            Bool depthHasStencil = false;
            // The point holds a STENCIL_INDEX texture, so it was made at
            // GL_STENCIL_ATTACHMENT - a third attach point that neither depth form
            // may be deduped against.
            Bool depthIsStencilOnly = false;
            // Per-FBO read/draw buffer state (0 = unknown, set on first use).
            GLenum readBuffer = 0;
            GLenum drawBuffer = 0;
        };
        ScratchFramebuffer& TempFramebuffer();     // GetTexImage READ / CopyTex*Image2D depth DRAW
        ScratchFramebuffer& BlitReadFramebuffer(); // texture-to-texture blit source
        ScratchFramebuffer& BlitDrawFramebuffer(); // texture-to-texture blit destination
        // Returns the GL id, generating it if needed (requires a current ES context).
        Uint EnsureId(ScratchFramebuffer& fb);
        // The fb must currently be bound at fbTarget (glReadBuffer/glDrawBuffers
        // target the READ/DRAW binding respectively). Each Ensure* performs the
        // minimal detach/attach set and keeps the shadow in sync; a failed attach
        // records the point as detached so the completeness check fails instead of
        // silently reading a stale attachment.
        void EnsureColorAttachment2D(ScratchFramebuffer& fb, GLenum fbTarget, Uint tex, GLenum texTarget, GLint level);
        void EnsureColorAttachmentLayer(ScratchFramebuffer& fb, GLenum fbTarget, Uint tex, GLint level, GLint layer);
        void EnsureDepthAttachment2D(ScratchFramebuffer& fb, GLenum fbTarget, Uint tex, GLenum texTarget, GLint level,
                                     Bool withStencil, Bool stencilOnly = false);
        void EnsureDepthAttachmentLayer(ScratchFramebuffer& fb, GLenum fbTarget, Uint tex, GLint level, GLint layer);
        void EnsureReadBuffer(ScratchFramebuffer& fb, GLenum readBuffer);
        void EnsureDrawBuffer(ScratchFramebuffer& fb, GLenum drawBuffer);
        // A 1x1 RGBA8-renderbuffer-complete FBO (GenerateMipmap needs a complete
        // binding while respecifying texture storage). Attachment is set once at
        // creation and never changes.
        Uint EnsureCompleteTinyFramebufferId();
        // A backend texture id is being deleted or respecified: a scratch FBO still
        // referencing it would hold a dangling attachment (ES only auto-detaches
        // from the *bound* framebuffer), and a recycled name could false-skip a
        // re-attach; force a full scrub on next use.
        void NoteTextureIdDeleted(Uint textureId);
        // The ES context (and the scratch FBO ids with it) is going away.
        void OnBackendContextDestroyed();
    } // namespace ScratchFBOImpl

    // Driver-level GL_PACK_* pixel-store shadow, the readback-side sibling of the
    // upload path's ScopedDefaultUnpackState (Managers.cpp): the backend PACK state
    // is written ONLY through ApplyPackState, so scoped helpers can save/restore it
    // from the shadow instead of glGetIntegerv (which forces a driver pipeline
    // sync), and redundant glPixelStorei calls no-op. The first Apply/Current call
    // pins the driver to the shadow by writing all fields once. Invalidated on
    // MakeCurrent (context may reset). PACK_IMAGE_HEIGHT/SKIP_IMAGES/SWAP_BYTES/
    // LSB_FIRST have no ES equivalents; readbacks honor them on the CPU from the
    // frontend context state instead.
    namespace PixelStoreImpl {
        struct PackState {
            GLint Alignment = 4;
            GLint RowLength = 0;
            GLint SkipRows = 0;
            GLint SkipPixels = 0;
            Bool operator==(const PackState& o) const {
                return Alignment == o.Alignment && RowLength == o.RowLength && SkipRows == o.SkipRows &&
                       SkipPixels == o.SkipPixels;
            }
        };
        void ApplyPackState(const PackState& desired);
        PackState CurrentPackState();
        void InvalidatePackStateCache();
    } // namespace PixelStoreImpl

    namespace SamplerImpl {
        class BackendSamplerObject; // for PrgramImpl's sampler-pass memo rows below
    } // namespace SamplerImpl

    // Image uniforms take their unit from the layout(binding=N) qualifier baked into
    // the transpiled ESSL; unlike samplers they must not (and in ES cannot) be
    // assigned through glUniform1i.
    //
    // ALL THIRTY-THREE of them, in the one contiguous block ARB_shader_image_load_store allocated
    // (GL_IMAGE_1D 0x904C through GL_UNSIGNED_INT_IMAGE_2D_MULTISAMPLE_ARRAY 0x906C). The list
    // used to hold only the fifteen whose TARGET exists in ES, which read as a reasonable
    // shortcut and was two bugs: an image uniform this says "no" to is one
    // CollectImageFormatBakeInputs never walks, so its non-core format is neither baked nor
    // widened and SPIRV-Cross throws for the whole stage ("Attempting to use image format not
    // supported in ES profile"), and it is also one SyncToBackend then treats as a SAMPLER and
    // assigns with glUniform1i, which ES makes an INVALID_OPERATION. A GL_TEXTURE_CUBE_MAP_ARRAY
    // image - which ES 3.2 has in core, so it is not even an emulated target - hit both.
    inline Bool IsImageUniformType(GLenum type) {
        switch (type) {
        case 0x904C: /*GL_IMAGE_1D*/
        case 0x904D: /*GL_IMAGE_2D*/
        case 0x904E: /*GL_IMAGE_3D*/
        case 0x904F: /*GL_IMAGE_2D_RECT*/
        case 0x9050: /*GL_IMAGE_CUBE*/
        case 0x9051: /*GL_IMAGE_BUFFER*/
        case 0x9052: /*GL_IMAGE_1D_ARRAY*/
        case 0x9053: /*GL_IMAGE_2D_ARRAY*/
        case 0x9054: /*GL_IMAGE_CUBE_MAP_ARRAY*/
        case 0x9055: /*GL_IMAGE_2D_MULTISAMPLE*/
        case 0x9056: /*GL_IMAGE_2D_MULTISAMPLE_ARRAY*/
        case 0x9057: /*GL_INT_IMAGE_1D*/
        case 0x9058: /*GL_INT_IMAGE_2D*/
        case 0x9059: /*GL_INT_IMAGE_3D*/
        case 0x905A: /*GL_INT_IMAGE_2D_RECT*/
        case 0x905B: /*GL_INT_IMAGE_CUBE*/
        case 0x905C: /*GL_INT_IMAGE_BUFFER*/
        case 0x905D: /*GL_INT_IMAGE_1D_ARRAY*/
        case 0x905E: /*GL_INT_IMAGE_2D_ARRAY*/
        case 0x905F: /*GL_INT_IMAGE_CUBE_MAP_ARRAY*/
        case 0x9060: /*GL_INT_IMAGE_2D_MULTISAMPLE*/
        case 0x9061: /*GL_INT_IMAGE_2D_MULTISAMPLE_ARRAY*/
        case 0x9062: /*GL_UNSIGNED_INT_IMAGE_1D*/
        case 0x9063: /*GL_UNSIGNED_INT_IMAGE_2D*/
        case 0x9064: /*GL_UNSIGNED_INT_IMAGE_3D*/
        case 0x9065: /*GL_UNSIGNED_INT_IMAGE_2D_RECT*/
        case 0x9066: /*GL_UNSIGNED_INT_IMAGE_CUBE*/
        case 0x9067: /*GL_UNSIGNED_INT_IMAGE_BUFFER*/
        case 0x9068: /*GL_UNSIGNED_INT_IMAGE_1D_ARRAY*/
        case 0x9069: /*GL_UNSIGNED_INT_IMAGE_2D_ARRAY*/
        case 0x906A: /*GL_UNSIGNED_INT_IMAGE_CUBE_MAP_ARRAY*/
        case 0x906B: /*GL_UNSIGNED_INT_IMAGE_2D_MULTISAMPLE*/
        case 0x906C: /*GL_UNSIGNED_INT_IMAGE_2D_MULTISAMPLE_ARRAY*/
            return true;
        default:
            return false;
        }
    }

    namespace PrgramImpl {
        // Defined further down, next to CollectImageFormatBakeInputs; only referenced here.
        struct ImageFormatBakeInputs;

        using MG_State::GLState::ProgramObject;

        class BackendProgramObjectImpl;
        BackendProgramObjectImpl* FindProgramTwin(const ProgramObject* program);
        BackendProgramObjectImpl* EnsureProgramTwin(const ProgramObject& program);
        void OnShareGroupDestroyed(TwinKey key);

        class BackendProgramObjectImpl {
        public:
            // Per-link cache of a sampler-style uniform's backend location: built once in
            // SyncToBackend so draws stop issuing glGetUniformLocation string queries.
            // lastAssignedUnit mirrors the program-state value set through glUniform1i
            // (program state persists across binds, so caching per program is exact).
            struct SamplerUniformBinding {
                Uint frontendLocation = 0;
                Int backendLocation = -1;
                GLenum uniformType = 0;
                Int lastAssignedUnit = -1;
                // Location of this sampler's emulated GL_TEXTURE_LOD_BIAS uniform
                // (PrgramImpl::EmulateTextureLodBias), -1 when the shader has none.
                // lastAssignedLodBias mirrors the value the program currently holds,
                // so an unbiased shader issues no per-draw glUniform1f at all.
                Int lodBiasLocation = -1;
                Float lastAssignedLodBias = 0.0f;
                // Location of this sampler's runtime sample-index bound
                // (PrgramImpl::ClampUnsignedMultisampleFetches), -1 when the shader has none;
                // lastAssignedMsSampleMax mirrors the value the program holds (0 after link).
                Int msSampleMaxLocation = -1;
                Int lastAssignedMsSampleMax = 0;
            };

            // Memo of the whole per-draw sampler-uniform pass (glUniform1i unit
            // assignments, lod-bias uniform, raw-depth-fetch substitution and the
            // per-unit sampler-object binds) in BindCurrentProgramWithResources.
            // The pass is a pure function of the keys below, and its only driver-side
            // effect is the sampler binding of each sampled unit, so replaying it as
            // "do nothing" additionally requires those bindings to still be on the
            // driver - the per-entry row compare against g_boundSamplersCache (the
            // shadow every sampler bind in this backend already routes through).
            //
            // Invalidation enumeration:
            //  * sampler-uniform unit assignment (glUniform1i) and uniform-block
            //    binding edits -> frontend backendStateVersion;
            //  * any texture/sampler bind moving on any unit (incl. the high-water
            //    mark moving) -> unitBindingsEpoch;
            //  * any sampler parameter (incl. lod bias, compare mode) or texture
            //    shape/format change -> samplingGeneration;
            //  * another frontend context -> contextId (never-reused id);
            //  * ES context recreation -> textureContextGeneration;
            //  * relink / backend program rebuild -> SyncToBackend resets `valid`
            //    (it rebuilds m_samplerUniformBindings, whose lastAssignedUnit /
            //    lastAssignedLodBias dedup state this memo leans on);
            //  * any other writer moving a sampled unit's sampler binding
            //    (BindCurrentUnitSamplers on a unit-sampler change, scratch binds)
            //    -> the row snapshot compare.
            struct SamplerPassMemo {
                static constexpr SizeT kMaxEntries = 16;
                Bool valid = false;
                Uint8 count = 0;
                Uint64 contextId = 0;
                Uint64 unitBindingsEpoch = 0;
                Uint64 samplingGeneration = 0;
                Uint32 backendStateVersion = 0;
                Uint textureContextGeneration = 0;
                Array<Uint8, kMaxEntries> units{};
                Array<SamplerImpl::BackendSamplerObject*, kMaxEntries> rows{};
            };

            BackendProgramObjectImpl();
            ~BackendProgramObjectImpl();
            void Sync(const ProgramObject& program);
            Bool OwnsCurrentNamespace() const;
            const TwinKey& Owner() const { return m_owner; }
            void AbandonDriverObjects();
            Uint32 GetSyncedStorageBindingVersion() const { return m_syncedStorageBindingVersion; }
            void Use();
            void SetBaseInstance(Uint32 baseInstance) const;
            void SetBaseInstanceWordIndex(Int32 wordIndex) const;
            void SetDrawID(Uint32 drawId) const;
            void SetBaseVertex(Int32 baseVertex) const;
            // True when the transpiled program kept a gl_DrawID uniform, i.e. SetDrawID
            // actually reaches a shader read rather than being discarded.
            Bool ReadsDrawID() const { return m_drawIdUniformLocation >= 0; }
            // Same for gl_BaseVertex: only a program that reads it pays for the per-draw
            // uniform write, and only such a program needs the reset after one.
            Bool ReadsBaseVertex() const { return m_baseVertexUniformLocation >= 0; }
            // P8-C: same for the gl_BaseInstance uniform - which an indirect draw feeds from the
            // command on the CPU only when the mg_IndirectParams view is absent.
            Bool ReadsBaseInstance() const { return m_baseInstanceUniformLocation >= 0; }
            // Which viewport indices the next draw's fragments may keep, one bit each. Written
            // once per replay pass; see ForEachViewportRoutingPass.
            void SetViewportPassMask(Uint32 indexMask) const;
            // True when this build injected the fragment-stage viewport gate, i.e. when a
            // pre-rasterization stage routes by gl_ViewportIndex AND the fragment stage can act
            // on it. The uniform is the honest test for both halves: it exists only where the
            // gate was injected, and the gate is injected only where a stage routes.
            Bool RoutesViewportIndex() const { return m_viewportPassMaskUniformLocation >= 0; }
            Int GetIndirectParamsBinding() const { return m_indirectParamsBinding; }
            Uint GetBackendProgramId() const { return m_backendProgramId; }
            // False when the last SyncToBackend could not produce a usable program (a
            // shader failed to transpile or compile, or the link itself failed). Use()
            // must not leave the previously bound program current in that case.
            Bool IsBackendProgramUsable() const { return m_backendProgramUsable; }
            const NarrowIntegerSeedState& NarrowIntegerSeeds() const { return m_narrowIntegerSeeds; }
            NarrowIntegerSeedState& NarrowIntegerSeeds() { return m_narrowIntegerSeeds; }
            Uint GetBackendGlobalUBOId() const { return m_backendGlobalUBOId; }
            Uint32 GetSnormFallbackClampOutputMask() const { return m_snormFallbackClampOutputMask; }
            Uint32 GetUnormFallbackClampOutputMask() const { return m_unormFallbackClampOutputMask; }
            Uint GetFragColorBroadcastCount() const { return m_fragColorBroadcastCount; }
            // Signature of the glShaderStorageBlockBinding override set the generated ESSL was
            // transpiled against (ES can only express a storage-block binding as the declared
            // qualifier, so the overrides are baked into the source). A mismatch means the
            // program is stale exactly like the clamp masks above.
            // GL atomic-counter binding points the transpiled stages declare (sorted, unique),
            // and the top of the reserved shader-storage range their counter blocks were
            // transpiled against - the slot for GL binding N is `top - N`. Empty for every
            // program that uses no atomic counter, which is what keeps the per-draw cost of the
            // counter sync at one empty-vector test.
            const Vector<Int>& GetAtomicCounterBindings() const { return m_atomicCounterGlBindings; }
            Int GetAtomicCounterEsslBindingTop() const { return m_atomicCounterEsslBindingTop; }
            // GL_PATCH_VERTICES the synthesized pass-through tessellation control stage was built
            // for, or -1 when this program needed no such stage. Another of the same shape as the
            // signatures above: the value is compiled INTO the synthesized stage as
            // `layout(vertices = N) out`, so a program built for one patch size is stale for
            // another and the draw path has to say so. -1 compares equal to itself for every
            // program that has a control stage of its own, i.e. for all but a handful.
            Int GetPassthroughTessControlPatchVertices() const { return m_passthroughTessControlPatchVertices; }
            // GL_PATCH_DEFAULT_{OUTER,INNER}_LEVEL the same synthesized stage was built with, for
            // the same reason: ES has neither the state nor an entry point to forward it to, so
            // glPatchParameterfv's values are compiled in as literals and a program built with one
            // set is stale for another. Meaningless (and never read) when the patch-vertices field
            // above is -1, which is the gate the draw path tests first.
            const FloatVec4& GetPassthroughTessControlOuterLevel() const { return m_passthroughTessControlOuterLevel; }
            const FloatVec2& GetPassthroughTessControlInnerLevel() const { return m_passthroughTessControlInnerLevel; }

            Bool HasGlobalUboBlock() const { return m_globalUboBackendBlockIndex >= 0; }
            const Vector<Int>& GetUniformBlockBackendIndices() const { return m_uniformBlockBackendIndices; }
            Vector<SamplerUniformBinding>& GetSamplerUniformBindings() { return m_samplerUniformBindings; }
            Uint32 GetLastUploadedGlobalUboVersion() const { return m_lastUploadedGlobalUboVersion; }
            void SetLastUploadedGlobalUboVersion(Uint32 version) { m_lastUploadedGlobalUboVersion = version; }
            // Backend-reported GL_UNIFORM_BLOCK_DATA_SIZE of the global block; ring
            // bindings must span at least this much (may exceed the frontend's
            // reflected size when the transpiled block pads differently).
            Int GetGlobalUboBackendBlockSize() const { return m_globalUboBackendBlockSize; }
            BufferImpl::UboRingAllocation& GetGlobalUboRingAllocation() { return m_globalUboRingAllocation; }
            SamplerPassMemo& GetSamplerPassMemo() { return m_samplerPassMemo; }
            // Frontend link version this backend program (and its resource caches) was
            // built from; a mismatch means every link-derived cache here is stale.
            Uint32 GetSyncedLinkVersion() const { return m_syncedLinkVersion; }
            // Image-uniform unit generation this backend program was GENERATED against.
            // Separate from the link version because it is not link state: ES forbids
            // glUniform1i on an image uniform, so RebindImageUniformsToFrontendUnits bakes the
            // unit into the ESSL, and a program built before glUniform1i moved that unit is as
            // stale as one built before a relink - while the sampler half, which really is
            // re-issued per draw, needs nothing of the sort.
            Uint32 GetSyncedImageUnitVersion() const { return m_syncedImageUnitVersion; }
            // Whether the (unit, bound format) pairs this program's FORMAT-LESS image uniforms
            // resolve to are still the ones its ESSL was generated against.
            //
            // A fourth condition of the same family as the three above, and the only one that
            // reads live state rather than a program-side counter, because that is where the
            // dependency actually is. GLSL ES requires a format layout qualifier on every image
            // where desktop GLSL lets a writeonly declaration omit one, and the only correct
            // qualifier is whatever glBindImageTexture named - so a declaration with no format
            // is compiled against the BINDING, and a rebind to a different format makes the
            // built program wrong. Keyed on the units the program's own images address (cached
            // at sync, since a unit can only move by glUniform1i, which bumps the image-unit
            // version above and forces a re-sync anyway), so the cost on a program with no
            // format-less image - which is all but a handful - is one empty-vector test.
            //
            // Deliberately NOT reached from glBindImageTexture: that entry point must never
            // trigger a build (same constraint as glShaderStorageBlockBinding). It moves the
            // state and this comparison notices at the next Prepare, which is also what makes
            // an image first bound AFTER link work.
            Bool ImageUnitFormatsStillMatch() const;
            // The value ImageUnitFormatsStillMatch() compares against, recomputed from live
            // image-unit state. 0 when the program has no format-less image uniform.
            Uint64 ComputeImageUnitFormatSignature() const;

        private:
            // The one body both public heads feed; see its definition for why it is a worker in
            // a push build and IS SyncToBackend in a pull build.
            void SyncToBackendFromSource(const ProgramObject& src);
            void CacheResourceLocations(const ProgramObject& src);

            // Builds, compiles and attaches the pass-through tessellation control stage GL 4.6
            // core 11.2.2 describes, for a program that has an evaluation stage and none of its
            // own - which ES 3.2 rejects outright. Called from SyncToBackend after every real
            // stage has been attached and before the link; see the definition for why it cannot
            // regress a program that works today.
            void AttachPassthroughTessControlStage(const ProgramObject& src, Int tessEvalShaderIndex,
                                                   const Vector<Vector<unsigned int>>& shaderSpirvs,
                                                   const String& vertexStageEssl, const String& tessEvalStageEssl);

            // One stage's SPIR-V through the DirectGLES pass chain and SPIRV-Cross, producing
            // the raw emitted ESSL and the interface blocks this stage's XFB flattening
            // rewrote. This is the segment the L2 shader-translation memo keys on, so every
            // input it reads must appear in EsslTranslationKeyInputs - see the definition's
            // header comment in Managers.cpp and MG_Util/ShaderTranspiler/TranslationCache.h.
            // False means SPIRV-Cross refused the module; `outError` then carries its message.
            Bool TranspileSpirvToEssl(const Vector<unsigned int>& spirvCode, GLenum glShaderType,
                                      const std::set<String>& xfbCaptureBlockNames,
                                      const ImageFormatBakeInputs& imageFormatBake,
                                      const UnorderedMap<String, Int>& storageBlockBindingOverrides,
                                      const std::map<String, String>& inputBlockRenames,
                                      const std::map<String, String>& outputBlockRenames, Bool stripInputBlockLocations,
                                      Bool stripOutputBlockLocations, Int atomicCounterEsslBindingTop,
                                      Bool narrowIntegerSeedsArmed, Bool enableSpirvValidation, String& outSource,
                                      std::set<String>& outFlattenedXfbBlockNames,
                                      Vector<Int>& outAtomicCounterGlBindings, String& outError) const;

            Uint m_backendProgramId = 0;
            // GL name of the frontend program this was last synced from; diagnostics only, so
            // an unusable backend program can be traced back to the glCreateProgram id the app
            // knows it by.
            Uint m_frontendProgramId = 0;
            Uint m_backendGlobalUBOId = 0;
            Int m_baseInstanceUniformLocation = -1;
            Int m_drawIdUniformLocation = -1;
            Int m_baseVertexUniformLocation = -1;
            Int m_baseInstanceWordIndexUniformLocation = -1;
            Int m_viewportPassMaskUniformLocation = -1;
            Int m_indirectParamsBinding = -1;
            Uint32 m_snormFallbackClampOutputMask = 0;
            Uint32 m_unormFallbackClampOutputMask = 0;
            // Draw buffers a legacy gl_FragColor write has to reach (see
            // PrgramImpl::BroadcastLegacyFragColor); 1 keeps the plain single-output shader.
            Uint m_fragColorBroadcastCount = 1;
            // 0 is the signature of an empty override set, i.e. what almost every program has.
            Vector<Int> m_atomicCounterGlBindings;
            Int m_atomicCounterEsslBindingTop = -1;
            // -1 for every program that has a tessellation control stage of its own (or none at
            // all); otherwise the GL_PATCH_VERTICES the synthesized pass-through stage was built
            // with. See GetPassthroughTessControlPatchVertices.
            Int m_passthroughTessControlPatchVertices = -1;
            // The default tessellation levels baked into that same stage. Only meaningful while
            // the field above is not -1.
            FloatVec4 m_passthroughTessControlOuterLevel = FloatVec4(1.0f, 1.0f, 1.0f, 1.0f);
            FloatVec2 m_passthroughTessControlInnerLevel = FloatVec2(1.0f, 1.0f);
            Bool m_isInitialized = false;
            Bool m_backendProgramUsable = false;
            // Set by SyncToBackend every time it relinks the driver program, cleared by the
            // next Use(). Use() dedupes on a GL program NAME, and a relink replaces the
            // executable behind that name without changing it - see the note at the
            // glLinkProgram in SyncToBackend for what the driver runs otherwise.
            Bool m_rebindAfterRelink = false;

            Int m_globalUboBackendBlockIndex = -1;
            Int m_globalUboBackendBlockSize = 0;
            Vector<Int> m_uniformBlockBackendIndices; // frontend block index -> backend index (-1 = absent)
            Vector<SamplerUniformBinding> m_samplerUniformBindings;
            Uint32 m_lastUploadedGlobalUboVersion = ~0u;
            BufferImpl::UboRingAllocation m_globalUboRingAllocation;
            Uint32 m_syncedLinkVersion = ~0u;
            Uint32 m_syncedImageUnitVersion = ~0u;
            Uint32 m_syncedStorageBindingVersion = ~0u;
            TwinKey m_owner{};
            Uint m_contextGeneration = 0;
            // Image units addressed by the program's FORMAT-LESS image uniforms, and the digest
            // of the (unit, format) pairs the generated ESSL baked. Empty/0 for every program
            // that declares a format on all of its images, which is the overwhelming majority -
            // and what keeps the per-draw comparison free for them.
            Vector<Int> m_formatlessImageUnits;
            Uint64 m_imageUnitFormatSignature = 0;
            SamplerPassMemo m_samplerPassMemo;
            NarrowIntegerSeedState m_narrowIntegerSeeds;
        };

        extern Uint32 g_snormFallbackClampOutputMask;
        extern Uint32 g_unormFallbackClampOutputMask;
        // Draw buffers the current draw framebuffer enables. Like the clamp masks above it
        // is framebuffer state that the shader has to be compiled against, so a program
        // whose snapshot no longer matches is relinked.
        extern Uint g_fragColorBroadcastCount;
        // Backend id of the last glUseProgram issued through this backend; lets Use()
        // skip redundant rebinds. Reset to 0 wherever glUseProgram(0) is issued or the
        // ES context is recreated.
        extern Uint g_lastUsedBackendProgramId;

        // Points one shader storage block of an ALREADY-LINKED backend program at
        // `binding`. `blockName` is the frontend interface-query spelling; the real
        // driver's own index for it is looked up here, because the transpiled ESSL's
        // block order is not the frontend's. Returns false when the block does not exist
        // on the backend program (eliminated as unused, or the driver lacks the entry
        // points), which is not an error - GL_BUFFER_BINDING is served from the frontend
        // record either way.
        //
        // NOT how a rebinding reaches the shader. glShaderStorageBlockBinding has no ES
        // equivalent and is absent from every real ES driver, so this is a no-op there;
        // SyncToBackend bakes the effective binding into the ESSL it generates instead
        // (SpvcSession::SetShaderStorageBlockBinding). This is kept as the cheaper path on
        // a driver that does happen to expose the entry point.
        Bool ApplyShaderStorageBlockBinding(Uint backendProgramId, const String& blockName, Uint binding);
        // Replays every glShaderStorageBlockBinding recorded on the program onto a backend
        // program that was just built - best effort, on the same "only where the driver has
        // the entry point" terms as ApplyShaderStorageBlockBinding above. Mirrors
        // DirectVulkan's reseed-on-rebuild in BuildProgramResourceCache.
        void ReseedShaderStorageBlockBindings(Uint backendProgramId, const ProgramObject& src);
        // Everything the image-format bake needs from one walk of a program's uniform
        // reflection. GLSL ES requires a format layout qualifier on every image uniform;
        // desktop GLSL lets a writeonly (or readonly) declaration omit one, and the only
        // format that is CORRECT to substitute is whatever glBindImageTexture named for the
        // unit that uniform addresses - so the transpile bakes it in and the build is keyed
        // on it.
        struct ImageFormatBakeInputs {
            // Uniform name (SPIR-V spelling, i.e. an array named once, unsubscripted) to the GL
            // internal format to bake. Holds only uniforms that DECLARED no format; a declared
            // one is authoritative and is never overridden.
            UnorderedMap<String, Uint> glFormatByUniformName;
            // The same uniforms whose format SPIRV-Cross REFUSES to print for ESSL (it throws on
            // its desktop-only set, which loses the stage), paired with the ESSL spelling to
            // write into the emitted declaration instead. Disjoint from the map above by
            // construction: a format is baked into the module or completed in the text, never
            // both. r8ui - the stencil half of the packed_depth_stencil case - lands here.
            UnorderedMap<String, String> esslFormatQualifierByUniformName;
            // Units those uniforms address, kept so the draw path can re-read their formats
            // without walking the reflection again.
            Vector<Int> units;
            // Digest of the (unit, format) pairs above. 0 when the program has no format-less
            // image uniform, which is all but a handful.
            Uint64 signature = 0;
            // Array uniforms whose elements resolved to units holding DIFFERENT formats: one
            // declaration carries one qualifier, so there is nothing correct to bake and they
            // are dropped from the map above. Kept for diagnostics.
            Vector<String> conflictedNames;
            // Some format in play - declared or baked - is outside the GLSL ES core image
            // format set, so the emitted ESSL needs the GL_NV_image_formats directive.
            Bool needsExtendedImageFormats = false;
            // Some DECLARED format in play is one WidenImageFormatsForEssl will re-declare in a
            // core carrier. Answered from the uniform reflection rather than from a module parse
            // on purpose: the widening is armed on every driver, so a per-stage BuildModule to
            // find out would land on every stage of every program - which is the cost
            // SpirvGateFeatures exists to avoid. Program-wide, so it can over-arm a stage that
            // declares no image; the pass then finds nothing, reports no change, and the caller
            // keeps the module it already had.
            Bool declaresWidenableImageFormat = false;
        };
        ImageFormatBakeInputs CollectImageFormatBakeInputs(const ProgramObject& src);

    } // namespace PrgramImpl

    namespace SamplerImpl {
        class BackendSamplerObject {
        public:
            BackendSamplerObject();
            // Deletes the driver sampler and clears the units whose binding shadow still names
            // this twin (a recycled heap address would otherwise false-skip a later Bind).
            // Frontend glDeleteSamplers used to leak the backend id for the process lifetime.
            ~BackendSamplerObject();
            BackendSamplerObject(const BackendSamplerObject&) = delete;
            BackendSamplerObject& operator=(const BackendSamplerObject&) = delete;
            // THE SAMPLER CSO HANDLE IS CARRIED BY THE CALLER, and it has to be, because a
            // SamplerCso is CONTENT-ADDRESSED on the client (D-F1) while this twin is keyed on
            // the frontend OBJECT. g_backendSamplerObjects mints a SamplerCso slot off the
            // SamplerObject's lifetime id - that handle is this twin's identity and is what
            // FindByHandle memos index - but the client's cache allocates its handles by

            void SyncToBackend(const MG_State::GLState::SamplerObject& sampler);
            Bool OwnsCurrentNamespace() const;
            void Bind(Uint unit);
            Uint GetBackendSamplerId() const;

        private:
            void ApplyParameters(const SamplerParameters& params);

            TwinKey m_owner{};
            Uint m_backendSamplerId = 0;
            Uint m_contextGeneration = 0;
            Bool m_isInitialized = false;
            SamplerParameters m_cacheSamplerParameters;
            Uint64 m_syncedSamplerVersion = 0;
            Uint64 m_syncedSamplerSerial = 0;
        };

        BackendSamplerObject& SyncSampler(const MG_State::GLState::SamplerObject& sampler);
        void OnShareGroupDestroyed(TwinKey owner);
        void UnbindSampler(Uint unit);

        extern Array<BackendSamplerObject*, MG_State::GLState::TextureState::MAX_TEXTURE_IMAGE_UNITS>
            g_boundSamplersCache;
        extern Array<Uint64, MG_State::GLState::TextureState::UNIT_BITMASK_WORDS> g_nonEmptySamplerUnitsMask;
        extern Uint64 g_boundSamplersCacheVersion;

        void ResetBoundSamplersCache();

        // P4a FABLE SEAM F-4: THE TWIN FOR A CONTENT-ADDRESSED SamplerCso HANDLE.
        //
        // bind_sampler_states carries, per unit, the handle of a CSO the client allocated BY

        // in g_backendSamplerObjects was minted off a SamplerObject's lifetime id - two disjoint
        // slot families out of one allocator. So `g_backendSamplerObjects.FindByHandle(
        // BoundSamplerStates[unit])` (the record arm of BindCurrentUnitSamplers, E's S4) could
        // never find a twin, the record arm bound nothing on every draw, and every glBindSampler
        // reached the driver only through the pre-handle program pass - S-1's confusion one
        // loop over, and exactly what ARCHITECTURE.md §2.3.1 forbids (a backend must NOT key a
        // sampler twin on a SamplerObject's lifetime id; the twin's life is
        // create_sampler_state -> delete_sampler_state).
        //
        // This is the twin keyed the way the record is: resolved-or-created AT THE CSO HANDLE
        // (GetOrCreateByHandle, the same slot table, a slot the identity family can never hold)
        // and synced from the record it names, serial-gated. Two callers bind it - the record
        // arm of BindCurrentUnitSamplers and the program pass's sampler override - so the two
        // cannot ping-pong the unit between an identity twin and a CSO twin. Its death is the
        // slot's recycle: the client's LRU eviction drops the record and frees the slot, and
        // the next handout at that slot arrives with a moved generation, which GetOrCreate(
        // handle) answers by resetting the twin (the driver sampler goes with it). A twin for
        // an evicted CSO therefore lives until its slot is reused - bounded by the cache's
        // capacity, never by draw count - and there is no delete_sampler_state hook to retire it
        // earlier; the ops table carries none for this kind.
        //
        // Null, loudly, when the handle names no record (a client seam) or cannot be adopted
        // (a generation behind the slot's live entry); null silently for the null handle. The
        // pre-handle arm - a twin keyed on the frontend object - is untouched and still serves
        // the raw-depth-fetch sampler and every caller that carries no handle.
    } // namespace SamplerImpl

    struct NativeObjectNamespace;

    namespace RenderbufferImpl {
        using MG_State::GLState::RenderbufferObject;

        class BackendRenderbufferObject {
        public:
            BackendRenderbufferObject();
            ~BackendRenderbufferObject();
            BackendRenderbufferObject(const BackendRenderbufferObject&) = delete;
            BackendRenderbufferObject& operator=(const BackendRenderbufferObject&) = delete;
            Bool OwnsCurrentNamespace() const;
            void SyncToBackend(const RenderbufferObject& renderbuffer);
            Uint GetBackendRenderbufferId() const { return m_backendRBOId; }

        private:
            Uint m_backendRBOId = 0;
            Uint m_contextGeneration = 0;
            WeakPtr<NativeObjectNamespace> m_nativeNamespace;
            Uint64 m_nativeNamespaceSerial = 0;
            Uint64 m_storageVersion = ~Uint64{0};
        };

        BackendRenderbufferObject& EnsureRenderbufferTwin(const RenderbufferObject& renderbuffer);
    } // namespace RenderbufferImpl

} // namespace MobileGL::MG_Backend::DirectGLES
