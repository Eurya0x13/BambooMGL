// BambooMGL - MobileGL/MG_Backend/AndroidWindowSwap.h
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once

#include <EGL/egl.h>

namespace BambooMGL_Backend {
    // The registry's shared Present ABI returns void. Only native window swaps
    // inside this thread's enclosing EGL call contribute a result.
    class AndroidWindowSwap {
    public:
        struct Result {
            EGLBoolean ok;
            EGLint error;
        };

        template <class SubmitFn, class State>
        static bool Submit(SubmitFn submitBackend, State& state) {
            AndroidWindowSwap scope;
            const bool ok = submitBackend();
            if (scope.last.ok == EGL_FALSE) {
                // SetError(EGL_SUCCESS) would leave an older error in place.
                if (scope.last.error == EGL_SUCCESS)
                    state.ConsumeError();
                else
                    state.SetError(scope.last.error);
                return false;
            }
            if (!ok) state.SetError(EGL_BAD_SURFACE);
            return ok;
        }

        template <class Swap, class GetError>
        static EGLBoolean Attempt(Swap swap, GetError getError) {
            const EGLBoolean ok = swap();
            // Fetch each failed attempt's error before tracing or GPU cleanup.
            // The last attempt wins when swapping with damage falls back to plain.
            const Result result{ok, ok == EGL_FALSE ? getError() : EGL_SUCCESS};
            if (current) current->last = result;
            return result.ok;
        }

    private:
        inline static thread_local AndroidWindowSwap* current = nullptr;
        AndroidWindowSwap* previous = current;
        Result last{EGL_TRUE, EGL_SUCCESS};

        AndroidWindowSwap(const AndroidWindowSwap&) = delete;
        AndroidWindowSwap& operator=(const AndroidWindowSwap&) = delete;
        AndroidWindowSwap() { current = this; }
        ~AndroidWindowSwap() { current = previous; }
    };
} // namespace BambooMGL_Backend
