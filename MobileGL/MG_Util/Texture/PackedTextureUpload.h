// MobileGL - MobileGL/MG_Util/Texture/PackedTextureUpload.h
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once

#include <algorithm>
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

    inline bool BatchingEnabled(std::string_view renderer, bool preference) {
        if (renderer.starts_with("Software WebRender")) return false;
        return renderer.starts_with("Mali-G") || preference;
    }

    struct Region {
        const std::uint8_t* source;
        std::size_t sourcePitch;
        int level, x, y, width, height;
    };

    struct Copy {
        Region region;
        int x, y;
    };

    inline bool CanBatch(int width, int height, int areaLimit = BatchAreaLimit) {
        return width > 0 && height > 0 && width <= PageSide && height <= PageSide && width * height < areaLimit;
    }

    class Page {
        struct Rect {
            int x, y, width, height;
            int Area() const { return width * height; }
        };

        std::vector<Rect> m_free{{0, 0, PageSide, PageSide}};

    public:
        std::vector<Copy> copies;
        int width = 0, height = 0;
        std::size_t ByteSize() const { return BytesPerTexel * width * height; }

        bool Add(const Region& region) {
            auto best = m_free.end();
            for (auto it = m_free.begin(); it != m_free.end(); ++it) {
                if (region.width <= it->width && region.height <= it->height &&
                    (best == m_free.end() || it->Area() < best->Area())) {
                    best = it;
                }
            }
            if (best == m_free.end()) return false;

            const Rect rect = *best;
            *best = m_free.back();
            m_free.pop_back();
            const int right = rect.width - region.width, below = rect.height - region.height;
            if (right)
                m_free.push_back({rect.x + region.width, rect.y, right, right <= below ? region.height : rect.height});
            if (below)
                m_free.push_back({rect.x, rect.y + region.height, right <= below ? rect.width : region.width, below});
            copies.push_back({region, rect.x, rect.y});
            width = std::max(width, rect.x + region.width);
            height = std::max(height, rect.y + region.height);
            return true;
        }

        void Write(std::uint8_t* pixels) const {
            const auto pitch = width * BytesPerTexel;
            std::memset(pixels, 0, ByteSize());
            for (const auto& copy : copies) {
                auto* dest = pixels + copy.y * pitch + copy.x * BytesPerTexel;
                for (int y = 0; y < copy.region.height; ++y) {
                    std::memcpy(dest + y * pitch, copy.region.source + y * copy.region.sourcePitch,
                                copy.region.width * BytesPerTexel);
                }
            }
        }
    };

    struct Plan {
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
            for (auto& page : pages) {
                if (page.Add(region)) return;
            }
            pages.emplace_back().Add(region);
        }
    };
} // namespace MobileGL::MG_Util::PackedTextureUpload
