// MobileGL - MobileGL/MG_Backend/DirectGLES/ManagersBuffers.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "ManagersInternal.h"
#include <unordered_set>

namespace MobileGL::MG_Backend::DirectGLES {
    constexpr Bool PREFER_MAP_BUFFER_RANGE_FOR_BUFFER_SYNC = false;

    namespace BufferImpl {
        namespace {
            // GL_ARRAY_BUFFER redundant-bind cache (id 0 = unknown/none).
            Uint g_boundArrayBufferId = 0;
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

            void BumpBufferMutationEpochForRoles(Uint8 roles);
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
                if (bucket.size() >= kMaxEntriesPerBucket || g_pooledBytes + r.storageSize > kMaxPoolBytes) {
                    ScrubBufferBindingShadowsForId(r.id);
                    g_GLESFuncs.glDeleteBuffers(1, &r.id); // over budget: don't pool
                    r.id = 0;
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

            // P3a: ONE body per helper, parameterised on where its host bytes and its
            // extent come from, so the legacy arm and the handle arm of a push build share
            // the three-tier flush, the respecify and the range upload rather than owning a
            // copy each - a second copy of the tier ladder is exactly how a tier changes in
            // silence. The #else below is the PULL build, whose text must stay byte-identical
            // to the pre-P3a one (G1: the pull build gains no symbol and resizes none); it is
            // frozen by that gate and retires with the pull path at P13.
            // (Re)specify backend storage from the shadow copy: glBufferData.
            // The orphaning point - the ES driver performs the actual rename.
            // TODO(buffer-pool Phase 2): orphan-on-respecify is NOT yet implemented.
            // When the current id is BUSY (lastUseFrameSerial > CompletedFrameSerial())
            // && !persistentMapped && !noOrphan, express the orphan as an id-swap
            // (retire the busy id into the pool, bind a fresh/pooled id) instead of the
            // in-place glBufferData below, to avoid the driver's own rename/stall. Not
            // pursued yet: glBufferData/glBufferSubData currently sit below profiler
            // noise, so respecify is not a hot path in the profiled scenes.
            // The body both arms run. `size`, `usage`, `initialData` and `syncedSerial` are the
            // four things the legacy arm reads off the frontend object and the handle arm reads
            // off the applier's stored descriptor and the shadow base the call carried; nothing
            // else in here differs, so there is ONE glBufferData and one extent rule rather
            // than two that can drift apart.
            void RespecifyStorageWith(GLESBufferResource& resource, SizeT size, GLenum usage, const void* initialData,
                                      Uint64 syncedSerial) {
#ifdef TRACY_ENABLE
                ZoneScopedC(TRACY_ZONECOLOR_BACKEND);
#endif
                // Read BEFORE the fields below are overwritten: whether this respecify changes
                // the store's EXTENT is what decides if the indexed-binding shadow still
                // describes the driver.
                const Bool extentChanged = !resource.storageInitialized || resource.storageSize != size;
                BindBufferId(TempBufferTarget, resource.id);
                g_GLESFuncs.glBufferData(TempBufferTarget, (GLsizeiptr)size, initialData, usage);
                if (MG_Util::PipeStats::Enabled() && initialData != nullptr) {
                    // An ORPHANING respecify passes NULL and moves nothing, which is exactly
                    // why the test is on initialData rather than on size.
                    MG_Util::PipeStats::AddBytes(MG_Util::PipeStats::ByteClass::StageBuffer, static_cast<Uint64>(size));
                }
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
            const Bool mapUsable = !MG_Config::Features.EsprytDisableInvalidateFlush && g_GLESFuncs.glMapBufferRange &&
                                   g_GLESFuncs.glUnmapBuffer;
            const Bool ringUsable = UploadRingUsableNow();
            for (const auto& range : ranges) {
                const SizeT end = std::min(range.end, limit);
                const SizeT start = std::min(range.start, end);
                const SizeT size = end - start;
                if (size == 0) continue;
                if (MG_Util::PipeStats::Enabled()) {
                    // Counted once per queued range, before the three delivery shapes
                    // below diverge: all three move exactly these bytes, and it is the
                    // byte count - not the shape - that sizes SEG_STAGE.
                    MG_Util::PipeStats::AddBytes(MG_Util::PipeStats::ByteClass::StageBuffer, static_cast<Uint64>(size));
                }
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
            // THE TWO-ARM SHAPE, AND BOTH ARMS ARE HASHED FROM HERE ON (ID-15, which
            // supersedes ID-13's "FlushPendingRangesNow is defined exactly once, outside any
            // `#if`").
            //
            // This file has TWO three-tier drains, and exactly one of them is compiled into any
            // given build: `FlushPendingRangesFrom` above, inside `#if MOBILEGL_PIPE_PUSH`, is
            // what a PUSH build runs - both of its call sites, the legacy one and
            // Ops_H_Readback, reach it - and `FlushPendingRangesNow` inside the `#else` below,
            // byte-identical to 5cb826b0, is what a PULL build runs. A push build compiles no
            // FlushPendingRangesNow at all.
            //
            // NO FORWARDER HERE, which is what forced the two-arm shape: G5's extractor is
            // preprocessor-blind, so a `FlushPendingRangesNow` that forwarded onto the ladder
            // above would leave TWO definitions of that one name in the file and the gate would
            // exit 2 - a gate that cannot run - rather than compare anything. (The handle arm
            // cannot call FlushPendingRangesNow itself either: its signature takes a
            // BufferObject&, and having no frontend object to offer is the whole point of the
            // conversion.)
            //
            // WHAT ID-15 ADDS. The shape above is sound, but a gate keyed on the NAME
            // `FlushPendingRangesNow` alone would from here on protect only the text the
            // shipping build never compiles: a tier-threshold or map-access-bit edit made in
            // FlushPendingRangesFrom - the ladder that actually runs, and the one MC 26.3's p99
            // depends on - would satisfy both G1 (the pull text did not move) and G5 (the pull
            // name still hashes the same). So scripts/p3a_untouched_regions.sh hashes BOTH
            // names: eleven functions, the pull ladder compared against the P3a base ref and
            // this one against a sha pinned at 3e298c9a. Neither ladder may drift, and neither
            // may drift AWAY FROM THE OTHER without the gate saying so.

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
                if (MG_Util::PipeStats::Enabled()) {
                    MG_Util::PipeStats::AddBytes(MG_Util::PipeStats::ByteClass::StageBuffer, static_cast<Uint64>(size));
                }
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
            constexpr GLbitfield kDynamicStorageBit = 0x0100;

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
                resource.InvalidateNativeIndexedDraws();
            }

            void DeleteBufferId(GLESBufferResource& resource) {
                if (!resource.id) return;
                NoteBufferIdDeleted(resource.id);
                ++g_bufferBackendIdGeneration;
                g_GLESFuncs.glDeleteBuffers(1, &resource.id);
                resource.id = 0;
            }

            void DestroyBuffer(SharedPtr<BackendBufferResource> base) {
                auto& resource = static_cast<GLESBufferResource&>(*base);
                LiveBuffers().erase(&resource);
                RevokeMap(resource);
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
                resource.InvalidateNativeIndexedDraws();
                BumpBufferMutationEpochForRoles(resource.drawRoleMask.load(std::memory_order_relaxed));
            }

            void BufferRespecify(BufferObject& buffer) {
                auto* resource = FindBufferResource(&buffer);
                if (!resource) return;
                RevokeMap(*resource);
                resource->pendingRanges.clear();
                resource->pendingResidentWrites.clear();
                resource->pendingRespecify = true;
                resource->hasPendingWork.store(true, std::memory_order_release);
                NoteBufferMutation(*resource);
                if (!CanTouchGLNow() || resource->owner != BufferOwner() || !resource->id ||
                    resource->contextGeneration != g_bufferContextGeneration)
                    return;
                if (resource->immutableStorage) {
                    DeleteBufferId(*resource);
                    resource->immutableStorage = false;
                    resource->storageInitialized = false;
                }
                if (resource->id && buffer.GetSize()) RespecifyStorageNow(*resource, buffer);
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

            Bool BufferReadback(BufferObject& buffer, SizeT offset, SizeT size) {
                auto* resource = EnsureBufferResource(&buffer);
                if (!resource || !resource->id || !resource->storageInitialized || !size ||
                    offset > resource->storageSize || size > resource->storageSize - offset)
                    return false;
                if (resource->persistentMapped) {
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
                g_GLESFuncs.glBufferStorageEXT(TempBufferTarget, static_cast<GLsizeiptr>(size),
                                               buffer.HasDefinedContent() ? buffer.MappedData() : nullptr,
                                               mapFlags | kDynamicStorageBit);
                resource.immutableStorage = true;
                void* pointer =
                    g_GLESFuncs.glMapBufferRange(TempBufferTarget, 0, static_cast<GLsizeiptr>(size), mapFlags);
                if (!pointer) return nullptr;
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
            };
        } // namespace

        const Vector<TextureUploadTarget>& StagedUploadTargetsForPipeTarget(Uint8 pipeResourceTarget) {
            static const Vector<TextureUploadTarget> kUnknown{};
            static const Vector<TextureUploadTarget> kTex1D{TextureUploadTarget::Texture1D};
            static const Vector<TextureUploadTarget> kTex2D{TextureUploadTarget::Texture2D};
            static const Vector<TextureUploadTarget> kTex3D{TextureUploadTarget::Texture3D};
            static const Vector<TextureUploadTarget> kTex1DArray{TextureUploadTarget::Texture1DArray};
            static const Vector<TextureUploadTarget> kTex2DArray{TextureUploadTarget::Texture2DArray};
            static const Vector<TextureUploadTarget> kTexCube{
                TextureUploadTarget::CubeMapPositiveX, TextureUploadTarget::CubeMapNegativeX,
                TextureUploadTarget::CubeMapPositiveY, TextureUploadTarget::CubeMapNegativeY,
                TextureUploadTarget::CubeMapPositiveZ, TextureUploadTarget::CubeMapNegativeZ};
            static const Vector<TextureUploadTarget> kTexCubeArray{TextureUploadTarget::CubeMapArray};
            static const Vector<TextureUploadTarget> kTex2DMS{TextureUploadTarget::Texture2DMultisample};
            static const Vector<TextureUploadTarget> kTex2DMSArray{TextureUploadTarget::Texture2DMultisampleArray};
            static const Vector<TextureUploadTarget> kTexRect{TextureUploadTarget::TextureRectangle};
            static const Vector<TextureUploadTarget> kTexBuffer{TextureUploadTarget::TextureBuffer};
            switch (static_cast<MG_Pipe::MGPipeResourceTarget>(pipeResourceTarget)) {
            case MG_Pipe::MGPipeResourceTarget::Tex1D:
                return kTex1D;
            case MG_Pipe::MGPipeResourceTarget::Tex2D:
                return kTex2D;
            case MG_Pipe::MGPipeResourceTarget::Tex3D:
                return kTex3D;
            case MG_Pipe::MGPipeResourceTarget::Tex1DArray:
                return kTex1DArray;
            case MG_Pipe::MGPipeResourceTarget::Tex2DArray:
                return kTex2DArray;
            case MG_Pipe::MGPipeResourceTarget::TexCube:
                return kTexCube;
            case MG_Pipe::MGPipeResourceTarget::TexCubeArray:
                return kTexCubeArray;
            case MG_Pipe::MGPipeResourceTarget::Tex2DMS:
                return kTex2DMS;
            case MG_Pipe::MGPipeResourceTarget::Tex2DMSArray:
                return kTex2DMSArray;
            case MG_Pipe::MGPipeResourceTarget::TexRect:
                return kTexRect;
            case MG_Pipe::MGPipeResourceTarget::TexBuffer:
                return kTexBuffer;
            default:
                return kUnknown;
            }
        }

        // P5e (ID-124): OUT OF THE DISAGGREGATED BLOCK ON PURPOSE. This is a pure
        // MGPipeResourceTarget -> TextureTarget switch with no wire, no record and no role in it, but

        // MGB_TEXPARAM_TARGET, is guarded by `#if MOBILEGL_PIPE_PUSH` alone - so a push build without
        // disaggregation did not compile. The narrower fix (guarding the macro block too) is wrong:
        // that block also carries TextureDiagName and MGB_TEXTURE_RECORD_ARM_SELECTED, which the push
        // flavour does need. Caught by the `flavours` gate step; see ID-124.
        // The inverse of MG_Pipe::MGPipeResourceTargetForTextureTarget, for the sync's
        // target reads (ConvertTextureTargetToBackendGLEnum and MapToBackendTextureTarget
        // both want the frontend enum).
        TextureTarget StagedTextureTargetForPipeTarget(Uint8 pipeResourceTarget) {
            switch (static_cast<MG_Pipe::MGPipeResourceTarget>(pipeResourceTarget)) {
            case MG_Pipe::MGPipeResourceTarget::Tex1D:
                return TextureTarget::Texture1D;
            case MG_Pipe::MGPipeResourceTarget::Tex2D:
                return TextureTarget::Texture2D;
            case MG_Pipe::MGPipeResourceTarget::Tex3D:
                return TextureTarget::Texture3D;
            case MG_Pipe::MGPipeResourceTarget::Tex1DArray:
                return TextureTarget::Texture1DArray;
            case MG_Pipe::MGPipeResourceTarget::Tex2DArray:
                return TextureTarget::Texture2DArray;
            case MG_Pipe::MGPipeResourceTarget::TexCube:
                return TextureTarget::TextureCubeMap;
            case MG_Pipe::MGPipeResourceTarget::TexCubeArray:
                return TextureTarget::TextureCubeMapArray;
            case MG_Pipe::MGPipeResourceTarget::Tex2DMS:
                return TextureTarget::Texture2DMultisample;
            case MG_Pipe::MGPipeResourceTarget::Tex2DMSArray:
                return TextureTarget::Texture2DMultisampleArray;
            case MG_Pipe::MGPipeResourceTarget::TexRect:
                return TextureTarget::TextureRectangle;
            case MG_Pipe::MGPipeResourceTarget::TexBuffer:
                return TextureTarget::TextureBuffer;
            default:
                return TextureTarget::Unknown;
            }
        }

        namespace {
            void Ops_H_TextureSubData(MG_Pipe::MGPipeHandle res, const MG_Pipe::MGPSubData& record, const void* bytes,
                                      const MG_Pipe::MGPSubRegion* regions) {
                // The region set is the upload planner's shape and stays in the applier's
                // pending set; the store's coverage is the staged run itself
                // (StagedTextureStore.h's coverage ruling). It is ALSO what places that run in
                // the level image when the record carries a piece of the level rather than the
                // whole of it (fix A2), which is why it is read here now.
                auto& store = MG_Record::ServerStagedTexture();
                // P13 W4b: an aliasing store (monolith's record arm) adopts too - it records where
                // the run sits in the frontend's level shadow instead of copying it.
                if (!store.Holds()) return;
                // The applier's gate has already faulted every shape that reaches here without
                // bytes, and under split the codec declared the run's length (Blob.Size) -
                // TextureEmit.h's "the bytes this record declares ARE the level shadow".
                if (bytes == nullptr || record.Blob.Size == 0) return;
                const auto* stored = PipeTextureRecordForHandle(res);
                if (stored == nullptr) return;
                const Uint64 key = MG_Record::StagedTextureStore::KeyForHandle(res);
                const Uint16 uploadTarget = MG_Pipe::MGPipeSubDataUploadTargetOf(record.Target);
                const IntVec3 extent = MG_Record::StagedTextureUploadExtent(stored->Desc, record);
                const SizeT runBytes = static_cast<SizeT>(record.Blob.Size);
                // P8-E: THE LEVEL HOLDS A COPY THE CLIENT NEVER SAW
                // (FollowCopyImageInStagedStore). The run is the client's shadow, stale everywhere it
                // did not write, so only the texels it names land - its regions, or its union box
                // when it carries none (D-D3's "the box is the whole story"). A run the store cannot
                // place that way is adopted as ever, and the store stops standing for the texture.
                if (store.LevelHoldsFollowedCopy(key, uploadTarget, record.Level) &&
                    (record.RegionCount == 0 || regions != nullptr)) {
                    Vector<MG_Record::StagedTextureStore::ClientTexelBox> boxes;
                    if (record.RegionCount == 0) {
                        const auto& box = record.UnionBox;
                        boxes.push_back({box.X, box.Y, box.Z, box.W, box.H, box.D});
                    } else {
                        for (Uint32 i = 0; i < record.RegionCount; ++i) {
                            const auto& region = regions[i];
                            boxes.push_back({region.X, region.Y, region.Z, region.W, region.H, region.D});
                        }
                    }
                    const Uint64 imageOffset =
                        record.RegionCount == 0 ? 0 : MG_Record::StagedTextureRunImageOffset(record, regions);
                    if (store.AdoptClientBoxes(key, uploadTarget, record.Level, extent, imageOffset, bytes, runBytes,
                                               boxes.data(), boxes.size())) {
                        return;
                    }
                    store.MarkDriverWritten(key);
                }
                // RegionCount == 0 IS the whole-level spelling - "the run is the level shadow",
                // beginning at the level's first byte - so it is adopted with the spelling that
                // replaces the level; every other record names a RUN of the level by its own box.
                // A client record's run: under monolith's record arm it IS the frontend level shadow,
                // the one source an aliasing store keeps by address.
                if (record.RegionCount == 0) {
                    store.Adopt(key, uploadTarget, record.Level, extent, bytes, runBytes, /*frontendShadow=*/true);
                    return;
                }
                store.AdoptRun(key, uploadTarget, record.Level, extent,
                               MG_Record::StagedTextureRunImageOffset(record, regions), bytes, runBytes,
                               /*frontendShadow=*/true);
            }

            void Ops_H_TextureRespecify(MG_Pipe::MGPipeHandle res, const MG_Pipe::MGPResourceDesc& desc,
                                        const MG_Pipe::MGPRespecifiedLevel* level) {
                auto& store = MG_Record::ServerStagedTexture();
                if (!store.Holds()) return;
                const Uint64 key = MG_Record::StagedTextureStore::KeyForHandle(res);
                if (level != nullptr) {
                    // ONE glTexImage*D redefined one level: its exact extent crossed with the
                    // accepted scope carrier, including a legal noncanonical mutable mip.
                    store.NoteLevelDefined(key, MG_Pipe::MGPipeSubDataUploadTargetOf(level->UploadTarget), level->Level,
                                           IntVec3{static_cast<Int>(level->Width), static_cast<Int>(level->Height),
                                                   static_cast<Int>(level->Depth)},
                                           desc.Target, desc.InternalFormat);
                    return;
                }
                // A whole-resource redefinition: every level's old coordinate system is gone.
                // glTexStorage* then defines the WHOLE chain at once (GL 4.6 core 8.19 - all six
                // cube faces included), so an immutable descriptor re-marks every level of every
                // upload target; a mutable whole-resource respecify (a texture view) defines
                // nothing here and the store simply forgets the old levels.
                store.ResetLevels(key);
                if (desc.Immutable == 0 || desc.Levels == 0) return;
                for (const auto& uploadTarget : StagedUploadTargetsForPipeTarget(desc.Target)) {
                    for (Uint32 levelIndex = 0; levelIndex < desc.Levels; ++levelIndex) {
                        store.NoteLevelDefined(key, static_cast<Uint16>(uploadTarget), static_cast<Uint16>(levelIndex),
                                               MG_Record::StagedTextureMipExtent(desc.Target, desc.Width, desc.Height,
                                                                                 desc.Depth, levelIndex),
                                               desc.Target, desc.InternalFormat);
                    }
                }
            }

            void Ops_H_TextureDestroy(MG_Pipe::MGPipeHandle res) {
                // Deliberately NOT gated on CopiesIntoServerStorage(): Drop's own m_any gate
                // makes the monolith call one acquire load, and an unconditional drop cannot
                // strand a key the latch state was misread for.
                MG_Record::ServerStagedTexture().Drop(MG_Record::StagedTextureStore::KeyForHandle(res));
            }

            const MG_Pipe::MGPipeResourceOps g_glesTextureOps = {
                .TextureSubData = Ops_H_TextureSubData,
                .TextureRespecify = Ops_H_TextureRespecify,
                .TextureDestroy = Ops_H_TextureDestroy,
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
                g_bufferMutationEpoch.fetch_add(1, std::memory_order_release);
            }
        } // namespace

        std::atomic<Uint64> g_unscopedBufferMutationGeneration{0};

        GLESBufferResource::~GLESBufferResource() {
            InvalidateNativeIndexedDraws();
        }

        void BumpBufferMutationEpoch() {
            g_unscopedBufferMutationGeneration.fetch_add(1, std::memory_order_release);
            BumpBufferMutationEpochForRoles(kBufferDrawRoleAll);
        }

        GLESBufferResource* FindBufferResource(const BufferObject* buffer) {
            return buffer ? static_cast<GLESBufferResource*>(buffer->GetBackendResource().get()) : nullptr;
        }

        Uint CurrentBufferContextGeneration() {
            return g_bufferContextGeneration;
        }
        Uint64 g_bufferBackendIdGeneration = 0;

        void RegisterBufferBackendOps() {
            MG_State::GLState::SetBufferBackendOps(&kBufferOps);
            MG_Pipe::MGPipeSetResourceOps(&g_glesTextureOps);
        }

        void UnregisterBufferBackendOps() {
            MG_State::GLState::SetBufferBackendOps(nullptr);
            if (MG_Pipe::MGPipeGetResourceOps() == &g_glesTextureOps) MG_Pipe::MGPipeSetResourceOps(nullptr);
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
                if (resource->owner == owner) RevokeMap(*resource);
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
            MG_Record::ServerStagedTexture().DropAll();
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

        GLESBufferResource* EnsureBufferResource(BufferObject* buffer) {
            if (!buffer || !CanTouchGLNow()) return nullptr;
            auto& resource = GetBufferResource(*buffer);
            if (resource.owner != BufferOwner()) return nullptr;
            if (resource.contextGeneration != g_bufferContextGeneration) {
                ResetStorage(resource);
                resource.contextGeneration = g_bufferContextGeneration;
            }
            if (resource.persistentMapped && buffer->IsBackendPersistentMapped()) {
                DrainResidentWritesNow(resource);
                return &resource;
            }
            if (resource.immutableStorage) {
                DeleteBufferId(resource);
                ResetStorage(resource);
            }

            const SizeT size = buffer->GetSize();
            const auto* bytes = buffer->MappedData();
            if (!resource.id) {
                resource.id = size && bytes && buffer->HasDefinedContent() ? AcquireFromPool(size) : 0;
                if (resource.id) {
                    BindBufferId(TempBufferTarget, resource.id);
                    g_GLESFuncs.glBufferSubData(TempBufferTarget, 0, static_cast<GLsizeiptr>(size), bytes);
                    if (MG_Util::PipeStats::Enabled())
                        MG_Util::PipeStats::AddBytes(MG_Util::PipeStats::ByteClass::StageBuffer, size);
                    resource.storageSize = size;
                    resource.storageInitialized = true;
                    resource.pendingRespecify = false;
                    resource.pendingRanges.clear();
                    resource.hasPendingWork.store(false, std::memory_order_release);
                    resource.syncedChangeSerial = buffer->GetChangeSerial();
                } else {
                    g_GLESFuncs.glGenBuffers(1, &resource.id);
                    if (!resource.id) return nullptr;
                }
            }
            if (!size) return &resource;

            if (!StorageMatches(resource, *buffer)) {
                RespecifyStorageNow(resource, *buffer);
            } else if (!resource.pendingRanges.empty()) {
                RenameSmallStoreForDrain(resource, *buffer, bytes, size);
                FlushPendingRangesFrom(resource, bytes, size);
                resource.syncedChangeSerial = buffer->GetChangeSerial();
            } else if (resource.syncedChangeSerial != buffer->GetChangeSerial()) {
                RespecifyStorageNow(resource, *buffer);
            }
            return &resource;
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

        void NoteBufferIdDeleted(Uint id) {
            if (id == 0) {
                return;
            }
            if (g_boundArrayBufferKnown && g_boundArrayBufferId == id) {
                InvalidateArrayBufferBindingCache();
            }
            ScrubBufferBindingShadowsForId(id);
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

        void BindBufferBaseCached(GLenum glTarget, Uint index, Uint id) {
            auto* s = IndexedBindingShadow(glTarget, index);
            if (s && s->known && s->isBase && s->id == id) return;
            g_GLESFuncs.glBindBufferBase(glTarget, index, id);
            if (s) *s = {id, 0, 0, true, true};
        }

        void BindBufferRangeCached(GLenum glTarget, Uint index, Uint id, GLintptr offset, GLsizeiptr size) {
            auto* s = IndexedBindingShadow(glTarget, index);
            if (s && s->known && !s->isBase && s->id == id && s->offset == offset && s->size == size) return;
            g_GLESFuncs.glBindBufferRange(glTarget, index, id, offset, size);
            if (s) *s = {id, offset, size, false, true};
        }

        void InvalidateIndexedBufferBindingCache() {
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
                if (e.contextGeneration == g_bufferContextGeneration && e.id != 0) {
                    ScrubBufferBindingShadowsForId(e.id);
                    g_GLESFuncs.glDeleteBuffers(1, &e.id);
                }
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
                    // The dying id is what the array-buffer cache has recorded as
                    // bound; a later buffer recycling the name would false-skip.
                    InvalidateArrayBufferBindingCache();
                    g_GLESFuncs.glDeleteBuffers(1, &id);
                    id = 0;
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
                for (const OrphanRingBuffer& orphan : orphans) {
                    // A buffer of a share group that is gone was reclaimed with it.
                    if (orphan.contextGeneration != g_bufferContextGeneration) continue;
                    ScrubBufferBindingShadowsForId(orphan.id);
                    g_GLESFuncs.glDeleteBuffers(1, &orphan.id);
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
                    if (!staleContext && entry.id != 0) {
                        ScrubBufferBindingShadowsForId(entry.id);
                        g_GLESFuncs.glDeleteBuffers(1, &entry.id);
                    }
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
