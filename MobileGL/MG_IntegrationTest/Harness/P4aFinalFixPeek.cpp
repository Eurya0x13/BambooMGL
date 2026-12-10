// MobileGL - MobileGL/MG_IntegrationTest/Harness/P4aFinalFixPeek.cpp
// Copyright (c) 2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "P4aFinalFixPeek.h"

#if !defined(__ANDROID__)
#include <MG_Pipe/MGPipe.h>
#include <MG_Pipe/MGPipeTypes.h>
#include <MG_Pipe/PipeApply.h>
#include <MG_Util/Metrics/PipeStats.h>
#define MGITEST_P4A_FINALFIX_PEEK_LIVE 1
#endif

namespace MGITest {

#if defined(MGITEST_P4A_FINALFIX_PEEK_LIVE)
    namespace {
        namespace MGP = MobileGL::MG_Pipe;
    } // namespace

    bool PeekPipeStatsTextureRemintPulls(unsigned long long* out) {
        if (out == nullptr) return false;
        namespace Stats = MobileGL::MG_Util::PipeStats;
        if (!Stats::Enabled()) Stats::SetEnabledForTesting(true);
        *out = static_cast<unsigned long long>(Stats::TotalCalls(Stats::CallClass::TextureRemintPulls));
        return true;
    }

    bool PeekPipeStatsTextureUploadEmissions(unsigned long long* out) {
        if (out == nullptr) return false;
        namespace Stats = MobileGL::MG_Util::PipeStats;
        if (!Stats::Enabled()) Stats::SetEnabledForTesting(true);
        *out = static_cast<unsigned long long>(Stats::TotalCalls(Stats::CallClass::TextureUploadEmissions));
        return true;
    }
#else
    bool PeekPipeStatsTextureRemintPulls(unsigned long long*) {
        return false;
    }
    bool PeekPipeStatsTextureUploadEmissions(unsigned long long*) {
        return false;
    }
#endif

} // namespace MGITest
