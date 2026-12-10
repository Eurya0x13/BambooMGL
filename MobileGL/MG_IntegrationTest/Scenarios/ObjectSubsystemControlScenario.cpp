// MobileGL - MobileGL/MG_IntegrationTest/Scenarios/ObjectSubsystemControlScenario.cpp
// Copyright (c) 2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "../Harness/HeadlessGL.h"
#include "../Harness/ScenarioFixture.h"

#ifdef GLAPI
#undef GLAPI
#endif
#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <GL/glcorearb.h>
#undef GL_GLEXT_PROTOTYPES

namespace MGITest {
    namespace {
        constexpr int kInset = 2;
        constexpr int kTextureSize = 4;
        constexpr int kDrawCount = 4;

        // Set by the three ObjectSubsystemControl. ctest entries and by nothing else; a harness
        // marker, never read by the library. Its absence means an ambient entry, where neither the
        // stats channel nor a private log path is configured.
        constexpr const char* kVS = R"(#version 330 core
in vec2 aPos;
out vec2 vUv;
void main() {
    vUv = aPos * 0.5 + 0.5;
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)";

        constexpr const char* kFS = R"(#version 330 core
in vec2 vUv;
uniform sampler2D uTex;
out vec4 oColor;
void main() { oColor = texture(uTex, vUv); }
)";

        struct Vertex {
            float x, y;
        };

        class ObjectSubsystemControlScenario : public ScenarioTest {
        protected:
            void SetUp() override {
                ScenarioTest::SetUp();
                if (!Ready()) return;
                std::string error;
                m_program = CompileProgram(kVS, kFS, &error);
                ASSERT_NE(m_program, 0u) << error;

                static const Vertex quad[6] = {{-1.0f, -1.0f}, {1.0f, -1.0f}, {1.0f, 1.0f},
                                               {-1.0f, -1.0f}, {1.0f, 1.0f},  {-1.0f, 1.0f}};
                glGenBuffers(1, &m_quadBuffer);
                glBindBuffer(GL_ARRAY_BUFFER, m_quadBuffer);
                glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
                glGenVertexArrays(1, &m_vao);
                glBindVertexArray(m_vao);
                glEnableVertexAttribArray(0);
                glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), nullptr);
                glBindVertexArray(0);
            }

            void TearDown() override {
                if (!Ready()) return;
                glUseProgram(0);
                glBindVertexArray(0);
                glBindSampler(0, 0);
                glBindBuffer(GL_ARRAY_BUFFER, 0);
                if (m_vao != 0) glDeleteVertexArrays(1, &m_vao);
                if (m_quadBuffer != 0) glDeleteBuffers(1, &m_quadBuffer);
                if (m_program != 0) glDeleteProgram(m_program);
            }

            void RunTheWorkload() {
                std::vector<std::uint8_t> texels(kTextureSize * kTextureSize * 4);
                for (std::size_t i = 0; i < texels.size(); i += 4) {
                    texels[i] = 0;
                    texels[i + 1] = 255;
                    texels[i + 2] = 0;
                    texels[i + 3] = 255;
                }
                glGenTextures(1, &m_texture);
                glBindTexture(GL_TEXTURE_2D, m_texture);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kTextureSize, kTextureSize, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                             texels.data());
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);

                glGenSamplers(1, &m_sampler);
                glSamplerParameteri(m_sampler, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glSamplerParameteri(m_sampler, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                glSamplerParameteri(m_sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glSamplerParameteri(m_sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

                // The user framebuffer, drawn into once per iteration so that the framebuffer
                // record has a reason to move: the binding alternates between it and the default
                // framebuffer, which is exactly what a per-target set_framebuffer_state counts.
                glGenTextures(1, &m_attachment);
                glBindTexture(GL_TEXTURE_2D, m_attachment);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kTextureSize, kTextureSize, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                             nullptr);
                glBindTexture(GL_TEXTURE_2D, 0);
                glGenFramebuffers(1, &m_fbo);
                glBindFramebuffer(GL_FRAMEBUFFER, m_fbo);
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_attachment, 0);
                BindDefaultFramebuffer();

                for (int draw = 0; draw < kDrawCount; ++draw) {
                    // Into the user framebuffer...
                    glBindFramebuffer(GL_FRAMEBUFFER, m_fbo);
                    glViewport(0, 0, kTextureSize, kTextureSize);
                    glUseProgram(m_program);
                    glUniform1i(glGetUniformLocation(m_program, "uTex"), 0);
                    glActiveTexture(GL_TEXTURE0);
                    glBindTexture(GL_TEXTURE_2D, m_texture);
                    glBindSampler(0, m_sampler);
                    glBindVertexArray(m_vao);
                    glDrawArrays(GL_TRIANGLES, 0, 6);
                    // ...and into the default one, which is what the case reads back.
                    BindDefaultFramebuffer();
                    glViewport(0, 0, Gl().Width(), Gl().Height());
                    glDrawArrays(GL_TRIANGLES, 0, 6);
                    // One sub-region upload per iteration, so the client-side texture upload
                    // counter (ctu) has something to count and the server's tex[emit=] has the
                    // same something.
                    const std::uint8_t green[4] = {0, 255, 0, 255};
                    glBindTexture(GL_TEXTURE_2D, m_texture);
                    glTexSubImage2D(GL_TEXTURE_2D, 0, draw % kTextureSize, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, green);
                }
            }

            void ReleaseTheWorkload() {
                glBindSampler(0, 0);
                glBindTexture(GL_TEXTURE_2D, 0);
                BindDefaultFramebuffer();
                if (m_fbo != 0) glDeleteFramebuffers(1, &m_fbo);
                if (m_sampler != 0) glDeleteSamplers(1, &m_sampler);
                if (m_texture != 0) glDeleteTextures(1, &m_texture);
                if (m_attachment != 0) glDeleteTextures(1, &m_attachment);
                m_fbo = m_sampler = m_texture = m_attachment = 0;
            }

            GLuint m_program = 0;
            GLuint m_vao = 0;
            GLuint m_quadBuffer = 0;
            GLuint m_texture = 0;
            GLuint m_attachment = 0;
            GLuint m_sampler = 0;
            GLuint m_fbo = 0;
        };

        // ONE case per lane, and it is a constraint rather than a preference: this case READS the
        // library log, the log is a per-LANE resource (the library opens it fopen(path, "w"), so
        // every process in a lane truncates it), and a second case in the same lane would race this
        // one under `ctest -j` with a failure indistinguishable from "the counter was never
        // emitted". The CMake registration gives each lane a TEST_FILTER naming one case.
        TEST_F(ObjectSubsystemControlScenario, FramebufferAndSamplerStatePreserveTheSampledPixels) {
            if (!Ready()) return;
            BindDefaultFramebuffer();
            ClearTo(0.0f, 0.0f, 0.0f, 1.0f);
            RunTheWorkload();
            ASSERT_EQ(FirstGLError(), GLenum(GL_NO_ERROR));
            const Image image = ReadPixels(Gl().Width(), Gl().Height());
            EXPECT_TRUE(RegionIsMostly(image, kInset, image.Width() - kInset, kInset, image.Height() - kInset, "green",
                                       0.0, "the sampled draw"));
            ReleaseTheWorkload();
        }
    }
} // namespace MGITest
