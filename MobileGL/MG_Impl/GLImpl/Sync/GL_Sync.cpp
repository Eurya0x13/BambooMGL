// MobileGL - MobileGL/MG_Impl/GLImpl/Sync/GL_Sync.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "GL_Sync.h"
#include <MG_Backend/BackendObject.h>
#include <MG_Impl/EGLImpl/EGLImpl.h>
#include <chrono>
#include <optional>
#include <thread>
#include <MG_State/GLState/Core.h>
#include <MG_State/GLState/BufferState/BufferObject.h>
// CONTRACT-P5.md §7 / ID-14: a null check on a GLFunctionsTable slot may not survive into the
// client under split - it becomes a caps-mirror read. SlotCaps.h carries the rule and the test
// that decides which of its two spellings a site takes; in a pull build both expand to exactly
// the check they replaced.

namespace MobileGL::MG_Impl::GLImpl {
    namespace {
        using ShareGroup = MG_State::GLState::ShareGroupState;
        using SyncObject = ShareGroup::SyncObject;
        std::mutex g_syncObjectsMutex;
        Vector<WeakPtr<ShareGroup>> g_syncGroups;

        SharedPtr<SyncObject> FindSyncObject(GLsync sync) {
            if (!MG_State::pGLContext) return nullptr;
            const std::lock_guard<std::mutex> lock(g_syncObjectsMutex);
            const auto& objects = MG_State::pGLContext->GetShareGroup()->SyncObjects();
            const auto it = objects.find(sync);
            return it != objects.end() ? it->second : nullptr;
        }

        using CommandScope = std::optional<EGLImpl::GLStreamScope>;
        GLenum WaitForBackend(CommandScope& commands, MG_Backend::BackendSyncHandle handle, GLbitfield flags,
                              GLuint64 timeout) {
            const auto wait = MG_Backend::gBackendFunctionsTable.GL.ClientWaitSync;
            if (!handle) return GL_ALREADY_SIGNALED;
            if (!wait) return GL_WAIT_FAILED;
            constexpr GLuint64 quantum = 1000000; // nanoseconds
            // Polls do not block. Even short positive native waits must let a
            // sibling context submit the commands that can signal this fence.
            if (!timeout) return wait(handle, flags, timeout);
            if (auto* backend = MG_Backend::pActiveBackendObject.get()) {
                if (auto native = backend->GetNativeClientFence(handle); native.Handle && native.Wait) {
                    commands.reset();
                    const GLenum result = native.Wait(native.Handle, flags, timeout);
                    commands.emplace();
                    return result;
                }
            }
            if (timeout <= quantum) return wait(handle, flags, timeout);
            // The command stream and some backends need the current binding throughout each call.
            // Bound each wait, then let other contexts submit the work this fence may depend on.
            using Clock = std::chrono::steady_clock;
            using Ns = std::chrono::nanoseconds;
            const auto start = Clock::now();
            auto remaining = [&] {
                const auto elapsed =
                    static_cast<GLuint64>(std::chrono::duration_cast<Ns>(Clock::now() - start).count());
                return timeout - std::min(timeout, elapsed);
            };
            for (;;) {
                const GLuint64 slice = std::min(quantum, remaining());
                const GLenum result = wait(handle, flags, slice);
                if (result != GL_TIMEOUT_EXPIRED || !remaining()) return result;
                flags = 0;
                commands.reset();
                std::this_thread::sleep_for(Ns(std::min(quantum, remaining())));
                commands.emplace();
            }
        }
    } // namespace

    void Flush() {
        const EGLImpl::GLStreamScope commands;
        if (auto* backend = MG_Backend::pActiveBackendObject.get()) {
            if (auto flush = backend->GetNativeSubmission().Flush) flush();
        }
    }

    void Finish() {
        CommandScope commands(std::in_place);
        if (auto* backend = MG_Backend::pActiveBackendObject.get()) {
            if (auto finish = backend->GetNativeSubmission().Finish) {
                commands.reset();
                finish();
                commands.emplace();
            }
        }
        if (MG_State::pGLContext) MG_State::GLState::SyncPersistentReadMapsFromGpu();
    }

    GLsync FenceSync(GLenum condition, GLbitfield flags) {
        // GL 4.6 core 4.1.2: GL_SYNC_GPU_COMMANDS_COMPLETE is the only condition and the only
        // legal flags value is zero; both violations return 0 rather than a handle. A caller that
        // then hands the 0 back to glDeleteSync hits the glDeleteSync(0) no-op below.
        if (condition != GL_SYNC_GPU_COMMANDS_COMPLETE) {
            MG_State::pGLContext->RecordError(
                ErrorCode::InvalidEnum,
                MakeUnique<GenericErrorInfo>("MG_Impl/GLImpl", __func__,
                                             "condition must be GL_SYNC_GPU_COMMANDS_COMPLETE."));
            return nullptr;
        }
        if (flags != 0) {
            MG_State::pGLContext->RecordError(
                ErrorCode::InvalidValue,
                MakeUnique<GenericErrorInfo>("MG_Impl/GLImpl", __func__, "flags must be zero."));
            return nullptr;
        }
        if (!MG_State::pGLContext) return nullptr;
        auto syncObject = MakeShared<SyncObject>();
        const auto& gl = MG_Backend::gBackendFunctionsTable.GL;
        if (gl.FenceSync) {
            auto handle = gl.FenceSync();
            if (!handle) {
                MG_State::pGLContext->RecordError(
                    ErrorCode::OutOfMemory,
                    MakeUnique<GenericErrorInfo>("MG_Impl/GLImpl", __func__, "Backend fence creation failed."));
                return nullptr;
            }
            syncObject->BackendHandle = SharedPtr<void>(handle, [release = gl.DeleteSync](void* native) {
                if (release) release(native);
            });
        }
        const GLsync handle = reinterpret_cast<GLsync>(syncObject.get());
        const std::lock_guard<std::mutex> lock(g_syncObjectsMutex);
        const auto& group = MG_State::pGLContext->GetShareGroup();
        if (group->SyncObjects().empty()) {
            std::erase_if(g_syncGroups, [&](const auto& weak) { return weak.expired() || weak.lock() == group; });
            g_syncGroups.emplace_back(group);
        }
        group->SyncObjects().emplace(handle, Move(syncObject));
        return handle;
    }

    GLboolean IsSync(GLsync sync) {
        return FindSyncObject(sync) != nullptr ? GL_TRUE : GL_FALSE;
    }

    GLenum ClientWaitSync(GLsync sync, GLbitfield flags, GLuint64 timeout) {
        CommandScope commands(std::in_place);
        // GL 4.6 core 4.1.1: GL_SYNC_FLUSH_COMMANDS_BIT is the only bit this call accepts, and
        // any other bit is INVALID_VALUE. Silently ignoring the stray bits used to make a caller
        // that passed, say, GL_SYNC_GPU_COMMANDS_COMPLETE by mistake think it had asked for a
        // flush it never got.
        if ((flags & ~static_cast<GLbitfield>(GL_SYNC_FLUSH_COMMANDS_BIT)) != 0) {
            MG_State::pGLContext->RecordError(
                ErrorCode::InvalidValue,
                MakeUnique<GenericErrorInfo>("MG_Impl/GLImpl", __func__,
                                             "flags must be zero or GL_SYNC_FLUSH_COMMANDS_BIT."));
            return GL_WAIT_FAILED;
        }
        const auto syncObject = FindSyncObject(sync);
        if (!syncObject) {
            // The spec pairs the GL_WAIT_FAILED return with a recorded INVALID_VALUE; returning
            // the enum alone left glGetError() clean and the failure indistinguishable from a
            // genuine wait failure on a live sync.
            MG_State::pGLContext->RecordError(
                ErrorCode::InvalidValue,
                MakeUnique<GenericErrorInfo>("MG_Impl/GLImpl", __func__, "sync is not the name of a sync object."));
            return GL_WAIT_FAILED;
        }
        const GLenum result = WaitForBackend(commands, syncObject->BackendHandle.get(), flags, timeout);
        // A satisfied wait is the point at which GPU writes issued before the fence become
        // visible through a persistent read map (GL 4.6 core 7.13), and its pointer is the
        // frontend shadow, which only an explicit pull refreshes.
        if (result == GL_ALREADY_SIGNALED || result == GL_CONDITION_SATISFIED) {
            if (!MG_State::GLState::SyncPersistentReadMapsFromGpu()) return GL_WAIT_FAILED;
        }
        return result;
    }

    void WaitSync(GLsync sync, GLbitfield flags, GLuint64 timeout) {
        // GL 4.6 core 4.1.2: the server-side wait takes no flags and no finite timeout - both
        // arguments exist only to be forward-compatible, and anything else is INVALID_VALUE.
        // Neither backend ever honored a nonzero timeout (DirectGLES hard-codes
        // 0/GL_TIMEOUT_IGNORED, DirectVulkan's queue ordering makes the wait implicit), so
        // rejecting the call loses no wait that used to happen.
        if (flags != 0 || timeout != GL_TIMEOUT_IGNORED) {
            MG_State::pGLContext->RecordError(
                ErrorCode::InvalidValue,
                MakeUnique<GenericErrorInfo>("MG_Impl/GLImpl", __func__,
                                             "flags must be zero and timeout must be GL_TIMEOUT_IGNORED."));
            return;
        }
        const auto syncObject = FindSyncObject(sync);
        if (!syncObject) {
            MG_State::pGLContext->RecordError(
                ErrorCode::InvalidValue,
                MakeUnique<GenericErrorInfo>("MG_Impl/GLImpl", __func__, "sync is not the name of a sync object."));
            return;
        }
        const auto backendWaitSync = MG_Backend::gBackendFunctionsTable.GL.WaitSync;
        if (backendWaitSync && syncObject->BackendHandle.get()) {
            backendWaitSync(syncObject->BackendHandle.get(), flags, timeout);
        }
    }

    void DeleteSync(GLsync sync) {
        if (sync == nullptr) {
            return; // glDeleteSync(0) is silently ignored
        }
        SharedPtr<SyncObject> syncObject;
        {
            const std::lock_guard<std::mutex> lock(g_syncObjectsMutex);
            if (!MG_State::pGLContext) return;
            auto& objects = MG_State::pGLContext->GetShareGroup()->SyncObjects();
            const auto it = objects.find(sync);
            if (it != objects.end()) {
                syncObject = Move(it->second);
                objects.erase(it);
            }
        }
        if (!syncObject) {
            MG_State::pGLContext->RecordError(
                ErrorCode::InvalidValue,
                MakeUnique<GenericErrorInfo>("MG_Impl/GLImpl", __func__, "Unknown sync object."));
        }
    }

    void GetSynciv(GLsync sync, GLenum pname, GLsizei bufSize, GLsizei* length, GLint* values) {
        // GL 4.6 core 4.1: a negative bufSize is INVALID_VALUE, an unnamed sync is INVALID_VALUE
        // and an unrecognized pname is INVALID_ENUM. All three used to leave glGetError() clean
        // and write a plausible-looking zero, which is the one failure mode a caller cannot tell
        // apart from a real answer - GL_SYNC_STATUS legitimately answers GL_UNSIGNALED (0x9118),
        // but a mistyped pname answered a bare 0 that no query ever returns.
        if (bufSize < 0) {
            MG_State::pGLContext->RecordError(
                ErrorCode::InvalidValue,
                MakeUnique<GenericErrorInfo>("MG_Impl/GLImpl", __func__, "bufSize must not be negative."));
            return;
        }
        const auto syncObject = FindSyncObject(sync);
        if (!syncObject) {
            MG_State::pGLContext->RecordError(
                ErrorCode::InvalidValue,
                MakeUnique<GenericErrorInfo>("MG_Impl/GLImpl", __func__, "sync is not the name of a sync object."));
            if (length) {
                *length = 0;
            }
            return;
        }

        GLint value = 0;
        switch (pname) {
        case GL_OBJECT_TYPE:
            value = GL_SYNC_FENCE;
            break;
        case GL_SYNC_STATUS: {
            const auto backendGetSyncStatus = MG_Backend::gBackendFunctionsTable.GL.GetSyncStatus;
            const Bool signaled = !backendGetSyncStatus || !syncObject->BackendHandle.get() ||
                                  backendGetSyncStatus(syncObject->BackendHandle.get());
            value = signaled ? GL_SIGNALED : GL_UNSIGNALED;
            break;
        }
        case GL_SYNC_CONDITION:
            value = GL_SYNC_GPU_COMMANDS_COMPLETE;
            break;
        case GL_SYNC_FLAGS:
            value = 0;
            break;
        default:
            MG_State::pGLContext->RecordError(
                ErrorCode::InvalidEnum,
                MakeUnique<GenericErrorInfo>("MG_Impl/GLImpl", __func__,
                                             "pname must be GL_OBJECT_TYPE, GL_SYNC_STATUS, GL_SYNC_CONDITION or "
                                             "GL_SYNC_FLAGS."));
            if (length) {
                *length = 0;
            }
            return;
        }

        if (length) {
            *length = bufSize > 0 && values ? 1 : 0;
        }
        if (bufSize > 0 && values) {
            values[0] = value;
        }
    }

    void DestroyAllSyncObjects() {
        Vector<ShareGroup::SyncMap> orphans;
        {
            const std::lock_guard<std::mutex> lock(g_syncObjectsMutex);
            for (auto& weak : g_syncGroups) {
                if (auto group = weak.lock()) orphans.emplace_back().swap(group->SyncObjects());
            }
            g_syncGroups.clear();
        }
    }
} // namespace MobileGL::MG_Impl::GLImpl
