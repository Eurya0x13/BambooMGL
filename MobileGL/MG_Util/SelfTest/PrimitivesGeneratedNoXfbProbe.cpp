// MobileGL - MobileGL/MG_Util/SelfTest/PrimitivesGeneratedNoXfbProbe.cpp
// Copyright (c) 2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "PrimitivesGeneratedNoXfbProbe.h"

namespace MobileGL::MG_Util::SelfTest {
    PrimitivesGeneratedNoXfbVerdict EvaluatePrimitivesGeneratedNoXfbVerdict(
        const PrimitivesGeneratedNoXfbMeasurement& measurement) {
        if (!measurement.ran || !measurement.trianglesPlain.drawn || !measurement.trianglesDiscard.drawn) {
            return PrimitivesGeneratedNoXfbVerdict::Inconclusive;
        }
        const PrimitivesGeneratedNoXfbShapeMeasurement* shapes[3] = {
            &measurement.trianglesPlain, &measurement.trianglesDiscard, &measurement.patchesDiscard};
        Bool anyStreamSilent = false;
        Bool allStreamExact = true;
        Bool allPrimitivesGeneratedExtExact = true;
        Bool allStatisticsExact = true;
        // Whether the statistics substitute DOMINATES the stream query shape by shape:
        // every shape the statistics do not answer exactly must be one the stream query
        // answered 0 for anyway. Without this, a plain-shape-only substitute could be
        // armed on a device whose stream query was RIGHT on a shape the statistics get
        // wrong - and the renderer reroutes every XFB-inactive draw, so that shape would
        // be downgraded from correct to wrong. "Never worse per draw" is what makes
        // arming on an uncharacterized driver defensible; it has to be measured, not
        // assumed.
        Bool statisticsDominateStream = true;
        for (const auto* shape : shapes) {
            if (!shape->drawn) {
                continue;
            }
            if (shape->streamGenerated == 0) {
                anyStreamSilent = true;
            }
            if (shape->streamGenerated != shape->expectedPrimitives) {
                allStreamExact = false;
                // A nonzero wrong answer is neither the defect nor health: refuse
                // a verdict rather than repair a driver the probe does not
                // understand.
                if (shape->streamGenerated != 0) {
                    return PrimitivesGeneratedNoXfbVerdict::Inconclusive;
                }
            }
            if (!shape->primitivesGeneratedExtMeasured || shape->primitivesGeneratedExt != shape->expectedPrimitives) {
                allPrimitivesGeneratedExtExact = false;
            }
            if (!shape->statisticsMeasured || shape->statisticsClippingInput != shape->expectedPrimitives) {
                allStatisticsExact = false;
                // Only a shape the stream query was silent on may be left behind by
                // the substitute; a shape it answered exactly must not be traded away.
                if (shape->streamGenerated == shape->expectedPrimitives) {
                    statisticsDominateStream = false;
                }
            }
        }
        if (allStreamExact) {
            return PrimitivesGeneratedNoXfbVerdict::StreamCounts;
        }
        // At this point at least one drawn shape answered exactly 0.
        MOBILEGL_ASSERT(anyStreamSilent, "verdict fell through with no silent shape");
        if (allPrimitivesGeneratedExtExact) {
            return PrimitivesGeneratedNoXfbVerdict::PrimitivesGeneratedExtSubstitute;
        }
        if (allStatisticsExact) {
            return PrimitivesGeneratedNoXfbVerdict::StatisticsSubstitute;
        }
        const auto& plain = measurement.trianglesPlain;
        const Bool plainStatisticsExact =
            plain.statisticsMeasured && plain.statisticsClippingInput == plain.expectedPrimitives;
        // Both halves are required: the substitute must repair the plain shape, AND it
        // must not cost any shape an answer the stream query already had right.
        return (plainStatisticsExact && statisticsDominateStream)
                   ? PrimitivesGeneratedNoXfbVerdict::StatisticsSubstitutePlainOnly
                   : PrimitivesGeneratedNoXfbVerdict::Unfixable;
    }

    PrimGenRerouteKind ChoosePrimitivesGeneratedReroute(MG_Config::QuirkOverride overrideSetting,
                                                        PrimitivesGeneratedNoXfbVerdict verdict,
                                                        Bool primitivesGeneratedQueryUsable,
                                                        Bool pipelineStatisticsEnabled) {
        switch (overrideSetting) {
        case MG_Config::QuirkOverride::ForceOff:
            return PrimGenRerouteKind::None;
        case MG_Config::QuirkOverride::ForceOn:
            // ForceOn bypasses the device verdict, never the structural checks:
            // without a hostable pool there is nothing to route through. The
            // dedicated query wins where both exist - its semantics are the GL
            // target's by definition.
            if (primitivesGeneratedQueryUsable) {
                return PrimGenRerouteKind::PrimitivesGeneratedExt;
            }
            return pipelineStatisticsEnabled ? PrimGenRerouteKind::ClippingStatistics : PrimGenRerouteKind::None;
        case MG_Config::QuirkOverride::Auto:
            break;
        }
        switch (verdict) {
        case PrimitivesGeneratedNoXfbVerdict::PrimitivesGeneratedExtSubstitute:
            return primitivesGeneratedQueryUsable ? PrimGenRerouteKind::PrimitivesGeneratedExt
                                                  : PrimGenRerouteKind::None;
        case PrimitivesGeneratedNoXfbVerdict::StatisticsSubstitute:
        case PrimitivesGeneratedNoXfbVerdict::StatisticsSubstitutePlainOnly:
            return pipelineStatisticsEnabled ? PrimGenRerouteKind::ClippingStatistics : PrimGenRerouteKind::None;
        case PrimitivesGeneratedNoXfbVerdict::Inconclusive:
        case PrimitivesGeneratedNoXfbVerdict::StreamCounts:
        case PrimitivesGeneratedNoXfbVerdict::Unfixable:
            break;
        }
        return PrimGenRerouteKind::None;
    }
} // namespace MobileGL::MG_Util::SelfTest
