// MobileGL - MobileGL/MG_Test/Util/VecRange1DTest.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include <gtest/gtest.h>
#include <MG_Util/Math/VectorTypes.h>

#include <algorithm>
#include <random>

namespace {
    using MobileGL::Double;
    using MobileGL::Range1D;
    using MobileGL::SizeT;
    using MobileGL::VecRange1D;
    using MobileGL::Vector;

    // Reference implementation matching the original single-element erase loop step for step.
    struct ReferenceRange1D {
        Vector<Range1D> ranges;
        SizeT overallMaxEnd = 0;

        void Add(const Range1D& newRange, Double ratio, SizeT* outMinStart, SizeT* outMaxEnd) {
            if (ranges.empty()) {
                ranges.push_back(newRange);
                overallMaxEnd = newRange.end;
                if (outMinStart) *outMinStart = ranges.front().start;
                if (outMaxEnd) *outMaxEnd = overallMaxEnd;
                return;
            }

            auto it = std::lower_bound(ranges.begin(), ranges.end(), newRange.start,
                                       [](const Range1D& a, SizeT valueStart) { return a.start < valueStart; });
            SizeT pos = static_cast<SizeT>(std::distance(ranges.begin(), it));

            auto calcGap = [](const Range1D& a, const Range1D& b) -> SizeT {
                return (b.start > a.end) ? (b.start - a.end) : 0;
            };
            auto calcThreshold = [ratio](const Range1D& a, const Range1D& b) -> SizeT {
                SizeT minStart = (a.start < b.start) ? a.start : b.start;
                SizeT maxEnd = (a.end > b.end) ? a.end : b.end;
                SizeT span = (maxEnd > minStart) ? (maxEnd - minStart) : 0;
                return static_cast<SizeT>(static_cast<Double>(span) * ratio);
            };

            if (pos >= ranges.size()) {
                Range1D& last = ranges.back();
                if (calcGap(last, newRange) <= calcThreshold(last, newRange)) {
                    last.end = std::max(last.end, newRange.end);
                    overallMaxEnd = std::max(overallMaxEnd, last.end);
                } else {
                    ranges.push_back(newRange);
                    overallMaxEnd = std::max(overallMaxEnd, newRange.end);
                }
                if (outMinStart) *outMinStart = ranges.front().start;
                if (outMaxEnd) *outMaxEnd = overallMaxEnd;
                return;
            }

            bool merged = false;
            if (pos > 0) {
                Range1D& prev = ranges[pos - 1];
                if (calcGap(prev, newRange) <= calcThreshold(prev, newRange)) {
                    prev.end = std::max(prev.end, newRange.end);
                    overallMaxEnd = std::max(overallMaxEnd, prev.end);
                    SizeT writeIdx = pos - 1;
                    while (writeIdx + 1 < ranges.size()) {
                        Range1D& cur = ranges[writeIdx];
                        Range1D& nxt = ranges[writeIdx + 1];
                        if (calcGap(cur, nxt) <= calcThreshold(cur, nxt)) {
                            cur.end = std::max(cur.end, nxt.end);
                            ranges.erase(ranges.begin() + static_cast<std::ptrdiff_t>(writeIdx + 1));
                            overallMaxEnd = std::max(overallMaxEnd, cur.end);
                        } else {
                            break;
                        }
                    }
                    merged = true;
                }
            }

            if (!merged) {
                Range1D& cur = ranges[pos];
                if (calcGap(newRange, cur) <= calcThreshold(newRange, cur)) {
                    cur.start = std::min(cur.start, newRange.start);
                    cur.end = std::max(cur.end, newRange.end);
                    overallMaxEnd = std::max(overallMaxEnd, cur.end);
                    SizeT writeIdx = pos;
                    while (writeIdx + 1 < ranges.size()) {
                        Range1D& cur2 = ranges[writeIdx];
                        Range1D& nxt = ranges[writeIdx + 1];
                        if (calcGap(cur2, nxt) <= calcThreshold(cur2, nxt)) {
                            cur2.end = std::max(cur2.end, nxt.end);
                            ranges.erase(ranges.begin() + static_cast<std::ptrdiff_t>(writeIdx + 1));
                            overallMaxEnd = std::max(overallMaxEnd, cur2.end);
                        } else {
                            break;
                        }
                    }
                } else {
                    ranges.insert(ranges.begin() + static_cast<std::ptrdiff_t>(pos), newRange);
                    overallMaxEnd = std::max(overallMaxEnd, newRange.end);
                }
            }

            if (outMinStart) *outMinStart = ranges.front().start;
            if (outMaxEnd) *outMaxEnd = overallMaxEnd;
        }
    };

    TEST(VecRange1DTest, CollapsesManyFragmentsInBothMergeBranches) {
        // Branch 2 (pos == 0): covering range starts at 0 and collapses all 1024 segments.
        VecRange1D currentBranch;
        for (SizeT i = 0; i < 1024; ++i) {
            currentBranch.Add(Range1D{i * 256, i * 256 + 64});
        }
        ASSERT_EQ(currentBranch.size(), 1024u);

        SizeT minStart = 999;
        SizeT maxEnd = 0;
        currentBranch.Add(Range1D{0, 1024 * 256}, 0.07, &minStart, &maxEnd);
        ASSERT_EQ(currentBranch.size(), 1u);
        EXPECT_EQ(currentBranch[0].start, 0u);
        EXPECT_EQ(currentBranch[0].end, 1024u * 256u);
        EXPECT_EQ(minStart, 0u);
        EXPECT_EQ(maxEnd, 1024u * 256u);
        EXPECT_EQ(currentBranch.GetOverallMinStart(), 0u);
        EXPECT_EQ(currentBranch.GetOverallMaxEnd(), 1024u * 256u);

        // Branch 1 (pos > 0, merges into prev): bridges a middle prefix while leaving trailing segments.
        VecRange1D prevBranch;
        for (SizeT i = 0; i < 16; ++i) {
            prevBranch.Add(Range1D{i * 1000, i * 1000 + 64});
        }
        ASSERT_EQ(prevBranch.size(), 16u);
        prevBranch.Add(Range1D{50, 5050}, 0.07, &minStart, &maxEnd);
        EXPECT_EQ(minStart, 0u);
        EXPECT_EQ(maxEnd, 15u * 1000u + 64u);
        EXPECT_EQ(prevBranch.front().start, 0u);
        EXPECT_EQ(prevBranch.front().end, 5064u);
        EXPECT_EQ(prevBranch.back().start, 15000u);
        EXPECT_EQ(prevBranch.back().end, 15064u);
        EXPECT_EQ(prevBranch.size(), 11u);
    }

    TEST(VecRange1DTest, PreservesExactGapThresholdAndContainmentSemantics) {
        // Gap == floor(span * 0.07) merges; gap == floor(span * 0.07) + 1 stays separate.
        // span = 1000 -> threshold = 70.
        VecRange1D atBoundary;
        atBoundary.Add(Range1D{0, 500});
        atBoundary.Add(Range1D{570, 1000});
        ASSERT_EQ(atBoundary.size(), 1u);
        EXPECT_EQ(atBoundary[0].start, 0u);
        EXPECT_EQ(atBoundary[0].end, 1000u);

        VecRange1D pastBoundary;
        pastBoundary.Add(Range1D{0, 500});
        pastBoundary.Add(Range1D{571, 1000});
        ASSERT_EQ(pastBoundary.size(), 2u);

        // Contained sub-range leaves bounds and maxEnd intact.
        SizeT minStart = 0;
        SizeT maxEnd = 0;
        atBoundary.Add(Range1D{100, 200}, 0.07, &minStart, &maxEnd);
        ASSERT_EQ(atBoundary.size(), 1u);
        EXPECT_EQ(atBoundary[0].start, 0u);
        EXPECT_EQ(atBoundary[0].end, 1000u);
        EXPECT_EQ(minStart, 0u);
        EXPECT_EQ(maxEnd, 1000u);
    }

    TEST(VecRange1DTest, MatchesReferenceOnRandomizedSequences) {
        std::mt19937 rng(0x5EED1234u);
        std::uniform_int_distribution<SizeT> startDist(0, 4096);
        std::uniform_int_distribution<SizeT> lenDist(1, 512);

        for (int trial = 0; trial < 32; ++trial) {
            VecRange1D actual;
            ReferenceRange1D expected;
            for (int step = 0; step < 128; ++step) {
                const SizeT start = startDist(rng);
                const SizeT end = start + lenDist(rng);
                SizeT actualMin = 0, actualMax = 0;
                SizeT expectedMin = 0, expectedMax = 0;
                actual.Add(Range1D{start, end}, 0.07, &actualMin, &actualMax);
                expected.Add(Range1D{start, end}, 0.07, &expectedMin, &expectedMax);

                ASSERT_EQ(actual.size(), expected.ranges.size()) << "trial=" << trial << " step=" << step;
                EXPECT_EQ(actualMin, expectedMin);
                EXPECT_EQ(actualMax, expectedMax);
                EXPECT_EQ(actual.GetOverallMaxEnd(), expected.overallMaxEnd);
                for (SizeT i = 0; i < actual.size(); ++i) {
                    EXPECT_EQ(actual[i].start, expected.ranges[i].start);
                    EXPECT_EQ(actual[i].end, expected.ranges[i].end);
                }
            }
        }
    }
} // namespace
