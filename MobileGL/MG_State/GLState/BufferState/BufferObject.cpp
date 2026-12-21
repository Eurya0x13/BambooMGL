// MobileGL - MobileGL/MG_State/GLState/BufferState/BufferObject.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "BufferObject.h"
#include "BufferShadowPool.h"
#include <MG_State/GLState/Core.h>

#include <Config.h>

#include <algorithm>
#include <atomic>
#include <mutex>
// The client role's persistent-map tracker (P13 W5: the record arm's, so beside this file).
#include <MG_State/GLState/BufferState/PersistentMapTracker.h>
#include <MG_Util/Debug/Log.h>

#include <cstdlib>

namespace MobileGL::MG_State::GLState {
    namespace {
        std::atomic<Uint64> g_nextBufferLifetimeId{1};
        // The live persistent READ maps, keyed on the never-reused lifetime id. Recursive
        // because SyncGpuWrites runs under it and must stay free to reach map-state code.
        std::recursive_mutex g_persistentReadMapsMutex;
        struct PersistentReadMap {
            WeakPtr<ShareGroupState> Group;
            BufferObject* Buffer;
        };
        UnorderedMap<Uint64, PersistentReadMap> g_livePersistentReadMaps;
        const BufferBackendOps* g_bufferOps = nullptr;
        Vector<WeakPtr<std::atomic<Bool>>> g_residentMappings;
    } // namespace

    const BufferBackendOps* GetBufferBackendOps() {
        return g_bufferOps;
    }

    void SetBufferBackendOps(const BufferBackendOps* ops) {
        if (g_bufferOps == ops) return;
        for (const auto& mapping : g_residentMappings) {
            if (auto lifetime = mapping.lock()) lifetime->store(false, std::memory_order_release);
        }
        g_residentMappings.clear();
        g_bufferOps = ops;
    }

    void BufferObject::NotePersistentReadMapStateChanged() {
        const Bool live = m_isMapped && (m_mappingAccess & BufferMappingAccessBit::Persistent) &&
                          (m_mappingAccess & BufferMappingAccessBit::Read);
        const std::lock_guard<std::recursive_mutex> lock(g_persistentReadMapsMutex);
        if (live) {
            g_livePersistentReadMaps.emplace(
                m_lifetimeId, PersistentReadMap{pGLContext ? pGLContext->GetShareGroup() : nullptr, this});
        } else {
            g_livePersistentReadMaps.erase(m_lifetimeId);
        }
    }

    Bool SyncPersistentReadMapsFromGpu() {
        const std::lock_guard<std::recursive_mutex> lock(g_persistentReadMapsMutex);
        if (g_livePersistentReadMaps.empty()) return true;
        const auto group = pGLContext ? pGLContext->GetShareGroup() : nullptr;
        const auto batch = g_bufferOps ? g_bufferOps->ReadbackResidentBatch : nullptr;
        Vector<BufferObject*> resident;
        for (const auto& [id, map] : g_livePersistentReadMaps) {
            if (map.Group.lock() != group || !map.Buffer->HasOutstandingGpuWrite()) continue;
            map.Buffer->CheckResidentStorage();
            if (batch && g_livePersistentReadMaps.size() > 1 && map.Buffer->IsBackendPersistentMapped()) {
                if (resident.empty()) resident.reserve(g_livePersistentReadMaps.size());
                resident.push_back(map.Buffer);
                continue;
            }
            const auto range = map.Buffer->GetMappedRange();
            if (!map.Buffer->SyncGpuWrites(range.start, range.end - range.start)) return false;
        }
        if (!resident.empty()) {
            if (!batch(resident)) {
                if (pGLContext)
                    pGLContext->RecordError(ErrorCode::InvalidOperation,
                                            MakeUnique<GenericErrorInfo>("MG_State", "Buffer readback",
                                                                         "Resident map synchronization failed."));
                return false;
            }
            for (auto* buffer : resident)
                buffer->m_gpuWritePending = false;
        }
        return true;
    }

    Uint64 BufferObject::AllocateLifetimeId() {
        return g_nextBufferLifetimeId.fetch_add(1, std::memory_order_relaxed);
    }

    BufferObject::BufferObject(Uint externalIndex, WeakPtr<BufferShadowPool> shadowPool)
        : m_externalIndex(externalIndex), m_size(0), m_usage(BufferUsage::StaticDraw), m_isMapped(false),
          m_mappingAccess(BufferMappingAccessBit::Null), m_mappedRange({0, 0}), m_ownsStagingData{},
          m_shadowPool(std::move(shadowPool)) {}

    BufferObject::~BufferObject() {
        // Unconditional, not behind PushIsArmed(): the transport mode cannot change, but the
        // tracker is a leaked singleton whose entries are raw pointers, and an entry that
        // outlives its object is the one failure this set must not have. Forget is a no-op
        // for a buffer that was never a member.
        MG_State::GLState::PersistentMapTracker::Instance().Forget(*this);
        {
            const std::lock_guard<std::recursive_mutex> lock(g_persistentReadMapsMutex);
            g_livePersistentReadMaps.erase(m_lifetimeId);
        }
        if (m_destroyBackend) m_destroyBackend(std::move(m_backend));
        // A deleted name can still have live bindings. Only the last owner
        // can recycle the shadow, after the tracker and backend let go.
        if (m_isImmutableStorage && BufferShadowPool::Eligible(m_size, m_storageFlags)) {
            if (auto pool = m_shadowPool.lock()) pool->Return(m_resource.Shadow());
        }
    }

    void BufferObject::NotifyRespecify() {
        ++m_changeSerial;
        if (g_bufferOps && g_bufferOps->Respecify) g_bufferOps->Respecify(*this);
    }

    void BufferObject::NotifySubData(SizeT offset, SizeT size) {
        ++m_changeSerial;
        if (size == 0) return;
        m_hasDefinedContent = true;
        if (g_bufferOps && g_bufferOps->SubData) g_bufferOps->SubData(*this, offset, size);
    }

    void BufferObject::NotifyFlushMappedRange(Range1D range, Flags<BufferMappingAccessBit> appAccess) {
        ++m_changeSerial;
        if (range.start >= range.end) return;
        m_hasDefinedContent = true;
        if (g_bufferOps && g_bufferOps->FlushRange) g_bufferOps->FlushRange(*this, range, appAccess);
    }

    void BufferObject::NotifyContentWrite(SizeT offset, SizeT size) {
        if (size == 0) {
            // An empty write moves the serial and nothing else, exactly as NotifySubData
            // and NotifyFlushMappedRange do: it wrote no byte, so it must not promote an
            // undefined store to "has content" - that would cost the next orphaning
            // respecification a full-size upload of bytes the application never wrote.
            ++m_changeSerial;
            return;
        }
        m_hasDefinedContent = true;
        if (m_resource.IsGpuResident()) {
            // The write already landed in coherent GPU memory; the backend has no separate
            // copy to sync. Only bump the serial so cached transient slices invalidate.
            ++m_changeSerial;
            return;
        }
        NotifySubData(offset, size);
    }

    void BufferObject::CheckResidentStorage() const {
        if (!m_resource.IsResidentMapRevoked()) return;

        // Adoption dropped the shadow. Lost GPU bytes cannot seed the new store.
        // A staging map owns separate storage and can still land its writes on unmap.
        m_resource.ResizeShadow(m_size);
        m_resource.ReleasePersistentMap();
        m_mappingLost = m_isMapped && !m_ownsStagingData;
        m_gpuWritePending = false;
        m_hasDefinedContent = false;
    }

    Bool BufferObject::TryAdoptResidentStorage() {
        if (m_size == 0 || !g_bufferOps || !g_bufferOps->MapPersistent) return false;
        SharedPtr<std::atomic<Bool>> lifetime;
        void* base = g_bufferOps->MapPersistent(*this, lifetime);
        if (!base || !lifetime) return false;
        std::erase_if(g_residentMappings, [](const auto& mapping) { return mapping.expired(); });
        g_residentMappings.push_back(lifetime);
        m_resource.AdoptPersistentMap(base, std::move(lifetime));
        return true;
    }

    // A (re)definition of the store is about to write `size` bytes through Bytes().
    // Sizing the shadow is all that takes for a shadow-backed buffer. A buffer whose
    // bytes were adopted into backend GPU memory has to give the adoption back first,
    // because the mapping it holds describes exactly the OLD store: writing the new
    // contents through it runs past its end the moment the store grows, and a backend
    // that replaces the storage for the new store - which is what an orphaning
    // respecification asks for - would leave that mapping, and therefore every later
    // read of this buffer, addressing storage nothing writes to any more. That was the
    // transform feedback capture that wrote one buffer while the readback read another.
    //
    // Given back rather than renewed here, deliberately. Renewing in place would mean
    // memcpying the new contents into storage that submitted-but-unretired draws may
    // still be reading, which is precisely what the orphaning idiom exists to avoid;
    // avoiding THAT would mean either stalling on a fence in the middle of a frame or
    // teaching the persistent-map op to orphan, and the op must never orphan for the
    // other kind of caller (an application-held GL_MAP_PERSISTENT_BIT mapping, whose
    // pointer has to stay valid for the buffer's whole life). Handing the store back to
    // the CPU shadow needs none of that: the backend's ordinary respecification path
    // then does the busy-tracking and the conditional orphan it has always done, and the
    // next binding that wants GPU residency takes a fresh mapping of the new store.
    void BufferObject::RedefineStorage(SizeT size, Bool deferZeroShadow) {
        if (m_resource.IsGpuResident() || m_resource.IsResidentMapRevoked()) {
            m_resource.ReleasePersistentMap();
        }
        // Replacing either kind of store discards every outstanding write to the old bytes.
        m_gpuWritePending = false;
        m_readbackVisibleStart = m_readbackVisibleEnd = 0;
        m_size = size;
        if (deferZeroShadow)
            m_resource.DeferZeroShadow(size);
        else
            m_resource.ResizeShadow(size);
        // The store this buffer's membership was about no longer exists, and ResizeShadow is
        // reserve+resize - a grow past the reserve reallocates - so a pushed block's source
        // base has moved too. Both are the same event to the tracker: re-read the predicate.
        NotePersistentMapStateChanged();
    }

    void BufferObject::Respecify(SizeT size, const void* data) {
        // The store a live mapping wrote into is about to be replaced, so landing those
        // bytes into it would copy a whole mapped range (an adopted arena's map is the
        // arena) into storage the next line hands back.
        ReleaseMemory(false);
        RedefineStorage(size);
        if (data && size > 0) {
            Memcpy(m_resource.Bytes(), data, size);
        }
        // A NULL-data respecify (the orphaning idiom) leaves the store undefined;
        // record that so backends skip uploading the stale shadow bytes.
        m_hasDefinedContent = (data != nullptr) || size == 0;
        m_isImmutableStorage = false;
        // GL 4.6 core 6.2 defines glBufferData as glBufferStorage with
        // DYNAMIC_STORAGE_BIT | MAP_READ_BIT | MAP_WRITE_BIT, so GL_BUFFER_STORAGE_FLAGS has to
        // report those three afterwards. Reporting 0 - the value that belongs to a buffer whose
        // store has never been specified - told an application that a perfectly writable
        // glBufferData buffer accepted neither glBufferSubData nor a map. Only the IMMUTABLE flag
        // distinguishes the two cases, and it is cleared just above.
        m_storageFlags = GL_DYNAMIC_STORAGE_BIT | GL_MAP_READ_BIT | GL_MAP_WRITE_BIT;
        NotifyRespecify();
        TryAdoptLargeStorage();
    }

    void BufferObject::Resize(SizeT size) {
        Respecify(size, nullptr);
    }

    void BufferObject::AllocateImmutableStorage(SizeT size, const void* data, GLbitfield storageFlags) {
        // Same as Respecify: the bytes a live mapping staged have nowhere to land, the
        // store they belong to is being replaced.
        ReleaseMemory(false);
        constexpr GLbitfield persistentWrite = GL_MAP_PERSISTENT_BIT | GL_MAP_WRITE_BIT;
        const Bool deferZeroShadow = !data && size && (storageFlags & persistentWrite) == persistentWrite;
        if (BufferShadowPool::Eligible(size, storageFlags)) {
            if (auto pool = m_shadowPool.lock()) pool->Take(m_resource.Shadow(), size);
        }
        const Bool needsClear = !m_resource.Shadow().empty();
        RedefineStorage(size, deferZeroShadow);
        if (data) {
            Memcpy(m_resource.Bytes(), data, size);
        } else if (size > 0 && !deferZeroShadow && needsClear) {
            Memset(m_resource.Bytes(), 0, size);
        }
        m_hasDefinedContent = true;
        m_isImmutableStorage = true;
        m_storageFlags = storageFlags;
        NotifyRespecify();
        TryAdoptLargeStorage();
    }

    // A backend can adopt an arena-sized store to avoid retaining two copies of
    // its contents. Drivers that fail to order updates on mapped destinations
    // keep the shadow; application-requested mappings use their own policy.
    void BufferObject::TryAdoptLargeStorage() {
        if (MG_Config::Features.DisableLargeBufferAdoption) return;
        if (m_size < LargeBufferAdoptBytes) return;
        if (m_resource.IsGpuResident()) return;
        if (m_isMapped) return;
        if (g_bufferOps && g_bufferOps->AllowLargePersistentAdoption && !g_bufferOps->AllowLargePersistentAdoption())
            return;
        TryAdoptResidentStorage();
    }

    void BufferObject::UploadData(DataPtr data, SizeT atOffset) {
        CheckResidentStorage();
        MOBILEGL_ASSERT(atOffset + data.size <= m_size,
                        "UploadData out of bounds: atOffset (%zu) + data.size (%zu) > m_size (%zu)", atOffset,
                        data.size, m_size);
        MOBILEGL_ASSERT(!m_isMapped || (m_mappingAccess & BufferMappingAccessBit::Persistent),
                        "Cannot upload data while buffer is non-persistently mapped.");
        Memcpy(m_resource.Bytes() + atOffset, data.data, data.size);
        NotifyContentWrite(atOffset, data.size);
    }

    void BufferObject::SetUsage(BufferUsage usage) {
        m_usage = usage;
    }

    Bool BufferObject::ReleaseMemory(Bool landStagedWrites) {
        if (!m_isMapped) return true;
        if (landStagedWrites) CheckResidentStorage();
        const Bool valid = !m_mappingLost;

        if (valid && landStagedWrites && (m_mappingAccess & BufferMappingAccessBit::Write)) {
            if (!(m_mappingAccess & BufferMappingAccessBit::FlushExplicit)) {
                const SizeT mappedLength = m_mappedRange.end - m_mappedRange.start;
                if (m_resource.IsGpuResident()) {
                    // A persistent map of an adopted store wrote straight into coherent
                    // GPU memory: nothing to copy back, no range to push down. A
                    // NON-persistent write map is a different thing: the application
                    // wrote a staging copy (glMapBuffer and glMapBufferRange hand one out
                    // regardless of where the store lives), and GL requires those bytes
                    // to be visible to every later command the moment glUnmapBuffer
                    // returns. Residency used to come only from a coherent persistent
                    // map, which never has a staging copy, so the copy-back was simply
                    // skipped for a resident store; residency now also comes from a
                    // shader storage binding (EnsureGpuResidentStorage at draw time) and
                    // from large-store adoption (TryAdoptLargeStorage), both of which an
                    // application then re-initializes through an ordinary map/write/unmap.
                    // Skipping the copy-back dropped every one of those writes. Land the
                    // staged bytes through the same route glBufferSubData takes into an
                    // adopted store - the backend's flush op is for stores it keeps a
                    // separate copy of and must not run here.
                    if (!(m_mappingAccess & BufferMappingAccessBit::Persistent)) {
                        LandBytesIntoResidentStore(m_mappedRange.start,
                                                   {m_stagingData.data() + m_stagingBias, mappedLength});
                    }
                } else {
                    if (!(m_mappingAccess & BufferMappingAccessBit::Persistent)) {
                        Memcpy(m_resource.Bytes() + m_mappedRange.start, m_stagingData.data() + m_stagingBias,
                               mappedLength);
                    }
                    NotifyFlushMappedRange(m_mappedRange, m_mappingAccess);
                }
            }
        }

        m_stagingData.clear();
        m_isMapped = false;
        m_mappingAccess = BufferMappingAccessBit::Null;
        m_mappedRange = {0, 0};
        m_stagingBias = 0;
        m_ownsStagingData = false;
        m_mappingLost = false;
        // AFTER the reset, so the predicate reads the post-unmap state, and after the landing
        // above, so the last bytes of a write map are already on the wire when the record
        // that says "no live writer" goes out behind them.
        NotePersistentMapStateChanged();
        return valid;
    }

    void BufferObject::FlushMemoryRange(SizeT offset, SizeT length) {
        if (HasLostMapping()) return;
        MOBILEGL_ASSERT(m_isMapped, "Buffer must be mapped to flush memory range.");
        MOBILEGL_ASSERT((m_mappingAccess & BufferMappingAccessBit::FlushExplicit),
                        "Buffer must be mapped with FlushExplicit access to flush memory range.");
        MOBILEGL_ASSERT((m_mappingAccess & BufferMappingAccessBit::Write),
                        "Buffer must be mapped with Write access to flush memory range.");

        SizeT start = m_mappedRange.start + offset;
        SizeT end = start + length;
        MOBILEGL_ASSERT(end <= m_mappedRange.end, "Flush range out of bounds: mappedRange.end (%zu) < end (%zu)",
                        m_mappedRange.end, end);

        // A FLUSH_EXPLICIT map can sit on an adopted store: the map itself never adopts
        // (only a coherent persistent one does), but a shader storage binding or
        // large-store adoption may have made the buffer resident before the map. The
        // flushed bytes then take the same landing as any other CPU write into an
        // adopted store - a persistent map already wrote them in place and only has
        // to publish the change, a non-persistent map staged them and has to land
        // them. The backend's flush op is for stores it keeps a separate copy of.
        if (m_resource.IsGpuResident()) {
            if (m_mappingAccess & BufferMappingAccessBit::Persistent) {
                NotifyContentWrite(start, length);
            } else {
                LandBytesIntoResidentStore(start, {m_stagingData.data() + m_stagingBias + offset, length});
            }
            return;
        }
        if (!(m_mappingAccess & BufferMappingAccessBit::Persistent)) {
            Memcpy(m_resource.Bytes() + start, m_stagingData.data() + m_stagingBias + offset, length);
        }
        NotifyFlushMappedRange({start, end}, m_mappingAccess);
    }

    void BufferObject::SyncPersistentMappedRange() {
        MG_State::GLState::PersistentMapTracker::Instance().PushBlocksFor(*this);
    }

    void BufferObject::PushMappedSpanBlock(SizeT offset, SizeT size) {
        if (size == 0) return;
        NotifySubData(offset, size);
    }

    void BufferObject::NotePersistentMapStateChanged() {
        NotePersistentReadMapStateChanged();
        MG_State::GLState::PersistentMapTracker::Instance().NoteMapStateChanged(*this);
        const Bool live = m_isMapped && (m_mappingAccess & BufferMappingAccessBit::Write) &&
                          !m_resource.IsGpuResident() && !HasLostMapping();
        if (live == m_hasLiveHostWrites) return;
        m_hasLiveHostWrites = live;
        if (g_bufferOps && g_bufferOps->MapStateChanged) g_bufferOps->MapStateChanged(*this);
    }

    void BufferObject::WritebackFromBackend(DataPtr data, SizeT atOffset, Uint64 producedAtSeq) {
        CheckResidentStorage();
        // A queued reply may describe an old store after the buffer has been resized.
        if (!data.size || atOffset > m_size || data.size > m_size - atOffset) return;
        const SizeT end = atOffset + data.size;
        if (producedAtSeq && producedAtSeq <= m_gpuWriteMarkSeq && atOffset < m_readbackVisibleEnd &&
            end > m_readbackVisibleStart) {
            // Keep any newer delivery in the overlap. The remainder still belongs
            // in the shadow but cannot satisfy a read of the latest GPU write.
            if (atOffset < m_readbackVisibleStart)
                Memcpy(m_resource.Bytes() + atOffset, data.data, m_readbackVisibleStart - atOffset);
            if (end > m_readbackVisibleEnd)
                Memcpy(m_resource.Bytes() + m_readbackVisibleEnd,
                       static_cast<const Uint8*>(data.data) + (m_readbackVisibleEnd - atOffset),
                       end - m_readbackVisibleEnd);
            if (atOffset < m_readbackVisibleStart || end > m_readbackVisibleEnd) ++m_changeSerial;
            return;
        }
        Memcpy(m_resource.Bytes() + atOffset, data.data, data.size);
        ++m_changeSerial;
        // A whole-store writeback clears the pending mark when it covers the latest GPU write.
        // A delayed capture may have produced bytes before a later dispatch marked this buffer
        // again, so only a newer producedAtSeq can retire the mark. Zero denotes a synchronous
        // writeback with no sequence to compare.
        if (producedAtSeq == 0 || producedAtSeq > m_gpuWriteMarkSeq) {
            if (atOffset > m_readbackVisibleEnd || end < m_readbackVisibleStart) {
                m_readbackVisibleStart = atOffset;
                m_readbackVisibleEnd = end;
            } else {
                m_readbackVisibleStart = std::min(m_readbackVisibleStart, atOffset);
                m_readbackVisibleEnd = std::max(m_readbackVisibleEnd, end);
            }
            if (m_readbackVisibleStart == 0 && m_readbackVisibleEnd == m_size) m_gpuWritePending = false;
        }
    }

    void BufferObject::MarkGpuWritten() {
        MarkGpuWrittenAfter(0);
    }

    void BufferObject::MarkGpuWrittenInChannelOrder() {
        CheckResidentStorage();
        m_hasDefinedContent = true;
        m_readbackVisibleStart = m_readbackVisibleEnd = 0;
        m_gpuWritePending = true;
    }

    void BufferObject::MarkGpuWrittenAfter(Uint64 orderSeq) {
        CheckResidentStorage();
        m_hasDefinedContent = true;
        m_readbackVisibleStart = m_readbackVisibleEnd = 0;
        m_gpuWritePending = true;
        // Assigned, not maxed: within a session the seq only grows, and a new session (or
        // none, 0) restarts the numbering - a stamp kept from the old one would outrank every
        // answer the new one can give.
        m_gpuWriteMarkSeq = orderSeq;
    }

    Bool BufferObject::SyncGpuWrites() {
        return SyncGpuWrites(0, m_size);
    }

    Bool BufferObject::SyncGpuWrites(SizeT offset, SizeT size) {
        CheckResidentStorage();
        if (offset > m_size || size > m_size - offset) return false;
        if (!m_gpuWritePending || !size) return true;
        if (!g_bufferOps || !g_bufferOps->Readback) {
            m_gpuWritePending = false;
            return true;
        }

        // Resident readback retires the entire queue. For a shadow, keep one contiguous
        // interval so repeated reads hit without allocating a range list per buffer.
        const Bool resident = m_resource.IsGpuResident();
        if (resident) {
            offset = 0;
            size = m_size;
        } else if (offset >= m_readbackVisibleStart && offset + size <= m_readbackVisibleEnd) {
            return true;
        }
        const Bool accepted = g_bufferOps->Readback(*this, offset, size);
        if (!accepted || (!resident && (m_readbackVisibleStart > offset || m_readbackVisibleEnd < offset + size))) {
            m_gpuWritePending = true;
            m_readbackVisibleStart = m_readbackVisibleEnd = 0;
            if (pGLContext) {
                pGLContext->RecordError(
                    ErrorCode::InvalidOperation,
                    MakeUnique<GenericErrorInfo>("MG_State", "Buffer readback",
                                                 accepted ? "GPU buffer bytes were not delivered."
                                                          : "The backend declined the buffer readback."));
            }
            return false;
        }
        if (resident) m_gpuWritePending = false;
        return true;
    }

    void BufferObject::UploadSubData(DataPtr data, SizeT atOffset) {
        CheckResidentStorage();
        // GL 4.6 core 6.5 forbids only the OVERLAPPING write: a glBufferSubData that stays
        // clear of a non-persistent mapping is legal, and the frontend lets it through.
        MOBILEGL_ASSERT(!m_isMapped || (m_mappingAccess & BufferMappingAccessBit::Persistent) ||
                            atOffset >= m_mappedRange.end || atOffset + data.size <= m_mappedRange.start,
                        "Cannot upload sub data overlapping a non-persistent mapping.");
        MOBILEGL_ASSERT(atOffset + data.size <= m_size,
                        "UploadSubData out of bounds: atOffset (%zu) + data.size (%zu) > m_size (%zu)", atOffset,
                        data.size, m_size);

        // An adopted store's Bytes() IS the memory in-flight frames are reading, and
        // GL orders a glBufferSubData after those already-submitted reads: the write
        // has to take the resident landing, never a plain host write into the mapping.
        // Shadow-backed stores need none of this: the Memcpy below touches only the
        // shadow, and the backend's SubData op does its own ordering against in-flight
        // work.
        if (m_resource.IsGpuResident()) {
            LandBytesIntoResidentStore(atOffset, data);
            return;
        }

        Memcpy(m_resource.Bytes() + atOffset, data.data, data.size);
        NotifyContentWrite(atOffset, data.size);
    }

    // A backend that can land the bytes on the GPU timeline takes them here, untouched
    // by the mapping - an in-place host write into coherent memory tore the frames
    // still reading the old bytes (Minecraft patches LIVE chunk sections this way).
    // The bytes are then not current in the mapping until the backend's ordered copy
    // executes, so reads reconcile through the same gate GPU-written buffers use.
    //
    // Without that op the write lands in place, after retiring the GPU writes this store
    // is known to be waiting on: a backend that defers work (DirectVulkan's frame command
    // buffer) may still be holding a recorded-but-unsubmitted dispatch that GL orders this
    // write AFTER, and writing the mapping now would land the bytes underneath that
    // dispatch - its increments then execute on top of the newer data and invert the call
    // order. That gate only knows about work that WROTE the store (MarkGpuWritten); work
    // that merely READS it - a draw sourcing an adopted vertex arena - is not tracked here,
    // so a backend without the op still owes the ordering against its own recorded reads.
    // NotifyContentWrite on a resident store only bumps the serial: the backend has no
    // separate copy to sync, so no transfer op runs.
    void BufferObject::LandBytesIntoResidentStore(SizeT offset, DataPtr bytes) {
        // buffer_subdata_resident stays NULLABLE and stays asymmetric: one backend
        // deliberately does not implement it, and the frontend checks the pipe table exactly
        // as it checks the op table it replaces, so a backend without it keeps the legacy
        // ordered in-place host write below.
        if (bytes.size > 0 && g_bufferOps && g_bufferOps->ResidentSubData &&
            g_bufferOps->ResidentSubData(*this, offset, bytes)) {
            ++m_changeSerial;
            MarkGpuWritten();
            return;
        }
        // No resident op: the write lands in place below, after retiring the GPU writes this
        // store is known to be waiting on - which is the same answer, and the same code, a
        // backend with a null ResidentSubData gets today.
        if (!SyncGpuWrites()) return;
        Memcpy(m_resource.Bytes() + offset, bytes.data, bytes.size);
        NotifyContentWrite(offset, bytes.size);
    }

    void BufferObject::FillSubData(DataPtr pattern, SizeT atOffset, SizeT size) {
        MOBILEGL_ASSERT(pattern.data != nullptr && pattern.size > 0, "FillSubData requires a non-empty pattern.");
        MOBILEGL_ASSERT(size % pattern.size == 0, "FillSubData size (%zu) must be a multiple of pattern size (%zu).",
                        size, pattern.size);
        MOBILEGL_ASSERT(atOffset <= m_size && size <= m_size - atOffset,
                        "FillSubData out of bounds: atOffset (%zu) + size (%zu) > m_size (%zu)", atOffset, size,
                        m_size);
        if (size == 0) return;
        MOBILEGL_ASSERT(!m_isMapped || (m_mappingAccess & BufferMappingAccessBit::Persistent) ||
                            atOffset >= m_mappedRange.end || atOffset + size <= m_mappedRange.start,
                        "Fill range overlaps a non-persistently mapped range.");

        // An adopted store takes the same landing as UploadSubData: the in-place write
        // below would tear in-flight readers of the mapping. The pattern is expanded
        // first because the landing takes the final bytes, not a repeat rule - which is
        // why only a backend that actually takes them comes through here. Without that
        // op the landing would memcpy the expansion into the mapping the loop below
        // fills in place anyway, so a whole-arena clear would allocate a whole arena
        // for nothing.
        if (m_resource.IsGpuResident() &&
            // The same question, asked of whichever table owns the family in this build.
            g_bufferOps && g_bufferOps->ResidentSubData) {
            Vector<Uint8> expanded(size);
            if (pattern.size == 1) {
                Memset(expanded.data(), *static_cast<const Uint8*>(pattern.data), size);
            } else {
                for (SizeT at = 0; at < size; at += pattern.size) {
                    Memcpy(expanded.data() + at, pattern.data, pattern.size);
                }
            }
            LandBytesIntoResidentStore(atOffset, {expanded.data(), size});
            return;
        }

        // A clear is ordered after all earlier GPU writes; partial clears additionally need
        // the retained shadow bytes, and a resident store the backend cannot take the bytes
        // for is written in place, which needs the same synchronization the landing does.
        if (!SyncGpuWrites()) return;

        Uint8* dst = m_resource.Bytes() + atOffset;
        if (pattern.size == 1) {
            Memset(dst, *static_cast<const Uint8*>(pattern.data), size);
        } else {
            for (SizeT at = 0; at < size; at += pattern.size) {
                Memcpy(dst + at, pattern.data, pattern.size);
            }
        }
        NotifyContentWrite(atOffset, size);
    }

    void BufferObject::DownloadSubData(void* dst, SizeT atOffset, SizeT size) const {
        CheckResidentStorage();
        if (size == 0) return;
        MOBILEGL_ASSERT(atOffset + size <= m_size,
                        "DownloadSubData out of bounds: atOffset (%zu) + size (%zu) > m_size (%zu)", atOffset, size,
                        m_size);
        Memcpy(dst, m_resource.Bytes() + atOffset, size);
    }

    void BufferObject::CopyDataFrom(const SharedPtr<BufferObject>& src, SizeT srcOffset, SizeT dstOffset, SizeT size) {
        MOBILEGL_ASSERT(!m_isMapped || (m_mappingAccess & BufferMappingAccessBit::Persistent),
                        "Cannot copy data while destination buffer is non-persistently mapped.");
        MOBILEGL_ASSERT(!src->IsMapped() || (src->GetMappingAccess() & BufferMappingAccessBit::Persistent),
                        "Cannot copy data from a buffer that is non-persistently mapped.");
        MOBILEGL_ASSERT(srcOffset + size <= src->GetSize(),
                        "Source buffer copy out of bounds: srcOffset (%zu) + size (%zu) > src->GetSize() (%zu)",
                        srcOffset, size, src->GetSize());
        MOBILEGL_ASSERT(dstOffset + size <= m_size,
                        "Destination buffer copy out of bounds: dstOffset (%zu) + size (%zu) > m_size (%zu)", dstOffset,
                        size, m_size);

        if (size == 0) return;
        if (!src->SyncGpuWrites(srcOffset, size)) return;
        CheckResidentStorage();
        // An adopted DESTINATION takes the same landing as UploadSubData: the in-place
        // write below would tear in-flight readers of the mapping, and pending recorded
        // GPU writes to it must retire before the copy lands or they would execute on
        // top of it.
        if (m_resource.IsGpuResident()) {
            LandBytesIntoResidentStore(dstOffset, {src->m_resource.Bytes() + srcOffset, size});
            return;
        }
        Memcpy(m_resource.Bytes() + dstOffset, src->m_resource.Bytes() + srcOffset, size);
        NotifyContentWrite(dstOffset, size);
    }

    void* BufferObject::AcquireMemory(Bool markMapped, Bool read, Bool write) {
        if (!SyncGpuWrites()) return nullptr;
        if (markMapped) {
            m_isMapped = true;
            m_mappingAccess = (read ? BufferMappingAccessBit::Read : BufferMappingAccessBit::Null) |
                              (write ? BufferMappingAccessBit::Write : BufferMappingAccessBit::Null);
            m_mappedRange = {0, m_size};
            // glMapBuffer never takes the Persistent bit, so this buffer can never join the
            // push set - but a WRITE map still mutates the shadow with no call, which is the
            // half of the live-host-writes bit that is not about the push at all.
            NotePersistentMapStateChanged();

            if (m_mappingAccess & BufferMappingAccessBit::Write) {
                // glMapBuffer maps from offset 0, so no bias: the allocation's own
                // GL_MIN_MAP_BUFFER_ALIGNMENT-aligned base is what the application must get.
                m_stagingBias = 0;
                m_stagingData.resize(m_size);
                m_ownsStagingData = true;

                if (!(m_mappingAccess &
                      (BufferMappingAccessBit::InvalidateRange | BufferMappingAccessBit::InvalidateBuffer))) {
                    Memcpy(m_stagingData.data(), m_resource.Bytes(), m_size);
                }

                return m_stagingData.data();
            }
        }

        return m_resource.Bytes();
    }

    Bool BufferObject::EnsureGpuResidentStorage() {
        CheckResidentStorage();
        if (m_resource.IsGpuResident()) {
            return true;
        }
        // Adoption releases the CPU shadow, and a live mapping may BE that shadow: a
        // persistent map that did not itself adopt (a FLUSH_EXPLICIT one, or a read map)
        // handed the application shadow + offset, and GL keeps that pointer valid while
        // the buffer is drawn with - which is exactly when this runs, on the storage
        // binding walk. Freeing it under the application is a use-after-free, so a mapped
        // buffer keeps the shadow model until it is unmapped; the binding that follows
        // adopts then. Same rule as TryAdoptLargeStorage.
        if (m_isMapped) {
            return false;
        }
        return TryAdoptResidentStorage();
    }

    void* BufferObject::AcquireMemoryRange(Range1D range, Flags<BufferMappingAccessBit> access) {
        CheckResidentStorage();
        MOBILEGL_ASSERT(range.end <= m_size && range.start <= range.end,
                        "AcquireMemoryRange out of bounds: range (%zu, %zu) exceeds m_size (%zu)", range.start,
                        range.end, m_size);
        // The app is about to look at the bytes; a shader may have rewritten them since
        // the shadow was last authoritative. Also needed for a write map without an
        // invalidate bit, whose staging copy is seeded from the shadow.
        //
        // One map shape looks at nothing: a non-persistent write map that discards the
        // range it maps gets a staging copy the seeding below skips, so no reader of the
        // store exists between here and the unmap. Reconciling an ADOPTED store would
        // still cost the backend's full drain-and-wait (its queued landings are made
        // visible to the CPU by finishing the pipeline), once per map, on exactly the
        // streaming arena the adoption exists to keep cheap. The outstanding-write flag
        // stays set, so the first read that DOES look at the bytes still pays for it.
        const Bool discardsWhatItMaps =
            (access & BufferMappingAccessBit::Write) && !(access & BufferMappingAccessBit::Persistent) &&
            (access & (BufferMappingAccessBit::InvalidateRange | BufferMappingAccessBit::InvalidateBuffer));
        if (!discardsWhatItMaps) {
            const Bool needsWholeStore = access & BufferMappingAccessBit::Persistent;
            if (!(needsWholeStore ? SyncGpuWrites() : SyncGpuWrites(range.start, range.end - range.start)))
                return nullptr;
        }
        m_isMapped = true;
        m_mappingAccess = access;
        m_mappedRange = range;
        if (access & BufferMappingAccessBit::Persistent) {
            m_ownsStagingData = false;
            // Choose the final backing before registering the pointer. Tracking a
            // temporary shadow would allocate and protect pages that adoption frees.
            if (!m_resource.IsGpuResident() && (access & BufferMappingAccessBit::Write) &&
                !(access & BufferMappingAccessBit::FlushExplicit)) {
                TryAdoptResidentStorage();
            }
            auto* base = m_resource.Bytes();
            NotePersistentMapStateChanged();
            return base + range.start;
        }

        NotePersistentMapStateChanged();
        if (access & BufferMappingAccessBit::Write) {
            // ARB_map_buffer_alignment constrains (returned pointer - offset), not the pointer:
            // a map at offset 63 must hand back a pointer 63 bytes past the alignment grid, which
            // is exactly what the read path below gets for free from shadowBase + offset. The
            // staging store has to be biased by the same phase to match, so it over-allocates by
            // it and the mapped bytes start at data() + m_stagingBias.
            m_stagingBias = range.start % MIN_MAP_BUFFER_ALIGNMENT;
            const SizeT mappedLength = range.end - range.start;
            m_stagingData.resize(m_stagingBias + mappedLength);
            m_ownsStagingData = true;

            if (!(access & (BufferMappingAccessBit::InvalidateRange | BufferMappingAccessBit::InvalidateBuffer))) {
                Memcpy(m_stagingData.data() + m_stagingBias, m_resource.Bytes() + range.start, mappedLength);
            }

            return m_stagingData.data() + m_stagingBias;
        } else {
            m_ownsStagingData = false;
            return m_resource.Bytes() + range.start;
        }
    }

    const Uint8* BufferObject::MappedData() const {
        CheckResidentStorage();
        return m_resource.Bytes();
    }

    SizeT BufferObject::ShadowAllocationBytes() const {
        // The extent of the very pointer MappedData() hands out, read by the same caller
        // (the tracker's registration) on the same thread: the same rule-E surface, the
        // same refusal.
        return m_resource.ShadowAllocationBytes();
    }

    Bool BufferObject::IsBackendPersistentMapped() const {
        return m_resource.IsGpuResident();
    }

    Bool BufferObject::HasLostMapping() const {
        return m_mappingLost || (m_isMapped && !m_ownsStagingData && m_resource.IsResidentMapRevoked());
    }

    SizeT BufferObject::GetSize() const {
        return m_size;
    }

    Bool BufferObject::IsImmutableStorage() const {
        return m_isImmutableStorage;
    }

    BufferUsage BufferObject::GetUsage() const {
        return m_usage;
    }

    Uint64 BufferObject::GetChangeSerial() const {
        return m_changeSerial;
    }

    Bool BufferObject::HasDefinedContent() const {
        return m_hasDefinedContent && !m_resource.IsResidentMapRevoked();
    }

    Bool BufferObject::IsMapped() const {
        return m_isMapped;
    }

    Range1D BufferObject::GetMappedRange() const {
        return m_isMapped ? m_mappedRange : Range1D{0, 0};
    }

    void* BufferObject::GetMappedPointer() const {
        if (!m_isMapped || HasLostMapping()) return nullptr;
        if (m_mappingAccess & BufferMappingAccessBit::Persistent) {
            // GPU-resident maps return the coherent GPU pointer; shadow-backed persistent
            // maps return the shadow. m_resource.Bytes() resolves both.
            return const_cast<Uint8*>(m_resource.Bytes()) + m_mappedRange.start;
        }
        if (m_ownsStagingData) {
            return const_cast<Uint8*>(m_stagingData.data()) + m_stagingBias;
        }
        return const_cast<Uint8*>(m_resource.Bytes()) + m_mappedRange.start;
    }

    Flags<BufferMappingAccessBit> BufferObject::GetMappingAccess() const {
        return m_isMapped ? m_mappingAccess : BufferMappingAccessBit::Null;
    }

    GLbitfield BufferObject::GetStorageFlags() const {
        return m_storageFlags;
    }

    Uint BufferObject::GetExternalIndex() const {
        return m_externalIndex;
    }
} // namespace MobileGL::MG_State::GLState
