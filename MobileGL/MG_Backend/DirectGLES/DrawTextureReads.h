// MobileGL - MobileGL/MG_Backend/DirectGLES/DrawTextureReads.h
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace MobileGL::MG_Backend::DirectGLES::TextureImpl {
    // Tracks sampled storage that cannot be updated asynchronously within the current FBO batch.
    class DrawTextureReads {
    public:
        void BindFramebuffer(std::uint32_t framebuffer) {
            if (m_drawFramebuffer == framebuffer) return;
            m_drawFramebuffer = framebuffer;
            EndBatch();
        }

        void DeleteFramebuffer(std::uint32_t framebuffer) {
            if (framebuffer == m_drawFramebuffer) BindFramebuffer(0);
        }

        void EndBatch() {
            m_recordedSamplers = false;
            m_reads.clear();
        }

        bool NeedsSamplerWalk(std::uint64_t context, std::uint64_t views) const {
            return m_drawFramebuffer != 0 && (!m_recordedSamplers || context != m_context || views != m_views);
        }

        void RecordSamplerWalk(std::uint64_t context, std::uint64_t views) {
            m_recordedSamplers = true;
            m_context = context;
            m_views = views;
        }

        void NoteRead(std::uint64_t lifetime) {
            if (!WasRead(lifetime)) m_reads.push_back(lifetime);
        }

        bool WasRead(std::uint64_t lifetime) const {
            return m_drawFramebuffer != 0 && std::ranges::find(m_reads, lifetime) != m_reads.end();
        }

    private:
        std::uint32_t m_drawFramebuffer = 0;
        bool m_recordedSamplers = false;
        std::uint64_t m_context = 0;
        std::uint64_t m_views = 0;
        std::vector<std::uint64_t> m_reads;
    };
} // namespace MobileGL::MG_Backend::DirectGLES::TextureImpl
