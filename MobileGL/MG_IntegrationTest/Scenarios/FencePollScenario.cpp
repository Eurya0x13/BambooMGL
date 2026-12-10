// MobileGL - MobileGL/MG_IntegrationTest/Scenarios/FencePollScenario.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header
//
// P10 (A §1): FENCE POLLS ANSWERED FROM THE REVERSE CHANNEL.
//
// A glClientWaitSync / glGetSynciv(GL_SYNC_STATUS) used to be a kWaitReply record: its answer
// came back only after the server had applied every record before it, so a poll was a full
// pipeline drain and, over TCP, a round trip - once per frame in Minecraft's fence use. Now the
// server reports each fence the GPU finishes (kEventFenceSignaled) and the client answers polls
// from those reports; the Nth unanswered zero-timeout poll in a row (MOBILEGL_IPC_POLL_ESCALATE)
// still crosses, which is what bounds a loop whose report is late.
//
// Three cases. The first is ordinary GL - the idiom's two poll loops end - and its flush-bit arm
// runs on the monolith lanes too. The other two are about the wire and skip where there is none.

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <string>
#include <thread>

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
        using Clock = std::chrono::steady_clock;
        constexpr auto kLoopBound = std::chrono::seconds(10);

        class FencePollScenario : public ScenarioTest {
        protected:
            // Some GPU work for a fence to wait behind.
            static void QueueWork() {
                glClearColor(0.25f, 0.5f, 0.75f, 1.0f);
                glClear(GL_COLOR_BUFFER_BIT);
            }
        };

        // A flushed fence must eventually signal even when polled with a zero timeout.
        TEST_F(FencePollScenario, ZeroTimeoutPollLoopsEndInBoundedTime) {
            if (!Ready()) return;
            {
                constexpr GLbitfield flags = GL_SYNC_FLUSH_COMMANDS_BIT;
                QueueWork();
                GLsync sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
                ASSERT_NE(sync, nullptr);
                const auto start = Clock::now();
                GLenum status = GL_TIMEOUT_EXPIRED;
                unsigned long long polls = 0;
                while ((status = glClientWaitSync(sync, flags, 0)) == GL_TIMEOUT_EXPIRED &&
                       Clock::now() - start < kLoopBound) {
                    ++polls;
                }
                EXPECT_TRUE(status == GL_ALREADY_SIGNALED || status == GL_CONDITION_SATISFIED)
                    << "glClientWaitSync(flags 0x" << std::hex << flags << std::dec << ", 0) still " << status
                    << " after " << polls << " polls";
                glDeleteSync(sync);
            }
            QueueWork();
            GLsync sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            ASSERT_NE(sync, nullptr);
            const auto start = Clock::now();
            GLint value = GL_UNSIGNALED;
            while (value != GL_SIGNALED && Clock::now() - start < kLoopBound) {
                glGetSynciv(sync, GL_SYNC_STATUS, 1, nullptr, &value);
            }
            EXPECT_EQ(value, GL_SIGNALED) << "glGetSynciv(GL_SYNC_STATUS) never read signaled";
            glDeleteSync(sync);
            EXPECT_EQ(FirstGLError(), static_cast<GLenum>(GL_NO_ERROR));
        }

    } // namespace
} // namespace MGITest
