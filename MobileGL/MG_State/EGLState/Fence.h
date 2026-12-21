// BambooMGL - MobileGL/MG_State/EGLState/Fence.h
// Copyright (c) 2026 eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once
#include <Includes.h>

namespace MobileGL::MG_State::EGLState {
    // Waiters retain the fence independently of its display-local EGLSync name.
    class Fence {
    public:
        virtual ~Fence() = default;
        virtual EGLint ClientWait(EGLint flags, EGLTime timeout) const = 0;
        virtual Bool ServerWait() const = 0;
        virtual int DuplicateFd() const { return -1; }
    };
} // namespace MobileGL::MG_State::EGLState
