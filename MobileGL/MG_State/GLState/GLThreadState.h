// BambooMGL - MobileGL/MG_State/GLState/GLThreadState.h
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

namespace MobileGL::MG_State::GLState {
    class GLContext;
} // namespace MobileGL::MG_State::GLState

namespace BambooMGL_Backend::IndexedDrawBatch {
    struct BindingChanges {
        MobileGL::Uint64 vertexArray = 0;
        MobileGL::Uint32 vertices = 0;
        bool indices = false;
        bool uniforms = false;

        bool Any() const { return vertices || indices || uniforms; }
    };

    struct State {
        BindingChanges bindingChanges;
        // Optional diagnostics for a scoped test or profiler.
        MobileGL::Uint64* incrementalDrawCount = nullptr;
        MobileGL::Uint64 commandEpoch = 1;
        bool nativeBindingsReady = false;
        bool canRememberBindings = false;
        using NativeDraw = bool (*)(State&, GLenum, GLsizei, GLenum, const void*, GLint);
        std::recursive_mutex* commandMutex = nullptr;
        NativeDraw tryNativeDraw = nullptr;
        void* nativeDrawState = nullptr;
    };
} // namespace BambooMGL_Backend::IndexedDrawBatch

namespace MobileGL::MG_State {
    struct GLThreadState {
        GLState::GLContext* context = nullptr;
        BambooMGL_Backend::IndexedDrawBatch::State indexedDraw;
        void* directGLES = nullptr;
    };

#if defined(__GNUC__)
    [[gnu::visibility("hidden")]]
#endif
    extern constinit thread_local GLThreadState g_glThreadState;

#if defined(__ANDROID__) && defined(__aarch64__)
    [[gnu::visibility("hidden")]] inline constinit std::atomic<const void*> g_singleGLThread{nullptr};
    [[gnu::visibility("hidden")]] inline constinit GLThreadState* g_singleGLThreadState = nullptr;

    // EGL's operation lock guards creation and initial publication. Once the
    // address is published it is immutable and can only be read by its owner.
    inline Bool g_singleGLThreadDisabled = false;
    inline Bool g_createdGLContext = false;

    [[gnu::visibility("hidden"), gnu::noinline, gnu::cold]] GLThreadState& ResolveGLThreadState();

    inline GLThreadState* SingleGLThreadState() {
        return g_singleGLThread.load(std::memory_order_acquire) == __builtin_thread_pointer() ? g_singleGLThreadState
                                                                                              : nullptr;
    }

    inline void NoteGLContextCreated() {
        if (g_createdGLContext) {
            g_singleGLThreadDisabled = true;
            g_singleGLThread.store(nullptr, std::memory_order_release);
        }
        g_createdGLContext = true;
    }

    inline void CacheSingleGLThread() {
        if (g_singleGLThreadDisabled || g_singleGLThreadState) return;
        g_singleGLThreadState = &g_glThreadState;
        g_singleGLThread.store(__builtin_thread_pointer(), std::memory_order_release);
    }

    inline void ReleaseSingleGLThread() {
        // Revoke access before the owner's TLS storage can be reclaimed.
        const void* owner = __builtin_thread_pointer();
        g_singleGLThread.compare_exchange_strong(owner, nullptr, std::memory_order_acq_rel);
    }
#else
    inline GLThreadState* SingleGLThreadState() {
        return nullptr;
    }
    inline void NoteGLContextCreated() {}
    inline void CacheSingleGLThread() {}
    inline void ReleaseSingleGLThread() {}
#endif

    inline GLThreadState& CurrentGLThreadState() {
#if defined(__ANDROID__) && defined(__aarch64__)
        if (auto* state = SingleGLThreadState()) return *state;
        return ResolveGLThreadState();
#else
        return g_glThreadState;
#endif
    }
} // namespace MobileGL::MG_State
