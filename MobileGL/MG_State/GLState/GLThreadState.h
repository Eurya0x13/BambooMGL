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
        MobileGL::Uint64 uniformBindings = 0;

        static constexpr MobileGL::Uint64 AllUniformBindings = ~MobileGL::Uint64{0};

        void NoteUniformBinding(MobileGL::Uint index) {
            uniformBindings |= index < 64 ? MobileGL::Uint64{1} << index : AllUniformBindings;
        }

        bool UniformBindingChanged(MobileGL::Uint index) const {
            return uniformBindings == AllUniformBindings ||
                   (index < 64 && (uniformBindings & (MobileGL::Uint64{1} << index)));
        }

        bool Any() const { return vertices || indices || uniformBindings; }
    };

    struct State {
        BindingChanges bindingChanges;
        // Optional diagnostics for a scoped test or profiler.
        MobileGL::Uint64* incrementalDrawCount = nullptr;
        MobileGL::Uint64 commandEpoch = 1;
        bool nativeBindingsReady = false;
        bool canRememberBindings = false;
        using NativeDraw = bool (*)(State&, GLenum, GLsizei, GLenum, const void*, GLint, GLsizei);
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

    [[gnu::visibility("hidden")]] inline constinit std::atomic<const void*> g_singleGLThread{nullptr};
    [[gnu::visibility("hidden")]] inline constinit std::atomic<GLThreadState*> g_singleGLThreadState{nullptr};

    void CacheSingleGLThread();
    void ReleaseSingleGLThread();

    inline const void* GLThreadToken() {
#if defined(__ANDROID__) && defined(__aarch64__)
        return __builtin_thread_pointer();
#else
        return &g_glThreadState;
#endif
    }

    inline GLThreadState* PublishedGLThreadState() {
        if (g_singleGLThread.load(std::memory_order_acquire) != GLThreadToken()) return nullptr;
        // Only this thread can unregister its binding. While it is executing, any
        // publication is either for its own state or empty if another thread binds.
        return g_singleGLThreadState.load(std::memory_order_relaxed);
    }

#if defined(__ANDROID__) && defined(__aarch64__)
    [[gnu::visibility("hidden"), gnu::noinline, gnu::cold]] GLThreadState& ResolveGLThreadState();

    inline GLThreadState* SingleGLThreadState() {
        return PublishedGLThreadState();
    }
#else
    inline GLThreadState* SingleGLThreadState() {
        return nullptr;
    }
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
