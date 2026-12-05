// MobileGL - MobileGL/MG_Test/Util/TextureUploadPackingTest.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

// The sparse texture upload helpers: the packed staging page and the two-box split.
#include <gtest/gtest.h>
#include <MG_Util/Texture/PackedTextureUpload.h>
#include <MG_Util/Texture/TextureUploadBoxes.h>

#include <array>
#include <cstdint>
#include <initializer_list>
#include <vector>

namespace {
    namespace Packed = MobileGL::MG_Util::PackedTextureUpload;
    namespace Boxes = MobileGL::MG_Util::TextureUploadBoxes;

    // A level shadow whose every texel names its own coordinates, so a copied row shows where
    // it came from.
    struct Level {
        int width, height;
        std::vector<std::uint8_t> texels;

        Level(int w, int h) : width(w), height(h), texels(static_cast<std::size_t>(w) * h * Packed::BytesPerTexel) {
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w; ++x) {
                    std::uint8_t* texel = Texel(x, y);
                    texel[0] = static_cast<std::uint8_t>(x);
                    texel[1] = static_cast<std::uint8_t>(y);
                    texel[2] = static_cast<std::uint8_t>(x >> 8);
                    texel[3] = static_cast<std::uint8_t>(y >> 8);
                }
            }
        }

        std::uint8_t* Texel(int x, int y) {
            return texels.data() + (static_cast<std::size_t>(y) * width + x) * Packed::BytesPerTexel;
        }

        Packed::Region Region(int level, int x, int y, int w, int h) {
            return {Texel(x, y), static_cast<std::size_t>(width) * Packed::BytesPerTexel, level, x, y, w, h};
        }
    };

    TEST(PackedTextureUpload, AppliesRendererPolicyIndependentlyOfPboSupport) {
        EXPECT_TRUE(Packed::BatchingEnabled("Mali-G78", false));
        EXPECT_TRUE(Packed::BatchingEnabled("Mali-G925-Immortalis", false));
        EXPECT_FALSE(Packed::BatchingEnabled("Mali-T880", false));
        EXPECT_FALSE(Packed::BatchingEnabled("Adreno (TM) 740", false));
        EXPECT_TRUE(Packed::BatchingEnabled("Adreno (TM) 740", true));
        EXPECT_FALSE(Packed::BatchingEnabled("Software WebRender", true));
    }

    TEST(PackedTextureUpload, ClassifiesEachUpdateByItsOwnSize) {
        EXPECT_TRUE(Packed::CanBatch(512, 1));
        EXPECT_FALSE(Packed::CanBatch(513, 1));
        EXPECT_FALSE(Packed::CanBatch(0, 16));
        EXPECT_TRUE(Packed::CanBatch(255, 256, 65536));
        EXPECT_FALSE(Packed::CanBatch(256, 256, 65536));
        EXPECT_TRUE(Packed::CanBatch(511, 512, 262144));
        EXPECT_FALSE(Packed::CanBatch(512, 512, 262144));
        Level level(1024, 512);
        for (bool usePbo : {false, true}) {
            Packed::Plan plan;
            plan.Add(level.Region(0, 1, 3, 32, 4), usePbo);
            plan.Add(level.Region(0, 0, 0, 513, 1), usePbo);
            plan.Add(level.Region(0, 650, 300, 4, 32), usePbo);
            ASSERT_EQ(plan.direct.size(), 1u);
            ASSERT_EQ(plan.pages.size(), 1u);
            ASSERT_EQ(plan.pages[0].copies.size(), 2u);
        }
    }

    TEST(PackedTextureUpload, LargeClientImageSkipsTheCpuStagingCopy) {
        Level level(512, 512);
        Packed::Plan client, pbo;
        for (const int width : {256, 257}) {
            auto r = level.Region(0, 0, 0, width, 512);
            client.Add(r, false, 262144);
            pbo.Add(r, true, 262144);
        }
        ASSERT_EQ(client.standalone.size(), 1u);
        EXPECT_EQ(client.standalone[0].width, 257);
        ASSERT_EQ(client.pages.size(), 1u);
        EXPECT_EQ(client.pages[0].copies.size(), 1u);
        EXPECT_TRUE(pbo.standalone.empty());
        ASSERT_EQ(pbo.pages.size(), 2u);
    }

    TEST(PackedTextureUpload, ReusesFreeRectanglesAcrossPages) {
        Packed::Plan plan;
        for (int i = 0; i < 35; ++i)
            plan.Add({nullptr, 0, 0, 0, 0, 110, 90}, true);
        for (int level = 1; level < 5; ++level) {
            for (int i = 0; i < 3; ++i)
                plan.Add({nullptr, 0, level, 0, 0, (i == 2 ? 16 : 32) >> level, (i == 2 ? 64 : 16) >> level}, true);
        }
        // Reference layout from WebRender's GuillotineAllocator, including the unrounded first slot.
        ASSERT_EQ(plan.pages.size(), 3u);
        EXPECT_EQ(plan.pages[0].copies.size(), 29u);
        EXPECT_EQ(plan.pages[1].copies.size(), 17u);
        EXPECT_EQ(plan.pages[2].copies.size(), 1u);
    }

    TEST(PackedTextureUpload, AllocatesMultiplePagesAndCopiesOnlyTheSourceRows) {
        Level level(1024, 512);
        Packed::Plan plan;
        for (int i = 0; i < 47; ++i)
            plan.Add(level.Region(0, 3 * i, 2 * i, 120, 127), true);
        ASSERT_GT(plan.pages.size(), 1u);
        std::size_t count = 0;
        for (const auto& page : plan.pages) {
            std::vector<std::uint8_t> data(Packed::PageSide * page.height * Packed::BytesPerTexel, 0xcd);
            page.Write(data.data());
            std::vector<bool> occupied(Packed::PageSide * page.height);
            for (const auto& copy : page.copies) {
                const auto& r = copy.region;
                ++count;
                ASSERT_GE(copy.x, 0);
                ASSERT_GE(copy.y, 0);
                ASSERT_LE(copy.x + r.width, page.width);
                ASSERT_LE(copy.y + r.height, page.height);
                for (int y = 0; y < r.height; ++y) {
                    const auto index = (copy.y + y) * Packed::PageSide + copy.x;
                    ASSERT_EQ(std::memcmp(data.data() + index * Packed::BytesPerTexel, r.source + y * r.sourcePitch,
                                          r.width * Packed::BytesPerTexel),
                              0);
                    for (int x = 0; x < r.width; ++x) {
                        ASSERT_FALSE(occupied[index + x]);
                        occupied[index + x] = true;
                    }
                }
            }
        }
        EXPECT_EQ(count, 47u);
    }

    std::array<Boxes::Box, Boxes::MaxRegions> Regions(std::initializer_list<Boxes::Box> boxes) {
        std::array<Boxes::Box, Boxes::MaxRegions> regions{};
        std::size_t i = 0;
        for (const auto& box : boxes)
            regions[i++] = box;
        return regions;
    }

    bool Contains(const Boxes::Box& outer, const Boxes::Box& inner) {
        return outer.left <= inner.left && outer.top <= inner.top && outer.right >= inner.right &&
               outer.bottom >= inner.bottom;
    }

    TEST(TextureUploadBoxes, SplitsTwoSeparatedClusters) {
        const Boxes::Box a{0, 0, 16, 16}, b{20, 4, 36, 20}, c{400, 300, 416, 316}, d{420, 330, 436, 346};
        auto regions = Regions({c, a, d, b});
        const Boxes::Box bounds{0, 0, 436, 346};
        const auto split = Boxes::Split(bounds, regions, 4);
        ASSERT_TRUE(split.has_value());
        const auto& first = (*split)[0];
        const auto& second = (*split)[1];
        const bool firstHoldsLeft = Contains(first, a);
        const auto& left = firstHoldsLeft ? first : second;
        const auto& right = firstHoldsLeft ? second : first;
        EXPECT_TRUE(Contains(left, a) && Contains(left, b));
        EXPECT_TRUE(Contains(right, c) && Contains(right, d));
        EXPECT_LE(first.Texels() + second.Texels(), bounds.Texels() / 2);
        const bool disjoint = left.right <= right.left || left.bottom <= right.top;
        EXPECT_TRUE(disjoint);
    }

    TEST(TextureUploadBoxes, KeepsOneBoxWhenNoCutSeparatesTheRegions) {
        // Overlapping regions along the diagonal: no cut on either axis separates two groups.
        auto regions = Regions({{0, 0, 100, 100}, {90, 90, 190, 190}, {180, 180, 280, 280}});
        EXPECT_FALSE(Boxes::Split({0, 0, 280, 280}, regions, 3).has_value());
    }

    TEST(TextureUploadBoxes, SkipsSmallOrSingleRegionLevels) {
        EXPECT_FALSE(Boxes::WorthSearching({0, 0, 32, 32}, 4)) << "a small level keeps one job";
        EXPECT_FALSE(Boxes::WorthSearching({0, 0, 512, 512}, 1));
        EXPECT_FALSE(Boxes::WorthSearching({0, 0, 512, 512}, Boxes::MaxRegions + 1));
        EXPECT_TRUE(Boxes::WorthSearching({0, 0, 512, 512}, 2));
    }
} // namespace
