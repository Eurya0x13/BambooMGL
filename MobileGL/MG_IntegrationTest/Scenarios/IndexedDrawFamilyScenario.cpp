// MobileGL - MobileGL/MG_IntegrationTest/Scenarios/IndexedDrawFamilyScenario.cpp
// Copyright (c) 2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header
//
// Scenario - THE DRAW FAMILY P5b's d1 PUTS ON THE WIRE (§2 d1): one
// VBO, one EBO, one program, one VAO, and one picture per draw entry point whose correctness
// DEPENDS on the fields that entry point adds to draw_vbo. Two quads live in the vertex buffer,
// a left one and a right one, and every case draws exactly one of them or both through a
// different entry point:
//
//   glDrawElements                    the element-buffer offset (Start = offset / IndexSize)
//   glDrawElements, no EBO bound      a CLIENT index array - the kDrawHasUserIndices span the
//                                     client stages into SEG_STAGE (the P8 resolve-on-client
//                                     rule, applied by d1)
//   glDrawElementsBaseVertex          IndexBias: the same six indices land on the other quad
//   glDrawRangeElements               kDrawHasIndexRange with MinIndex / MaxIndex
//   glDrawElementsInstancedBaseVertex InstanceCount: the Minecraft trace's own slot
//                                     (improved-transparency-minecraft-26.3 first-stops here)
//   glMultiDrawElementsBaseVertex     NumDraws = 2 with a per-range base vertex
//   glMultiDrawArrays                 NumDraws = 2, arrays
//   glMultiDrawElementsIndirect       kDrawIsIndirect, the MGPDrawIndirect second tail
//
// It is an ORDINARY GL scenario and runs in every lane; the DirectGLES.Split. entries run the
// same bodies under MOBILEGL_TRANSPORT=inproc, where a field that did not cross is a wrong
// picture (the other quad, or no quad) rather than a green. The harness destructor's emit-seq
// check (ScenarioFixture.h) is the statement that records crossed at all; the boxes below are
// the statement that the RIGHT fields crossed.
//
// No glFlush anywhere, for TriangleScenario's reason (its header, point 2): glReadPixels is the
// ordering point on both backends and the SEG_REPLY round trip under split.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "../Harness/HeadlessGL.h"
#include "../Harness/PersistentMapPeek.h"
#include <MG_Backend/DirectGLES/ManagersInternal.h>
#include <MG_Backend/IndexedDrawBatch.h>
#include <MG_State/GLState/Core.h>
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

        // gl_InstanceID shifts a quad one full quad-width to the right per instance, so the
        // second instance of the LEFT quad lands exactly on the RIGHT quad's box: an instance
        // count that did not cross draws one quad, one that did draws two.
        constexpr const char* kVertexSource = R"(#version 330 core
layout(location = 0) in vec2 aPos;
void main() {
    gl_Position = vec4(aPos.x + float(gl_InstanceID), aPos.y, 0.0, 1.0);
}
)";

        constexpr const char* kFragmentSource = R"(#version 330 core
out vec4 oColor;
void main() { oColor = vec4(0.0, 1.0, 0.0, 1.0); }
)";

        struct Vertex {
            float x, y;
        };

        // Vertices 0..3: the LEFT quad's corners; 4..7: the RIGHT quad's corners (for the
        // indexed draws). Vertices 8..13 and 14..19: the same two quads as six vertices each
        // (for the arrays draws). x spans [-0.9, -0.1] and [0.1, 0.9]; y spans [-0.8, 0.8].
        constexpr Vertex kVertices[20] = {
            {-0.9f, -0.8f}, {-0.1f, -0.8f}, {-0.1f, 0.8f},  {-0.9f, 0.8f}, // 0..3 left
            {0.1f, -0.8f},  {0.9f, -0.8f},  {0.9f, 0.8f},   {0.1f, 0.8f},  // 4..7 right
            {-0.9f, -0.8f}, {-0.1f, -0.8f}, {-0.1f, 0.8f},                 // 8..13 left, arrays
            {-0.1f, 0.8f},  {-0.9f, 0.8f},  {-0.9f, -0.8f}, {0.1f, -0.8f},
            {0.9f, -0.8f},  {0.9f, 0.8f}, // 14..19 right, arrays
            {0.9f, 0.8f},   {0.1f, 0.8f},   {0.1f, -0.8f},
        };

        // Indices 0..5 draw the left quad; 6..11 draw the right one. GL_UNSIGNED_SHORT, so the
        // second run starts at BYTE offset 12 and Start = 6 on the wire.
        constexpr std::uint16_t kIndices[12] = {0, 1, 2, 2, 3, 0, 4, 5, 6, 6, 7, 4};
        constexpr GLsizeiptr kRightRunByteOffset = 6 * sizeof(std::uint16_t);

        struct DrawElementsIndirectCommand {
            std::uint32_t count, instanceCount, firstIndex, baseVertex, baseInstance;
        };

        class IndexedDrawFamilyScenario : public ScenarioTest {
        protected:
            void SetUp() override {
                ScenarioTest::SetUp();
                if (!Ready()) return;

                std::string error;
                m_program = CompileProgram(kVertexSource, kFragmentSource, &error);
                ASSERT_NE(m_program, 0u) << error;

                glGenVertexArrays(1, &m_vao);
                glBindVertexArray(m_vao);
                glGenBuffers(1, &m_vbo);
                glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
                glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(sizeof(kVertices)), kVertices, GL_STATIC_DRAW);
                glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), nullptr);
                glEnableVertexAttribArray(0);
                glGenBuffers(1, &m_ebo);
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_ebo);
                glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(sizeof(kIndices)), kIndices, GL_STATIC_DRAW);
                ASSERT_EQ(FirstGLError(), 0u) << "building the VBO, the EBO and the VAO";
            }

            void TearDown() override {
                if (!Ready() || IsSkipped()) return;
                glBindVertexArray(0);
                glBindBuffer(GL_ARRAY_BUFFER, 0);
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
                glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
                if (m_indirect != 0) glDeleteBuffers(1, &m_indirect);
                if (m_ebo != 0) glDeleteBuffers(1, &m_ebo);
                if (m_vbo != 0) glDeleteBuffers(1, &m_vbo);
                if (m_vao != 0) glDeleteVertexArrays(1, &m_vao);
                if (m_program != 0) glDeleteProgram(m_program);
                m_indirect = m_ebo = m_vbo = m_vao = m_program = 0;
            }

            // Clear to blue, run `draw`, read back. The draw is the ONLY thing that differs
            // between the cases.
            template <class Draw>
            Image ClearThenDrawThenRead(Draw draw) {
                HeadlessGL& gl = Gl();
                BindDefaultFramebuffer();
                glViewport(0, 0, gl.Width(), gl.Height());
                glDisable(GL_SCISSOR_TEST);
                glDisable(GL_DEPTH_TEST);
                ClearTo(0.0f, 0.0f, 1.0f, 1.0f);
                glUseProgram(m_program);
                glBindVertexArray(m_vao);
                draw();
                return ReadPixels(gl.Width(), gl.Height());
            }

            // The interior of the left quad, of the right quad, and the bottom-left corner
            // that no quad covers (it carries the clear).
            void ExpectLeft(const Image& image, const char* color, const std::string& when) {
                const int w = image.Width();
                const int h = image.Height();
                EXPECT_TRUE(RegionIsMostly(image, (w * 20) / 100, (w * 30) / 100, (h * 40) / 100, (h * 60) / 100, color,
                                           0.0, when + " (left quad)"));
            }
            void ExpectRight(const Image& image, const char* color, const std::string& when) {
                const int w = image.Width();
                const int h = image.Height();
                EXPECT_TRUE(RegionIsMostly(image, (w * 70) / 100, (w * 80) / 100, (h * 40) / 100, (h * 60) / 100, color,
                                           0.0, when + " (right quad)"));
            }
            void ExpectCorner(const Image& image, const char* color, const std::string& when) {
                const int w = image.Width();
                const int h = image.Height();
                EXPECT_TRUE(RegionIsMostly(image, 0, (w * 3) / 100, 0, (h * 3) / 100, color, 0.0,
                                           when + " (corner, the clear)"));
            }

            unsigned int m_program = 0;
            unsigned int m_vao = 0;
            unsigned int m_vbo = 0;
            unsigned int m_ebo = 0;
            unsigned int m_indirect = 0;
        };

    } // namespace

#if !defined(__ANDROID__)
    TEST_F(IndexedDrawFamilyScenario, PersistentReadMapsShareOneDriverWaitPerBarrier) {
        if (!Ready()) GTEST_SKIP();
        namespace GLES = MobileGL::MG_Backend::DirectGLES;
        if (!GLES::g_GLESCapabilities.SupportsPersistentMapping || !GLES::g_GLESFuncs.glBufferStorageEXT)
            GTEST_SKIP() << "Persistent mapping unavailable";
        static decltype(GLES::g_GLESFuncs.glFinish) finish;
        static unsigned waits;
        finish = GLES::g_GLESFuncs.glFinish;
        struct Maps {
            GLuint ids[4]{};
            ~Maps() {
                GLES::g_GLESFuncs.glFinish = finish;
                glDeleteBuffers(4, ids);
            }
        } maps;
        glGenBuffers(4, maps.ids);
        constexpr GLbitfield flags = GL_MAP_READ_BIT | GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
        for (auto id : maps.ids) {
            glBindBuffer(GL_ARRAY_BUFFER, id);
            glBufferStorage(GL_ARRAY_BUFFER, 256, nullptr, flags);
            ASSERT_NE(glMapBufferRange(GL_ARRAY_BUFFER, 0, 256, flags), nullptr);
            const auto& buffer = MobileGL::MG_State::pGLContext->GetBufferObject(id);
            if (!buffer->IsBackendPersistentMapped()) GTEST_SKIP() << "Using shadow mapping";
            buffer->MarkGpuWritten();
        }
        waits = 0;
        GLES::g_GLESFuncs.glFinish = [] {
            ++waits;
            finish();
        };
        glMemoryBarrier(GL_CLIENT_MAPPED_BUFFER_BARRIER_BIT);
        EXPECT_EQ(waits, 1u);
        for (auto id : maps.ids)
            EXPECT_FALSE(MobileGL::MG_State::pGLContext->GetBufferObject(id)->HasOutstandingGpuWrite());
        glMemoryBarrier(GL_CLIENT_MAPPED_BUFFER_BARRIER_BIT);
        EXPECT_EQ(waits, 1u);
        for (auto id : maps.ids) {
            glBindBuffer(GL_ARRAY_BUFFER, id);
            EXPECT_EQ(glUnmapBuffer(GL_ARRAY_BUFFER), GL_TRUE);
        }
        EXPECT_EQ(FirstGLError(), 0u);
    }

    TEST_F(IndexedDrawFamilyScenario, FullUploadRingPreservesLiveSlotsAndFallsBackWithoutFinishing) {
        if (!Ready()) GTEST_SKIP();
        namespace GLES = MobileGL::MG_Backend::DirectGLES;
        namespace Buffers = GLES::BufferImpl;
        if (!Buffers::UboRingAvailable()) GTEST_SKIP() << "Persistent rings unavailable";
        Buffers::PersistentRing ring{};
        ring.initialBytes = ring.maxBytes = 1024;
        ring.fixedAlignment = 64;
        ring.store.contextGeneration = Buffers::g_bufferContextGeneration;
        ring.store.id = 1;
        ring.store.alignment = 64;
        ring.store.size = 1024;
        ring.store.head = 960;
        ring.store.tail = 64;
        struct Restore {
            decltype(GLES::g_GLESFuncs.glFinish) finish = GLES::g_GLESFuncs.glFinish;
            ~Restore() { GLES::g_GLESFuncs.glFinish = finish; }
        } restore;
        static unsigned finishes;
        finishes = 0;
        GLES::g_GLESFuncs.glFinish = [] { ++finishes; };
        MobileGL::SizeT offset = 99;
        EXPECT_FALSE(Buffers::RingAllocate(ring, 128, offset));
        EXPECT_EQ(finishes, 0u);
        EXPECT_EQ(ring.store.head, 960u);
        EXPECT_EQ(ring.store.tail, 64u);
        EXPECT_EQ(offset, 99u);
        EXPECT_TRUE(Buffers::RingAllocate(ring, 64, offset));
        EXPECT_EQ(offset, 960u);
        EXPECT_TRUE(Buffers::RingAllocate(ring, 64, offset));
        EXPECT_EQ(offset, 0u);
        EXPECT_FALSE(Buffers::RingAllocate(ring, 1025, offset));
        EXPECT_FALSE(Buffers::RingAllocate(ring, ~MobileGL::SizeT{0}, offset));
        EXPECT_EQ(finishes, 0u);
        EXPECT_EQ(ring.store.head, 1088u);
        EXPECT_EQ(ring.store.tail, 64u);
    }
#endif

    TEST_F(IndexedDrawFamilyScenario, DrawAndClearDeferAnIndependentReadFramebufferUntilReadPixels) {
        if (!Ready()) GTEST_SKIP();
        namespace GLES = MobileGL::MG_Backend::DirectGLES;
        BindDefaultFramebuffer();
        glUseProgram(m_program);
        glBindVertexArray(m_vao);
        GLuint texture = 0, readFbo = 0;
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        const std::array<GLubyte, 4> red{255, 0, 0, 255};
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, red.data());
        glGenFramebuffers(1, &readFbo);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, readFbo);
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, texture, 0);
        glReadBuffer(GL_COLOR_ATTACHMENT1);
        ASSERT_EQ(FirstGLError(), GL_NO_ERROR);

        struct Hook {
            decltype(GLES::g_GLESFuncs.glBindFramebuffer) bind = GLES::g_GLESFuncs.glBindFramebuffer;
            unsigned readBinds = 0;
            ~Hook() { GLES::g_GLESFuncs.glBindFramebuffer = bind; }
        } hook;
        static Hook* active = nullptr;
        active = &hook;
        GLES::g_GLESFuncs.glBindFramebuffer = +[](GLenum target, GLuint id) {
            if (target != GL_DRAW_FRAMEBUFFER && id) ++active->readBinds;
            active->bind(target, id);
        };
        GLuint alternate = 0;
        glGenBuffers(1, &alternate);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, alternate);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(kIndices), kIndices, GL_STATIC_DRAW);
        ClearTo(0, 0, 1, 1);
        glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_ebo);
        glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
        namespace Batch = BambooMGL_Backend::IndexedDrawBatch;
        EXPECT_TRUE(Batch::Current().nativeBindingsReady);
        MobileGL::Uint64 hits = 0;
        Batch::Current().incrementalDrawCount = &hits;
        for (int i = 0; i < 256; ++i) {
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, (i & 1) ? m_ebo : alternate);
            glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
        }
        Batch::Current().incrementalDrawCount = nullptr;
        RecordProperty("deferred_read_hits", std::to_string(hits));
        EXPECT_EQ(hits, 256u);
        EXPECT_EQ(hook.readBinds, 0u);
        std::array<GLubyte, 4> pixel{};
        glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
        EXPECT_EQ(hook.readBinds, 1u);
        EXPECT_EQ(pixel, red);
        BindDefaultFramebuffer();
        ExpectLeft(ReadPixels(Gl().Width(), Gl().Height()), "green", "independent draw framebuffer");
        EXPECT_EQ(FirstGLError(), GL_NO_ERROR);
        glDeleteBuffers(1, &alternate);
        glDeleteFramebuffers(1, &readFbo);
        glDeleteTextures(1, &texture);
    }

    TEST_F(IndexedDrawFamilyScenario, ASharedLayoutSwitchesVertexAndElementBuffers) {
        if (!Ready()) GTEST_SKIP();
        namespace GLES = MobileGL::MG_Backend::DirectGLES;
        ASSERT_TRUE(GLES::g_GLESCapabilities.SupportsVertexBinding);
        struct Hooks {
            decltype(GLES::g_GLESFuncs.glVertexAttribFormat) format = GLES::g_GLESFuncs.glVertexAttribFormat;
            decltype(GLES::g_GLESFuncs.glBindVertexBuffer) bindVertex = GLES::g_GLESFuncs.glBindVertexBuffer;
            decltype(GLES::g_GLESFuncs.glBindBuffer) bindBuffer = GLES::g_GLESFuncs.glBindBuffer;
            unsigned formats = 0;
            unsigned vertexBindings = 0;
            unsigned indexBindings = 0;
            ~Hooks() {
                GLES::g_GLESFuncs.glVertexAttribFormat = format;
                GLES::g_GLESFuncs.glBindVertexBuffer = bindVertex;
                GLES::g_GLESFuncs.glBindBuffer = bindBuffer;
            }
        } hooks;
        static Hooks* active = nullptr;
        active = &hooks;
        GLES::g_GLESFuncs.glVertexAttribFormat = +[](GLuint i, GLint size, GLenum type, GLboolean norm, GLuint off) {
            if (i == 0) ++active->formats;
            active->format(i, size, type, norm, off);
        };
        GLES::g_GLESFuncs.glBindVertexBuffer = +[](GLuint binding, GLuint buffer, GLintptr offset, GLsizei stride) {
            if (binding == 0) ++active->vertexBindings;
            active->bindVertex(binding, buffer, offset, stride);
        };
        GLES::g_GLESFuncs.glBindBuffer = +[](GLenum target, GLuint buffer) {
            if (target == GL_ELEMENT_ARRAY_BUFFER) ++active->indexBindings;
            active->bindBuffer(target, buffer);
        };

        GLuint extra[2] = {};
        glGenBuffers(2, extra);
        glBindBuffer(GL_ARRAY_BUFFER, extra[0]);
        glBufferData(GL_ARRAY_BUFFER, sizeof(kVertices), kVertices, GL_STATIC_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, extra[1]);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(kIndices), kIndices, GL_STATIC_DRAW);

        glVertexAttribFormat(0, 2, GL_FLOAT, GL_FALSE, 0);
        glVertexAttribBinding(0, 0);
        for (int i = 0; i < 6; ++i) {
            const bool right = i % 2 != 0;
            const auto image = ClearThenDrawThenRead([&] {
                glBindVertexBuffer(0, right ? extra[0] : m_vbo, right ? 4 * sizeof(Vertex) : 0, sizeof(Vertex));
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, right ? extra[1] : m_ebo);
                glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
            });
            EXPECT_EQ(FirstGLError(), GL_NO_ERROR) << i;
            EXPECT_EQ(GLES::g_GLESFuncs.glGetError(), GL_NO_ERROR) << i;
            ExpectLeft(image, right ? "blue" : "green", "shared VAO");
            ExpectRight(image, right ? "green" : "blue", "shared VAO");
        }
        EXPECT_EQ(hooks.formats, 1u);
        EXPECT_EQ(hooks.vertexBindings, 6u);
        EXPECT_EQ(hooks.indexBindings, 6u);
        glDeleteBuffers(2, extra);
    }

#if !defined(__ANDROID__)
    // The desktop integration target links the library's internal batch state directly.
    TEST_F(IndexedDrawFamilyScenario, PersistentUniformWritesAndGettersKeepIncrementalDraws) {
        if (!Ready()) GTEST_SKIP();
        namespace Batch = BambooMGL_Backend::IndexedDrawBatch;
        namespace GLES = MobileGL::MG_Backend::DirectGLES;
        ASSERT_TRUE(Batch::enabled);
        ASSERT_TRUE(GLES::g_GLESCapabilities.SupportsVertexBinding);

        std::string error;
        const GLuint program = CompileProgram(kVertexSource, R"(#version 330 core
layout(std140) uniform Chunk { vec4 color; };
out vec4 outColor;
void main() { outColor = color; }
)",
                                              &error);
        ASSERT_NE(program, 0u) << error;
        GLint alignment = 0;
        glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &alignment);
        ASSERT_GT(alignment, 0);
        const GLsizeiptr spacing = std::max(alignment, 16);
        constexpr unsigned draws = 256;
        constexpr GLbitfield mapFlags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
        const float green[] = {0, 1, 0, 1};
        const float red[] = {1, 0, 0, 1};
        GLuint buffers[3]{};
        glGenBuffers(3, buffers);
        glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
        glBufferData(GL_ARRAY_BUFFER, sizeof(kVertices), kVertices, GL_STREAM_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[1]);
        const std::uint16_t rightIndices[] = {2, 3, 4, 4, 5, 2};
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(rightIndices), rightIndices, GL_STATIC_DRAW);
        glVertexAttribFormat(0, 2, GL_FLOAT, GL_FALSE, 0);
        glVertexAttribBinding(0, 0);
        BindDefaultFramebuffer();
        glViewport(0, 0, Gl().Width(), Gl().Height());
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_DEPTH_TEST);
        glUseProgram(program);

        const auto storage = GLES::g_GLESFuncs.glBufferStorageEXT;
        for (bool emulated : {false, true}) {
            if (!emulated && !storage) continue;
            SCOPED_TRACE(emulated ? "emulated" : "resident");
            glBindBuffer(GL_UNIFORM_BUFFER, buffers[2]);
            std::vector<std::uint8_t> initial((draws + 2) * spacing);
            glBufferStorage(GL_UNIFORM_BUFFER, initial.size(), initial.data(), mapFlags);
            if (emulated) GLES::g_GLESFuncs.glBufferStorageEXT = nullptr;
            auto* mapped = static_cast<std::uint8_t*>(glMapBufferRange(GL_UNIFORM_BUFFER, 0, initial.size(), mapFlags));
            GLES::g_GLESFuncs.glBufferStorageEXT = storage;
            ASSERT_NE(mapped, nullptr);
            bool adopted = false;
            ASSERT_TRUE(PeekBufferIsAdoptedPersistentMap(buffers[2], &adopted));
            ASSERT_EQ(adopted, !emulated);

            auto draw = [&](unsigned i) {
                const bool right = (i & 1) != 0;
                const GLintptr offset = i * spacing;
                // The last pair must replace earlier colors. Each draw uses its own
                // range so the host never overwrites a range still in flight.
                const bool finalPair = i >= draws;
                std::memcpy(mapped + offset, right == finalPair ? red : green, sizeof(green));
                glBindVertexBuffer(0, right ? buffers[0] : m_vbo, right ? 2 * sizeof(Vertex) : 0, sizeof(Vertex));
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, right ? buffers[1] : m_ebo);
                glBindBufferRange(GL_UNIFORM_BUFFER, 0, buffers[2], offset, sizeof(green));
                GLint vao = 0;
                glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
                EXPECT_EQ(vao, m_vao);
                EXPECT_EQ(glIsEnabled(GL_DEPTH_TEST), GL_FALSE);
                EXPECT_EQ(glGetError(), GL_NO_ERROR);
                glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
            };
            ClearTo(0, 0, 1, 1);
            draw(0);
            draw(1);
            // Rewriting a cached vertex buffer retires its cross-batch entry.
            glNamedBufferSubData(buffers[0], 0, sizeof(Vertex), kVertices);
            ASSERT_EQ(glGetError(), GL_NO_ERROR);

            struct Count {
                MobileGL::Uint64 hits = 0;
                Count() { Batch::Current().incrementalDrawCount = &hits; }
                ~Count() { Batch::Current().incrementalDrawCount = nullptr; }
            } count;
            for (unsigned i = 2; i < draws + 2; ++i)
                draw(i);
            RecordProperty(emulated ? "emulated_hits" : "resident_hits", std::to_string(count.hits));
            RecordProperty("measured_draws", draws);
            EXPECT_GT(count.hits, draws * 0.95);
            const auto image = ReadPixels(Gl().Width(), Gl().Height());
            ExpectLeft(image, "green", "persistent left range");
            ExpectRight(image, "red", "persistent right range");

            ClearTo(0, 0, 1, 1);
            for (unsigned i = draws; i < draws + 2; ++i) {
                Batch::Invalidate();
                draw(i);
            }
            const auto reference = ReadPixels(Gl().Width(), Gl().Height());
            EXPECT_EQ(image.ByteDiffCount(reference), 0u);
            const auto epoch = GLES::BufferImpl::CurrentIndexedBatchBufferMutationEpoch();
            glNamedBufferSubData(buffers[0], 0, sizeof(Vertex), kVertices);
            EXPECT_EQ(GLES::BufferImpl::CurrentIndexedBatchBufferMutationEpoch(), epoch);
            EXPECT_EQ(glGetError(), GL_NO_ERROR);
            EXPECT_EQ(glUnmapBuffer(GL_UNIFORM_BUFFER), GL_TRUE);
            glDeleteBuffers(1, &buffers[2]);
            buffers[2] = 0;
            if (!emulated) glGenBuffers(1, &buffers[2]);
        }
        glDeleteBuffers(2, buffers);
        glDeleteProgram(program);
    }

    TEST_F(IndexedDrawFamilyScenario, InstancedDrawBatchPreservesInstanceIdBaseVertexAndBufferChanges) {
        if (!Ready()) GTEST_SKIP();
        namespace Batch = BambooMGL_Backend::IndexedDrawBatch;
        namespace GLES = MobileGL::MG_Backend::DirectGLES;
        if (!GLES::g_GLESCapabilities.SupportsVertexBinding || !GLES::g_GLESFuncs.glDrawElementsInstancedBaseVertex)
            GTEST_SKIP() << "instanced base vertex or separate vertex bindings unavailable";

        GLuint second = 0;
        glGenBuffers(1, &second);
        glBindBuffer(GL_ARRAY_BUFFER, second);
        glBufferData(GL_ARRAY_BUFFER, sizeof(kVertices), kVertices, GL_STATIC_DRAW);
        glVertexAttribFormat(0, 2, GL_FLOAT, GL_FALSE, 0);
        glVertexAttribBinding(0, 0);

        const auto issue = [&](bool baseVertex, GLsizei instances) {
            glBindVertexBuffer(0, baseVertex ? second : m_vbo, 0, sizeof(Vertex));
            if (baseVertex) {
                glDrawElementsInstancedBaseVertex(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT,
                                                  reinterpret_cast<const void*>(kRightRunByteOffset), instances, -4);
            } else {
                glDrawElementsInstanced(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr, instances);
            }
        };
        const auto baseline = ClearThenDrawThenRead([&] {
            Batch::Invalidate();
            issue(true, 2);
        });
        ExpectLeft(baseline, "green", "instance zero");
        ExpectRight(baseline, "green", "instance one");
        const auto batched = ClearThenDrawThenRead([&] {
            issue(false, 2);
            issue(true, 2);
            ASSERT_TRUE(Batch::Current().tryNativeDraw);
            struct Counter {
                MobileGL::Uint64 hits = 0;
                Counter() { Batch::Current().incrementalDrawCount = &hits; }
                ~Counter() { Batch::Current().incrementalDrawCount = nullptr; }
            } counter;
            for (int i = 0; i < 128; ++i)
                issue((i & 1) != 0, 2);
            EXPECT_GT(counter.hits, 122u);
        });
        EXPECT_EQ(batched.ByteDiffCount(baseline), 0u);
        const auto zero = ClearThenDrawThenRead([&] {
            issue(false, 0);
            issue(true, 0);
        });
        ExpectLeft(zero, "blue", "zero instances");
        ExpectRight(zero, "blue", "zero instances with base vertex");

        const auto modified = ClearThenDrawThenRead([&] {
            issue(false, 0);
            const std::array<std::uint16_t, 12> degenerate{};
            glNamedBufferSubData(m_ebo, 0, sizeof(degenerate), degenerate.data());
            issue(false, 2);
        });
        ExpectLeft(modified, "blue", "updated index bytes");
        ExpectRight(modified, "blue", "updated index bytes in the second instance");
        EXPECT_EQ(FirstGLError(), GL_NO_ERROR);
        glDeleteBuffers(1, &second);
    }

    TEST_F(IndexedDrawFamilyScenario, EvictedBufferNamesRebindBeforeIndexedDraws) {
        if (!Ready()) GTEST_SKIP();
        namespace Batch = BambooMGL_Backend::IndexedDrawBatch;
        namespace GLES = MobileGL::MG_Backend::DirectGLES;
        namespace Buffers = GLES::BufferImpl;
        ASSERT_TRUE(GLES::g_GLESCapabilities.SupportsVertexBinding);
        const auto reference = ClearThenDrawThenRead([] {
            glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, reinterpret_cast<const void*>(kRightRunByteOffset));
        });

        struct DriverHooks {
            decltype(GLES::g_GLESFuncs.glGenBuffers) gen = GLES::g_GLESFuncs.glGenBuffers;
            decltype(GLES::g_GLESFuncs.glDeleteBuffers) remove = GLES::g_GLESFuncs.glDeleteBuffers;
            decltype(GLES::g_GLESFuncs.glBindBuffer) bind = GLES::g_GLESFuncs.glBindBuffer;
            decltype(GLES::g_GLESFuncs.glBindVertexBuffer) bindVertex = GLES::g_GLESFuncs.glBindVertexBuffer;
            std::vector<GLuint> deleted;
            std::array<GLuint, 2> recycled{};
            std::array<GLuint, 2> backing{};

            GLuint DriverName(GLuint name) const {
                for (std::size_t i = 0; i < recycled.size(); ++i)
                    if (backing[i] && name == recycled[i]) return backing[i];
                return name;
            }
            ~DriverHooks() {
                GLES::g_GLESFuncs.glGenBuffers = gen;
                GLES::g_GLESFuncs.glDeleteBuffers = remove;
                GLES::g_GLESFuncs.glBindBuffer = bind;
                GLES::g_GLESFuncs.glBindVertexBuffer = bindVertex;
                remove(backing.size(), backing.data());
            }
        } hooks;
        static DriverHooks* active = nullptr;
        active = &hooks;
        GLES::g_GLESFuncs.glGenBuffers = +[](GLsizei count, GLuint* names) {
            active->gen(count, names);
            for (GLsizei i = 0; i < count; ++i) {
                for (std::size_t slot = 0; slot < active->recycled.size(); ++slot) {
                    if (!active->recycled[slot] || active->backing[slot]) continue;
                    active->backing[slot] = names[i];
                    names[i] = active->recycled[slot];
                    break;
                }
            }
        };
        GLES::g_GLESFuncs.glDeleteBuffers = +[](GLsizei count, const GLuint* names) {
            for (GLsizei i = 0; i < count; ++i) {
                const auto real = active->DriverName(names[i]);
                active->remove(1, &real);
                active->deleted.push_back(names[i]);
                for (std::size_t slot = 0; slot < active->recycled.size(); ++slot) {
                    if (names[i] != active->recycled[slot]) continue;
                    active->backing[slot] = 0;
                    active->recycled[slot] = 0;
                }
            }
        };
        GLES::g_GLESFuncs.glBindBuffer =
            +[](GLenum target, GLuint name) { active->bind(target, active->DriverName(name)); };
        GLES::g_GLESFuncs.glBindVertexBuffer = +[](GLuint binding, GLuint name, GLintptr offset, GLsizei stride) {
            active->bindVertex(binding, active->DriverName(name), offset, stride);
        };
        GLuint scratch = 0;
        hooks.gen(1, &scratch);

        glVertexAttribFormat(0, 2, GL_FLOAT, GL_FALSE, 0);
        glVertexAttribBinding(0, 0);
        auto store = [](GLuint name, GLsizeiptr size, const void* data, GLsizeiptr bytes) {
            glBindBuffer(GL_ARRAY_BUFFER, name);
            glBufferData(GL_ARRAY_BUFFER, size, nullptr, GL_STATIC_DRAW);
            glBufferSubData(GL_ARRAY_BUFFER, 0, bytes, data);
        };
        auto draw = [](GLuint vertex, GLuint index, GLintptr offset) {
            glBindVertexBuffer(0, vertex, 0, sizeof(Vertex));
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, index);
            glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, reinterpret_cast<const void*>(offset));
        };
        std::array<GLuint, 80> small{};
        glGenBuffers(small.size(), small.data());
        for (std::size_t i = 0; i < small.size(); i += 2) {
            store(small[i], 256, kVertices, sizeof(kVertices));
            store(small[i + 1], 256, kIndices, sizeof(kIndices));
            draw(small[i], small[i + 1], 0);
        }
        GLint lastVertex = 0;
        GLES::g_GLESFuncs.glGetIntegeri_v(GL_VERTEX_BINDING_BUFFER, 0, &lastVertex);
        ASSERT_GT(lastVertex, 0);
        Buffers::BindBufferId(GL_ARRAY_BUFFER, lastVertex);
        const auto beforeOverflow = Buffers::g_bufferBackendIdGeneration;
        const auto deletedBefore = hooks.deleted.size();
        glDeleteBuffers(small.size(), small.data());
        RecordProperty("overflow_deletions", static_cast<int>(hooks.deleted.size() - deletedBefore));
        EXPECT_GE(hooks.deleted.size() - deletedBefore, 48u);
        EXPECT_EQ(Buffers::g_bufferBackendIdGeneration - beforeOverflow, hooks.deleted.size() - deletedBefore);
        ASSERT_NE(std::find(hooks.deleted.begin(), hooks.deleted.end(), static_cast<GLuint>(lastVertex)),
                  hooks.deleted.end());
        Gl().EndFrame();

        std::array<GLuint, 10> large{};
        glGenBuffers(large.size(), large.data());
        for (GLuint name : large) {
            store(name, 7 * 1024 * 1024, kVertices, sizeof(kVertices));
            draw(name, m_ebo, 0);
        }
        glDeleteBuffers(large.size(), large.data());
        const auto beforePresent = Buffers::g_bufferBackendIdGeneration;
        const auto beforeTrim = hooks.deleted.size();
        Gl().EndFrame();
        RecordProperty("present_deletions", static_cast<int>(hooks.deleted.size() - beforeTrim));
        ASSERT_GE(hooks.deleted.size() - beforeTrim, 2u);
        EXPECT_EQ(Buffers::g_bufferBackendIdGeneration - beforePresent, hooks.deleted.size() - beforeTrim);

        // Force reuse at the dispatch boundary even on drivers that allocate monotonically.
        // The replacement storage and its draws still execute on the real driver.
        GLuint replacements[2]{};
        glGenBuffers(2, replacements);
        const auto [vbo, ebo] = replacements;
        store(vbo, 9 * 1024 * 1024, kVertices, sizeof(kVertices));
        store(ebo, 9 * 1024 * 1024, kIndices, sizeof(kIndices));
        ClearTo(0, 0, 1, 1);
        hooks.recycled = {hooks.deleted[beforeTrim], hooks.deleted[beforeTrim + 1]};
        draw(vbo, ebo, kRightRunByteOffset);
        EXPECT_NE(hooks.backing[0], 0u);
        EXPECT_NE(hooks.backing[1], 0u);
        ASSERT_EQ(FirstGLError(), GL_NO_ERROR);
        ASSERT_EQ(GLES::g_GLESFuncs.glGetError(), GL_NO_ERROR);
        ASSERT_EQ(ReadPixels(Gl().Width(), Gl().Height()).ByteDiffCount(reference), 0u);

        draw(vbo, ebo, kRightRunByteOffset);
        auto& batch = Batch::Current();
        ASSERT_TRUE(Batch::TryDraw(batch, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT,
                                   reinterpret_cast<const void*>(kRightRunByteOffset), 0));
        Buffers::DeleteRawBufferId(scratch);
        EXPECT_FALSE(Batch::TryDraw(batch, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT,
                                    reinterpret_cast<const void*>(kRightRunByteOffset), 0));
        draw(vbo, ebo, kRightRunByteOffset);
        MobileGL::Uint64 hits = 0;
        batch.incrementalDrawCount = &hits;
        draw(m_vbo, m_ebo, kRightRunByteOffset);
        draw(vbo, ebo, kRightRunByteOffset);
        batch.incrementalDrawCount = nullptr;
        RecordProperty("incremental_draws_after_reuse", static_cast<int>(hits));
        EXPECT_EQ(hits, 2u);
        EXPECT_EQ(ReadPixels(Gl().Width(), Gl().Height()).ByteDiffCount(reference), 0u);
        EXPECT_EQ(GLES::g_GLESFuncs.glGetError(), GL_NO_ERROR);
        EXPECT_EQ(glGetError(), GL_NO_ERROR);
        glDeleteBuffers(2, replacements);
    }

    TEST_F(IndexedDrawFamilyScenario, WritesToAGrownPersistentUniformBufferReachIndexedDraws) {
        if (!Ready()) GTEST_SKIP();
        namespace Batch = BambooMGL_Backend::IndexedDrawBatch;
        namespace GLES = MobileGL::MG_Backend::DirectGLES;
        namespace Buffers = GLES::BufferImpl;
        std::string error;
        const GLuint program = CompileProgram(kVertexSource, R"(#version 330 core
layout(std140) uniform Transforms { vec4 color; };
out vec4 outColor;
void main() { outColor = color; }
)",
                                              &error);
        ASSERT_NE(program, 0u) << error;
        constexpr GLbitfield access = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
        constexpr GLsizeiptr smallSize = 4 * 1024, largeSize = 16 * 1024;
        constexpr GLintptr lastPage = largeSize - smallSize;
        const float green[] = {0, 1, 0, 1}, red[] = {1, 0, 0, 1};
        glVertexAttribFormat(0, 2, GL_FLOAT, GL_FALSE, 0);
        glVertexAttribBinding(0, 0);
        BindDefaultFramebuffer();
        glViewport(0, 0, Gl().Width(), Gl().Height());
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_DEPTH_TEST);
        glUseProgram(program);
        ClearTo(0, 0, 1, 1);

        GLuint buffers[2]{};
        glGenBuffers(2, buffers);
        auto map = [&](GLuint name, GLsizeiptr size) {
            const std::vector<std::uint8_t> initial(size);
            glBindBuffer(GL_UNIFORM_BUFFER, name);
            glBufferStorage(GL_UNIFORM_BUFFER, size, initial.data(), access);
            const auto storage = std::exchange(GLES::g_GLESFuncs.glBufferStorageEXT, nullptr);
            auto* data = static_cast<std::uint8_t*>(glMapBufferRange(GL_UNIFORM_BUFFER, 0, size, access));
            GLES::g_GLESFuncs.glBufferStorageEXT = storage;
            return data;
        };
        auto draw = [] { glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr); };
        auto* small = map(buffers[0], smallSize);
        ASSERT_NE(small, nullptr);
        std::memcpy(small, green, sizeof(green));
        glBindBufferRange(GL_UNIFORM_BUFFER, 0, buffers[0], 0, sizeof(green));
        draw();
        ExpectLeft(ReadPixels(Gl().Width(), Gl().Height()), "green", "initial 4 KiB UBO");
        EXPECT_EQ(glUnmapBuffer(GL_UNIFORM_BUFFER), GL_TRUE);
        glDeleteBuffers(1, buffers);

        auto* large = map(buffers[1], largeSize);
        ASSERT_NE(large, nullptr);
        std::memcpy(large + lastPage, green, sizeof(green));
        glBindBufferRange(GL_UNIFORM_BUFFER, 0, buffers[1], lastPage, sizeof(green));
        draw();
        ASSERT_TRUE(Batch::Current().nativeBindingsReady);
        GLES::g_GLESFuncs.glFinish();
        auto& frontend = MobileGL::MG_State::pGLContext->GetBufferObject(buffers[1]);
        auto* resource = Buffers::FindBufferResource(frontend.get());
        ASSERT_NE(resource, nullptr);
        ASSERT_FALSE(resource->persistentMapped);
        // Exercise a write published before the replacement has a uniform draw role.
        resource->drawRoleMask.store(0, std::memory_order_relaxed);
        const auto buffersBeforeWrite = Buffers::CurrentBufferMutationEpoch();
        const auto uniformsBeforeWrite = Buffers::CurrentUniformBufferMutationEpoch();

        struct RenameHook {
            decltype(GLES::g_GLESFuncs.glMapBufferRange) map = GLES::g_GLESFuncs.glMapBufferRange;
            unsigned completeStoreMaps = 0;
            ~RenameHook() { GLES::g_GLESFuncs.glMapBufferRange = map; }
        } hook;
        static RenameHook* active = nullptr;
        active = &hook;
        GLES::g_GLESFuncs.glMapBufferRange = +[](GLenum target, GLintptr offset, GLsizeiptr size, GLbitfield flags) {
            if (target == GL_ARRAY_BUFFER && offset == 0 && size == largeSize && (flags & GL_MAP_INVALIDATE_BUFFER_BIT))
                ++active->completeStoreMaps;
            return active->map(target, offset, size, flags);
        };
        std::memset(large + smallSize, 0x5a, largeSize - smallSize);
        std::memcpy(large + lastPage, red, sizeof(red));
        ASSERT_TRUE(Batch::TryDraw(Batch::Current(), GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr, 0));
        EXPECT_NE(Buffers::CurrentBufferMutationEpoch(), buffersBeforeWrite);
        EXPECT_EQ(Buffers::CurrentUniformBufferMutationEpoch(), uniformsBeforeWrite);
        EXPECT_EQ(hook.completeStoreMaps, 1u);
        RecordProperty("whole_store_renames", static_cast<int>(hook.completeStoreMaps));

        const auto image = ReadPixels(Gl().Width(), Gl().Height());
        ExpectLeft(image, "red", "updated 16 KiB UBO");
        ExpectRight(image, "blue", "untouched background");
        ClearTo(0, 0, 1, 1);
        draw();
        EXPECT_EQ(ReadPixels(Gl().Width(), Gl().Height()).ByteDiffCount(image), 0u);
        EXPECT_EQ(GLES::g_GLESFuncs.glGetError(), GL_NO_ERROR);
        EXPECT_EQ(glGetError(), GL_NO_ERROR);
        EXPECT_EQ(glUnmapBuffer(GL_UNIFORM_BUFFER), GL_TRUE);
        glDeleteBuffers(1, &buffers[1]);
        glDeleteProgram(program);
    }

    TEST_F(IndexedDrawFamilyScenario, AliasedUniformBlocksFollowOnlyChangedBindingPoints) {
        if (!Ready()) GTEST_SKIP();
        namespace Batch = BambooMGL_Backend::IndexedDrawBatch;
        Batch::BindingChanges mask;
        mask.NoteUniformBinding(63);
        EXPECT_TRUE(mask.UniformBindingChanged(63));
        EXPECT_FALSE(mask.UniformBindingChanged(0));
        EXPECT_FALSE(mask.UniformBindingChanged(64));
        mask.NoteUniformBinding(64);
        EXPECT_TRUE(mask.UniformBindingChanged(0));
        EXPECT_TRUE(mask.UniformBindingChanged(65));

        std::string error;
        const GLuint program = CompileProgram(kVertexSource, R"(#version 330 core
layout(std140) uniform First { vec4 a; };
layout(std140) uniform Second { vec4 b; };
layout(std140) uniform Third { vec4 c; };
out vec4 outColor;
void main() { outColor = vec4(a.r, b.g, c.b, 1.0); }
)",
                                              &error);
        ASSERT_NE(program, 0u) << error;
        BindDefaultFramebuffer();
        glUseProgram(program);
        glUniformBlockBinding(program, glGetUniformBlockIndex(program, "First"), 0);
        glUniformBlockBinding(program, glGetUniformBlockIndex(program, "Second"), 3);
        glUniformBlockBinding(program, glGetUniformBlockIndex(program, "Third"), 3);
        GLint alignment = 0;
        glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &alignment);
        const GLsizeiptr stride = std::max(alignment, 16);
        const float zero[] = {0, 0, 0, 0}, one[] = {1, 1, 1, 1};
        GLuint ubo = 0;
        glGenBuffers(1, &ubo);
        glBindBuffer(GL_UNIFORM_BUFFER, ubo);
        glBufferData(GL_UNIFORM_BUFFER, 2 * stride, nullptr, GL_STATIC_DRAW);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(zero), zero);
        glBufferSubData(GL_UNIFORM_BUFFER, stride, sizeof(one), one);
        glBindBufferRange(GL_UNIFORM_BUFFER, 0, ubo, 0, sizeof(zero));
        glBindBufferRange(GL_UNIFORM_BUFFER, 3, ubo, 0, sizeof(zero));
        glViewport(0, 0, Gl().Width(), Gl().Height());
        ClearTo(0, 0, 0, 1);
        auto draw = [] { glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr); };
        draw();
        ASSERT_EQ(glGetError(), GL_NO_ERROR);
        ASSERT_TRUE(Batch::Current().nativeBindingsReady);
        for (bool both : {false, true}) {
            draw();
            glBindBufferRange(GL_UNIFORM_BUFFER, 3, ubo, both ? 0 : stride, sizeof(one));
            if (both) glBindBufferRange(GL_UNIFORM_BUFFER, 0, ubo, stride, sizeof(one));
            const auto& changes = Batch::Current().bindingChanges;
            EXPECT_EQ(changes.UniformBindingChanged(0), both);
            EXPECT_TRUE(changes.UniformBindingChanged(3));
            EXPECT_FALSE(changes.UniformBindingChanged(1));
            MobileGL::Uint64 hits = 0;
            Batch::Current().incrementalDrawCount = &hits;
            draw();
            Batch::Current().incrementalDrawCount = nullptr;
            EXPECT_EQ(hits, 1u);
            EXPECT_FALSE(changes.Any());
            std::array<GLubyte, 4> pixel{};
            glReadPixels(Gl().Width() / 4, Gl().Height() / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
            const std::array<GLubyte, 4> red{255, 0, 0, 255}, cyan{0, 255, 255, 255};
            EXPECT_EQ(pixel, both ? red : cyan);
        }
        glUseProgram(0);
        glDeleteBuffers(1, &ubo);
        glDeleteProgram(program);
        EXPECT_EQ(FirstGLError(), GL_NO_ERROR);
    }

    TEST_F(IndexedDrawFamilyScenario, OneVaoUpdatesResidentVertexIndexAndUniformRanges) {
        if (!Ready()) GTEST_SKIP();
        namespace Batch = BambooMGL_Backend::IndexedDrawBatch;
        ASSERT_TRUE(Batch::enabled);

        std::string error;
        const GLuint program = CompileProgram(kVertexSource, R"(#version 330 core
layout(std140) uniform Chunk { vec4 color; };
out vec4 outColor;
void main() { outColor = color; }
)",
                                              &error);
        ASSERT_NE(program, 0u) << error;
        GLint alignment = 0;
        glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &alignment);
        ASSERT_GT(alignment, 0);
        const GLsizeiptr spacing = std::max(alignment, 16);
        const float green[] = {0, 1, 0, 1};
        const float red[] = {1, 0, 0, 1};
        GLuint buffers[3]{};
        glGenBuffers(3, buffers);
        glBindBuffer(GL_UNIFORM_BUFFER, buffers[2]);
        glBufferData(GL_UNIFORM_BUFFER, spacing * 2, nullptr, GL_STATIC_DRAW);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(green), green);
        glBufferSubData(GL_UNIFORM_BUFFER, spacing, sizeof(red), red);
        glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
        glBufferData(GL_ARRAY_BUFFER, sizeof(kVertices), kVertices, GL_STATIC_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[1]);
        const std::uint16_t rightIndices[] = {2, 3, 4, 4, 5, 2};
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(rightIndices), rightIndices, GL_STATIC_DRAW);

        glVertexAttribFormat(0, 2, GL_FLOAT, GL_FALSE, 0);
        glVertexAttribBinding(0, 0);
        BindDefaultFramebuffer();
        glViewport(0, 0, Gl().Width(), Gl().Height());
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_DEPTH_TEST);
        ClearTo(0, 0, 1, 1);
        glUseProgram(program);

        auto bind = [&](bool right) {
            const GLintptr offset = right ? 2 * sizeof(Vertex) : 0;
            glBindVertexBuffer(0, right ? buffers[0] : m_vbo, offset, sizeof(Vertex));
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, right ? buffers[1] : m_ebo);
            glBindBufferRange(GL_UNIFORM_BUFFER, 0, buffers[2], right ? spacing : 0, sizeof(green));
        };
        auto draw = [&](bool right) {
            bind(right);
            glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
        };

        // Create both native buffer stores before measuring clean binding changes.
        draw(true);
        draw(false);
        ASSERT_EQ(FirstGLError(), GL_NO_ERROR);
        draw(false);

        ASSERT_TRUE(Batch::Current().nativeBindingsReady);
        glBindBufferRange(GL_UNIFORM_BUFFER, 0, buffers[2], 0, sizeof(green));
        EXPECT_FALSE(Batch::Current().bindingChanges.uniformBindings);
        glBindBufferRange(GL_UNIFORM_BUFFER, 0, buffers[2], spacing, 0);
        EXPECT_EQ(glGetError(), GL_INVALID_VALUE);
        EXPECT_FALSE(Batch::Current().bindingChanges.uniformBindings);
        glBindBufferRange(GL_UNIFORM_BUFFER, 0, buffers[2], spacing, sizeof(green));
        EXPECT_TRUE(Batch::Current().bindingChanges.uniformBindings);
        glBindBufferRange(GL_UNIFORM_BUFFER, 0, buffers[2], spacing, sizeof(green));
        EXPECT_TRUE(Batch::Current().bindingChanges.uniformBindings);
        draw(false);

        struct Count {
            MobileGL::Uint64 hits = 0;
            Count() { Batch::Current().incrementalDrawCount = &hits; }
            ~Count() { Batch::Current().incrementalDrawCount = nullptr; }
        } count;
        constexpr int draws = 256;
        for (int i = 0; i < draws; ++i) {
            draw((i & 1) == 0);
        }
        RecordProperty("incremental_hits", std::to_string(count.hits));
        RecordProperty("measured_draws", draws);
        EXPECT_GT(count.hits, draws * 0.95);
        const auto image = ReadPixels(Gl().Width(), Gl().Height());
        ExpectRight(image, "red", "indexed VAO and UBO range switch");
        ExpectLeft(image, "green", "indexed VAO and UBO range switch");

        // Each mutation must refuse the incremental draw and use the new state.
        auto expectFallback = [&](auto mutate, const char* label) {
            draw(true);
            ASSERT_EQ(Batch::Current().nativeBindingsReady, true);
            const auto warmed = count.hits;
            mutate();
            draw(true);
            EXPECT_EQ(count.hits, warmed) << label;
            EXPECT_EQ(FirstGLError(), GL_NO_ERROR) << label;
        };

        expectFallback(
            [&] {
                glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
                glBufferSubData(GL_ARRAY_BUFFER, 4 * sizeof(Vertex), 4 * sizeof(Vertex), kVertices);
            },
            "VBO content");
        ExpectLeft(ReadPixels(Gl().Width(), Gl().Height()), "red", "updated VBO");

        expectFallback([&] { glVertexAttribFormat(0, 3, GL_FLOAT, GL_FALSE, 0); }, "VAO format");
        ExpectLeft(ReadPixels(Gl().Width(), Gl().Height()), "red", "updated vertex format");
        glVertexAttribFormat(0, 2, GL_FLOAT, GL_FALSE, 0);

        expectFallback([&] { glUseProgram(m_program); }, "program");
        ExpectLeft(ReadPixels(Gl().Width(), Gl().Height()), "green", "replacement program");

        GLuint framebuffer = 0;
        GLuint color = 0;
        glGenFramebuffers(1, &framebuffer);
        glGenRenderbuffers(1, &color);
        glBindRenderbuffer(GL_RENDERBUFFER, color);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, Gl().Width(), Gl().Height());
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        expectFallback([&] { glBindFramebuffer(GL_FRAMEBUFFER, framebuffer); }, "framebuffer");
        ExpectLeft(ReadPixels(Gl().Width(), Gl().Height()), "green", "replacement framebuffer");
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDeleteFramebuffers(1, &framebuffer);
        glDeleteRenderbuffers(1, &color);
        glDeleteBuffers(3, buffers);
        glDeleteProgram(program);
    }

#endif

    // The census's own first blocker for every Minecraft trace: an element-buffer glDrawElements.
    // The byte offset selects the RIGHT quad, so an offset that crossed as 0 (or not at all)
    // paints the left one.
    TEST_F(IndexedDrawFamilyScenario, AnElementBufferDrawElementsOffsetSelectsTheRightQuad) {
        if (!Ready() || IsSkipped()) return;
        const Image image = ClearThenDrawThenRead([] {
            glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, reinterpret_cast<const void*>(kRightRunByteOffset));
        });
        EXPECT_EQ(FirstGLError(), 0u);
        ExpectRight(image, "green", "glDrawElements at byte offset 12");
        ExpectLeft(image, "blue", "glDrawElements at byte offset 12 must not paint the left quad");
        ExpectCorner(image, "blue", "glDrawElements");
        // The frame boundary, once, so the lane reaches Present as TriangleScenario does.
        Gl().EndFrame();
    }

    // No element buffer bound: `indices` is the application's own array. Under split the client
    // stages the twelve bytes and the record names the run (kDrawHasUserIndices); the server
    // resolves it for the call only. The array names the RIGHT quad's vertices directly.
    TEST_F(IndexedDrawFamilyScenario, AClientIndexArrayIsStagedAndDrawsTheQuadItNames) {
        if (!Ready() || IsSkipped()) return;
        static const std::uint16_t kClientIndices[6] = {4, 5, 6, 6, 7, 4};
        const Image image = ClearThenDrawThenRead([] {
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0); // the VAO's element slot, emptied
            glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, kClientIndices);
        });
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_ebo);
        EXPECT_EQ(FirstGLError(), 0u);
        ExpectRight(image, "green", "glDrawElements from a client index array");
        ExpectLeft(image, "blue", "a client index array naming vertices 4..7 must not paint the left quad");
        ExpectCorner(image, "blue", "client index array");
    }

    // The same six indices as the left quad, plus a base vertex of 4: IndexBias is what moves
    // the picture to the right quad.
    TEST_F(IndexedDrawFamilyScenario, DrawElementsBaseVertexMovesTheSameIndicesToTheOtherQuad) {
        if (!Ready() || IsSkipped()) return;
        const Image image =
            ClearThenDrawThenRead([] { glDrawElementsBaseVertex(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr, 4); });
        EXPECT_EQ(FirstGLError(), 0u);
        ExpectRight(image, "green", "glDrawElementsBaseVertex(basevertex = 4)");
        ExpectLeft(image, "blue", "a base vertex of 4 must not paint the left quad");
    }

    // kDrawHasIndexRange: the ranged form with the right quad's index range and byte offset.
    TEST_F(IndexedDrawFamilyScenario, DrawRangeElementsDrawsTheRangedRun) {
        if (!Ready() || IsSkipped()) return;
        const Image image = ClearThenDrawThenRead([] {
            glDrawRangeElements(GL_TRIANGLES, 4, 7, 6, GL_UNSIGNED_SHORT,
                                reinterpret_cast<const void*>(kRightRunByteOffset));
        });
        EXPECT_EQ(FirstGLError(), 0u);
        ExpectRight(image, "green", "glDrawRangeElements(4..7) at byte offset 12");
        ExpectLeft(image, "blue", "glDrawRangeElements must not paint the left quad");
    }

    // The Minecraft trace's own entry point (improved-transparency-minecraft-26.3 first-stops at
    // DrawElementsInstancedBaseVertex). Two instances of the LEFT quad: gl_InstanceID shifts the
    // second onto the right box, so an InstanceCount that did not cross paints one quad.
    TEST_F(IndexedDrawFamilyScenario, DrawElementsInstancedBaseVertexPaintsOneQuadPerInstance) {
        if (!Ready() || IsSkipped()) return;
        const Image two = ClearThenDrawThenRead(
            [] { glDrawElementsInstancedBaseVertex(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr, 2, 0); });
        EXPECT_EQ(FirstGLError(), 0u);
        ExpectLeft(two, "green", "instance 0 of the left quad");
        ExpectRight(two, "green", "instance 1 of the left quad, shifted by gl_InstanceID");
        ExpectCorner(two, "blue", "instanced draw");

        const Image one = ClearThenDrawThenRead(
            [] { glDrawElementsInstancedBaseVertex(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr, 1, 0); });
        ExpectLeft(one, "green", "one instance");
        ExpectRight(one, "blue", "one instance must not paint the right quad");
    }

    // NumDraws = 2 with a per-range base vertex (the census's MultiDrawElementsBaseVertex, 18
    // entries): both quads from the same six indices.
    TEST_F(IndexedDrawFamilyScenario, MultiDrawElementsBaseVertexPaintsEverySubDraw) {
        if (!Ready() || IsSkipped()) return;
        const Image image = ClearThenDrawThenRead([] {
            const GLsizei counts[2] = {6, 6};
            const void* offsets[2] = {nullptr, nullptr};
            const GLint baseVertices[2] = {0, 4};
            glMultiDrawElementsBaseVertex(GL_TRIANGLES, counts, GL_UNSIGNED_SHORT, offsets, 2, baseVertices);
        });
        EXPECT_EQ(FirstGLError(), 0u);
        ExpectLeft(image, "green", "sub-draw 0 (base vertex 0)");
        ExpectRight(image, "green", "sub-draw 1 (base vertex 4)");
        ExpectCorner(image, "blue", "multi-draw");
    }

    // NumDraws = 2, arrays: the six-vertex copies of both quads.
    TEST_F(IndexedDrawFamilyScenario, MultiDrawArraysPaintsEverySubDraw) {
        if (!Ready() || IsSkipped()) return;
        const Image image = ClearThenDrawThenRead([] {
            const GLint firsts[2] = {8, 14};
            const GLsizei counts[2] = {6, 6};
            glMultiDrawArrays(GL_TRIANGLES, firsts, counts, 2);
        });
        EXPECT_EQ(FirstGLError(), 0u);
        ExpectLeft(image, "green", "sub-draw 0 (first 8)");
        ExpectRight(image, "green", "sub-draw 1 (first 14)");
        ExpectCorner(image, "blue", "multi-draw arrays");
    }

    // kDrawIsIndirect: two DrawElementsIndirectCommands in a GL_DRAW_INDIRECT_BUFFER, the second
    // at firstIndex 6. The record carries the buffer's handle, the byte offset and the count;
    // the server reads the commands from ITS copy of the buffer and never from a host pointer.
    TEST_F(IndexedDrawFamilyScenario, MultiDrawElementsIndirectDrawsFromTheIndirectBuffer) {
        if (!Ready() || IsSkipped()) return;
        const DrawElementsIndirectCommand commands[2] = {{6, 1, 0, 0, 0}, {6, 1, 6, 0, 0}};
        glGenBuffers(1, &m_indirect);
        glBindBuffer(GL_DRAW_INDIRECT_BUFFER, m_indirect);
        glBufferData(GL_DRAW_INDIRECT_BUFFER, GLsizeiptr(sizeof(commands)), commands, GL_STATIC_DRAW);
        ASSERT_EQ(FirstGLError(), 0u) << "building the indirect buffer";
        const Image both =
            ClearThenDrawThenRead([] { glMultiDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_SHORT, nullptr, 2, 0); });
        EXPECT_EQ(FirstGLError(), 0u);
        ExpectLeft(both, "green", "indirect command 0");
        ExpectRight(both, "green", "indirect command 1 (firstIndex 6)");
        ExpectCorner(both, "blue", "indirect draw");

        // The second command alone, by byte offset: Offset on the wire is the call's own.
        const Image second = ClearThenDrawThenRead([] {
            glDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_SHORT,
                                   reinterpret_cast<const void*>(sizeof(DrawElementsIndirectCommand)));
        });
        EXPECT_EQ(FirstGLError(), 0u);
        ExpectRight(second, "green", "glDrawElementsIndirect at byte offset 20");
        ExpectLeft(second, "blue", "the second command alone must not paint the left quad");
    }

} // namespace MGITest
