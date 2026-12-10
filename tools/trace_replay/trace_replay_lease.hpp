// MobileGL - tools/trace_replay/trace_replay_lease.hpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once

#include <atomic>

namespace mobilegl_trace {

// apitrace, its GLWS adapter and the environment are process-global. --singlethread
// controls trace dispatch only; it does not make two JNI invocations independent.
class TraceReplayLease {
public:
    TraceReplayLease() : acquired_(!running_.test_and_set(std::memory_order_acquire)) {}
    ~TraceReplayLease() {
        if (acquired_) {
            running_.clear(std::memory_order_release);
        }
    }

    TraceReplayLease(const TraceReplayLease&) = delete;
    TraceReplayLease& operator=(const TraceReplayLease&) = delete;

    explicit operator bool() const { return acquired_; }

private:
    inline static std::atomic_flag running_ = ATOMIC_FLAG_INIT;
    const bool acquired_;
};

} // namespace mobilegl_trace
