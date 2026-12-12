// MobileGL - MobileGL/MG_State/GLState/BufferState/BufferShadowPool.h
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once

#include "PipeResource.h"
#include <array>
#include <bit>
#include <mutex>

namespace MobileGL::MG_State::GLState {
    // Only empty vectors cross buffer lifetimes. ResizeShadow value-initializes
    // every visible byte and records the extent for the new owner.
    class BufferShadowPool {
    public:
        static constexpr SizeT MinCapacity = 64 * 1024;
        static constexpr SizeT MaxCapacity = 1024 * 1024;
        static constexpr SizeT MaxPerBucket = 8;
        static constexpr SizeT MaxBucketBytes = 2 * 1024 * 1024;

        static bool Eligible(SizeT size, GLbitfield flags) {
            return !(flags & GL_MAP_PERSISTENT_BIT) && size > MinCapacity / 2 && size <= MaxCapacity;
        }

        bool Take(MapAlignedData& shadow, SizeT size) {
            if (shadow.capacity() || !Eligible(size, 0)) return false;
            const std::lock_guard lock(m_mutex);
            auto& bucket = m_buckets[Index(std::bit_ceil(size))];
            if (!bucket.count) return false;
            shadow.swap(bucket.blocks[--bucket.count]);
            return true;
        }

        void Return(MapAlignedData& shadow) {
            const SizeT capacity = shadow.capacity();
            if (capacity < MinCapacity || capacity > MaxCapacity || !std::has_single_bit(capacity)) return;
            const std::lock_guard lock(m_mutex);
            auto& bucket = m_buckets[Index(capacity)];
            if (bucket.count == MaxPerBucket || bucket.count >= MaxBucketBytes / capacity) return;
            shadow.clear();
            shadow.swap(bucket.blocks[bucket.count++]);
        }

    private:
        static constexpr SizeT Index(SizeT capacity) {
            return std::countr_zero(capacity) - std::countr_zero(MinCapacity);
        }

        struct Bucket {
            std::array<MapAlignedData, MaxPerBucket> blocks;
            SizeT count = 0;
        };

        std::mutex m_mutex;
        std::array<Bucket, std::bit_width(MaxCapacity / MinCapacity)> m_buckets;
    };
} // namespace MobileGL::MG_State::GLState
