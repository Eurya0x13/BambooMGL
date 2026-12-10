// MobileGL - MobileGL/MG_Impl/Pipe/SlotAllocator.h
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once
#include <Includes.h>

#include <MG_Pipe/MGPipeHandles.h>

// The client's slot allocator: it mints every MGPipeHandle, so no create_* call needs a round
// trip (ARCHITECTURE.md §2.1). A free list plus a high-water mark per kind keeps slots dense,
// so the server's object table is an array. Unrelated to MG_State's IndexGenerator, whose LIFO
// GL-name reuse is the ABA {slot, gen} exists to prevent. Gen increments only when a slot is
// reused, never on a respecify; it is separate from the server's MGGen epoch, which no MGPipe
// call may require the client to know (§2.2). The lifetimeId -> slot map keeps GL names out of
// every key: the frontend key is the lifetime id, the backend key is the handle.
namespace MobileGL::MG_Pipe {

    class MGPipeSlotAllocator {
    public:
        static constexpr SizeT kKindCount = static_cast<SizeT>(MGPipeKind::KindCount);

        // A fresh {slot, gen} of this kind, from the free list if one is waiting and from the
        // high-water mark otherwise. Never returns slot 0 (reserved: null, and the default
        // framebuffer for kind Framebuffer).
        MGPipeHandle Allocate(MGPipeKind kind);
        // Allocate and remember `lifetimeId` as this handle's frontend identity.
        MGPipeHandle AllocateFor(MGPipeKind kind, Uint64 lifetimeId);

        // The handle a lifetime id was allocated for, or kMGPipeNullHandle. A recycled heap
        // address does NOT reproduce a mapping: MG_State hands out a fresh lifetime id per
        // object, so the map key is unique for the life of the process.
        MGPipeHandle FindByLifetimeId(MGPipeKind kind, Uint64 lifetimeId) const;
        // FindByLifetimeId, then AllocateFor when it misses. The ordinary client path.
        MGPipeHandle Acquire(MGPipeKind kind, Uint64 lifetimeId);
        // P15: the same two answers, first trying `hint` - the handle this object was last given,
        // kept on the frontend object itself (MGPipePackHandleHint). The hint is believed only when
        // the slot it names is live, at that generation, and owned by this very lifetime id, so a
        // reset, a free or a recycle can only make it miss; the hint is refreshed on every miss.
        MGPipeHandle FindByLifetimeIdHinted(MGPipeKind kind, Uint64 lifetimeId, Uint64& hint) const;
        MGPipeHandle AcquireHinted(MGPipeKind kind, Uint64 lifetimeId, Uint64& hint);

        // Returns the slot to the free list. The Gen bump happens on the NEXT handout of that
        // slot, not here, so a handle that is freed twice cannot skip a generation and the
        // "gen moves only on reuse" contract holds for an object that is never reused.
        void Free(MGPipeKind kind, MGPipeHandle handle);

        Bool IsLive(MGPipeKind kind, MGPipeHandle handle) const;
        // 0 for a slot that was never handed out; the generation of the LAST handout
        // otherwise, live or not.
        Uint32 GenOfSlot(MGPipeKind kind, Uint32 slot) const;
        Uint64 LifetimeIdOfSlot(MGPipeKind kind, Uint32 slot) const;
        Uint32 HighWater(MGPipeKind kind) const;
        Uint32 LiveCount(MGPipeKind kind) const;
        Uint32 FreeCount(MGPipeKind kind) const;

        void Reset();
        // Moves at every Reset(): a memo of handles minted by this allocator is good only while it
        // holds (a handle lives as long as its object, and only a reset forgets that).
        Uint64 ResetEpoch() const { return m_resetEpoch; }

    private:
        struct SlotState {
            Uint32 Gen = 0;
            Bool Live = false;
            Bool EverHandedOut = false;
            Uint64 LifetimeId = 0;
        };

        struct KindState {
            // Indexed by slot; [0] is the reserved slot and is never live.
            Vector<SlotState> Slots;
            Vector<Uint32> FreeList;
            UnorderedMap<Uint64, Uint32> ByLifetimeId;
            // P14: a direct-mapped front for ByLifetimeId. Every draw resolves its VAO, its
            // vertex buffers and its textures by lifetime id, and the hash map was ~2-3% of a
            // Minecraft frame. Keyed on the lifetime id (monotonic, never reused) and confirmed
            // against the slot's own LifetimeId and Live bit on every hit, so a stale entry can
            // only miss. Mutable: FindByLifetimeId is const and fills it.
            struct RecentEntry {
                Uint64 LifetimeId = 0;
                Uint32 Slot = 0;
            };
            static constexpr SizeT kRecentEntries = 1024;
            mutable Array<RecentEntry, kRecentEntries> Recent{};
            Uint32 LiveCount = 0;
        };

        Uint64 m_resetEpoch = 0;
        KindState& StateOf(MGPipeKind kind);
        const KindState& StateOf(MGPipeKind kind) const;
        static SlotState* EntryOf(KindState& state, Uint32 slot);
        static const SlotState* EntryOf(const KindState& state, Uint32 slot);

        Array<KindState, kKindCount> m_kinds{};
    };

    // The monolith's one client allocator. Under split there is one per client context.
    MGPipeSlotAllocator& MGPipeSlots();

    // A handle packed into the Uint64 a frontend object keeps as its hint (0 = none; slot 0 is
    // never handed out).
    inline Uint64 MGPipePackHandleHint(MGPipeHandle handle) {
        return static_cast<Uint64>(handle.Slot) | (static_cast<Uint64>(handle.Gen) << 32);
    }

    // P13 W5: no transport, no apply thread - the allocator's role guard has nothing to refuse.
    inline void MGPipeRefuseAllocatorFromApplyThread(const char*) {}
} // namespace MobileGL::MG_Pipe
