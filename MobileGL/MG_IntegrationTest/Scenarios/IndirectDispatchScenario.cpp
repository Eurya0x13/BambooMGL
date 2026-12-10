// MobileGL - MobileGL/MG_IntegrationTest/Scenarios/IndirectDispatchScenario.cpp
// Copyright (c) 2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "../Harness/HeadlessGL.h"
#include "../Harness/ScenarioFixture.h"

#ifdef GLAPI
#undef GLAPI
#endif
#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <GL/glext.h>

namespace MGITest {
    namespace {

        // Grids up to 4 x 4 x 2: one cell per work group.
        constexpr std::uint32_t kGridX = 4, kGridY = 4, kGridZ = 2;
        constexpr std::uint32_t kCells = kGridX * kGridY * kGridZ;

        // One invocation per work group, and each group marks its own cell.
        constexpr const char* kMarkSource = R"(#version 430 core
layout(local_size_x = 1) in;
layout(std430, binding = 2) buffer Marks { uint marks[]; };
void main() {
    uvec3 g = gl_WorkGroupID;
    atomicAdd(marks[(g.z * 4u + g.y) * 4u + g.x], 1u);
}
)";
        // Copies `source` into `words`, one word per invocation: the compute write under test.
        constexpr const char* kCopySource = R"(#version 430 core
layout(local_size_x = 1) in;
layout(std430, binding = 0) buffer Words { uint words[]; };
layout(std430, binding = 1) readonly buffer Source { uint source[]; };
void main() { words[gl_GlobalInvocationID.x] = source[gl_GlobalInvocationID.x]; }
)";

        using Grid = std::array<std::uint32_t, 3>;

        class IndirectDispatchScenario : public ScenarioTest {
        protected:
            void SetUp() override {
                ScenarioTest::SetUp();
                if (!Ready()) return;
                m_mark = CompileCompute(kMarkSource);
                ASSERT_NE(m_mark, 0u);
                m_copy = CompileCompute(kCopySource);
                ASSERT_NE(m_copy, 0u);
                ASSERT_EQ(FirstGLError(), GLenum(GL_NO_ERROR)) << "scene setup left a GL error behind";

            }

            void TearDown() override {
                if (!Ready()) return;
                glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, 0);
                for (GLuint& buffer : m_marks) {
                    if (buffer != 0) glDeleteBuffers(1, &buffer);
                }
                for (GLuint* buffer : {&m_groupCounts, &m_source}) {
                    if (*buffer != 0) glDeleteBuffers(1, buffer);
                    *buffer = 0;
                }
                if (m_mark != 0) glDeleteProgram(m_mark);
                if (m_copy != 0) glDeleteProgram(m_copy);
            }

            static GLuint CompileCompute(const char* source) {
                const GLuint shader = glCreateShader(GL_COMPUTE_SHADER);
                glShaderSource(shader, 1, &source, nullptr);
                glCompileShader(shader);
                GLint ok = GL_FALSE;
                glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
                if (ok != GL_TRUE) {
                    glDeleteShader(shader);
                    return 0;
                }
                const GLuint program = glCreateProgram();
                glAttachShader(program, shader);
                glLinkProgram(program);
                glDeleteShader(shader);
                glGetProgramiv(program, GL_LINK_STATUS, &ok);
                if (ok != GL_TRUE) {
                    glDeleteProgram(program);
                    return 0;
                }
                return program;
            }

            static void Fill(GLuint& name, GLenum target, const std::vector<std::uint32_t>& words) {
                if (name == 0) glGenBuffers(1, &name);
                glBindBuffer(target, name);
                glBufferData(target, static_cast<GLsizeiptr>(words.size() * sizeof(std::uint32_t)), words.data(),
                             GL_DYNAMIC_COPY);
            }

            // The dispatch-indirect store, holding CPU-written counts.
            void Parameters(const std::vector<std::uint32_t>& words) {
                Fill(m_groupCounts, GL_DISPATCH_INDIRECT_BUFFER, words);
            }

            // The compute write: the parameter store (already holding its poison) receives `words`.
            void ComputeWriteParameters(const std::vector<std::uint32_t>& words) {
                Fill(m_source, GL_SHADER_STORAGE_BUFFER, words);
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, m_groupCounts);
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, m_source);
                glUseProgram(m_copy);
                glDispatchCompute(static_cast<GLuint>(words.size()), 1, 1);
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, 0);
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, 0);
            }

            // One indirect dispatch of the mark program into a fresh, zeroed cell buffer. Returns
            // the index of that buffer for ExpectGrid.
            size_t DispatchIndirect(GLintptr offset) {
                GLuint marks = 0;
                Fill(marks, GL_SHADER_STORAGE_BUFFER, std::vector<std::uint32_t>(kCells, 0u));
                m_marks.push_back(marks);
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, marks);
                glUseProgram(m_mark);
                glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, m_groupCounts);
                glDispatchComputeIndirect(offset);
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, 0);
                return m_marks.size() - 1;
            }

            // A round trip that reads no buffer store, so the server has applied every dispatch
            // above before the counters are read - and no host wait of its own is added.
            static void Settle() {
                BindDefaultFramebuffer();
                (void)ReadPixels(1, 1);
            }

            void ExpectGrid(size_t which, const Grid& grid, const std::string& what) {
                glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
                std::vector<std::uint32_t> cells(kCells, 0xDEADu);
                glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_marks[which]);
                glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(kCells * sizeof(std::uint32_t)),
                                   cells.data());
                ASSERT_EQ(FirstGLError(), GLenum(GL_NO_ERROR)) << what << ": readback";
                size_t wrong = 0;
                std::string first;
                for (std::uint32_t z = 0; z < kGridZ; ++z) {
                    for (std::uint32_t y = 0; y < kGridY; ++y) {
                        for (std::uint32_t x = 0; x < kGridX; ++x) {
                            const bool inside = x < grid[0] && y < grid[1] && z < grid[2];
                            const std::uint32_t got = cells[(z * kGridY + y) * kGridX + x];
                            if (got != (inside ? 1u : 0u) && wrong++ == 0) {
                                first = "group (" + std::to_string(x) + "," + std::to_string(y) + "," +
                                        std::to_string(z) + ") = " + std::to_string(got);
                            }
                        }
                    }
                }
                EXPECT_EQ(wrong, 0u) << what << ": expected exactly the " << grid[0] << "x" << grid[1] << "x" << grid[2]
                                     << " grid marked once; first wrong " << first;
            }


            GLuint m_mark = 0, m_copy = 0, m_groupCounts = 0, m_source = 0;
            std::vector<GLuint> m_marks;
        };

        // CPU-written counts at two non-zero offsets of one store. On Magma/inproc both calls must
        // be issued natively, with no host wait and no barrier (no shader wrote the store).
        TEST_F(IndirectDispatchScenario, CpuWrittenGroupCountsAreReadByTheGpuAtTheirOffsets) {
            if (!Ready() || IsSkipped()) return;
            Parameters({1, 1, 1, 3, 2, 1, 4, 1, 2});
            const size_t first = DispatchIndirect(12);
            const size_t second = DispatchIndirect(24);
            ASSERT_EQ(FirstGLError(), GLenum(GL_NO_ERROR));
            Settle();

            ExpectGrid(first, {3, 2, 1}, "glDispatchComputeIndirect at byte 12");
            ExpectGrid(second, {4, 1, 2}, "glDispatchComputeIndirect at byte 24");
        }

        // Counts a compute shader wrote, behind the application's own GL_COMMAND_BARRIER_BIT. The
        // store starts with OTHER counts, so a stale read dispatches the wrong grid. On
        // Magma/inproc: issued natively and - the point of the change - NO host wait.
        TEST_F(IndirectDispatchScenario, ComputeWrittenGroupCountsDispatchWithoutAHostWait) {
            if (!Ready() || IsSkipped()) return;
            Parameters({1, 1, 1});
            ComputeWriteParameters({3, 2, 1});
            glMemoryBarrier(GL_COMMAND_BARRIER_BIT);
            const size_t first = DispatchIndirect(0);

            Parameters({1, 1, 1, 1, 1, 1});
            ComputeWriteParameters({1, 1, 1, 2, 2, 2});
            glMemoryBarrier(GL_COMMAND_BARRIER_BIT);
            const size_t second = DispatchIndirect(12);
            ASSERT_EQ(FirstGLError(), GLenum(GL_NO_ERROR));
            Settle();

            ExpectGrid(first, {3, 2, 1}, "compute-written counts at byte 0");
            ExpectGrid(second, {2, 2, 2}, "compute-written counts at byte 12");
        }

        // Flywheel's shape, one call over: the counts are written and dispatched with no
        // glMemoryBarrier between (GL leaves it undefined). The wire arm orders it anyway, once per
        // write, as P8-D does for draws. Magma's split arms only: the monolith arm records no
        // dependency here (P8-D recorded that half for dev), and Espryt's is its driver's.


    } // namespace
} // namespace MGITest
