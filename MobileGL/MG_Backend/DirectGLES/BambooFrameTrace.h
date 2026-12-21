// BambooMGL - MobileGL/MG_Backend/DirectGLES/BambooFrameTrace.h
// Copyright (c) 2026 eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once

#if defined(MOBILEGL_ANDROID_FRAME_TRACE)
#include <android/trace.h>

namespace BambooMGL_Backend::DirectGLES {
    inline thread_local bool frameTraceSample = false;

    class FrameTraceScope {
    public:
        explicit FrameTraceScope(const char* name) : active(frameTraceSample && ATrace_isEnabled()) {
            if (active) ATrace_beginSection(name);
        }
        ~FrameTraceScope() {
            if (active) ATrace_endSection();
        }
        FrameTraceScope(const FrameTraceScope&) = delete;
        FrameTraceScope& operator=(const FrameTraceScope&) = delete;

    private:
        const bool active;
    };
} // namespace BambooMGL_Backend::DirectGLES

#define MGL_TRACE_WORK(name) const ::BambooMGL_Backend::DirectGLES::FrameTraceScope workTrace("BAMBOO_MGL_" #name)
#define MGL_TRACE_DRIVER(category, call)                                                                               \
    do {                                                                                                               \
        const ::BambooMGL_Backend::DirectGLES::FrameTraceScope driverTrace("BAMBOO_MGL_DRIVER_" #category);            \
        call;                                                                                                          \
    } while (false)
#else
#define MGL_TRACE_WORK(name) ((void)0)
#define MGL_TRACE_DRIVER(category, call) call
#endif
