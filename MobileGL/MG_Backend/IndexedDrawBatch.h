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
    inline bool enabled = true;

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
#if defined(__GNUC__)
    [[gnu::visibility("hidden")]]
#endif
    inline constinit thread_local State indexedDraw;

    // EGL command mutex guards the process-wide owner. The TLS token is never dereferenced.
    inline const void* commandOwner = nullptr;
    inline const void* CurrentCommandThread() {
        return &indexedDraw;
    }

    inline bool TryDraw(State& batch, GLenum mode, GLsizei count, GLenum type, const void* indices, GLint baseVertex) {
        return mode <= GL_TRIANGLE_FAN && count > 0 && batch.nativeBindingsReady && batch.tryNativeDraw &&
               batch.tryNativeDraw(batch, mode, count, type, indices, baseVertex);
    }

    inline void Invalidate() {
        if (!enabled) return;
        auto& batch = indexedDraw;
        ++batch.commandEpoch;
        batch.bindingChanges = {};
        batch.nativeBindingsReady = false;
        batch.canRememberBindings = false;
        commandOwner = nullptr;
        batch.tryNativeDraw = nullptr;
    }
    inline void NoteVertexArrayBindings(MobileGL::Uint64 vao, MobileGL::Uint32 vertices, bool indices) {
        auto& batch = indexedDraw;
        if (!batch.nativeBindingsReady) return;
        auto& changes = batch.bindingChanges;
        if (changes.vertexArray && changes.vertexArray != vao) {
            Invalidate();
            return;
        }
        changes.vertexArray = vao;
        changes.vertices |= vertices;
        changes.indices |= indices;
    }

    inline void NoteUniformBinding() {
        auto& batch = indexedDraw;
        if (batch.nativeBindingsReady) batch.bindingChanges.uniforms = true;
    }
} // namespace BambooMGL_Backend::IndexedDrawBatch
