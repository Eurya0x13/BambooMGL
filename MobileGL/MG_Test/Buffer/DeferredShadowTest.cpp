// MobileGL - MobileGL/MG_Test/Buffer/DeferredShadowTest.cpp
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include <gtest/gtest.h>

#include "Includes.h"
#include "Init.h"
#include <MG_State/GLState/BufferState/BufferObject.h>

using namespace MobileGL;
using namespace MobileGL::MG_State::GLState;

namespace {
    class DeferredShadowTest : public ::testing::Test {
    protected:
        void SetUp() override {
            MobileGL::Initialize();
            saved = GetBufferBackendOps();
        }
        void TearDown() override { SetBufferBackendOps(saved); }

        BufferBackendOps ops{};
        const BufferBackendOps* saved = nullptr;
    };

    TEST_F(DeferredShadowTest, PersistentStorageChoosesBackingBeforeRegisteringTheMap) {
        constexpr GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT;
        const auto write = BufferMappingAccessBit::Write | BufferMappingAccessBit::Persistent;
        static Uint8 mapped[4096];
        ops.MapPersistent = [](BufferObject& buffer, SharedPtr<std::atomic<Bool>>& lifetime) -> void* {
            EXPECT_TRUE(buffer.HasDeferredZeroShadow());
            EXPECT_EQ(buffer.ShadowAllocationBytes(), 0u);
            lifetime = MakeShared<std::atomic<Bool>>(true);
            Memset(mapped, 0, sizeof(mapped));
            return mapped;
        };
        SetBufferBackendOps(&ops);
        BufferObject buffer(1);
        buffer.AllocateImmutableStorage(sizeof(mapped), nullptr, flags);
        EXPECT_TRUE(buffer.HasDefinedContent());
        ASSERT_TRUE(buffer.HasDeferredZeroShadow());
        auto* bytes = static_cast<Uint8*>(buffer.AcquireMemoryRange({19, 73}, write));
        ASSERT_EQ(bytes, mapped + 19);
        EXPECT_TRUE(buffer.IsBackendPersistentMapped());
        EXPECT_FALSE(buffer.HasDeferredZeroShadow());
        bytes[1] = 42;
        EXPECT_TRUE(buffer.ReleaseMemory());
        EXPECT_EQ(buffer.AcquireMemoryRange({20, 21}, write), mapped + 20);
        EXPECT_EQ(mapped[20], 42);
        EXPECT_TRUE(buffer.ReleaseMemory());
        SetBufferBackendOps(nullptr);
        EXPECT_FALSE(buffer.IsBackendPersistentMapped());
        EXPECT_FALSE(buffer.HasDefinedContent());
        EXPECT_NE(buffer.MappedData(), mapped);
        EXPECT_GE(buffer.ShadowAllocationBytes(), sizeof(mapped));
    }

    TEST_F(DeferredShadowTest, DeclinedPersistentMappingTracksTheMaterializedZeroShadow) {
        ops.MapPersistent = [](BufferObject& buffer, SharedPtr<std::atomic<Bool>>&) -> void* {
            EXPECT_TRUE(buffer.HasDeferredZeroShadow());
            return nullptr;
        };
        SetBufferBackendOps(&ops);
        BufferObject buffer(2);
        constexpr SizeT size = 65536;
        Vector<Uint8> stale(size, 0xff);
        buffer.Respecify(size, stale.data());
        buffer.AllocateImmutableStorage(size, nullptr, GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT);
        const auto write = BufferMappingAccessBit::Write | BufferMappingAccessBit::Persistent;
        auto* pointer = static_cast<Uint8*>(buffer.AcquireMemoryRange({32, size - 32}, write));
        ASSERT_NE(pointer, nullptr);
        EXPECT_FALSE(buffer.IsBackendPersistentMapped());
        EXPECT_GE(buffer.ShadowAllocationBytes(), size);
        EXPECT_EQ(buffer.MappedData() + 32, pointer);
        EXPECT_EQ(buffer.MappedData()[0], 0);
        EXPECT_EQ(pointer[0], 0);
        EXPECT_EQ(buffer.MappedData()[size - 1], 0);
        const auto before = buffer.GetChangeSerial();
        pointer[128] = 55;
        buffer.SyncPersistentMappedRange();
        EXPECT_GT(buffer.GetChangeSerial(), before);
        EXPECT_EQ(buffer.MappedData()[160], 55);
        EXPECT_TRUE(buffer.ReleaseMemory());
    }

    TEST_F(DeferredShadowTest, PersistentStorageKeepsEarlyWritesAndExplicitFlushOnTheShadow) {
        ops.MapPersistent = [](BufferObject&, SharedPtr<std::atomic<Bool>>&) -> void* {
            ADD_FAILURE() << "Explicit flush must not adopt the store";
            return nullptr;
        };
        SetBufferBackendOps(&ops);
        BufferObject buffer(3);
        buffer.AllocateImmutableStorage(4096, nullptr,
                                        GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_DYNAMIC_STORAGE_BIT);
        Uint8 byte = 91;
        buffer.UploadSubData({&byte, 1}, 61);
        ASSERT_FALSE(buffer.HasDeferredZeroShadow());
        const auto access =
            BufferMappingAccessBit::Write | BufferMappingAccessBit::Persistent | BufferMappingAccessBit::FlushExplicit;
        auto* pointer = static_cast<Uint8*>(buffer.AcquireMemoryRange({60, 63}, access));
        ASSERT_NE(pointer, nullptr);
        EXPECT_EQ(pointer[0], 0);
        EXPECT_EQ(pointer[1], byte);
        EXPECT_EQ(pointer[2], 0);
        pointer[2] = 77;
        buffer.FlushMemoryRange(2, 1);
        EXPECT_TRUE(buffer.ReleaseMemory());
        EXPECT_EQ(buffer.MappedData()[62], 77);
    }

} // namespace
