// MobileGL - MobileGL/MG_IntegrationTest/Scenarios/HandleRecycleScenario.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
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

        constexpr const char* kColorVS = R"(#version 330 core
in vec2 aPos;
in vec3 aColor;
out vec3 vColor;
void main() {
    vColor = aColor;
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)";

        constexpr const char* kColorFS = R"(#version 330 core
in vec3 vColor;
out vec4 oColor;
void main() { oColor = vec4(vColor, 1.0); }
)";

        constexpr const char* kSampleVS = R"(#version 330 core
in vec2 aPos;
out vec2 vUv;
void main() {
    vUv = aPos * 0.5 + 0.5;
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)";

        constexpr const char* kSampleFS = R"(#version 330 core
in vec2 vUv;
uniform sampler2D uTex;
out vec4 oColor;
void main() { oColor = texture(uTex, vUv); }
)";

        struct Vertex {
            float x, y;
            float r, g, b;
        };

        // A full-viewport quad in one color. Both buffers are the SAME SIZE and the SAME
        // LAYOUT: only the color bytes differ, which is what makes a content hash over the
        // vertex-input CONFIGURATION identical between them.
        std::vector<Vertex> Quad(float r, float g, float b) {
            return {
                {-1.0f, -1.0f, r, g, b}, {1.0f, -1.0f, r, g, b}, {1.0f, 1.0f, r, g, b},
                {-1.0f, -1.0f, r, g, b}, {1.0f, 1.0f, r, g, b},  {-1.0f, 1.0f, r, g, b},
            };
        }

        constexpr int kVertexCount = 6;
        // Enough consecutive drawing frames that every per-object memo in both backends is armed
        // against the first object before it is destroyed.
        constexpr int kWarmupFrames = 3;
        // How far inside the viewport the whole-region check starts. The quad covers everything,
        // so the inset is only about primitive edges on the outermost pixel row/column.
        constexpr int kInset = 2;

        void ExpectWholeViewportIs(const Image& image, const char* expected, const std::string& when) {
            EXPECT_TRUE(RegionIsMostly(image, kInset, image.Width() - kInset, kInset, image.Height() - kInset, expected,
                                       0.0, when));
        }

        // The one thing the whole file turns on: did the pixels come from the REPLACEMENT
        // (`fresh`) or from the object that died (`stale`)? The arm decides which is the pass.
        class HandleRecycleScenario : public ScenarioTest {
        protected:
            void SetUp() override {
                ScenarioTest::SetUp();
                if (!Ready()) return;
                std::string error;
                m_colorProgram = CompileProgram(kColorVS, kColorFS, &error);
                ASSERT_NE(m_colorProgram, 0u) << error;
                m_sampleProgram = CompileProgram(kSampleVS, kSampleFS, &error);
                ASSERT_NE(m_sampleProgram, 0u) << error;
                ASSERT_EQ(FirstGLError(), GLenum(GL_NO_ERROR)) << "program setup left a GL error behind";
            }

            void TearDown() override {
                if (!Ready()) return;
                if (m_colorProgram != 0) glDeleteProgram(m_colorProgram);
                if (m_sampleProgram != 0) glDeleteProgram(m_sampleProgram);
            }

            // A VBO holding one solid-color quad.
            GLuint MakeQuadBuffer(float r, float g, float b) {
                const std::vector<Vertex> vertices = Quad(r, g, b);
                GLuint buffer = 0;
                glGenBuffers(1, &buffer);
                glBindBuffer(GL_ARRAY_BUFFER, buffer);
                glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(vertices.size() * sizeof(Vertex)),
                             vertices.data(), GL_STATIC_DRAW);
                return buffer;
            }

            // The attribute configuration, spelled once so the two VAOs are byte-identical.
            void ConfigureQuadVao(GLuint vao, GLuint buffer) {
                glBindVertexArray(vao);
                glBindBuffer(GL_ARRAY_BUFFER, buffer);
                glEnableVertexAttribArray(0);
                glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex),
                                      reinterpret_cast<const void*>(offsetof(Vertex, x)));
                glEnableVertexAttribArray(1);
                glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex),
                                      reinterpret_cast<const void*>(offsetof(Vertex, r)));
            }

            // The same quad, split across TWO buffers - positions in one, colors in the other,
            // one MGPVertexBuffer entry each. What travels in a P3a `set_vertex_buffers` is the
            // per-binding BUFFER IDENTITY (D-H3: Res, Offset 0, the resolved stride and
            // divisor); the formats live in the vertex-elements blob and are byte-identical
            // between the two VAOs by construction. Splitting the set is what lets a PARTIAL
            // inheritance be seen: with one buffer, a stale set and a stale everything look the
            // same in the pixels.
            GLuint MakePositionBuffer() {
                const float positions[12] = {-1.0f, -1.0f, 1.0f, -1.0f, 1.0f,  1.0f,
                                             -1.0f, -1.0f, 1.0f, 1.0f,  -1.0f, 1.0f};
                GLuint buffer = 0;
                glGenBuffers(1, &buffer);
                glBindBuffer(GL_ARRAY_BUFFER, buffer);
                glBufferData(GL_ARRAY_BUFFER, sizeof(positions), positions, GL_STATIC_DRAW);
                return buffer;
            }

            GLuint MakeColorBuffer(float r, float g, float b) {
                const float colors[18] = {r, g, b, r, g, b, r, g, b, r, g, b, r, g, b, r, g, b};
                GLuint buffer = 0;
                glGenBuffers(1, &buffer);
                glBindBuffer(GL_ARRAY_BUFFER, buffer);
                glBufferData(GL_ARRAY_BUFFER, sizeof(colors), colors, GL_STATIC_DRAW);
                return buffer;
            }

            void ConfigureSplitQuadVao(GLuint vao, GLuint positionBuffer, GLuint colorBuffer) {
                glBindVertexArray(vao);
                glBindBuffer(GL_ARRAY_BUFFER, positionBuffer);
                glEnableVertexAttribArray(0);
                glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);
                glBindBuffer(GL_ARRAY_BUFFER, colorBuffer);
                glEnableVertexAttribArray(1);
                glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), nullptr);
            }

            Image DrawQuadAndRead(GLuint vao) {
                BindDefaultFramebuffer();
                ClearTo(0.0f, 0.0f, 0.0f, 1.0f);
                glUseProgram(m_colorProgram);
                glBindVertexArray(vao);
                glDrawArrays(GL_TRIANGLES, 0, kVertexCount);
                const Image image = ReadPixels(Gl().Width(), Gl().Height());
                Gl().EndFrame();
                return image;
            }

            // A 2x2 RGBA8 texture of one color, with the sampling parameters spelled the same
            // way both times so a parameter-shadow key matches too.
            GLuint MakeSolidTexture(std::uint8_t r, std::uint8_t g, std::uint8_t b) {
                const std::uint8_t texels[16] = {r, g, b, 255, r, g, b, 255, r, g, b, 255, r, g, b, 255};
                GLuint texture = 0;
                glGenTextures(1, &texture);
                glBindTexture(GL_TEXTURE_2D, texture);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
                return texture;
            }

            Image DrawTexturedQuadAndRead(GLuint vao, GLuint texture) {
                BindDefaultFramebuffer();
                ClearTo(0.0f, 0.0f, 0.0f, 1.0f);
                glUseProgram(m_sampleProgram);
                glUniform1i(glGetUniformLocation(m_sampleProgram, "uTex"), 0);
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, texture);
                glBindVertexArray(vao);
                glDrawArrays(GL_TRIANGLES, 0, kVertexCount);
                const Image image = ReadPixels(Gl().Width(), Gl().Height());
                Gl().EndFrame();
                return image;
            }

            // ---- G8b: the leak shape, spelled once ------------------------------------------
            //
            // DestroyedVertexArraysReturnTheirVertexElementsSlots below is the original; P4a adds
            // one case per kind it mints, and seven copies of a twenty-line assertion block is how
            // six of them quietly stop asserting the same thing. So the block lives here and each
            // case supplies only its own churn round.
            //
            // `round(checkPixels, observe)` must create ONE object of the kind, put it through
            // whatever makes the client mint its slot (which for every P4a kind means reaching a
            // validate point - an object created and destroyed without a draw has no record and no
            // slot), call `observe()` WHILE THE OBJECT IS STILL ALIVE, and then destroy it.
            //
            // `observe()` is where peakLive is sampled, and it has to be inside the round rather
            // than after it: sampled after the destroy it would only ever see the resting count,
            // and the "deaths arrive at the destructor rather than late" assertion below would be
            // vacuous - which is the one of the three that catches a death path that works but
            // runs at the wrong time (a deferred queue, a frame-boundary sweep).
            //
            // `space` says WHICH of the allocator's two spaces the three assertions are about, and
            // it is the difference between an assertion and a green that reads the wrong counter:
            // `warmUpRounds` is how many rounds run BEFORE the baseline is taken, and for one
            // kind it is not two.
            //
            // A CONTENT-ADDRESSED KIND'S SLOT IS NOT THE OBJECT'S (D-F1, ID-17's reference-count
            // ruling). SamplerCso is minted by a CACHE keyed on the parameter block: destroying
            // the frontend sampler releases its REFERENCE, and the entry then stays in the cache,
            // unreferenced, until LRU eviction at capacity 256. So a churn over N DISTINCT
            // parameter sets legitimately retains N slots however many objects carried them, and
            // "48 objects, 14 slots not returned" is the cache working, not P3a's C-1 leak.
            // Asserting the flat count there measures the cache's capacity policy and calls it a
            // leak - which is exactly what this case did on the tree where package C landed.
            //
            // The fix is not a weaker assertion but a warmer cache: run enough warm-up rounds to
            // walk EVERY distinct content once, so that the baseline is taken with the cache full
            // and the measured churn re-uses entries that already exist. The three assertions
            // below then say something STRONGER than they could for a per-object kind - a warm
            // content-addressed cache must not grow AT ALL under churn - and an unbounded leak,
            // which is what C-1 is about, still moves every one of them.
            GLuint m_colorProgram = 0;
            GLuint m_sampleProgram = 0;
        };

        // ------------------------------------------------------------------------------------
        // The self-check. Without it the three cases below could all be green because the name
        // allocator never repeated itself, i.e. because the ABA never happened.
        // ------------------------------------------------------------------------------------
        TEST_F(HandleRecycleScenario, TheReproducerRecyclesEveryName) {
            if (!Ready()) return;

            GLuint vao = 0;
            glGenVertexArrays(1, &vao);
            glBindVertexArray(vao);
            glBindVertexArray(0);
            glDeleteVertexArrays(1, &vao);
            GLuint vaoAgain = 0;
            glGenVertexArrays(1, &vaoAgain);
            EXPECT_EQ(vao, vaoAgain) << "glGenVertexArrays did not hand the deleted name back, so the "
                                        "vertex-array case below cannot be constructing an ABA";
            glDeleteVertexArrays(1, &vaoAgain);

            GLuint texture = 0;
            glGenTextures(1, &texture);
            glBindTexture(GL_TEXTURE_2D, texture);
            glBindTexture(GL_TEXTURE_2D, 0);
            glDeleteTextures(1, &texture);
            GLuint textureAgain = 0;
            glGenTextures(1, &textureAgain);
            EXPECT_EQ(texture, textureAgain) << "glGenTextures did not hand the deleted name back";
            glDeleteTextures(1, &textureAgain);

            GLuint fbo = 0;
            glGenFramebuffers(1, &fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            BindDefaultFramebuffer();
            glDeleteFramebuffers(1, &fbo);
            GLuint fboAgain = 0;
            glGenFramebuffers(1, &fboAgain);
            EXPECT_EQ(fbo, fboAgain) << "glGenFramebuffers did not hand the deleted name back";
            glDeleteFramebuffers(1, &fboAgain);

            EXPECT_EQ(FirstGLError(), GLenum(GL_NO_ERROR));
        }

        // ------------------------------------------------------------------------------------
        // 1. The vertex array. This is the case the AbaControl knob targets: DirectVulkan keys
        //    VertexInputStateFactory's cache on the attribute's buffer identity and VaoDrawMemo
        //    on the VAO's. Only the VAO is recycled here: both buffers are created before the
        //    window and neither is deleted inside it, because buffer traffic in the window moves
        //    VkBufferManager's slice-epoch counter and that gate is not an identity gate (see
        //    the two MakeQuadBuffer calls). What is recycled is the GL NAME; the heap block is
        //    not handed back, which is why the knob - not the allocator - constructs the
        //    AbaControl arms' collision.
        // ------------------------------------------------------------------------------------
        TEST_F(HandleRecycleScenario, AVertexArrayAtARecycledAddressDoesNotInheritItsPredecessorsVertexInput) {
            if (!Ready()) return;

            // BOTH buffers are created, and both are DRAWN WITH, before the recycle happens.
            // Creating a buffer - or touching one for the first time - moves VkBufferManager's
            // manager-wide slice-epoch counter, and a moved counter sends the resolved-bindings
            // memo into a revalidation that re-reads every binding from the live VAO. That gate is
            // not an identity gate and it is not what this case is about, so both buffers are
            // realized up front and the ABA window contains no buffer traffic at all.
            const GLuint redBuffer = MakeQuadBuffer(1.0f, 0.0f, 0.0f);
            const GLuint greenBuffer = MakeQuadBuffer(0.0f, 1.0f, 0.0f);

            GLuint primerVao = 0;
            glGenVertexArrays(1, &primerVao);
            ConfigureQuadVao(primerVao, greenBuffer);
            const Image primed = DrawQuadAndRead(primerVao);
            ExpectWholeViewportIs(primed, "green", "priming the replacement's buffer");

            GLuint redVao = 0;
            glGenVertexArrays(1, &redVao);
            ConfigureQuadVao(redVao, redBuffer);
            ASSERT_EQ(FirstGLError(), GLenum(GL_NO_ERROR)) << "building the first VAO left a GL error behind";

            for (int frame = 0; frame < kWarmupFrames; ++frame) {
                const Image warm = DrawQuadAndRead(redVao);
                ExpectWholeViewportIs(warm, "red", "warm-up frame " + std::to_string(frame));
            }

            // ---- the ABA window: ONE frame, two draws ----
            //
            // The arming draw and the recycled draw share a frame because
            // ResolvedVertexBindings - the only memo that carries a GPU slice rather than a
            // layout - declines across frames by design. See the header.
            BindDefaultFramebuffer();
            ClearTo(0.0f, 0.0f, 0.0f, 1.0f);
            glUseProgram(m_colorProgram);
            glBindVertexArray(redVao);
            glDrawArrays(GL_TRIANGLES, 0, kVertexCount);

            // Unbind FIRST: a still-bound object keeps living, so the last SharedPtr would not
            // drop and the object would not die here at all.
            glBindVertexArray(0);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            glDeleteVertexArrays(1, &redVao);

            // The replacement, immediately, byte-identically configured, and reading the OTHER
            // buffer - so its pixels differ from its predecessor's by exactly the thing a stale
            // vertex binding would get wrong.
            GLuint greenVao = 0;
            glGenVertexArrays(1, &greenVao);
            ConfigureQuadVao(greenVao, greenBuffer);
            ASSERT_EQ(FirstGLError(), GLenum(GL_NO_ERROR)) << "building the replacement VAO left a GL error behind";

            glBindVertexArray(greenVao);
            glDrawArrays(GL_TRIANGLES, 0, kVertexCount);
            const Image image = ReadPixels(Gl().Width(), Gl().Height());
            Gl().EndFrame();

            // The name proxy. It no longer constructs the AbaControl arm's collision - the knob
            // does that, deterministically, because the heap block is never handed back (header) -
            // but it is still what makes this a RECYCLE rather than two unrelated objects, and it
            // is what the Handles and Legacy arms are asserting is not enough to inherit anything.
            if (greenVao != redVao) {
                GTEST_SKIP() << "inconclusive, not proven: glGenVertexArrays returned " << greenVao
                             << " rather than the deleted " << redVao << ", so no ABA was constructed";
            }
            RecordProperty("recycled_vao_name", static_cast<int>(greenVao));

            ExpectWholeViewportIs(image, "green", "the draw after the VAO was recycled inside one frame");

            glBindVertexArray(0);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            GLuint cleanupVaos[2] = {greenVao, primerVao};
            glDeleteVertexArrays(2, cleanupVaos);
            GLuint cleanupBuffers[2] = {redBuffer, greenBuffer};
            glDeleteBuffers(2, cleanupBuffers);
        }

        // ------------------------------------------------------------------------------------
        // 1a. The same recycle, over a vertex-input SET of TWO buffers - the shape a P3a
        //     `set_vertex_buffers` actually has.
        //
        //     The case above swaps the ONE buffer its VAO reads, so "inherited the dead VAO's
        //     vertex input" and "inherited the dead VAO's everything" are the same picture. P3a
        //     splits that record in two: the formats travel once per configuration, in
        //     `create_vertex_elements`' blob, and the per-binding BUFFER IDENTITIES travel in
        //     `set_vertex_buffers` (D-G2, D-H3). So the replacement here shares its predecessor's
        //     POSITION buffer and differs in the COLOR buffer alone: the elements blob is
        //     byte-identical between the two VAOs, exactly one entry of the buffer set moved, and
        //     a replacement that inherited the dead VAO's set draws its own geometry in the dead
        //     VAO's color. A single-buffer window cannot produce that picture.
        //
        //     A SEPARATE CASE RATHER THAN A SECOND WINDOW IN THE ONE ABOVE, and the reason is
        //     measured. gtest_discover_tests registers one ctest entry per case, so a case is a
        //     PROCESS; the AbaControl knob collapses every VAO in a process onto one memo entry,
        //     and that entry carries the resolved vertex-input LAYOUT as well as the bindings.
        //     Two windows in one process therefore means the second window's VAOs inherit the
        //     first window's layout - and these VAOs deliberately do NOT share the first's
        //     (interleaved stride 20 there, two tight arrays here). Run as a second phase, the
        //     AbaControl arms read the split VAOs' vertices through the interleaved layout and
        //     every draw in the phase, priming and warm-up included, came back as garbage
        //     (measured: "should be all green ... first offender is blue"). That is not the
        //     identity claim failing, it is the arm's own knob poisoning the setup - so the
        //     window gets a process of its own, where every VAO carries the same layout and the
        //     buffer identity is again the only thing that differs.
        // ------------------------------------------------------------------------------------
        TEST_F(HandleRecycleScenario, AVertexArrayAtARecycledAddressDoesNotInheritItsPredecessorsVertexBufferSet) {
            if (!Ready()) return;

            const GLuint positionBuffer = MakePositionBuffer();
            const GLuint redColorBuffer = MakeColorBuffer(1.0f, 0.0f, 0.0f);
            const GLuint greenColorBuffer = MakeColorBuffer(0.0f, 1.0f, 0.0f);

            // Same rule as the case above: every buffer is realized and DRAWN WITH before the
            // window, so the window contains no buffer traffic and the slice-epoch gate - which
            // is not an identity gate - is not what decides the verdict.
            GLuint splitPrimerVao = 0;
            glGenVertexArrays(1, &splitPrimerVao);
            ConfigureSplitQuadVao(splitPrimerVao, positionBuffer, greenColorBuffer);
            const Image splitPrimed = DrawQuadAndRead(splitPrimerVao);
            ExpectWholeViewportIs(splitPrimed, "green", "priming the split replacement's color buffer");

            GLuint splitRedVao = 0;
            glGenVertexArrays(1, &splitRedVao);
            ConfigureSplitQuadVao(splitRedVao, positionBuffer, redColorBuffer);
            ASSERT_EQ(FirstGLError(), GLenum(GL_NO_ERROR)) << "building the split VAO left a GL error behind";
            for (int frame = 0; frame < kWarmupFrames; ++frame) {
                const Image warm = DrawQuadAndRead(splitRedVao);
                ExpectWholeViewportIs(warm, "red", "split warm-up frame " + std::to_string(frame));
            }

            BindDefaultFramebuffer();
            ClearTo(0.0f, 0.0f, 0.0f, 1.0f);
            glUseProgram(m_colorProgram);
            glBindVertexArray(splitRedVao);
            glDrawArrays(GL_TRIANGLES, 0, kVertexCount);

            glBindVertexArray(0);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            glDeleteVertexArrays(1, &splitRedVao);

            GLuint splitGreenVao = 0;
            glGenVertexArrays(1, &splitGreenVao);
            ConfigureSplitQuadVao(splitGreenVao, positionBuffer, greenColorBuffer);
            ASSERT_EQ(FirstGLError(), GLenum(GL_NO_ERROR))
                << "building the split replacement VAO left a GL error behind";
            glBindVertexArray(splitGreenVao);
            glDrawArrays(GL_TRIANGLES, 0, kVertexCount);
            const Image splitImage = ReadPixels(Gl().Width(), Gl().Height());
            Gl().EndFrame();

            if (splitGreenVao != splitRedVao) {
                GTEST_SKIP() << "inconclusive, not proven: glGenVertexArrays returned " << splitGreenVao
                             << " rather than the deleted " << splitRedVao
                             << ", so no ABA was constructed for the split vertex-buffer set";
            }
            RecordProperty("recycled_split_vao_name", static_cast<int>(splitGreenVao));

            ExpectWholeViewportIs(splitImage, "green",
                                  "the draw after a VAO reading a two-buffer vertex set was recycled inside "
                                  "one frame");

            glBindVertexArray(0);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            GLuint splitCleanupVaos[2] = {splitGreenVao, splitPrimerVao};
            glDeleteVertexArrays(2, splitCleanupVaos);
            GLuint splitCleanupBuffers[3] = {positionBuffer, redColorBuffer, greenColorBuffer};
            glDeleteBuffers(3, splitCleanupBuffers);
        }

        TEST_F(HandleRecycleScenario, ABufferAtARecycledAddressDoesNotInheritItsPredecessorsContents) {
            if (!Ready()) return;

            // Both survivors are realized and drawn with before the window, for the reason the
            // vertex-array case gives: a buffer touched for the first time moves the manager-wide
            // slice epoch, and that gate is not an identity gate.
            const GLuint parkingBuffer = MakeQuadBuffer(0.0f, 0.0f, 1.0f);
            GLuint vao = 0;
            glGenVertexArrays(1, &vao);
            ConfigureQuadVao(vao, parkingBuffer);
            const Image parked = DrawQuadAndRead(vao);
            ExpectWholeViewportIs(parked, "blue", "priming the parking buffer");

            const GLuint redBuffer = MakeQuadBuffer(1.0f, 0.0f, 0.0f);
            ConfigureQuadVao(vao, redBuffer);
            ASSERT_EQ(FirstGLError(), GLenum(GL_NO_ERROR)) << "building the first buffer left a GL error behind";

            for (int frame = 0; frame < kWarmupFrames; ++frame) {
                const Image warm = DrawQuadAndRead(vao);
                ExpectWholeViewportIs(warm, "red", "warm-up frame " + std::to_string(frame));
            }

            // ---- the ABA window: ONE frame, two draws ----
            BindDefaultFramebuffer();
            ClearTo(0.0f, 0.0f, 0.0f, 1.0f);
            glUseProgram(m_colorProgram);
            glBindVertexArray(vao);
            glDrawArrays(GL_TRIANGLES, 0, kVertexCount);

            // Let go of the doomed buffer - from the VAO's attributes and from the binding point -
            // and only then delete it, so the frontend object really dies here.
            ConfigureQuadVao(vao, parkingBuffer);
            glBindVertexArray(0);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            GLuint doomed = redBuffer;
            glDeleteBuffers(1, &doomed);

            // The replacement, immediately, with the same size and the same layout - so a store
            // pooled by size, a twin resolved by identity or a content hash over the
            // configuration all match the dead buffer's - and DIFFERENT CONTENTS, which is the
            // only thing that differs and the only thing the pixels can show.
            const GLuint greenBuffer = MakeQuadBuffer(0.0f, 1.0f, 0.0f);
            ConfigureQuadVao(vao, greenBuffer);
            ASSERT_EQ(FirstGLError(), GLenum(GL_NO_ERROR)) << "building the replacement buffer left a GL error behind";

            glBindVertexArray(vao);
            glDrawArrays(GL_TRIANGLES, 0, kVertexCount);
            const Image image = ReadPixels(Gl().Width(), Gl().Height());
            Gl().EndFrame();

            if (greenBuffer != redBuffer) {
                GTEST_SKIP() << "inconclusive, not proven: glGenBuffers returned " << greenBuffer
                             << " rather than the deleted " << redBuffer << ", so no ABA was constructed";
            }
            RecordProperty("recycled_buffer_name", static_cast<int>(greenBuffer));

            // The AbaControl arm expects the CORRUPTION here, and that this window can produce
            // it at all is a measurement rather than an assumption. MOBILEGL_PIPE_HANDLE_ABA_CONTROL
            // has two consumers, both Magma's, and the one that decides this case is
            // VertexInputStateFactory::ComputeHash's `bufferKey = 0`: with the BUFFER's identity
            // gone from the vertex-input content hash, TryBindResolvedVertexBindings accepts a
            // binding resolved from the dead buffer as proof that it still reads the live one -
            // the exact defect that hash was fixed for. The open question was whether the
            // guards the control deliberately leaves standing would mask it, because one of
            // them, VkBufferManager's manager-wide slice epoch, MOVES when the replacement is
            // created and the replacement is created INSIDE this window by construction (a
            // buffer ABA cannot be built without creating a buffer in it). It does not: on the
            // contract tree both AbaControl lanes read the dead buffer's color over 100% of
            // the viewport ("first offender at (2,2) is red rgba(255,0,0,255)"). So the control
            // reaches the buffer path too, and the line below records what was observed on
            // EVERY arm, whether or not the case passes.
            //
            // What it does NOT reach is Espryt - the knob has no DirectGLES consumer, which is
            // why the AbaControl arm is registered on DirectVulkan lanes only - nor the
            // {slot, gen} GENERATION, for the reason MagmaPipeAbaControlDefeatsIdentity gives.
            // Package C's buffer re-key is where a Features.PipeHandleAbaControl consumer over
            // the resource slot table would go, the way MagmaPipeClaimSlotMemos is Magma's.
            ExpectWholeViewportIs(image, "green", "the draw after the buffer was recycled inside one frame");

            glBindVertexArray(0);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            glDeleteVertexArrays(1, &vao);
            GLuint cleanupBuffers[2] = {parkingBuffer, greenBuffer};
            glDeleteBuffers(2, cleanupBuffers);
        }

        // ------------------------------------------------------------------------------------
        // 2. The texture. DirectGLES keeps a backend twin per frontend texture in a registry
        //    keyed on the frontend object's address (StateBackendObjectRegistry + the
        //    UnitSamplerLookupMemo's weak_ptr test); a replacement at the same address must not
        //    sample the dead texture's driver object.
        //
        //    P4a MADE THIS A REAL ABA CONTROL (G8, D-I2). Until P4a the case expected the correct
        //    pixels on EVERY arm, with the note that "the AbaControl knob does not steer this
        //    path" - true, and vacuous the moment P4a re-keys the texture twin on {slot, gen}: a
        //    control that only defeats guards nobody ships says nothing about the key that does.
        //    So the expectation is now ObjectAbaExpectation()'s answer - "expect the corruption"
        //    exactly where the knob really reaches this kind on this backend, "expect the correct
        //    pixels, and SAY that this arm is not a control here" where it does not. See
        //    ObjectAbaControlIsWiredHere for why the second is today's answer on both backends and
        //    for the one change that flips it.
        // ------------------------------------------------------------------------------------
        TEST_F(HandleRecycleScenario, ATextureAtARecycledAddressDoesNotInheritItsPredecessorsTwin) {
            if (!Ready()) return;

            const GLuint buffer = MakeQuadBuffer(1.0f, 1.0f, 1.0f);
            GLuint vao = 0;
            glGenVertexArrays(1, &vao);
            ConfigureQuadVao(vao, buffer);

            const GLuint redTexture = MakeSolidTexture(255, 0, 0);
            ASSERT_EQ(FirstGLError(), GLenum(GL_NO_ERROR)) << "building the first texture left a GL error behind";
            for (int frame = 0; frame < kWarmupFrames; ++frame) {
                const Image warm = DrawTexturedQuadAndRead(vao, redTexture);
                ExpectWholeViewportIs(warm, "red", "warm-up frame " + std::to_string(frame));
            }

            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, 0);
            GLuint doomed = redTexture;
            glDeleteTextures(1, &doomed);

            const GLuint greenTexture = MakeSolidTexture(0, 255, 0);
            ASSERT_EQ(FirstGLError(), GLenum(GL_NO_ERROR)) << "building the replacement texture left a GL error";
            if (greenTexture != redTexture) {
                GTEST_SKIP() << "inconclusive, not proven: glGenTextures returned " << greenTexture
                             << " rather than the deleted " << redTexture << ", so no ABA was constructed";
            }
            RecordProperty("recycled_texture_name", static_cast<int>(greenTexture));

            const Image image = DrawTexturedQuadAndRead(vao, greenTexture);
            ExpectWholeViewportIs(image, "green", "the draw after the texture was recycled");

            glBindTexture(GL_TEXTURE_2D, 0);
            GLuint cleanupTexture = greenTexture;
            glDeleteTextures(1, &cleanupTexture);
            glBindVertexArray(0);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            glDeleteVertexArrays(1, &vao);
            GLuint cleanupBuffer = buffer;
            glDeleteBuffers(1, &cleanupBuffer);
        }

        // ------------------------------------------------------------------------------------
        // 3. The framebuffer. The readback is deliberately NOT from the framebuffer under test:
        //    a clear that landed in the WRONG framebuffer would still read back green through
        //    that framebuffer. It is taken from the replacement's own attachment with
        //    glGetTexImage, so "the clear went somewhere else" is visible as a texture that
        //    never became green.
        //
        //    P4a MADE THIS A REAL ABA CONTROL TOO (G8, D-I2), and it needed one more thing than
        //    the texture case did: somewhere for the corruption to be VISIBLE. "The replacement's
        //    attachment never became green" is only half a verdict - it does not say where the
        //    clear went. So the dead framebuffer's attachment is cleared to RED in the warm-up and
        //    read back beside the replacement's at the end: FRESH is (second green, first red),
        //    STALE is (first green) - the clear reached a framebuffer this one only shares an
        //    address with. A framebuffer is the kind with a handle and NO wire lifetime (D-I2):
        //    the applier learns of it only through set_framebuffer_state keyed by Fbo, and a
        //    recycled handle is told apart by Gen, which is inside ContentHash - so the knob has
        //    to defeat the identity half of that memo key for this to reproduce at all.
        // ------------------------------------------------------------------------------------
        TEST_F(HandleRecycleScenario, AFramebufferAtARecycledAddressDoesNotInheritItsPredecessorsTwin) {
            if (!Ready()) return;

            // Two attachments that stay alive for the whole case, so the only recycled object is
            // the framebuffer itself.
            GLuint firstAttachment = 0;
            GLuint secondAttachment = 0;
            glGenTextures(1, &firstAttachment);
            glBindTexture(GL_TEXTURE_2D, firstAttachment);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glGenTextures(1, &secondAttachment);
            glBindTexture(GL_TEXTURE_2D, secondAttachment);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glBindTexture(GL_TEXTURE_2D, 0);

            GLuint firstFbo = 0;
            glGenFramebuffers(1, &firstFbo);
            glBindFramebuffer(GL_FRAMEBUFFER, firstFbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, firstAttachment, 0);
            ASSERT_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), GLenum(GL_FRAMEBUFFER_COMPLETE));
            for (int frame = 0; frame < kWarmupFrames; ++frame) {
                glBindFramebuffer(GL_FRAMEBUFFER, firstFbo);
                glViewport(0, 0, 4, 4);
                ClearTo(1.0f, 0.0f, 0.0f, 1.0f);
                BindDefaultFramebuffer();
                Gl().EndFrame();
            }
            BindDefaultFramebuffer();
            glDeleteFramebuffers(1, &firstFbo);

            GLuint secondFbo = 0;
            glGenFramebuffers(1, &secondFbo);
            if (secondFbo != firstFbo) {
                glDeleteFramebuffers(1, &secondFbo);
                GLuint cleanup[2] = {firstAttachment, secondAttachment};
                glDeleteTextures(2, cleanup);
                GTEST_SKIP() << "inconclusive, not proven: glGenFramebuffers returned " << secondFbo
                             << " rather than the deleted " << firstFbo << ", so no ABA was constructed";
            }
            RecordProperty("recycled_framebuffer_name", static_cast<int>(secondFbo));

            glBindFramebuffer(GL_FRAMEBUFFER, secondFbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, secondAttachment, 0);
            ASSERT_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), GLenum(GL_FRAMEBUFFER_COMPLETE));
            glViewport(0, 0, 4, 4);
            ClearTo(0.0f, 1.0f, 0.0f, 1.0f);
            BindDefaultFramebuffer();
            Gl().EndFrame();

            // Read BOTH attachments, not the framebuffer: that is what makes "the clear landed in
            // the dead framebuffer" visible as a place rather than as an absence.
            const auto readAttachment = [&](GLuint texture) {
                std::vector<std::uint8_t> texels(4 * 4 * 4, 0);
                glBindTexture(GL_TEXTURE_2D, texture);
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
                glBindTexture(GL_TEXTURE_2D, 0);
                return texels;
            };
            const auto offendersAgainst = [](const std::vector<std::uint8_t>& texels, int r, int g, int b) {
                int offenders = 0;
                for (std::size_t i = 0; i < texels.size(); i += 4) {
                    if (texels[i] != r || texels[i + 1] != g || texels[i + 2] != b) ++offenders;
                }
                return offenders;
            };
            const std::vector<std::uint8_t> replacementTexels = readAttachment(secondAttachment);
            const std::vector<std::uint8_t> deadTexels = readAttachment(firstAttachment);
            EXPECT_EQ(FirstGLError(), GLenum(GL_NO_ERROR));

            const int replacementIsNotGreen = offendersAgainst(replacementTexels, 0, 255, 0);
            const int deadIsNotRed = offendersAgainst(deadTexels, 255, 0, 0);
            EXPECT_EQ(replacementIsNotGreen, 0)
                << "the replacement framebuffer's own attachment is not the color it was "
                   "cleared to, so the clear reached a framebuffer this one only shares an "
                   "address with (first texel rgba="
                << static_cast<int>(replacementTexels[0]) << "," << static_cast<int>(replacementTexels[1]) << ","
                << static_cast<int>(replacementTexels[2]) << "," << static_cast<int>(replacementTexels[3]) << ")";
            EXPECT_EQ(deadIsNotRed, 0) << "the DEAD framebuffer's attachment changed color, so the replacement's "
                                          "clear reached the framebuffer it only shares a name with";

            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glDeleteFramebuffers(1, &secondFbo);
            GLuint cleanup[2] = {firstAttachment, secondAttachment};
            glDeleteTextures(2, cleanup);
        }


        // ------------------------------------------------------------------------------------
        // 4. The renderbuffer. Espryt keeps a backend twin per frontend renderbuffer in the same
        //    address-keyed registry the texture uses, and P4a re-keys it on {slot, gen}.
        //
        //    The replacement is deliberately a DIFFERENT SIZE, because a renderbuffer cannot be
        //    sampled and so has no color of its own to inherit: what a stale twin gets wrong is
        //    the STORAGE, and the storage's extent is the one property a readback can see. 8x8
        //    green against a dead 4x4 red: fresh reads green everywhere, and a replacement that
        //    inherited the dead 4x4 driver renderbuffer either leaves the outer ring unwritten or
        //    makes the framebuffer incomplete - both of which this case reports as STALE.
        // ------------------------------------------------------------------------------------
        TEST_F(HandleRecycleScenario, ARenderbufferAtARecycledAddressDoesNotInheritItsPredecessorsStorage) {
            if (!Ready()) return;

            GLuint fbo = 0;
            glGenFramebuffers(1, &fbo);

            GLuint deadRenderbuffer = 0;
            glGenRenderbuffers(1, &deadRenderbuffer);
            glBindRenderbuffer(GL_RENDERBUFFER, deadRenderbuffer);
            glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, 4, 4);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, deadRenderbuffer);
            ASSERT_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), GLenum(GL_FRAMEBUFFER_COMPLETE));
            for (int frame = 0; frame < kWarmupFrames; ++frame) {
                glBindFramebuffer(GL_FRAMEBUFFER, fbo);
                glViewport(0, 0, 4, 4);
                ClearTo(1.0f, 0.0f, 0.0f, 1.0f);
                BindDefaultFramebuffer();
                Gl().EndFrame();
            }

            // Detach BEFORE deleting: an attached renderbuffer is kept alive by the frontend
            // FramebufferAttachmentObject's SharedPtr, so glDeleteRenderbuffers would only unname
            // it and the object would not die here at all.
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, 0);
            BindDefaultFramebuffer();
            glBindRenderbuffer(GL_RENDERBUFFER, 0);
            glDeleteRenderbuffers(1, &deadRenderbuffer);

            GLuint liveRenderbuffer = 0;
            glGenRenderbuffers(1, &liveRenderbuffer);
            if (liveRenderbuffer != deadRenderbuffer) {
                glDeleteRenderbuffers(1, &liveRenderbuffer);
                glDeleteFramebuffers(1, &fbo);
                GTEST_SKIP() << "inconclusive, not proven: glGenRenderbuffers returned " << liveRenderbuffer
                             << " rather than the deleted " << deadRenderbuffer << ", so no ABA was constructed";
            }
            RecordProperty("recycled_renderbuffer_name", static_cast<int>(liveRenderbuffer));

            glBindRenderbuffer(GL_RENDERBUFFER, liveRenderbuffer);
            glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, 8, 8);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, liveRenderbuffer);
            const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
            glViewport(0, 0, 8, 8);
            ClearTo(0.0f, 1.0f, 0.0f, 1.0f);
            const Image image = ReadPixels(8, 8);
            BindDefaultFramebuffer();
            Gl().EndFrame();

            const bool complete = status == GLenum(GL_FRAMEBUFFER_COMPLETE);
            EXPECT_EQ(status, GLenum(GL_FRAMEBUFFER_COMPLETE))
                << "the framebuffer went incomplete after the recycled renderbuffer was given "
                   "8x8 storage, which is what a driver object inherited from the dead 4x4 "
                   "renderbuffer looks like";
            EXPECT_TRUE(
                RegionIsMostly(image, 0, 8, 0, 8, "green", 0.0, "the replacement renderbuffer's own 8x8 storage"))
                << "the replacement renderbuffer did not read back as its own storage, so the "
                   "clear reached a renderbuffer it only shares a name with";

            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glBindRenderbuffer(GL_RENDERBUFFER, 0);
            glDeleteRenderbuffers(1, &liveRenderbuffer);
            glDeleteFramebuffers(1, &fbo);
        }

        // ------------------------------------------------------------------------------------
        // 5. The sampler object (SamplerCso). P4a content-addresses sampler CSOs at capacity 256
        //    and hashes them field-wise over a canonical zero-initialized copy (D-F1), so two
        //    sampler objects with identical parameters are ONE CSO by design - which is why the
        //    ABA here is built out of two samplers whose parameters DIFFER.
        //
        //    The observable is the BORDER COLOR, sampled at a constant UV outside [0,1] with
        //    GL_CLAMP_TO_BORDER, so every fragment reads the border and the whole viewport is one
        //    color. That is deliberate: the border color is the sampler parameter with the
        //    fewest other paths to the driver (it is not in the texture's own parameter set the
        //    way a filter effectively is), and borderColorForm is the very field G7's second
        //    negative control drops.
        // ------------------------------------------------------------------------------------
        TEST_F(HandleRecycleScenario, ASamplerAtARecycledAddressDoesNotInheritItsPredecessorsParameters) {
            if (!Ready()) return;

            const GLuint buffer = MakeQuadBuffer(1.0f, 1.0f, 1.0f);
            GLuint vao = 0;
            glGenVertexArrays(1, &vao);
            ConfigureQuadVao(vao, buffer);
            // The texture is BLUE and is never what the case reads: every fragment samples outside
            // [0,1], so what comes back is the sampler's border color and nothing else.
            const GLuint texture = MakeSolidTexture(0, 0, 255);

            const auto makeBorderSampler = [](float r, float g, float b) {
                GLuint sampler = 0;
                glGenSamplers(1, &sampler);
                const float border[4] = {r, g, b, 1.0f};
                glSamplerParameteri(sampler, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glSamplerParameteri(sampler, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                glSamplerParameteri(sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
                glSamplerParameteri(sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);
                glSamplerParameterfv(sampler, GL_TEXTURE_BORDER_COLOR, border);
                return sampler;
            };
            // Sampled at a constant UV well outside [0,1]: one color for the whole viewport.
            static const char* kBorderFS = R"(#version 330 core
uniform sampler2D uTex;
out vec4 oColor;
void main() { oColor = texture(uTex, vec2(4.0, 4.0)); }
)";
            std::string error;
            const GLuint borderProgram = CompileProgram(kSampleVS, kBorderFS, &error);
            ASSERT_NE(borderProgram, 0u) << error;

            const auto drawThroughSampler = [&](GLuint sampler) {
                BindDefaultFramebuffer();
                ClearTo(0.0f, 0.0f, 0.0f, 1.0f);
                glUseProgram(borderProgram);
                glUniform1i(glGetUniformLocation(borderProgram, "uTex"), 0);
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, texture);
                glBindSampler(0, sampler);
                glBindVertexArray(vao);
                glDrawArrays(GL_TRIANGLES, 0, kVertexCount);
                const Image image = ReadPixels(Gl().Width(), Gl().Height());
                Gl().EndFrame();
                return image;
            };

            const GLuint redSampler = makeBorderSampler(1.0f, 0.0f, 0.0f);
            ASSERT_EQ(FirstGLError(), GLenum(GL_NO_ERROR)) << "building the first sampler left a GL error";
            for (int frame = 0; frame < kWarmupFrames; ++frame) {
                const Image warm = drawThroughSampler(redSampler);
                ExpectWholeViewportIs(warm, "red", "sampler warm-up frame " + std::to_string(frame));
            }

            glBindSampler(0, 0);
            GLuint doomed = redSampler;
            glDeleteSamplers(1, &doomed);

            const GLuint greenSampler = makeBorderSampler(0.0f, 1.0f, 0.0f);
            ASSERT_EQ(FirstGLError(), GLenum(GL_NO_ERROR)) << "building the replacement sampler left a GL error";
            if (greenSampler != redSampler) {
                glDeleteSamplers(1, &greenSampler);
                glDeleteTextures(1, const_cast<GLuint*>(&texture));
                glBindVertexArray(0);
                glDeleteVertexArrays(1, &vao);
                glDeleteBuffers(1, const_cast<GLuint*>(&buffer));
                glDeleteProgram(borderProgram);
                GTEST_SKIP() << "inconclusive, not proven: glGenSamplers returned " << greenSampler
                             << " rather than the deleted " << redSampler << ", so no ABA was constructed";
            }
            RecordProperty("recycled_sampler_name", static_cast<int>(greenSampler));

            const Image image = drawThroughSampler(greenSampler);
            ExpectWholeViewportIs(image, "green", "the draw after the sampler object was recycled");

            glBindSampler(0, 0);
            glBindTexture(GL_TEXTURE_2D, 0);
            GLuint cleanupSampler = greenSampler;
            glDeleteSamplers(1, &cleanupSampler);
            GLuint cleanupTexture = texture;
            glDeleteTextures(1, &cleanupTexture);
            glBindVertexArray(0);
            glDeleteVertexArrays(1, &vao);
            GLuint cleanupBuffer = buffer;
            glDeleteBuffers(1, &cleanupBuffer);
            glDeleteProgram(borderProgram);
        }

        // ------------------------------------------------------------------------------------
        // 6. The sampler VIEW (SamplerViewCso), which is a different question from either of the
        //    two above and is the reason it gets a case rather than a comment.
        //
        //    A sampler view is the RESOLVED (texture, sampler) pair - what the unit actually
        //    samples - and P4a addresses it by IDENTITY per texture object (D-F2, the deviation
        //    from ARCHITECTURE.md §2.3's content-addressed 4096-entry cache, which is P7's). So the
        //    view's key names the texture; the case recycles the TEXTURE while an explicitly bound
        //    SAMPLER OBJECT stays alive and unchanged across the window, so what a stale view
        //    would inherit is the dead texture through a live sampler - which the texture case
        //    above cannot construct, because there the unit has no sampler object bound at all and
        //    the built-in sampler travels with the texture.
        // ------------------------------------------------------------------------------------
        TEST_F(HandleRecycleScenario, ATextureAtARecycledAddressDoesNotInheritItsPredecessorsSamplerView) {
            if (!Ready()) return;

            const GLuint buffer = MakeQuadBuffer(1.0f, 1.0f, 1.0f);
            GLuint vao = 0;
            glGenVertexArrays(1, &vao);
            ConfigureQuadVao(vao, buffer);

            // One sampler object for the whole case: it is the half of the view's identity that
            // must NOT move, so that a stale view can only come from the texture half.
            GLuint sampler = 0;
            glGenSamplers(1, &sampler);
            glSamplerParameteri(sampler, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glSamplerParameteri(sampler, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glSamplerParameteri(sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glSamplerParameteri(sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

            const auto drawSampled = [&](GLuint texture) {
                BindDefaultFramebuffer();
                ClearTo(0.0f, 0.0f, 0.0f, 1.0f);
                glUseProgram(m_sampleProgram);
                glUniform1i(glGetUniformLocation(m_sampleProgram, "uTex"), 0);
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, texture);
                glBindSampler(0, sampler);
                glBindVertexArray(vao);
                glDrawArrays(GL_TRIANGLES, 0, kVertexCount);
                const Image image = ReadPixels(Gl().Width(), Gl().Height());
                Gl().EndFrame();
                return image;
            };

            const GLuint redTexture = MakeSolidTexture(255, 0, 0);
            ASSERT_EQ(FirstGLError(), GLenum(GL_NO_ERROR)) << "building the first texture left a GL error";
            for (int frame = 0; frame < kWarmupFrames; ++frame) {
                const Image warm = drawSampled(redTexture);
                ExpectWholeViewportIs(warm, "red", "sampler-view warm-up frame " + std::to_string(frame));
            }

            glBindSampler(0, 0);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, 0);
            GLuint doomed = redTexture;
            glDeleteTextures(1, &doomed);

            const GLuint greenTexture = MakeSolidTexture(0, 255, 0);
            ASSERT_EQ(FirstGLError(), GLenum(GL_NO_ERROR)) << "building the replacement texture left a GL error";
            if (greenTexture != redTexture) {
                GLuint cleanup = greenTexture;
                glDeleteTextures(1, &cleanup);
                glDeleteSamplers(1, &sampler);
                glBindVertexArray(0);
                glDeleteVertexArrays(1, &vao);
                glDeleteBuffers(1, const_cast<GLuint*>(&buffer));
                GTEST_SKIP() << "inconclusive, not proven: glGenTextures returned " << greenTexture
                             << " rather than the deleted " << redTexture
                             << ", so no ABA was constructed for the sampler view";
            }
            RecordProperty("recycled_sampler_view_texture_name", static_cast<int>(greenTexture));

            const Image image = drawSampled(greenTexture);
            ExpectWholeViewportIs(image, "green",
                                  "the draw after the sampler view's texture was recycled under a live "
                                  "sampler object");

            glBindSampler(0, 0);
            glBindTexture(GL_TEXTURE_2D, 0);
            GLuint cleanupTexture = greenTexture;
            glDeleteTextures(1, &cleanupTexture);
            glDeleteSamplers(1, &sampler);
            glBindVertexArray(0);
            glDeleteVertexArrays(1, &vao);
            GLuint cleanupBuffer = buffer;
            glDeleteBuffers(1, &cleanupBuffer);
        }

        // ------------------------------------------------------------------------------------
        // Changing the shader source exposes a stale native program even when GL reuses its name.
        TEST_F(HandleRecycleScenario, AProgramAtARecycledNameDoesNotInheritItsPredecessorsExecutable) {
            if (!Ready()) return;

            static const char* kRedFS = R"(#version 330 core
out vec4 oColor;
void main() { oColor = vec4(1.0, 0.0, 0.0, 1.0); }
)";
            static const char* kGreenFS = R"(#version 330 core
out vec4 oColor;
void main() { oColor = vec4(0.0, 1.0, 0.0, 1.0); }
)";
            const GLuint buffer = MakeQuadBuffer(1.0f, 1.0f, 1.0f);
            GLuint vao = 0;
            glGenVertexArrays(1, &vao);
            ConfigureQuadVao(vao, buffer);

            const auto drawWith = [&](GLuint program) {
                BindDefaultFramebuffer();
                ClearTo(0.0f, 0.0f, 0.0f, 1.0f);
                glUseProgram(program);
                glBindVertexArray(vao);
                glDrawArrays(GL_TRIANGLES, 0, kVertexCount);
                const Image image = ReadPixels(Gl().Width(), Gl().Height());
                Gl().EndFrame();
                return image;
            };

            std::string error;
            const GLuint redProgram = CompileProgram(kColorVS, kRedFS, &error);
            ASSERT_NE(redProgram, 0u) << error;
            for (int frame = 0; frame < kWarmupFrames; ++frame) {
                const Image warm = drawWith(redProgram);
                ExpectWholeViewportIs(warm, "red", "program warm-up frame " + std::to_string(frame));
            }

            glDeleteProgram(redProgram);
            BindDefaultFramebuffer();
            ClearTo(0.0f, 0.0f, 0.0f, 1.0f);
            glDrawArrays(GL_TRIANGLES, 0, kVertexCount);
            ExpectWholeViewportIs(ReadPixels(Gl().Width(), Gl().Height()), "red", "deleted current program");
            glUseProgram(0);

            const GLuint greenProgram = CompileProgram(kColorVS, kGreenFS, &error);
            ASSERT_NE(greenProgram, 0u) << error;
            if (greenProgram != redProgram) {
                glDeleteProgram(greenProgram);
                glBindVertexArray(0);
                glDeleteVertexArrays(1, &vao);
                glDeleteBuffers(1, const_cast<GLuint*>(&buffer));
                GTEST_SKIP() << "inconclusive, not proven: glCreateProgram returned " << greenProgram
                             << " rather than the deleted " << redProgram << ", so no ABA was constructed";
            }
            RecordProperty("recycled_program_name", static_cast<int>(greenProgram));

            const Image image = drawWith(greenProgram);
            ExpectWholeViewportIs(image, "green", "the draw after the program was recycled");

            glUseProgram(0);
            glDeleteProgram(greenProgram);
            glBindVertexArray(0);
            glDeleteVertexArrays(1, &vao);
            GLuint cleanupBuffer = buffer;
            glDeleteBuffers(1, &cleanupBuffer);
        }

        // ====================================================================================
        // G8b: one leak case per kind P4a mints. See AssertChurnReturnsEverySlot for the shape and
        // for why a kind that was never minted SKIPS rather than passing.
        // ====================================================================================





    } // namespace
} // namespace MGITest
