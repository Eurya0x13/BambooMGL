// BambooMGL - MobileGL/MG_Test/EGLState/AndroidFrameTraceTest.cpp
// Copyright (c) 2026 eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include <MG_Backend/DirectGLES/AndroidFrameObserver.h>
#include <gtest/gtest.h>
#include <vector>

namespace {
    using namespace BambooMGL_Backend::DirectGLES;

    struct AndroidFrameTrace : testing::Test {
        inline static std::vector<int> phases;
        inline static std::vector<std::int64_t> errors;
        inline static bool accept;
        inline static int display, surface, window;

        static bool Observe(void* d, void* s, void* w, int phase, std::int64_t error) {
            EXPECT_EQ(d, phase < 4 ? &display : nullptr);
            EXPECT_EQ(s, phase < 4 ? &surface : nullptr);
            EXPECT_EQ(w, phase < 4 ? &window : nullptr);
            phases.push_back(phase);
            errors.push_back(error);
            return accept;
        }

        void SetUp() override {
            phases.clear();
            errors.clear();
            accept = true;
            windowSwapObserver.store(Observe);
        }

        void TearDown() override { windowSwapObserver.store(nullptr); }
    };

    TEST_F(AndroidFrameTrace, DamageFailureAndPlainRetryReportTheirOwnResults) {
        int reads = 0;
        const auto error = [&] {
            ++reads;
            return EGL_BAD_SURFACE;
        };
        {
            const PresentTrace present;
            EXPECT_EQ(TraceWindowSwap(&display, &surface, &window, [] { return EGL_FALSE; }, error), EGL_FALSE);
            EXPECT_EQ(TraceWindowSwap(&display, &surface, &window, [] { return EGL_TRUE; }, error), EGL_TRUE);
        }
        EXPECT_EQ(reads, 1);
        EXPECT_EQ(phases, (std::vector<int>{4, 0, 2, 0, 1, 5}));
        EXPECT_EQ(errors, (std::vector<std::int64_t>{0, 0, EGL_BAD_SURFACE, 0, EGL_SUCCESS, 0}));
    }

    TEST_F(AndroidFrameTrace, DecliningObservationStillSwapsExactlyOnce) {
        accept = false;
        int swaps = 0;
        {
            const PresentTrace present;
            const auto swap = [&] {
                ++swaps;
                return EGL_TRUE;
            };
            EXPECT_EQ(TraceWindowSwap(&display, &surface, &window, swap, [] { return EGL_SUCCESS; }), EGL_TRUE);
        }
        EXPECT_EQ(swaps, 1);
        EXPECT_EQ(phases, (std::vector<int>{4, 0}));
    }

    TEST_F(AndroidFrameTrace, HostHandledPresentClosesTheOriginalObserverWithoutANativeAttempt) {
        {
            const PresentTrace present;
            windowSwapObserver.store(nullptr);
        }
        EXPECT_EQ(phases, (std::vector<int>{4, 5}));
    }
} // namespace
