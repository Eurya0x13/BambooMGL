// MobileGL - MobileGL/MG_IntegrationTest/Scenarios/LargeArenaAdoptionScenario.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header
//
// Scenario - MESH-ARENA-SIZED BUFFERS, END TO END.
//
// A buffer store of at least 16MiB is adopted into the backend's persistently and
// coherently mapped GPU storage the moment it is defined (BufferObject::
// TryAdoptLargeStorage): the CPU shadow is dropped and every later write lands
// directly in GPU-visible memory with no per-write driver call. Minecraft 26.3
// streams chunk meshes into 128MB vertex arenas with plain glNamedBufferSubData -
// on Mali, every driver-mediated route for that write into a busy mutable store
// either parks the calling thread or ghost-copies the whole arena on a driver
// worker (~167ms per touched arena: the recurring in-world hiccup this adoption
// removed). Every existing buffer scenario uses stores far below the threshold,
// so without this file the adopted path would have zero coverage.
//
// What is pinned, deliberately through the same API mix Minecraft uses:
//   * a glBufferSubData written AFTER the arena was drawn (in flight) reaches the
//     next draw - the write-visibility contract adoption must not weaken;
//   * GetBufferSubData reads back the latest CPU write - the shadow IS the map;
//   * a compute-shader write through an SSBO binding of the same arena is read
//     back - the GPU-written path for adopted stores (glFinish + direct read).
//
// P3a (gate G10, G12) adds a fourth case and two more lanes, and neither of them
// changes what the three above assert:
//
//   * AnAdoptionCostsExactlyOneMapPersistentRoundtrip counts the acquisition.
//     An adopted store costs one map_persistent round trip per STORAGE
//     DEFINITION; `map-persistent-roundtrips` counts every map_persistent
//     emission, mint or decline (D-B2), so one definition plus a frame of draws
//     must publish exactly one. It reads the library's summary line, so it needs
//     a lane with the stats channel and a private log path, and it SKIPS - with
//     the reason - anywhere else and on any tree that does not emit the counter.
//   * the three original cases are registered TWICE MORE, with P3a's resource and
//     vertex-input subsystem bits set and cleared, because this file is where an
//     adopted store's whole life is exercised: definition, in-flight SubData,
//     readback and a GPU write. If the handle path and the legacy BufferBackendOps
//     path disagree about any of it, one of the two arms goes red here.

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "../Harness/HeadlessGL.h"
#include "../Harness/PersistentMapPeek.h"
#include "../Harness/ScenarioFixture.h"
#include <MG_Backend/DirectGLES/DirectGLESInternal.h>
#include <MG_Backend/DirectGLES/ManagersInternal.h>
#include <MG_State/GLState/Core.h>

#ifdef GLAPI
#undef GLAPI
#endif
#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <GL/glcorearb.h>
#undef GL_GLEXT_PROTOTYPES

namespace MGITest {
    namespace {

        // Comfortably past the 16MiB adoption threshold, and the vertex payload sits
        // deep inside the store so an implementation that quietly clamped or aliased
        // the adopted range would miss it.
        constexpr GLsizeiptr kArenaBytes = GLsizeiptr(24) * 1024 * 1024;
        constexpr GLintptr kVertexOffset = GLintptr(20) * 1024 * 1024;

        constexpr const char* kVertexSource = R"(#version 430 core
layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec3 a_color;
out vec3 v_color;
void main() {
    v_color = a_color;
    gl_Position = vec4(a_pos, 0.0, 1.0);
}
)";

        constexpr const char* kFragmentSource = R"(#version 430 core
in vec3 v_color;
out vec4 o_color;
void main() { o_color = vec4(v_color, 1.0); }
)";

        constexpr const char* kMarkerComputeSource = R"(#version 430 core
layout(local_size_x = 1) in;
layout(std430, binding = 0) buffer Arena { uint word; };
void main() { word = 0xC0FFEEu; }
)";

        // Set by the MapPersistentRoundtrips. ctest entry and by nothing else; a harness marker,
        // never read by the library.
        constexpr const char* kLaneMarker = "MGITEST_MPR_LANE";
        // P11 A1: set (to the tier the lane names, "T0") only by the `.AdoptTier0.` tcp entries,
        // which also set MOBILEGL_IPC_ADOPT_TIER=0; a harness marker, never read by the library.
        constexpr const char* kAdoptTierRefusalMarker = "MGITEST_ADOPT_TIER_REFUSAL";
        // P11 B2: set by the shared-segment `.AdoptTier0.` / `.AdoptT0Disallowed.` entries to the reason word the
        // server gives for not granting T0 ("no AHardwareBuffer" on a host, "in process" where the backend cannot hand
        // an in-process client its stores, "disallowed" with its allow switch off).
        constexpr const char* kAdoptT0FallbackMarker = "MGITEST_ADOPT_T0_FALLBACK";
        // Draws issued against the arena inside the counted window. One definition, many draws:
        // "one per definition" (1) and "one per draw" (kDrawsInTheWindow) have to be different
        // numbers or the assertion cannot tell them apart.
        constexpr int kDrawsInTheWindow = 5;

        bool BuildMarkerIsSet(const char* name) {
            const char* value = std::getenv(name);
            return value != nullptr && value[0] == '1' && value[1] == '\0';
        }

        struct Vertex {
            float x, y;
            float r, g, b;
        };

        // A full-viewport quad, colored uniformly so one center readback speaks for
        // the whole draw.
        std::vector<Vertex> QuadVertices(float r, float g, float b) {
            return {
                {-1.f, -1.f, r, g, b}, {1.f, -1.f, r, g, b}, {1.f, 1.f, r, g, b},
                {-1.f, -1.f, r, g, b}, {1.f, 1.f, r, g, b},  {-1.f, 1.f, r, g, b},
            };
        }

        class LargeArenaAdoptionScenario : public ScenarioTest {
        protected:
            void SetUp() override {
                ScenarioTest::SetUp();
                if (!Ready()) return;
                m_program = LinkProgram(kVertexSource, kFragmentSource);
                ASSERT_NE(m_program, 0u) << m_buildLog;

                glGenVertexArrays(1, &m_vao);
                glBindVertexArray(m_vao);
                glGenBuffers(1, &m_arena);
                glBindBuffer(GL_ARRAY_BUFFER, m_arena);
                // The NULL-data definition is the adoption point (and Minecraft's
                // arena-creation idiom).
                glBufferData(GL_ARRAY_BUFFER, kArenaBytes, nullptr, GL_DYNAMIC_DRAW);
                ConfigureVertexArray(m_vao);
            }

            void ConfigureVertexArray(GLuint vao) {
                glBindVertexArray(vao);
                glBindBuffer(GL_ARRAY_BUFFER, m_arena);
                glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), reinterpret_cast<void*>(kVertexOffset));
                glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex),
                                      reinterpret_cast<void*>(kVertexOffset + 2 * sizeof(float)));
                glEnableVertexAttribArray(0);
                glEnableVertexAttribArray(1);
            }

            void TearDown() override {
                if (!Ready()) return;
                glUseProgram(0);
                glBindVertexArray(0);
                if (m_vao != 0) glDeleteVertexArrays(1, &m_vao);
                if (m_arena != 0) glDeleteBuffers(1, &m_arena);
                if (m_program != 0) glDeleteProgram(m_program);
                if (m_compute != 0) glDeleteProgram(m_compute);
                m_vao = 0;
                m_arena = 0;
                m_program = 0;
                m_compute = 0;
            }

            unsigned int CompileStage(GLenum stage, const char* source) {
                const GLuint shader = glCreateShader(stage);
                glShaderSource(shader, 1, &source, nullptr);
                glCompileShader(shader);
                GLint compiled = 0;
                glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
                if (compiled == GL_FALSE) {
                    char log[2048] = {};
                    glGetShaderInfoLog(shader, sizeof(log) - 1, nullptr, log);
                    m_buildLog = std::string("shader did not compile: ") + log;
                    glDeleteShader(shader);
                    return 0;
                }
                return shader;
            }

            unsigned int LinkProgram(const char* vs, const char* fs) {
                const GLuint v = CompileStage(GL_VERTEX_SHADER, vs);
                if (v == 0) return 0;
                const GLuint f = CompileStage(GL_FRAGMENT_SHADER, fs);
                if (f == 0) {
                    glDeleteShader(v);
                    return 0;
                }
                const GLuint program = glCreateProgram();
                glAttachShader(program, v);
                glAttachShader(program, f);
                glLinkProgram(program);
                glDeleteShader(v);
                glDeleteShader(f);
                GLint linked = 0;
                glGetProgramiv(program, GL_LINK_STATUS, &linked);
                if (linked == GL_FALSE) {
                    char log[2048] = {};
                    glGetProgramInfoLog(program, sizeof(log) - 1, nullptr, log);
                    m_buildLog = std::string("program did not link: ") + log;
                    glDeleteProgram(program);
                    return 0;
                }
                return program;
            }

            void UploadQuad(float r, float g, float b) {
                const auto vertices = QuadVertices(r, g, b);
                glBindBuffer(GL_ARRAY_BUFFER, m_arena);
                glBufferSubData(GL_ARRAY_BUFFER, kVertexOffset, GLsizeiptr(vertices.size() * sizeof(Vertex)),
                                vertices.data());
            }

            void DrawQuad(GLuint vao = 0) {
                glViewport(0, 0, Gl().Width(), Gl().Height());
                glClearColor(0.f, 0.f, 0.f, 1.f);
                glClear(GL_COLOR_BUFFER_BIT);
                glUseProgram(m_program);
                glBindVertexArray(vao != 0 ? vao : m_vao);
                glDrawArrays(GL_TRIANGLES, 0, 6);
            }

            // GTEST_SKIP() returns from the function it is written in, so this cannot report
            // through a return value; the caller pairs it with `if (IsSkipped()) return;`.


            std::array<unsigned char, 4> CenterPixel() {
                std::array<unsigned char, 4> px = {0, 0, 0, 0};
                glReadPixels(Gl().Width() / 2, Gl().Height() / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
                return px;
            }

            // P11 A2: the arena's tier as the frontend object records it, against the lane's
            // declaration. Adopted = the resource owner minted a persistent coherent mapping and
            // the CPU shadow was released; emulated = the owner declined (T2) and the shadow is
            // the truth. Pixels cannot tell them apart - every case above is green on both.
            void ExpectDeclaredArm(const std::string& declared, const char* when) {
                bool adopted = false;
                ASSERT_TRUE(PeekBufferIsAdoptedPersistentMap(m_arena, &adopted))
                    << "no frontend BufferObject behind the arena " << when;
                const std::string landed = adopted ? "adopted" : "emulated";
                RecordProperty(std::string("arena_arm_") + (m_armPeeks++ == 0 ? "defined" : "used"), landed.c_str());
                EXPECT_EQ(declared, landed)
                    << "the lane declared the " << declared << " arm and the " << (kArenaBytes >> 20)
                    << " MiB arena is " << landed << " " << when
                    << ". Monolith lanes adopt on both backends (Espryt's handle arm mints through "
                       "Ops_H_MapPersistentTracked, Magma's legacy AcquirePersistentMap); split lanes "
                       "run T2, where every acquisition declines.";
            }

            int m_armPeeks = 0;

            unsigned int m_program = 0;
            unsigned int m_compute = 0;
            unsigned int m_vao = 0;
            unsigned int m_arena = 0;
            std::string m_buildLog;
        };

    } // namespace

    TEST_F(LargeArenaAdoptionScenario, RecycledDynamicStorageKeepsPartialUploadsIsolated) {
        if (!Ready()) GTEST_SKIP();
        constexpr GLsizeiptr size = 256 * 1024;
        constexpr GLintptr offset = 128;
        const auto red = QuadVertices(1.f, 0.f, 0.f);
        const auto green = QuadVertices(0.f, 1.f, 0.f);
        const auto length = static_cast<GLsizeiptr>(green.size() * sizeof(Vertex));
        const std::array<unsigned char, 4> redPixel{255, 0, 0, 255};
        const std::array<unsigned char, 4> greenPixel{0, 255, 0, 255};
        const unsigned char marker = 177;
        for (int i = 0; i < 24; ++i) {
            glDeleteBuffers(1, &m_arena);
            glCreateBuffers(1, &m_arena);
            glNamedBufferStorage(m_arena, size, nullptr, GL_DYNAMIC_STORAGE_BIT);
            unsigned char byte = marker;
            glGetNamedBufferSubData(m_arena, size - 1, 1, &byte);
            ASSERT_EQ(byte, 0) << i;
            const auto& vertices = i % 2 ? red : green;
            glNamedBufferSubData(m_arena, offset, length, vertices.data());
            glNamedBufferSubData(m_arena, size - 1, 1, &marker);
            glBindBuffer(GL_ARRAY_BUFFER, m_arena);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), reinterpret_cast<void*>(offset));
            glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex),
                                  reinterpret_cast<void*>(offset + 2 * sizeof(float)));
            DrawQuad();
            ASSERT_EQ(CenterPixel(), i % 2 ? redPixel : greenPixel) << i;
            ASSERT_EQ(FirstGLError(), 0u);
            ASSERT_EQ(MobileGL::MG_Backend::DirectGLES::g_GLESFuncs.glGetError(), GL_NO_ERROR);
        }
    }

    TEST_F(LargeArenaAdoptionScenario, DeferredShadowRendersAfterEitherPersistentMapOutcome) {
        if (!Ready()) GTEST_SKIP();
        namespace GLES = MobileGL::MG_Backend::DirectGLES;
        auto& gl = GLES::g_GLESFuncs;
        if (!GLES::g_GLESCapabilities.SupportsPersistentMapping || !gl.glBufferStorageEXT) GTEST_SKIP();

        constexpr GLsizeiptr size = 65536;
        constexpr GLintptr offset = 128;
        constexpr GLbitfield access = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
        const auto green = QuadVertices(0.f, 1.f, 0.f);
        const auto length = static_cast<GLsizeiptr>(green.size() * sizeof(Vertex));
        const std::array<unsigned char, 4> expected{0, 255, 0, 255};
        for (bool decline : {false, true}) {
            glDeleteBuffers(1, &m_arena);
            glGenBuffers(1, &m_arena);
            glBindBuffer(GL_ARRAY_BUFFER, m_arena);
            glBufferStorage(GL_ARRAY_BUFFER, size, nullptr, access);
            const auto& buffer = MobileGL::MG_State::pGLContext->GetBufferObject(m_arena);
            ASSERT_TRUE(buffer && buffer->HasDeferredZeroShadow());
            ASSERT_EQ(buffer->ShadowAllocationBytes(), 0u);

            // Refuse the native map after the immutable store was created.
            const auto map = gl.glMapBufferRange;
            if (decline)
                gl.glMapBufferRange = +[](GLenum, GLintptr, GLsizeiptr, GLbitfield) -> void* { return nullptr; };
            void* ptr = glMapBufferRange(GL_ARRAY_BUFFER, offset, length, access);
            gl.glMapBufferRange = map;
            ASSERT_NE(ptr, nullptr);
            EXPECT_EQ(buffer->IsBackendPersistentMapped(), !decline);
            EXPECT_EQ(buffer->ShadowAllocationBytes() == 0, !decline);
            EXPECT_EQ(buffer->MappedData()[0], 0);
            EXPECT_EQ(buffer->MappedData()[size - 1], 0);
            std::memcpy(ptr, green.data(), length);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), reinterpret_cast<void*>(offset));
            glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex),
                                  reinterpret_cast<void*>(offset + 2 * sizeof(float)));
            DrawQuad();
            EXPECT_EQ(CenterPixel(), expected);
            EXPECT_EQ(glUnmapBuffer(GL_ARRAY_BUFFER), GL_TRUE);
            std::array<Vertex, 6> readback{};
            glGetNamedBufferSubData(m_arena, offset, length, readback.data());
            EXPECT_EQ(std::memcmp(green.data(), readback.data(), length), 0);
            EXPECT_EQ(FirstGLError(), 0u);
            EXPECT_EQ(gl.glGetError(), GL_NO_ERROR);
        }
    }

    TEST_F(LargeArenaAdoptionScenario, UnmappedImmutableArenaKeepsQueuedDrawsAndReplacesStorageOnRedefine) {
        if (!Ready()) GTEST_SKIP();
        namespace GLES = MobileGL::MG_Backend::DirectGLES;
        namespace Buffers = GLES::BufferImpl;
        auto& caps = GLES::g_GLESCapabilities;
        auto& features = MobileGL::MG_Config::Features;
        if (!caps.SupportsPersistentMapping || !GLES::g_GLESFuncs.glBufferStorageEXT)
            GTEST_SKIP() << "GL_EXT_buffer_storage unavailable";
        // Settle the fixture's initial render state before checking native buffer calls.
        UploadQuad(0.f, 0.f, 0.f);
        DrawQuad();
        ASSERT_EQ(FirstGLError(), 0u);
        for (int i = 0; i < 16 && GLES::g_GLESFuncs.glGetError() != GL_NO_ERROR; ++i) {}

        struct RestorePolicy {
            bool avoidPersistent = GLES::g_GLESCapabilities.AvoidPersistentLargeBufferAdoption;
            bool disableAdoption = MobileGL::MG_Config::Features.DisableLargeBufferAdoption;
            bool disableRing = MobileGL::MG_Config::Features.EsprytDisableUploadRing;
            ~RestorePolicy() {
                GLES::g_GLESCapabilities.AvoidPersistentLargeBufferAdoption = avoidPersistent;
                MobileGL::MG_Config::Features.DisableLargeBufferAdoption = disableAdoption;
                MobileGL::MG_Config::Features.EsprytDisableUploadRing = disableRing;
            }
        } restore;
        caps.AvoidPersistentLargeBufferAdoption = true;
        features.DisableLargeBufferAdoption = false;
        features.EsprytDisableUploadRing = false;

        glDeleteBuffers(1, &m_arena);
        glGenBuffers(1, &m_arena);
        glBindBuffer(GL_ARRAY_BUFFER, m_arena);
        glBufferData(GL_ARRAY_BUFFER, kArenaBytes, nullptr, GL_DYNAMIC_DRAW);
        ConfigureVertexArray(m_vao);
        const auto& buffer = MobileGL::MG_State::pGLContext->GetBufferObject(m_arena);
        const auto* resource = Buffers::FindBufferResource(buffer.get());
        ASSERT_NE(resource, nullptr);
        ASSERT_NE(resource->id, 0u);
        ASSERT_TRUE(resource->immutableStorage);
        EXPECT_FALSE(buffer->IsBackendPersistentMapped());
        EXPECT_FALSE(resource->persistentMapped);
        Buffers::BindBufferId(GL_ARRAY_BUFFER, resource->id);
        GLint flags = 0;
        GLES::g_GLESFuncs.glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_STORAGE_FLAGS, &flags);
        EXPECT_EQ(flags, GL_DYNAMIC_STORAGE_BIT | GL_MAP_READ_BIT);
        EXPECT_EQ(GLES::g_GLESFuncs.glGetError(), GL_NO_ERROR) << "defining immutable storage";

        const auto drawGeneration = Buffers::g_bufferBackendIdGeneration;
        const auto originalId = resource->id;
        std::vector<Vertex> update(256 * 1024 / sizeof(Vertex) + 1);
        const auto upload = [&](float red, float green, float blue) {
            const auto vertices = QuadVertices(red, green, blue);
            std::copy(vertices.begin(), vertices.end(), update.begin());
            glNamedBufferSubData(m_arena, kVertexOffset, update.size() * sizeof(Vertex), update.data());
        };

        const GLint width = Gl().Width(), height = Gl().Height();
        glViewport(0, 0, width, height);
        glUseProgram(m_program);
        glEnable(GL_SCISSOR_TEST);
        upload(1.f, 0.f, 0.f);
        glScissor(0, 0, width / 3, height);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        EXPECT_EQ(resource->id, originalId);
        EXPECT_GT(resource->ringCopyRetireSerial, 0u);
        EXPECT_EQ(GLES::g_GLESFuncs.glGetError(), GL_NO_ERROR) << "first ring copy and draw";
        upload(0.f, 1.f, 0.f);
        glScissor(width / 3, 0, width / 3, height);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        EXPECT_EQ(resource->id, originalId);
        EXPECT_EQ(Buffers::g_bufferBackendIdGeneration, drawGeneration);
        EXPECT_EQ(GLES::g_GLESFuncs.glGetError(), GL_NO_ERROR) << "second ring copy and draw";

        features.EsprytDisableUploadRing = true;
        upload(0.f, 0.f, 1.f);
        glScissor(2 * (width / 3), 0, width - 2 * (width / 3), height);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        glDisable(GL_SCISSOR_TEST);
        EXPECT_EQ(resource->id, originalId);
        EXPECT_EQ(FirstGLError(), 0u);
        EXPECT_EQ(GLES::g_GLESFuncs.glGetError(), GL_NO_ERROR);
        const auto image = ReadPixels(width, height);
        const Rgba8 red{255, 0, 0, 255}, green{0, 255, 0, 255}, blue{0, 0, 255, 255};
        const std::array colors{red, green, blue};
        size_t badPixels = 0;
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
                badPixels += image.At(x, y) != colors[std::min(x / (width / 3), 2)];
        EXPECT_EQ(badPixels, 0u);

        buffer->MarkGpuWritten();
        Vertex readback{};
        glGetNamedBufferSubData(m_arena, kVertexOffset, sizeof(readback), &readback);
        EXPECT_EQ(std::memcmp(&readback, update.data(), sizeof(readback)), 0);
        EXPECT_EQ(resource->id, originalId);

        glBufferData(GL_ARRAY_BUFFER, kArenaBytes + 4096, nullptr, GL_DYNAMIC_DRAW);
        EXPECT_GT(Buffers::g_bufferBackendIdGeneration, drawGeneration);
        EXPECT_TRUE(resource->immutableStorage);
        EXPECT_EQ(resource->storageSize, kArenaBytes + 4096u);
        upload(0.f, 1.f, 0.f);
        DrawQuad();
        EXPECT_EQ(ReadPixels(width, height).At(width / 2, height / 2), green);
        EXPECT_EQ(FirstGLError(), 0u);
        EXPECT_EQ(GLES::g_GLESFuncs.glGetError(), GL_NO_ERROR);

        features.DisableLargeBufferAdoption = true;
        glBufferData(GL_ARRAY_BUFFER, kArenaBytes, nullptr, GL_DYNAMIC_DRAW);
        EXPECT_FALSE(resource->immutableStorage);
        EXPECT_FALSE(buffer->IsBackendPersistentMapped());
        EXPECT_EQ(GLES::g_GLESFuncs.glGetError(), GL_NO_ERROR);

        GLuint explicitMap = 0;
        glGenBuffers(1, &explicitMap);
        glBindBuffer(GL_ARRAY_BUFFER, explicitMap);
        constexpr GLbitfield access = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
        glBufferStorage(GL_ARRAY_BUFFER, kArenaBytes, nullptr, access);
        void* pointer = glMapBufferRange(GL_ARRAY_BUFFER, 0, 4096, access);
        EXPECT_NE(pointer, nullptr);
        bool adopted = false;
        EXPECT_TRUE(PeekBufferIsAdoptedPersistentMap(explicitMap, &adopted));
        EXPECT_TRUE(adopted);
        if (pointer) EXPECT_EQ(glUnmapBuffer(GL_ARRAY_BUFFER), GL_TRUE);
        glDeleteBuffers(1, &explicitMap);
        EXPECT_EQ(FirstGLError(), 0u);
        EXPECT_EQ(GLES::g_GLESFuncs.glGetError(), GL_NO_ERROR);
    }

    TEST_F(LargeArenaAdoptionScenario, ComputeCopyKeepsUnalignedBytesAndRestoresNativeBindings) {
        if (!Ready()) GTEST_SKIP();
        namespace GLES = MobileGL::MG_Backend::DirectGLES;
        namespace Buffers = GLES::BufferImpl;
        auto& caps = GLES::g_GLESCapabilities;
        auto& features = MobileGL::MG_Config::Features;
        auto& gl = GLES::g_GLESFuncs;
        if (!caps.SupportsPersistentMapping || !gl.glBufferStorageEXT || !gl.glDispatchCompute)
            GTEST_SKIP() << "persistent staging or compute unavailable";

        struct Restore {
            bool& value;
            bool saved;
            ~Restore() { value = saved; }
        };
        Restore restorePolicy{caps.AvoidPersistentLargeBufferAdoption, caps.AvoidPersistentLargeBufferAdoption};
        Restore restoreCopy{caps.UseComputeCopyForUnmappedLargeBuffers, caps.UseComputeCopyForUnmappedLargeBuffers};
        Restore restoreRing{features.EsprytDisableUploadRing, features.EsprytDisableUploadRing};
        Restore restoreAdoption{features.DisableLargeBufferAdoption, features.DisableLargeBufferAdoption};
        struct RestoreMaxBlock {
            MobileGL::SizeT old;
            ~RestoreMaxBlock() { GLES::g_GLESCapabilities.ComputeArenaCopyMaxBlockBytes = old; }
        } restoreBlock{caps.ComputeArenaCopyMaxBlockBytes};
        GLint64 maxBlock = 0;
        gl.glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &maxBlock);
        ASSERT_GT(maxBlock, 1024);
        caps.ComputeArenaCopyMaxBlockBytes = maxBlock;
        caps.AvoidPersistentLargeBufferAdoption = true;
        caps.UseComputeCopyForUnmappedLargeBuffers = true;
        features.EsprytDisableUploadRing = false;
        features.DisableLargeBufferAdoption = false;

        constexpr GLsizeiptr updateBytes = Buffers::kUploadRingMaxBytes + 4096;
        constexpr GLsizeiptr arenaSize = kVertexOffset + updateBytes + 4;
        glBindBuffer(GL_ARRAY_BUFFER, m_arena);
        glBufferData(GL_ARRAY_BUFFER, arenaSize, nullptr, GL_DYNAMIC_DRAW);
        glBindVertexArray(m_vao);
        const auto buffer = MobileGL::MG_State::pGLContext->GetBufferObject(m_arena);
        ASSERT_TRUE(buffer);
        const auto* resource = Buffers::FindBufferResource(buffer.get());
        ASSERT_TRUE(resource && resource->immutableStorage && !resource->persistentMapped);

        UploadQuad(1.f, 0.f, 0.f);
        DrawQuad();
        ASSERT_EQ(FirstGLError(), 0u);
        for (int i = 0; i < 16 && gl.glGetError() != GL_NO_ERROR; ++i) {}
        GLint appProgram = 0;
        gl.glGetIntegerv(GL_CURRENT_PROGRAM, &appProgram);
        ASSERT_NE(appProgram, 0);
        const auto nativeProgram = GLES::ActiveNativeContext().ArenaCopyProgram;
        ASSERT_NE(nativeProgram, 0u) << "compute arena copy was never initialized";

        const GLintptr alignment = caps.ShaderStorageBufferOffsetAlignment;
        struct StorageBindings {
            std::array<GLuint, 3> ids{};
            ~StorageBindings() {
                for (auto& id : ids)
                    Buffers::DeleteRawBufferId(id);
            }
        } other;
        gl.glGenBuffers(other.ids.size(), other.ids.data());
        for (const GLuint id : other.ids) {
            Buffers::BindBufferId(GL_SHADER_STORAGE_BUFFER, id);
            gl.glBufferData(GL_SHADER_STORAGE_BUFFER, alignment + 256, nullptr, GL_DYNAMIC_DRAW);
        }
        const auto [base, range, generic] = other.ids;
        // A draw synchronizes the frontend's indexed bindings. Check the
        // native bindings around each copy before a draw can replace them.
        const auto bindStorage = [&] {
            Buffers::BindBufferBaseCached(GL_SHADER_STORAGE_BUFFER, 0, base);
            Buffers::BindBufferRangeCached(GL_SHADER_STORAGE_BUFFER, 1, range, alignment, 256);
            Buffers::BindBufferId(GL_SHADER_STORAGE_BUFFER, generic);
        };
        const auto expectStorage = [&] {
            GLint current = 0, binding0 = 0, binding1 = 0, genericBinding = 0;
            GLint64 start = 0, size = 0;
            gl.glGetIntegerv(GL_CURRENT_PROGRAM, &current);
            gl.glGetIntegerv(GL_SHADER_STORAGE_BUFFER_BINDING, &genericBinding);
            gl.glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, 0, &binding0);
            gl.glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, 1, &binding1);
            gl.glGetInteger64i_v(GL_SHADER_STORAGE_BUFFER_START, 1, &start);
            gl.glGetInteger64i_v(GL_SHADER_STORAGE_BUFFER_SIZE, 1, &size);
            EXPECT_EQ(current, appProgram);
            EXPECT_EQ(genericBinding, generic);
            EXPECT_EQ(binding0, base);
            EXPECT_EQ(binding1, range);
            EXPECT_EQ(start, alignment);
            EXPECT_EQ(size, 256);
            ASSERT_EQ(gl.glGetError(), GL_NO_ERROR);
        };

        std::vector<unsigned char> bulk(updateBytes, 0x5a);
        const auto green = QuadVertices(0.f, 1.f, 0.f);
        std::memcpy(bulk.data(), green.data(), green.size() * sizeof(Vertex));
        bindStorage();
        glNamedBufferSubData(m_arena, kVertexOffset, bulk.size(), bulk.data());
        expectStorage();
        // Split a subsequent update across both word boundaries and leave the surrounding bytes live.
        const auto red = QuadVertices(1.f, 0.f, 0.f);
        const auto* redBytes = reinterpret_cast<const unsigned char*>(red.data());
        constexpr MobileGL::SizeT vertexBytes = sizeof(Vertex) * 6;
        constexpr MobileGL::SizeT patchSize = vertexBytes - 3;
        std::copy_n(redBytes + 2, patchSize, bulk.data() + 2);
        glViewport(0, 0, Gl().Width(), Gl().Height());
        glEnable(GL_SCISSOR_TEST);
        glScissor(0, 0, Gl().Width() / 2, Gl().Height());
        glDrawArrays(GL_TRIANGLES, 0, 6);
        bindStorage();
        glNamedBufferSubData(m_arena, kVertexOffset + 2, patchSize, redBytes + 2);
        expectStorage();
        glScissor(Gl().Width() / 2, 0, Gl().Width() - Gl().Width() / 2, Gl().Height());
        glDrawArrays(GL_TRIANGLES, 0, 6);
        glDisable(GL_SCISSOR_TEST);

        const auto image = ReadPixels(Gl().Width(), Gl().Height());
        for (int y = 0; y < Gl().Height(); ++y) {
            for (int x = 0; x < Gl().Width(); ++x) {
                const Rgba8 color = x < Gl().Width() / 2 ? Rgba8{0, 255, 0, 255} : Rgba8{255, 0, 0, 255};
                ASSERT_EQ(image.At(x, y), color) << x << ',' << y;
            }
        }

        buffer->MarkGpuWritten();
        std::vector<unsigned char> readback(bulk.size());
        glGetNamedBufferSubData(m_arena, kVertexOffset, readback.size(), readback.data());
        EXPECT_EQ(std::memcmp(readback.data(), bulk.data(), readback.size()), 0);
        EXPECT_EQ(FirstGLError(), 0u);
    }

    // The Minecraft shape: the arena is drawn, the frame retires, and a
    // glBufferSubData rewrites the SAME vertex bytes while the previous frame's
    // draw may still be in flight. The next draw must show the NEW bytes.
    TEST_F(LargeArenaAdoptionScenario, SubDataAfterAnInFlightDrawReachesTheNextDraw) {
        if (!Ready() || IsSkipped()) return;

        UploadQuad(1.f, 0.f, 0.f);
        DrawQuad();
        auto px = CenterPixel();
        EXPECT_EQ(FirstGLError(), 0u);
        EXPECT_GT(px[0], 200) << "the first draw from the adopted arena never landed";
        EXPECT_LT(px[1], 50);

        Gl().EndFrame();

        UploadQuad(0.f, 1.f, 0.f);
        DrawQuad();
        px = CenterPixel();
        EXPECT_EQ(FirstGLError(), 0u);
        EXPECT_GT(px[1], 200) << "the cross-frame rewrite of the adopted arena did not reach the draw; "
                                 "the old color means the write went to bytes the draw no longer reads";
        EXPECT_LT(px[0], 50) << "the draw still shows the previous frame's bytes";
    }

    // P11 B2: THE SAME REWRITE WITH NO READBACK BETWEEN THE TWO DRAWS. The case above reads
    // pixels after the first draw, which retires it before the SubData, so a store that took the
    // write IN PLACE (straight into pages the GPU reads - a T0 import is the client's
    // AHardwareBuffer, an adopted store is a coherent map) would still pass it. Here the first
    // draw is only queued when the arena is rewritten: it must still fetch the bytes it was
    // issued against (red, left half) and the second draw the new ones (green, right half).
    TEST_F(LargeArenaAdoptionScenario, ADrawQueuedBeforeASubDataKeepsItsOwnBytes) {
        if (!Ready() || IsSkipped()) return;

        const GLint w = Gl().Width();
        const GLint h = Gl().Height();
        UploadQuad(1.f, 0.f, 0.f);
        glViewport(0, 0, w, h);
        glClearColor(0.f, 0.f, 0.f, 1.f);
        glClear(GL_COLOR_BUFFER_BIT);
        glUseProgram(m_program);
        glBindVertexArray(m_vao);
        glEnable(GL_SCISSOR_TEST);
        glScissor(0, 0, w / 2, h);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        UploadQuad(0.f, 1.f, 0.f);
        glScissor(w / 2, 0, w - w / 2, h);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        glDisable(GL_SCISSOR_TEST);

        std::array<unsigned char, 4> left = {0, 0, 0, 0};
        std::array<unsigned char, 4> right = {0, 0, 0, 0};
        glReadPixels(w / 4, h / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, left.data());
        glReadPixels(w / 2 + w / 4, h / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, right.data());
        EXPECT_EQ(FirstGLError(), 0u);
        EXPECT_GT(left[0], 200) << "the draw queued BEFORE the rewrite lost its bytes: the SubData reached "
                                   "pages that draw had not read yet (a write that landed in place instead "
                                   "of GPU-ordered)";
        EXPECT_LT(left[1], 50) << "the draw queued before the rewrite fetched the rewritten bytes";
        EXPECT_GT(right[1], 200) << "the draw after the rewrite did not see the new bytes";
        EXPECT_LT(right[0], 50) << "the draw after the rewrite still fetched the old bytes";
    }

    // Respecifying a frontend buffer preserves its VAO attachments even when the
    // backend replaces the adopted store's GL name. Keep every attribute binding
    // unchanged so a stale backend VAO cannot be repaired by a frontend rebind.
    TEST_F(LargeArenaAdoptionScenario, RespecifiedVertexArenaKeepsVaoBindings) {
        if (!Ready() || IsSkipped()) return;

        UploadQuad(1.f, 0.f, 0.f);
        DrawQuad();
        ASSERT_GT(CenterPixel()[0], 200);
        ASSERT_EQ(FirstGLError(), 0u);

        GLuint otherVao = 0;
        glGenVertexArrays(1, &otherVao);
        ConfigureVertexArray(otherVao);
        DrawQuad(otherVao);
        EXPECT_GT(CenterPixel()[0], 200);
        EXPECT_EQ(FirstGLError(), 0u);

        constexpr std::array<GLsizeiptr, 3> sizes = {
            kArenaBytes,
            kArenaBytes + 4096,
            kArenaBytes - 4096,
        };
        constexpr std::array<std::array<float, 3>, 3> colors = {{
            {0.f, 1.f, 0.f},
            {0.f, 0.f, 1.f},
            {1.f, 0.f, 0.f},
        }};
        for (std::size_t i = 0; i < sizes.size(); ++i) {
            SCOPED_TRACE(sizes[i]);
            glBindBuffer(GL_ARRAY_BUFFER, m_arena);
            glBufferData(GL_ARRAY_BUFFER, sizes[i], nullptr, GL_DYNAMIC_DRAW);
            UploadQuad(colors[i][0], colors[i][1], colors[i][2]);
            // The unbound VAO can retain the deleted store; the current VAO's
            // attachments can be cleared by deletion. Both must be repaired.
            for (GLuint vao : {m_vao, otherVao}) {
                SCOPED_TRACE(vao);
                DrawQuad(vao);
                const auto px = CenterPixel();
                EXPECT_EQ(FirstGLError(), 0u);
                for (std::size_t channel = 0; channel < 3; ++channel) {
                    if (colors[i][channel] != 0.f) {
                        EXPECT_GT(px[channel], 200) << "VAO did not fetch the replacement vertex store";
                    } else {
                        EXPECT_LT(px[channel], 50) << "VAO still fetched the previous vertex store";
                    }
                }
            }
        }
        glDeleteVertexArrays(1, &otherVao);
    }

    // P11 B2: A RESPECIFY WHILE A DRAW OF THE OLD STORE IS STILL QUEUED. The case above reads pixels
    // before every respecify, so the old store is retired by then and a server that freed it at
    // once would still pass. Here the first draw is only queued when the arena is redefined: the
    // old store (a T0 import: the client's AHardwareBuffer, which the client lets go of at this
    // very respecify) must outlive it, and the draw must show the bytes it was issued against.
    TEST_F(LargeArenaAdoptionScenario, ARespecifyWithADrawQueuedKeepsThatDrawsStore) {
        if (!Ready() || IsSkipped()) return;

        const GLint w = Gl().Width();
        const GLint h = Gl().Height();
        UploadQuad(1.f, 0.f, 0.f);
        glViewport(0, 0, w, h);
        glClearColor(0.f, 0.f, 0.f, 1.f);
        glClear(GL_COLOR_BUFFER_BIT);
        glUseProgram(m_program);
        glBindVertexArray(m_vao);
        glEnable(GL_SCISSOR_TEST);
        glScissor(0, 0, w / 2, h);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        glBindBuffer(GL_ARRAY_BUFFER, m_arena);
        glBufferData(GL_ARRAY_BUFFER, kArenaBytes, nullptr, GL_DYNAMIC_DRAW);
        UploadQuad(0.f, 1.f, 0.f);
        glScissor(w / 2, 0, w - w / 2, h);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        glDisable(GL_SCISSOR_TEST);

        std::array<unsigned char, 4> left = {0, 0, 0, 0};
        std::array<unsigned char, 4> right = {0, 0, 0, 0};
        glReadPixels(w / 4, h / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, left.data());
        glReadPixels(w / 2 + w / 4, h / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, right.data());
        EXPECT_EQ(FirstGLError(), 0u);
        EXPECT_GT(left[0], 200) << "the draw queued before the respecify lost the store it was issued "
                                   "against (freed before that draw ran)";
        EXPECT_LT(left[1], 50) << "the draw queued before the respecify fetched the new store's bytes";
        EXPECT_GT(right[1], 200) << "the draw after the respecify did not fetch the new store";
        EXPECT_LT(right[0], 50) << "the draw after the respecify still fetched the old store";
    }

    TEST_F(LargeArenaAdoptionScenario, RespecifiedIndexArenaKeepsVaoBinding) {
        if (!Ready() || IsSkipped()) return;

        auto vertices = QuadVertices(1.f, 0.f, 0.f);
        const auto green = QuadVertices(0.f, 1.f, 0.f);
        vertices.insert(vertices.end(), green.begin(), green.end());
        glBindBuffer(GL_ARRAY_BUFFER, m_arena);
        glBufferSubData(GL_ARRAY_BUFFER, kVertexOffset, GLsizeiptr(vertices.size() * sizeof(Vertex)), vertices.data());

        GLuint indices = 0;
        glGenBuffers(1, &indices);
        glBindVertexArray(m_vao);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
        // Redefine through COPY_WRITE_BUFFER so the element binding slot never
        // changes. The small final store also exercises returning to shadow storage.
        glBindBuffer(GL_COPY_WRITE_BUFFER, indices);
        constexpr std::array<GLsizeiptr, 4> sizes = {
            kArenaBytes,
            kArenaBytes,
            kArenaBytes + 4096,
            4096,
        };
        for (std::size_t i = 0; i < sizes.size(); ++i) {
            SCOPED_TRACE(sizes[i]);
            const GLuint first = (i % 2) == 0 ? 0u : 6u;
            const std::array<GLuint, 6> elements = {
                first, first + 1, first + 2, first + 3, first + 4, first + 5,
            };
            glBufferData(GL_COPY_WRITE_BUFFER, sizes[i], nullptr, GL_DYNAMIC_DRAW);
            glBufferSubData(GL_COPY_WRITE_BUFFER, 0, sizeof(elements), elements.data());
            glViewport(0, 0, Gl().Width(), Gl().Height());
            glClearColor(0.f, 0.f, 0.f, 1.f);
            glClear(GL_COLOR_BUFFER_BIT);
            glUseProgram(m_program);
            glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_INT, nullptr);
            const auto px = CenterPixel();
            EXPECT_EQ(FirstGLError(), 0u);
            EXPECT_GT(px[first == 0 ? 0 : 1], 200) << "VAO did not fetch the replacement index store";
            EXPECT_LT(px[first == 0 ? 1 : 0], 50) << "VAO still fetched the previous index store";
        }
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
        glDeleteBuffers(1, &indices);
    }

    // The shadow IS the mapping: a readback straight after a CPU write must hand
    // back exactly those bytes.
    TEST_F(LargeArenaAdoptionScenario, ReadbackSeesTheLatestCpuWrite) {
        if (!Ready() || IsSkipped()) return;

        const auto vertices = QuadVertices(0.25f, 0.5f, 0.75f);
        glBindBuffer(GL_ARRAY_BUFFER, m_arena);
        glBufferSubData(GL_ARRAY_BUFFER, kVertexOffset, GLsizeiptr(vertices.size() * sizeof(Vertex)), vertices.data());
        std::vector<Vertex> read(vertices.size());
        glGetBufferSubData(GL_ARRAY_BUFFER, kVertexOffset, GLsizeiptr(read.size() * sizeof(Vertex)), read.data());
        EXPECT_EQ(FirstGLError(), 0u);
        EXPECT_EQ(0, std::memcmp(read.data(), vertices.data(), read.size() * sizeof(Vertex)))
            << "GetBufferSubData of the adopted arena returned different bytes than the SubData wrote";
    }

    // A GPU write through an SSBO binding of the adopted arena must be visible to
    // a CPU readback - the path that waits out the GPU and reads the coherent
    // mapping directly.
    TEST_F(LargeArenaAdoptionScenario, GpuWriteIntoTheArenaIsReadBack) {
        if (!Ready() || IsSkipped()) return;

        GLint maxComputeStorageBlocks = 0;
        glGetIntegerv(GL_MAX_COMPUTE_SHADER_STORAGE_BLOCKS, &maxComputeStorageBlocks);
        if (maxComputeStorageBlocks < 1) {
            GTEST_SKIP() << "no compute shader storage blocks on this driver";
        }
        const GLuint compute = CompileStage(GL_COMPUTE_SHADER, kMarkerComputeSource);
        ASSERT_NE(compute, 0u) << m_buildLog;
        m_compute = glCreateProgram();
        glAttachShader(m_compute, compute);
        glLinkProgram(m_compute);
        glDeleteShader(compute);
        GLint linked = 0;
        glGetProgramiv(m_compute, GL_LINK_STATUS, &linked);
        ASSERT_EQ(linked, GL_TRUE);

        const unsigned int seed = 0u;
        glBindBuffer(GL_ARRAY_BUFFER, m_arena);
        glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(seed), &seed);
        glBindBufferRange(GL_SHADER_STORAGE_BUFFER, 0, m_arena, 0, sizeof(unsigned int));
        glUseProgram(m_compute);
        glDispatchCompute(1, 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);

        unsigned int marker = 0;
        glGetBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(marker), &marker);
        EXPECT_EQ(FirstGLError(), 0u);
        EXPECT_EQ(marker, 0xC0FFEEu) << "the compute write into the adopted arena did not reach the CPU readback";
    }



    // P11 A2 (§2): WHICH TIER THE ARENA REALLY LANDED IN. The cases above
    // are green whether the arena adopted or stayed emulated, so the lane declares the arm
    // (MGITEST_PERSISTENT_MAP_ARM) and this case asserts it, the way
    // PersistentCoherentMapScenario.TheMapLandsInTheArmItsLaneDeclares does for a sub-16-MiB map.
    // Asked twice: after the NULL-data definition (TryAdoptLargeStorage's door) and after a frame
    // of use that ends in an SSBO binding and a dispatch (the storage-binding door,
    // EnsureGpuResidentStorage, which Magma's server walk opens). Lanes that declare nothing - the
    // ambient entries, which run under whatever transport the job exports - skip.
    TEST_F(LargeArenaAdoptionScenario, TheArenaLandsInTheTierItsLaneDeclares) {
        if (!Ready() || IsSkipped()) return;
        const std::string declared = DeclaredPersistentMapArm();
        if (declared.empty()) {
            GTEST_SKIP() << "this lane declares no arm: MGITEST_PERSISTENT_MAP_ARM is set only by the "
                            "lanes that pin their transport (monolith: adopted; the split arms: "
                            "emulated)";
        }
        if (!PersistentMapPeekAvailable()) {
            GTEST_SKIP() << "this lane declares the " << declared
                         << " arm but Harness/PersistentMapPeek "
                            "cannot look in this build (on Android this module links the shipping "
                            "library, built -fvisibility=hidden). 'Could not look' is not 'it was "
                         << declared << "'.";
        }
        ExpectDeclaredArm(declared, "right after its NULL-data definition");
        if (HasFatalFailure()) return;

        UploadQuad(1.f, 0.f, 0.f);
        DrawQuad();
        EXPECT_GT(CenterPixel()[0], 200) << "the draw from the arena never landed";
        Gl().EndFrame();

        GLint maxComputeStorageBlocks = 0;
        glGetIntegerv(GL_MAX_COMPUTE_SHADER_STORAGE_BLOCKS, &maxComputeStorageBlocks);
        if (maxComputeStorageBlocks >= 1) {
            const GLuint compute = CompileStage(GL_COMPUTE_SHADER, kMarkerComputeSource);
            ASSERT_NE(compute, 0u) << m_buildLog;
            m_compute = glCreateProgram();
            glAttachShader(m_compute, compute);
            glLinkProgram(m_compute);
            glDeleteShader(compute);
            glBindBufferRange(GL_SHADER_STORAGE_BUFFER, 0, m_arena, 0, sizeof(unsigned int));
            glUseProgram(m_compute);
            glDispatchCompute(1, 1, 1);
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
            unsigned int marker = 0;
            glBindBuffer(GL_ARRAY_BUFFER, m_arena);
            glGetBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(marker), &marker);
            EXPECT_EQ(marker, 0xC0FFEEu) << "the dispatch through the arena's SSBO binding never landed";
        } else {
            RecordProperty("arena_arm_used", "not asked: no compute shader storage blocks");
        }
        EXPECT_EQ(FirstGLError(), 0u);
        ExpectDeclaredArm(declared, "after a frame of draws, an SSBO binding and a dispatch");
    }

    // P11 A1 (§1): THE TCP LANE WITH MOBILEGL_IPC_ADOPT_TIER=0. A stream
    // data plane has no memory the two sides share, so the client refuses the knob by name at its
    // handshake - exactly one `Refuse{AdoptTierOnStream, "T0"}` line in its log - and the session
    // runs T2: the other cases in the same `.AdoptTier0.` lane are green and the arena is emulated.
    // Before A1 this lane ran T2 silently. Everywhere else it skips.


    // P11 B2 (B2): A SHARED-SEGMENT SESSION THAT ASKS T0 AND CANNOT RUN IT.
    // MOBILEGL_IPC_ADOPT_TIER=0 over shared segments asks T0 in the Hello (A1 made it die at the
    // handshake; ruling ID-P11-14 made it this). The lane's server cannot grant it - a host has no
    // AHardwareBuffer, or `.AdoptT0Disallowed.` turned its allow switch off - so it refuses by name
    // at its first native bind, publishes no kCapAdoptT0, and the client falls back to T2 with ONE
    // named line at its first map_persistent. Never a Fatal; the other cases in the lane are green
    // and the arena is emulated. Everywhere else it skips.


} // namespace MGITest
