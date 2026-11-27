// MobileGL - MobileGL/MG_Backend/DirectGLES/DirectGLESPackedUpload.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "ManagersInternal.h"
#include "DirectGLESInternal.h"
#include <MG_Util/Texture/PackedTextureUpload.h>

namespace MobileGL::MG_Backend::DirectGLES::TextureImpl {
    namespace {
        using MG_Util::PackedTextureUpload::Batch;
        using MG_Util::PackedTextureUpload::MaxRegions;
        using MG_Util::PackedTextureUpload::PageSide;

        static_assert(TempTextureUnit == 0); // The sampler uniform defaults to unit zero.
        static_assert(MaxRegions == 32);     // Two ivec4 descriptors per region.

        GLuint BuildPackedCopyProgram() {
            const char* vertex = R"GLSL(#version 300 es
precision highp float;
precision highp int;
uniform vec2 uNdcScale;
uniform ivec4 uRegions[64];
flat out ivec2 vSourceOffset;
void main() {
    int entry = ((gl_VertexID >> 2) + gl_InstanceID) * 2;
    ivec4 rect = uRegions[entry];
    vSourceOffset = uRegions[entry + 1].xy;
    vec2 corner = vec2(gl_VertexID & 1, (gl_VertexID >> 1) & 1);
    vec2 position = vec2(rect.xy) + corner * vec2(rect.zw);
    gl_Position = vec4(position * uNdcScale - 1.0, 0.0, 1.0);
}
)GLSL";
            const char* fragment = R"GLSL(#version 300 es
precision highp float;
precision highp int;
uniform highp sampler2D uSource;
flat in ivec2 vSourceOffset;
layout(location = 0) out vec4 color;
void main() {
    color = texelFetch(uSource, ivec2(gl_FragCoord.xy) + vSourceOffset, 0);
}
)GLSL";
            const GLuint vs = g_GLESFuncs.glCreateShader(GL_VERTEX_SHADER);
            const GLuint fs = g_GLESFuncs.glCreateShader(GL_FRAGMENT_SHADER);
            GLuint program = 0;
            GLint linked = GL_FALSE;
            if (vs != 0 && fs != 0) {
                g_GLESFuncs.glShaderSource(vs, 1, &vertex, nullptr);
                g_GLESFuncs.glShaderSource(fs, 1, &fragment, nullptr);
                g_GLESFuncs.glCompileShader(vs);
                g_GLESFuncs.glCompileShader(fs);
                program = g_GLESFuncs.glCreateProgram();
                if (program != 0) {
                    g_GLESFuncs.glAttachShader(program, vs);
                    g_GLESFuncs.glAttachShader(program, fs);
                    g_GLESFuncs.glLinkProgram(program);
                    g_GLESFuncs.glGetProgramiv(program, GL_LINK_STATUS, &linked);
                }
            }
            if (vs != 0) g_GLESFuncs.glDeleteShader(vs);
            if (fs != 0) g_GLESFuncs.glDeleteShader(fs);
            if (linked == GL_TRUE) return program;
            if (program != 0) {
                char message[384]{};
                g_GLESFuncs.glGetProgramInfoLog(program, sizeof(message), nullptr, message);
                MGLOG_W_ONCE("Packed texture upload shader link failed: %s", message);
                g_GLESFuncs.glDeleteProgram(program);
            }
            return 0;
        }

        struct PackedCopyProgram {
            GLuint id = 0;
            GLuint vao = 0;
            GLuint framebuffer = 0;
            GLint scale = -1;
            GLint regions = -1;
            GLint maxViewport[2]{};
            GLsizei viewportWidth = 0;
            GLsizei viewportHeight = 0;
            SizeT regionCount = 0;
            std::array<GLint, MaxRegions * 8> regionData;
            bool failed = false;

            bool Initialize() {
                if (failed) return false;
                if (id != 0) return true;

                id = BuildPackedCopyProgram();
                if (id != 0) {
                    scale = g_GLESFuncs.glGetUniformLocation(id, "uNdcScale");
                    regions = g_GLESFuncs.glGetUniformLocation(id, "uRegions[0]");
                    g_GLESFuncs.glGenVertexArrays(1, &vao);
                    g_GLESFuncs.glGenFramebuffers(1, &framebuffer);
                    g_GLESFuncs.glGetIntegerv(GL_MAX_VIEWPORT_DIMS, maxViewport);
                }
                const GLenum error = g_GLESFuncs.glGetError();
                if (id != 0 && vao != 0 && framebuffer != 0 && scale >= 0 && regions >= 0 && error == GL_NO_ERROR) {
                    return true;
                }

                if (id != 0) g_GLESFuncs.glDeleteProgram(id);
                if (vao != 0) g_GLESFuncs.glDeleteVertexArrays(1, &vao);
                if (framebuffer != 0) g_GLESFuncs.glDeleteFramebuffers(1, &framebuffer);
                id = 0;
                vao = 0;
                framebuffer = 0;
                failed = true;
                return false;
            }
        };

        struct PackedUploadPage {
            GLuint texture = 0;
            Uint64 context = 0;
            Uint64 retireSerial = 0;
        };

        struct PackedUploadPool final : PerNativeContextBase {
            std::mutex mutex;
            std::array<PackedUploadPage, 4> pages;
            std::unordered_map<Uint64, PackedCopyProgram> programs;
            Vector<GLuint> retiredPrograms;
            Uint64 shareGroup = 0;

            void ForgetContext(Uint64 context) override {
                const std::lock_guard<std::mutex> lock(mutex);
                for (auto& page : pages) {
                    if (page.context == context) page.context = 0;
                }
                const auto entry = programs.find(context);
                if (entry == programs.end()) return;
                // The VAO and FBO die with their context. Delete the shared program in a surviving context.
                if (entry->second.id != 0) retiredPrograms.push_back(entry->second.id);
                programs.erase(entry);
            }

            void UseShareGroup(Uint64 serial) {
                if (shareGroup != serial) {
                    pages = {};
                    programs.clear();
                    retiredPrograms.clear();
                    shareGroup = serial;
                }
                for (const GLuint program : retiredPrograms)
                    g_GLESFuncs.glDeleteProgram(program);
                retiredPrograms.clear();
            }

            PackedUploadPage* FindIdle(Uint64 context) {
                const Uint64 completed = CompletedFrameSerial();
                PackedUploadPage* vacant = nullptr;
                for (auto& page : pages) {
                    if (page.context == context && page.retireSerial <= completed) return &page;
                    if (page.context == 0 && vacant == nullptr) vacant = &page;
                }
                return vacant;
            }
        };

        bool HasGles32() {
            const auto& version = g_GLESCapabilities.GLESVersion;
            return version.Major > 3 || (version.Major == 3 && version.Minor >= 2);
        }

        bool HasIndexedBlend() {
            return HasGles32() && g_GLESFuncs.glIsEnabledi && g_GLESFuncs.glDisablei && g_GLESFuncs.glEnablei;
        }

        bool DriverAllowsPackedCopy(const RenderStateParameters* renderState, GLint& program) {
            // Uploads can run from non-draw commands. Only the native context knows which captures
            // and queries have already begun. The copy must not contribute vertices or samples.
            if (!g_GLESFuncs.glGetQueryiv) return false;
            GLboolean transformFeedbackActive = GL_FALSE;
            g_GLESFuncs.glGetBooleanv(GL_TRANSFORM_FEEDBACK_ACTIVE, &transformFeedbackActive);
            if (transformFeedbackActive) return false;
            GLint occlusion = 0;
            g_GLESFuncs.glGetQueryiv(GL_ANY_SAMPLES_PASSED, GL_CURRENT_QUERY, &occlusion);
            if (occlusion == 0) {
                g_GLESFuncs.glGetQueryiv(GL_ANY_SAMPLES_PASSED_CONSERVATIVE, GL_CURRENT_QUERY, &occlusion);
            }
            GLint primitives = 0;
            if (HasGles32()) g_GLESFuncs.glGetQueryiv(GL_PRIMITIVES_GENERATED, GL_CURRENT_QUERY, &primitives);
            if (g_GLESFuncs.glGetError() != GL_NO_ERROR || occlusion != 0 || primitives != 0) return false;

            if (g_GLESCapabilities.SupportsPolygonMode) {
                if (renderState) {
                    if (renderState->PolygonModeFront != GL_FILL) return false;
                } else {
                    GLint polygon[2]{GL_FILL, GL_FILL};
                    g_GLESFuncs.glGetIntegerv(GL_POLYGON_MODE, polygon);
                    const GLenum error = g_GLESFuncs.glGetError();
                    if ((error != GL_NO_ERROR && error != GL_INVALID_ENUM) || polygon[0] != GL_FILL ||
                        polygon[1] != GL_FILL) {
                        return false;
                    }
                }
            }
            if (renderState) {
                if (renderState->ColorLogicOpEnabled) return false;
            } else if (g_GLESFuncs.glLogicOp) {
                if (g_GLESFuncs.glIsEnabled(GL_COLOR_LOGIC_OP)) return false;
                const GLenum error = g_GLESFuncs.glGetError();
                if (error != GL_NO_ERROR && error != GL_INVALID_ENUM) return false;
            }
            // A global blend toggle would overwrite the other draw buffers' indexed state.
            if (g_GLESCapabilities.SupportsIndexedColorMask && !HasIndexedBlend()) return false;

            g_GLESFuncs.glGetIntegerv(GL_CURRENT_PROGRAM, &program);
            if (program != 0 && static_cast<GLuint>(program) != PrgramImpl::g_lastUsedBackendProgramId) {
                // Switching away from a retired program can destroy it before the restore.
                GLint pendingDelete = GL_FALSE;
                GLint linked = GL_FALSE;
                g_GLESFuncs.glGetProgramiv(static_cast<GLuint>(program), GL_DELETE_STATUS, &pendingDelete);
                g_GLESFuncs.glGetProgramiv(static_cast<GLuint>(program), GL_LINK_STATUS, &linked);
                if (pendingDelete || !linked) return false;
            }
            return g_GLESFuncs.glGetError() == GL_NO_ERROR;
        }

        class ScopedPackedRectState {
        public:
            ScopedPackedRectState(GLuint program, GLuint vao, GLsizei width, GLsizei height, GLint previousProgram,
                                  const RenderStateParameters* renderState, const IntVec4& viewport)
                : m_program(previousProgram), m_vao(VertexArrayImpl::PackedCopyBoundVAO()),
                  m_indexedBlend(HasIndexedBlend()) {
                if (renderState) {
                    m_viewport[0] = viewport.x();
                    m_viewport[1] = viewport.y();
                    m_viewport[2] = viewport.z();
                    m_viewport[3] = viewport.w();
                    const auto& mask = renderState->ColorMasks[0];
                    m_colorMask[0] = mask.x();
                    m_colorMask[1] = mask.y();
                    m_colorMask[2] = mask.z();
                    m_colorMask[3] = mask.w() && !(RenderStateImpl::g_syncedColorMaskAlphaWidenMask & 1u);
                } else {
                    g_GLESFuncs.glGetIntegerv(GL_VIEWPORT, m_viewport);
                    if (m_indexedBlend && g_GLESFuncs.glGetBooleani_v) {
                        g_GLESFuncs.glGetBooleani_v(GL_COLOR_WRITEMASK, 0, m_colorMask);
                    } else {
                        g_GLESFuncs.glGetBooleanv(GL_COLOR_WRITEMASK, m_colorMask);
                    }
                }
                m_restoreColorMask = !m_colorMask[0] || !m_colorMask[1] || !m_colorMask[2] || !m_colorMask[3];
                if (m_restoreColorMask) SetColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

                // A single-sample color attachment bypasses depth, stencil, and sample coverage.
                const auto disable = [this, renderState](GLenum cap, bool enabled) {
                    if (renderState ? enabled : g_GLESFuncs.glIsEnabled(cap) != GL_FALSE) {
                        g_GLESFuncs.glDisable(cap);
                        m_disabled[m_disabledCount++] = cap;
                    }
                };
                disable(GL_SCISSOR_TEST, renderState && (renderState->ScissorTestEnabledMask & 1u));
                disable(GL_CULL_FACE, renderState && renderState->CullFaceEnabled);
                disable(GL_RASTERIZER_DISCARD, renderState && renderState->RasterizerDiscardEnabled);
                disable(GL_DITHER, renderState && renderState->DitherEnabled);
                if (g_GLESCapabilities.SupportsClipDistance && !g_GLESCapabilities.EmulatesClipDistance) {
                    for (GLint clip = 0; clip < std::min(g_GLESCapabilities.MaxClipDistances, 8); ++clip) {
                        disable(GL_CLIP_DISTANCE0 + clip,
                                renderState && (renderState->ClipDistanceEnabledMask & (1u << clip)));
                    }
                }
                if (g_GLESCapabilities.SupportsClipControl) {
                    if (renderState) {
                        m_clipOrigin = renderState->ClipOrigin;
                        m_clipDepth = renderState->ClipDepthMode;
                    } else {
                        g_GLESFuncs.glGetIntegerv(GL_CLIP_ORIGIN, &m_clipOrigin);
                        g_GLESFuncs.glGetIntegerv(GL_CLIP_DEPTH_MODE, &m_clipDepth);
                    }
                    m_restoreClip = m_clipOrigin != GL_LOWER_LEFT || m_clipDepth != GL_NEGATIVE_ONE_TO_ONE;
                    if (m_restoreClip) g_GLESFuncs.glClipControlEXT(GL_LOWER_LEFT, GL_NEGATIVE_ONE_TO_ONE);
                }
                if (renderState) {
                    m_restoreBlend = renderState->BlendStates[0].Enabled;
                } else {
                    m_restoreBlend =
                        m_indexedBlend ? g_GLESFuncs.glIsEnabledi(GL_BLEND, 0) : g_GLESFuncs.glIsEnabled(GL_BLEND);
                }
                if (m_restoreBlend) {
                    if (m_indexedBlend)
                        g_GLESFuncs.glDisablei(GL_BLEND, 0);
                    else
                        g_GLESFuncs.glDisable(GL_BLEND);
                }

                g_GLESFuncs.glUseProgram(program);
                g_GLESFuncs.glBindVertexArray(vao);
                m_restoreViewport =
                    m_viewport[0] != 0 || m_viewport[1] != 0 || m_viewport[2] != width || m_viewport[3] != height;
                if (m_restoreViewport) g_GLESFuncs.glViewport(0, 0, width, height);
            }

            ~ScopedPackedRectState() {
                if (m_restoreViewport)
                    g_GLESFuncs.glViewport(m_viewport[0], m_viewport[1], m_viewport[2], m_viewport[3]);
                g_GLESFuncs.glBindVertexArray(m_vao);
                g_GLESFuncs.glUseProgram(static_cast<GLuint>(m_program));
                if (m_restoreBlend) {
                    if (m_indexedBlend)
                        g_GLESFuncs.glEnablei(GL_BLEND, 0);
                    else
                        g_GLESFuncs.glEnable(GL_BLEND);
                }
                if (m_restoreClip) {
                    g_GLESFuncs.glClipControlEXT(static_cast<GLenum>(m_clipOrigin), static_cast<GLenum>(m_clipDepth));
                }
                for (SizeT i = 0; i < m_disabledCount; ++i) {
                    g_GLESFuncs.glEnable(m_disabled[i]);
                }
                if (m_restoreColorMask) SetColorMask(m_colorMask[0], m_colorMask[1], m_colorMask[2], m_colorMask[3]);
            }

            ScopedPackedRectState(const ScopedPackedRectState&) = delete;
            ScopedPackedRectState& operator=(const ScopedPackedRectState&) = delete;

        private:
            static void SetColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a) {
                if (g_GLESFuncs.glColorMaski)
                    g_GLESFuncs.glColorMaski(0, r, g, b, a);
                else if (g_GLESFuncs.glColorMaskiOES)
                    g_GLESFuncs.glColorMaskiOES(0, r, g, b, a);
                else if (g_GLESFuncs.glColorMaskiEXT)
                    g_GLESFuncs.glColorMaskiEXT(0, r, g, b, a);
                else
                    g_GLESFuncs.glColorMask(r, g, b, a);
            }

            const GLint m_program;
            const GLuint m_vao;
            const bool m_indexedBlend;
            GLint m_viewport[4]{};
            GLint m_clipOrigin = GL_LOWER_LEFT;
            GLint m_clipDepth = GL_NEGATIVE_ONE_TO_ONE;
            GLboolean m_colorMask[4]{};
            std::array<GLenum, 12> m_disabled;
            SizeT m_disabledCount = 0;
            bool m_restoreClip = false;
            bool m_restoreColorMask = false;
            bool m_restoreBlend = false;
            bool m_restoreViewport = false;
        };

        class ScopedPackedDrawFramebuffer {
        public:
            explicit ScopedPackedDrawFramebuffer(GLuint framebuffer) {
                // Preserve draw-batch read history across the temporary bind and restore.
                g_GLESFuncs.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
            }

            ~ScopedPackedDrawFramebuffer() {
                // A lingering FBO attachment would keep the old atlas alive across a reload.
                if (m_attached) {
                    g_GLESFuncs.glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
                }
                g_GLESFuncs.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_previous);
            }

            ScopedPackedDrawFramebuffer(const ScopedPackedDrawFramebuffer&) = delete;
            ScopedPackedDrawFramebuffer& operator=(const ScopedPackedDrawFramebuffer&) = delete;

            bool AttachMip(GLuint destination, GLint level) {
                // This FBO has a single color slot. Each attach replaces its previous mip.
                g_GLESFuncs.glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                                                   destination, level);
                if (g_GLESFuncs.glGetError() != GL_NO_ERROR) return false;
                m_attached = true;
                return true;
            }

        private:
            const GLuint m_previous = FramebufferImpl::CurrentFramebufferBinding(FramebufferTarget::Draw);
            bool m_attached = false;
        };

        struct PackedCopyRects {
            std::array<GLint, MaxRegions * 8> uniforms;
            GLsizei right = 0;
            GLsizei top = 0;
        };

        void DescribePackedRegions(const Batch& batch, PackedCopyRects& rects) {
            for (SizeT i = 0; i < batch.count; ++i) {
                const auto& region = batch.regions[i];
                const auto& offset = batch.offsets[i];
                rects.right = std::max(rects.right, region.x + region.width);
                rects.top = std::max(rects.top, region.y + region.height);
                auto* data = rects.uniforms.data() + i * 8;
                data[0] = region.x;
                data[1] = region.y;
                data[2] = region.width;
                data[3] = region.height;
                data[4] = offset.x - region.x;
                data[5] = offset.y - region.y;
                data[6] = 0;
                data[7] = 0;
            }
        }

        bool DrawPackedRects(const Batch& batch, GLuint destination, PackedCopyProgram& program,
                             const PackedCopyRects& rects, GLint previousProgram,
                             const RenderStateParameters* renderState, const IntVec4& viewport) {
            const auto& [uniforms, right, top] = rects;
            ScopedPackedDrawFramebuffer framebuffer(program.framebuffer);
            const ScopedPackedRectState state(program.id, program.vao, right, top, previousProgram, renderState,
                                              viewport);

            const bool scaleChanged = right != program.viewportWidth || top != program.viewportHeight;
            const SizeT regionBytes = batch.count * 8 * sizeof(GLint);
            const bool regionsChanged = program.regionCount != batch.count ||
                                        std::memcmp(program.regionData.data(), uniforms.data(), regionBytes) != 0;
            if (scaleChanged) g_GLESFuncs.glUniform2f(program.scale, 2.0f / right, 2.0f / top);
            if (regionsChanged) {
                g_GLESFuncs.glUniform4iv(program.regions, static_cast<GLsizei>(batch.count * 2), uniforms.data());
            }
            if (g_GLESFuncs.glGetError() != GL_NO_ERROR) {
                program.viewportWidth = 0;
                program.regionCount = 0;
                return false;
            }
            program.viewportWidth = right;
            program.viewportHeight = top;
            if (regionsChanged) {
                std::memcpy(program.regionData.data(), uniforms.data(), regionBytes);
                program.regionCount = batch.count;
            }

            for (SizeT first = 0; first < batch.count;) {
                const GLint level = batch.regions[first].level;
                if (!framebuffer.AttachMip(destination, level)) return false;
                SizeT end = first + 1;
                while (end < batch.count && batch.regions[end].level == level)
                    ++end;
                // Each instance covers one dirty rectangle. The first vertex encodes the descriptor base.
                g_GLESFuncs.glDrawArraysInstanced(GL_TRIANGLE_STRIP, static_cast<GLint>(first * 4), 4,
                                                  static_cast<GLsizei>(end - first));
                if (g_GLESFuncs.glGetError() != GL_NO_ERROR) return false;
                first = end;
            }
            return true;
        }

        bool BindPackedUploadPage(PackedUploadPage& page, Uint64 context) {
            if (page.context == context) {
                g_GLESFuncs.glBindTexture(GL_TEXTURE_2D, page.texture);
                return true;
            }

            // These pages are used only for sampling. They are never scratch FBO attachments.
            if (page.texture != 0) g_GLESFuncs.glDeleteTextures(1, &page.texture);
            page = {};
            g_GLESFuncs.glGenTextures(1, &page.texture);
            if (page.texture == 0) return false;
            g_GLESFuncs.glBindTexture(GL_TEXTURE_2D, page.texture);
            g_GLESFuncs.glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, PageSide, PageSide);
            g_GLESFuncs.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            g_GLESFuncs.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            if (g_GLESFuncs.glGetError() != GL_NO_ERROR) {
                g_GLESFuncs.glDeleteTextures(1, &page.texture);
                page = {};
                return false;
            }
            page.context = context;
            return true;
        }
    } // namespace

    PackedUploadResult SubmitPackedUpload(const Batch& batch, GLuint destination, Uint64 directBytes) {
        const Uint64 context = CurrentNativeContextSerial();
        if (context == 0) return PackedUploadResult::Unavailable;
        static PackedUploadPool pool;
        const std::unique_lock<std::mutex> lock(pool.mutex, std::try_to_lock);
        if (!lock.owns_lock()) return PackedUploadResult::Unavailable;
        pool.UseShareGroup(NativeShareGroupSerial());
        auto* page = pool.FindIdle(context);
        if (page == nullptr) return PackedUploadResult::Unavailable;

        DrainDriverErrors("packed texture upload");
        IntVec4 viewport;
        const auto* renderState = RenderStateImpl::PackedCopyRenderState(viewport);
        GLint previousProgram = 0;
        if (!DriverAllowsPackedCopy(renderState, previousProgram)) return PackedUploadResult::Unavailable;
        auto& program = pool.programs[context];
        if (!program.Initialize()) return PackedUploadResult::Unavailable;

        PackedCopyRects rects;
        DescribePackedRegions(batch, rects);
        if (rects.right <= 0 || rects.top <= 0 || rects.right > program.maxViewport[0] ||
            rects.top > program.maxViewport[1]) {
            return PackedUploadResult::Unavailable;
        }
        SizeT offset = 0;
        if (!BufferImpl::TryAllocateMappedUnpackRing(batch.ByteSize(), offset)) {
            return PackedUploadResult::Unavailable;
        }
        if (!BindPackedUploadPage(*page, context)) {
            g_GLESFuncs.glBindTexture(GL_TEXTURE_2D, destination);
            return PackedUploadResult::Rejected;
        }
        auto* mapping = static_cast<Uint8*>(BufferImpl::UnpackRingMappedPtr());
        MG_Util::PackedTextureUpload::WritePage(batch, mapping + offset);
        BufferImpl::BindPixelUnpackBufferId(BufferImpl::UnpackRingBufferId());
        g_GLESFuncs.glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, batch.width, batch.height, GL_RGBA, GL_UNSIGNED_BYTE,
                                    reinterpret_cast<const void*>(static_cast<std::uintptr_t>(offset)));
        BufferImpl::BindPixelUnpackBufferId(0);
        page->retireSerial = CurrentFrameSerial() + 1;
        bool committed = false;
        if (g_GLESFuncs.glGetError() == GL_NO_ERROR) {
            if (MG_Util::PipeStats::Enabled()) {
                MG_Util::PipeStats::AddBytes(MG_Util::PipeStats::ByteClass::StageTexture, batch.ByteSize());
            }
            // In-bounds texelFetch on the immutable RGBA8 page needs no sampler changes.
            committed = DrawPackedRects(batch, destination, program, rects, previousProgram, renderState, viewport);
        }
        // SyncMipmapsToBackend already bound the destination on the temp unit.
        g_GLESFuncs.glBindTexture(GL_TEXTURE_2D, destination);
        if (!committed) return PackedUploadResult::Rejected;

        MGLOG_I_ONCE("Packed texture upload: %zu shader regions, %zu packed bytes, %llu estimated direct-upload bytes",
                     batch.count, batch.ByteSize(), static_cast<unsigned long long>(directBytes));
        return PackedUploadResult::Committed;
    }
} // namespace MobileGL::MG_Backend::DirectGLES::TextureImpl
