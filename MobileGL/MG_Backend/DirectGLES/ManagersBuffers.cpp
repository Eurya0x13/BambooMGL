// MobileGL - MobileGL/MG_Backend/DirectGLES/ManagersBuffers.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "DirectGLESInternal.h"
#include "ManagersInternal.h"
#include <MG_Util/BackendLoaders/OpenGL/ArenaCopyShader.h>
#include <MG_State/GLState/Core.h>
#include <unordered_set>

namespace MobileGL::MG_Backend::DirectGLES {
    constexpr Bool PREFER_MAP_BUFFER_RANGE_FOR_BUFFER_SYNC = false;

    namespace BufferImpl {
        namespace {
            // GL_ARRAY_BUFFER redundant-bind cache (id 0 = unknown/none).
            Uint g_boundArrayBufferId = 0;
            Uint g_genericSSBOBinding = 0;
            Bool g_boundArrayBufferKnown = false;

            // Driver-level GL_PIXEL_PACK/UNPACK_BUFFER binding shadows (see
            // Managers.h). Resting state between operations is 0; scopes in the
            // readback/upload paths bind what they need through the cache and
            // return to 0, so a stale user PBO can never capture a later
            // readback that meant to target client memory.
            Uint g_boundPixelPackBufferId = 0;
            Bool g_boundPixelPackBufferKnown = false;
            Uint g_boundPixelUnpackBufferId = 0;
            Bool g_boundPixelUnpackBufferKnown = false;
        } // namespace

        // Bumped whenever the backend ES context is destroyed; resources with
        // an older generation hold ids from a dead context.
        Uint g_bufferContextGeneration = 1;

        namespace {
            // Buffer-mutation epoch backing store (contract, mutation-site list and
            // memory-ordering rules: Managers.h at the accessor declarations).
            // Starts at 1 so the memo stamps' 0 means "never stamped". Atomic:
            // frontend buffer ops may run on non-draw threads while the draw thread
            // reads; the release-bump-AFTER-mutation / acquire-read-BEFORE-probes
            // pairing makes a stamp taken against stale state impossible to consume.
            std::atomic<Uint64> g_bufferMutationEpoch{1};
            std::atomic<Uint64> g_vertexBufferMutationEpoch{1};
            std::atomic<Uint64> g_indexBufferMutationEpoch{1};
            std::atomic<Uint64> g_uniformBufferMutationEpoch{1};
            std::atomic<Uint64> g_indexedBatchBufferMutationEpoch{1};

            void BumpBufferMutationEpochForRoles(Uint8 roles);
            void NoteBufferMutation(GLESBufferResource& resource);
            void DeleteBufferId(GLESBufferResource& resource);
            TwinKey BufferOwner();

            // Defined next to the indexed-binding shadow below; forward-declared so
            // every glDeleteBuffers site in this namespace can scrub stale shadow
            // entries (GL resets a deleted buffer's bindings - indexed and pixel
            // pack/unpack alike - to 0, and a recycled name matching a stale shadow
            // entry would otherwise false-skip the rebind).
            void ScrubBufferBindingShadowsForId(Uint id);

            // Defined next to the same shadow, and the counterpart to the scrub above for a
            // buffer whose STORE was re-specified rather than deleted: the binding survives -
            // nothing unbound the id - but the extent the driver resolved for it at bind time
            // does not. Marks those points unknown so the next sync issues a real
            // glBindBufferBase/Range instead of skipping it.
            void InvalidateIndexedBufferBindingShadowsForId(Uint id);

            // Resources whose owning BufferObject died; ids deleted at the next
            // sync point with a current ES context.
            Vector<SharedPtr<BackendBufferResource>> g_deferredBufferReleases;
            std::mutex g_deferredBufferReleasesMutex;
            // Cheap emptiness probe so the per-draw drain can skip the mutex and
            // context check when nothing was enqueued (the overwhelmingly common
            // case). Written only under the mutex; read lock-free.
            std::atomic<Bool> g_hasDeferredBufferReleases{false};

            // --- Buffer-storage pool (buffer-object recycling) -----------------------
            // Recycle idle GL buffer ids of an EXACT byte size instead of glDeleteBuffers
            // (which triggers the kgsl_sharedmem_free -> mmu_unmap -> smmu/power/bandwidth
            // cascade that dominated per-frame driver cost). An id retired during frame N
            // is handed back only once the GPU has completed frame N (fence watermark, see
            // DirectGLES::CompletedFrameSerial), then reseeded in place with glBufferSubData
            // (no glBufferData realloc). All GL access is on the ES-context-owning thread;
            // the mutex only guards against off-thread deferred-release enrollment races.
            struct PooledBuffer {
                TwinKey owner;
                Uint64 contextSerial = 0;
                Uint id = 0;
                SizeT size = 0;
                Uint contextGeneration = 0;
                Uint64 retireSerial = 0;
            };
            UnorderedMap<SizeT, Vector<PooledBuffer>> g_bufferPool;
            SizeT g_pooledBytes = 0;
            std::mutex g_poolMutex;
            constexpr SizeT kMaxPoolableBufferBytes = 8u * 1024u * 1024u; // bigger buffers: delete now
            constexpr SizeT kMaxPoolBytes = 64u * 1024u * 1024u;          // total pool budget
            constexpr SizeT kMaxEntriesPerBucket = 32;

            Bool IsPoolable(const GLESBufferResource& r) {
                // Require working fences: recycling is gated on the frame-completion
                // watermark, which only advances if Present can insert/poll fences.
                return g_GLESFuncs.glFenceSync != nullptr && g_GLESFuncs.glGetSynciv != nullptr && r.id != 0 &&
                       !r.persistentMapped && !r.immutableStorage && r.contextGeneration == g_bufferContextGeneration &&
                       r.storageInitialized && r.storageSize > 0 && r.storageSize <= kMaxPoolableBufferBytes;
            }

            // Retire a buffer id into the pool (owning thread; caller verified IsPoolable).
            // Zeroes r.id to keep the single-owner invariant {live | deferred | pool}.
            void EnrollIntoPool(GLESBufferResource& r) {
                if (g_boundArrayBufferKnown && g_boundArrayBufferId == r.id) {
                    InvalidateArrayBufferBindingCache();
                }
                // Pooling keeps the id alive (and thus any driver binding of it);
                // drop to unknown rather than claiming the post-delete 0 state.
                if ((g_boundPixelPackBufferKnown && g_boundPixelPackBufferId == r.id) ||
                    (g_boundPixelUnpackBufferKnown && g_boundPixelUnpackBufferId == r.id)) {
                    InvalidatePixelBufferBindingCaches();
                }
                const std::lock_guard<std::mutex> lock(g_poolMutex);
                auto& bucket = g_bufferPool[r.storageSize];
                // Present can evict older entries. Admit at most one store past the byte budget.
                if (bucket.size() >= kMaxEntriesPerBucket || g_pooledBytes >= kMaxPoolBytes) {
                    DeleteRawBufferId(r.id);
                    return;
                }
                // +1: Present increments the serial at frame END, so during the frame
                // now being built CurrentFrameSerial() reads (frame-1). A buffer used
                // this frame is only GPU-done once THIS frame's fence (serial+1) signals.
                bucket.push_back({r.owner, CurrentNativeContextSerial(), r.id, r.storageSize, r.contextGeneration,
                                  DirectGLES::CurrentFrameSerial() + 1});
                g_pooledBytes += r.storageSize;
                r.id = 0;
            }

            // Hand back an idle pooled id of EXACTLY `size` whose GPU work is complete,
            // else 0. Owning thread only. Drops stale-generation entries encountered.
            Uint AcquireFromPool(SizeT size) {
                const Uint64 completed = DirectGLES::CompletedFrameSerial();
                const auto owner = BufferOwner();
                const auto nativeContext = CurrentNativeContextSerial();
                const std::lock_guard<std::mutex> lock(g_poolMutex);
                auto it = g_bufferPool.find(size);
                if (it == g_bufferPool.end()) return 0;
                auto& bucket = it->second;
                for (SizeT i = bucket.size(); i-- > 0;) { // newest-first: hottest + most-likely-idle
                    PooledBuffer& e = bucket[i];
                    if (e.contextGeneration != g_bufferContextGeneration) {
                        g_pooledBytes -= e.size; // dead-context id: drop, no GL
                        bucket[i] = bucket.back();
                        bucket.pop_back();
                        continue;
                    }
                    if (e.owner == owner && e.contextSerial == nativeContext && e.retireSerial <= completed) {
                        const Uint id = e.id;
                        g_pooledBytes -= e.size;
                        bucket[i] = bucket.back();
                        bucket.pop_back();
                        return id;
                    }
                }
                return 0;
            }

            // A dead context's ring buffers: shared objects, so they outlive it; deleted at the next
            // Present of any context of the same share-group generation.
            struct OrphanRingBuffer {
                Uint id = 0;
                Uint contextGeneration = 0;
            };
            std::mutex g_orphanRingBuffersMutex;
            Vector<OrphanRingBuffer>& OrphanRingBuffers() {
                static auto* orphans = new Vector<OrphanRingBuffer>();
                return *orphans;
            }

            // Each set's generations start in a range of their own: a per-program slot cache keyed
            // by (generation, offset) must never take one context's ring for another's.
            std::atomic<Uint32> g_ringGenerationBases{0};
        } // namespace

        RingSet::RingSet() {
            const Uint32 base = (g_ringGenerationBases.fetch_add(1, std::memory_order_relaxed) + 1) << 12;
            ubo.store.generation = base;
            unpack.store.generation = base;
            upload.store.generation = base;
        }

        RingSet::~RingSet() {
            const std::lock_guard<std::mutex> lock(g_orphanRingBuffersMutex);
            for (const PersistentRing* ring : {&ubo, &unpack, &upload}) {
                if (ring->store.id != 0) {
                    OrphanRingBuffers().push_back({ring->store.id, ring->store.contextGeneration});
                }
                for (const auto& retired : ring->retired) {
                    if (retired.id != 0) OrphanRingBuffers().push_back({retired.id, retired.contextGeneration});
                }
            }
        }

        DirectGLES::PerNativeContext<RingSet> g_ringSets;

        namespace {
            PersistentRing& UboRing() {
                return g_ringSets.Current().ubo;
            }
            PersistentRing& UnpackRing() {
                return g_ringSets.Current().unpack;
            }
            PersistentRing& UploadRing() {
                return g_ringSets.Current().upload;
            }

            // The ES context the ring's id/map belonged to is gone (or was never
            // seen): drop every handle without GL calls and re-arm creation. The
            // generation counter must survive the reset — frame serials also survive
            // context recreation, so a restarted counter could revalidate a stale
            // per-program slot cache against the new ring.
            void ResetRingForNewContext(PersistentRing& ring) {
                const Uint32 keptGeneration = ring.store.generation;
                ring.store = {};
                ring.store.generation = keptGeneration;
                ring.store.contextGeneration = g_bufferContextGeneration;
                // Keep the ring's own alignment across the wipe: the slow path rounds a
                // request with it BEFORE the store that would set it exists.
                if (ring.fixedAlignment != 0) ring.store.alignment = ring.fixedAlignment;
                ring.retired.clear();
                ring.frameMarks.clear();
            }

            constexpr GLbitfield kDynamicStorageBit = 0x0100;

            Bool UseUnmappedImmutableStorage(SizeT size) {
                return size >= BufferObject::LargeBufferAdoptBytes &&
                       g_GLESCapabilities.AvoidPersistentLargeBufferAdoption &&
                       g_GLESCapabilities.SupportsPersistentMapping &&
                       !MG_Config::Features.DisableLargeBufferAdoption && g_GLESFuncs.glBufferStorageEXT &&
                       g_GLESFuncs.glGetBufferParameteriv;
            }

            void RespecifyStorageWith(GLESBufferResource& resource, SizeT size, GLenum usage, const void* initialData,
                                      Uint64 syncedSerial) {
#ifdef TRACY_ENABLE
                ZoneScopedC(TRACY_ZONECOLOR_BACKEND);
#endif
                // Read BEFORE the fields below are overwritten: whether this respecify changes
                // the store's EXTENT is what decides if the indexed-binding shadow still
                // describes the driver.
                const Bool extentChanged = !resource.storageInitialized || resource.storageSize != size;
                if (resource.storageInitialized) NoteBufferMutation(resource);
                if (resource.immutableStorage) {
                    DeleteBufferId(resource);
                    resource.immutableStorage = false;
                    resource.storageInitialized = false;
                }
                if (!resource.id) {
                    g_GLESFuncs.glGenBuffers(1, &resource.id);
                    if (!resource.id) return;
                }
                BindBufferId(TempBufferTarget, resource.id);
                if (UseUnmappedImmutableStorage(size)) {
                    // Keep the CPU shadow. A mapped destination can corrupt queued vertex fetches.
                    g_GLESFuncs.glBufferStorageEXT(TempBufferTarget, static_cast<GLsizeiptr>(size), initialData,
                                                   kDynamicStorageBit | GL_MAP_READ_BIT);
                    GLint immutable = GL_FALSE;
                    g_GLESFuncs.glGetBufferParameteriv(TempBufferTarget, GL_BUFFER_IMMUTABLE_STORAGE, &immutable);
                    resource.immutableStorage = immutable == GL_TRUE;
                    if (resource.immutableStorage) {
                        MGLOG_I_ONCE("DirectGLES: using unmapped immutable storage for large buffers");
                    } else {
                        if (g_GLESFuncs.glGetError)
                            for (Int i = 0; i < 32 && g_GLESFuncs.glGetError() != GL_NO_ERROR; ++i) {}
                        MGLOG_W_ONCE("DirectGLES: immutable buffer allocation failed; using mutable storage");
                    }
                }
                if (!resource.immutableStorage)
                    g_GLESFuncs.glBufferData(TempBufferTarget, static_cast<GLsizeiptr>(size), initialData, usage);
                {
                    const std::lock_guard<std::mutex> lock(resource.pendingMutex);
                    resource.storageSize = size;
                    resource.storageInitialized = true;
                    resource.pendingRespecify = false;
                    resource.pendingRanges.clear();
                    resource.pendingResidentWrites.clear();
                    resource.hasPendingWork.store(false, std::memory_order_release);
                }
                resource.syncedChangeSerial = syncedSerial;
                // A GROWN store keeps its indexed bindings, and BindBufferBaseCached skips a
                // rebind whenever the shadow already records this id at that index - so on a
                // driver that resolves a whole-buffer indexed binding's extent at BIND time
                // (Adreno does; Mali does not) the shader keeps seeing the old, smaller range:
                // stores past it are dropped and loads return zero. Forget what the shadow
                // claims for this id so the next SyncBufferBindingPoints issues the bind for
                // real. Only when the extent actually moved: an orphaning respecify at the same
                // size is Minecraft's per-frame hot path and its bindings are still exact.
                if (extentChanged) {
                    InvalidateIndexedBufferBindingShadowsForId(resource.id);
                }
            }

            void RespecifyStorageNow(GLESBufferResource& resource, BufferObject& bufferObject) {
                const SizeT size = bufferObject.GetSize();
                // An orphaning respecify (glBufferData with NULL, content never
                // written since) stays a pure NULL reallocation: the driver renames
                // the store without a stall and nothing is transferred. Uploading
                // the stale shadow here turned Minecraft-style orphaning into a
                // full-size synchronized upload.
                const void* initialData =
                    (size > 0 && bufferObject.HasDefinedContent()) ? bufferObject.MappedData() : nullptr;
                RespecifyStorageWith(resource, size, MG_Util::ConvertBufferUsageToGLEnum(bufferObject.GetUsage()),
                                     initialData, bufferObject.GetChangeSerial());
            }

            Bool StorageMatchesSize(const GLESBufferResource& resource, SizeT size) {
                return resource.storageInitialized && !resource.pendingRespecify && resource.storageSize == size;
            }

            Bool StorageMatches(const GLESBufferResource& resource, const BufferObject& bufferObject) {
                return StorageMatchesSize(resource, bufferObject.GetSize());
            }
        } // namespace

        namespace {
            // The host bytes a range upload/flush reads. On the legacy arm the frontend object's
            // shadow; on the handle arm the base the last content-carrying call handed over.
            void UploadRangeFrom(GLESBufferResource& resource, const Uint8* hostBase, SizeT start, SizeT end) {
#ifdef TRACY_ENABLE
                ZoneScopedC(TRACY_ZONECOLOR_BACKEND);
#endif
                if (start >= end || hostBase == nullptr) return;

                BindBufferId(TempBufferTarget, resource.id);
                g_GLESFuncs.glBufferSubData(TempBufferTarget, (GLintptr)start, (GLsizeiptr)(end - start),
                                            hostBase + start);
            }

            void UploadRangeNow(GLESBufferResource& resource, BufferObject& bufferObject, SizeT start, SizeT end) {
                UploadRangeFrom(resource, bufferObject.MappedData(), start, end);
            }
            Bool RingAvailable(PersistentRing& ring);
            Bool UploadArenaRanges(GLESBufferResource& resource, const Uint8* bytes, SizeT limit,
                                   const VecRange1D& ranges);

            // True when a pending-range flush can go through the staging ring right
            // now: kill switch off, the ES copy entry point resolved, and the ring's
            // own availability gate (EXT_buffer_storage + fences + live context) up.
            Bool UploadRingUsableNow() {
                if (MG_Config::Features.EsprytDisableUploadRing) return false;
                if (!g_GLESFuncs.glCopyBufferSubData) return false;
                return RingAvailable(UploadRing());
            }

            // A partial range below this goes through the staging ring instead of a
            // range-invalidating map: the map's page-substitution fast path needs a
            // sizeable (page-coverable) range to engage, and below it the driver
            // falls back to waiting out the WAR hazard on the CPU.
            constexpr SizeT kInvalidateRangeMinBytes = 128u * 1024u;
            // The push arm's copy of this threshold lives in Managers.h, where a unit case can
            // reach it (InvalidateFlushAccessFor). Two constants, one value, and the compiler
            // is what keeps them one: the pull arm's FlushPendingRangesNow is byte-frozen
            // against 5cb826b0 (ID-15), so the constant it reads may not move to a header.
            static_assert(kInvalidateRangeMinBytes == kEsprytInvalidateRangeMinBytes,
                          "the two arms of the three-tier ladder must use the same tier-1 threshold");
        } // namespace
        void FlushPendingRangesFrom(GLESBufferResource& resource, const Uint8* hostBase, SizeT frontendSize,
                                    SizeT hostBaseFrom, SizeT hostBaseTo) {
#ifdef TRACY_ENABLE
            ZoneScopedC(TRACY_ZONECOLOR_BACKEND);
#endif
            VecRange1D ranges;
            {
                const std::lock_guard<std::mutex> lock(resource.pendingMutex);
                if (resource.pendingRanges.empty()) return;
                ranges = std::move(resource.pendingRanges);
                resource.pendingRanges.clear();
                if (!resource.pendingRespecify && resource.storageInitialized &&
                    resource.pendingResidentWrites.empty()) {
                    resource.hasPendingWork.store(false, std::memory_order_release);
                }
            }
            // No shadow to read from: only reachable on the handle arm, where the base
            // arrives with the call, and only for a resource that queued a range before any
            // content-carrying call named one. The queue is already drained, so the next
            // full re-upload is what puts the store right.
            if (hostBase == nullptr) return;
            // Clamp against BOTH extents: the readback flush may run while the
            // frontend size and the backend store disagree (a pending respecify
            // resolves that later; bytes past either end have nowhere to land).
            const SizeT limit = std::min(frontendSize, resource.storageSize);
            const Bool mapUsable = !resource.immutableStorage && !MG_Config::Features.EsprytDisableInvalidateFlush &&
                                   g_GLESFuncs.glMapBufferRange && g_GLESFuncs.glUnmapBuffer;
            const Bool ringUsable = UploadRingUsableNow();
            if (g_GLESCapabilities.UseComputeCopyForUnmappedLargeBuffers && resource.immutableStorage &&
                !resource.persistentMapped && resource.storageSize >= BufferObject::LargeBufferAdoptBytes &&
                ringUsable && UploadArenaRanges(resource, hostBase, limit, ranges))
                return;
            for (const auto& range : ranges) {
                const SizeT end = std::min(range.end, limit);
                const SizeT start = std::min(range.start, end);
                const SizeT size = end - start;
                if (size == 0) continue;
                // The invalidating map's fast path is SHAPE-dependent on this Mali
                // driver: a whole-buffer invalidation renames the store outright,
                // and a large range gets fresh pages - but a small unaligned range
                // of a busy store makes the map WAIT (osup_sync_object_wait, ~9%
                // of a Minecraft 26.3 replay). So: whole buffer -> orphan-map;
                // large range -> range-invalidating map; small range -> the staged
                // ring copy, whose worst case (a whole-destination ghost) is only
                // ever the small destination itself.
                //
                // The map covers EXACTLY the queued range: only those bytes are the
                // shadow's to rewrite. Widening to page bounds looked free and was
                // not - the widened bytes clobbered GPU-written data (an SSBO
                // counter beside the app's SubData) with the stale shadow.
                // The extent the bytes behind `hostBase` are actually good for, clamped
                // to the store. With the default it IS [start, end), so the refusal below
                // cannot fire and the ladder is unchanged; with a real SEG_STAGE snapshot
                // it is the snapshot's window and a disagreement drops this range to the
                // staging ring instead of letting a widened INVALIDATE_RANGE declare bytes
                // dead that nothing is about to rewrite.
                const SizeT coveredFrom = hostBaseFrom > start ? hostBaseFrom : start;
                const SizeT coveredTo = hostBaseTo < end ? hostBaseTo : end;
                // Read per range, like the pull arm: a ring copy staged for an earlier range of
                // this same drain puts every later partial range of the store behind it
                // (InvalidateFlushAccessFor's queued-copy rule, dev f973008c).
                const Bool ringCopyInFlight = resource.ringCopyRetireSerial > DirectGLES::CompletedFrameSerial();
                const GLbitfield access = mapUsable
                                              ? InvalidateFlushAccessFor(start, end, coveredFrom, coveredTo, limit,
                                                                         resource.storageSize, ringCopyInFlight)
                                              : 0u;
                if (access != 0) {
                    BindBufferId(TempBufferTarget, resource.id);
                    void* dst =
                        g_GLESFuncs.glMapBufferRange(TempBufferTarget, (GLintptr)start, (GLsizeiptr)size, access);
                    if (dst) {
                        Memcpy(dst, hostBase + start, size);
                        g_GLESFuncs.glUnmapBuffer(TempBufferTarget);
                        continue;
                    }
                }
                SizeT ringOffset = 0;
                if (ringUsable && size <= kUploadRingMaxBytes && RingAllocate(UploadRing(), size, ringOffset)) {
                    Memcpy(UploadRing().store.mappedPtr + ringOffset, hostBase + start, size);
                    BindBufferId(GL_COPY_READ_BUFFER, UploadRing().store.id);
                    BindBufferId(GL_COPY_WRITE_BUFFER, resource.id);
                    g_GLESFuncs.glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, (GLintptr)ringOffset,
                                                    (GLintptr)start, (GLsizeiptr)size);
                    // Commands recorded now retire with the fence the next Present inserts.
                    resource.ringCopyRetireSerial = DirectGLES::CurrentFrameSerial() + 1;
                } else {
                    UploadRangeFrom(resource, hostBase, start, end);
                }
            }
        }

        namespace {

            // P15: the small-store write rename (WholeStoreRenameApplies, Managers.h), applied to the
            // queue BEFORE the drain takes it. The ladder above is pinned and is not touched: it is
            // handed one whole-store range, which its own tier 1 already answers with the
            // whole-buffer orphan-map. Draw path only - the readback drains keep their exact ranges.
            void RenameSmallStoreForDrain(GLESBufferResource& resource, const BufferObject& buffer,
                                          const Uint8* hostBase, SizeT frontendSize) {
                const SizeT store = resource.storageSize;
                const Bool mapUsable = !MG_Config::Features.EsprytDisableInvalidateFlush &&
                                       g_GLESFuncs.glMapBufferRange && g_GLESFuncs.glUnmapBuffer;
                const Bool foreignBytes =
                    buffer.HasOutstandingGpuWrite() || resource.persistentMapped || resource.immutableStorage;
                // The size gate first, with the whole store as the queue: it answers every refusal
                // that does not depend on the queue before any lock is taken.
                if (!WholeStoreRenameApplies(store, frontendSize, store, hostBase != nullptr, foreignBytes, mapUsable))
                    return;
                const std::lock_guard<std::mutex> lock(resource.pendingMutex);
                if (resource.pendingRanges.empty() || !resource.pendingResidentWrites.empty()) return;
                SizeT queuedBytes = 0;
                for (const auto& range : resource.pendingRanges) {
                    const SizeT end = std::min(range.end, store);
                    queuedBytes += end - std::min(range.start, end);
                }
                if (!WholeStoreRenameApplies(store, frontendSize, queuedBytes, true, false, true)) return;
                resource.pendingRanges.clear();
                resource.pendingRanges.Add({0, store});
            }
        } // namespace

        // Land the app bytes queued for an ADOPTED store on the GPU timeline: staged
        // into the upload ring and delivered by glCopyBufferSubData. The destination
        // is the IMMUTABLE persistent store, which the driver can neither rename nor
        // ghost, so the copy is plain job ordering - after every in-flight reader,
        // before the next consumer - which is exactly glBufferSubData's contract.
        // (The in-place host write these bytes replaced tore the frames still
        // reading the old vertex data: one-frame wrong geometry during fast camera
        // movement.) Fallback: direct glBufferSubData - the adopted store carries
        // DYNAMIC_STORAGE, and immutability again forbids the whole-store ghost.
        //
        // It never read the frontend object (the bytes are on the resource's own queue and
        // the extent is the backend store's), so it takes none: the handle arm calls exactly
        // this function with exactly these semantics.
        void DrainResidentWritesNow(GLESBufferResource& resource) {
#ifdef TRACY_ENABLE
            ZoneScopedC(TRACY_ZONECOLOR_BACKEND);
#endif
            if (!resource.hasPendingWork.load(std::memory_order_acquire)) return;
            Vector<GLESBufferResource::PendingResidentWrite> writes;
            {
                const std::lock_guard<std::mutex> lock(resource.pendingMutex);
                if (resource.pendingResidentWrites.empty()) return;
                writes = std::move(resource.pendingResidentWrites);
                resource.pendingResidentWrites.clear();
                if (resource.persistentMapped && resource.persistentPtr != nullptr) {
                    resource.hasPendingWork.store(false, std::memory_order_release);
                }
            }
            const SizeT limit = resource.storageSize;
            const Bool ringUsable = UploadRingUsableNow();
            for (const auto& write : writes) {
                if (write.offset >= limit) continue;
                const SizeT size = std::min(write.bytes.size(), limit - write.offset);
                if (size == 0) continue;
                SizeT ringOffset = 0;
                if (ringUsable && size <= kUploadRingMaxBytes && RingAllocate(UploadRing(), size, ringOffset)) {
                    Memcpy(UploadRing().store.mappedPtr + ringOffset, write.bytes.data(), size);
                    BindBufferId(GL_COPY_READ_BUFFER, UploadRing().store.id);
                    BindBufferId(GL_COPY_WRITE_BUFFER, resource.id);
                    g_GLESFuncs.glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, (GLintptr)ringOffset,
                                                    (GLintptr)write.offset, (GLsizeiptr)size);
                } else {
                    BindBufferId(TempBufferTarget, resource.id);
                    g_GLESFuncs.glBufferSubData(TempBufferTarget, (GLintptr)write.offset, (GLsizeiptr)size,
                                                write.bytes.data());
                }
            }
        }

        namespace {
            // EXT_buffer_storage bit values (same numeric values as the desktop ARB
            // tokens); defined locally so this compiles regardless of which GLES headers
            // expose the EXT tokens.
            constexpr GLbitfield kMapPersistentBit = 0x0040;
            constexpr GLbitfield kMapCoherentBit = 0x0080;

            // The list is used only to revoke mappings and discard dead native names at EGL teardown.
            auto& LiveBuffers() {
                static auto* buffers = new std::unordered_set<GLESBufferResource*>();
                return *buffers;
            }

            TwinKey BufferOwner() {
                TwinKey key;
                CurrentTwinKey(&key);
                return key;
            }

            void RevokeMap(GLESBufferResource& resource) {
                if (resource.mapLifetime) {
                    resource.mapLifetime->store(false, std::memory_order_release);
                    resource.mapLifetime.reset();
                }
                resource.persistentMapped = false;
                resource.persistentPtr = nullptr;
            }

            void ResetStorage(GLESBufferResource& resource) {
                RevokeMap(resource);
                resource.id = 0;
                resource.storageSize = 0;
                resource.storageInitialized = false;
                resource.immutableStorage = false;
                resource.pendingRespecify = true;
                resource.pendingRanges.clear();
                resource.pendingResidentWrites.clear();
                resource.hasPendingWork.store(true, std::memory_order_release);
                NoteBufferMutation(resource);
            }

            void DeleteBufferId(GLESBufferResource& resource) {
                if (!resource.id) return;
                NoteBufferMutation(resource);
                DeleteRawBufferId(resource.id);
            }

            void DestroyBuffer(SharedPtr<BackendBufferResource> base) {
                auto& resource = static_cast<GLESBufferResource&>(*base);
                LiveBuffers().erase(&resource);
                RevokeMap(resource);
                NoteBufferMutation(resource);
                if (resource.contextGeneration != g_bufferContextGeneration || !resource.id) return;
                if (CanTouchGLNow() && resource.owner == BufferOwner()) {
                    if (IsPoolable(resource))
                        EnrollIntoPool(resource);
                    else
                        DeleteBufferId(resource);
                    return;
                }
                const std::lock_guard lock(g_deferredBufferReleasesMutex);
                g_deferredBufferReleases.push_back(std::move(base));
                g_hasDeferredBufferReleases.store(true, std::memory_order_release);
            }

            extern const MG_State::GLState::BufferBackendOps kBufferOps;

            GLESBufferResource& GetBufferResource(BufferObject& buffer) {
                if (auto* resource = FindBufferResource(&buffer)) return *resource;
                auto resource = MakeShared<GLESBufferResource>();
                auto* pointer = resource.get();
                pointer->owner = BufferOwner();
                pointer->contextGeneration = g_bufferContextGeneration;
                pointer->pendingRespecify = true;
                LiveBuffers().insert(pointer);
                buffer.AttachBackendResource(std::move(resource), kBufferOps.Destroy);
                return *pointer;
            }

            void NoteBufferMutation(GLESBufferResource& resource) {
                resource.lastMutatedFrame.store(DirectGLES::CurrentFrameSerial(), std::memory_order_release);
                resource.drawMutationSerial.fetch_add(1, std::memory_order_release);
                const auto roles = resource.drawRoleMask.load(std::memory_order_relaxed);
                if (roles & kBufferDrawRoleIndexedBatch)
                    resource.drawRoleMask.fetch_and(static_cast<Uint8>(~kBufferDrawRoleIndexedBatch),
                                                    std::memory_order_release);
                // Invalidate every prior memo once before keeping later stream writes local.
                BumpBufferMutationEpochForRoles(roles);
            }

            void BufferRespecify(BufferObject& buffer) {
                auto* resource = FindBufferResource(&buffer);
                const Bool contextCurrent = CanTouchGLNow();
                if (!resource && contextCurrent && UseUnmappedImmutableStorage(buffer.GetSize()))
                    resource = &GetBufferResource(buffer);
                if (!resource) return;
                RevokeMap(*resource);
                resource->pendingRanges.clear();
                resource->pendingResidentWrites.clear();
                resource->pendingRespecify = true;
                resource->hasPendingWork.store(true, std::memory_order_release);
                NoteBufferMutation(*resource);
                if (!contextCurrent || resource->owner != BufferOwner() ||
                    resource->contextGeneration != g_bufferContextGeneration)
                    return;
                if (buffer.GetSize() && (resource->id || UseUnmappedImmutableStorage(buffer.GetSize()))) {
                    RespecifyStorageNow(*resource, buffer);
                } else if (resource->immutableStorage) {
                    DeleteBufferId(*resource);
                    resource->immutableStorage = false;
                    resource->storageInitialized = false;
                }
            }

            void BufferSubData(BufferObject& buffer, SizeT offset, SizeT size) {
                auto* resource = FindBufferResource(&buffer);
                if (!resource || !size) return;
                NoteBufferMutation(*resource);
                if (resource->pendingRespecify) return;
                if (resource->persistentMapped) return;
                if (CanTouchGLNow() && resource->owner == BufferOwner() && resource->id &&
                    resource->contextGeneration == g_bufferContextGeneration && StorageMatches(*resource, buffer) &&
                    MG_Config::Features.EsprytDisableUploadRing) {
                    UploadRangeNow(*resource, buffer, offset, offset + size);
                    resource->syncedChangeSerial = buffer.GetChangeSerial();
                    return;
                }
                const std::lock_guard lock(resource->pendingMutex);
                resource->pendingRanges.Add({offset, offset + size});
                resource->hasPendingWork.store(true, std::memory_order_release);
            }

            Bool BufferResidentSubData(BufferObject& buffer, SizeT offset, DataPtr bytes) {
                auto* resource = FindBufferResource(&buffer);
                if (!resource || !resource->persistentMapped || resource->pendingRespecify ||
                    resource->contextGeneration != g_bufferContextGeneration || offset > resource->storageSize ||
                    bytes.size > resource->storageSize - offset)
                    return false;
                const std::lock_guard lock(resource->pendingMutex);
                auto& write = resource->pendingResidentWrites.emplace_back();
                write.offset = offset;
                const auto* start = static_cast<const Uint8*>(bytes.data);
                write.bytes.assign(start, start + bytes.size);
                resource->hasPendingWork.store(true, std::memory_order_release);
                NoteBufferMutation(*resource);
                return true;
            }

            void BufferFlushRange(BufferObject& buffer, Range1D range, Flags<BufferMappingAccessBit>) {
                BufferSubData(buffer, range.start, range.end - range.start);
            }

            Bool ReadbackResidentBatch(const Vector<BufferObject*>& buffers) {
                if (!g_GLESFuncs.glFinish) return false;
                for (auto* buffer : buffers) {
                    // EnsureBufferResource submits any pending subdata copies. All must
                    // precede the wait, including copies for the last map in the batch.
                    const auto* resource = EnsureBufferResource(buffer);
                    if (!resource || !resource->id || !resource->storageInitialized || !resource->persistentMapped ||
                        resource->storageSize < buffer->GetSize())
                        return false;
                }
                g_GLESFuncs.glFinish();
                return true;
            }

            Bool BufferReadback(BufferObject& buffer, SizeT offset, SizeT size) {
                auto* resource = EnsureBufferResource(&buffer);
                if (!resource || !resource->id || !resource->storageInitialized || !size ||
                    offset > resource->storageSize || size > resource->storageSize - offset)
                    return false;
                if (resource->persistentMapped) {
                    if (!g_GLESFuncs.glFinish) return false;
                    g_GLESFuncs.glFinish();
                    return true;
                }
                if (!g_GLESFuncs.glMapBufferRange || !g_GLESFuncs.glUnmapBuffer) return false;
                BindBufferId(TempBufferTarget, resource->id);
                const auto* mapped = static_cast<const Uint8*>(g_GLESFuncs.glMapBufferRange(
                    TempBufferTarget, static_cast<GLintptr>(offset), static_cast<GLsizeiptr>(size), GL_MAP_READ_BIT));
                if (!mapped) return false;
                Vector<Uint8> bytes(mapped, mapped + size);
                if (!g_GLESFuncs.glUnmapBuffer(TempBufferTarget)) return false;
                buffer.WritebackFromBackend({bytes.data(), size}, offset);
                resource->syncedChangeSerial = buffer.GetChangeSerial();
                return true;
            }

            void* BufferMapPersistent(BufferObject& buffer, SharedPtr<std::atomic<Bool>>& lifetime) {
                if (!CanTouchGLNow() || !g_GLESFuncs.glBufferStorageEXT || !g_GLESFuncs.glMapBufferRange ||
                    !g_GLESFuncs.glGenBuffers)
                    return nullptr;
                auto& resource = GetBufferResource(buffer);
                if (resource.owner != BufferOwner()) return nullptr;
                if (resource.contextGeneration != g_bufferContextGeneration) {
                    ResetStorage(resource);
                    resource.contextGeneration = g_bufferContextGeneration;
                }
                const SizeT size = buffer.GetSize();
                if (!size) return nullptr;
                // Resolve previous shader writes before using the shadow as the new store's seed.
                if (!buffer.SyncGpuWrites()) return nullptr;
                DeleteBufferId(resource);
                ResetStorage(resource);
                g_GLESFuncs.glGenBuffers(1, &resource.id);
                if (!resource.id) return nullptr;
                BindBufferId(TempBufferTarget, resource.id);
                constexpr GLbitfield mapFlags =
                    GL_MAP_READ_BIT | GL_MAP_WRITE_BIT | kMapPersistentBit | kMapCoherentBit;
                const Bool zeroSeed = buffer.HasDeferredZeroShadow();
                const auto* seed = !zeroSeed && buffer.HasDefinedContent() ? buffer.MappedData() : nullptr;
                g_GLESFuncs.glBufferStorageEXT(TempBufferTarget, static_cast<GLsizeiptr>(size), seed,
                                               mapFlags | kDynamicStorageBit);
                resource.immutableStorage = true;
                void* pointer =
                    g_GLESFuncs.glMapBufferRange(TempBufferTarget, 0, static_cast<GLsizeiptr>(size), mapFlags);
                if (!pointer) return nullptr;
                // Preserve the zero seed outside a partial mapping as well.
                if (zeroSeed) Memset(pointer, 0, size);
                resource.persistentPtr = pointer;
                resource.persistentMapped = true;
                resource.storageSize = size;
                resource.storageInitialized = true;
                resource.pendingRespecify = false;
                resource.hasPendingWork.store(false, std::memory_order_release);
                resource.syncedChangeSerial = buffer.GetChangeSerial();
                resource.mapLifetime = MakeShared<std::atomic<Bool>>(true);
                lifetime = resource.mapLifetime;
                NoteBufferMutation(resource);
                return pointer;
            }

            void BufferMapStateChanged(BufferObject& buffer) {
                if (auto* resource = FindBufferResource(&buffer)) NoteBufferMutation(*resource);
            }

            const MG_State::GLState::BufferBackendOps kBufferOps{
                .Respecify = BufferRespecify,
                .SubData = BufferSubData,
                .ResidentSubData = BufferResidentSubData,
                .FlushRange = BufferFlushRange,
                .Readback = BufferReadback,
                .MapPersistent = BufferMapPersistent,
                .Destroy = DestroyBuffer,
                .MapStateChanged = BufferMapStateChanged,
                .AllowLargePersistentAdoption = [] { return !g_GLESCapabilities.AvoidPersistentLargeBufferAdoption; },
                .ReadbackResidentBatch = ReadbackResidentBatch,
            };
        } // namespace

        Uint64 CurrentBufferMutationEpoch() {
            return g_bufferMutationEpoch.load(std::memory_order_acquire);
        }

        Uint64 CurrentVertexBufferMutationEpoch() {
            return g_vertexBufferMutationEpoch.load(std::memory_order_acquire);
        }

        Uint64 CurrentIndexBufferMutationEpoch() {
            return g_indexBufferMutationEpoch.load(std::memory_order_acquire);
        }

        Uint64 CurrentUniformBufferMutationEpoch() {
            return g_uniformBufferMutationEpoch.load(std::memory_order_acquire);
        }

        Uint64 CurrentIndexedBatchBufferMutationEpoch() {
            return g_indexedBatchBufferMutationEpoch.load(std::memory_order_acquire);
        }

        namespace {
            void BumpBufferMutationEpochForRoles(Uint8 roles) {
                if (roles & kBufferDrawRoleVertex) {
                    g_vertexBufferMutationEpoch.fetch_add(1, std::memory_order_release);
                }
                if (roles & kBufferDrawRoleIndex) {
                    g_indexBufferMutationEpoch.fetch_add(1, std::memory_order_release);
                }
                if (roles & kBufferDrawRoleUniform) {
                    g_uniformBufferMutationEpoch.fetch_add(1, std::memory_order_release);
                }
                if (roles & kBufferDrawRoleIndexedBatch) {
                    g_indexedBatchBufferMutationEpoch.fetch_add(1, std::memory_order_release);
                }
                g_bufferMutationEpoch.fetch_add(1, std::memory_order_release);
            }
        } // namespace

        void BumpBufferMutationEpoch() {
            BumpBufferMutationEpochForRoles(kBufferDrawRoleAll & ~kBufferDrawRoleIndexedBatch);
        }

        GLESBufferResource* FindBufferResource(const BufferObject* buffer) {
            return buffer ? static_cast<GLESBufferResource*>(buffer->GetBackendResource().get()) : nullptr;
        }

        Uint CurrentBufferContextGeneration() {
            return g_bufferContextGeneration;
        }
        Uint64 g_bufferBackendIdGeneration = 0;

        // The local framebuffer and renderbuffer state publisher still uses this
        // registration to detect the DirectGLES consumer.

        void RegisterBufferBackendOps() {
            MG_State::GLState::SetBufferBackendOps(&kBufferOps);
        }

        void UnregisterBufferBackendOps() {
            MG_State::GLState::SetBufferBackendOps(nullptr);
            BumpBufferMutationEpoch();
        }

        void OnShareGroupDestroyed(Uint64 session, Uint64 group) {
            const TwinKey dying{session, group};
            for (auto* resource : LiveBuffers()) {
                if (resource->owner == dying) ResetStorage(*resource);
            }
            {
                const std::lock_guard lock(g_deferredBufferReleasesMutex);
                std::erase_if(g_deferredBufferReleases, [&](const auto& base) {
                    return static_cast<const GLESBufferResource&>(*base).owner == dying;
                });
                g_hasDeferredBufferReleases.store(!g_deferredBufferReleases.empty(), std::memory_order_release);
            }
            {
                const std::lock_guard lock(g_poolMutex);
                for (auto& [size, bucket] : g_bufferPool) {
                    std::erase_if(bucket, [&](const auto& entry) {
                        if (entry.owner != dying) return false;
                        g_pooledBytes -= entry.size;
                        return true;
                    });
                }
            }
            BumpBufferMutationEpoch();
        }

        void RevokeResidentBuffersForCurrentSession() {
            const auto owner = BufferOwner();
            for (auto* resource : LiveBuffers()) {
                if (resource->owner != owner || !resource->persistentMapped) continue;
                RevokeMap(*resource);
                resource->pendingRespecify = true;
                resource->hasPendingWork.store(true, std::memory_order_release);
                NoteBufferMutation(*resource);
            }
            BumpBufferMutationEpoch();
        }

        void OnBackendContextDestroyed() {
            UnregisterBufferBackendOps();
            ++g_bufferContextGeneration;
            for (auto* resource : LiveBuffers())
                ResetStorage(*resource);
            {
                const std::lock_guard lock(g_deferredBufferReleasesMutex);
                g_deferredBufferReleases.clear();
                g_hasDeferredBufferReleases.store(false, std::memory_order_release);
            }
            ClearBufferPool();
            InvalidateArrayBufferBindingCache();
            InvalidateIndexedBufferBindingCache();
            InvalidatePixelBufferBindingCaches();
            ResetRingForNewContext(UboRing());
            ResetRingForNewContext(UnpackRing());
        }

        void ProcessDeferredBufferReleases() {
            if (!g_hasDeferredBufferReleases.load(std::memory_order_acquire) || !CanTouchGLNow()) return;
            const auto owner = BufferOwner();
            const std::lock_guard lock(g_deferredBufferReleasesMutex);
            std::erase_if(g_deferredBufferReleases, [&](const auto& base) {
                auto& resource = static_cast<GLESBufferResource&>(*base);
                if (resource.contextGeneration != g_bufferContextGeneration) return true;
                if (resource.owner != owner) return false;
                if (IsPoolable(resource))
                    EnrollIntoPool(resource);
                else
                    DeleteBufferId(resource);
                return true;
            });
            g_hasDeferredBufferReleases.store(!g_deferredBufferReleases.empty(), std::memory_order_release);
        }

        Bool IsBufferDrawClean(const BufferObject* buffer, const GLESBufferResource* resource) {
            if (!buffer || !resource || !resource->id || resource->contextGeneration != g_bufferContextGeneration ||
                resource->hasPendingWork.load(std::memory_order_acquire))
                return false;
            if (resource->persistentMapped) return buffer->IsBackendPersistentMapped();
            return !buffer->HasLiveHostWrites() && resource->storageSize == buffer->GetSize() &&
                   resource->syncedChangeSerial.load(std::memory_order_acquire) == buffer->GetChangeSerial();
        }

        Bool SyncIndexedUniformBuffer(const BufferObject& buffer, GLESBufferResource& resource) {
            if (!resource.id || resource.contextGeneration != g_bufferContextGeneration ||
                !StorageMatches(resource, buffer))
                return false;
            if (resource.persistentMapped) {
                if (!buffer.IsBackendPersistentMapped()) return false;
                DrainResidentWritesNow(resource);
                return IsBufferDrawClean(&buffer, &resource);
            }
            // PushDrawConsumers has published writes from emulated coherent maps.
            // Drain those ranges in place so the indexed binding keeps its buffer ID.
            if (buffer.HasLiveHostWrites() && !buffer.HasLostMapping() && !resource.immutableStorage) {
                if (const auto* bytes = buffer.MappedData(); bytes && !resource.pendingRanges.empty()) {
                    RenameSmallStoreForDrain(resource, buffer, bytes, buffer.GetSize());
                    FlushPendingRangesFrom(resource, bytes, buffer.GetSize());
                    resource.syncedChangeSerial = buffer.GetChangeSerial();
                }
                return !resource.hasPendingWork.load(std::memory_order_acquire) &&
                       resource.syncedChangeSerial == buffer.GetChangeSerial();
            }
            return IsBufferDrawClean(&buffer, &resource);
        }

        GLESBufferResource* EnsureBufferResource(BufferObject* buffer) {
            if (!buffer || !CanTouchGLNow()) return nullptr;
            auto& resource = GetBufferResource(*buffer);
            if (resource.owner != BufferOwner()) return nullptr;
            if (resource.contextGeneration != g_bufferContextGeneration) {
                ResetStorage(resource);
                resource.contextGeneration = g_bufferContextGeneration;
            }
            if (resource.persistentMapped) {
                if (buffer->IsBackendPersistentMapped()) {
                    DrainResidentWritesNow(resource);
                    return &resource;
                }
                RevokeMap(resource);
                resource.pendingRespecify = true;
                resource.hasPendingWork.store(true, std::memory_order_release);
            }

            const SizeT size = buffer->GetSize();
            const auto* bytes = buffer->MappedData();
            if (!resource.id) {
                if (size && size <= kMaxPoolableBufferBytes && bytes && buffer->HasDefinedContent())
                    resource.id = AcquireFromPool(size);
                if (resource.id) {
                    BindBufferId(TempBufferTarget, resource.id);
                    g_GLESFuncs.glBufferSubData(TempBufferTarget, 0, static_cast<GLsizeiptr>(size), bytes);
                    resource.storageSize = size;
                    resource.storageInitialized = true;
                    resource.pendingRespecify = false;
                    resource.pendingRanges.clear();
                    resource.hasPendingWork.store(false, std::memory_order_release);
                    resource.syncedChangeSerial = buffer->GetChangeSerial();
                } else if (!size) {
                    g_GLESFuncs.glGenBuffers(1, &resource.id);
                    if (!resource.id) return nullptr;
                }
            }
            if (!size && !resource.immutableStorage) return &resource;

            if (!StorageMatches(resource, *buffer)) {
                RespecifyStorageNow(resource, *buffer);
            } else if (!resource.pendingRanges.empty()) {
                RenameSmallStoreForDrain(resource, *buffer, bytes, size);
                FlushPendingRangesFrom(resource, bytes, size);
                resource.syncedChangeSerial = buffer->GetChangeSerial();
            } else if (resource.syncedChangeSerial != buffer->GetChangeSerial()) {
                RespecifyStorageNow(resource, *buffer);
            }
            return resource.id ? &resource : nullptr;
        }

        const Uint8* ReadBufferBytes(BufferObject* buffer) {
            return buffer && buffer->SyncGpuWrites() ? buffer->MappedData() : nullptr;
        }

        void BindBufferId(GLenum target, Uint id) {
#ifdef TRACY_ENABLE
            ZoneScopedC(TRACY_ZONECOLOR_BACKEND);
#endif
            if (target == GL_ARRAY_BUFFER) {
                if (g_boundArrayBufferKnown && g_boundArrayBufferId == id) {
                    return;
                }
                g_boundArrayBufferId = id;
                g_boundArrayBufferKnown = true;
            }
            g_GLESFuncs.glBindBuffer(target, id);
            if (target == GL_SHADER_STORAGE_BUFFER) g_genericSSBOBinding = id;
        }

        void InvalidateArrayBufferBindingCache() {
            g_boundArrayBufferId = 0;
            g_boundArrayBufferKnown = false;
        }

        void BindPixelPackBufferId(Uint id) {
            if (g_boundPixelPackBufferKnown && g_boundPixelPackBufferId == id) {
                return;
            }
            g_GLESFuncs.glBindBuffer(GL_PIXEL_PACK_BUFFER, id);
            g_boundPixelPackBufferId = id;
            g_boundPixelPackBufferKnown = true;
        }

        void BindPixelUnpackBufferId(Uint id) {
            if (g_boundPixelUnpackBufferKnown && g_boundPixelUnpackBufferId == id) {
                return;
            }
            g_GLESFuncs.glBindBuffer(GL_PIXEL_UNPACK_BUFFER, id);
            g_boundPixelUnpackBufferId = id;
            g_boundPixelUnpackBufferKnown = true;
        }

        void InvalidatePixelBufferBindingCaches() {
            g_boundPixelPackBufferId = 0;
            g_boundPixelPackBufferKnown = false;
            g_boundPixelUnpackBufferId = 0;
            g_boundPixelUnpackBufferKnown = false;
        }

        namespace {
            void NoteBufferIdDeleted(Uint id) {
                if (g_boundArrayBufferKnown && g_boundArrayBufferId == id) {
                    InvalidateArrayBufferBindingCache();
                }
                ScrubBufferBindingShadowsForId(id);
            }
        } // namespace

        void DeleteRawBufferId(Uint& id) {
            if (!id) return;
            NoteBufferIdDeleted(id);
            ++g_bufferBackendIdGeneration;
            g_GLESFuncs.glDeleteBuffers(1, &id);
            id = 0;
        }

        namespace {
            // Shadow of the GL indexed buffer bindings so redundant glBindBufferBase/Range
            // (same index + id + range) are skipped. isBase distinguishes a whole-buffer
            // base bind from a sub-range bind. Fresh/reset context: every point is base(0)
            // == unbound, which matches the GL default.
            struct IndexedBufferBinding {
                Uint id = 0;
                GLintptr offset = 0;
                GLsizeiptr size = 0;
                Bool isBase = true;
                // False when the driver's binding at this point is no longer described by the
                // fields above and the next bind must be issued whatever it asks for. Set by
                // InvalidateIndexedBufferBindingShadowsForId after a store was re-specified at
                // a new size: the id is still bound, so the entry must NOT be scrubbed to
                // base(0) (a later bind of 0 would then be false-skipped) - only distrusted.
                Bool known = true;
            };
            constexpr SizeT kMaxIndexedBufferBindings = 64;
            IndexedBufferBinding g_indexedUBOBindings[kMaxIndexedBufferBindings];
            IndexedBufferBinding g_indexedSSBOBindings[kMaxIndexedBufferBindings];
            // Transform feedback gets a shadow for a reason the other two do not have: the
            // capture points are synced from the application's TOUCHED high-water mark, which
            // deqp/glcts permanently raises to GL_MAX_TRANSFORM_FEEDBACK_SEPARATE_ATTRIBS by
            // clearing every point after each test case. Without a shadow every capture that
            // uses fewer points than that (i.e. every INTERLEAVED_ATTRIBS capture) re-issued a
            // redundant glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, i, 0) for the unused
            // tail immediately before glBeginTransformFeedback - calls a plain GL application
            // never makes there, and the only thing MobileGL does differently from one.
            //
            // Unlike the UBO/SSBO points these are NOT context state: they belong to the bound
            // transform feedback OBJECT, so XfbImpl::BindTransformFeedback drops the whole
            // shadow to unknown on every object switch (InvalidateTransformFeedbackBindingShadows).
            IndexedBufferBinding g_indexedXFBBindings[kMaxIndexedBufferBindings];
            IndexedBufferBinding* IndexedBindingShadow(GLenum glTarget, Uint index) {
                if (index >= kMaxIndexedBufferBindings) return nullptr; // out of range: never cache
                if (glTarget == GL_UNIFORM_BUFFER) return &g_indexedUBOBindings[index];
                if (glTarget == GL_SHADER_STORAGE_BUFFER) return &g_indexedSSBOBindings[index];
                if (glTarget == GL_TRANSFORM_FEEDBACK_BUFFER) return &g_indexedXFBBindings[index];
                return nullptr;
            }

            // glDeleteBuffers resets the deleted buffer's bindings (indexed and
            // pixel pack/unpack ones included) to 0 in the current context; mirror
            // that in the shadows, or a later buffer recycling the same name with a
            // matching shadow entry would false-skip its rebind. Default
            // IndexedBufferBinding{} == base(0) == the post-delete GL state.
            void ScrubBufferBindingShadowsForId(Uint id) {
                if (g_genericSSBOBinding == id) g_genericSSBOBinding = 0;
                if (id == 0) return;
                for (auto& binding : g_indexedUBOBindings) {
                    if (binding.id == id) binding = {};
                }
                for (auto& binding : g_indexedSSBOBindings) {
                    if (binding.id == id) binding = {};
                }
                for (auto& binding : g_indexedXFBBindings) {
                    if (binding.id == id) binding = {};
                }
                if (g_boundPixelPackBufferKnown && g_boundPixelPackBufferId == id) {
                    g_boundPixelPackBufferId = 0;
                }
                if (g_boundPixelUnpackBufferKnown && g_boundPixelUnpackBufferId == id) {
                    g_boundPixelUnpackBufferId = 0;
                }
            }

            void InvalidateIndexedBufferBindingShadowsForId(Uint id) {
                if (id == 0) return;
                for (auto& binding : g_indexedUBOBindings) {
                    if (binding.id == id) binding.known = false;
                }
                for (auto& binding : g_indexedSSBOBindings) {
                    if (binding.id == id) binding.known = false;
                }
                for (auto& binding : g_indexedXFBBindings) {
                    if (binding.id == id) binding.known = false;
                }
            }
        } // namespace

        // The capture points belong to the bound transform feedback object, so a bind (or a
        // delete, which reverts to the default object) replaces all of them at once with
        // state this shadow has never seen. Distrust rather than scrub: the driver's bindings
        // are whatever the newly bound object holds, which is NOT necessarily base(0), and
        // scrubbing would let a later bind of 0 be false-skipped.
        void InvalidateTransformFeedbackBindingShadows() {
            for (auto& binding : g_indexedXFBBindings)
                binding.known = false;
        }

        namespace {
            GLuint ResolveArenaCopyProgram() {
                auto& tuple = ActiveNativeContext();
                if (tuple.Serial != CurrentNativeContextSerial() || !tuple.Serial) return 0;
                if (tuple.ArenaCopyProgramGeneration == g_bufferContextGeneration) return tuple.ArenaCopyProgram;
                tuple.ArenaCopyProgramGeneration = g_bufferContextGeneration;

                const GLuint shader = g_GLESFuncs.glCreateShader(GL_COMPUTE_SHADER);
                if (!shader) return 0;
                const char* source = BambooMGL_Util::ArenaCopy::kArenaCopyShader;
                g_GLESFuncs.glShaderSource(shader, 1, &source, nullptr);
                g_GLESFuncs.glCompileShader(shader);
                GLint compiled = 0;
                g_GLESFuncs.glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
                const GLuint program = compiled ? g_GLESFuncs.glCreateProgram() : 0;
                if (program) {
                    g_GLESFuncs.glAttachShader(program, shader);
                    g_GLESFuncs.glLinkProgram(program);
                }
                g_GLESFuncs.glDeleteShader(shader);
                GLint linked = 0;
                if (program) g_GLESFuncs.glGetProgramiv(program, GL_LINK_STATUS, &linked);
                if (!linked) {
                    if (program) g_GLESFuncs.glDeleteProgram(program);
                    MGLOG_W("DirectGLES: could not link the arena copy program");
                    return 0;
                }
                tuple.ArenaCopyProgram = program;
                return program;
            }

            struct ArenaCopyBatch {
                const GLuint program;
                const Uint oldProgram = PrgramImpl::g_lastUsedBackendProgramId;
                const Uint oldGeneric = g_genericSSBOBinding;
                const std::array<IndexedBufferBinding, 2> oldBindings{g_indexedSSBOBindings[0],
                                                                      g_indexedSSBOBindings[1]};
                Bool active = false;

                ~ArenaCopyBatch() { End(); }

                void Begin() {
                    if (active) return;
                    // An SSBO write must wait for reads submitted before the batch, including
                    // vertex pulls from the same store in an earlier draw.
                    g_GLESFuncs.glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
                    g_GLESFuncs.glUseProgram(program);
                    PrgramImpl::g_lastUsedBackendProgramId = program;
                    active = true;
                }

                void End() {
                    if (!active) return;
                    g_GLESFuncs.glMemoryBarrier(BambooMGL_Util::ArenaCopy::kArenaCopyBarrier);
                    for (GLuint slot = 0; slot < oldBindings.size(); ++slot) {
                        const auto& binding = oldBindings[slot];
                        if (binding.known && !binding.isBase)
                            BindBufferRangeCached(GL_SHADER_STORAGE_BUFFER, slot, binding.id, binding.offset,
                                                  binding.size);
                        else
                            BindBufferBaseCached(GL_SHADER_STORAGE_BUFFER, slot, binding.known ? binding.id : 0);
                        g_indexedSSBOBindings[slot].known = binding.known;
                    }
                    if (g_genericSSBOBinding != oldGeneric) BindBufferId(GL_SHADER_STORAGE_BUFFER, oldGeneric);
                    g_GLESFuncs.glUseProgram(oldProgram);
                    PrgramImpl::g_lastUsedBackendProgramId = oldProgram;
                    active = false;
                }
            };

            struct ArenaSlice {
                SizeT start, end;
                SizeT Prefix() const { return start % 4; }
                SizeT Words() const { return (Prefix() + end - start + 3) / 4; }
            };

            Bool StageArenaSlice(ArenaCopyBatch& copy, PersistentRing& ring, GLESBufferResource& resource,
                                 const Uint8* bytes, ArenaSlice slice, SizeT alignment) {
                const SizeT prefix = slice.Prefix();
                const SizeT words = slice.Words();
                const SizeT paddedSize = words * 4;
                SizeT src = 0;
                if (!RingAllocate(ring, paddedSize, src)) return false;
                auto* staging = ring.store.mappedPtr + src;
                const SizeT size = slice.end - slice.start;
                if (prefix) std::memset(staging, 0, prefix);
                std::memcpy(staging + prefix, bytes + slice.start, size);
                const SizeT suffix = paddedSize - prefix - size;
                if (suffix) std::memset(staging + prefix + size, 0, suffix);

                const SizeT dst = slice.start - prefix;
                const SizeT srcLead = src % alignment, dstLead = dst % alignment;
                copy.Begin();
                BindBufferRangeCached(GL_SHADER_STORAGE_BUFFER, 0, ring.store.id, src - srcLead, srcLead + paddedSize);
                BindBufferRangeCached(GL_SHADER_STORAGE_BUFFER, 1, resource.id, dst - dstLead, dstLead + paddedSize);
                g_GLESFuncs.glUniform4ui(0, srcLead / 4, dstLead / 4, words, ~0u << (prefix * 8));
                g_GLESFuncs.glUniform1ui(1, ~0u >> (suffix * 8));
                g_GLESFuncs.glDispatchCompute((words + 63) / 64, 1, 1);
                resource.ringCopyRetireSerial = DirectGLES::CurrentFrameSerial() + 1;
                return true;
            }

            Bool UploadArenaRanges(GLESBufferResource& resource, const Uint8* bytes, SizeT limit,
                                   const VecRange1D& ranges) {
                if (MG_State::pGLContext && MG_State::pGLContext->IsTransformFeedbackActive()) return false;
                const auto& caps = g_GLESCapabilities;
                const SizeT alignment = static_cast<SizeT>(std::max(16, caps.ShaderStorageBufferOffsetAlignment));
                if (caps.ComputeArenaCopyMaxBlockBytes <= alignment || caps.MaxComputeWorkGroupCount[0] <= 0)
                    return false;
                const Uint64 maxWords = static_cast<Uint64>(caps.MaxComputeWorkGroupCount[0]) * 64;
                const SizeT maxBytes = std::min<Uint64>({kUploadRingMaxBytes, maxWords * Uint64{4},
                                                         caps.ComputeArenaCopyMaxBlockBytes - alignment}) &
                                       ~SizeT{3};
                if (maxBytes < 4) return false;
                const GLuint program = ResolveArenaCopyProgram();
                if (!program) return false;

                ArenaCopyBatch copy{program};
                auto& ring = UploadRing();
                const SizeT wordLimit = std::min(limit, resource.storageSize & ~SizeT{3});
                for (const auto& range : ranges) {
                    const SizeT end = std::min(range.end, limit);
                    SizeT start = std::min(range.start, end);
                    const SizeT computeEnd = std::min(end, wordLimit);
                    while (start < computeEnd) {
                        const SizeT next = start + std::min(computeEnd - start, maxBytes - start % 4);
                        if (!StageArenaSlice(copy, ring, resource, bytes, {start, next}, alignment)) {
                            copy.End();
                            UploadRangeFrom(resource, bytes, start, next);
                        }
                        start = next;
                    }
                    if (start != end) {
                        // A physical tail shorter than a word cannot be an SSBO uint.
                        copy.End();
                        SizeT offset = 0;
                        if (RingAllocate(ring, end - start, offset)) {
                            std::memcpy(ring.store.mappedPtr + offset, bytes + start, end - start);
                            BindBufferId(GL_COPY_READ_BUFFER, ring.store.id);
                            BindBufferId(GL_COPY_WRITE_BUFFER, resource.id);
                            g_GLESFuncs.glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, offset, start,
                                                            end - start);
                            resource.ringCopyRetireSerial = DirectGLES::CurrentFrameSerial() + 1;
                        } else {
                            UploadRangeFrom(resource, bytes, start, end);
                        }
                    }
                }
                return true;
            }
        } // namespace

        void BindBufferBaseCached(GLenum glTarget, Uint index, Uint id) {
            auto* s = IndexedBindingShadow(glTarget, index);
            if (s && s->known && s->isBase && s->id == id) return;
            g_GLESFuncs.glBindBufferBase(glTarget, index, id);
            if (glTarget == GL_SHADER_STORAGE_BUFFER) g_genericSSBOBinding = id;
            if (s) *s = {id, 0, 0, true, true};
        }

        void BindBufferRangeCached(GLenum glTarget, Uint index, Uint id, GLintptr offset, GLsizeiptr size) {
            auto* s = IndexedBindingShadow(glTarget, index);
            if (s && s->known && !s->isBase && s->id == id && s->offset == offset && s->size == size) return;
            g_GLESFuncs.glBindBufferRange(glTarget, index, id, offset, size);
            if (glTarget == GL_SHADER_STORAGE_BUFFER) g_genericSSBOBinding = id;
            if (s) *s = {id, offset, size, false, true};
        }

        void InvalidateIndexedBufferBindingCache() {
            g_genericSSBOBinding = 0;
            for (auto& b : g_indexedUBOBindings)
                b = {};
            for (auto& b : g_indexedSSBOBindings)
                b = {};
            for (auto& b : g_indexedXFBBindings)
                b = {};
        }

        void TrimBufferPool() {
            const std::lock_guard<std::mutex> lock(g_poolMutex);
            if (g_pooledBytes <= kMaxPoolBytes) return;
            const auto owner = BufferOwner();
            // Evict only names owned by the current share group.
            while (g_pooledBytes > kMaxPoolBytes) {
                SizeT oldestKey = 0, oldestIdx = 0;
                Uint64 oldestSerial = ~Uint64{0};
                Bool found = false;
                for (auto& kv : g_bufferPool) {
                    for (SizeT i = 0; i < kv.second.size(); ++i) {
                        if (kv.second[i].owner == owner && kv.second[i].retireSerial < oldestSerial) {
                            oldestSerial = kv.second[i].retireSerial;
                            oldestKey = kv.first;
                            oldestIdx = i;
                            found = true;
                        }
                    }
                }
                if (!found) break;
                auto& bucket = g_bufferPool[oldestKey];
                PooledBuffer& e = bucket[oldestIdx];
                if (e.contextGeneration == g_bufferContextGeneration) DeleteRawBufferId(e.id);
                g_pooledBytes -= e.size;
                bucket[oldestIdx] = bucket.back();
                bucket.pop_back();
            }
        }

        void ClearBufferPool() {
            const std::lock_guard<std::mutex> lock(g_poolMutex);
            // Ids belong to the dying context; drop without glDeleteBuffers (mirrors
            // the g_deferredBufferReleases.clear() discipline).
            g_bufferPool.clear();
            g_pooledBytes = 0;
        }

        // Ring growth retires live storage until its last GPU user completes.
        // An oversized request preserves the current store. Driver failure latches
        // creationFailed until the context is reset.
        Bool CreateRingStorage(PersistentRing& ring, SizeT minBytes) {
            SizeT newSize = ring.initialBytes;
            while (newSize < minBytes)
                newSize *= 2;
            if (newSize > ring.maxBytes) return false;

            if (ring.store.id != 0) {
                ring.retired.push_back(
                    {ring.store.id, ring.store.contextGeneration, DirectGLES::CurrentFrameSerial() + 1});
            }
            const Uint32 nextGeneration = ring.store.generation + 1;
            ring.store.id = 0;
            ring.store.mappedPtr = nullptr;

            Uint id = 0;
            g_GLESFuncs.glGenBuffers(1, &id);
            if (id != 0) {
                BindBufferId(TempBufferTarget, id);
                g_GLESFuncs.glBufferStorageEXT(TempBufferTarget, static_cast<GLsizeiptr>(newSize), nullptr,
                                               GL_MAP_WRITE_BIT | kMapPersistentBit | kMapCoherentBit);
                void* ptr = g_GLESFuncs.glMapBufferRange(TempBufferTarget, 0, static_cast<GLsizeiptr>(newSize),
                                                         GL_MAP_WRITE_BIT | kMapPersistentBit | kMapCoherentBit);
                if (!ptr) {
                    DeleteRawBufferId(id);
                } else {
                    ring.store.mappedPtr = static_cast<Uint8*>(ptr);
                }
            }
            if (id == 0) {
                MGLOG_E_ONCE("%s: persistent storage creation failed (%zu bytes); falling back to the "
                             "client-memory upload path.",
                             ring.label, newSize);
                ring.store.creationFailed = true;
                return false;
            }

            SizeT alignment = ring.fixedAlignment;
            if (alignment == 0) {
                const GLint capsAlignment = g_GLESCapabilities.UniformBufferOffsetAlignment;
                alignment = capsAlignment > 0 ? static_cast<SizeT>(capsAlignment) : 256;
            }
            ring.store.id = id;
            ring.store.size = newSize;
            ring.store.head = 0;
            ring.store.tail = 0;
            ring.store.generation = nextGeneration;
            ring.store.alignment = alignment;
            ring.frameMarks.clear();
            MGLOG_D("%s: %zu MiB persistent store ready (id %u, gen %u, align %zu).", ring.label,
                    newSize / (1024u * 1024u), id, nextGeneration, alignment);
            return true;
        }

        namespace {
            // Shared half of the availability gate (the per-ring kill switch sits in
            // the exported wrappers). Reclamation rides the Present fence watermark;
            // without working fences slots would never be provably GPU-idle (same rule
            // as IsPoolable).
            Bool RingAvailable(PersistentRing& ring) {
                if (!g_GLESFuncs.glBufferStorageEXT || !g_GLESFuncs.glMapBufferRange || !g_GLESFuncs.glGenBuffers ||
                    !g_GLESFuncs.glFenceSync || !g_GLESFuncs.glGetSynciv) {
                    return false;
                }
                if (!CanTouchGLNow()) return false;
                if (ring.store.contextGeneration != g_bufferContextGeneration) {
                    ResetRingForNewContext(ring);
                }
                return !ring.store.creationFailed;
            }

            // Division-based rounding fallback: the spec doesn't promise a power-of-two
            // alignment. Slot offsets stay multiples of the alignment because every
            // slot size is, and wrap padding restarts at ring offset 0.
            inline SizeT RingAlignUp(SizeT size, SizeT alignment) {
                if ((alignment & (alignment - 1)) == 0) {
                    return (size + alignment - 1) & ~(alignment - 1);
                }
                return (size + alignment - 1) / alignment * alignment;
            }
        } // namespace

        // Allocate within the mapped ring without GL calls or polling fences. A stale tail
        // accounts for extra bytes in flight, so it can only make this check more conservative.
        static Bool TryAllocateMappedRing(PersistentRing& ring, SizeT size, SizeT& outOffset) {
            if (size == 0) return false;
            auto& store = ring.store;
            if (store.id != 0 && store.contextGeneration == g_bufferContextGeneration) {
                const SizeT alignedSize = RingAlignUp(size, store.alignment);
                // Each ring starts at a power of two and grows by doubling.
                static_assert((kUboRingInitialBytes & (kUboRingInitialBytes - 1)) == 0,
                              "ring offset mask below requires power-of-two ring sizes");
                static_assert((kUnpackRingInitialBytes & (kUnpackRingInitialBytes - 1)) == 0,
                              "ring offset mask below requires power-of-two ring sizes");
                static_assert((kUploadRingInitialBytes & (kUploadRingInitialBytes - 1)) == 0,
                              "ring offset mask below requires power-of-two ring sizes");
                const SizeT offset = static_cast<SizeT>(store.head & (store.size - 1));
                if (offset + alignedSize <= store.size && store.head + alignedSize - store.tail <= store.size) {
                    store.head += alignedSize;
                    outOffset = offset;
                    return true;
                }
            }
            return false;
        }

        Bool RingAllocate(PersistentRing& ring, SizeT size, SizeT& outOffset) {
            return TryAllocateMappedRing(ring, size, outOffset) ||
                   (size != 0 && RingAllocateSlow(ring, size, outOffset));
        }

        Bool RingAllocateSlow(PersistentRing& ring, SizeT size, SizeT& outOffset) {
            if (!RingAvailable(ring)) return false;
            auto& store = ring.store;
            // Round against the allocated store's actual alignment.
            if (store.id == 0 && !CreateRingStorage(ring, RingAlignUp(size, store.alignment))) {
                return false;
            }
            const SizeT alignedSize = RingAlignUp(size, store.alignment);

            // Advance tail past every frame the GPU provably finished.
            const Uint64 completed = DirectGLES::CompletedFrameSerial();
            SizeT retiredMarks = 0;
            for (const auto& mark : ring.frameMarks) {
                if (mark.frameSerial > completed) break;
                if (mark.headAtPresent > store.tail) store.tail = mark.headAtPresent;
                ++retiredMarks;
            }
            if (retiredMarks > 0) {
                ring.frameMarks.erase(ring.frameMarks.begin(),
                                      ring.frameMarks.begin() + static_cast<std::ptrdiff_t>(retiredMarks));
            }

            // A slot may not straddle the ring end; pad the cursor to the boundary.
            SizeT offset = static_cast<SizeT>(store.head % store.size);
            if (offset + alignedSize > store.size) {
                store.head += store.size - offset;
                offset = 0;
            }

            if (store.head + alignedSize - store.tail > store.size) {
                // In-flight span would overrun live slots: grow instead of overwrite.
                if (CreateRingStorage(ring, std::max(store.size * 2, alignedSize))) {
                    offset = 0;
                } else if (store.creationFailed) {
                    return false; // store lost; callers fall back to their legacy path
                } else {
                    // At the size cap (>maxBytes in flight). First try to free room
                    // by waiting for the OLDEST in-flight frames to retire - a
                    // bounded wait that ends as soon as enough tail space exists,
                    // instead of draining the entire queue.
                    constexpr Uint64 kFrameWaitNs = 50ull * 1000 * 1000; // 50ms per frame
                    while (!ring.frameMarks.empty() && store.head + alignedSize - store.tail > store.size) {
                        const auto& oldest = ring.frameMarks.front();
                        if (!DirectGLES::WaitForFrameSerialCompleted(oldest.frameSerial, kFrameWaitNs)) {
                            break;
                        }
                        if (oldest.headAtPresent > store.tail) store.tail = oldest.headAtPresent;
                        ring.frameMarks.erase(ring.frameMarks.begin());
                    }
                    if (store.head + alignedSize - store.tail <= store.size) {
                        offset = static_cast<SizeT>(store.head % store.size);
                        if (offset + alignedSize > store.size) {
                            store.head += store.size - offset;
                            offset = 0;
                        }
                        store.head += alignedSize;
                        outOffset = offset;
                        return true;
                    }
                    // No usable fence covers the oldest frames: drain once rather than
                    // corrupt live slots.
                    if (g_GLESFuncs.glFinish) g_GLESFuncs.glFinish();
                    store.tail = store.head;
                    ring.frameMarks.clear();
                    // Same-frame slots written before the drain may now be recycled by
                    // the very next allocations; a generation bump keeps later draws
                    // from rebinding those cached offsets.
                    ++store.generation;
                    offset = static_cast<SizeT>(store.head % store.size);
                    if (offset + alignedSize > store.size) {
                        store.head += store.size - offset;
                        offset = 0;
                    }
                }
            }

            store.head += alignedSize;
            outOffset = offset;
            return true;
        }

        namespace {
            void DeleteOrphanRingBuffers() {
                const std::lock_guard<std::mutex> lock(g_orphanRingBuffersMutex);
                auto& orphans = OrphanRingBuffers();
                if (orphans.empty()) return;
                for (auto& orphan : orphans) {
                    // A buffer of a share group that is gone was reclaimed with it.
                    if (orphan.contextGeneration != g_bufferContextGeneration) continue;
                    DeleteRawBufferId(orphan.id);
                }
                orphans.clear();
            }

            // Present()-time upkeep shared by both rings.
            void RingOnPresent(PersistentRing& ring) {
                if (!CanTouchGLNow()) return;
                DeleteOrphanRingBuffers();

                // Delete grown-away stores the GPU is provably done with.
                const Uint64 completed = DirectGLES::CompletedFrameSerial();
                for (SizeT i = ring.retired.size(); i-- > 0;) {
                    RetiredRingStore& entry = ring.retired[i];
                    const Bool staleContext = entry.contextGeneration != g_bufferContextGeneration;
                    if (!staleContext && entry.retireSerial > completed) continue;
                    if (!staleContext) DeleteRawBufferId(entry.id);
                    ring.retired[i] = ring.retired.back();
                    ring.retired.pop_back();
                }

                auto& store = ring.store;
                if (store.id == 0 || store.contextGeneration != g_bufferContextGeneration) return;
                // Retire completed marks here too — RingAllocate is the main consumer,
                // but frames that used the ring for nothing would otherwise let the list
                // grow one entry per Present, unboundedly.
                SizeT retiredMarks = 0;
                for (const auto& mark : ring.frameMarks) {
                    if (mark.frameSerial > completed) break;
                    if (mark.headAtPresent > store.tail) store.tail = mark.headAtPresent;
                    ++retiredMarks;
                }
                if (retiredMarks > 0) {
                    ring.frameMarks.erase(ring.frameMarks.begin(),
                                          ring.frameMarks.begin() + static_cast<std::ptrdiff_t>(retiredMarks));
                }
                // Record this frame's high-water mark (Present just fenced the serial now
                // reported by CurrentFrameSerial()). A fence-less Present repeats the
                // serial; fold into the existing mark.
                const Uint64 serial = DirectGLES::CurrentFrameSerial();
                if (!ring.frameMarks.empty() && ring.frameMarks.back().frameSerial == serial) {
                    ring.frameMarks.back().headAtPresent = store.head;
                } else {
                    ring.frameMarks.push_back({serial, store.head});
                }
            }
        } // namespace

        Bool UboRingAvailable() {
            if (MG_Config::Features.EsprytDisableUboRing) return false;
            return RingAvailable(UboRing());
        }

        Bool UboRingAllocate(SizeT size, SizeT& outOffset) {
            return RingAllocate(UboRing(), size, outOffset);
        }

        static UboRingSlotState PrepareUboSlot(PersistentRing& ring, UboRingAllocation& slot, Uint32 contentVersion,
                                               Uint64 frameSerial, SizeT bindSize, void*& outWrite, Uint& outBufferId) {
            if (ring.store.id != 0 && slot.ringGeneration == ring.store.generation && slot.frameSerial == frameSerial &&
                slot.contentVersion == contentVersion) {
                outBufferId = ring.store.id;
                return UboRingSlotState::Reused;
            }
            SizeT offset = 0;
            if (!RingAllocate(ring, bindSize, offset)) return UboRingSlotState::Failed;
            // Read after the allocation: a grow mints a new store and generation.
            outWrite = static_cast<Uint8*>(ring.store.mappedPtr) + offset;
            slot = {contentVersion, ring.store.generation, frameSerial, offset};
            outBufferId = ring.store.id;
            return UboRingSlotState::Allocated;
        }

        UboRingSlotState UboRingPrepareSlot(UboRingAllocation& slot, Uint32 contentVersion, Uint64 frameSerial,
                                            SizeT bindSize, void*& outWrite, Uint& outBufferId) {
            if (MG_Config::Features.EsprytDisableUboRing) return UboRingSlotState::Unavailable;
            auto& ring = UboRing();
            if (!RingAvailable(ring)) return UboRingSlotState::Unavailable;
            return PrepareUboSlot(ring, slot, contentVersion, frameSerial, bindSize, outWrite, outBufferId);
        }

        PersistentRing* PrepareIndexedDrawUboRing() {
            if (MG_Config::Features.EsprytDisableUboRing) return nullptr;
            auto& ring = UboRing();
            return RingAvailable(ring) ? &ring : nullptr;
        }

        UboRingSlotState UboRingPrepareSlot(PersistentRing* ring, UboRingAllocation& slot, Uint32 contentVersion,
                                            Uint64 frameSerial, SizeT bindSize, void*& outWrite, Uint& outBufferId) {
            if (!ring) return UboRingSlotState::Unavailable;
            return PrepareUboSlot(*ring, slot, contentVersion, frameSerial, bindSize, outWrite, outBufferId);
        }

        void* UboRingMappedPtr() {
            return UboRing().store.mappedPtr;
        }
        Uint UboRingBufferId() {
            return UboRing().store.id;
        }
        Uint32 UboRingGeneration() {
            return UboRing().store.generation;
        }

        void UboRingOnPresent() {
            RingOnPresent(UboRing());
        }

        Bool UnpackRingAvailable() {
            if (MG_Config::Features.EsprytDisableUnpackRing ||
                g_GLESCapabilities.GLESRendererString.starts_with("Software WebRender"))
                return false;
            return RingAvailable(UnpackRing());
        }

        Bool UnpackRingAllocate(SizeT size, SizeT& outOffset) {
            // A request the ring could never satisfy even empty would otherwise walk
            // the whole grow/drain ladder before failing.
            if (size > kUnpackRingMaxBytes) return false;
            return RingAllocate(UnpackRing(), size, outOffset);
        }

        Bool TryAllocateMappedUnpackRing(SizeT size, SizeT& outOffset) {
            return size <= kUnpackRingMaxBytes && TryAllocateMappedRing(UnpackRing(), size, outOffset);
        }

        void* UnpackRingMappedPtr() {
            return UnpackRing().store.mappedPtr;
        }
        Uint UnpackRingBufferId() {
            return UnpackRing().store.id;
        }
        SizeT UnpackRingMaxBytes() {
            return kUnpackRingMaxBytes;
        }

        void UnpackRingOnPresent() {
            RingOnPresent(UnpackRing());
        }

        void UploadRingOnPresent() {
            RingOnPresent(UploadRing());
        }
    } // namespace BufferImpl
} // namespace MobileGL::MG_Backend::DirectGLES
