// BambooMGL - MobileGL/MG_Test/Buffer/PersistentMapCases.inc
// Copyright (c) 2026 eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

namespace {
    struct RestorePersistentMapSettings {
        MG_Config::PersistentMapSettings saved = MG_Config::PersistentMaps;
        ~RestorePersistentMapSettings() { MG_Config::PersistentMaps = saved; }
    };
} // namespace

TEST_F(BufferTest, PersistentMapReusesSlotAcrossGap) {
    RestorePersistentMapSettings restore;
    MG_Config::PersistentMaps.PersistentMprotect = 1;
    auto& tracker = MG_State::GLState::PersistentMapTracker::Instance();
    if (!tracker.MprotectArmAvailableForTest()) GTEST_SKIP();
    MG_State::GLState::BufferObject first(1), second(2);
    const auto access = BufferMappingAccessBit::Write | BufferMappingAccessBit::Persistent;
    first.Resize(16384);
    second.Resize(16384);
    ASSERT_NE(first.AcquireMemoryRange({0, 16384}, access), nullptr);
    ASSERT_NE(second.AcquireMemoryRange({0, 16384}, access), nullptr);
    const auto* slot = tracker.TrackedSlotForTest(second);
    ASSERT_NE(slot, nullptr);
    ASSERT_TRUE(first.ReleaseMemory());
    tracker.NoteMapStateChanged(second);
    EXPECT_EQ(tracker.TrackedSlotForTest(second), slot);
    EXPECT_TRUE(second.ReleaseMemory());
    EXPECT_EQ(tracker.TrackedSlotForTest(second), nullptr);
}

TEST_F(BufferTest, PersistentMapRecycledSlotKeepsNewOwner) {
    RestorePersistentMapSettings restore;
    MG_Config::PersistentMaps.PersistentMprotect = 1;
    auto& tracker = MG_State::GLState::PersistentMapTracker::Instance();
    if (!tracker.MprotectArmAvailableForTest()) GTEST_SKIP();
    MG_State::GLState::BufferObject first(1), second(2);
    const auto access = BufferMappingAccessBit::Write | BufferMappingAccessBit::Persistent;
    first.Resize(16384);
    second.Resize(16384);
    ASSERT_NE(first.AcquireMemoryRange({0, 16384}, access), nullptr);
    const auto* slot = tracker.TrackedSlotForTest(first);
    ASSERT_NE(slot, nullptr);
    tracker.UntrackForTest(first.GetLifetimeId());
    ASSERT_NE(second.AcquireMemoryRange({0, 16384}, access), nullptr);
    ASSERT_EQ(tracker.TrackedSlotForTest(second), slot);
    tracker.NoteMapStateChanged(first);
    ASSERT_NE(tracker.TrackedSlotForTest(first), nullptr);
    EXPECT_NE(tracker.TrackedSlotForTest(first), slot);
    ASSERT_TRUE(first.ReleaseMemory());
    EXPECT_EQ(tracker.TrackedSlotForTest(second), slot);
    EXPECT_TRUE(second.ReleaseMemory());
}

TEST_F(BufferTest, PersistentMapFallbackRetiresOldSlot) {
    RestorePersistentMapSettings restore;
    MG_Config::PersistentMaps.PersistentMprotect = 1;
    auto& tracker = MG_State::GLState::PersistentMapTracker::Instance();
    if (!tracker.MprotectArmAvailableForTest()) GTEST_SKIP();
    const auto members = tracker.MemberCount();
    MG_State::GLState::BufferObject buffer(1);
    buffer.Resize(16384);
    const auto access = BufferMappingAccessBit::Write | BufferMappingAccessBit::Persistent;
    ASSERT_NE(buffer.AcquireMemoryRange({0, 16384}, access), nullptr);
    ASSERT_NE(tracker.TrackedSlotForTest(buffer), nullptr);
    MG_Config::PersistentMaps.PersistentMprotect = 0;
    tracker.NoteMapStateChanged(buffer);
    EXPECT_EQ(tracker.TrackedSlotForTest(buffer), nullptr);
    EXPECT_EQ(tracker.MemberCount(), members + 1);
    ASSERT_TRUE(buffer.ReleaseMemory());
    EXPECT_EQ(tracker.MemberCount(), members);
}

TEST_F(BufferTest, PersistentRemapAfterOverwritePushesIdenticalBytes) {
    RestorePersistentMapSettings restore;
    MG_Config::PersistentMaps.PersistentMprotect = 0;
    MG_Config::PersistentMaps.PersistentHashSuppress = 1;
    auto& tracker = MG_State::GLState::PersistentMapTracker::Instance();
    const auto members = tracker.MemberCount();
    MG_State::GLState::BufferObject buffer(1);
    Uint value = 0;
    buffer.Resize(sizeof(value));
    const auto access = BufferMappingAccessBit::Write | BufferMappingAccessBit::Persistent;
    for (int pass = 0; pass < 2; ++pass) {
        buffer.UploadSubData({&value, sizeof(value)}, 0);
        auto* mapped = static_cast<Uint*>(buffer.AcquireMemoryRange({0, sizeof(value)}, access));
        ASSERT_NE(mapped, nullptr);
        EXPECT_EQ(tracker.MemberCount(), members + 1);
        *mapped = 42;
        const auto pushed = tracker.BlocksPushed();
        buffer.SyncPersistentMappedRange();
        EXPECT_EQ(tracker.BlocksPushed(), pushed + 1);
        buffer.SyncPersistentMappedRange();
        EXPECT_EQ(tracker.BlocksPushed(), pushed + 1);
        ASSERT_TRUE(buffer.ReleaseMemory());
        EXPECT_EQ(tracker.MemberCount(), members);
    }
}

TEST_F(BufferTest, PersistentDrawConsumersVisitOnlyIndexedBufferTargets) {
    const auto saved = MG_Config::PersistentMaps;
    MG_Config::PersistentMaps.PersistentMprotect = 0;
    auto& tracker = MG_State::GLState::PersistentMapTracker::Instance();
    auto buffer = MakeShared<MG_State::GLState::BufferObject>(1);
    buffer->Resize(sizeof(Uint));
    const auto access = BufferMappingAccessBit::Write | BufferMappingAccessBit::Persistent;
    auto* mapped = static_cast<Uint*>(buffer->AcquireMemoryRange({0, sizeof(Uint)}, access));
    MG_Config::PersistentMaps = saved;
    ASSERT_NE(mapped, nullptr);
    Uint value = 1;
    for (const auto target : MG_State::GLState::BufferBindPointTargets) {
        auto& point = MG_State::pGLContext->GetBufferBindingPoint(target, 0);
        auto previous = point.GetBoundObject();
        point.Bind(buffer);
        *mapped = value++;
        const auto pushed = tracker.BlocksPushed();
        tracker.PushDrawConsumers();
        EXPECT_EQ(tracker.BlocksPushed(), pushed + 1);
        point.Bind(previous);
    }
    EXPECT_TRUE(buffer->ReleaseMemory());
}
