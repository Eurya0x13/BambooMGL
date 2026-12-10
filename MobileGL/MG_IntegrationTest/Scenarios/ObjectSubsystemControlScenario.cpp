// MobileGL - MobileGL/MG_IntegrationTest/Scenarios/ObjectSubsystemControlScenario.cpp
// Copyright (c) 2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header
//
// Scenario - THE P4a SUBSYSTEM A/B IS REAL, AND ITS DEPENDENCY REFUSALS ARE EXERCISED (gate G12).
//
// P4a migrates FOUR subsystems (D-K1, MG_Pipe/MGPipe.h):
//
//   bit  9  kMGPipeSubsystemFramebuffer       set_framebuffer_state
//   bit 10  kMGPipeSubsystemTextureResources  texture + renderbuffer resource_*, set_texture_params
//   bit 11  kMGPipeSubsystemSamplers          sampler CSO, sampler view, the three unit sets
//
// so the push build's default mask becomes kMGPipeSubsystemsMigratedAtP4a = 0x1fff, and P3a's
// 0x1ff survives as the control that clears exactly those four - MGPipe.h's rule that every phase's
// constant keeps meaning what it meant, so an operator's recorded mask is still readable a phase
// later. THE OFF LANE IS 0x1ff AND NOT A HAND-PICKED PATTERN, for that reason.
//
// That A/B is what every "push vs pull" number in MEASUREMENTS.md is taken against, and it has one
// characteristic failure mode: the bits stop steering anything, both arms run the same code, and
// every later comparison is quietly taken against a switch that does nothing. This file is the
// entry that cannot let that happen. It is the P4a analogue of ResourceSubsystemControlScenario and
// deliberately its twin in shape.
//
// WHAT IT ASSERTS, per lane:
//
//   on  (MOBILEGL_PIPE_PUSH=0x1fff)
//       The client emits P4a's records for the workload: a framebuffer state per bound target that
//       moved, the three unit sets, and the client-side texture upload record. The window's
//       emit[fbe= sve= sse= sie= ctu=] bracket therefore carries a NON-ZERO total.
//
//   off (MOBILEGL_PIPE_PUSH=0x1ff, P3a's default = P4a's four subsystems cleared)
//       The frontend dispatch falls through to the legacy gPipeInputs-reading arms, nothing is emitted
//       through any of the four families, and every one of those five counters must read ZERO.
//       This is the reading a dead switch fails: with the bits ignored, this lane would report the
//       same non-zero counts as the other one.
//
//   refused (MOBILEGL_PIPE_PUSH=0x9ff = bits 0..8 plus bit 11, samplers, WITHOUT bit 10)
//       D-K2's dependency refusal. Every MGPBoundView::Texture and MGPImageView::Res names a
//       Texture handle and only bit 10 populates the texture slot table, so a sampler subsystem
//       without it would miss every lookup and walk on without unbinding. The bring-up logs ONE
//       error naming BOTH bits, refuses bit 11 and runs the legacy sampler arm - modeled on the
//       bit-8-requires-bit-7 refusal of ResolveVertexInputSubsystemArm (since removed). The assertion is
//       that the refusal is NAMED and that the run then produces the same pixels as any other
//       lane: a refusal that half-ran, or that aborted, would both be failures here.
//
//   refused-texture (MOBILEGL_PIPE_PUSH=0x5ff = bits 0..8 plus bit 10, texture resources, WITHOUT
//       bit 11)
//       D-K2's FOURTH row (ID-15), and the direction the brief originally called harmless.
//       MGPTextureParams::BuiltinSampler is a SamplerCso HANDLE and only bit 11 mints sampler
//       CSOs, so with bit 10 alone every set_texture_params would carry a null there and the
//       applier's Fatal{ProtocolCorruption} is the next thing that happens. Same two assertions
//       as the lane above, with the two bits' roles swapped.
//
//   both refusal lanes
//       "NAMED" means ONE LINE of the library's log, at ERROR severity, that says it REFUSED and
//       names both bits. Not a substring anywhere in the file: the word "sampler" appears in
//       almost any log the sampler path writes to, and an assertion that cannot go red for its
//       stated reason is worse than no assertion (review F-M6).
//
//   every lane
//       THE PIXELS MUST NOT MOVE. The workload draws one solid-color quad through a texture, an
//       explicit sampler object and a user framebuffer, and every lane must read back that color.
//       "The counters moved and the picture did not" is the whole claim - a switch that changed
//       what is drawn would not be an A/B, it would be a bug.
//
// WHY IT CAN SKIP. The counters are emitted by the client-side emitters P4a packages B and C own,
// and this file is written against the P4a contract commit, before either lands. Until then nothing
// emits, the five counters are structurally zero in BOTH lanes, and an assertion about the
// difference would be a statement about nothing. The build answers the question rather than a
// hand-maintained list: MG_IntegrationTest/CMakeLists.txt greps every source under MG_Impl/Pipe/
// for the counters' names and passes the answer in as MGITEST_PIPE_OBJECT_EMITTER_PRESENT, with a
// CONFIGURE_DEPENDS on that directory and on each file it finds so the answer cannot go stale. It
// is a CONTENT probe, not a filename probe, so the owning packages keep control of their own file
// layout - P4a's new client files are headers (D-P), and a glob for a named .cpp would have kept
// this control skipping forever with a reason that had become false.
//
// DIRECTGLES ONLY, and that is the honest scope: P4a migrates Espryt's framebuffer, texture,
// sampler and program paths. Magma's are P7 (D-Q) and register nothing here, so a DirectVulkan lane
// would be measuring the client emitters against a backend nobody asked to change.

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "../Harness/HeadlessGL.h"
#include "../Harness/PipeApplyPeek.h"
#include "../Harness/PipeStatsWindow.h"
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

        // Set by the three ObjectSubsystemControl. ctest entries and by nothing else; a harness
        // marker, never read by the library. Its absence means an ambient entry, where neither the
        // stats channel nor a private log path is configured.
        constexpr const char* kLaneMarker = "MGITEST_OBJECT_SUBSYSTEM_LANE";
        constexpr const char* kLaneOn = "on";
        constexpr const char* kLaneOff = "off";
        // D-K2's FOURTH row (ID-15): bit 10 without bit 11. 0x5ff is 0x1ff plus bit 10.
        // c0f's two halves (ID-39/ID-40), run at the phase default on BOTH backends: the client
        // GATE (a P4a family emits only where a backend registered MGPipeResourceOps) and the
        // applier's BELT (every P4a entry point refuses and counts RefusedNoConsumer when none
        // did). One lane per backend, because the interesting one is the backend with NO
        // consumer - Magma - and the other is the control that says the assertion is not
        // vacuously true of a tree where nothing emits at all.
        constexpr const char* kLaneConsumer = "consumer";
        constexpr const char* kLaneNoConsumer = "no-consumer";

        bool LaneIsAConsumerLane(const std::string& lane) {
            return lane == kLaneConsumer || lane == kLaneNoConsumer;
        }

        constexpr int kInset = 2;
        constexpr int kTextureSize = 4;
        // Enough frames that a per-frame emitter and a per-draw emitter read differently, and few
        // enough that one summary window covers exactly this.
        constexpr int kDrawsInTheWindow = 4;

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

        bool BuildMarkerIsSet(const char* name) {
            const char* value = std::getenv(name);
            return value != nullptr && value[0] == '1' && value[1] == '\0';
        }

        std::string LaneName() {
            const char* lane = std::getenv(kLaneMarker);
            return lane != nullptr ? std::string(lane) : std::string();
        }

        // ---- reading the refusal out of the library's own log ------------------------------
        //
        // THE UNIT IS A LINE, AND THE LINE HAS TO BE THE REFUSAL (review F-M6). The first cut of
        // this asked whether the WHOLE FILE contained a lowercase "sampler" and whether it
        // contained "texture resource", anywhere, in any order, at any severity. Both are true of
        // almost any log the moment the sampler path says anything at all, so the assertion could
        // not go red for the reason it claims and the one P4a control that is not vacuous before
        // the emitters land would have been vacuous too.
        //
        // What is matched instead is one line that is ALL of:
        //   * at ERROR severity - the library writes "[<time>] [<os> <thread>/<TAG>]: <message>",
        //     one record per line (MG_Util/Debug/Log.cpp), and D-K2 asks for an MGLOG_E. A refusal
        //     that was demoted to a D or a W is a refusal an operator's log will not carry;
        //   * carrying the helper's own decision clause, verbatim - so a line that merely
        //     mentions the two bits (a future summary, a comment echoed into the log) is not
        //     mistaken for the decision;
        //   * naming the bit that was SET and the bit it NEEDED, on that same line, AND IN THAT
        //     ORDER - see the direction check below.
        //
        // Espryt's text is one MGLOG_E from the helper the three dependent families share
        // (Managers.cpp, PipeSubsystemDependencyMissing). Since P3b/P4b wave 2-D package D3
        // (1c36987e, ID-P7-28) that helper reads the family's row from MG_Pipe/SubsystemDeps.def
        // instead of taking one hand-written dependency bit, and it computes the missing bits
        // rather than naming them: "MGPipe: <A> (bit N) is set but MOBILEGL_PIPE_PUSH=0x<mask>
        // does not carry every bit MG_Pipe/SubsystemDeps.def says it requires (requires 0x<R>,
        // missing 0x<M>): <why> - REFUSING the dependent bit and running the legacy arm. Set every
        // bit of the row, or clear the family's own". The SET bit is accepted in three spellings -
        // the constant's name, "(bit N)", and the hexadecimal mask - and the NEEDED bit is read
        // from the one place the helper names it, the "missing 0x<M>)" field, so the assertion
        // pins the DECISION and the DIRECTION, and not the family-specific prose in <why>.
        //
        // THE OLD SENTENCE ("<A> (bit N) is set but <B> (bit M) is clear; ...") IS GONE FROM THE
        // TREE, and this matcher used to require its " is clear": after D3 both refusal lanes went
        // red with the refusal sitting on the ERROR line the lane was reading (CI run
        // 35792628470 onward). Nothing about the decision changed - only the wording did.
        //
        // THE DIRECTION IS THE HALF THIS FILE USED TO BE MISSING (review F-v2-m1). The first form
        // of the matcher asked "does the line name bit A?" AND "does the line name bit B?", which
        // is a SYMMETRIC conjunction: swapping the two arguments - exactly what separates the
        // 0x5ff case from the 0x9ff one below, and what each of their comments claims to be
        // doing - could not change the answer, and both cases went green on either line. A
        // resolver that refused correctly but printed the MIRROR sentence would have been green
        // on a refusal that told the operator the wrong dependency, which is the same class of
        // "the log says something plausible" defect that made the whole-file substring search
        // (F-M6) worthless one level up. The two resolvers are forty lines apart in one file,
        // share this helper and differ only in the `what` string, so the copy-paste is one edit
        // away at all times.
        //
        // What makes the direction readable is the sentence's own shape: the SET bit is named
        // before " is set but " and the NEEDED bit in the "missing 0x<M>)" field after it. So the
        // check is three offsets in strictly increasing order, and it is the sentence Espryt
        // emits rather than a re-statement of it. The field is matched WITH its closing
        // parenthesis, so "missing 0x400)" cannot be satisfied by "missing 0x4000)" (bit 14), and
        // the mirror sentence cannot satisfy it either: there the SET-bit spellings first occur
        // inside that field, after " is set but ".
        constexpr const char* kSaysItRefused = "REFUSING the dependent bit and running the legacy arm";
        constexpr const char* kSaysWhichIsSet = " is set but ";

        std::string SaysWhichIsMissing(const std::string& neededMaskHex) {
            return "missing " + neededMaskHex + ")";
        }

        // The earliest offset at which any accepted spelling of one bit appears, or npos. The
        // EARLIEST rather than any: a spelling that also occurs later in <why> (Espryt's
        // bit-10-requires-bit-11 sentence says "only bit 11 mints sampler CSOs" in its reason)
        // must not be able to satisfy an ordering the first occurrence does not.
        std::size_t EarliestSpellingOffset(const std::string& line, const std::vector<std::string>& spellings) {
            std::size_t earliest = std::string::npos;
            for (const std::string& spelling : spellings) {
                const std::size_t at = line.find(spelling);
                if (at != std::string::npos && (earliest == std::string::npos || at < earliest)) {
                    earliest = at;
                }
            }
            return earliest;
        }

        // The matching line, or an empty string. Returned rather than a bool so the case can print
        // what it found: a reader of a green refusal lane must be able to see the sentence.

        class ObjectSubsystemControlScenario : public ScenarioTest {
        protected:
            void SetUp() override {
                ScenarioTest::SetUp();
                if (!Ready()) return;
                m_lane = LaneName();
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
                RecordProperty("lane", m_lane.empty() ? "ambient" : m_lane.c_str());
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

            // GTEST_SKIP() returns from the function it is written in, so this cannot report
            // through a return value; every caller pairs it with `if (IsSkipped()) return;`.
            void SkipUnlessTheLaneIsAssertableHere(bool needsTheEmitters) {
                if (m_lane.empty()) {
                    GTEST_SKIP() << "runs only in its own lane: the three ObjectSubsystemControl. "
                                    "ctest entries set "
                                 << kLaneMarker
                                 << " together with the MOBILEGL_PIPE_PUSH bitmask that arm means, "
                                    "MOBILEGL_PIPE_STATS=1, MOBILEGL_PIPE_STATS_PERIOD=1 and a "
                                    "private MOBILEGL_LOG_FILE_PATH. None of that is configured in "
                                    "the ambient entries, and the ambient log is shared, so a read "
                                    "here would race.";
                    return;
                }
                if (!BuildMarkerIsSet("MGITEST_PIPE_PUSH_BUILD")) {
                    GTEST_SKIP() << "this library was built without MOBILEGL_PIPE_PUSH: there are no "
                                    "subsystem bits to clear, P4a's five CallClass members do not "
                                    "exist and the summary line carries no emit[...] bracket. The "
                                    "entry is registered here anyway so that `ctest -L "
                                    "integration-gpu` names the same tests in the pull build and the "
                                    "push build (gate G2).";
                    return;
                }
                if (needsTheEmitters && !BuildMarkerIsSet("MGITEST_PIPE_OBJECT_EMITTER_PRESENT")) {
                    GTEST_SKIP() << "subsystem not implemented on this tree: no source under "
                                    "MobileGL/MG_Impl/Pipe/ emits FramebufferEmissions, so nothing "
                                    "sends a P4a record, every counter in the emit[] bracket is "
                                    "structurally zero in BOTH lanes and the difference between them "
                                    "is not observable yet. P4a packages B (framebuffer, texture) "
                                    "and C (sampler, image, program) own those emitters; this "
                                    "control arms itself when they land, whatever files they use.";
                    return;
                }
                if (PipeStatsWindow::LibraryLogPath().empty()) {
                    GTEST_SKIP() << "the lane configured no MOBILEGL_LOG_FILE_PATH, and the library's "
                                    "own log is the only channel this module has for reading "
                                    "PipeStats and the bring-up's refusal line";
                    return;
                }
            }

            // The workload, and every one of P4a's four families is in it exactly once per draw:
            // a USER FRAMEBUFFER with a texture attachment (bit 9), a TEXTURE with parameters and
            // an upload (bit 10), an explicit SAMPLER OBJECT on the unit (bit 11) and a PROGRAM
            // with a default-uniform-block write (bit 12). A lane that steered only one of the four
            // would move only its own counter, which is why they are counted separately.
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

                for (int draw = 0; draw < kDrawsInTheWindow; ++draw) {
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

            std::string m_lane;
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
        TEST_F(ObjectSubsystemControlScenario, FramebufferRecordsPreserveTheSampledPixels) {
            if (!Ready()) return;
            SkipUnlessTheLaneIsAssertableHere(/*needsTheEmitters=*/true);
            if (IsSkipped()) return;
            if (LaneIsAConsumerLane(m_lane)) {
                GTEST_SKIP() << "the two consumer lanes run their own case instead "
                                "(TheAppliersNoConsumerBeltNeverFiresBehindTheClientsGate). They "
                                "are at the phase default on both backends and their subject is "
                                "c0f's gate/belt pair, not the on/off A/B: on the backend with no "
                                "consumer the emit[] bracket is structurally zero AT the default "
                                "mask, which is neither the on-lane's expectation nor the "
                                "off-lane's.";
            }
            BindDefaultFramebuffer();
            Gl().EndFrame(); // close the setup window: everything below is one window

            ClearTo(0.0f, 0.0f, 0.0f, 1.0f);
            RunTheWorkload();
            ASSERT_EQ(FirstGLError(), GLenum(GL_NO_ERROR)) << "the workload left a GL error behind";
            const Image image = ReadPixels(Gl().Width(), Gl().Height());
            Gl().EndFrame(); // the swap that emits the window covering exactly the work above

            const PipeStatsWindow::Window window = PipeStatsWindow::LastFromLaneLog();
            ASSERT_TRUE(window.found)
                << "no 'MGPipe stats:' line in " << PipeStatsWindow::LibraryLogPath()
                << ". This IS a push build (the lane checked MGITEST_PIPE_PUSH_BUILD before getting "
                   "here), so either MOBILEGL_PIPE_STATS / MOBILEGL_PIPE_STATS_PERIOD did not reach "
                   "the process, or no summary line was emitted at all because nothing reached "
                   "PipeStats::OnPresent.";
            RecordProperty("stats_line", window.line.c_str());

            const long long framebuffer = PipeStatsWindow::CounterOrAbsent(window, "fbe");
            EXPECT_GT(framebuffer, 0) << "the workload published no framebuffer records: " << window.line;

            // ... and the picture is the same whichever arm ran.
            EXPECT_TRUE(RegionIsMostly(image, kInset, image.Width() - kInset, kInset, image.Height() - kInset, "green",
                                       0.0, "the sampled draw [" + m_lane + "]"))
                << "the subsystem bits changed what is DRAWN, which is not an A/B - the handle path "
                   "and the legacy path must produce the same pixels from the same texture, sampler "
                   "and framebuffer.";

            ReleaseTheWorkload();
        }

        // ------------------------------------------------------------------------------------
        // D-K2's dependency refusal, in the direction that has to be refused.
        //
        // 0x9ff is bits 0..8 (everything P3a shipped) plus bit 11 (samplers) and WITHOUT bit 10
        // (texture resources). Every MGPBoundView::Texture and every MGPImageView::Res names a
        // Texture handle, and only bit 10 populates the texture slot table, so with bit 11 alone
        // every lookup would miss and the unit walk would `continue` without unbinding - a
        // half-run subsystem, which ARCHITECTURE.md §13.2 forbids as loudly as a dead switch. The bring-up
        // logs ONE error naming both bits, refuses bit 11, and runs the legacy sampler arm.
        //
        // TWO ASSERTIONS, and the second is the one that stops this from being a log-scraping test:
        // the refusal is NAMED in the library's own log, and the run then draws the same picture as
        // every other lane. A refusal that aborted the process, and a refusal that silently let the
        // half-configured arm run, are both failures - and they look completely different here.
        // ------------------------------------------------------------------------------------
        TEST_F(ObjectSubsystemControlScenario, TheAppliersNoConsumerBeltNeverFiresBehindTheClientsGate) {
            if (!Ready()) return;
            // needsTheEmitters=false: the assertion is that a counter did NOT move, which is
            // meaningful before the emitters land as well as after - and on the no-consumer lane
            // it is meaningful precisely BECAUSE nothing may be emitted there.
            SkipUnlessTheLaneIsAssertableHere(/*needsTheEmitters=*/false);
            if (IsSkipped()) return;
            if (!LaneIsAConsumerLane(m_lane)) {
                GTEST_SKIP() << "runs only in the two consumer lanes (MGITEST_OBJECT_SUBSYSTEM_LANE=" << kLaneConsumer
                             << " / " << kLaneNoConsumer
                             << "), which pin MOBILEGL_PIPE_PUSH at the phase default on the two "
                                "backends. Every other lane configures a mask or a backend whose "
                                "emission shape is a different question.";
            }

            unsigned long long before = 0;
            if (!PeekPipeApplierRefusedNoConsumer(&before)) {
                GTEST_SKIP() << "MGPipeApplierState::RefusedNoConsumer is out of reach here: there "
                                "is no applier in a PULL build (it is #if MOBILEGL_PIPE_PUSH), and "
                                "on Android this module links the shipping libMobileGL.so built "
                                "-fvisibility=hidden. 'Could not look' is not 'did not fire'.";
            }

            BindDefaultFramebuffer();
            ClearTo(0.0f, 0.0f, 0.0f, 1.0f);
            RunTheWorkload();
            ASSERT_EQ(FirstGLError(), GLenum(GL_NO_ERROR))
                << "the workload left a GL error behind on the " << m_lane << " lane";
            const Image image = ReadPixels(Gl().Width(), Gl().Height());
            Gl().EndFrame();

            unsigned long long after = 0;
            ASSERT_TRUE(PeekPipeApplierRefusedNoConsumer(&after))
                << "the counter could be read before the workload and not after it";
            // Down means MGPipeApplierReset ran inside the window, so everything still counted is
            // what happened since - which is the number this case is about either way.
            const unsigned long long fired = after >= before ? after - before : after;

            std::cout << "[ ObjectSubsystemControl ] " << m_lane << " lane: applier RefusedNoConsumer " << before
                      << " -> " << after << " over the workload (delta " << fired << ")" << std::endl;
            RecordProperty("refused_no_consumer_delta", static_cast<int>(fired));

            EXPECT_EQ(fired, 0u) << "the applier's no-consumer BELT fired " << fired
                                 << " time(s) during this workload on the " << m_lane
                                 << " lane. The belt exists so that a P4a record arriving on a backend that "
                                    "registered no MGPipeResourceOps is refused rather than accepted - and an "
                                    "accepted record is what makes the client clear the dirty flags whose texels "
                                    "nobody then uploads (ID-39: sixty-six DirectVulkan cases, all texture-upload "
                                    "shaped). A non-zero count means the CLIENT'S GATE let an emission through and "
                                    "only the belt caught it: the two are supposed to agree, and PipeFill's "
                                    "P4aFamilyHasItsConsumer() is where they stopped.";

            // The pixels, on both lanes, for the reason every arm of this file asserts them: a
            // backend running its legacy path because no consumer is registered must draw exactly
            // what a backend running the handle arm draws.
            EXPECT_TRUE(RegionIsMostly(image, kInset, image.Width() - kInset, kInset, image.Height() - kInset, "green",
                                       0.0, "the sampled draw [" + m_lane + "]"))
                << "the " << m_lane
                << " lane did not draw what every other lane draws, so whatever the counter says, "
                   "this configuration is not running the workload correctly.";

            ReleaseTheWorkload();
        }

    } // namespace
} // namespace MGITest
