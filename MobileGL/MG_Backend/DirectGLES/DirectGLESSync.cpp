// MobileGL - MobileGL/MG_Backend/DirectGLES/DirectGLESSync.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "DirectGLESInternal.h"
#include "BackendObject_DirectGLES.h"
#if defined(MOBILEGL_ANDROID_FRAME_TRACE)
#include "AndroidFrameObserver.h"
#include "BambooFrameTrace.h"
#endif
#if defined(__ANDROID__)
#include <MG_Backend/AndroidWindowSwap.h>
#endif

namespace MobileGL::MG_Backend::DirectGLES {
#if defined(__ANDROID__)
    using WindowSwapHook = bool (*)(EGLDisplay, EGLSurface, NativeWindowType, bool, EGLBoolean*);
    static std::atomic<WindowSwapHook> g_windowSwapHook{nullptr};

    extern "C" __attribute__((visibility("default"))) void MobileGL_SetAndroidWindowSwapHook(WindowSwapHook hook) {
        g_windowSwapHook.store(hook, std::memory_order_release);
    }
#endif

#if defined(MOBILEGL_ANDROID_FRAME_TRACE)
    extern "C" __attribute__((visibility("default"))) void MobileGL_SetAndroidWindowSwapObserver(
        BambooMGL_Backend::DirectGLES::WindowSwapObserver observer) {
        BambooMGL_Backend::DirectGLES::windowSwapObserver.store(observer, std::memory_order_release);
    }

    extern "C" __attribute__((visibility("default"))) void MobileGL_SetAndroidFrameTraceSample(bool active) {
        BambooMGL_Backend::DirectGLES::frameTraceSample = active;
    }
#endif

    namespace {
        // A native fence belongs to the native share group that created it.
        struct GLESSyncObject {
            GLsync esSync = nullptr;
            Uint64 objectNamespace = 0;
            WeakPtr<NativeObjectNamespace> owner;
        };

        // Query names belong to the native context that allocated them.
        struct GLESQueryObject {
            GLuint queryId = 0;
            Uint64 nativeContextSerial = 0;
            // Non-zero for the core (non-timer) query targets - occlusion and transform
            // feedback primitives - and then holds the glBeginQuery target, which glEndQuery
            // needs back. Their results are counts reachable only through the core
            // glGetQueryObjectuiv getter: GL_EXT_disjoint_timer_query's 64-bit
            // glGetQueryObjectui64vEXT is timer-specific and may be entirely absent on
            // drivers that otherwise fully support these core ES queries.
            GLenum coreTarget = 0;
            SharedPtr<XfbImpl::WrittenCounter> written;
        };
    } // namespace
    // EGL ground-truth verification stamp. glvnd's eglGetCurrentContext performs
    // fork detection with a real getpid() syscall on every call, and this
    // predicate sits 2-3 deep in every draw - measured at 16% of the render
    // thread on a live workload. NOT thread_local although the stamp is
    // per-owner-thread state: a shared-library thread_local costs a
    // __tls_get_addr call per access, which itself showed at 1.5% of the draw
    // loop. Plain globals are equivalent because only the thread that passes the
    // owner-identity check below can ever stamp or trust them, only one thread
    // can be the owner at a time, and the ONLY writers of the owner id -
    // MakeCurrent/ReleaseCurrent - reset the stamps before publishing a new
    // owner, so a stamp can never leak across an ownership change. Atomics
    // (relaxed) because the resets may come from a non-owner thread; the
    // owner-id release/acquire pairing orders them.
    std::atomic<Uint64> g_eglVerifiedFrameSerial{~0ull};
    std::atomic<Uint> g_eglVerifiedContextGeneration{0};

    Bool IsBackendContextCurrentOnThisThread() {
        const NativeContextTuple& tuple = ActiveNativeContext();
        if (tuple.Context == EGL_NO_CONTEXT) {
            return false;
        }
        if (g_backendContextOwnerThread.load(std::memory_order_acquire) != std::this_thread::get_id()) {
            return false;
        }
        // Belt and braces: EGL itself is the ground truth. A migration that bypassed
        // MakeCurrent()/ReleaseCurrent() must not leave a stale ownership claim
        // standing, or GL calls would silently no-op while shadow bookkeeping (bind
        // cache, synced serials) still advances. Re-verify once per (frame, context
        // generation) rather than per call: an external migration is caught at the
        // next frame boundary instead of the next call, which recovers the
        // bookkeeping just the same, without paying a syscall on every draw.
        const Uint64 frameSerial = g_currentFrameSerial.load(std::memory_order_relaxed);
        if (g_eglVerifiedFrameSerial.load(std::memory_order_relaxed) == frameSerial &&
            g_eglVerifiedContextGeneration.load(std::memory_order_relaxed) == g_syncContextGeneration) {
            return true;
        }
        if (g_EGLFuncs.eglGetCurrentContext && g_EGLFuncs.eglGetCurrentContext() != tuple.Context) {
            return false;
        }
        g_eglVerifiedFrameSerial.store(frameSerial, std::memory_order_relaxed);
        g_eglVerifiedContextGeneration.store(g_syncContextGeneration, std::memory_order_relaxed);
        return true;
    }

    void NativeObjectNamespace::RetireFence(GLsync fence) {
        const std::lock_guard lock(m_mutex);
        m_fenceDeletes.push_back(fence);
        m_hasFenceDeletes.store(true, std::memory_order_release);
    }

    void NativeObjectNamespace::DrainFenceDeletes() {
        if (!m_hasFenceDeletes.load(std::memory_order_acquire) || !g_GLESFuncs.glDeleteSync) return;
        Vector<GLsync> deletes;
        {
            const std::lock_guard lock(m_mutex);
            deletes.swap(m_fenceDeletes);
            m_hasFenceDeletes.store(false, std::memory_order_release);
        }
        for (auto fence : deletes)
            g_GLESFuncs.glDeleteSync(fence);
    }

    BackendSyncHandle FenceSync() {
        // ES fences can only be created on the thread that owns the ES context
        // (Flywheel and friends fence on the render thread, which does).
        if (!IsBackendContextCurrentOnThisThread() || !g_GLESFuncs.glFenceSync) {
            return nullptr;
        }
        const auto& objects = ActiveNativeContext().Objects;
        if (!objects) return nullptr;
        objects->DrainFenceDeletes();
        GLsync esSync = g_GLESFuncs.glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        if (esSync == nullptr) {
            return nullptr;
        }
        return new GLESSyncObject{esSync, objects->Serial, objects};
    }

    namespace {
        GLsync NativeFence(BackendSyncHandle handle) {
            const auto* sync = static_cast<GLESSyncObject*>(handle);
            if (!sync || !IsBackendContextCurrentOnThisThread() ||
                sync->objectNamespace != CurrentNativeObjectNamespaceSerial())
                return nullptr;
            return sync->esSync;
        }
    } // namespace

    GLenum ClientWaitSync(BackendSyncHandle handle, GLbitfield flags, GLuint64 timeout) {
        const auto fence = NativeFence(handle);
        if (!fence || !g_GLESFuncs.glClientWaitSync) return GL_WAIT_FAILED;
        return g_GLESFuncs.glClientWaitSync(fence, flags, timeout);
    }

    namespace {
        class DisplayFence final : public MG_State::EGLState::Fence {
        public:
            explicit DisplayFence(EGLSync sync) : m_sync(sync) {}
            ~DisplayFence() override {
                if (Live()) m_destroy(m_display, m_sync);
            }
            EGLint ClientWait(EGLint flags, EGLTime timeout) const override {
                return Live() ? m_clientWait(m_display, m_sync, flags, timeout) : EGL_FALSE;
            }
            Bool ServerWait() const override {
                if (!Live()) return false;
                return m_wait ? m_wait(m_display, m_sync, 0) == EGL_TRUE
                              : ClientWait(0, EGL_FOREVER) == EGL_CONDITION_SATISFIED;
            }

        private:
            Bool Live() const {
                return !InProcessTeardown() && m_epoch == g_displayTerminations.load(std::memory_order_acquire);
            }
            EGLSync m_sync;
            EGLDisplay m_display = g_Display;
            Uint64 m_epoch = g_displayTerminations.load(std::memory_order_acquire);
            decltype(g_EGLFuncs.eglClientWaitSync) m_clientWait = g_EGLFuncs.eglClientWaitSync;
            decltype(g_EGLFuncs.eglWaitSync) m_wait = g_EGLFuncs.eglWaitSync;
            decltype(g_EGLFuncs.eglDestroySync) m_destroy = g_EGLFuncs.eglDestroySync;
        };
    } // namespace

    SharedPtr<MG_State::EGLState::Fence> BackendObject_DirectGLES::CreateEGLFence() {
        if (!IsBackendContextCurrentOnThisThread() || !g_EGLFuncs.eglCreateSync || !g_EGLFuncs.eglClientWaitSync ||
            !g_EGLFuncs.eglDestroySync)
            return {};
        const EGLSync sync = g_EGLFuncs.eglCreateSync(g_Display, EGL_SYNC_FENCE, nullptr);
        if (sync == EGL_NO_SYNC) return {};
        return MakeShared<DisplayFence>(sync);
    }

    NativeSubmission BackendObject_DirectGLES::GetNativeSubmission() {
        if (!IsBackendContextCurrentOnThisThread()) return {};
        return {g_GLESFuncs.glFlush, g_GLESFuncs.glFinish};
    }

    NativeClientFence BackendObject_DirectGLES::GetNativeClientFence(BackendSyncHandle handle) {
        return {NativeFence(handle), g_GLESFuncs.glClientWaitSync};
    }

    void WaitSync(BackendSyncHandle handle, GLbitfield, GLuint64) {
        const auto fence = NativeFence(handle);
        if (fence && g_GLESFuncs.glWaitSync) g_GLESFuncs.glWaitSync(fence, 0, GL_TIMEOUT_IGNORED);
    }

    void DeleteSync(BackendSyncHandle handle) {
        const UniquePtr<GLESSyncObject> sync(static_cast<GLESSyncObject*>(handle));
        if (!sync) return;
        if (const auto fence = NativeFence(handle); fence && g_GLESFuncs.glDeleteSync) {
            g_GLESFuncs.glDeleteSync(fence);
        } else if (auto owner = sync->owner.lock()) {
            // An unbound thread can release the last GL reference. A surviving native
            // context collects the fence, or EGL reclaims it when the namespace ends.
            owner->RetireFence(sync->esSync);
        }
    }

    Bool GetSyncStatus(BackendSyncHandle handle) {
        const auto fence = NativeFence(handle);
        if (!fence || !g_GLESFuncs.glGetSynciv) return false;
        GLint status = GL_UNSIGNALED;
        GLsizei length = 0;
        g_GLESFuncs.glGetSynciv(fence, GL_SYNC_STATUS, 1, &length, &status);
        return status == GL_SIGNALED;
    }

    // GL timer queries, backed by GL_EXT_disjoint_timer_query. The desktop
    // tokens from glext.h are used throughout: GL_TIME_ELAPSED (0x88BF),
    // GL_TIMESTAMP (0x8E28), GL_QUERY_RESULT (0x8866) and
    // GL_QUERY_RESULT_AVAILABLE (0x8867) are numerically identical to their
    // _EXT counterparts.

    Bool AreTimerQueriesSupported() {
        return g_GLESCapabilities.SupportsDisjointTimerQuery && g_GLESFuncs.glGenQueries &&
               g_GLESFuncs.glDeleteQueries && g_GLESFuncs.glBeginQuery && g_GLESFuncs.glEndQuery &&
               g_GLESFuncs.glGetQueryObjectuiv && g_GLESFuncs.glQueryCounterEXT && g_GLESFuncs.glGetQueryObjectui64vEXT;
    }

    namespace {
        // The entry point the resolved tier's support ships, or null when there is none.
        MG_External::GLES::glTexBuffer_PTR ResolveTexBufferEntryPoint() {
            using Tier = MG_External::GLESCapabilities::TextureBufferTier;
            switch (g_GLESCapabilities.TextureBufferSupport) {
            case Tier::ExtensionEXT:
                return g_GLESFuncs.glTexBufferEXT ? g_GLESFuncs.glTexBufferEXT : g_GLESFuncs.glTexBuffer;
            case Tier::ExtensionOES:
                return g_GLESFuncs.glTexBufferOES ? g_GLESFuncs.glTexBufferOES : g_GLESFuncs.glTexBuffer;
            case Tier::CoreEs32:
                return g_GLESFuncs.glTexBuffer;
            case Tier::None:
            default:
                return nullptr;
            }
        }

        MG_External::GLES::glTexBufferRange_PTR ResolveTexBufferRangeEntryPoint() {
            using Tier = MG_External::GLESCapabilities::TextureBufferTier;
            switch (g_GLESCapabilities.TextureBufferSupport) {
            case Tier::ExtensionEXT:
                return g_GLESFuncs.glTexBufferRangeEXT ? g_GLESFuncs.glTexBufferRangeEXT : g_GLESFuncs.glTexBufferRange;
            case Tier::ExtensionOES:
                return g_GLESFuncs.glTexBufferRangeOES ? g_GLESFuncs.glTexBufferRangeOES : g_GLESFuncs.glTexBufferRange;
            case Tier::CoreEs32:
                return g_GLESFuncs.glTexBufferRange;
            case Tier::None:
            default:
                return nullptr;
            }
        }
    } // namespace

    Bool AreBufferTexturesSupported() {
        // Both halves matter. The tier is what the driver ADVERTISES, and it is only meaningful
        // once the capabilities have been filled in; the resolved pointer is what MobileGL can
        // actually call, through the spelling that tier's support ships. Gating on the
        // unsuffixed name alone would call an entry point an EXT/OES driver never exported.
        return g_GLESCapabilities.TextureBufferSupport != MG_External::GLESCapabilities::TextureBufferTier::None &&
               ResolveTexBufferEntryPoint() != nullptr;
    }

    void CallTexBuffer(GLenum target, GLenum internalFormat, GLuint buffer) {
        MG_External::GLES::glTexBuffer_PTR entryPoint = ResolveTexBufferEntryPoint();
        if (entryPoint == nullptr) {
            return;
        }
        entryPoint(target, internalFormat, buffer);
    }

    Bool CallTexBufferRange(GLenum target, GLenum internalFormat, GLuint buffer, GLintptr offset, GLsizeiptr size) {
        MG_External::GLES::glTexBufferRange_PTR entryPoint = ResolveTexBufferRangeEntryPoint();
        if (entryPoint == nullptr) {
            return false;
        }
        entryPoint(target, internalFormat, buffer, offset, size);
        return true;
    }

    const char* GetBufferTextureTierName() {
        using Tier = MG_External::GLESCapabilities::TextureBufferTier;
        switch (g_GLESCapabilities.TextureBufferSupport) {
        case Tier::CoreEs32:
            return "core (ES 3.2)";
        case Tier::ExtensionEXT:
            return "GL_EXT_texture_buffer";
        case Tier::ExtensionOES:
            return "GL_OES_texture_buffer";
        case Tier::None:
        default:
            return "unsupported";
        }
    }

    BackendQueryHandle BeginTimeElapsedQuery() {
        // Query objects can only be created on the thread that owns the ES
        // context (MC's F3 profiler queries on the render thread, which
        // does). Returning null makes the frontend fall back to an
        // immediately available zero result.
        if (!IsBackendContextCurrentOnThisThread() || !AreTimerQueriesSupported()) {
            return nullptr;
        }
        GLuint queryId = 0;
        g_GLESFuncs.glGenQueries(1, &queryId);
        if (queryId == 0) {
            return nullptr;
        }
        g_GLESFuncs.glBeginQuery(GL_TIME_ELAPSED, queryId);
        return new GLESQueryObject{queryId, CurrentNativeContextSerial()};
    }

    void EndTimeElapsedQuery(BackendQueryHandle handle) {
        const auto* query = static_cast<GLESQueryObject*>(handle);
        if (query == nullptr || query->nativeContextSerial != CurrentNativeContextSerial() ||
            !IsBackendContextCurrentOnThisThread() || !g_GLESFuncs.glEndQuery) {
            return;
        }
        // ES tracks the active query per target, not per object, so the
        // handle only guards the degraded paths above.
        g_GLESFuncs.glEndQuery(GL_TIME_ELAPSED);
    }

    BackendQueryHandle QueryCounterTimestamp() {
        if (!IsBackendContextCurrentOnThisThread() || !AreTimerQueriesSupported()) {
            return nullptr;
        }
        GLuint queryId = 0;
        g_GLESFuncs.glGenQueries(1, &queryId);
        if (queryId == 0) {
            return nullptr;
        }
        g_GLESFuncs.glQueryCounterEXT(queryId, GL_TIMESTAMP);
        return new GLESQueryObject{queryId, CurrentNativeContextSerial()};
    }

    // The core (non-timer) query targets - occlusion and transform feedback primitives.
    // Unlike the timer queries above these are core ES (no GL_EXT_disjoint_timer_query
    // needed), so they share one begin/end pair keyed on the glBeginQuery target.
    static Bool AreCoreQueriesSupported() {
        return g_GLESFuncs.glGenQueries && g_GLESFuncs.glDeleteQueries && g_GLESFuncs.glBeginQuery &&
               g_GLESFuncs.glEndQuery && g_GLESFuncs.glGetQueryObjectuiv;
    }

    namespace XfbImpl {
        // ES has one PRIMITIVES_WRITTEN counter per context. Split it only when
        // a scatter copy and an application query cover different draw ranges.
        struct WrittenCounter {
            struct Segment {
                GLuint id = 0;
                Uint64 context = CurrentNativeContextSerial();
                Optional<GLuint> cached;

                ~Segment() {
                    if (id && !InProcessTeardown() && context == CurrentNativeContextSerial() &&
                        IsBackendContextCurrentOnThisThread() && g_GLESFuncs.glDeleteQueries)
                        g_GLESFuncs.glDeleteQueries(1, &id);
                }
            };
            Vector<SharedPtr<Segment>> segments;
            Bool valid = true;
        };

        namespace {
            struct WrittenState {
                WeakPtr<WrittenCounter> application;
                WeakPtr<WrittenCounter> scatter;
                Bool running = false;

                void Rotate() {
                    constexpr GLenum target = GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN;
                    if (running) g_GLESFuncs.glEndQuery(target);
                    running = false;
                    auto app = application.lock();
                    auto copy = scatter.lock();
                    if (!app && !copy) return;
                    auto segment = MakeShared<WrittenCounter::Segment>();
                    g_GLESFuncs.glGenQueries(1, &segment->id);
                    if (!segment->id) {
                        if (app) app->valid = false;
                        if (copy) copy->valid = false;
                        return;
                    }
                    if (app) app->segments.push_back(segment);
                    if (copy) copy->segments.push_back(segment);
                    g_GLESFuncs.glBeginQuery(target, segment->id);
                    running = true;
                }
            };
            PerNativeContext<WrittenState> g_written;
        } // namespace

        SharedPtr<WrittenCounter> BeginScatterCount() {
            if (!IsBackendContextCurrentOnThisThread() || !AreCoreQueriesSupported()) return {};
            auto counter = MakeShared<WrittenCounter>();
            ResumeScatterCount(counter);
            return counter;
        }

        void SuspendScatterCount(const SharedPtr<WrittenCounter>& counter) {
            auto& state = g_written.Current();
            if (state.scatter.lock() != counter) return;
            state.scatter.reset();
            state.Rotate();
        }

        void ResumeScatterCount(const SharedPtr<WrittenCounter>& counter) {
            auto& state = g_written.Current();
            state.scatter = counter;
            state.Rotate();
        }

        Bool ReadScatterCount(const SharedPtr<WrittenCounter>& counter, Uint64& primitives) {
            if (!counter->valid) return false;
            primitives = 0;
            for (const auto& segment : counter->segments) {
                if (!segment->cached) {
                    GLuint value = 0;
                    g_GLESFuncs.glGetQueryObjectuiv(segment->id, GL_QUERY_RESULT, &value);
                    segment->cached = value;
                }
                primitives += *segment->cached;
            }
            return true;
        }
    } // namespace XfbImpl

    static BackendQueryHandle BeginCoreQuery(GLenum target) {
        if (!IsBackendContextCurrentOnThisThread() || !AreCoreQueriesSupported()) {
            return nullptr;
        }
        GLuint queryId = 0;
        g_GLESFuncs.glGenQueries(1, &queryId);
        if (queryId == 0) {
            return nullptr;
        }
        g_GLESFuncs.glBeginQuery(target, queryId);
        return new GLESQueryObject{queryId, CurrentNativeContextSerial(), target};
    }

    static void EndCoreQuery(BackendQueryHandle handle) {
        const auto* query = static_cast<GLESQueryObject*>(handle);
        if (query == nullptr || query->coreTarget == 0 || query->nativeContextSerial != CurrentNativeContextSerial() ||
            !IsBackendContextCurrentOnThisThread() || !g_GLESFuncs.glEndQuery) {
            return;
        }
        g_GLESFuncs.glEndQuery(query->coreTarget);
    }

    BackendQueryHandle BeginOcclusionQuery() {
        // ES only implements the boolean ANY_SAMPLES_PASSED variant, not an exact
        // GL_SAMPLES_PASSED count; the frontend already coerces ANY_SAMPLES_PASSED*
        // targets to boolean, and desktop GL_SAMPLES_PASSED reads a 0/1 approximation.
        return BeginCoreQuery(GL_ANY_SAMPLES_PASSED);
    }

    void EndOcclusionQuery(BackendQueryHandle handle) {
        EndCoreQuery(handle);
    }

    // GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN / GL_PRIMITIVES_GENERATED. The frontend
    // otherwise counts primitives on the CPU from the draw calls, which cannot see a
    // geometry shader's amplification; the real driver's counters are exact. Returning
    // null keeps that CPU accounting as the fallback.
    BackendQueryHandle BeginXfbPrimitivesQuery(Bool generated) {
        // GL_PRIMITIVES_GENERATED is only a legal query target from ES 3.2 on (it comes
        // with geometry shaders); issuing it earlier just leaves a stray GL_INVALID_ENUM
        // that some later unrelated glGetError would report as its own failure.
        if (generated && g_GLESCapabilities.GLESVersion.Major * 10 + g_GLESCapabilities.GLESVersion.Minor < 32) {
            return nullptr;
        }
        if (generated) return BeginCoreQuery(GL_PRIMITIVES_GENERATED);
        if (!IsBackendContextCurrentOnThisThread() || !AreCoreQueriesSupported()) return nullptr;
        auto& state = XfbImpl::g_written.Current();
        auto counter = MakeShared<XfbImpl::WrittenCounter>();
        state.application = counter;
        state.Rotate();
        if (!counter->valid) return nullptr;
        return new GLESQueryObject{0, CurrentNativeContextSerial(), GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN,
                                   Move(counter)};
    }

    void EndXfbPrimitivesQuery(BackendQueryHandle handle) {
        const auto* query = static_cast<GLESQueryObject*>(handle);
        if (!query || !query->written) return EndCoreQuery(handle);
        if (query->nativeContextSerial != CurrentNativeContextSerial() || !IsBackendContextCurrentOnThisThread())
            return;
        auto& state = XfbImpl::g_written.Current();
        if (state.application.lock() != query->written) return;
        state.application.reset();
        state.Rotate();
    }

    Bool IsQueryResultAvailable(BackendQueryHandle handle) {
        const auto* query = static_cast<GLESQueryObject*>(handle);
        // Null/stale handles report available so the frontend proceeds to
        // GetQueryResult64, which finalizes them as zero. A thread that does
        // not own the ES context also reports available: GetQueryResult64
        // then returns false and the frontend keeps the handle for a later
        // read from the owning thread.
        if (query == nullptr || query->nativeContextSerial != CurrentNativeContextSerial() ||
            !IsBackendContextCurrentOnThisThread() || !g_GLESFuncs.glGetQueryObjectuiv) {
            return true;
        }
        GLuint available = GL_FALSE;
        if (query->written) {
            for (const auto& segment : query->written->segments) {
                if (segment->cached) continue;
                g_GLESFuncs.glGetQueryObjectuiv(segment->id, GL_QUERY_RESULT_AVAILABLE, &available);
                if (!available) return false;
            }
            return true;
        }
        g_GLESFuncs.glGetQueryObjectuiv(query->queryId, GL_QUERY_RESULT_AVAILABLE, &available);
        return available != GL_FALSE;
    }

    Bool GetQueryResult64(BackendQueryHandle handle, Bool wait, Uint64* outNanoseconds) {
        *outNanoseconds = 0;
        const auto* query = static_cast<GLESQueryObject*>(handle);
        // Null handles never had a GL query object, handles from a
        // since-destroyed ES context lost theirs, and missing entry points
        // can never produce a reading (belt and braces: the creators already
        // require them): zero is the FINAL result in all three cases, so
        // report it as produced and let the frontend cache it and release
        // the handle.
        if (query == nullptr || query->nativeContextSerial != CurrentNativeContextSerial() ||
            !g_GLESFuncs.glGetQueryObjectuiv || (query->coreTarget == 0 && !g_GLESFuncs.glGetQueryObjectui64vEXT)) {
            return true;
        }
        // A thread that does not own the ES context cannot issue GL calls,
        // but the result still lands on the owning context eventually: report
        // "not obtainable yet" so the frontend keeps the handle and a later
        // availability poll / result read from the owning thread can still
        // produce the real value.
        if (!IsBackendContextCurrentOnThisThread()) {
            return false;
        }
        // NO_WAIT callers have checked availability. GL_QUERY_RESULT already waits
        // for the requested query, so a timed polling loop and a whole-device finish
        // would just keep the GL command lock occupied longer.
        if (wait && g_GLESFuncs.glFlush) g_GLESFuncs.glFlush();
        // GL_EXT_disjoint_timer_query's GPU_DISJOINT_EXT signal is
        // deliberately ignored: after a disjoint event (power state change,
        // context switch) the result may be garbage, which is tolerable for
        // an F3 GPU% readout, and consuming the latched flag here could hide
        // the event from another observer.
        if (query->written) return XfbImpl::ReadScatterCount(query->written, *outNanoseconds);
        if (query->coreTarget != 0) {
            GLuint result32 = 0;
            g_GLESFuncs.glGetQueryObjectuiv(query->queryId, GL_QUERY_RESULT, &result32);
            *outNanoseconds = static_cast<Uint64>(result32);
            return true;
        }
        GLuint64 result = 0;
        g_GLESFuncs.glGetQueryObjectui64vEXT(query->queryId, GL_QUERY_RESULT, &result);
        *outNanoseconds = static_cast<Uint64>(result);
        return true;
    }

    void DeleteBackendQuery(BackendQueryHandle handle) {
        auto* query = static_cast<GLESQueryObject*>(handle);
        if (query == nullptr) {
            return;
        }
        if (query->queryId && query->nativeContextSerial == CurrentNativeContextSerial() &&
            IsBackendContextCurrentOnThisThread() && g_GLESFuncs.glDeleteQueries) {
            g_GLESFuncs.glDeleteQueries(1, &query->queryId);
        }
        // Otherwise the GL query object is abandoned; the ES context reclaims
        // all of its query objects when it is destroyed.
        delete query;
    }

    Int64 GetGpuTimestampNs() {
        // Synchronous GPU clock sample; 0 tells the frontend GL_TIMESTAMP
        // getter to fall back.
        if (!IsBackendContextCurrentOnThisThread() || !AreTimerQueriesSupported() || !g_GLESFuncs.glGetInteger64v) {
            return 0;
        }
        GLint64 timestamp = 0;
        g_GLESFuncs.glGetInteger64v(GL_TIMESTAMP, &timestamp);
        return static_cast<Int64>(timestamp);
    }

    Uint64 CurrentFrameSerial() {
        return g_currentFrameSerial.load(std::memory_order_relaxed);
    }
    Uint64 CompletedFrameSerial() {
        return g_completedFrameSerial.load(std::memory_order_relaxed);
    }

    Bool NativePresentFence::Wait(Uint64 timeoutNs) const {
        const auto& owner = handle.get_deleter();
        if (owner.displayEpoch != g_displayTerminations.load(std::memory_order_acquire)) return true;
        constexpr EGLint kConditionSatisfied = 0x30F6;
        // Export already flushed the originating context.
        return clientWait(owner.display, handle.get(), 0, timeoutNs) == kConditionSatisfied;
    }

    void NativePresentFence::Destroy::operator()(void* handle) const {
        if (!InProcessTeardown() && displayEpoch == g_displayTerminations.load(std::memory_order_acquire)) {
            destroy(display, handle);
        }
    }

    namespace {
        // Keep a busy slot past ring wrap if a bounded wait times out. A later serial
        // cannot cover an older pending submit from a different context.
        Vector<FrameFence> g_overflowFrameFences;

        Bool WaitOnFrameFence(const FrameFence& fence, Uint64 timeoutNs) {
            if (fence.native.handle) return fence.native.Wait(timeoutNs);
            if (!g_GLESFuncs.glClientWaitSync) return false;
            const GLenum status = g_GLESFuncs.glClientWaitSync(fence.sync, GL_SYNC_FLUSH_COMMANDS_BIT, timeoutNs);
            return status == GL_ALREADY_SIGNALED || status == GL_CONDITION_SATISFIED;
        }

        void ReleaseFrameFence(FrameFence& fence) {
            if (fence.sync && fence.contextGeneration == g_syncContextGeneration && g_GLESFuncs.glDeleteSync) {
                g_GLESFuncs.glDeleteSync(fence.sync);
            }
            fence = {};
        }

        void PollFrameFences(const FrameFence* signaled = nullptr) {
            Uint64 lowestPending = ~Uint64{0};
            const auto poll = [&](FrameFence& slot) {
                if (!slot.Pending()) return;
                if (slot.contextGeneration != g_syncContextGeneration || &slot == signaled) {
                    ReleaseFrameFence(slot);
                    return;
                }
                Bool done = false;
                if (slot.native.handle) {
                    done = slot.native.Wait(0);
                } else if (g_GLESFuncs.glGetSynciv) {
                    GLint status = GL_UNSIGNALED;
                    GLsizei length = 0;
                    g_GLESFuncs.glGetSynciv(slot.sync, GL_SYNC_STATUS, 1, &length, &status);
                    done = status == GL_SIGNALED;
                }
                if (done) {
                    ReleaseFrameFence(slot);
                } else {
                    lowestPending = std::min(lowestPending, slot.serial);
                }
            };
            for (FrameFence& slot : g_frameFenceRing)
                poll(slot);
            if (!g_overflowFrameFences.empty()) {
                for (FrameFence& slot : g_overflowFrameFences)
                    poll(slot);
                std::erase_if(g_overflowFrameFences, [](const FrameFence& slot) { return !slot.Pending(); });
            }

            // The watermark is contiguous, including submissions from other contexts.
            const Uint64 completed =
                lowestPending == ~Uint64{0} ? g_currentFrameSerial.load(std::memory_order_relaxed) : lowestPending - 1;
            if (completed > g_completedFrameSerial.load(std::memory_order_relaxed)) {
                g_completedFrameSerial.store(completed, std::memory_order_relaxed);
            }
        }

        const FrameFence* FindPendingFrameFence(Uint64 serial) {
            const auto& slot = g_frameFenceRing[serial % kFrameFenceRingDepth];
            if (slot.serial == serial && slot.Pending() && slot.contextGeneration == g_syncContextGeneration) {
                return &slot;
            }
            const auto it = std::find_if(
                g_overflowFrameFences.begin(), g_overflowFrameFences.end(), [serial](const FrameFence& fence) {
                    return fence.serial == serial && fence.contextGeneration == g_syncContextGeneration;
                });
            return it == g_overflowFrameFences.end() ? nullptr : &*it;
        }

        void RecordFrameFence(Uint64 serial, NativePresentFence native) {
            FrameFence& slot = g_frameFenceRing[serial % kFrameFenceRingDepth];
            if (slot.Pending() && slot.contextGeneration == g_syncContextGeneration &&
                !WaitOnFrameFence(slot, 100ull * 1000 * 1000)) {
                g_overflowFrameFences.push_back(Move(slot));
            } else {
                ReleaseFrameFence(slot);
            }
            const GLsync sync = native.handle ? nullptr : g_GLESFuncs.glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            if (!native.handle && !sync) {
                // A failed fence creation cannot certify that the current frame is idle.
                g_GLESFuncs.glFinish();
            }
            slot = {sync, g_syncContextGeneration, serial, Move(native)};
        }
    } // namespace

    void AbandonFrameFences() {
        for (FrameFence& slot : g_frameFenceRing)
            ReleaseFrameFence(slot);
        for (FrameFence& slot : g_overflowFrameFences)
            ReleaseFrameFence(slot);
        g_overflowFrameFences.clear();
    }

    void Present() {
#if defined(MOBILEGL_ANDROID_FRAME_TRACE)
        const BambooMGL_Backend::DirectGLES::PresentTrace presentTrace;
#endif
        // Damage rectangles are supported only on window surfaces.
        NativeSessionState& session = ActiveNativeSession();
        const EGLSurface drawSurface = CurrentContextDrawSurface();
        NativeWindowType window{};
        if (drawSurface != EGL_NO_SURFACE) {
            const std::lock_guard<std::mutex> lock(g_nativeRegistryMutex);
            if (const auto* entry = FindSessionSurfaceLocked(session, drawSurface)) {
                window = entry->Window;
            }
        }
        const Bool windowSurface = window != static_cast<NativeWindowType>(0);
        const Bool contextCurrent = IsBackendContextCurrentOnThisThread();
        // A present orders all GPU work up to this point for frame pacing and ring reuse.
        const Bool canFence = contextCurrent && g_GLESFuncs.glFenceSync;
        if (canFence) TextureImpl::ReclaimPackedDrawFramebuffers();
        NativePresentFence native;
        Uint64 presentedSerial = 0;
        if (canFence) {
            presentedSerial = g_currentFrameSerial.fetch_add(1, std::memory_order_relaxed) + 1;
            RecordFrameFence(presentedSerial, Move(native));
        }


        // P14 S4: the session's surface, not the process's.
        //
        // EXT -> KHR -> plain. The loader fills eglSwapBuffersWithDamageEXT from whichever
        // spelling the driver provides (Adreno exposes only eglSwapBuffersWithDamageKHR), so
        // the null check below is the whole chain: a driver with neither presents with plain
        // eglSwapBuffers. Passing n_rects == 0 is not a partial present - the extension
        // defines it as "the entire surface is implicitly damaged and the behavior is
        // equivalent to calling eglSwapBuffers" - and the wire protocol carries no damage
        // rectangles for the server to forward, so the full surface is what is meant anyway.
        //
        // The damage is the client's, from the present record (CurrentPresentDamage): GL window
        // coordinates, which is what the native call takes. Whole surface = no rectangles.
        //
        EGLBoolean mglSwapped = EGL_FALSE;
        const auto swapNativeWindow = [&](auto swap) {
#if defined(MOBILEGL_ANDROID_FRAME_TRACE)
            if (windowSurface)
                return BambooMGL_Backend::DirectGLES::TraceWindowSwap(
                    g_Display, drawSurface, reinterpret_cast<void*>(window), swap, g_EGLFuncs.eglGetError);
#elif defined(__ANDROID__)
            if (windowSurface) return BambooMGL_Backend::AndroidWindowSwap::Attempt(swap, g_EGLFuncs.eglGetError);
#endif
            return swap();
        };
        Bool handled = false;
#if defined(__ANDROID__)
        // A host may perform the native swap while the registry and fence bookkeeping stay here.
        if (const auto hook = g_windowSwapHook.load(std::memory_order_acquire); hook && windowSurface) {
            handled = hook(g_Display, drawSurface, window, MG_Backend::CurrentPresentDamage().IsFull(), &mglSwapped);
        }
#endif
        if (!handled && g_EGLFuncs.eglSwapBuffersWithDamageEXT != nullptr) {
            const MG_Util::Damage::Region& damage = MG_Backend::CurrentPresentDamage();
            EGLint rects[MG_Util::Damage::kMaxRects * 4] = {};
            const EGLint count = static_cast<EGLint>(MG_Util::Damage::NativeSwapRects(windowSurface, damage, rects));
            mglSwapped = swapNativeWindow([&] {
                return g_EGLFuncs.eglSwapBuffersWithDamageEXT(g_Display, drawSurface, count > 0 ? rects : nullptr,
                                                              count);
            });
            // A DRIVER THAT NAMES THE ENTRY POINT AND THEN REFUSES THE SWAP. Some vendor EGLs
            // export eglSwapBuffersWithDamageEXT and answer EGL_FALSE on a window surface without
            // setting an error (measured on a 4.14 vendor kernel with an Adreno driver; the plain
            // entry point presents the same surface happily). Keeping the frame on that answer
            // queues nothing at all: the compositor composites into a window whose buffer queue
            // never sees a buffer. Fall back to the plain call instead of dropping the frame.
            if (mglSwapped == EGL_FALSE && g_EGLFuncs.eglSwapBuffers != nullptr) {
                MGLOG_W_ONCE("DirectGLES: this driver's eglSwapBuffersWithDamageEXT refused a window "
                             "surface; presenting through eglSwapBuffers for the rest of the process");
                mglSwapped = swapNativeWindow([&] { return g_EGLFuncs.eglSwapBuffers(g_Display, drawSurface); });
            }
        } else if (!handled && g_EGLFuncs.eglSwapBuffers != nullptr) {
            mglSwapped = swapNativeWindow([&] { return g_EGLFuncs.eglSwapBuffers(g_Display, drawSurface); });
        }
        if (mglSwapped == EGL_TRUE) {
            TextureImpl::EndDrawTextureBatch();
            TextureImpl::PackedUploadFramePresented();
        }
        NoteDrawSurfaceMoved(); // a window surface takes a new size at its swap
        if (drawSurface != EGL_NO_SURFACE) {
            const std::lock_guard<std::mutex> lock(g_nativeRegistryMutex);
            if (auto* entry = FindSessionSurfaceLocked(session, drawSurface)) ++entry->Presents;
        }
        // A frame boundary: the next frame's age is asked anew, and its window buffer use flushed.
        t_ageAskedSurface = EGL_NO_SURFACE;
        t_windowBufferFlushIssued = false;

        // P15: MOBILEGL_FRAMES_IN_FLIGHT, Espryt's half. Magma bounds the frames the GPU has
        // queued with its frame contexts (frame S+1 reuses the context of frame S+1-N); this is
        // the same bound on the ES driver: after presenting S, wait for S+1-N to complete. The
        // platform's own queueBuffer throttle already waits for S-1, so only N = 1 is stricter
        // than what Android does by itself; larger N is the same contract stated, not a change.
        const FrameFence* signaled = nullptr;
        const Uint32 framesInFlight = MG_Config::Features.FramesInFlight;
        if (presentedSerial != 0 && framesInFlight != 0 && framesInFlight < static_cast<Uint32>(kFrameFenceRingDepth) &&
            presentedSerial + 1 > framesInFlight) {
            const Uint64 target = presentedSerial + 1 - framesInFlight;
            const FrameFence* oldest = FindPendingFrameFence(target);
            constexpr Uint64 kFramesInFlightWaitNs = 1000ull * 1000 * 1000;
            if (oldest && WaitOnFrameFence(*oldest, kFramesInFlightWaitNs)) signaled = oldest;
        }

        if (canFence) PollFrameFences(signaled);

        // After the watermark advanced: retire grown-away ring stores and record the
        // frame's ring high-water marks for slot reclamation.
        BufferImpl::UboRingOnPresent();
        BufferImpl::UnpackRingOnPresent();
        BufferImpl::UploadRingOnPresent();
        BufferImpl::TrimBufferPool();

    }
} // namespace MobileGL::MG_Backend::DirectGLES
