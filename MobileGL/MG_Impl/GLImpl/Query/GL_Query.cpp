// MobileGL - MobileGL/MG_Impl/GLImpl/Query/GL_Query.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "GL_Query.h"
#include "../Getter/GL_Getter.h"
#include <Config.h>
#include <MG_Backend/BackendObjects.h>
#include <MG_State/GLState/Core.h>
#include <MG_State/GLState/ErrorState/ErrorInfo.h>

namespace MobileGL::MG_State::GLState {
    struct QueryState {
        // Frontend query object (GL_ARB_timer_query): wraps an optional backend
        // timer-query handle. A null backend handle (backend has no timer-query
        // support, timer queries are disabled by config, or the backend could
        // not create a query at call time) keeps a graceful fallback: the query
        // result is immediately available and reads as zero.
        struct QueryObject {
            GLuint id = 0;
            GLenum target = 0; // 0 = gen'd but never used with BeginQuery/QueryCounter
            // glCreateQueries makes the object outright; glGenQueries only reserves the name,
            // and the object appears when the name is first used (GL 4.6 core 4.2.1).
            Bool created = false;
            MG_Backend::BackendQueryHandle backendHandle = nullptr;
            Bool active = false;
            Bool ended = false;
            Bool resultCached = false;
            Uint64 cachedResult = 0;
            // The transform feedback primitive counter matching this query's target, at
            // BeginQuery time.
            Uint64 counterSnapshot = 0;
            // Only a fully accounted span can substitute the CPU counter for the GPU result.
            Uint64 accountedCaptureDrawSnapshot = 0;
            Uint64 unaccountedDrawSnapshot = 0;
        };

        UnorderedMap<GLuint, QueryObject> objects;
        GLuint nextId = 1;
        GLuint timeElapsed = 0;
        GLuint primitivesWritten = 0;
        GLuint primitivesGenerated = 0;
        GLuint samplesPassed = 0;
        UnorderedMap<GLenum, GLuint> pipelineStatistics;

        ~QueryState() {
            if (auto release = MG_Backend::gBackendFunctionsTable.GL.DeleteBackendQuery) {
                for (auto& [_, query] : objects)
                    if (query.backendHandle) release(query.backendHandle);
            }
        }
    };
} // namespace MobileGL::MG_State::GLState

namespace MobileGL::MG_Impl::GLImpl {
    namespace {
        using QueryState = MG_State::GLState::QueryState;
        using QueryObject = QueryState::QueryObject;
        std::mutex g_queryObjectsMutex;
        Vector<WeakPtr<MG_State::GLState::GLContext>> g_queryContexts;

        // Query objects are context-local even when buffers and syncs are shared.
        QueryState& Queries() {
            auto& state = MG_State::pGLContext->Queries();
            if (!state) {
                state = MakeShared<QueryState>();
                std::erase_if(g_queryContexts, [](const auto& context) { return context.expired(); });
                g_queryContexts.emplace_back(MG_State::pGLContext.Shared());
            }
            return *state;
        }

        // Whether MobileGL puts GL_ARB_tessellation_shader in its extension string. Read from the
        // ADVERTISED list rather than from a capability bit for the same reason
        // BackendSupportsTextureViews does (GL_Texture.cpp): it makes "MobileGL claims tessellation
        // support" and "the tessellation-conditional API surface is open" the same fact by
        // construction, so the day a backend starts advertising the string the surface below opens
        // with it and no second edit is owed.
        Bool AdvertisesTessellationShaderExtension() {
            const auto& activeBackendObject = MG_Backend::pActiveBackendObject;
            if (!activeBackendObject) return false;
            const auto& extensions = activeBackendObject->GetRendererInfo().RendererGLInfo.Extensions;
            return std::find(extensions.begin(), extensions.end(), E_GL_ARB_tessellation_shader) != extensions.end();
        }

        // The eleven pipeline-statistics counters (GL 4.6 core table 4.3 / ARB_pipeline_statistics_query).
        // A 4.6 core context ACCEPTS the nine unconditional ones at glBeginQuery - there is no query
        // by which an application could learn otherwise before calling. MobileGL instruments none of
        // them, and says so the way GL 4.6 core 4.2.1 provides for: GL_QUERY_COUNTER_BITS answers
        // zero for these targets, which is the spec's own signal that the counter is unsupported and
        // its results indeterminate. That is an honest zero, not an advertised capability - the
        // alternative, GL_INVALID_ENUM on a core entry point, is both non-conformant AND less
        // informative.
        //
        // The two TESSELLATION targets are the exception, because ARB_pipeline_statistics_query
        // makes them conditional on tessellation support rather than unconditional, and the only
        // thing an application (or the conformance suite) can read to decide whether an
        // implementation has it is the GL_ARB_tessellation_shader string. MobileGL does not emit it
        // today, so these two answer GL_INVALID_ENUM: an API surface that accepts a
        // tessellation-conditional token while withholding the string that announces the condition
        // is self-contradictory, and it is the contradiction the suite catches
        // (KHR-GL46.pipeline_statistics_query_tests_ARB.api_coverage_unsupported_calls, whose
        // support probe is gl4cPipelineStatisticsQueryTests.cpp:1166-1176). The gate is the
        // advertisement itself, not a hardcoded "no", so this is one switch and not two.
        Bool IsPipelineStatisticsQueryTarget(GLenum target) {
            switch (target) {
            case GL_VERTICES_SUBMITTED:
            case GL_PRIMITIVES_SUBMITTED:
            case GL_VERTEX_SHADER_INVOCATIONS:
            case GL_GEOMETRY_SHADER_INVOCATIONS:
            case GL_GEOMETRY_SHADER_PRIMITIVES_EMITTED:
            case GL_FRAGMENT_SHADER_INVOCATIONS:
            case GL_COMPUTE_SHADER_INVOCATIONS:
            case GL_CLIPPING_INPUT_PRIMITIVES:
            case GL_CLIPPING_OUTPUT_PRIMITIVES:
                return true;
            case GL_TESS_CONTROL_SHADER_PATCHES:
            case GL_TESS_EVALUATION_SHADER_INVOCATIONS:
                return AdvertisesTessellationShaderExtension();
            default:
                return false;
            }
        }

        Bool TimerQueryDisabled() {
            return MG_Config::Features.DisableTimerQuery;
        }

        void RecordQueryError(ErrorCode code, const char* function, const char* message) {
            MG_State::pGLContext->RecordError(code, MakeUnique<GenericErrorInfo>("MG_Impl/GLImpl", function, message));
        }

        // Callers must hold g_queryObjectsMutex.
        QueryObject* FindQueryObjectLocked(GLuint id) {
            auto& objects = Queries().objects;
            const auto it = objects.find(id);
            return it != objects.end() ? &it->second : nullptr;
        }

        // Callers must hold g_queryObjectsMutex. Releases the backend handle
        // (if any) and clears any cached result, so the object can be reused.
        void ResetQueryObjectLocked(QueryObject* queryObject) {
            if (queryObject->backendHandle) {
                if (const auto deleteBackendQuery = MG_Backend::gBackendFunctionsTable.GL.DeleteBackendQuery) {
                    deleteBackendQuery(queryObject->backendHandle);
                }
                queryObject->backendHandle = nullptr;
            }
            queryObject->active = false;
            queryObject->ended = false;
            queryObject->resultCached = false;
            queryObject->cachedResult = 0;
        }

        // Callers must hold g_queryObjectsMutex.
        void EndTimeElapsedQueryLocked(QueryObject* queryObject) {
            const auto endTimeElapsedQuery = MG_Backend::gBackendFunctionsTable.GL.EndTimeElapsedQuery;
            if (endTimeElapsedQuery && queryObject->backendHandle) {
                endTimeElapsedQuery(queryObject->backendHandle);
            }
            queryObject->active = false;
            queryObject->ended = true;
            Queries().timeElapsed = 0;
        }

        // The CPU accounting counter a transform feedback query target reads: what the capture
        // buffers took for GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, and everything the capture
        // stage assembled - a paused span included - for GL_PRIMITIVES_GENERATED. One counter
        // for both targets would report the clamped written count as the generated one.
        Uint64 TransformFeedbackCounterForTarget(GLenum target) {
            return target == GL_PRIMITIVES_GENERATED ? MG_State::pGLContext->GetTransformFeedbackGeneratedCounter()
                                                     : MG_State::pGLContext->GetTransformFeedbackPrimitiveCounter();
        }

        // The span's CPU accounting delta. Saturating: a snapshot left above its counter (a
        // context switch between Begin and End, a counter that never moved) would otherwise
        // wrap to 2^64-1, which GetQueryObjectuiv hands the app as 4294967295.
        Uint64 TransformFeedbackCpuResult(const QueryObject* queryObject) {
            const Uint64 counter = TransformFeedbackCounterForTarget(queryObject->target);
            return counter > queryObject->counterSnapshot ? counter - queryObject->counterSnapshot : 0;
        }

        // Whether this ended span's result should come from the CPU accounting rather than from
        // the backend query it also ran. Three conditions, all necessary:
        //   * the backend asked for it (DirectGLES, whose ES driver counter is the unreliable
        //     one; DirectVulkan never sets the bit and so is untouched by any of this);
        //   * the target is PRIMITIVES_WRITTEN. GL_PRIMITIVES_GENERATED counts primitives
        //     whether or not a capture is active, and the accounting only ever sees capture
        //     draws, so the backend's counter is the more complete answer there;
        //   * the span was fully accounted: at least one capture draw reached the accounting
        //     and no draw required driver-side counting.
        Bool PrefersCpuTransformFeedbackResult(const QueryObject* queryObject) {
            if (!MG_Backend::gBackendFunctionsTable.GL.PrefersCpuXfbPrimitiveAccounting) return false;
            if (queryObject->target != GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN) return false;
            if (MG_State::pGLContext->GetTransformFeedbackUnaccountedDraws() != queryObject->unaccountedDrawSnapshot) {
                return false;
            }
            return MG_State::pGLContext->GetTransformFeedbackAccountedCaptureDraws() !=
                   queryObject->accountedCaptureDrawSnapshot;
        }

        // Shared GetQueryObject* implementation. Returns false when an error
        // was recorded and no value should be written back. `outValueProduced`, when given,
        // additionally distinguishes "succeeded with a value" from "succeeded but the result is not
        // ready" - the GL_QUERY_RESULT_NO_WAIT case, where GL_ARB_query_buffer_object says the
        // destination is left alone rather than written with a placeholder.
        Bool GetQueryObjectValue(GLuint id, GLenum pname, const char* function, Uint64& outValue,
                                 Bool* outValueProduced = nullptr) {
            if (outValueProduced) *outValueProduced = true;
            const std::lock_guard<std::mutex> lock(g_queryObjectsMutex);
            auto* queryObject = FindQueryObjectLocked(id);
            if (!queryObject) {
                RecordQueryError(ErrorCode::InvalidOperation, function, "Query object does not exist.");
                return false;
            }
            if (queryObject->active) {
                RecordQueryError(ErrorCode::InvalidOperation, function, "Query object is still active.");
                return false;
            }

            switch (pname) {
            case GL_QUERY_TARGET:
                // The target a query was begun with (or created with, for glCreateQueries) - state
                // the object has carried all along, GL 4.6 core table 23.35.
                outValue = queryObject->target;
                return true;
            case GL_QUERY_RESULT_NO_WAIT: {
                if (queryObject->resultCached) {
                    outValue = queryObject->cachedResult;
                    return true;
                }
                Uint64 result = 0;
                const auto getQueryResult64 = MG_Backend::gBackendFunctionsTable.GL.GetQueryResult64;
                const auto available = MG_Backend::gBackendFunctionsTable.GL.IsQueryResultAvailable;
                if (queryObject->backendHandle && getQueryResult64 &&
                    ((available && !available(queryObject->backendHandle)) ||
                     !getQueryResult64(queryObject->backendHandle, /*wait=*/false, &result))) {
                    // Not ready. The whole point of the no-wait form is that the caller's
                    // destination keeps whatever it already held.
                    if (outValueProduced) *outValueProduced = false;
                    outValue = 0;
                    return true;
                }
                if (queryObject->target == GL_ANY_SAMPLES_PASSED ||
                    queryObject->target == GL_ANY_SAMPLES_PASSED_CONSERVATIVE) {
                    result = result != 0 ? 1 : 0;
                }
                if (queryObject->backendHandle) {
                    if (const auto deleteBackendQuery = MG_Backend::gBackendFunctionsTable.GL.DeleteBackendQuery) {
                        deleteBackendQuery(queryObject->backendHandle);
                    }
                    queryObject->backendHandle = nullptr;
                }
                queryObject->cachedResult = result;
                queryObject->resultCached = true;
                outValue = result;
                return true;
            }
            case GL_QUERY_RESULT_AVAILABLE: {
                if (queryObject->resultCached || !queryObject->backendHandle) {
                    outValue = 1;
                    return true;
                }
                const auto isQueryResultAvailable = MG_Backend::gBackendFunctionsTable.GL.IsQueryResultAvailable;
                outValue = (!isQueryResultAvailable || isQueryResultAvailable(queryObject->backendHandle)) ? 1 : 0;
                return true;
            }
            case GL_QUERY_RESULT: {
                if (queryObject->resultCached) {
                    outValue = queryObject->cachedResult;
                    return true;
                }
                Uint64 result = 0;
                if (queryObject->backendHandle) {
                    const auto getQueryResult64 = MG_Backend::gBackendFunctionsTable.GL.GetQueryResult64;
                    if (getQueryResult64 && !getQueryResult64(queryObject->backendHandle, /*wait=*/true, &result)) {
                        // The backend could not produce the result YET (e.g. a
                        // Vulkan wait refusing to block on a not-yet-submitted
                        // frame serial). Per the documented no-stall tradeoff
                        // this call reads 0, but the value is NOT cached and
                        // the backend handle is kept, so a later AVAILABLE
                        // poll / RESULT read still produces the real value.
                        outValue = 0;
                        return true;
                    }
                    // ANY_SAMPLES_PASSED* report a boolean.
                    if (queryObject->target == GL_ANY_SAMPLES_PASSED ||
                        queryObject->target == GL_ANY_SAMPLES_PASSED_CONSERVATIVE) {
                        result = result != 0 ? 1 : 0;
                    }
                    // Final value produced (or no GetQueryResult64 hook: the
                    // query degrades to a zero result); the backend handle is
                    // consumed and the value cached for later reads.
                    if (const auto deleteBackendQuery = MG_Backend::gBackendFunctionsTable.GL.DeleteBackendQuery) {
                        deleteBackendQuery(queryObject->backendHandle);
                    }
                    queryObject->backendHandle = nullptr;
                }
                queryObject->cachedResult = result;
                queryObject->resultCached = true;
                outValue = result;
                return true;
            }
            default:
                RecordQueryError(ErrorCode::InvalidEnum, function, "Unsupported query object parameter.");
                return false;
            }
        }

        template <typename T>
        void ReadQuery(GLuint id, GLenum pname, T* params, const SharedPtr<MG_State::GLState::BufferObject>& buffer,
                       GLintptr offset, const char* function) {
            if (buffer &&
                (offset < 0 || static_cast<SizeT>(offset) + sizeof(T) > buffer->GetSize() ||
                 (buffer->IsMapped() && !(buffer->GetMappingAccess() & BufferMappingAccessBit::Persistent)))) {
                RecordQueryError(ErrorCode::InvalidOperation, function, "Invalid query buffer destination.");
                return;
            }
            Uint64 value = 0;
            Bool produced = false;
            if (!GetQueryObjectValue(id, pname, function, value, &produced) || !produced) return;
            if constexpr (std::is_same_v<T, GLint>) value = std::min<Uint64>(value, INT_MAX);
            T result = static_cast<T>(value);
            if (buffer)
                buffer->UploadSubData({&result, sizeof(T)}, static_cast<SizeT>(offset));
            else if (params)
                *params = result;
        }

        template <typename T>
        void GetQueryBufferObject(GLuint id, GLuint buffer, GLenum pname, GLintptr offset, const char* function) {
            if (offset < 0) {
                RecordQueryError(ErrorCode::InvalidValue, function, "Offset cannot be negative.");
                return;
            }
            const auto& object = MG_State::pGLContext->GetBufferObject(buffer);
            if (!object) {
                RecordQueryError(ErrorCode::InvalidOperation, function, "Buffer object does not exist.");
                return;
            }
            ReadQuery<T>(id, pname, nullptr, object, offset, function);
        }

        template <typename T>
        void GetQueryObject(GLuint id, GLenum pname, T* params, const char* function) {
            const auto& buffer = MG_State::pGLContext->GetBufferBindingSlot(BufferTarget::Query).GetBoundObject();
            ReadQuery(id, pname, params, buffer, reinterpret_cast<GLintptr>(params), function);
        }
    } // namespace

    void GenQueries(GLsizei n, GLuint* ids) {
        if (n < 0) {
            RecordQueryError(ErrorCode::InvalidValue, __FUNCTION__, "n cannot be negative.");
            return;
        }
        if (!ids) {
            return;
        }
        const std::lock_guard<std::mutex> lock(g_queryObjectsMutex);
        for (GLsizei i = 0; i < n; ++i) {
            auto& state = Queries();
            while (!state.nextId || state.objects.find(state.nextId) != state.objects.end())
                ++state.nextId;
            const GLuint id = state.nextId++;
            auto* queryObject = &state.objects[id];
            queryObject->id = id;
            ids[i] = id;
        }
    }

    // glCreateQueries differs from glGenQueries in creating the objects outright, with their
    // target already fixed and the rest of their state at the defaults (GL 4.6 core 4.2.1).
    void CreateQueries(GLenum target, GLsizei n, GLuint* ids) {
        switch (target) {
        case GL_SAMPLES_PASSED:
        case GL_ANY_SAMPLES_PASSED:
        case GL_ANY_SAMPLES_PASSED_CONSERVATIVE:
        case GL_TIME_ELAPSED:
        case GL_TIMESTAMP:
        case GL_PRIMITIVES_GENERATED:
        case GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN:
            break;
        default:
            RecordQueryError(ErrorCode::InvalidEnum, __FUNCTION__, "Query target is not accepted.");
            return;
        }
        if (n < 0) {
            RecordQueryError(ErrorCode::InvalidValue, __FUNCTION__, "n cannot be negative.");
            return;
        }
        if (!ids) {
            return;
        }
        const std::lock_guard<std::mutex> lock(g_queryObjectsMutex);
        for (GLsizei i = 0; i < n; ++i) {
            auto& state = Queries();
            while (!state.nextId || state.objects.find(state.nextId) != state.objects.end())
                ++state.nextId;
            const GLuint id = state.nextId++;
            auto* queryObject = &state.objects[id];
            queryObject->id = id;
            queryObject->target = target;
            queryObject->created = true;
            ids[i] = id;
        }
    }

    void DeleteQueries(GLsizei n, const GLuint* ids) {
        if (n < 0) {
            RecordQueryError(ErrorCode::InvalidValue, __FUNCTION__, "n cannot be negative.");
            return;
        }
        if (!ids) {
            return;
        }
        const std::lock_guard<std::mutex> lock(g_queryObjectsMutex);
        for (GLsizei i = 0; i < n; ++i) {
            auto& objects = Queries().objects;
            const auto it = objects.find(ids[i]);
            if (it == objects.end()) {
                continue; // unknown ids are silently ignored
            }
            QueryObject* queryObject = &it->second;
            if (queryObject->active) {
                // Implicitly end before deletion, releasing the matching active slot.
                if (queryObject->target == GL_SAMPLES_PASSED || queryObject->target == GL_ANY_SAMPLES_PASSED ||
                    queryObject->target == GL_ANY_SAMPLES_PASSED_CONSERVATIVE) {
                    if (const auto endOcclusionQuery = MG_Backend::gBackendFunctionsTable.GL.EndOcclusionQuery;
                        endOcclusionQuery && queryObject->backendHandle) {
                        endOcclusionQuery(queryObject->backendHandle);
                    }
                    queryObject->active = false;
                    Queries().samplesPassed = 0;
                } else if (IsPipelineStatisticsQueryTarget(queryObject->target)) {
                    queryObject->active = false;
                    Queries().pipelineStatistics[queryObject->target] = 0;
                } else if (queryObject->target == GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN ||
                           queryObject->target == GL_PRIMITIVES_GENERATED) {
                    if (const auto end = MG_Backend::gBackendFunctionsTable.GL.EndXfbPrimitivesQuery;
                        end && queryObject->backendHandle)
                        end(queryObject->backendHandle);
                    queryObject->active = false;
                    (queryObject->target == GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN ? Queries().primitivesWritten
                                                                                     : Queries().primitivesGenerated) =
                        0;
                } else {
                    EndTimeElapsedQueryLocked(queryObject);
                }
            }
            if (queryObject->backendHandle) {
                if (const auto deleteBackendQuery = MG_Backend::gBackendFunctionsTable.GL.DeleteBackendQuery) {
                    deleteBackendQuery(queryObject->backendHandle);
                }
                queryObject->backendHandle = nullptr;
            }
            objects.erase(it);
        }
    }

    GLboolean IsQuery(GLuint id) {
        if (id == 0) {
            return GL_FALSE;
        }
        const std::lock_guard<std::mutex> lock(g_queryObjectsMutex);
        // A name from glGenQueries is not yet a query object: it becomes one when it is first
        // used with BeginQuery/QueryCounter (which is what a non-zero target records), or
        // immediately if it came from glCreateQueries.
        const auto* queryObject = FindQueryObjectLocked(id);
        return (queryObject != nullptr && (queryObject->created || queryObject->target != 0)) ? GL_TRUE : GL_FALSE;
    }

    void BeginQuery(GLenum target, GLuint id) {
        const Bool isTransformFeedbackQuery =
            target == GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN || target == GL_PRIMITIVES_GENERATED;
        const Bool isOcclusionQuery = (target == GL_SAMPLES_PASSED || target == GL_ANY_SAMPLES_PASSED ||
                                       target == GL_ANY_SAMPLES_PASSED_CONSERVATIVE) &&
                                      (MG_Backend::gBackendFunctionsTable.GL.BeginOcclusionQuery != nullptr);
        const Bool isPipelineStatisticsQuery = IsPipelineStatisticsQueryTarget(target);
        if (target != GL_TIME_ELAPSED && !isTransformFeedbackQuery && !isOcclusionQuery && !isPipelineStatisticsQuery) {
            // GL_TIMESTAMP is not a valid BeginQuery target; the occlusion targets
            // need backend support.
            RecordQueryError(ErrorCode::InvalidEnum, __FUNCTION__, "Query target is not supported.");
            return;
        }
        if (id == 0) {
            RecordQueryError(ErrorCode::InvalidOperation, __FUNCTION__, "Query id 0 cannot be used.");
            return;
        }
        const std::lock_guard<std::mutex> lock(g_queryObjectsMutex);
        auto* queryObject = FindQueryObjectLocked(id);
        if (!queryObject) {
            RecordQueryError(ErrorCode::InvalidOperation, __FUNCTION__, "Query object does not exist.");
            return;
        }
        GLuint& activeQueryId =
            isPipelineStatisticsQuery
                ? Queries().pipelineStatistics[target]
                : (isTransformFeedbackQuery
                       ? (target == GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN ? Queries().primitivesWritten
                                                                             : Queries().primitivesGenerated)
                       : (isOcclusionQuery ? Queries().samplesPassed : Queries().timeElapsed));
        if (activeQueryId != 0) {
            RecordQueryError(ErrorCode::InvalidOperation, __FUNCTION__, "A query is already active on this target.");
            return;
        }
        if (queryObject->active) {
            RecordQueryError(ErrorCode::InvalidOperation, __FUNCTION__, "Query object is already active.");
            return;
        }
        if (queryObject->target != 0 && queryObject->target != target) {
            RecordQueryError(ErrorCode::InvalidOperation, __FUNCTION__,
                             "Query object was already used with a different target.");
            return;
        }

        ResetQueryObjectLocked(queryObject); // discard any previous result
        queryObject->target = target;
        queryObject->active = true;
        if (isPipelineStatisticsQuery) {
            // Nothing to start: the counter is uninstrumented and GL_QUERY_COUNTER_BITS says so.
            // The object still becomes a real, target-latched query so every other rule about it
            // (re-use with another target, double-begin, EndQuery pairing) keeps holding.
        } else if (isTransformFeedbackQuery) {
            // Prefer real GPU transform-feedback queries (exact with geometry shaders);
            // the CPU accounting delta stays as the fallback when the backend lacks them.
            const Bool xfbQuerySupported = (MG_Backend::gBackendFunctionsTable.GL.BeginXfbPrimitivesQuery != nullptr);
            const auto beginXfbPrimitivesQuery = MG_Backend::gBackendFunctionsTable.GL.BeginXfbPrimitivesQuery;
            queryObject->backendHandle =
                xfbQuerySupported ? beginXfbPrimitivesQuery(target == GL_PRIMITIVES_GENERATED) : nullptr;
            queryObject->counterSnapshot = TransformFeedbackCounterForTarget(target);
            queryObject->accountedCaptureDrawSnapshot =
                MG_State::pGLContext->GetTransformFeedbackAccountedCaptureDraws();
            queryObject->unaccountedDrawSnapshot = MG_State::pGLContext->GetTransformFeedbackUnaccountedDraws();
        } else if (isOcclusionQuery) {
            queryObject->backendHandle = MG_Backend::gBackendFunctionsTable.GL.BeginOcclusionQuery();
        } else {
            const Bool timerQuerySupported = (MG_Backend::gBackendFunctionsTable.GL.BeginTimeElapsedQuery != nullptr);
            const auto beginTimeElapsedQuery = MG_Backend::gBackendFunctionsTable.GL.BeginTimeElapsedQuery;
            queryObject->backendHandle =
                (!TimerQueryDisabled() && timerQuerySupported) ? beginTimeElapsedQuery() : nullptr;
        }
        activeQueryId = id;
    }

    void EndQuery(GLenum target) {
        const Bool isTransformFeedbackQuery =
            target == GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN || target == GL_PRIMITIVES_GENERATED;
        const Bool isOcclusionQuery = (target == GL_SAMPLES_PASSED || target == GL_ANY_SAMPLES_PASSED ||
                                       target == GL_ANY_SAMPLES_PASSED_CONSERVATIVE) &&
                                      (MG_Backend::gBackendFunctionsTable.GL.BeginOcclusionQuery != nullptr);
        const Bool isPipelineStatisticsQuery = IsPipelineStatisticsQueryTarget(target);
        if (target != GL_TIME_ELAPSED && !isTransformFeedbackQuery && !isOcclusionQuery && !isPipelineStatisticsQuery) {
            RecordQueryError(ErrorCode::InvalidEnum, __FUNCTION__, "Query target is not supported.");
            return;
        }
        const std::lock_guard<std::mutex> lock(g_queryObjectsMutex);
        GLuint& activeQueryId =
            isPipelineStatisticsQuery
                ? Queries().pipelineStatistics[target]
                : (isTransformFeedbackQuery
                       ? (target == GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN ? Queries().primitivesWritten
                                                                             : Queries().primitivesGenerated)
                       : (isOcclusionQuery ? Queries().samplesPassed : Queries().timeElapsed));
        if (activeQueryId == 0) {
            RecordQueryError(ErrorCode::InvalidOperation, __FUNCTION__, "No query is active on this target.");
            return;
        }
        auto* queryObject = FindQueryObjectLocked(activeQueryId);
        if (!queryObject) {
            activeQueryId = 0; // should not happen; keep state consistent
            return;
        }
        if (isPipelineStatisticsQuery) {
            // The result is a definite zero rather than an unread backend handle, so a later
            // GetQueryObject* answers immediately and never waits on something that was never
            // started. GL_QUERY_COUNTER_BITS = 0 is what marks that zero indeterminate.
            queryObject->cachedResult = 0;
            queryObject->resultCached = true;
            queryObject->active = false;
            queryObject->ended = true;
            activeQueryId = 0;
            return;
        }
        if (isTransformFeedbackQuery) {
            if (queryObject->backendHandle) {
                if (const auto endXfbPrimitivesQuery = MG_Backend::gBackendFunctionsTable.GL.EndXfbPrimitivesQuery) {
                    endXfbPrimitivesQuery(queryObject->backendHandle);
                }
            }
            // A backend query that is not going to be read is released here, not left to be
            // collected later: the span is over, the driver object has nothing left to say.
            // Ending it first is what makes that legal.
            if (!queryObject->backendHandle || PrefersCpuTransformFeedbackResult(queryObject)) {
                if (queryObject->backendHandle) {
                    if (const auto deleteBackendQuery = MG_Backend::gBackendFunctionsTable.GL.DeleteBackendQuery) {
                        deleteBackendQuery(queryObject->backendHandle);
                    }
                    queryObject->backendHandle = nullptr;
                }
                queryObject->cachedResult = TransformFeedbackCpuResult(queryObject);
                queryObject->resultCached = true;
            }
            // Otherwise the result comes from the GPU query at read time.
            queryObject->active = false;
            queryObject->ended = true;
            activeQueryId = 0;
            return;
        }
        if (isOcclusionQuery) {
            if (const auto endOcclusionQuery = MG_Backend::gBackendFunctionsTable.GL.EndOcclusionQuery;
                endOcclusionQuery && queryObject->backendHandle) {
                endOcclusionQuery(queryObject->backendHandle);
            }
            queryObject->active = false;
            queryObject->ended = true;
            activeQueryId = 0;
            return;
        }
        EndTimeElapsedQueryLocked(queryObject);
    }

    void QueryCounter(GLuint id, GLenum target) {
        if (target != GL_TIMESTAMP) {
            RecordQueryError(ErrorCode::InvalidEnum, __FUNCTION__, "QueryCounter target must be GL_TIMESTAMP.");
            return;
        }
        if (id == 0) {
            RecordQueryError(ErrorCode::InvalidOperation, __FUNCTION__, "Query id 0 cannot be used.");
            return;
        }
        const std::lock_guard<std::mutex> lock(g_queryObjectsMutex);
        auto* queryObject = FindQueryObjectLocked(id);
        if (!queryObject) {
            RecordQueryError(ErrorCode::InvalidOperation, __FUNCTION__, "Query object does not exist.");
            return;
        }
        if (queryObject->active) {
            RecordQueryError(ErrorCode::InvalidOperation, __FUNCTION__, "Query object is currently active.");
            return;
        }
        if (queryObject->target != 0 && queryObject->target != target) {
            RecordQueryError(ErrorCode::InvalidOperation, __FUNCTION__,
                             "Query object was already used with a different target.");
            return;
        }

        ResetQueryObjectLocked(queryObject); // discard any previous result
        queryObject->target = target;
        const Bool timerQuerySupported = (MG_Backend::gBackendFunctionsTable.GL.QueryCounterTimestamp != nullptr);
        const auto queryCounterTimestamp =
            timerQuerySupported ? MG_Backend::gBackendFunctionsTable.GL.QueryCounterTimestamp : nullptr;
        queryObject->backendHandle =
            (!TimerQueryDisabled() && queryCounterTimestamp) ? queryCounterTimestamp() : nullptr;
        queryObject->ended = true;
    }

    void BeginConditionalRender(GLuint id, GLenum mode) {
        // GL 4.6 core 10.9's eight modes. The _INVERTED half flips the sense of the predicate;
        // the BY_REGION half only narrows WHERE an implementation is permitted to discard, so
        // treating it as its whole-framebuffer sibling is what an implementation without region
        // granularity does. The _NO_WAIT half is a permission to render rather than stall, not an
        // obligation - see the resolve below.
        Bool inverted = false;
        switch (mode) {
        case GL_QUERY_WAIT:
        case GL_QUERY_NO_WAIT:
        case GL_QUERY_BY_REGION_WAIT:
        case GL_QUERY_BY_REGION_NO_WAIT:
            inverted = false;
            break;
        case GL_QUERY_WAIT_INVERTED:
        case GL_QUERY_NO_WAIT_INVERTED:
        case GL_QUERY_BY_REGION_WAIT_INVERTED:
        case GL_QUERY_BY_REGION_NO_WAIT_INVERTED:
            inverted = true;
            break;
        default:
            RecordQueryError(ErrorCode::InvalidEnum, __FUNCTION__, "mode is not a conditional render mode.");
            return;
        }

        if (MG_State::pGLContext->IsConditionalRenderActive()) {
            RecordQueryError(ErrorCode::InvalidOperation, __FUNCTION__, "Conditional rendering is already active.");
            return;
        }

        {
            const std::lock_guard<std::mutex> lock(g_queryObjectsMutex);
            const auto* queryObject = FindQueryObjectLocked(id);
            // A generated NAME is not yet a query object; it becomes one at its first use with a
            // target (the same rule glIsQuery answers by).
            if (!queryObject || (!queryObject->created && queryObject->target == 0)) {
                RecordQueryError(ErrorCode::InvalidValue, __FUNCTION__, "id is not the name of a query object.");
                return;
            }
            if (queryObject->active) {
                RecordQueryError(ErrorCode::InvalidOperation, __FUNCTION__, "The query object is still active.");
                return;
            }
            if (queryObject->target != GL_SAMPLES_PASSED && queryObject->target != GL_ANY_SAMPLES_PASSED &&
                queryObject->target != GL_ANY_SAMPLES_PASSED_CONSERVATIVE) {
                RecordQueryError(ErrorCode::InvalidOperation, __FUNCTION__,
                                 "Conditional rendering requires an occlusion query object.");
                return;
            }
        }

        // Resolve once for the whole block. An unavailable NO_WAIT predicate lets
        // rendering proceed, including in inverted modes.
        const Bool noWait = mode == GL_QUERY_NO_WAIT || mode == GL_QUERY_BY_REGION_NO_WAIT ||
                            mode == GL_QUERY_NO_WAIT_INVERTED || mode == GL_QUERY_BY_REGION_NO_WAIT_INVERTED;
        Uint64 samplesPassed = 0;
        Bool produced = false;
        if (!GetQueryObjectValue(id, noWait ? GL_QUERY_RESULT_NO_WAIT : GL_QUERY_RESULT, __FUNCTION__, samplesPassed,
                                 &produced))
            return;
        const Bool passed = samplesPassed != 0;
        MG_State::pGLContext->BeginConditionalRender(id, mode, produced && (inverted ? passed : !passed));
    }

    void EndConditionalRender() {
        if (!MG_State::pGLContext->IsConditionalRenderActive()) {
            RecordQueryError(ErrorCode::InvalidOperation, __FUNCTION__, "Conditional rendering is not active.");
            return;
        }
        MG_State::pGLContext->EndConditionalRender();
    }

    void GetQueryiv(GLenum target, GLenum pname, GLint* params) {
        if (!params) {
            return;
        }
        switch (pname) {
        case GL_CURRENT_QUERY: {
            const std::lock_guard<std::mutex> lock(g_queryObjectsMutex);
            switch (target) {
            case GL_TIME_ELAPSED:
                *params = static_cast<GLint>(Queries().timeElapsed);
                break;
            case GL_SAMPLES_PASSED:
            case GL_ANY_SAMPLES_PASSED:
            case GL_ANY_SAMPLES_PASSED_CONSERVATIVE:
                *params = static_cast<GLint>(Queries().samplesPassed);
                break;
            case GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN:
                *params = static_cast<GLint>(Queries().primitivesWritten);
                break;
            case GL_PRIMITIVES_GENERATED:
                *params = static_cast<GLint>(Queries().primitivesGenerated);
                break;
            default:
                if (IsPipelineStatisticsQueryTarget(target)) {
                    const auto it = Queries().pipelineStatistics.find(target);
                    *params = it != Queries().pipelineStatistics.end() ? static_cast<GLint>(it->second) : 0;
                } else {
                    *params = 0;
                }
                break;
            }
            return;
        }
        case GL_QUERY_COUNTER_BITS: {
            // 64 bits are advertised only while the live backend can actually
            // time: IsTimerQuerySupported is the dynamic truth (extension /
            // entry points / timestamp valid bits at call time, not at table
            // init), and the MOBILEGL_DISABLE_TIMERQUERY kill switch always
            // wins.
            if (IsPipelineStatisticsQueryTarget(target)) {
                // Zero: GL 4.6 core 4.2.1's way of saying the counter is not implemented and its
                // results are indeterminate. The conformance suite reads exactly this and skips
                // the functional half of each such target, which is the outcome an uninstrumented
                // counter should produce.
                *params = 0;
                return;
            }
            if (target == GL_SAMPLES_PASSED || target == GL_ANY_SAMPLES_PASSED ||
                target == GL_ANY_SAMPLES_PASSED_CONSERVATIVE) {
                const Bool occlusionSupported = (MG_Backend::gBackendFunctionsTable.GL.BeginOcclusionQuery != nullptr);
                *params = occlusionSupported ? (target == GL_SAMPLES_PASSED ? 32 : 1) : 0;
                return;
            }
            const Bool timerTarget = target == GL_TIME_ELAPSED || target == GL_TIMESTAMP;
            const auto isTimerQuerySupported = MG_Backend::gBackendFunctionsTable.GL.IsTimerQuerySupported;
            const Bool supported =
                timerTarget && !TimerQueryDisabled() && isTimerQuerySupported && isTimerQuerySupported();
            *params = supported ? 64 : 0;
            return;
        }
        default:
            RecordQueryError(ErrorCode::InvalidEnum, __FUNCTION__, "Unsupported query parameter.");
            return;
        }
    }

    void GetQueryBufferObjectiv(GLuint id, GLuint buffer, GLenum pname, GLintptr offset) {
        GetQueryBufferObject<GLint>(id, buffer, pname, offset, __FUNCTION__);
    }

    void GetQueryBufferObjectuiv(GLuint id, GLuint buffer, GLenum pname, GLintptr offset) {
        GetQueryBufferObject<GLuint>(id, buffer, pname, offset, __FUNCTION__);
    }

    void GetQueryBufferObjecti64v(GLuint id, GLuint buffer, GLenum pname, GLintptr offset) {
        GetQueryBufferObject<GLint64>(id, buffer, pname, offset, __FUNCTION__);
    }

    void GetQueryBufferObjectui64v(GLuint id, GLuint buffer, GLenum pname, GLintptr offset) {
        GetQueryBufferObject<GLuint64>(id, buffer, pname, offset, __FUNCTION__);
    }

    void GetQueryObjectiv(GLuint id, GLenum pname, GLint* params) {
        GetQueryObject(id, pname, params, __FUNCTION__);
    }

    void GetQueryObjectuiv(GLuint id, GLenum pname, GLuint* params) {
        GetQueryObject(id, pname, params, __FUNCTION__);
    }

    void GetQueryObjecti64v(GLuint id, GLenum pname, GLint64* params) {
        GetQueryObject(id, pname, params, __FUNCTION__);
    }

    void GetQueryObjectui64v(GLuint id, GLenum pname, GLuint64* params) {
        GetQueryObject(id, pname, params, __FUNCTION__);
    }

    namespace {
        Bool IsPerVertexStreamQueryTarget(GLenum target) {
            return target == GL_PRIMITIVES_GENERATED || target == GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN;
        }

        // The indexed query entry points differ from the plain ones only in the vertex
        // stream they address (GL 4.6 core 4.2.1): index must be below GL_MAX_VERTEX_STREAMS
        // for the two transform feedback targets and zero for every other target. MobileGL
        // implements ONE vertex stream, so both bounds are 1 and a valid call is always index 0 -
        // which is what makes the three forwards below equivalent to the unindexed entry points.
        //
        // THAT EQUIVALENCE IS THE WHOLE JUSTIFICATION, and it is read out of the getter rather
        // than assumed: the moment GL_MAX_VERTEX_STREAMS answers more than one, index 1..3 starts
        // reaching EndQueryIndexed and GetQueryIndexediv, which resolve the active query from
        // per-TARGET globals and would end - or report - a query begun on a different stream.
        // Raising that limit therefore means giving each active query a stream index and
        // comparing it here, not just changing the number.
        Bool ValidateQueryStreamIndex(const char* function, GLenum target, GLuint index) {
            const Bool perStreamTarget = IsPerVertexStreamQueryTarget(target);
            GLint maxVertexStreams = 1;
            if (perStreamTarget) {
                GetIntegerv(GL_MAX_VERTEX_STREAMS, &maxVertexStreams);
            }
            if (index < static_cast<GLuint>(std::max(maxVertexStreams, 1))) {
                return true;
            }
            RecordQueryError(ErrorCode::InvalidValue, function,
                             perStreamTarget ? "index is not less than GL_MAX_VERTEX_STREAMS."
                                             : "index must be zero for this query target.");
            return false;
        }

    } // namespace

    void BeginQueryIndexed(GLenum target, GLuint index, GLuint id) {
        if (!ValidateQueryStreamIndex(__FUNCTION__, target, index)) return;
        BeginQuery(target, id);
    }

    void EndQueryIndexed(GLenum target, GLuint index) {
        if (!ValidateQueryStreamIndex(__FUNCTION__, target, index)) return;
        EndQuery(target);
    }

    void GetQueryIndexediv(GLenum target, GLuint index, GLenum pname, GLint* params) {
        if (!ValidateQueryStreamIndex(__FUNCTION__, target, index)) return;
        GetQueryiv(target, pname, params);
    }

    void DestroyAllQueryObjects() {
        // Drop backend handles before the function table is replaced, including contexts
        // still held by an EGL thread or a test fixture.
        Vector<SharedPtr<QueryState>> retired;
        {
            const std::lock_guard lock(g_queryObjectsMutex);
            for (const auto& weak : g_queryContexts)
                if (auto context = weak.lock()) retired.push_back(Move(context->Queries()));
            g_queryContexts.clear();
        }
    }
} // namespace MobileGL::MG_Impl::GLImpl
