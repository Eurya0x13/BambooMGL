// MobileGL - MobileGL/MG_Util/Texture/PackedTextureUpload.h
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace MobileGL::MG_Util::PackedTextureUpload {
    // A small RGBA8 page bounds both temporary storage and the packing search.
    constexpr int PageSide = 128;
    constexpr std::size_t MaxRegions = 32;
    constexpr std::size_t BytesPerTexel = 4;

    struct Region {
        const std::uint8_t* source;
        std::size_t sourcePitch;
        int level, x, y, width, height;
    };

    struct Point {
        int x, y;
    };

    struct Batch {
        std::array<Region, MaxRegions> regions;
        std::array<Point, MaxRegions> offsets;
        std::size_t count = 0;
        int width = 0;
        int height = 0;

        std::size_t ByteSize() const { return BytesPerTexel * width * height; }
    };

    struct DirectUploadCost {
        std::uint64_t bytes = 0;
        std::size_t calls = 0;
    };

    struct LayoutCache {
        struct Size {
            int width, height;
        };

        struct Page {
            std::array<Point, MaxRegions> offsets;
            int width = 0;
            int height = 0;
        } page;

        std::array<Size, MaxRegions> inputSizes;
        std::array<std::size_t, MaxRegions> order;
        std::size_t count = 0;
    };

    namespace Detail {
        struct Rect {
            int x, y, width, height;
            int Area() const { return width * height; }
        };

        // Best-area-fit guillotine packing. Splitting on the shorter remainder
        // leaves the larger free rectangle available for the next sprite.
        inline bool TryWidth(const LayoutCache& layout, int width, LayoutCache::Page& result) {
            std::array<Rect, MaxRegions + 1> free;
            std::size_t freeCount = 1;
            free[0] = {0, 0, width, PageSide};
            int usedWidth = 0, usedHeight = 0;

            for (std::size_t i = 0; i < layout.count; ++i) {
                const auto& region = layout.inputSizes[layout.order[i]];
                std::size_t best = freeCount;
                for (std::size_t j = 0; j < freeCount; ++j) {
                    const Rect& rect = free[j];
                    if (region.width <= rect.width && region.height <= rect.height &&
                        (best == freeCount || rect.Area() < free[best].Area())) {
                        best = j;
                    }
                }
                if (best == freeCount) return false;

                const Rect rect = free[best];
                free[best] = free[--freeCount];
                result.offsets[i] = {rect.x, rect.y};
                usedWidth = std::max(usedWidth, rect.x + region.width);
                usedHeight = std::max(usedHeight, rect.y + region.height);

                const int right = rect.width - region.width;
                const int below = rect.height - region.height;
                if (right > 0) {
                    free[freeCount++] = {rect.x + region.width, rect.y, right,
                                         right <= below ? region.height : rect.height};
                }
                if (below > 0) {
                    free[freeCount++] = {rect.x, rect.y + region.height, right <= below ? rect.width : region.width,
                                         below};
                }
            }

            result.width = usedWidth;
            result.height = usedHeight;
            return true;
        }

        inline void FindLayout(const Batch& batch, int widest, LayoutCache& layout) {
            layout.count = batch.count;
            layout.page.width = 0;
            layout.page.height = 0;
            for (std::size_t i = 0; i < batch.count; ++i) {
                layout.inputSizes[i] = {batch.regions[i].width, batch.regions[i].height};
                layout.order[i] = i;
            }
            std::sort(layout.order.begin(), layout.order.begin() + layout.count, [&](std::size_t a, std::size_t b) {
                const auto& left = layout.inputSizes[a];
                const auto& right = layout.inputSizes[b];
                const int leftArea = left.width * left.height;
                const int rightArea = right.width * right.height;
                if (leftArea != rightArea) return leftArea > rightArea;
                return std::max(left.width, left.height) > std::max(right.width, right.height);
            });

            int width = 1;
            while (width < widest)
                width *= 2;
            LayoutCache::Page candidate;
            for (; width <= PageSide; width *= 2) {
                if (!TryWidth(layout, width, candidate)) continue;
                if (layout.page.width > 0 &&
                    candidate.width * candidate.height >= layout.page.width * layout.page.height) {
                    continue;
                }
                std::copy_n(candidate.offsets.begin(), batch.count, layout.page.offsets.begin());
                layout.page.width = candidate.width;
                layout.page.height = candidate.height;
            }
        }
    } // namespace Detail

    inline bool Pack(Batch& batch, DirectUploadCost direct, LayoutCache* cache = nullptr) {
        batch.width = 0;
        batch.height = 0;
        if (batch.count < 2 || batch.count > batch.regions.size()) return false;

        LayoutCache scratch;
        LayoutCache& layout = cache ? *cache : scratch;
        bool reuse = layout.count == batch.count;
        int widest = 1, dirtyTexels = 0;
        std::size_t mipBindings = 0;
        for (std::size_t i = 0; i < batch.count; ++i) {
            const Region& region = batch.regions[i];
            if (region.source == nullptr || region.width <= 0 || region.width > PageSide || region.height <= 0 ||
                region.height > PageSide) {
                return false;
            }
            widest = std::max(widest, region.width);
            dirtyTexels += region.width * region.height;
            if (i == 0 || region.level != batch.regions[i - 1].level) ++mipBindings;
            reuse = reuse && layout.inputSizes[i].width == region.width && layout.inputSizes[i].height == region.height;
        }
        if (dirtyTexels > PageSide * PageSide) return false;

        // Compare staged upload bytes and copy payload with the actual direct upload plan.
        // Budget one staging upload, one command per region, and one target binding per mip group.
        // The byte-equivalent cost leaves room for extra driver calls and CPU staging work.
        constexpr std::uint64_t ExtraCommandCostBytes = 512;
        constexpr std::uint64_t MinimumSavingsBytes = 2 * 1024;
        const std::size_t packedCalls = 1 + batch.count + mipBindings;
        const std::size_t extraCalls = packedCalls - std::min(packedCalls, direct.calls);
        const std::uint64_t copyBytes = dirtyTexels * BytesPerTexel;
        const std::uint64_t reservedBytes = copyBytes + extraCalls * ExtraCommandCostBytes + MinimumSavingsBytes;
        if (direct.bytes < copyBytes + reservedBytes) return false;

        if (!reuse) Detail::FindLayout(batch, widest, layout);
        const auto& page = layout.page;
        if (page.width == 0 || direct.bytes < BytesPerTexel * page.width * page.height + reservedBytes) {
            return false;
        }

        // Map placements back to the input order so regions of the same mip stay together.
        for (std::size_t i = 0; i < batch.count; ++i)
            batch.offsets[layout.order[i]] = page.offsets[i];
        batch.width = page.width;
        batch.height = page.height;
        return true;
    }

    inline void WritePage(const Batch& batch, std::uint8_t* page) {
        std::memset(page, 0, batch.ByteSize());
        const std::size_t pitch = batch.width * BytesPerTexel;
        for (std::size_t i = 0; i < batch.count; ++i) {
            const Region& region = batch.regions[i];
            const Point offset = batch.offsets[i];
            auto* dest = page + offset.y * pitch + offset.x * BytesPerTexel;
            for (int y = 0; y < region.height; ++y) {
                std::memcpy(dest + y * pitch, region.source + y * region.sourcePitch, region.width * BytesPerTexel);
            }
        }
    }
} // namespace MobileGL::MG_Util::PackedTextureUpload
