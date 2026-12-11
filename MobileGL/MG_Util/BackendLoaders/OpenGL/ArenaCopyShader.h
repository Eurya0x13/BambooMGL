// MobileGL - MobileGL/MG_Util/BackendLoaders/OpenGL/ArenaCopyShader.h
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once
#include "Loader.h"

namespace BambooMGL_Util::ArenaCopy {
    inline constexpr GLbitfield kArenaCopyBarrier = GL_VERTEX_ATTRIB_ARRAY_BARRIER_BIT | GL_ELEMENT_ARRAY_BARRIER_BIT |
                                                    GL_UNIFORM_BARRIER_BIT | GL_SHADER_STORAGE_BARRIER_BIT |
                                                    GL_COMMAND_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT |
                                                    GL_TEXTURE_FETCH_BARRIER_BIT | GL_PIXEL_BUFFER_BARRIER_BIT |
                                                    GL_TRANSFORM_FEEDBACK_BARRIER_BIT | GL_ATOMIC_COUNTER_BARRIER_BIT;
    inline constexpr char kArenaCopyShader[] = R"(#version 310 es
precision highp int;
layout(local_size_x = 64) in;
layout(std430, binding = 0) readonly buffer Source { uint sourceWords[]; };
layout(std430, binding = 1) coherent buffer Destination { uint destinationWords[]; };
layout(location = 0) uniform uvec4 copyWords;
layout(location = 1) uniform uint tailMask;
void main() {
    uint i = gl_GlobalInvocationID.x;
    if (i >= copyWords.z) return;
    uint src = sourceWords[copyWords.x + i];
    uint dst = copyWords.y + i;
    uint mask = i == 0u ? copyWords.w : 0xffffffffu;
    if (i + 1u == copyWords.z) mask &= tailMask;
    if (mask == 0xffffffffu) {
        destinationWords[dst] = src;
    } else {
        atomicAnd(destinationWords[dst], ~mask);
        atomicOr(destinationWords[dst], src & mask);
    }
}
)";

} // namespace BambooMGL_Util::ArenaCopy
