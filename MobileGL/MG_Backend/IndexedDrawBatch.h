// BambooMGL - MobileGL/MG_Backend/IndexedDrawBatch.h
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once

#include <MG_State/GLState/GLThreadState.h>

namespace BambooMGL_Backend::IndexedDrawBatch {
    inline bool enabled = true;

    inline State& Current() {
        return MobileGL::MG_State::CurrentGLThreadState().indexedDraw;
    }

    // EGL's command mutex guards the process-wide batch owner.
    inline const void* commandOwner = nullptr;

    inline bool TryDraw(State& batch, GLenum mode, GLsizei count, GLenum type, const void* indices, GLint baseVertex,
                        GLsizei instanceCount = 1) {
        return mode <= GL_TRIANGLE_FAN && count > 0 && instanceCount > 0 && batch.nativeBindingsReady &&
               batch.tryNativeDraw && batch.tryNativeDraw(batch, mode, count, type, indices, baseVertex, instanceCount);
    }

    inline void Invalidate(State& batch) {
        if (!enabled) return;
        ++batch.commandEpoch;
        batch.bindingChanges = {};
        batch.nativeBindingsReady = false;
        batch.canRememberBindings = false;
        commandOwner = nullptr;
        batch.tryNativeDraw = nullptr;
    }
    inline void Invalidate() {
        Invalidate(Current());
    }
    inline void NoteVertexArrayBindings(MobileGL::Uint64 vao, MobileGL::Uint32 vertices, bool indices) {
        auto& batch = Current();
        if (!batch.nativeBindingsReady) return;
        auto& changes = batch.bindingChanges;
        if (changes.vertexArray && changes.vertexArray != vao) {
            Invalidate(batch);
            return;
        }
        changes.vertexArray = vao;
        changes.vertices |= vertices;
        changes.indices |= indices;
    }

    inline void NoteUniformBinding(MobileGL::Uint index) {
        auto& batch = Current();
        if (batch.nativeBindingsReady) batch.bindingChanges.NoteUniformBinding(index);
    }
} // namespace BambooMGL_Backend::IndexedDrawBatch
