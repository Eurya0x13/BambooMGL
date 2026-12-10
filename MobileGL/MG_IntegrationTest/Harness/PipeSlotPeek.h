// MobileGL - MobileGL/MG_IntegrationTest/Harness/PipeSlotPeek.h
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header
//
// The CLIENT slot allocator's occupancy, read from a scenario.
//
// It exists for one assertion, P3a's C-1: a frontend object that dies must return its
// MGPipeHandle slot WHATEVER BACKEND IS RUNNING. That question has no answer in the GL API -
// the leak it rules out is entirely inside the library, and it is invisible in pixels, in GL
// names and in `glGetError` - so the only honest observable is the allocator's own live count
// and high-water mark. Reading them is what makes the case fail on the backend it actually
// failed on (DirectVulkan, which at P3a installed no StateObjectDeathOps) rather than only on
// the one where a backend-owned free happened to exist.
//
// P7 wave 2 package C: DirectVulkan now installs a table of its own (CONTRACT-P7 §5.5), and
// the sentence above is history rather than the current state - but the reason this header
// exists is UNCHANGED and is worth spelling out, because the obvious reading of that news is
// wrong. Magma's table does not free a client slot and never could: the free is P4a's, it
// runs from the frontend object's own destructor on the client thread whatever backend is
// live (MG_Impl/Pipe/PipeFill.cpp's NotifyAndFree), and Magma's table is the EMIT arm that
// tells the SERVER to drop its twin. So the allocator is still the only observable of the
// client half, and a case that reads `deaths` alone would be blind to a slot that never came
// back. The two readings belong together, which is what CtWireScenario's framebuffer case now
// does.
//
// A separate translation unit for BackendCapsPeek.h's reason, verbatim: the scenario sources
// include the GL headers with prototypes and MobileGL's umbrella header is not meant to meet
// them in one file.

#pragma once

namespace MGITest {

    // Which client-side object kind to ask about. Mirrors MG_Pipe::MGPipeKind for exactly the
    // kinds a scenario has a reason to count, so that the enum does not travel through this
    // header and the GL headers together.
    enum class PipeSlotKind {
        // P4a's six (G8b). Every one of them is a kind the CLIENT mints and the client alone
        // frees (BRIEF-P4A.md D-I1: one death helper per kind, called from the frontend
        // object's own destructor, whatever backend is running), so every one of them can leak
        // the P3a C-1 way - and the leak is invisible in pixels, in GL names and in
        // glGetError, exactly as the VertexElementsCso one was.
        Texture,
        Renderbuffer,
        // Framebuffer has a HANDLE but no wire lifetime (D-I2): no create_*, no destroy row in
        // the catalog, and its death helper does the notice and the free and emits nothing.
        // That makes the allocator the ONLY observable of its lifetime, so this row matters
        // more here than the others rather than less.
        Framebuffer,
        SamplerCso,
        SamplerViewCso,
    };

    // Live slots of this kind right now, and one past the highest slot ever handed out.
    // Both return false, touching nothing, where the allocator is out of reach: in a PULL
    // build there is no allocator at all (it is `#if MOBILEGL_PIPE_PUSH`), and on Android this
    // module links the shipping libMobileGL.so built -fvisibility=hidden, so no internal symbol
    // resolves. A caller that gets false must SKIP rather than pass - "could not look" is not
    // "did not leak".
    bool PeekPipeSlotLiveCount(PipeSlotKind kind, unsigned* outLive);
    bool PeekPipeSlotHighWater(PipeSlotKind kind, unsigned* outHighWater);

} // namespace MGITest
