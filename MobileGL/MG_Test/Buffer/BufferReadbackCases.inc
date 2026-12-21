// BambooMGL - MobileGL/MG_Test/Buffer/BufferReadbackCases.inc
// Copyright (c) 2026 eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

TEST_F(GeneralBufferTest, PartialGpuReadbackTracksOnlyDeliveredBytes) {
    using namespace MG_State::GLState;
    static Vector<Range1D> reads;
    reads.clear();
    BufferBackendOps ops{};
    ops.Readback = [](BufferObject& object, SizeT offset, SizeT size) {
        reads.emplace_back(offset, offset + size);
        Vector<Uint8> bytes(size, 42);
        object.WritebackFromBackend({bytes.data(), bytes.size()}, offset);
        return true;
    };
    ScopedBackendOps guard(&ops);
    const GLuint id = CreateBoundBuffer(GL_ARRAY_BUFFER, 16 << 20, GL_STATIC_DRAW);
    auto buffer = MG_State::pGLContext->GetBufferObject(id);
    buffer->MarkGpuWritten();
    Uint8 bytes[4]{};
    GetBufferSubData(GL_ARRAY_BUFFER, 256, 0, bytes);
    EXPECT_TRUE(reads.empty());
    GetBufferSubData(GL_ARRAY_BUFFER, 256, 4, bytes);
    EXPECT_EQ(bytes[0], 42);
    ASSERT_EQ(reads.size(), 1u);
    EXPECT_EQ(reads.front().start, 256u);
    EXPECT_EQ(reads.front().end, 260u);
    EXPECT_TRUE(buffer->HasOutstandingGpuWrite());
    GetNamedBufferSubData(id, 257, 2, bytes);
    EXPECT_EQ(reads.size(), 1u);
    buffer->MarkGpuWritten();
    GetNamedBufferSubData(id, 256, 4, bytes);
    EXPECT_EQ(reads.size(), 2u);
    auto* mapped = MapBufferRange(GL_ARRAY_BUFFER, 64, 8, GL_MAP_READ_BIT);
    EXPECT_NE(mapped, nullptr);
    EXPECT_EQ(reads.back().start, 64u);
    EXPECT_EQ(reads.back().end, 72u);
    UnmapBuffer(GL_ARRAY_BUFFER);
    EXPECT_TRUE(buffer->SyncGpuWrites());
    EXPECT_FALSE(buffer->HasOutstandingGpuWrite());
    DeleteBuffers(1, &id);
}

TEST_F(GeneralBufferTest, StaleOrIncompleteDeliveryCannotSatisfyPartialReadback) {
    using namespace MG_State::GLState;
    BufferBackendOps ops{};
    ops.Readback = [](BufferObject& object, SizeT offset, SizeT) {
        Uint8 bytes[4]{};
        object.WritebackFromBackend({bytes, 4}, offset, 3);
        object.WritebackFromBackend({bytes, 2}, offset, 5);
        return true;
    };
    ScopedBackendOps guard(&ops);
    const GLuint id = CreateBoundBuffer(GL_ARRAY_BUFFER, 64, GL_STATIC_DRAW);
    auto buffer = MG_State::pGLContext->GetBufferObject(id);
    buffer->MarkGpuWrittenAfter(4);
    EXPECT_FALSE(buffer->SyncGpuWrites(16, 4));
    EXPECT_EQ(GetError(), GL_INVALID_OPERATION);
    EXPECT_TRUE(buffer->HasOutstandingGpuWrite());
    DeleteBuffers(1, &id);
}

TEST_F(GeneralBufferTest, DiscardedShadowBytesNeedNoGpuReadback) {
    using namespace MG_State::GLState;
    BufferBackendOps ops{};
    ops.Readback = [](BufferObject&, SizeT, SizeT) {
        ADD_FAILURE() << "discarded bytes must not trigger a backend read";
        return false;
    };
    ScopedBackendOps guard(&ops);
    const GLuint id = CreateBoundBuffer(GL_ARRAY_BUFFER, 128, GL_STREAM_DRAW);
    auto buffer = MG_State::pGLContext->GetBufferObject(id);
    buffer->MarkGpuWritten();
    auto* bytes = MapBufferRange(GL_ARRAY_BUFFER, 16, 4, GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_RANGE_BIT);
    ASSERT_NE(bytes, nullptr);
    std::memset(bytes, 7, 4);
    EXPECT_TRUE(UnmapBuffer(GL_ARRAY_BUFFER));
    EXPECT_TRUE(buffer->HasOutstandingGpuWrite());
    const GLuint replacement = 123;
    BufferData(GL_ARRAY_BUFFER, sizeof(replacement), &replacement, GL_STATIC_DRAW);
    EXPECT_FALSE(buffer->HasOutstandingGpuWrite());
    GLuint result = 0;
    GetBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(result), &result);
    EXPECT_EQ(result, replacement);
    DeleteBuffers(1, &id);
}

TEST_F(GeneralBufferTest, PersistentReadMapRefreshesOnlyItsVisibleRange) {
    using namespace MG_State::GLState;
    static int calls;
    calls = 0;
    BufferBackendOps ops{};
    ops.Readback = [](BufferObject& object, SizeT offset, SizeT size) {
        ++calls;
        EXPECT_EQ(offset, 64u);
        EXPECT_EQ(size, 4u);
        Uint8 bytes[] = {1, 2, 3, 4};
        object.WritebackFromBackend({bytes, sizeof(bytes)}, 64);
        return true;
    };
    ScopedBackendOps guard(&ops);
    GLuint id = 0;
    GenBuffers(1, &id);
    BindBuffer(GL_ARRAY_BUFFER, id);
    const GLbitfield flags = GL_MAP_READ_BIT | GL_MAP_PERSISTENT_BIT;
    BufferStorage(GL_ARRAY_BUFFER, 1024, nullptr, flags);
    auto* bytes = static_cast<Uint8*>(MapBufferRange(GL_ARRAY_BUFFER, 64, 4, flags));
    ASSERT_NE(bytes, nullptr);
    auto buffer = MG_State::pGLContext->GetBufferObject(id);
    buffer->MarkGpuWritten();
    EXPECT_TRUE(SyncPersistentReadMapsFromGpu());
    EXPECT_EQ(bytes[3], 4u);
    EXPECT_TRUE(SyncPersistentReadMapsFromGpu());
    EXPECT_EQ(calls, 1);
    EXPECT_TRUE(buffer->HasOutstandingGpuWrite());
    EXPECT_TRUE(UnmapBuffer(GL_ARRAY_BUFFER));
    DeleteBuffers(1, &id);
}

TEST_F(GeneralBufferTest, FailedResidentBatchRetainsAllPendingWritesForRetry) {
    using namespace MG_State::GLState;
    static Uint8 stores[2][64];
    static int mappings, batches;
    mappings = batches = 0;
    BufferBackendOps ops{};
    ops.MapPersistent = [](BufferObject&, SharedPtr<std::atomic<Bool>>& lifetime) -> void* {
        lifetime = MakeShared<std::atomic<Bool>>(true);
        return stores[mappings++];
    };
    ops.ReadbackResidentBatch = [](const Vector<BufferObject*>& buffers) {
        EXPECT_EQ(buffers.size(), 2u);
        return ++batches > 1;
    };
    ScopedBackendOps guard(&ops);
    GLuint ids[2]{};
    GenBuffers(2, ids);
    const GLbitfield flags = GL_MAP_READ_BIT | GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT;
    for (auto id : ids) {
        BindBuffer(GL_ARRAY_BUFFER, id);
        BufferStorage(GL_ARRAY_BUFFER, 64, nullptr, flags);
        ASSERT_NE(MapBufferRange(GL_ARRAY_BUFFER, 0, 64, flags), nullptr);
        MG_State::pGLContext->GetBufferObject(id)->MarkGpuWritten();
    }
    EXPECT_FALSE(SyncPersistentReadMapsFromGpu());
    EXPECT_EQ(GetError(), GL_INVALID_OPERATION);
    for (auto id : ids)
        EXPECT_TRUE(MG_State::pGLContext->GetBufferObject(id)->HasOutstandingGpuWrite());
    EXPECT_TRUE(SyncPersistentReadMapsFromGpu());
    EXPECT_TRUE(SyncPersistentReadMapsFromGpu());
    EXPECT_EQ(batches, 2);
    for (auto id : ids) {
        EXPECT_FALSE(MG_State::pGLContext->GetBufferObject(id)->HasOutstandingGpuWrite());
        BindBuffer(GL_ARRAY_BUFFER, id);
        EXPECT_TRUE(UnmapBuffer(GL_ARRAY_BUFFER));
    }
    DeleteBuffers(2, ids);
}

TEST_F(GeneralBufferTest, LateWritebackDoesNotOverwriteNewerCachedBytes) {
    using namespace MG_State::GLState;
    BufferBackendOps ops{};
    ops.Readback = [](BufferObject& object, SizeT offset, SizeT size) {
        Vector<Uint8> bytes(size, 77);
        object.WritebackFromBackend({bytes.data(), size}, offset, 6);
        return true;
    };
    ScopedBackendOps guard(&ops);
    const GLuint id = CreateBoundBuffer(GL_ARRAY_BUFFER, 32, GL_STATIC_DRAW);
    const auto& buffer = MG_State::pGLContext->GetBufferObject(id);
    buffer->MarkGpuWrittenAfter(5);
    ASSERT_TRUE(buffer->SyncGpuWrites(10, 4));
    Uint8 old[8]{};
    buffer->WritebackFromBackend({old, sizeof(old)}, 8, 4);
    Uint8 result[4]{};
    GetBufferSubData(GL_ARRAY_BUFFER, 10, 4, result);
    for (auto byte : result)
        EXPECT_EQ(byte, 77);
    ASSERT_TRUE(buffer->SyncGpuWrites());
    buffer->WritebackFromBackend({old, sizeof(old)}, 8, 4);
    GetBufferSubData(GL_ARRAY_BUFFER, 10, 4, result);
    for (auto byte : result)
        EXPECT_EQ(byte, 77);
    DeleteBuffers(1, &id);
}
