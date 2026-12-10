// MobileGL - MobileGL/MG_IntegrationTest/Scenarios/PersistentCoherentMapScenario.cpp
// Copyright (c) 2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include <array>
#include <cstdlib>
#include <cstring>
#include <string>

#include "../Harness/HeadlessGL.h"
#include "../Harness/PersistentMapPeek.h"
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

        constexpr const char* kVertexSource = R"(#version 330 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec3 aColor;
out vec3 vColor;
void main() {
    vColor = aColor;
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)";

        constexpr const char* kFragmentSource = R"(#version 330 core
in vec3 vColor;
out vec4 oColor;
void main() { oColor = vec4(vColor, 1.0); }
)";

        struct Vertex {
            float x, y;
            float r, g, b;
        };

        // A full-viewport quad as two triangles, flat-colored: one region readback then speaks
        // for the whole draw, and an offender pixel is a real disagreement rather than an
        // interpolation difference between two drivers.
        std::array<Vertex, 6> Quad(float r, float g, float b) {
            return {{
                {-1.f, -1.f, r, g, b},
                {1.f, -1.f, r, g, b},
                {1.f, 1.f, r, g, b},
                {-1.f, -1.f, r, g, b},
                {1.f, 1.f, r, g, b},
                {-1.f, 1.f, r, g, b},
            }};
        }

        constexpr GLsizeiptr kQuadBytes = GLsizeiptr(sizeof(Vertex) * 6);
        constexpr GLbitfield kCoherentFlags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
        // b1-v1.md 4.1 item 7, asserted rather than commented. GL_MAP_FLUSH_EXPLICIT_BIT would
        // take this buffer OUT of the client's live-persistent-map set on purpose - the
        // application announces its own writes through resource_flush_range and the push ships
        // nothing - so a flag added here would turn every assertion below into a statement about
        // a different mechanism, and it would still draw the right pixels under monolith.
        static_assert((kCoherentFlags & GL_MAP_FLUSH_EXPLICIT_BIT) == 0,
                      "this scenario is about the PUSH, which is defined only for a persistent "
                      "write map that is NOT FLUSH_EXPLICIT (BufferObject.cpp:645-661)");

        constexpr const char* kCounterLaneMarker = "MGITEST_PMAP_LANE";

        // Draws issued against the mapping inside the counted window. One mapping, many draws:
        // "one per acquisition" (1) and "one per draw" (kDrawsInTheWindow) have to be different
        // numbers or the assertion cannot tell them apart.
        constexpr int kDrawsInTheWindow = 4;

        // Acquisitions the counted window performs: exactly one glMapBufferRange of exactly one
        // freshly defined immutable store.
        constexpr long long kExpectedRoundtrips = 1;

        bool BuildMarkerIsSet(const char* name) {
            const char* value = std::getenv(name);
            return value != nullptr && value[0] == '1' && value[1] == '\0';
        }

        // A store defined with the three bits and mapped once, or a reason the driver refused.
        // Returns false WITHOUT touching gtest state, so it can be called from a helper: a
        // GTEST_SKIP() inside a value-returning function does not compile (the macro expands to
        // a bare `return`), and every earlier attempt to hide one in a factory grew a second
        // "did it skip" channel that drifted from the first.
        struct CoherentStore {
            unsigned int vbo = 0;
            void* map = nullptr;
            std::string refusal;
        };

        CoherentStore MakeCoherentlyMappedQuadStore() {
            CoherentStore store;
            glGenBuffers(1, &store.vbo);
            glBindBuffer(GL_ARRAY_BUFFER, store.vbo);
            glBufferStorage(GL_ARRAY_BUFFER, kQuadBytes, nullptr, kCoherentFlags);
            if (FirstGLError() != 0u) {
                glDeleteBuffers(1, &store.vbo);
                store.vbo = 0;
                store.refusal = "this driver has no immutable storage with GL_MAP_PERSISTENT_BIT|GL_MAP_COHERENT_BIT";
                return store;
            }
            // THE ONE ACQUISITION. Everything below writes through this pointer and never maps
            // again: AcquireMemoryRange only attempts an adoption while the store is not yet
            // resident, so a second map would emit a second map_persistent and make the counted
            // window's expected mpr a function of how often the test remapped.
            store.map = glMapBufferRange(GL_ARRAY_BUFFER, 0, kQuadBytes, kCoherentFlags);
            if (store.map == nullptr || FirstGLError() != 0u) {
                glDeleteBuffers(1, &store.vbo);
                store.vbo = 0;
                store.map = nullptr;
                store.refusal = "glMapBufferRange(PERSISTENT|WRITE|COHERENT) was refused";
            }
            return store;
        }

        void DescribeAttributes() {
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), nullptr);
            glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), reinterpret_cast<void*>(2 * sizeof(float)));
            glEnableVertexAttribArray(0);
            glEnableVertexAttribArray(1);
        }

        class PersistentCoherentMapScenario : public ScenarioTest {
        protected:
            void SetUp() override {
                ScenarioTest::SetUp();
                // Ready() is false both when there is no GPU and when the base SetUp skipped a
                // Split lane that has no client to assert against (ScenarioFixture.h).
                if (!Ready()) return;

                std::string error;
                m_program = CompileProgram(kVertexSource, kFragmentSource, &error);
                ASSERT_NE(m_program, 0u) << error;

                glGenVertexArrays(1, &m_vao);
                glBindVertexArray(m_vao);
                const CoherentStore store = MakeCoherentlyMappedQuadStore();
                if (!store.refusal.empty()) {
                    GTEST_SKIP() << store.refusal;
                }
                m_vbo = store.vbo;
                m_map = store.map;
                // b1-v1.md 4.1 item 1, IMMEDIATELY AFTER THE MAP and before anything else can
                // change the answer. This is the assertion that decides whether the rest of the
                // scenario means anything.
                AssertOrPersistentMaps(m_vbo, "immediately after the map");
                if (IsSkipped() || HasFatalFailure()) return;
                AssertMembership(m_vbo, "immediately after the map");
                if (IsSkipped() || HasFatalFailure()) return;
                DescribeAttributes();
                ASSERT_EQ(FirstGLError(), 0u) << "configuring the VAO over the coherently mapped store";
            }

            void AssertOrPersistentMaps(unsigned int vbo, const char* when) {
                const std::string declared = DeclaredPersistentMapArm();
                if (!PersistentMapPeekAvailable()) {
                    if (!declared.empty()) {
                        GTEST_SKIP() << "this lane declares the " << declared
                                     << " arm but Harness/PersistentMapPeek cannot look in this "
                                        "build (on Android this module links the shipping "
                                        "libMobileGL.so, built -fvisibility=hidden, so no internal "
                                        "symbol resolves). 'Could not look' is not 'it was "
                                     << declared << "'.";
                    }
                    RecordProperty("persistent_map_arm", "unknown");
                    return;
                }
                bool adopted = false;
                ASSERT_TRUE(PeekBufferIsAdoptedPersistentMap(vbo, &adopted))
                    << "no frontend BufferObject behind GL buffer " << vbo << " " << when;
                const char* arm = adopted ? "adopted" : "emulated";
                // REMEMBERED, because AssertMembership's expectation is a function of it (ID-42)
                // and the two have to be talking about ONE observation of ONE buffer. A second
                // peek would be a second question, and a scenario that asked it twice could
                // straddle a change and then compare two different moments.
                m_observedArm = adopted ? ObservedArm::Adopted : ObservedArm::Emulated;
                RecordProperty("persistent_map_arm", arm);
                if (declared.empty()) return;
                ASSERT_EQ(declared, std::string(arm))
                    << "the lane declared the " << declared << " arm and IsBackendPersistentMapped() " << when
                    << " says " << arm
                    << ". R-6 pins the split arm at adopt tier T2 = declined = emulated, and the two "
                       "arms are completely different code paths: adopted means the CPU shadow was "
                       "released and the application writes straight into storage the resource owner "
                       "minted, emulated means the shadow is the truth and every validate point has "
                       "to push blocks. Under inproc both render correctly, so pixels cannot tell "
                       "them apart - this is exit gate E3(d) and it is the only thing that can.";
            }

            void AssertMembership(unsigned int vbo, const char* when) {
                if (!PersistentMapTrackerAvailable()) {
                    RecordProperty("persistent_map_membership", "unavailable");
                    return;
                }
                if (m_observedArm == ObservedArm::NotLookedAt) {
                    // AssertOrPersistentMaps could not look, so there is no arm to condition on and
                    // "could not look" is not "it was emulated" (PersistentMapPeek.h). A lane that
                    // DECLARES an arm has already been skipped by AssertOrPersistentMaps in this case.
                    RecordProperty("persistent_map_membership", "arm unknown");
                    return;
                }
                const bool emulated = (m_observedArm == ObservedArm::Emulated);
                bool live = false;
                ASSERT_TRUE(PeekBufferIsLivePersistentMap(vbo, &live))
                    << "the tracker is compiled in but could not answer for GL buffer " << vbo << " " << when;
                RecordProperty("persistent_map_membership", live ? "member" : "not a member");
                EXPECT_EQ(live, emulated)
                    << "the client's live-persistent-map set is the set of maps the client still has "
                       "to PUSH, so membership follows the arm: on the emulated arm this "
                       "PERSISTENT|WRITE|COHERENT non-FLUSH_EXPLICIT map must be a member, and on "
                       "the adopted arm it must not be - IsLivePersistentMap's "
                       "IsBackendPersistentMapped() row takes it out, because an adopted store's "
                       "bytes are already in coherent GPU memory and there is nothing to ship. This "
                       "map landed in the "
                    << (emulated ? "emulated" : "adopted") << " arm " << when << " and the predicate "
                    << (live ? "made it a member" : "did not make it a member")
                    << ". The set is supposed to BE SyncPersistentMappedRange's early-out chain; if "
                       "they have drifted, the push either stops shipping this buffer's blocks or "
                       "starts shipping an adopted store's, and nothing else says so. (ID-42. The "
                       "arm-independent statement - that the predicate reads the chain and not the "
                       "adopt tier - is pinned by SplitBufferSet."
                       "TheAdoptedArmIsNotAMemberAndItIsTheChainRowThatSaysSo, not here.)";
            }

            void TearDown() override {
                if (!Ready()) return;
                glBindVertexArray(0);
                if (m_vbo != 0) {
                    glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
                    if (m_map != nullptr) glUnmapBuffer(GL_ARRAY_BUFFER);
                    glBindBuffer(GL_ARRAY_BUFFER, 0);
                    glDeleteBuffers(1, &m_vbo);
                }
                if (m_vao != 0) glDeleteVertexArrays(1, &m_vao);
                if (m_program != 0) glDeleteProgram(m_program);
                m_vbo = m_vao = m_program = 0;
                m_map = nullptr;
            }

            // Everything the draw needs, set once, so that the write/draw pairs below are
            // memcpy + glDrawArrays and nothing else.
            void ArmTheDrawState() {
                HeadlessGL& gl = Gl();
                BindDefaultFramebuffer();
                glViewport(0, 0, gl.Width(), gl.Height());
                glDisable(GL_SCISSOR_TEST);
                glDisable(GL_DEPTH_TEST);
                ClearTo(0.0f, 0.0f, 0.0f, 1.0f);
                glUseProgram(m_program);
                glBindVertexArray(m_vao);
                EXPECT_EQ(FirstGLError(), 0u) << "arming the draw state";
            }

            // THE WHOLE CONTRACT, IN TWO STATEMENTS. Nothing may be inserted between them - no
            // glGetError, no glBindBuffer, no assertion that calls into GL. See the file header.
            static void WriteThroughTheMapThenDraw(void* map, float r, float g, float b) {
                const std::array<Vertex, 6> quad = Quad(r, g, b);
                std::memcpy(map, quad.data(), sizeof(Vertex) * quad.size());
                glDrawArrays(GL_TRIANGLES, 0, 6);
            }

            // The whole surface minus an 8-pixel inset, so a primitive edge cannot contribute an
            // offender.
            ::testing::AssertionResult WholeSurfaceIs(const Image& image, const char* color, const std::string& when) {
                return RegionIsMostly(image, 8, image.Width() - 9, 8, image.Height() - 9, color, 0.0, when);
            }

            // The arm this scenario OBSERVED, as opposed to the one its lane declared. A lane may
            // declare none (the monolith counting lane does not), and the peek may be unable to
            // look at all, so the third state is not "assume emulated" - it is "there is no arm to
            // condition on", and AssertMembership records rather than asserts under it.
            enum class ObservedArm {
                NotLookedAt,
                Adopted,
                Emulated
            };
            ObservedArm m_observedArm = ObservedArm::NotLookedAt;

            unsigned int m_program = 0;
            unsigned int m_vao = 0;
            unsigned int m_vbo = 0;
            void* m_map = nullptr;
        };

    } // namespace

    // E3(b): map, write, draw, WRITE AGAIN, draw again, read back. The second write is announced
    // by nothing at all, so an implementation that pushed on an explicit buffer operation fails
    // here and only here.
    TEST_F(PersistentCoherentMapScenario, TwoWritesThroughTheCoherentPointerEachReachTheirOwnDraw) {
        if (!Ready() || IsSkipped()) return;
        ArmTheDrawState();

        WriteThroughTheMapThenDraw(m_map, 0.0f, 1.0f, 0.0f);
        const Image afterFirst = ReadPixels(Gl().Width(), Gl().Height());
        EXPECT_EQ(FirstGLError(), 0u);
        EXPECT_TRUE(WholeSurfaceIs(afterFirst, "green",
                                   "the first write through a PERSISTENT|WRITE|COHERENT mapping, with "
                                   "no GL call announcing it"));

        // The second write. Whatever carried the first one - an unmap, a flush, the definition
        // itself - is in the past; only a push taken at this draw's validate point can carry it.
        WriteThroughTheMapThenDraw(m_map, 1.0f, 0.0f, 0.0f);
        const Image afterSecond = ReadPixels(Gl().Width(), Gl().Height());
        EXPECT_EQ(FirstGLError(), 0u);
        EXPECT_TRUE(WholeSurfaceIs(afterSecond, "red",
                                   "the SECOND write through the same mapping, announced by nothing: "
                                   "this is exit gate E3(b), and a 'push on the next explicit buffer "
                                   "operation' implementation reads back the FIRST write's color here"));
        // E3(d) again, AFTER the draws: b1-v1.md 4.1 item 5 asks that the arm hold across the
        // whole scenario, not only at the map. A late adoption - the owner declining once and
        // minting on a later validate point - would leave the first assertion true and this one
        // false, and would be invisible in every pixel this case reads.
        AssertOrPersistentMaps(m_vbo, "after both writes and both draws");
        Gl().EndFrame();
    }

    // The same claim across a frame boundary, because the dirty-block set is per-frame state on
    // the client and a tracker that cleared it at Present without pushing would pass the case
    // above and fail this one.
    TEST_F(PersistentCoherentMapScenario, AWriteAfterAFrameBoundaryReachesTheNextFramesDraw) {
        if (!Ready() || IsSkipped()) return;
        ArmTheDrawState();

        WriteThroughTheMapThenDraw(m_map, 0.0f, 1.0f, 0.0f);
        const Image first = ReadPixels(Gl().Width(), Gl().Height());
        EXPECT_TRUE(WholeSurfaceIs(first, "green", "frame 0's write through the mapping"));
        Gl().EndFrame();

        ArmTheDrawState();
        WriteThroughTheMapThenDraw(m_map, 1.0f, 0.0f, 0.0f);
        const Image second = ReadPixels(Gl().Width(), Gl().Height());
        EXPECT_EQ(FirstGLError(), 0u);
        EXPECT_TRUE(WholeSurfaceIs(second, "red", "frame 1's write through the SAME mapping, after a Present"));
        AssertOrPersistentMaps(m_vbo, "after a frame boundary and two draws");
        Gl().EndFrame();
    }

    // E3(a): the push is the ONLY route a coherent write takes to the server. The cases above go
    // green just as well if something else delivered the bytes - an unmap or flush record, a
    // whole-buffer re-sync, the live-host-writes state record, an inproc server reading client
    // memory - so this one takes the push away and requires the draws to miss the write, within
    // one frame and across a Present (the two shapes the cases above draw). Forget is what an
    // unmap or a destroy calls and leaves the mapping itself alone; the re-announce is the call
    // every map-state change makes, and the next draw must see the latest write.




} // namespace MGITest
