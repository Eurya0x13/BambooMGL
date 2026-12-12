// MobileGL - MobileGL/MG_Test/Buffer/BufferShadowPoolTest.cpp
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include <gtest/gtest.h>
#include "Init.h"
#include <MG_State/GLState/ShareGroupState.h>
#include <algorithm>
#include <array>
#include <thread>

using namespace MobileGL;
using namespace MobileGL::MG_State::GLState;

namespace {
    constexpr SizeT kSize = 256 * 1024;

    class BufferShadowPoolTest : public ::testing::Test {
    protected:
        void SetUp() override {
            MobileGL::Initialize();
            saved = GetBufferBackendOps();
            SetBufferBackendOps(nullptr);
        }
        void TearDown() override { SetBufferBackendOps(saved); }
        const BufferBackendOps* saved = nullptr;
    };

    TEST_F(BufferShadowPoolTest, NameDeletionWaitsForTheLastOwnerAndReusesZeroedPages) {
        ShareGroupState group;
        Vector<Uint> names;
        group.GenerateBufferNames(3, names);
        auto old = group.CreateBufferObject(names[0]);
        Vector<Uint8> dirty(kSize, 0x5e);
        old->AllocateImmutableStorage(kSize, dirty.data(), GL_DYNAMIC_STORAGE_BIT);
        const auto* address = old->MappedData();
        group.MarkBufferObjectForDeletion(names[0]);
        auto other = group.CreateBufferObject(names[1]);
        other->AllocateImmutableStorage(kSize, nullptr, GL_DYNAMIC_STORAGE_BIT);
        EXPECT_NE(other->MappedData(), address);
        EXPECT_EQ(address[0], 0x5e);
        old.reset();
        auto fresh = group.CreateBufferObject(names[2]);
        fresh->AllocateImmutableStorage(kSize - 9, nullptr, GL_DYNAMIC_STORAGE_BIT);
        ASSERT_EQ(fresh->MappedData(), address);
        EXPECT_EQ(reinterpret_cast<uintptr_t>(address) % SHADOW_ALLOCATION_ALIGNMENT, 0u);
        EXPECT_EQ(fresh->ShadowAllocationBytes(), kSize);
        EXPECT_TRUE(std::all_of(address, address + kSize - 9, [](Uint8 b) { return b == 0; }));
        Uint8 byte = 42;
        fresh->UploadSubData({&byte, 1}, 523);
        EXPECT_EQ(address[522], 0);
        EXPECT_EQ(address[523], 42);
        EXPECT_EQ(address[524], 0);
        EXPECT_EQ(other->MappedData()[523], 0);
    }

    TEST_F(BufferShadowPoolTest, PoolExpiresWithGroupEvenWhenABufferOutlivesIt) {
        auto pool = MakeShared<BufferShadowPool>();
        WeakPtr<BufferShadowPool> weak = pool;
        BufferObject survivor(1, pool);
        survivor.AllocateImmutableStorage(kSize, nullptr, GL_DYNAMIC_STORAGE_BIT);
        pool.reset();
        ASSERT_TRUE(weak.expired());
        EXPECT_EQ(survivor.MappedData()[kSize - 1], 0);
    }

    TEST_F(BufferShadowPoolTest, PersistentFallbackDoesNotBorrowOrReturnCachedStorage) {
        auto pool = MakeShared<BufferShadowPool>();
        const Uint8* cached;
        {
            BufferObject ordinary(1, pool);
            ordinary.AllocateImmutableStorage(kSize, nullptr, GL_DYNAMIC_STORAGE_BIT);
            cached = ordinary.MappedData();
        }
        {
            BufferObject mapped(2, pool);
            mapped.AllocateImmutableStorage(kSize, nullptr, GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT);
            ASSERT_TRUE(mapped.HasDeferredZeroShadow());
            auto access = BufferMappingAccessBit::Write | BufferMappingAccessBit::Persistent;
            auto* bytes = static_cast<Uint8*>(mapped.AcquireMemoryRange({0, kSize}, access));
            ASSERT_NE(bytes, nullptr);
            EXPECT_NE(bytes, cached);
            bytes[0] = 5;
            mapped.SyncPersistentMappedRange();
            EXPECT_EQ(mapped.MappedData()[0], 5);
            EXPECT_TRUE(mapped.ReleaseMemory());
        }
        Vector<Uint8> data(kSize, 0xa1);
        BufferObject restored(3, pool);
        restored.AllocateImmutableStorage(kSize, data.data(), GL_DYNAMIC_STORAGE_BIT);
        EXPECT_EQ(restored.MappedData(), cached);
        EXPECT_EQ(std::memcmp(restored.MappedData(), data.data(), kSize), 0);
        MapAlignedData empty;
        EXPECT_FALSE(pool->Take(empty, kSize));
    }

    TEST_F(BufferShadowPoolTest, CapacityClassesAreBoundedAndNeverBorrowFromOneAnother) {
        BufferShadowPool pool;
        MapAlignedData empty;
        EXPECT_FALSE(pool.Take(empty, 0));
        EXPECT_FALSE(pool.Take(empty, BufferShadowPool::MaxCapacity + 1));
        for (SizeT size = BufferShadowPool::MinCapacity; size <= BufferShadowPool::MaxCapacity; size *= 2) {
            const SizeT limit = std::min(BufferShadowPool::MaxPerBucket, BufferShadowPool::MaxBucketBytes / size);
            for (SizeT i = 0; i <= limit; ++i) {
                MapAlignedData block(size, 1);
                pool.Return(block);
                EXPECT_EQ(block.capacity(), i == limit ? size : 0u);
            }
            EXPECT_FALSE(pool.Take(empty, size / 2));
            for (SizeT i = 0; i < limit; ++i) {
                MapAlignedData block;
                ASSERT_TRUE(pool.Take(block, size));
                EXPECT_EQ(block.capacity(), size);
                EXPECT_TRUE(block.empty());
            }
            EXPECT_FALSE(pool.Take(empty, size));
        }
    }

    TEST_F(BufferShadowPoolTest, ConcurrentTransfersKeepIndependentStorage) {
        BufferShadowPool pool;
        std::array<std::thread, 4> workers;
        for (SizeT i = 0; i < workers.size(); ++i) {
            workers[i] = std::thread([&pool, i]() {
                for (int pass = 0; pass < 32; ++pass) {
                    MapAlignedData block;
                    pool.Take(block, kSize);
                    block.resize(kSize);
                    EXPECT_EQ(block.front(), 0);
                    EXPECT_EQ(block.back(), 0);
                    block.front() = block.back() = static_cast<Uint8>(i + 1);
                    std::this_thread::yield();
                    EXPECT_EQ(block.front(), i + 1);
                    EXPECT_EQ(block.back(), i + 1);
                    pool.Return(block);
                }
            });
        }
        for (auto& worker : workers)
            worker.join();
    }
} // namespace
