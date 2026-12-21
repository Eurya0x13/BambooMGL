// BambooMGL - MobileGL/MG_State/GLState/PrimitiveCount.h
// Copyright (c) 2026 eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once
#include <Includes.h>

namespace MobileGL::MG_State::GLState {
    // Primitives a draw of `count` vertices in `mode` assembles (0 for
    // incomplete primitives). Used for the CPU-side transform feedback
    // primitive accounting.
    inline Uint64 CountPrimitivesForDraw(GLenum mode, Uint32 count) {
        if (count == 0) return 0;
        switch (mode) {
        case GL_POINTS:
            return static_cast<Uint64>(count);
        case GL_LINES:
            return static_cast<Uint64>(count / 2);
        case GL_LINE_STRIP:
            return count >= 2 ? static_cast<Uint64>(count - 1) : 0;
        case GL_LINE_LOOP:
            return count >= 2 ? static_cast<Uint64>(count) : 0;
        case GL_TRIANGLES:
            return static_cast<Uint64>(count / 3);
        case GL_TRIANGLE_STRIP:
        case GL_TRIANGLE_FAN:
            return count >= 3 ? static_cast<Uint64>(count - 2) : 0;
        // Adjacency vertices provide context and are not emitted.
        case GL_LINES_ADJACENCY:
            return static_cast<Uint64>(count / 4);
        case GL_LINE_STRIP_ADJACENCY:
            return count >= 4 ? static_cast<Uint64>(count - 3) : 0;
        case GL_TRIANGLES_ADJACENCY:
            return static_cast<Uint64>(count / 6);
        case GL_TRIANGLE_STRIP_ADJACENCY:
            return count >= 6 ? static_cast<Uint64>((count - 4) / 2) : 0;
        // The tessellator determines the output count for patches.
        default:
            return 0;
        }
    }
} // namespace MobileGL::MG_State::GLState
