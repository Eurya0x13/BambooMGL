// MobileGL - MobileGL/MG_IntegrationTest/Scenarios/MonolithAttachmentClearScenario.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include <cstdint>
#include <vector>

#include "../Harness/HeadlessGL.h"
#include "../Harness/ScenarioFixture.h"
#include <MG_Backend/DirectGLES/ManagersInternal.h>

#ifdef GLAPI
#undef GLAPI
#endif
#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <GL/glcorearb.h>
#undef GL_GLEXT_PROTOTYPES

namespace MGITest {
    namespace {

        constexpr int kSize = 8;

        // 0.25 / 0.5 / 0.75 / 1.0 - the F1 lane's own clear values, so a reader comparing the two
        // arms is comparing the same numbers. None of them is 0 or 1, so neither a cleared-to-zero
        // texture nor an untouched one can pass by accident.
        constexpr float kClearR = 0.25f;
        constexpr float kClearG = 0.5f;
        constexpr float kClearB = 0.75f;
        constexpr GLubyte kExpected[4] = {64, 128, 191, 255};

        class MonolithAttachmentClearScenario : public ScenarioTest {
        protected:
            GLuint fbo = 0;
            GLuint texture = 0;
            GLuint renderbuffer = 0;

            void SetUp() override {
                ScenarioTest::SetUp();
                if (!Ready()) return;
                glGenFramebuffers(1, &fbo);
                glBindFramebuffer(GL_FRAMEBUFFER, fbo);
                glDisable(GL_SCISSOR_TEST);
                glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                glViewport(0, 0, kSize, kSize);
            }

            void TearDown() override {
                if (!Ready()) return;
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                if (texture) glDeleteTextures(1, &texture);
                if (renderbuffer) glDeleteRenderbuffers(1, &renderbuffer);
                if (fbo) glDeleteFramebuffers(1, &fbo);
                ScenarioTest::TearDown();
            }

            // Clear the bound framebuffer and read back the pixel the F1 lane reads. Separated
            // from the attach so that a failure says which half broke.
            void ClearAndExpectThePixel(const char* what) {
                ASSERT_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), GLenum(GL_FRAMEBUFFER_COMPLETE))
                    << what << ": the framebuffer never came up, so the clear below would prove nothing";
                glClearColor(kClearR, kClearG, kClearB, 1.0f);
                glClear(GL_COLOR_BUFFER_BIT);
                GLubyte pixel[4] = {0, 0, 0, 0};
                glReadPixels(2, 3, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
                // A clear issued against a driver framebuffer whose attachment point was never
                // filled in raises this and writes nothing - the silent form of the defect.
                EXPECT_EQ(FirstGLError(), 0u) << what << ": " << GLErrorName(FirstGLError());
                for (int i = 0; i < 4; ++i) {
                    EXPECT_NEAR(pixel[i], kExpected[i], 1)
                        << what << ": channel " << i << " of the attachment did not receive the clear";
                }
            }
        };

        // THE DEVICE'S OWN SHAPE: a mutable texture whose level 0 is defined by glTexImage2D and
        // then attached, which is what Lightmap.<init> does before its clearColorTexture. The
        // storage sync behind the attachment is the call that took the null frontend object.
        TEST_F(MonolithAttachmentClearScenario, AClearOfAMutableTextureAttachmentReachesItsPixels) {
            if (!Ready() || IsSkipped()) return;

            glGenTextures(1, &texture);
            glBindTexture(GL_TEXTURE_2D, texture);
            std::vector<GLubyte> zeros(static_cast<std::size_t>(kSize) * kSize * 4, 0);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kSize, kSize, 0, GL_RGBA, GL_UNSIGNED_BYTE, zeros.data());
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);

            ClearAndExpectThePixel("mutable 2D texture attachment");
        }

        // The same arm with immutable storage: the levels are allocated before the attach, so a
        // sync that only misbehaves while a level is still being defined cannot account for a
        // green here.
        TEST_F(MonolithAttachmentClearScenario, AClearOfAnImmutableTextureAttachmentReachesItsPixels) {
            if (!Ready() || IsSkipped()) return;

            glGenTextures(1, &texture);
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, kSize, kSize);
            ASSERT_EQ(FirstGLError(), 0u) << "the driver refused the immutable storage itself";
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);

            ClearAndExpectThePixel("immutable 2D texture attachment");
        }

        // The renderbuffer arm of the same function. It cannot crash the way the texture arm did
        // - the by-handle allocation dereferences no frontend object - but it IS the other half of
        // the arm selection, and a regression that routes it back through the by-handle form on
        // the monolith arm silently drops the application's GL_OUT_OF_MEMORY report.
        TEST_F(MonolithAttachmentClearScenario, AClearOfARenderbufferAttachmentReachesItsPixels) {
            if (!Ready() || IsSkipped()) return;

            glGenRenderbuffers(1, &renderbuffer);
            glBindRenderbuffer(GL_RENDERBUFFER, renderbuffer);
            glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, kSize, kSize);
            ASSERT_EQ(FirstGLError(), 0u) << "the driver refused the renderbuffer storage itself";
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, renderbuffer);

            ClearAndExpectThePixel("renderbuffer attachment");
        }

        TEST_F(MonolithAttachmentClearScenario, DepthOnlyClearCanStayOnTheSamePhysicalImage) {
            if (!Ready() || IsSkipped()) return;
            namespace GLES = MobileGL::MG_Backend::DirectGLES;
            struct Hooks {
                bool mali = GLES::g_GLESCapabilities.IsMaliGRenderer;
                decltype(GLES::g_GLESFuncs.glBindFramebuffer) bind = GLES::g_GLESFuncs.glBindFramebuffer;
                decltype(GLES::g_GLESFuncs.glFramebufferTexture2D) attach = GLES::g_GLESFuncs.glFramebufferTexture2D;
                unsigned draws = 0, attachments = 0;
                ~Hooks() {
                    GLES::g_GLESCapabilities.IsMaliGRenderer = mali;
                    GLES::g_GLESFuncs.glBindFramebuffer = bind;
                    GLES::g_GLESFuncs.glFramebufferTexture2D = attach;
                }
            } hooks;
            static Hooks* active = nullptr;
            active = &hooks;
            GLES::g_GLESCapabilities.IsMaliGRenderer = true;
            GLES::g_GLESFuncs.glBindFramebuffer = +[](GLenum target, GLuint name) {
                if (target != GL_READ_FRAMEBUFFER) ++active->draws;
                active->bind(target, name);
            };
            GLES::g_GLESFuncs.glFramebufferTexture2D =
                +[](GLenum target, GLenum point, GLenum type, GLuint name, GLint level) {
                    ++active->attachments;
                    active->attach(target, point, type, name, level);
                };

            GLuint depth = 0, scratch = 0;
            glGenTextures(1, &texture);
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, kSize, kSize);
            glGenTextures(1, &depth);
            glBindTexture(GL_TEXTURE_2D, depth);
            glTexStorage2D(GL_TEXTURE_2D, 2, GL_DEPTH_COMPONENT24, kSize, kSize);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth, 0);
            glClearColor(1, 0, 0, 1);
            glClearDepth(0.25);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            ASSERT_EQ(FirstGLError(), 0u);

            glGenFramebuffers(1, &scratch);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, scratch);
            glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth, 0);
            glDrawBuffer(GL_NONE);
            hooks.draws = hooks.attachments = 0;
            glEnable(GL_SCISSOR_TEST);
            glScissor(0, 0, kSize / 2, kSize);
            glClearDepth(0.75);
            glClear(GL_DEPTH_BUFFER_BIT);
            glDisable(GL_SCISSOR_TEST);
            glDepthMask(GL_FALSE);
            glClearDepth(1);
            glClear(GL_DEPTH_BUFFER_BIT);
            glDepthMask(GL_TRUE);
            EXPECT_EQ(hooks.draws, 0u);
            EXPECT_EQ(hooks.attachments, 0u);
            GLint name = 0;
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &name);
            EXPECT_EQ(static_cast<GLuint>(name), scratch);
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &name);
            EXPECT_EQ(static_cast<GLuint>(name), fbo);

            const auto readDepth = [](int x) {
                GLfloat value = -1;
                glReadPixels(x, 1, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &value);
                return value;
            };
            EXPECT_NEAR(readDepth(1), 0.75f, 0.0001f);
            EXPECT_NEAR(readDepth(6), 0.25f, 0.0001f);
            GLubyte color[4]{};
            glReadPixels(1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, color);
            EXPECT_EQ(color[0], 255);
            EXPECT_EQ(color[1], 0);
            EXPECT_EQ(color[2], 0);
            EXPECT_EQ(color[3], 255);

            // Same texture, different image. A direct clear must now materialize the scratch target.
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
            glClear(GL_COLOR_BUFFER_BIT);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, scratch);
            glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth, 1);
            hooks.draws = hooks.attachments = 0;
            glClearDepth(0.5);
            glClear(GL_DEPTH_BUFFER_BIT);
            EXPECT_GT(hooks.draws, 0u);
            EXPECT_GT(hooks.attachments, 0u);
            EXPECT_NEAR(readDepth(1), 0.75f, 0.0001f);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, scratch);
            EXPECT_NEAR(readDepth(1), 0.5f, 0.0001f);
            EXPECT_EQ(FirstGLError(), 0u);
            glDeleteFramebuffers(1, &scratch);
            glDeleteTextures(1, &depth);
        }
    } // namespace
} // namespace MGITest
