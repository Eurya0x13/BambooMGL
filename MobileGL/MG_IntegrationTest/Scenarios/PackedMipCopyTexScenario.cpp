// MobileGL - MobileGL/MG_IntegrationTest/Scenarios/PackedMipCopyTexScenario.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include <MG_Util/Texture/PackedTextureUpload.h>
#include <MG_IntegrationTest/Harness/ScenarioFixture.h>
#include <MG_Backend/DirectGLES/ManagersInternal.h>

#ifdef GLAPI
#undef GLAPI
#endif
#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <GL/glcorearb.h>
#undef GL_GLEXT_PROTOTYPES

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace MGITest {
    namespace {
        namespace GLES = MobileGL::MG_Backend::DirectGLES;
        constexpr int mipCount = 5;
        using Pixels = std::vector<std::uint8_t>;

        struct Patch {
            int x, y, width, height;
        };

        // A measured atlas update. Direct uploads split the first two levels
        // and transfer 37568 bytes.
        constexpr std::array<Patch, 3> atlasPatches{{{112, 96, 32, 16}, {0, 112, 32, 16}, {432, 96, 16, 64}}};

        enum class UploadPath {
            Packed,
            RejectedCopy,
            DirectSplit,
            SoftwareImmediate,
            OversizedLevel,
            RejectedMixedCopy,
            BusyRing,
            ClientStaging,
            NoBufferStorage,
            AdrenoTransient,
            MapFailure,
            MultiPage,
            MaliMultiPage,
            MaliFailedBlit,
            MaliMissingBlit
        };

        constexpr const char* vertexShader = R"(#version 430 core
void main() {
    vec2 positions[3] = vec2[3](vec2(-1.0, -1.0), vec2(3.0, -1.0), vec2(-1.0, 3.0));
    gl_Position = vec4(positions[gl_VertexID], 0.0, 1.0);
}
)";
        constexpr const char* fragmentShader = R"(#version 430 core
uniform sampler2D atlas;
out vec4 color;
void main() {
    color = texelFetch(atlas, ivec2(0, 0), 0);
}
)";

        std::array<GLint, 4> DriverViewport() {
            std::array<GLint, 4> box{};
            GLES::g_GLESFuncs.glGetIntegerv(GL_VIEWPORT, box.data());
            return box;
        }

        GLint DriverInteger(GLenum name) {
            GLint value = 0;
            GLES::g_GLESFuncs.glGetIntegerv(name, &value);
            return value;
        }

        struct NativeHooks {
            explicit NativeHooks(UploadPath path)
                : reject(path == UploadPath::RejectedCopy || path == UploadPath::RejectedMixedCopy ||
                         path == UploadPath::MaliFailedBlit),
                  useBlit(path == UploadPath::ClientStaging || path == UploadPath::MaliMultiPage ||
                          path == UploadPath::MaliFailedBlit),
                  failMapping(path == UploadPath::MapFailure) {
                GLES::g_GLESCapabilities.GLESRendererString =
                    useBlit || path == UploadPath::MaliMissingBlit ? "Mali-G78" : "Test GLES";
                MobileGL::MG_Config::Features.EsprytBatchTextureUploads = path != UploadPath::DirectSplit;
                if (path == UploadPath::DirectSplit) GLES::g_GLESCapabilities.GLESRendererString = "Adreno (TM) 740";
                if (path == UploadPath::SoftwareImmediate) {
                    GLES::g_GLESCapabilities.GLESRendererString = "Software WebRender test";
                    MobileGL::MG_Config::Features.EsprytDisableUnpackRing = false;
                }
                if (path == UploadPath::ClientStaging) {
                    MobileGL::MG_Config::Features.EsprytBatchTextureUploads = false;
                    MobileGL::MG_Config::Features.EsprytDisableUnpackRing = true;
                }
                if (path == UploadPath::AdrenoTransient)
                    GLES::g_GLESCapabilities.GLESRendererString = "Adreno (TM) 740";
                if (path == UploadPath::NoBufferStorage || path == UploadPath::MapFailure) {
                    GLES::g_GLESFuncs.glBufferStorageEXT = nullptr;
                }
                // Recompute the cached policy after selecting the simulated renderer.
                using namespace MobileGL::MG_Util::PackedTextureUpload;
                auto& caps = GLES::g_GLESCapabilities;
                caps.IsMaliGRenderer = IsNativeMaliGRenderer(caps.GLESRendererString);
                caps.UsePackedTextureBatching =
                    BatchingEnabled(caps.GLESRendererString, MobileGL::MG_Config::Features.EsprytBatchTextureUploads);
                active = this;
                GLES::g_GLESFuncs.glCopyTexSubImage2D = useBlit ? nullptr : CopyTex;
                GLES::g_GLESFuncs.glBlitFramebuffer = path == UploadPath::MaliMissingBlit ? nullptr : Blit;
                GLES::g_GLESFuncs.glTexSubImage2D = Upload;
                GLES::g_GLESFuncs.glMapBufferRange = Map;
                GLES::g_GLESFuncs.glUnmapBuffer = Unmap;
                GLES::g_GLESFuncs.glGenTextures = GenTextures;
                GLES::g_GLESFuncs.glBufferData = BufferData;
            }

            ~NativeHooks() {
                GLES::g_GLESCapabilities.GLESRendererString = renderer;
                GLES::g_GLESCapabilities.IsMaliGRenderer = isMaliGRenderer;
                GLES::g_GLESCapabilities.UsePackedTextureBatching = usePackedTextureBatching;
                MobileGL::MG_Config::Features.EsprytBatchTextureUploads = batchPreference;
                MobileGL::MG_Config::Features.EsprytDisableUnpackRing = disableRing;
                GLES::g_GLESFuncs.glBufferStorageEXT = bufferStorage;
                GLES::g_GLESFuncs.glCopyTexSubImage2D = copyTex;
                GLES::g_GLESFuncs.glBlitFramebuffer = blit;
                GLES::g_GLESFuncs.glTexSubImage2D = upload;
                GLES::g_GLESFuncs.glMapBufferRange = map;
                GLES::g_GLESFuncs.glUnmapBuffer = unmap;
                GLES::g_GLESFuncs.glGenTextures = genTextures;
                GLES::g_GLESFuncs.glBufferData = bufferData;
                active = nullptr;
            }

            static void GL_APIENTRY CopyTex(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint x, GLint y,
                                            GLsizei width, GLsizei height) {
                EXPECT_FALSE(active->useBlit);
                EXPECT_EQ(target, GLenum{GL_TEXTURE_2D});
                EXPECT_EQ(DriverInteger(GL_DRAW_FRAMEBUFFER_BINDING), active->drawFramebuffer);
                EXPECT_EQ(DriverInteger(GL_READ_BUFFER), GLint{GL_COLOR_ATTACHMENT0});
                EXPECT_NE(DriverInteger(GL_READ_FRAMEBUFFER_BINDING), active->readFramebuffer);

                GLint source = 0;
                GLES::g_GLESFuncs.glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                                                        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &source);
                EXPECT_NE(source, 0);
                EXPECT_NE(std::find(active->uploaded.begin(), active->uploaded.end(), source), active->uploaded.end());
                EXPECT_NE(source, DriverInteger(GL_TEXTURE_BINDING_2D));
                active->destinations.push_back(DriverInteger(GL_TEXTURE_BINDING_2D));
                active->levels.push_back(level);
                if (active->reject && active->levels.size() == 2) width = -1;
                active->copyTex(target, level, xoffset, yoffset, x, y, width, height);
            }

            static void GL_APIENTRY Blit(GLint x0, GLint y0, GLint x1, GLint y1, GLint dx0, GLint dy0, GLint dx1,
                                         GLint dy1, GLbitfield mask, GLenum filter) {
                EXPECT_TRUE(active->useBlit);
                EXPECT_EQ(mask, GLbitfield{GL_COLOR_BUFFER_BIT});
                EXPECT_EQ(filter, GLenum{GL_NEAREST});
                EXPECT_EQ(x1 - x0, dx1 - dx0);
                EXPECT_EQ(y1 - y0, dy1 - dy0);
                EXPECT_EQ(GLES::g_GLESFuncs.glIsEnabled(GL_SCISSOR_TEST), GL_FALSE);
                EXPECT_EQ(GLES::g_GLESFuncs.glIsEnabled(GL_RASTERIZER_DISCARD), GL_FALSE);
                EXPECT_NE(DriverInteger(GL_READ_FRAMEBUFFER_BINDING), active->readFramebuffer);
                active->blitFramebuffer = DriverInteger(GL_DRAW_FRAMEBUFFER_BINDING);
                active->blitFramebuffers.push_back(active->blitFramebuffer);
                EXPECT_NE(active->blitFramebuffer, active->drawFramebuffer);
                EXPECT_EQ(DriverInteger(GL_READ_BUFFER), GLint{GL_COLOR_ATTACHMENT0});
                EXPECT_EQ(DriverInteger(GL_DRAW_BUFFER0), GLint{GL_COLOR_ATTACHMENT0});
                GLint src = 0, dst = 0, level = -1;
                const auto attachment = GLES::g_GLESFuncs.glGetFramebufferAttachmentParameteriv;
                attachment(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &src);
                attachment(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &dst);
                attachment(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL, &level);
                EXPECT_TRUE(std::find(active->uploaded.begin(), active->uploaded.end(), src) != active->uploaded.end());
                EXPECT_NE(src, dst);
                if (!active->destinations.empty()) {
                    EXPECT_LE(active->destinations.back(), dst);
                    if (active->destinations.back() == dst) EXPECT_LE(active->levels.back(), level);
                }
                active->destinations.push_back(dst);
                active->levels.push_back(level);
                if (active->reject && active->levels.size() == 2) filter = GL_LINEAR_MIPMAP_LINEAR;
                active->blit(x0, y0, x1, y1, dx0, dy0, dx1, dy1, mask, filter);
            }

            static void GL_APIENTRY GenTextures(GLsizei count, GLuint* ids) {
                active->genTextures(count, ids);
                active->generatedTextures += count;
            }

            static void GL_APIENTRY BufferData(GLenum target, GLsizeiptr size, const void* data, GLenum usage) {
                if (target == GL_PIXEL_UNPACK_BUFFER && size == 0)
                    active->orphanedBuffers.push_back(DriverInteger(GL_PIXEL_UNPACK_BUFFER_BINDING));
                active->bufferData(target, size, data, usage);
            }

            static void* GL_APIENTRY Map(GLenum target, GLintptr offset, GLsizeiptr size, GLbitfield flags) {
                if (target == GL_PIXEL_UNPACK_BUFFER) {
                    active->mappingFlags.push_back(flags);
                    if (active->failMapping) return nullptr;
                    if ((flags & 0x0040) == 0) active->transientMapped = true;
                }
                return active->map(target, offset, size, flags);
            }

            static GLboolean GL_APIENTRY Unmap(GLenum target) {
                if (target == GL_PIXEL_UNPACK_BUFFER) {
                    active->transientMapped = false;
                    ++active->unmaps;
                }
                return active->unmap(target);
            }

            static void GL_APIENTRY Upload(GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height,
                                           GLenum format, GLenum type, const void* data) {
                EXPECT_FALSE(active->transientMapped);
                if (!active->reject) EXPECT_TRUE(active->levels.empty());
                active->uploaded.push_back(DriverInteger(GL_TEXTURE_BINDING_2D));
                if (++active->uploads == 1) active->firstUnpackBuffer = DriverInteger(GL_PIXEL_UNPACK_BUFFER_BINDING);
                active->uploadFormats.emplace_back(format, type);
                const int texelBytes = format == GL_RED ? (type == GL_UNSIGNED_SHORT ? 2 : 1) : 4;
                active->uploadBytes += texelBytes * width * height;
                active->upload(target, level, x, y, width, height, format, type, data);
            }

            inline static NativeHooks* active = nullptr;
            const decltype(GLES::g_GLESFuncs.glCopyTexSubImage2D) copyTex = GLES::g_GLESFuncs.glCopyTexSubImage2D;
            const decltype(GLES::g_GLESFuncs.glTexSubImage2D) upload = GLES::g_GLESFuncs.glTexSubImage2D;
            const decltype(GLES::g_GLESFuncs.glBufferStorageEXT) bufferStorage = GLES::g_GLESFuncs.glBufferStorageEXT;
            const decltype(GLES::g_GLESFuncs.glBlitFramebuffer) blit = GLES::g_GLESFuncs.glBlitFramebuffer;
            const decltype(GLES::g_GLESFuncs.glMapBufferRange) map = GLES::g_GLESFuncs.glMapBufferRange;
            const decltype(GLES::g_GLESFuncs.glUnmapBuffer) unmap = GLES::g_GLESFuncs.glUnmapBuffer;
            const decltype(GLES::g_GLESFuncs.glGenTextures) genTextures = GLES::g_GLESFuncs.glGenTextures;
            const decltype(GLES::g_GLESFuncs.glBufferData) bufferData = GLES::g_GLESFuncs.glBufferData;
            const bool reject, useBlit, failMapping;
            int generatedTextures = 0;
            std::vector<GLint> uploaded, destinations, blitFramebuffers, orphanedBuffers;
            GLint firstUnpackBuffer = -1;
            const std::string renderer = GLES::g_GLESCapabilities.GLESRendererString;
            const bool isMaliGRenderer = GLES::g_GLESCapabilities.IsMaliGRenderer;
            const bool usePackedTextureBatching = GLES::g_GLESCapabilities.UsePackedTextureBatching;
            const bool batchPreference = MobileGL::MG_Config::Features.EsprytBatchTextureUploads;
            const bool disableRing = MobileGL::MG_Config::Features.EsprytDisableUnpackRing;
            std::vector<GLbitfield> mappingFlags;
            std::vector<std::pair<GLenum, GLenum>> uploadFormats;
            bool transientMapped = false;
            int unmaps = 0;
            GLint blitFramebuffer = 0;
            GLint readFramebuffer = 0;
            GLint drawFramebuffer = 0;
            int uploads = 0;
            int uploadBytes = 0;
            std::vector<int> levels;
        };

        class PackedMipCopyTexScenario : public ScenarioTest {
        protected:
            void VerifySharedPage(UploadPath path, bool rebindSamplers = false) {
                const bool checkCache = path == UploadPath::ClientStaging && !rebindSamplers;
                if (Gl().BackendName() != "DirectGLES")
                    GTEST_SKIP() << "requires in-process native GLES call inspection";
                constexpr auto shader = R"(#version 430 core
uniform sampler2D firstAtlas, secondAtlas;
out vec4 color;
void main() {
    ivec2 p = ivec2(int(gl_FragCoord.x), 0);
    color = vec4(texelFetch(firstAtlas, p, 0).rg, texelFetch(secondAtlas, p, 0).ba);
}
)";
                auto first = MakeColorFbo(2, 1);
                auto second = MakeColorFbo(2, 1);
                std::string error;
                const GLuint program = CompileProgram(vertexShader, shader, &error);
                ASSERT_NE(program, 0u) << error;
                glUseProgram(program);
                const GLint firstSampler = glGetUniformLocation(program, "firstAtlas");
                const GLint secondSampler = glGetUniformLocation(program, "secondAtlas");
                glUniform1i(firstSampler, 0);
                glUniform1i(secondSampler, 1);
                GLuint vao = 0;
                glGenVertexArrays(1, &vao);
                glBindVertexArray(vao);
                GLuint atlas[2];
                glGenTextures(2, atlas);
                const Pixels initial{1, 2, 3, 4, 11, 12, 13, 14};
                for (int unit = 0; unit < 2; ++unit) {
                    glActiveTexture(GL_TEXTURE0 + unit);
                    glBindTexture(GL_TEXTURE_2D, atlas[unit]);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                    if (checkCache) {
                        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, initial.data());
                    } else {
                        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 2, 1);
                        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, initial.data());
                    }
                }
                BindFbo(first);
                glViewport(0, 0, 2, 1);
                glDrawArrays(GL_TRIANGLES, 0, 3);
                ASSERT_EQ(FirstGLError(), GLenum{GL_NO_ERROR});

                const auto update = [&](int unit, int x, int value) {
                    const std::array<GLubyte, 4> pixel{GLubyte(value), GLubyte(value + 1), GLubyte(value + 2),
                                                       GLubyte(value + 3)};
                    glActiveTexture(GL_TEXTURE0 + unit);
                    glTexSubImage2D(GL_TEXTURE_2D, 0, x, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
                };
                BindFbo(second);
                glClear(GL_COLOR_BUFFER_BIT);
                update(0, 0, 21);
                update(1, 1, 31);
                if (rebindSamplers) {
                    glActiveTexture(GL_TEXTURE0);
                    glBindTexture(GL_TEXTURE_2D, atlas[1]);
                    glActiveTexture(GL_TEXTURE1);
                    glBindTexture(GL_TEXTURE_2D, atlas[0]);
                    glUniform1i(firstSampler, 1);
                    glUniform1i(secondSampler, 0);
                }
                std::vector<GLint> firstFramebuffers;
                GLint firstStaging = 0;
                {
                    NativeHooks hooks{path};
                    hooks.drawFramebuffer = DriverInteger(GL_DRAW_FRAMEBUFFER_BINDING);
                    hooks.readFramebuffer = DriverInteger(GL_READ_FRAMEBUFFER_BINDING);
                    glDrawArrays(GL_TRIANGLES, 0, 3);
                    EXPECT_EQ(hooks.levels.size(), 2u);
                    EXPECT_EQ(hooks.destinations.size(), 2u);
                    if (hooks.destinations.size() == 2) EXPECT_NE(hooks.destinations[0], hooks.destinations[1]);
                    if (hooks.reject) {
                        for (GLint destination : hooks.destinations)
                            EXPECT_NE(std::find(hooks.uploaded.begin(), hooks.uploaded.end(), destination),
                                      hooks.uploaded.end());
                    } else {
                        EXPECT_EQ(hooks.uploads, 1);
                        if (hooks.firstUnpackBuffer == 0) EXPECT_EQ(hooks.uploadBytes, 2 * 4);
                    }
                    firstFramebuffers = hooks.blitFramebuffers;
                    if (checkCache) {
                        ASSERT_EQ(hooks.uploaded.size(), 1u);
                        firstStaging = hooks.uploaded.front();
                    }
                }
                if (checkCache) {
                    Gl().EndFrame();
                    BindFbo(first);
                    glClear(GL_COLOR_BUFFER_BIT);
                }
                // These updates must be visible to the second draw, but never to the first one.
                update(rebindSamplers ? 1 : 0, 0, 41);
                update(rebindSamplers ? 0 : 1, 1, 51);
                BindFbo(first);
                if (checkCache) {
                    NativeHooks hooks{path};
                    hooks.drawFramebuffer = DriverInteger(GL_DRAW_FRAMEBUFFER_BINDING);
                    hooks.readFramebuffer = DriverInteger(GL_READ_FRAMEBUFFER_BINDING);
                    glDrawArrays(GL_TRIANGLES, 0, 3);
                    ASSERT_EQ(firstFramebuffers.size(), 2u);
                    EXPECT_NE(firstFramebuffers.front(), firstFramebuffers.back());
                    EXPECT_EQ(hooks.blitFramebuffers, firstFramebuffers);
                    ASSERT_EQ(hooks.uploaded.size(), 1u);
                    EXPECT_NE(hooks.uploaded.front(), firstStaging);
                } else {
                    glDrawArrays(GL_TRIANGLES, 0, 3);
                }
                Pixels actual(8);
                BindFbo(second);
                glReadPixels(0, 0, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
                EXPECT_EQ(actual, (Pixels{21, 22, 3, 4, 11, 12, 33, 34}));
                BindFbo(first);
                glReadPixels(0, 0, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
                EXPECT_EQ(actual, (Pixels{41, 42, 3, 4, 11, 12, 53, 54}));
                if (checkCache) {
                    const Pixels widened{5, 6, 7, 8, 15, 16, 17, 18, 25, 26, 27, 28};
                    glActiveTexture(GL_TEXTURE0);
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 3, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, widened.data());
                    glDrawArrays(GL_TRIANGLES, 0, 3);
                    const auto isFramebuffer = GLES::g_GLESFuncs.glIsFramebuffer;
                    const bool firstRetired = !isFramebuffer(firstFramebuffers.front());
                    const GLint stale = firstRetired ? firstFramebuffers.front() : firstFramebuffers.back();
                    const GLint other = firstRetired ? firstFramebuffers.back() : firstFramebuffers.front();
                    EXPECT_EQ(isFramebuffer(stale), GL_FALSE);
                    EXPECT_EQ(isFramebuffer(other), GL_TRUE);

                    Gl().EndFrame();
                    Gl().EndFrame();
                    BindFbo(second);
                    glClear(GL_COLOR_BUFFER_BIT);
                    update(0, 0, 71);
                    {
                        NativeHooks hooks{path};
                        hooks.drawFramebuffer = DriverInteger(GL_DRAW_FRAMEBUFFER_BINDING);
                        hooks.readFramebuffer = DriverInteger(GL_READ_FRAMEBUFFER_BINDING);
                        glDrawArrays(GL_TRIANGLES, 0, 3);
                        ASSERT_EQ(hooks.blitFramebuffers.size(), 1u);
                        EXPECT_NE(hooks.blitFramebuffers.front(), other);
                        EXPECT_EQ(hooks.generatedTextures, 0);
                    }
                    glReadPixels(0, 0, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
                    EXPECT_EQ(actual, (Pixels{71, 72, 3, 4, 15, 16, 53, 54}));
                }
                if (rebindSamplers) {
                    BindFbo(second);
                    glActiveTexture(GL_TEXTURE0);
                    glBindTexture(GL_TEXTURE_2D, atlas[0]);
                    update(1, 0, 61);
                    {
                        NativeHooks hooks{path};
                        hooks.drawFramebuffer = DriverInteger(GL_DRAW_FRAMEBUFFER_BINDING);
                        hooks.readFramebuffer = DriverInteger(GL_READ_FRAMEBUFFER_BINDING);
                        glDrawArrays(GL_TRIANGLES, 0, 3);
                        EXPECT_EQ(hooks.uploads, 1);
                        EXPECT_EQ(hooks.destinations.size(), 1u);
                    }
                    glReadPixels(0, 0, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
                    EXPECT_EQ(actual, (Pixels{61, 62, 63, 64, 11, 12, 13, 14}));
                }
                EXPECT_EQ(FirstGLError(), GLenum{GL_NO_ERROR});
                BindDefaultFramebuffer();
                glUseProgram(0);
                glDeleteProgram(program);
                glDeleteVertexArrays(1, &vao);
                glDeleteTextures(2, atlas);
                if (checkCache) {
                    ASSERT_EQ(FirstGLError(), GLenum{GL_NO_ERROR});
                    for (const auto fbo : firstFramebuffers)
                        EXPECT_EQ(GLES::g_GLESFuncs.glIsFramebuffer(fbo), GL_FALSE);
                }
                glActiveTexture(GL_TEXTURE0);
                DestroyColorFbo(first);
                DestroyColorFbo(second);
            }

            void VerifyMixedFormats(bool useR16, bool usePbo) {
                if (Gl().BackendName() != "DirectGLES")
                    GTEST_SKIP() << "requires in-process native GLES call inspection";
                if (useR16 && !GLES::g_GLESCapabilities.SupportsNorm16Texture)
                    GTEST_SKIP() << "requires native normalized 16-bit texture storage";

                constexpr auto shader = R"(#version 430 core
uniform sampler2D redAtlas, colorAtlas;
out vec4 color;
void main() {
    color = vec4(texelFetch(redAtlas, ivec2(1, 1), 0).r, texelFetch(colorAtlas, ivec2(2, 0), 0).gba);
}
)";
                constexpr int width = 5, height = 3;
                auto output = MakeColorFbo(1, 1);
                std::string error;
                const GLuint program = CompileProgram(vertexShader, shader, &error);
                ASSERT_NE(program, 0u) << error;
                glUseProgram(program);
                glUniform1i(glGetUniformLocation(program, "redAtlas"), 0);
                glUniform1i(glGetUniformLocation(program, "colorAtlas"), 1);
                GLuint vao = 0;
                glGenVertexArrays(1, &vao);
                glBindVertexArray(vao);
                GLuint atlas[2];
                glGenTextures(2, atlas);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                glPixelStorei(GL_PACK_ALIGNMENT, 1);
                const GLenum redType = useR16 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE;
                const std::array<GLushort, width * height * 4> zeros{};
                for (int unit = 0; unit < 2; ++unit) {
                    glActiveTexture(GL_TEXTURE0 + unit);
                    glBindTexture(GL_TEXTURE_2D, atlas[unit]);
                    glTexStorage2D(GL_TEXTURE_2D, 1, unit ? GL_RGBA8 : (useR16 ? GL_R16 : GL_R8), width, height);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, unit ? GL_RGBA : GL_RED,
                                    unit ? GL_UNSIGNED_BYTE : redType, zeros.data());
                }
                BindFbo(output);
                glViewport(0, 0, 1, 1);
                glDrawArrays(GL_TRIANGLES, 0, 3);
                Gl().EndFrame();

                const std::array<GLushort, 6> red16{0x1379, 0x8723, 0xf01e, 0x3171, 0x9028, 0x41ab};
                const std::array<GLubyte, 6> red8{0x13, 0x87, 0xf0, 0x31, 0x90, 0x41};
                const std::array<GLubyte, 12> bgra{90, 40, 11, 255, 31, 80, 91, 245, 10, 15, 28, 160};
                glActiveTexture(GL_TEXTURE0);
                glTexSubImage2D(GL_TEXTURE_2D, 0, 1, 1, 3, 2, GL_RED, redType,
                                useR16 ? static_cast<const void*>(red16.data()) : red8.data());
                glActiveTexture(GL_TEXTURE1);
                glTexSubImage2D(GL_TEXTURE_2D, 0, 2, 0, 3, 1, GL_BGRA, GL_UNSIGNED_BYTE, bgra.data());
                {
                    NativeHooks hooks{usePbo ? UploadPath::MaliMultiPage : UploadPath::ClientStaging};
                    hooks.drawFramebuffer = DriverInteger(GL_DRAW_FRAMEBUFFER_BINDING);
                    hooks.readFramebuffer = DriverInteger(GL_READ_FRAMEBUFFER_BINDING);
                    glDrawArrays(GL_TRIANGLES, 0, 3);
                    const auto has = [&](GLenum format, GLenum type) {
                        return std::find(hooks.uploadFormats.begin(), hooks.uploadFormats.end(),
                                         std::pair{format, type}) != hooks.uploadFormats.end();
                    };
                    EXPECT_TRUE(has(GL_RED, redType));
                    EXPECT_TRUE(has(GL_RGBA, GL_UNSIGNED_BYTE));
                    EXPECT_EQ(hooks.levels.size(), 2u);
                    ASSERT_EQ(hooks.uploaded.size(), 2u);
                    EXPECT_NE(hooks.uploaded[0], hooks.uploaded[1]);
                    EXPECT_EQ(hooks.uploadBytes,
                              usePbo ? 512 * 512 * (4 + (useR16 ? 2 : 1)) : 3 * 4 + 6 * (useR16 ? 2 : 1));
                }

                Pixels color(width * height * 4), expectedColor(width * height * 4);
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, color.data());
                for (int x = 0; x < 3; ++x) {
                    std::copy_n(bgra.data() + x * 4, 4, expectedColor.data() + (x + 2) * 4);
                    std::swap(expectedColor[(x + 2) * 4], expectedColor[(x + 2) * 4 + 2]);
                }
                EXPECT_EQ(color, expectedColor);
                glActiveTexture(GL_TEXTURE0);
                const auto checkRed = [&](const auto& update) {
                    using Pixel = typename std::decay_t<decltype(update)>::value_type;
                    std::array<Pixel, width * height> actual{}, expected{};
                    glGetTexImage(GL_TEXTURE_2D, 0, GL_RED, redType, actual.data());
                    for (int row = 0; row < 2; ++row)
                        std::copy_n(update.data() + row * 3, 3, expected.data() + width * (row + 1) + 1);
                    EXPECT_EQ(actual, expected);
                };
                if (useR16)
                    checkRed(red16);
                else
                    checkRed(red8);
                EXPECT_EQ(FirstGLError(), GLenum{GL_NO_ERROR});
                BindDefaultFramebuffer();
                glUseProgram(0);
                glDeleteProgram(program);
                glDeleteVertexArrays(1, &vao);
                glDeleteTextures(2, atlas);
                DestroyColorFbo(output);
                glPixelStorei(GL_PACK_ALIGNMENT, 4);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            }

            void VerifyOversizedPboReuse() {
                if (Gl().BackendName() != "DirectGLES")
                    GTEST_SKIP() << "requires in-process native GLES call inspection";
                constexpr int atlasSide = 520, patchSide = 513;
                auto output = MakeColorFbo(1, 1);
                std::string error;
                const GLuint program = CompileProgram(vertexShader, fragmentShader, &error);
                ASSERT_NE(program, 0u) << error;
                glUseProgram(program);
                glUniform1i(glGetUniformLocation(program, "atlas"), 0);
                GLuint vao = 0, atlas = 0;
                glGenVertexArrays(1, &vao);
                glBindVertexArray(vao);
                glActiveTexture(GL_TEXTURE0);
                glGenTextures(1, &atlas);
                glBindTexture(GL_TEXTURE_2D, atlas);
                glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, atlasSide, atlasSide);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                const Pixels initial(atlasSide * atlasSide * 4, 0);
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, atlasSide, atlasSide, GL_RGBA, GL_UNSIGNED_BYTE,
                                initial.data());
                BindFbo(output);
                glViewport(0, 0, 1, 1);
                glDrawArrays(GL_TRIANGLES, 0, 3);

                GLint firstBuffer = 0;
                for (GLubyte value : {19, 187}) {
                    Gl().EndFrame();
                    const Pixels patch(patchSide * patchSide * 4, value);
                    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, patchSide, patchSide, GL_RGBA, GL_UNSIGNED_BYTE,
                                    patch.data());
                    {
                        NativeHooks hooks{UploadPath::Packed};
                        glDrawArrays(GL_TRIANGLES, 0, 3);
                        ASSERT_EQ(hooks.uploads, 1);
                        EXPECT_EQ(hooks.unmaps, 1);
                        EXPECT_TRUE(hooks.levels.empty());
                        EXPECT_GT(hooks.firstUnpackBuffer, 0);
                        EXPECT_EQ(hooks.orphanedBuffers, (std::vector<GLint>{hooks.firstUnpackBuffer}));
                        if (firstBuffer) EXPECT_EQ(hooks.firstUnpackBuffer, firstBuffer);
                        firstBuffer = hooks.firstUnpackBuffer;
                    }
                    Pixels actual(4);
                    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
                    EXPECT_EQ(actual, Pixels(4, value));
                }
                EXPECT_EQ(FirstGLError(), GLenum{GL_NO_ERROR});
                BindDefaultFramebuffer();
                glUseProgram(0);
                glDeleteProgram(program);
                glDeleteVertexArrays(1, &vao);
                glDeleteTextures(1, &atlas);
                DestroyColorFbo(output);
            }

            void VerifyStagingContextLifetime() {
                if (Gl().BackendName() != "DirectGLES")
                    GTEST_SKIP() << "requires in-process native GLES call inspection";
                void* sibling = Gl().CreateSharingContext();
                if (!sibling) GTEST_SKIP() << "EGL did not create a sharing context";
                struct Sibling {
                    void* context;
                    ~Sibling() {
                        if (context) HeadlessGL::Get().DestroySharingContext(context);
                    }
                } context{sibling};
                ASSERT_TRUE(Gl().MakeContextCurrent(sibling));
                auto output = MakeColorFbo(1, 1);
                std::string error;
                const GLuint program = CompileProgram(vertexShader, fragmentShader, &error);
                ASSERT_NE(program, 0u) << error;
                glUseProgram(program);
                glUniform1i(glGetUniformLocation(program, "atlas"), 0);
                GLuint vao = 0, atlas = 0;
                glGenVertexArrays(1, &vao);
                glBindVertexArray(vao);
                glActiveTexture(GL_TEXTURE0);
                glGenTextures(1, &atlas);
                glBindTexture(GL_TEXTURE_2D, atlas);
                glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 2, 1);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                const Pixels initial{1, 2, 3, 4, 11, 12, 13, 14};
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, initial.data());
                BindFbo(output);
                glViewport(0, 0, 1, 1);
                glDrawArrays(GL_TRIANGLES, 0, 3);
                Gl().EndFrame();
                const Pixels update{31, 32, 33, 34};
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, update.data());
                GLuint page = 0;
                {
                    NativeHooks hooks{UploadPath::ClientStaging};
                    hooks.drawFramebuffer = DriverInteger(GL_DRAW_FRAMEBUFFER_BINDING);
                    hooks.readFramebuffer = DriverInteger(GL_READ_FRAMEBUFFER_BINDING);
                    glDrawArrays(GL_TRIANGLES, 0, 3);
                    ASSERT_EQ(hooks.uploaded.size(), 1u);
                    ASSERT_EQ(hooks.blitFramebuffers.size(), 1u);
                    page = static_cast<GLuint>(hooks.uploaded.front());
                }
                Pixels actual(4);
                glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
                EXPECT_EQ(actual, update);
                EXPECT_EQ(GLES::g_GLESFuncs.glIsTexture(page), GL_TRUE);
                BindDefaultFramebuffer();
                DestroyColorFbo(output);
                glDeleteVertexArrays(1, &vao);
                glUseProgram(0);
                glDeleteProgram(program);
                glFinish();
                ASSERT_EQ(FirstGLError(), GLenum{GL_NO_ERROR});
                Gl().DestroySharingContext(sibling);
                context.context = nullptr;
                EXPECT_EQ(GLES::g_GLESFuncs.glIsTexture(page), GL_FALSE);
                EXPECT_EQ(glIsTexture(atlas), GL_TRUE);
                glDeleteTextures(1, &atlas);
            }

            void Verify(UploadPath path) {
                if (Gl().BackendName() != "DirectGLES") {
                    GTEST_SKIP() << "requires in-process native GLES call inspection";
                }
                const bool largeBatch = path == UploadPath::MaliMultiPage;
                const bool multiPage = largeBatch || path == UploadPath::MultiPage;
                const int atlasWidth = largeBatch ? 2048 : 1024;
                const int atlasHeight = largeBatch ? 1024 : 512;
                const bool clientUpload = path == UploadPath::ClientStaging || path == UploadPath::MapFailure;
                const bool transient = path == UploadPath::NoBufferStorage || path == UploadPath::AdrenoTransient;
                if (path == UploadPath::BusyRing && !GLES::BufferImpl::UnpackRingAvailable()) {
                    GTEST_SKIP() << "requires the ordinary persistent unpack ring";
                }
                std::array<Pixels, mipCount> expected;
                GLuint atlas = 0;
                glGenTextures(1, &atlas);
                glBindTexture(GL_TEXTURE_2D, atlas);
                glTexStorage2D(GL_TEXTURE_2D, mipCount, GL_RGBA8, atlasWidth, atlasHeight);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, mipCount - 1);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                for (int level = 0; level < mipCount; ++level) {
                    const int width = atlasWidth >> level;
                    const int height = atlasHeight >> level;
                    expected[level].resize(width * height * 4);
                    for (int i = 0; i < width * height; ++i) {
                        expected[level][i * 4] = i % 7;
                        expected[level][i * 4 + 1] = level + 4;
                        expected[level][i * 4 + 2] = i % 13;
                        expected[level][i * 4 + 3] = 157;
                    }
                    glTexSubImage2D(GL_TEXTURE_2D, level, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE,
                                    expected[level].data());
                }

                const auto first = MakeColorFbo(16, 16);
                const auto second = MakeColorFbo(16, 16);
                ASSERT_NE(first.fbo, 0u);
                ASSERT_NE(second.fbo, 0u);
                std::string error;
                const GLuint program = CompileProgram(vertexShader, fragmentShader, &error);
                ASSERT_NE(program, 0u) << error;
                GLuint vao = 0;
                glGenVertexArrays(1, &vao);
                glBindVertexArray(vao);
                glUseProgram(program);
                glUniform1i(glGetUniformLocation(program, "atlas"), 0);
                GLuint sampler = 0;
                glGenSamplers(1, &sampler);
                glSamplerParameteri(sampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
                glSamplerParameteri(sampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glSamplerParameteri(sampler, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
                glBindSampler(0, sampler);
                glBindTexture(GL_TEXTURE_2D, atlas);
                BindFbo(first);
                glDrawArrays(GL_TRIANGLES, 0, 3);
                glFinish();
                ASSERT_EQ(FirstGLError(), GLenum{GL_NO_ERROR});

                // Initialize the unpack ring with an ordinary upload to existing storage.
                BindFbo(second);
                glClear(GL_COLOR_BUFFER_BIT);
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, atlasWidth, 128, GL_RGBA, GL_UNSIGNED_BYTE, expected[0].data());
                glDrawArrays(GL_TRIANGLES, 0, 3);
                ASSERT_EQ(FirstGLError(), GLenum{GL_NO_ERROR});

                // A different draw FBO makes these updates eligible for packed staging.
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, first.fbo);
                glBindFramebuffer(GL_READ_FRAMEBUFFER, second.fbo);
                glEnable(GL_SCISSOR_TEST);
                glScissor(0, 0, 1, 1);
                glViewport(1, 2, 13, 14);
                glEnable(GL_BLEND);
                glBlendFunc(GL_ZERO, GL_ONE);
                glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_FALSE);
                glEnable(GL_CULL_FACE);
                glCullFace(GL_FRONT_AND_BACK);
                glEnable(GL_RASTERIZER_DISCARD);
                glEnable(GL_DITHER);
                glClear(GL_COLOR_BUFFER_BIT);
                glReadBuffer(GL_NONE);
                // Materialize the native READ binding before testing scratch restoration.
                constexpr auto readTarget = MobileGL::FramebufferTarget::Read;
                GLES::FramebufferImpl::SyncAndBindFramebuffer(GLES::FramebufferImpl::BoundFramebuffer(readTarget),
                                                              readTarget);
                const GLint initialDraw = DriverInteger(GL_DRAW_FRAMEBUFFER_BINDING);
                const GLint initialRead = DriverInteger(GL_READ_FRAMEBUFFER_BINDING);
                ASSERT_NE(initialDraw, initialRead);
                ASSERT_NE(initialRead, 0);
                const auto initialDrawBuffer = DriverInteger(GL_DRAW_BUFFER0);
                const auto initialProgram = DriverInteger(GL_CURRENT_PROGRAM);
                const auto initialVao = DriverInteger(GL_VERTEX_ARRAY_BINDING);
                const auto initialSampler = DriverInteger(GL_SAMPLER_BINDING);
                const auto initialViewport = DriverViewport();
                ASSERT_EQ(DriverInteger(GL_READ_BUFFER), GLint{GL_NONE});

                const bool cheapSplit = path == UploadPath::DirectSplit;
                const bool mixed = path == UploadPath::OversizedLevel || path == UploadPath::RejectedMixedCopy;
                for (int level = 0; level < mipCount; ++level) {
                    const int levelWidth = atlasWidth >> level;
                    const int levelHeight = atlasHeight >> level;
                    auto patches = atlasPatches;
                    for (auto& patch : patches) {
                        patch = {patch.x >> level, patch.y >> level, patch.width >> level, patch.height >> level};
                    }
                    if (mixed) {
                        patches[0].x = patches[0].y = 0;
                        patches[2].x = levelWidth - patches[2].width;
                        patches[2].y = levelHeight - patches[2].height;
                    }
                    if (mixed && level == 0) {
                        // The final shadow contains the later writes where the three updates overlap.
                        patches = {{{8, 2, 32, 16}, {0, 0, 513, 12}, {12, 4, 16, 8}}};
                    }
                    if (cheapSplit) {
                        // Two widely separated patches in the largest levels fit
                        // two cheap direct boxes. Smaller levels stay compact.
                        patches[0] = {1, 0, 1, 12};
                        patches[1] = level < 2 ? Patch{levelWidth - 13, levelHeight - 9, 13, 9} : Patch{20, 0, 13, 9};
                    }
                    const int patchCount = multiPage && level == 0 ? (largeBatch ? 112 : 35) : (cheapSplit ? 2 : 3);
                    for (int patch = 0; patch < patchCount; ++patch) {
                        const auto [x0, y0, width, height] = multiPage && level == 0
                                                                 ? Patch{(patch % (atlasWidth / 128)) * 128 + 3,
                                                                         (patch / (atlasWidth / 128)) * 98 + 1, 110, 90}
                                                                 : patches[patch];
                        Pixels patchData(width * height * 4);
                        for (int y = 0; y < height; ++y) {
                            for (int x = 0; x < width; ++x) {
                                const auto at = (y * width + x) * 4;
                                const auto dst = ((y0 + y) * levelWidth + x0 + x) * 4;
                                patchData[at] = 101 + x + patch * 15;
                                patchData[at + 1] = 131 + y + level * 13;
                                patchData[at + 2] = 214 + patch;
                                patchData[at + 3] = 72 + patch * 7 + level * 11;
                                std::copy_n(patchData.data() + at, 4, expected[level].data() + dst);
                            }
                        }
                        glTexSubImage2D(GL_TEXTURE_2D, level, x0, y0, width, height, GL_RGBA, GL_UNSIGNED_BYTE,
                                        patchData.data());
                    }
                }

                {
                    if (path == UploadPath::BusyRing) {
                        ASSERT_NE(GLES::BufferImpl::UnpackRingBufferId(), 0u);
                        MobileGL::SizeT offset = 0;
                        while (GLES::BufferImpl::TryAllocateMappedUnpackRing(4096, offset)) {}
                    }
                    NativeHooks hooks{path};
                    hooks.drawFramebuffer = initialDraw;
                    hooks.readFramebuffer = initialRead;
                    glDrawArrays(GL_TRIANGLES, 0, 3);
                    if (hooks.blitFramebuffer) {
                        const GLint restoredDraw = DriverInteger(GL_DRAW_FRAMEBUFFER_BINDING);
                        EXPECT_EQ(restoredDraw, initialDraw);
                        GLES::g_GLESFuncs.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, hooks.blitFramebuffer);
                        GLint type = -1;
                        GLES::g_GLESFuncs.glGetFramebufferAttachmentParameteriv(
                            GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &type);
                        EXPECT_EQ(type, GLint{GL_TEXTURE});
                        GLES::g_GLESFuncs.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, restoredDraw);
                    }
                    if (cheapSplit) {
                        EXPECT_TRUE(hooks.levels.empty());
                        EXPECT_EQ(hooks.uploads, 7);
                        // Two exact rects in each of two levels, one compact
                        // union in each of the three smaller levels.
                        EXPECT_EQ(hooks.uploadBytes, 4 * (2 * (12 + 13 * 9) + 3 * 32 * 12));
                    } else if (path == UploadPath::SoftwareImmediate) {
                        EXPECT_TRUE(hooks.levels.empty());
                        EXPECT_GT(hooks.uploads, 0);
                        EXPECT_EQ(hooks.firstUnpackBuffer, 0);
                    } else if (mixed) {
                        // The covered writes form one large rect plus the small strip below it.
                        EXPECT_EQ(hooks.levels.size(), 13u);
                        EXPECT_EQ(std::count(hooks.levels.begin(), hooks.levels.end(), 0), 1);
                        if (path == UploadPath::OversizedLevel)
                            EXPECT_EQ(hooks.uploads, 2);
                        else
                            EXPECT_GT(hooks.uploads, 2);
                    } else if (path == UploadPath::MaliMissingBlit) {
                        EXPECT_TRUE(hooks.levels.empty());
                        EXPECT_GT(hooks.uploads, 1);
                    } else if (multiPage) {
                        EXPECT_EQ(hooks.levels.size(), largeBatch ? 124u : 47u);
                        if (largeBatch) {
                            std::sort(hooks.uploaded.begin(), hooks.uploaded.end());
                            EXPECT_EQ(std::adjacent_find(hooks.uploaded.begin(), hooks.uploaded.end()),
                                      hooks.uploaded.end());
                            EXPECT_GT(hooks.uploads, 4);
                            EXPECT_EQ(std::count_if(
                                          hooks.uploaded.begin(), hooks.uploaded.end(),
                                          [](GLint name) { return GLES::g_GLESFuncs.glIsTexture(name) == GL_TRUE; }),
                                      hooks.uploads);
                        }
                        EXPECT_GT(hooks.uploads, 1);
                        EXPECT_LT(hooks.uploads, 47);
                    } else {
                        if (path == UploadPath::MaliFailedBlit) {
                            EXPECT_GE(hooks.levels.size(), 2u);
                            EXPECT_GT(hooks.uploads, 1);
                        } else {
                            EXPECT_EQ(hooks.levels.size(), 15u);
                            for (int level = 0; level < mipCount; ++level)
                                EXPECT_EQ(std::count(hooks.levels.begin(), hooks.levels.end(), level), 3);
                            if (path == UploadPath::RejectedCopy)
                                EXPECT_EQ(hooks.uploads, 8);
                            else
                                EXPECT_EQ(hooks.uploads, 1);
                            if (clientUpload) EXPECT_EQ(hooks.firstUnpackBuffer, 0);
                            if (transient || path == UploadPath::MapFailure) {
                                ASSERT_EQ(hooks.mappingFlags.size(), 1u);
                                EXPECT_EQ(hooks.mappingFlags.front() & (0x0040 | GL_MAP_FLUSH_EXPLICIT_BIT), 0u);
                                EXPECT_EQ(hooks.unmaps, transient ? 1 : 0);
                            }
                            if (path == UploadPath::Packed || path == UploadPath::BusyRing || transient) {
                                EXPECT_GT(hooks.firstUnpackBuffer, 0);
                                EXPECT_EQ(hooks.uploadBytes, 512 * 512 * 4);
                            }
                        }
                    }
                }

                EXPECT_EQ(DriverInteger(GL_READ_FRAMEBUFFER_BINDING), initialRead);
                EXPECT_EQ(DriverInteger(GL_DRAW_FRAMEBUFFER_BINDING), initialDraw);
                EXPECT_EQ(DriverInteger(GL_READ_BUFFER), GLint{GL_NONE});
                EXPECT_EQ(DriverInteger(GL_DRAW_BUFFER0), initialDrawBuffer);
                EXPECT_EQ(DriverInteger(GL_CURRENT_PROGRAM), initialProgram);
                EXPECT_EQ(DriverInteger(GL_VERTEX_ARRAY_BINDING), initialVao);
                EXPECT_EQ(DriverInteger(GL_SAMPLER_BINDING), initialSampler);
                EXPECT_EQ(DriverViewport(), initialViewport);
                EXPECT_EQ(GLES::g_GLESFuncs.glIsEnabled(GL_SCISSOR_TEST), GL_TRUE);
                EXPECT_EQ(GLES::g_GLESFuncs.glIsEnabled(GL_BLEND), GL_TRUE);
                EXPECT_EQ(GLES::g_GLESFuncs.glIsEnabled(GL_CULL_FACE), GL_TRUE);
                EXPECT_EQ(GLES::g_GLESFuncs.glIsEnabled(GL_RASTERIZER_DISCARD), GL_TRUE);
                std::array<GLboolean, 4> colorMask{};
                GLES::g_GLESFuncs.glGetBooleanv(GL_COLOR_WRITEMASK, colorMask.data());
                const std::array<GLboolean, 4> expectedMask{GL_TRUE, GL_FALSE, GL_TRUE, GL_FALSE};
                EXPECT_EQ(colorMask, expectedMask);
                EXPECT_EQ(FirstGLError(), GLenum{GL_NO_ERROR});

                // glReadPixels from each mip FBO reads native texture storage and also checks unchanged texels.
                GLuint readback = 0;
                glGenFramebuffers(1, &readback);
                glBindFramebuffer(GL_READ_FRAMEBUFFER, readback);
                glReadBuffer(GL_COLOR_ATTACHMENT0);
                glPixelStorei(GL_PACK_ALIGNMENT, 1);
                for (int level = 0; level < mipCount; ++level) {
                    const int width = atlasWidth >> level;
                    const int height = atlasHeight >> level;
                    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, atlas, level);
                    ASSERT_EQ(glCheckFramebufferStatus(GL_READ_FRAMEBUFFER), GLenum{GL_FRAMEBUFFER_COMPLETE});
                    Pixels actual(width * height * 4);
                    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
                    const auto firstDifference = std::mismatch(actual.begin(), actual.end(), expected[level].begin());
                    EXPECT_TRUE(firstDifference.first == actual.end())
                        << "mip " << level << ", first byte " << std::distance(actual.begin(), firstDifference.first);
                }
                EXPECT_EQ(FirstGLError(), GLenum{GL_NO_ERROR});

                glUseProgram(0);
                glDeleteProgram(program);
                glDeleteVertexArrays(1, &vao);
                glBindSampler(0, 0);
                glDeleteSamplers(1, &sampler);
                glDisable(GL_SCISSOR_TEST);
                glDisable(GL_BLEND);
                glBlendFunc(GL_ONE, GL_ZERO);
                glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                glDisable(GL_CULL_FACE);
                glCullFace(GL_BACK);
                glDisable(GL_RASTERIZER_DISCARD);
                glPixelStorei(GL_PACK_ALIGNMENT, 4);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
                BindDefaultFramebuffer();
                glDeleteFramebuffers(1, &readback);
                auto firstFbo = first;
                auto secondFbo = second;
                DestroyColorFbo(firstFbo);
                DestroyColorFbo(secondFbo);
                glDeleteTextures(1, &atlas);
                glFinish();
                Gl().EndFrame();
                glFinish();
                Gl().EndFrame();
            }
        };

        TEST_F(PackedMipCopyTexScenario, BlitsOnePageAndReusesLiveDestinationFramebuffers) {
            if (Ready()) VerifySharedPage(UploadPath::ClientStaging);
        }

        TEST_F(PackedMipCopyTexScenario, SeparatesRedAndColorPagesWithClientMemory) {
            if (Ready()) VerifyMixedFormats(false, false);
        }

        TEST_F(PackedMipCopyTexScenario, PreservesAllSixteenBitsThroughPboAndBlit) {
            if (Ready()) VerifyMixedFormats(true, true);
        }

        TEST_F(PackedMipCopyTexScenario, ReusesTheBufferNameAfterAnOversizedTransfer) {
            if (Ready()) VerifyOversizedPboReuse();
        }

        TEST_F(PackedMipCopyTexScenario, RetiresStagingPagesWhenTheirContextCloses) {
            if (Ready()) VerifyStagingContextLifetime();
        }

        TEST_F(PackedMipCopyTexScenario, BatchesDistinctTexturesAfterChangingSamplerBindings) {
            if (Ready()) VerifySharedPage(UploadPath::ClientStaging, true);
        }

        TEST_F(PackedMipCopyTexScenario, CopiesOnePageToTwoSampledTexturesBeforeTheDraw) {
            if (Ready()) VerifySharedPage(UploadPath::NoBufferStorage);
        }

        TEST_F(PackedMipCopyTexScenario, ReplaysBothTexturesAfterTheSecondBlitFails) {
            if (Ready()) VerifySharedPage(UploadPath::MaliFailedBlit);
        }

        TEST_F(PackedMipCopyTexScenario, CopiesFiveMipsAndRestoresDriverState) {
            if (Ready()) Verify(UploadPath::Packed);
        }

        TEST_F(PackedMipCopyTexScenario, PartialCopyFailureReplaysPixelsAndRestoresDriverState) {
            if (Ready()) Verify(UploadPath::RejectedCopy);
        }

        TEST_F(PackedMipCopyTexScenario, PacksSmallUpdatesBesideALargeUpdateInTheSameLevel) {
            if (Ready()) Verify(UploadPath::OversizedLevel);
        }

        TEST_F(PackedMipCopyTexScenario, ReplaysPackedAndDirectLevelsWhenAMixedCopyFails) {
            if (Ready()) Verify(UploadPath::RejectedMixedCopy);
        }

        TEST_F(PackedMipCopyTexScenario, UsesAPboWhenTheOrdinaryUnpackRingIsBusy) {
            if (Ready()) Verify(UploadPath::BusyRing);
        }

        TEST_F(PackedMipCopyTexScenario, MapsATransientPboWithoutBufferStorage) {
            if (Ready()) Verify(UploadPath::NoBufferStorage);
        }

        TEST_F(PackedMipCopyTexScenario, KeepsUsingAPboOnAdrenoWithBufferStorage) {
            if (Ready()) Verify(UploadPath::AdrenoTransient);
        }

        TEST_F(PackedMipCopyTexScenario, FallsBackToClientMemoryWhenPboMappingFails) {
            if (Ready()) Verify(UploadPath::MapFailure);
        }

        TEST_F(PackedMipCopyTexScenario, DisablingPboPreservesMandatoryBatching) {
            if (Ready()) Verify(UploadPath::ClientStaging);
        }

        TEST_F(PackedMipCopyTexScenario, ReusesStagingStorageAcrossMultiplePages) {
            if (Ready()) Verify(UploadPath::MultiPage);
        }

        TEST_F(PackedMipCopyTexScenario, MaliUploadsDistinctPagesBeforeBlittingTheMips) {
            if (Ready()) Verify(UploadPath::MaliMultiPage);
        }

        TEST_F(PackedMipCopyTexScenario, FailedMaliBlitRestoresStateAndReplaysThePixels) {
            if (Ready()) Verify(UploadPath::MaliFailedBlit);
        }

        TEST_F(PackedMipCopyTexScenario, MaliUploadsDirectlyWhenBlitIsUnavailable) {
            if (Ready()) Verify(UploadPath::MaliMissingBlit);
        }

        TEST_F(PackedMipCopyTexScenario, SoftwareRendererUploadsImmediatelyWithBothPreferencesEnabled) {
            if (Ready()) Verify(UploadPath::SoftwareImmediate);
        }

        TEST_F(PackedMipCopyTexScenario, UsesDirectBoxesWithBatchingDisabledOnAdreno) {
            if (Ready()) Verify(UploadPath::DirectSplit);
        }
    } // namespace
} // namespace MGITest
