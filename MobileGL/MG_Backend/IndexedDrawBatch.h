// BambooMGL - MobileGL/MG_Backend/IndexedDrawBatch.h
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once

#include <Includes.h>
#include <mutex>

namespace BambooMGL_Backend::IndexedDrawBatch {
#if MOBILEGL_HAS_DIRECT_GLES && !MOBILEGL_PIPE_VERIFY
    inline bool enabled = true;

    struct State {
        MobileGL::Uint64 commandEpoch = 1;
        bool reuseBindings = false;
        bool nativeBindingsReady = false;
        bool canRememberBindings = false;
#if !MOBILEGL_HAS_DIRECT_VULKAN
        using NativeDraw = bool (*)(void*, GLenum, GLsizei, GLenum, const void*, GLint);
        std::recursive_mutex* commandMutex = nullptr;
        NativeDraw tryNativeDraw = nullptr;
        void* nativeDrawState = nullptr;
        bool deferredApplierResync = false;
#endif
    };
    inline thread_local State indexedDraw;

#if !MOBILEGL_HAS_DIRECT_VULKAN
    // EGL command mutex guards the process-wide owner. The TLS token is never dereferenced.
    inline const void* commandOwner = nullptr;
    inline const void* CurrentCommandThread() {
        return &indexedDraw;
    }

    inline bool TryDraw(GLenum mode, GLsizei count, GLenum type, const void* indices, GLint baseVertex) {
        auto& batch = indexedDraw;
        return mode <= GL_TRIANGLE_FAN && count > 0 && batch.nativeBindingsReady && batch.tryNativeDraw &&
               batch.tryNativeDraw(batch.nativeDrawState, mode, count, type, indices, baseVertex);
    }
#endif

    inline void Invalidate() {
        if (!enabled) return;
        ++indexedDraw.commandEpoch;
        indexedDraw.reuseBindings = false;
        indexedDraw.nativeBindingsReady = false;
        indexedDraw.canRememberBindings = false;
#if !MOBILEGL_HAS_DIRECT_VULKAN
        commandOwner = nullptr;
        indexedDraw.tryNativeDraw = nullptr;
#endif
    }
#else
    inline void Invalidate() {}
#endif
} // namespace BambooMGL_Backend::IndexedDrawBatch
