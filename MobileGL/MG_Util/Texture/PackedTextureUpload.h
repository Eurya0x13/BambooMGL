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
#include <vector>
#include <string_view>

namespace MobileGL::MG_Util::PackedTextureUpload {
    constexpr int PageSide = 512;
    constexpr std::size_t BytesPerTexel = 4;
#ifdef __ANDROID__
    constexpr int BatchAreaLimit = PageSide * PageSide;
#else
    constexpr int BatchAreaLimit = 256 * 256;
#endif

    inline bool IsNativeMaliGRenderer(std::string_view renderer) {
        constexpr std::string_view prefix = "Mali-G";
        return renderer.starts_with(prefix) && renderer.size() > prefix.size() && renderer[prefix.size()] >= '0' &&
               renderer[prefix.size()] <= '9' && renderer.find("ANGLE") == std::string_view::npos;
    }

    inline bool BatchingEnabled(std::string_view renderer, bool preference) {
        if (renderer.starts_with("Software WebRender")) return false;
        return preference || IsNativeMaliGRenderer(renderer);
    }

    struct Region {
        const std::uint8_t* source;
        std::size_t sourcePitch;
        int level, x, y, width, height;
        std::uint32_t destination = 0;
    };

    struct Copy {
        Region region;
        int x, y;
    };

    inline bool CanBatch(int width, int height, int areaLimit = BatchAreaLimit) {
        return width > 0 && height > 0 && width <= PageSide && height <= PageSide && width * height < areaLimit;
    }

    struct Page {
        std::vector<Copy> copies;
        int width = 0, height = 0;

        void Write(std::uint8_t* pixels, std::size_t texelBytes = BytesPerTexel) const {
            // Only these rectangles can be copied out of the private staging texture.
            const auto pitch = PageSide * texelBytes;
            for (const auto& copy : copies) {
                auto* dest = pixels + copy.y * pitch + copy.x * texelBytes;
                for (int y = 0; y < copy.region.height; ++y) {
                    std::memcpy(dest + y * pitch, copy.region.source + y * copy.region.sourcePitch,
                                copy.region.width * texelBytes);
                }
            }
        }
    };

    class Plan {
        struct Space {
            std::size_t page;
            int x, y, width, height;
        };
        std::array<std::vector<Space>, 3> bins;
        static int Bin(int w, int h) {
            const int side = std::min(w, h);
            return side >= 32 ? 2 : side >= 16 ? 1 : 0;
        }
        void Keep(Space space) {
            if (space.width && space.height) bins[Bin(space.width, space.height)].push_back(space);
        }

        Space Allocate(int width, int height) {
            // Round subsequent allocations to reduce fragmentation. The first item in a fresh
            // page can use its exact extent because it has no neighboring allocations.
            const int roundedWidth = (width + 7) & ~7, roundedHeight = (height + 7) & ~7;
            Space space{pages.size(), 0, 0, PageSide, PageSide};
            for (std::size_t i = Bin(roundedWidth, roundedHeight); i < bins.size(); ++i) {
                auto& bin = bins[i];
                auto fit = std::find_if(bin.begin(), bin.end(), [&](const Space& r) {
                    return r.width >= roundedWidth && r.height >= roundedHeight;
                });
                if (fit == bin.end()) continue;
                space = *fit;
                *fit = bin.back();
                bin.pop_back();
                width = roundedWidth;
                height = roundedHeight;
                break;
            }
            if (space.page == pages.size()) pages.emplace_back();
            const int right = space.width - width, below = space.height - height;
            const bool extendRight = right * height > below * width;
            Keep({space.page, space.x + width, space.y, right, extendRight ? space.height : height});
            Keep({space.page, space.x, space.y + height, extendRight ? width : space.width, below});
            return space;
        }

    public:
        std::vector<Page> pages;
        std::vector<Region> direct;
        // In client-memory mode a large eligible item can use its own source rows
        // for the staging texture, without copying them into a CPU page first.
        std::vector<Region> standalone;

        void Add(const Region& region, bool usePbo, int areaLimit = BatchAreaLimit) {
            if (!CanBatch(region.width, region.height, areaLimit)) {
                direct.push_back(region);
                return;
            }
            if (!usePbo && region.width * region.height > PageSide * PageSide / 2) {
                standalone.push_back(region);
                return;
            }
            const auto space = Allocate(region.width, region.height);
            auto& page = pages[space.page];
            page.copies.push_back({region, space.x, space.y});
            page.width = std::max(page.width, space.x + region.width);
            page.height = std::max(page.height, space.y + region.height);
        }
    };
} // namespace MobileGL::MG_Util::PackedTextureUpload
