// BambooMGL - MobileGL/MG_Backend/IndexedDrawBatch.h
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once

#include <Includes.h>

namespace MobileGL::MG_State::GLState {
    class ProgramObject;
    class VertexArrayObject;
} // namespace MobileGL::MG_State::GLState

namespace BambooMGL_Backend::IndexedDrawBatch {
#if MOBILEGL_HAS_DIRECT_GLES && !MOBILEGL_PIPE_VERIFY
    inline bool enabled = true;

    // Exported GL and EGL commands outside the batch invalidate the previous draw.
    inline thread_local MobileGL::Uint64 commandEpoch = 1;
    inline thread_local bool reuseBindings = false;
    inline thread_local bool nativeBindingsReady = false;
    inline thread_local bool canRememberBindings = false;

#if !MOBILEGL_HAS_DIRECT_VULKAN
    using NativeDraw = bool (*)(const MobileGL::MG_State::GLState::ProgramObject&,
                                const MobileGL::MG_State::GLState::VertexArrayObject&, GLenum, GLsizei, GLenum,
                                const void*, GLint);
    inline thread_local NativeDraw tryNativeDraw = nullptr;
    inline thread_local bool deferredApplierResync = false;
#endif

    inline void Invalidate() {
        if (!enabled) return;
        ++commandEpoch;
        reuseBindings = false;
        nativeBindingsReady = false;
        canRememberBindings = false;
    }
#else
    inline void Invalidate() {}
#endif
} // namespace BambooMGL_Backend::IndexedDrawBatch
