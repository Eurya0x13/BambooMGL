// MobileGL - MobileGL/MG_IntegrationTest/Harness/P4aSeamPeek.cpp
// Copyright (c) 2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "P4aSeamPeek.h"

#if !defined(__ANDROID__)
#include <MG_Pipe/MGPipe.h>
#include <MG_Pipe/PipeApply.h>
#include <MG_State/GLState/Core.h>
#include <MG_Backend/DirectGLES/Managers.h>
#include <MG_Backend/DirectGLES/DirectGLES.h>
#include <MG_Impl/Pipe/SlotAllocator.h>
#define MGITEST_P4A_SEAM_PEEK_LIVE 1
#endif

namespace MGITest {

#if defined(MGITEST_P4A_SEAM_PEEK_LIVE)
    namespace {
        namespace MGP = MobileGL::MG_Pipe;
        namespace MGB = MobileGL::MG_Backend::DirectGLES;

        // "Is Espryt the backend running" - the same test PipeApplyPeek.cpp makes through a twin:
        // on Magma no ES entry point was ever resolved and every member of g_GLESFuncs is null.
        // It is asked BEFORE SamplerSubsystemEnabled(), which is Espryt's own latch and must not
        // be resolved on a process whose backend is not Espryt.
        bool EsprytIsRunning() {
            return MGB::g_GLESFuncs.glBindSampler != nullptr;
        }
    } // namespace

    bool PeekEsprytFramebufferHandleArmIsLive(bool* outLive) {
        if (outLive == nullptr) return false;
        if (!EsprytIsRunning()) return false;
        *outLive = MGB::FramebufferSubsystemEnabled();
        return true;
    }

    bool PeekEsprytUnitSampler(unsigned unit, unsigned glSamplerName, EsprytUnitSamplerPeek* out) {
        if (out == nullptr) return false;
        if (!EsprytIsRunning()) return false;
        if (!MobileGL::MG_State::pGLContext) return false;
        if (unit >= MGB::SamplerImpl::g_boundSamplersCache.size()) return false;
        *out = {};
        if (const auto* bound = MGB::SamplerImpl::g_boundSamplersCache[unit]) {
            out->BoundSamplerId = bound->GetBackendSamplerId();
        }
        const auto& object = MobileGL::MG_State::pGLContext->GetSamplerObject(glSamplerName);
        if (object && object->BackendSampler()) {
            out->TwinSamplerId =
                static_cast<const MGB::SamplerImpl::BackendSamplerObject*>(object->BackendSampler().get())
                    ->GetBackendSamplerId();
        }
        return true;
    }
#else
    bool PeekEsprytFramebufferHandleArmIsLive(bool*) {
        return false;
    }
    bool PeekEsprytUnitSampler(unsigned, unsigned, EsprytUnitSamplerPeek*) {
        return false;
    }
#endif

} // namespace MGITest
