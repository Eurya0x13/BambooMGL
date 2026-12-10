// MobileGL - MobileGL/MG_Test/Pipe/MagmaPipeIdentityTest.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

// Magma's server-side program source and run-ahead capability, the parts of this suite that
// outlived the {slot, gen} mint. P13 W6 deleted MagmaPipeIdentityTables and the claim rule
// with the frontend arm's VAO memos they keyed (the record arm keys every object on the
// applier's own {slot, gen}); their four cases went with them (docs/ci/ci-cleanup-log.md).
#include <gtest/gtest.h>

#include "Includes.h"
#include <MG_Pipe/MGPipe.h>
#include <MG_Pipe/MGPipeHandles.h>

#include <Config.h>

using namespace MobileGL;

namespace {
    using MG_Pipe::MGPipeHandle;

    // Historical test name retained. Each backend's readiness is now a real gate:
    // false forbids the capability, true permits it. Production keeps its own
    // Magma readiness constant, which the bootstrap and GPU queue tests also check.
    TEST(MagmaPipeIdentityTest, AMagmaServerNeverPublishesTheRunAheadCapBit) {
        EXPECT_EQ(MG_Pipe::MGPipeRunAheadCapBitsFor(BackendType::DirectVulkan, /*ready=*/false), 0u);
        EXPECT_EQ(MG_Pipe::MGPipeRunAheadCapBitsFor(BackendType::DirectVulkan, /*ready=*/true),
                  static_cast<Uint64>(MG_Pipe::kCapRunAheadApply));
        EXPECT_EQ(MG_Pipe::MGPipeRunAheadCapBitsFor(BackendType::Unknown, /*ready=*/true), 0u);

        // And the Espryt half, so the case says what the arm IS and not only what it is not:
        // the bit is published for DirectGLES and ONLY once the integration commit flips
        // kMGPipeP5eRunAheadReady. Until then every P5e package lands with the wait rule inert.
        EXPECT_EQ(MG_Pipe::MGPipeRunAheadCapBitsFor(BackendType::DirectGLES, /*ready=*/false) &
                      static_cast<Uint64>(MG_Pipe::kCapRunAheadApply),
                  0u);
        EXPECT_EQ(MG_Pipe::MGPipeRunAheadCapBitsFor(BackendType::DirectGLES, /*ready=*/true) &
                      static_cast<Uint64>(MG_Pipe::kCapRunAheadApply),
                  static_cast<Uint64>(MG_Pipe::kCapRunAheadApply));

        // Bit 10 and nothing else: the arm contributes ONE bit, so a future editor cannot fold
        // an unrelated capability into it and have the two pins above still pass.
        EXPECT_EQ(MG_Pipe::MGPipeRunAheadCapBitsFor(BackendType::DirectGLES, /*ready=*/true),
                  static_cast<Uint64>(MG_Pipe::kCapRunAheadApply));
        static_assert(static_cast<Uint64>(MG_Pipe::kCapRunAheadApply) == (1ull << 10),
                      "kCapRunAheadApply moved bit; CONTRACT-P5E table 0 names bit 10");
    }

    TEST(MagmaProgramSourceTest, ServerBindingTailsReplaceLinkTimeDefaults) {
        GTEST_SKIP() << "server program sources require the disaggregated build";
    }

    TEST(MagmaProgramSourceTest, ArrayUniformNamesResolveWithinTheArchivedUniform) {
        GTEST_SKIP() << "server program sources require the disaggregated build";
    }

    TEST(MagmaProgramSourceTest, ReusedHandlesAndRecordVersionsHaveDistinctCacheIdentity) {
        GTEST_SKIP() << "server program sources require the disaggregated build";
    }
} // namespace
