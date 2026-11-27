// MobileGL - MobileGL/MG_IntegrationTest/Scenarios/PackedMipUploadScenario.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include <MG_IntegrationTest/Harness/ScenarioFixture.h>
#include <MG_Backend/DirectGLES/Managers.h>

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
        constexpr int textureEdge = 1024;
        constexpr std::array<int, 3> patchWidths{1, 13, 9};
        constexpr std::array<int, 3> patchHeights{12, 9, 17};
        using Pixels = std::vector<std::uint8_t>;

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

        enum class RejectCopy {
            Never,
            Attach,
            Draw
        };

        struct NativeHooks {
            explicit NativeHooks(RejectCopy reject) : reject(reject) {
                active = this;
                GLES::g_GLESFuncs.glBlitFramebuffer = Blit;
                GLES::g_GLESFuncs.glDrawArraysInstanced = DrawInstances;
                GLES::g_GLESFuncs.glFramebufferTexture2D = Attach;
                GLES::g_GLESFuncs.glCopyImageSubData = CopyImage;
                GLES::g_GLESFuncs.glTexSubImage2D = Upload;
                GLES::g_GLESFuncs.glGetIntegerv = GetInteger;
                GLES::g_GLESFuncs.glUniform4iv = Uniform4iv;
            }

            ~NativeHooks() {
                GLES::g_GLESFuncs.glBlitFramebuffer = blit;
                GLES::g_GLESFuncs.glDrawArraysInstanced = drawInstances;
                GLES::g_GLESFuncs.glFramebufferTexture2D = attach;
                GLES::g_GLESFuncs.glCopyImageSubData = copyImage;
                GLES::g_GLESFuncs.glTexSubImage2D = upload;
                GLES::g_GLESFuncs.glGetIntegerv = getInteger;
                GLES::g_GLESFuncs.glUniform4iv = uniform4iv;
                active = nullptr;
            }

            static void Blit(GLint sx, GLint sy, GLint sex, GLint sey, GLint dx, GLint dy, GLint dex, GLint dey,
                             GLbitfield mask, GLenum filter) {
                ++active->blits;
                active->blit(sx, sy, sex, sey, dx, dy, dex, dey, mask, filter);
            }

            static GLboolean BlendEnabled(GLuint index) {
                return GLES::g_GLESFuncs.glIsEnabledi ? GLES::g_GLESFuncs.glIsEnabledi(GL_BLEND, index)
                                                      : GLES::g_GLESFuncs.glIsEnabled(GL_BLEND);
            }

            static void DrawInstances(GLenum mode, GLint first, GLsizei count, GLsizei instances) {
                ++active->instancedDraws;
                EXPECT_EQ(mode, GL_TRIANGLE_STRIP);
                EXPECT_EQ(first, (active->instancedDraws - 1) * 12);
                EXPECT_EQ(count, 4);
                EXPECT_EQ(instances, 3);
                GLint source = 0;
                active->getInteger(GL_TEXTURE_BINDING_2D, &source);
                EXPECT_NE(source, 0);
                EXPECT_EQ(source, active->stagingTexture);
                EXPECT_EQ(GLES::g_GLESFuncs.glIsEnabled(GL_SCISSOR_TEST), GL_FALSE);
                EXPECT_EQ(GLES::g_GLESFuncs.glIsEnabled(GL_CULL_FACE), GL_FALSE);
                EXPECT_EQ(GLES::g_GLESFuncs.glIsEnabled(GL_RASTERIZER_DISCARD), GL_FALSE);
                EXPECT_EQ(GLES::g_GLESFuncs.glIsEnabled(GL_DITHER), GL_FALSE);
                EXPECT_EQ(BlendEnabled(0), GL_FALSE);
                EXPECT_EQ(BlendEnabled(1), GL_TRUE);
                std::array<GLboolean, 4> colorMask{};
                GLES::g_GLESFuncs.glGetBooleanv(GL_COLOR_WRITEMASK, colorMask.data());
                EXPECT_TRUE(
                    std::all_of(colorMask.begin(), colorMask.end(), [](auto value) { return value == GL_TRUE; }));
                const auto submittedMode =
                    active->reject == RejectCopy::Draw && active->instancedDraws == 2 ? GLenum{GL_QUADS} : mode;
                active->drawInstances(submittedMode, first, count, instances);
            }

            static void Attach(GLenum target, GLenum slot, GLenum textureTarget, GLuint texture, GLint level) {
                if (texture != 0 && slot == GL_COLOR_ATTACHMENT0) {
                    if (target == GL_READ_FRAMEBUFFER) ++active->sourceAttachments;
                    if (target == GL_DRAW_FRAMEBUFFER) active->destinationLevels.push_back(level);
                }
                if (target == GL_DRAW_FRAMEBUFFER && slot == GL_COLOR_ATTACHMENT0) {
                    if (texture == 0) {
                        ++active->destinationDetaches;
                    } else if (active->reject == RejectCopy::Attach && level == 1) {
                        active->attach(target, slot, textureTarget, texture, -1);
                        return;
                    }
                }
                active->attach(target, slot, textureTarget, texture, level);
            }

            static void CopyImage(GLuint srcName, GLenum srcTarget, GLint srcLevel, GLint srcX, GLint srcY, GLint srcZ,
                                  GLuint dstName, GLenum dstTarget, GLint dstLevel, GLint dstX, GLint dstY, GLint dstZ,
                                  GLsizei width, GLsizei height, GLsizei depth) {
                ++active->copyImages;
                active->copyImage(srcName, srcTarget, srcLevel, srcX, srcY, srcZ, dstName, dstTarget, dstLevel, dstX,
                                  dstY, dstZ, width, height, depth);
            }

            static void Upload(GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height,
                               GLenum format, GLenum type, const void* data) {
                ++active->uploads;
                if (active->uploads == 1) {
                    GLES::g_GLESFuncs.glGetIntegerv(GL_TEXTURE_BINDING_2D, &active->stagingTexture);
                }
                active->upload(target, level, x, y, width, height, format, type, data);
            }

            static void GetInteger(GLenum name, GLint* value) {
                if (active->uploads == 1 && active->instancedDraws == 0 && active->blits == 0) {
                    if (name == GL_VIEWPORT) ++active->viewportReads;
                    if (name == GL_SAMPLER_BINDING) ++active->samplerReads;
                }
                active->getInteger(name, value);
            }

            static void Uniform4iv(GLint location, GLsizei count, const GLint* values) {
                if (active->uploads == 1 && active->blits == 0 && count >= 2 * 3) {
                    ++active->descriptorWrites;
                    EXPECT_EQ(count, 2 * 3 * mipCount);
                }
                active->uniform4iv(location, count, values);
            }

            inline static NativeHooks* active = nullptr;
            const decltype(GLES::g_GLESFuncs.glBlitFramebuffer) blit = GLES::g_GLESFuncs.glBlitFramebuffer;
            const decltype(GLES::g_GLESFuncs.glFramebufferTexture2D) attach = GLES::g_GLESFuncs.glFramebufferTexture2D;
            const decltype(GLES::g_GLESFuncs.glCopyImageSubData) copyImage = GLES::g_GLESFuncs.glCopyImageSubData;
            const decltype(GLES::g_GLESFuncs.glTexSubImage2D) upload = GLES::g_GLESFuncs.glTexSubImage2D;
            const RejectCopy reject;
            const decltype(GLES::g_GLESFuncs.glDrawArraysInstanced) drawInstances =
                GLES::g_GLESFuncs.glDrawArraysInstanced;
            const decltype(GLES::g_GLESFuncs.glGetIntegerv) getInteger = GLES::g_GLESFuncs.glGetIntegerv;
            const decltype(GLES::g_GLESFuncs.glUniform4iv) uniform4iv = GLES::g_GLESFuncs.glUniform4iv;
            int viewportReads = 0;
            int samplerReads = 0;
            int descriptorWrites = 0;
            int instancedDraws = 0;
            GLint stagingTexture = 0;
            int blits = 0;
            int copyImages = 0;
            int uploads = 0;
            int sourceAttachments = 0;
            int destinationDetaches = 0;
            std::vector<int> destinationLevels;
        };

        class PackedMipUploadScenario : public ScenarioTest {
        protected:
            void Verify(RejectCopy reject = RejectCopy::Never, GLenum activeQuery = 0, bool clear = false,
                        int expectedDescriptorWrites = -1, int shapeShift = 0, bool invalidateRenderState = false) {
                if (Gl().BackendName() != "DirectGLES" || SplitLane::IsSplitLane()) {
                    GTEST_SKIP() << "requires in-process native GLES call inspection";
                }
                if (!GLES::BufferImpl::UnpackRingAvailable()) {
                    GTEST_SKIP() << "the native driver does not provide the persistent unpack ring";
                }
                const bool expectRectangles = activeQuery == 0;
                const bool replay = reject != RejectCopy::Never;
                std::array<Pixels, mipCount> expected;
                GLuint atlas = 0;
                glGenTextures(1, &atlas);
                glBindTexture(GL_TEXTURE_2D, atlas);
                glTexStorage2D(GL_TEXTURE_2D, mipCount, GL_RGBA8, textureEdge, textureEdge);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, mipCount - 1);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                for (int level = 0; level < mipCount; ++level) {
                    const int side = textureEdge >> level;
                    expected[level].resize(side * side * 4);
                    for (int i = 0; i < side * side; ++i) {
                        expected[level][i * 4] = i % 7;
                        expected[level][i * 4 + 1] = level + 4;
                        expected[level][i * 4 + 2] = i % 13;
                        expected[level][i * 4 + 3] = 157;
                    }
                    glTexSubImage2D(GL_TEXTURE_2D, level, 0, 0, side, side, GL_RGBA, GL_UNSIGNED_BYTE,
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
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, textureEdge, 128, GL_RGBA, GL_UNSIGNED_BYTE,
                                expected[0].data());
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
                const auto current = [](GLenum target) {
                    GLint id = 0;
                    GLES::g_GLESFuncs.glGetIntegerv(target, &id);
                    return id;
                };
                const GLint initialDraw = current(GL_DRAW_FRAMEBUFFER_BINDING);
                const GLint initialRead = current(GL_READ_FRAMEBUFFER_BINDING);
                ASSERT_NE(initialDraw, initialRead);
                const auto initialProgram = current(GL_CURRENT_PROGRAM);
                const auto initialVao = current(GL_VERTEX_ARRAY_BINDING);
                const auto initialSampler = current(GL_SAMPLER_BINDING);
                const auto viewport = [] {
                    std::array<GLint, 4> box{};
                    GLES::g_GLESFuncs.glGetIntegerv(GL_VIEWPORT, box.data());
                    return box;
                };
                const auto initialViewport = viewport();
                ASSERT_EQ(GLES::g_GLESFuncs.glIsEnabled(GL_SCISSOR_TEST), GL_TRUE);

                for (int level = 0; level < mipCount; ++level) {
                    const int side = textureEdge >> level;
                    for (int patch = 0; patch < 3; ++patch) {
                        const int width = patchWidths[patch];
                        const int height = patchHeights[patch];
                        const std::array<int, 3> startsX{1 + shapeShift, side / 2, side - width};
                        const std::array<int, 3> startsY{0, side / 2 + 1, side - height};
                        const int x0 = startsX[patch];
                        const int y0 = startsY[patch];
                        Pixels patchData(width * height * 4);
                        for (int y = 0; y < height; ++y) {
                            for (int x = 0; x < width; ++x) {
                                const auto at = (y * width + x) * 4;
                                const auto dst = ((y0 + y) * side + x0 + x) * 4;
                                patchData[at] = 101 + x + patch * 15;
                                patchData[at + 1] = 131 + y + level * 13 + shapeShift;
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
                    GLuint query = 0;
                    if (activeQuery) {
                        GLES::g_GLESFuncs.glGenQueries(1, &query);
                        ASSERT_NE(query, 0u);
                        GLES::g_GLESFuncs.glBeginQuery(activeQuery, query);
                    }
                    if (invalidateRenderState) GLES::RenderStateImpl::InvalidateSyncedRenderState();
                    NativeHooks hooks{reject};
                    if (clear) {
                        glClear(GL_COLOR_BUFFER_BIT);
                    } else {
                        glDrawArrays(GL_TRIANGLES, 0, 3);
                    }
                    if (activeQuery) {
                        GLES::g_GLESFuncs.glEndQuery(activeQuery);
                        GLES::g_GLESFuncs.glDeleteQueries(1, &query);
                    }
                    EXPECT_EQ(hooks.blits, 0);
                    const int expectedDraws = replay ? (reject == RejectCopy::Attach ? 1 : 2) : mipCount;
                    EXPECT_EQ(hooks.instancedDraws, expectRectangles ? expectedDraws : 0);
                    if (expectRectangles) {
                        EXPECT_EQ(hooks.viewportReads, invalidateRenderState ? 1 : 0);
                        EXPECT_EQ(hooks.samplerReads, 0);
                        EXPECT_LE(hooks.descriptorWrites, 1);
                        if (expectedDescriptorWrites >= 0) EXPECT_EQ(hooks.descriptorWrites, expectedDescriptorWrites);
                        EXPECT_EQ(hooks.destinationDetaches, 1);
                    }
                    EXPECT_EQ(hooks.copyImages, 0);
                    EXPECT_EQ(hooks.uploads, expectRectangles ? (replay ? 10 : 1) : 9);
                    EXPECT_EQ(hooks.sourceAttachments, 0);
                    const auto wantedLevels = !expectRectangles ? std::vector<int>{}
                                              : replay          ? std::vector<int>{0, 1}
                                                                : std::vector<int>{0, 1, 2, 3, 4};
                    EXPECT_EQ(hooks.destinationLevels, wantedLevels);
                    EXPECT_EQ(current(GL_READ_FRAMEBUFFER_BINDING), initialRead);
                    EXPECT_EQ(current(GL_DRAW_FRAMEBUFFER_BINDING), initialDraw);
                    EXPECT_EQ(GLES::g_GLESFuncs.glIsEnabled(GL_SCISSOR_TEST), GL_TRUE);
                    EXPECT_EQ(GLES::g_GLESFuncs.glIsEnabled(GL_CULL_FACE), GL_TRUE);
                    EXPECT_EQ(GLES::g_GLESFuncs.glIsEnabled(GL_RASTERIZER_DISCARD), GL_TRUE);
                    EXPECT_EQ(GLES::g_GLESFuncs.glIsEnabled(GL_DITHER), GL_TRUE);
                    EXPECT_EQ(NativeHooks::BlendEnabled(0), GL_TRUE);
                    EXPECT_EQ(NativeHooks::BlendEnabled(1), GL_TRUE);
                    EXPECT_EQ(viewport(), initialViewport);
                    EXPECT_EQ(current(GL_CURRENT_PROGRAM), initialProgram);
                    EXPECT_EQ(current(GL_VERTEX_ARRAY_BINDING), initialVao);
                    EXPECT_EQ(current(GL_SAMPLER_BINDING), initialSampler);
                    std::array<GLboolean, 4> colorMask{};
                    GLES::g_GLESFuncs.glGetBooleanv(GL_COLOR_WRITEMASK, colorMask.data());
                    const std::array<GLboolean, 4> expectedMask{GL_TRUE, GL_FALSE, GL_TRUE, GL_FALSE};
                    EXPECT_EQ(colorMask, expectedMask);
                    EXPECT_EQ(FirstGLError(), GLenum{GL_NO_ERROR});
                }

                // glReadPixels from each mip FBO reads native texture storage and also checks unchanged texels.
                GLuint readback = 0;
                glGenFramebuffers(1, &readback);
                glBindFramebuffer(GL_READ_FRAMEBUFFER, readback);
                glReadBuffer(GL_COLOR_ATTACHMENT0);
                glPixelStorei(GL_PACK_ALIGNMENT, 1);
                for (int level = 0; level < mipCount; ++level) {
                    const int side = textureEdge >> level;
                    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, atlas, level);
                    ASSERT_EQ(glCheckFramebufferStatus(GL_READ_FRAMEBUFFER), GLenum{GL_FRAMEBUFFER_COMPLETE});
                    Pixels actual(side * side * 4);
                    glReadPixels(0, 0, side, side, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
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
                glDisable(GL_CULL_FACE);
                glDisable(GL_RASTERIZER_DISCARD);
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

        TEST_F(PackedMipUploadScenario, InstancedRectanglesWriteEveryMipAndRestoreState) {
            if (Ready()) Verify();
        }

        TEST_F(PackedMipUploadScenario, ClearUploadsPackedRectangles) {
            if (Ready()) Verify(RejectCopy::Never, 0, true);
        }

        TEST_F(PackedMipUploadScenario, InvalidatedStateReadsDriverAndRestoresNonDefaultState) {
            if (Ready()) Verify(RejectCopy::Never, 0, true, -1, 0, true);
        }

        TEST_F(PackedMipUploadScenario, DescriptorUploadIsMemoizedAndRefreshesWhenRectanglesMove) {
            if (Ready()) {
                Verify(RejectCopy::Never, 0, false, 1, 2);
                Verify(RejectCopy::Never, 0, false, 0, 2);
                Verify(RejectCopy::Never, 0, false, 1, 3);
            }
        }

        TEST_F(PackedMipUploadScenario, RectangleErrorReplaysAllMipsWithDirectUpload) {
            if (Ready()) Verify(RejectCopy::Draw);
        }

        TEST_F(PackedMipUploadScenario, AttachmentErrorReplaysAllMipsWithDirectUpload) {
            if (Ready()) Verify(RejectCopy::Attach);
        }

        TEST_F(PackedMipUploadScenario, ActiveDrawQueryUsesDirectUpload) {
            if (Ready()) Verify(RejectCopy::Never, GL_ANY_SAMPLES_PASSED);
        }

        TEST_F(PackedMipUploadScenario, ConservativeDrawQueryUsesDirectUpload) {
            if (Ready()) Verify(RejectCopy::Never, GL_ANY_SAMPLES_PASSED_CONSERVATIVE);
        }

        TEST_F(PackedMipUploadScenario, PrimitiveCountQueryUsesDirectUpload) {
            if (Ready()) Verify(RejectCopy::Never, GL_PRIMITIVES_GENERATED);
        }
    } // namespace
} // namespace MGITest
