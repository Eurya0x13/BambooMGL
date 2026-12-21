// BambooMGL - MobileGL/MG_Backend/DirectGLES/AndroidFrameObserver.h
// Copyright (c) 2026 eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once

#include <MG_Backend/AndroidWindowSwap.h>
#include <atomic>
#include <cstdint>

namespace BambooMGL_Backend::DirectGLES {
    // Phase numbers are part of the launcher's frame timeline ABI.
    using WindowSwapObserver = bool (*)(void*, void*, void*, int, std::int64_t);
    inline std::atomic<WindowSwapObserver> windowSwapObserver{nullptr};

    class PresentTrace {
    public:
        PresentTrace() : observer(windowSwapObserver.load(std::memory_order_acquire)) {
            if (observer && !observer(nullptr, nullptr, nullptr, 4, 0)) observer = nullptr;
        }
        ~PresentTrace() {
            if (observer) observer(nullptr, nullptr, nullptr, 5, 0);
        }
        PresentTrace(const PresentTrace&) = delete;
        PresentTrace& operator=(const PresentTrace&) = delete;

    private:
        WindowSwapObserver observer;
    };

    template <class Swap, class GetError>
    EGLBoolean TraceWindowSwap(void* display, void* surface, void* window, Swap swap, GetError getError) {
        const auto observer = windowSwapObserver.load(std::memory_order_acquire);
        const bool active = observer && observer(display, surface, window, 0, 0);
        // Capture the driver's error exactly once, before the closing callback.
        EGLint error = EGL_SUCCESS;
        const auto ok = AndroidWindowSwap::Attempt(swap, [&] { return error = getError(); });
        if (active) observer(display, surface, window, ok == EGL_TRUE ? 1 : 2, error);
        return ok;
    }
} // namespace BambooMGL_Backend::DirectGLES
