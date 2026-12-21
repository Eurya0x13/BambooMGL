// BambooMGL - MobileGL/MG_IntegrationTest/Harness/BufferReadProbe.h
// Copyright (c) 2026 eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once
#include <MG_Backend/DirectGLES/ManagersInternal.h>
#include <MG_State/GLState/Core.h>

namespace MGITest {
    // Observe reads during one synchronous draw. Restore the driver even
    // when a test assertion exits the scope early.
    class BufferReadProbe {
    public:
        GLsizeiptr bytes = 0;
        GLintptr lastOffset = 0;
        unsigned calls = 0;

#if defined(__ANDROID__)
        // The device runner links only the public shared-library API.
        bool ObservesShadow(GLuint) const { return false; }
#else
    private:
        using Map = decltype(MobileGL::MG_Backend::DirectGLES::g_GLESFuncs.glMapBufferRange);
        inline static BufferReadProbe* current = nullptr;
        Map original = nullptr;

    public:
        BufferReadProbe() {
            auto& map = MobileGL::MG_Backend::DirectGLES::g_GLESFuncs.glMapBufferRange;
            if (!map || current) return;
            original = map;
            current = this;
            map = [](GLenum target, GLintptr at, GLsizeiptr size, GLbitfield access) {
                if (access & GL_MAP_READ_BIT) {
                    ++current->calls;
                    current->bytes += size;
                    current->lastOffset = at;
                }
                return current->original(target, at, size, access);
            };
        }

        BufferReadProbe(const BufferReadProbe&) = delete;
        BufferReadProbe& operator=(const BufferReadProbe&) = delete;

        ~BufferReadProbe() {
            if (!original) return;
            MobileGL::MG_Backend::DirectGLES::g_GLESFuncs.glMapBufferRange = original;
            current = nullptr;
        }

        bool ObservesShadow(GLuint id) const {
            if (!original) return false;
            const auto& buffer = MobileGL::MG_State::pGLContext->GetBufferObject(id);
            return buffer && !buffer->IsBackendPersistentMapped();
        }
#endif
    };
} // namespace MGITest
