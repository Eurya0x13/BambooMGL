// MobileGL - MobileGL/MG_Backend/DirectGLES/DirectGLESBuffers.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "DirectGLESInternal.h"

namespace MobileGL::MG_Backend::DirectGLES {
    namespace BufferImpl {
        // True from a draw or dispatch that ran with a storage buffer bound until the next
        // barrier that orders storage-buffer writes. Every bound storage point counts as written,
        // the client's own conservative set (see serverGpuWritten below).
        //
        // WHAT IT IS FOR: two dispatches with no barrier between them that write DIFFERENT
        // components of one vector in the same storage buffer. GL leaves the two unordered, which
        // allows them to run concurrently, but every write still lands - they are separate memory
        // locations. A driver that stores a vector component as a read-modify-write of the whole
        // vector loses one of them instead: KHR-GL43.shader_storage_buffer_object.
        // advanced-switchBuffers-cs writes digest.x .. digest.w of one uvec4 from four
        // back-to-back dispatches and read back a zero component in 8 runs of 20 on Adreno (0 of
        // 20 with a storage barrier between the dispatches, 0 of 20 with uint[4]). The fix is the
        // barrier the application did not owe: PrepareForCompute issues it when the previous
        // shader work may have written a storage buffer and nothing ordered those writes since.
        //
        // Compute only. A dispatch that follows a dispatch is the shape the test has and the one
        // a driver may overlap; draws keep their own ordering and are not taxed, they only SET
        // the flag here - one store in the walk that already visits every bound point.
        Bool g_shaderStorageWritesUnordered = false;

        static void BindBufferPoint(const BindingSlotRange1D<MG_State::GLState::BufferObject>& point, GLenum target,
                                    Uint index) {
            auto* buffer = point.GetBoundObject().get();
            auto* resource = FindBufferResource(buffer);
            if (!IsBufferDrawClean(buffer, resource)) resource = EnsureBufferResource(buffer);
            if (!resource || !resource->id) {
                BindBufferBaseCached(target, index, 0);
                return;
            }
            if (!point.HasExplicitRange()) {
                BindBufferBaseCached(target, index, resource->id);
                return;
            }
            const auto range = point.GetRange();
            const SizeT start = std::min(range.start, resource->storageSize);
            const SizeT end = std::min(range.end, resource->storageSize);
            if (end > start)
                BindBufferRangeCached(target, index, resource->id, start, end - start);
            else
                BindBufferBaseCached(target, index, 0);
        }

        void SyncBufferBindingPoints(BufferTarget target, GLenum glTarget) {
            auto& context = *MG_State::pGLContext;
            SizeT end = context.GetTouchedBufferBindingPointCount(target);
            if (target == BufferTarget::Uniform && g_GLESCapabilities.MaxUniformBufferBindings > 0)
                end = std::min(end, static_cast<SizeT>(g_GLESCapabilities.MaxUniformBufferBindings));
            for (Uint index = 0; index < end; ++index) {
                const auto& point = context.GetBufferBindingPoint(target, index);
                BindBufferPoint(point, glTarget, index);
                if (target == BufferTarget::ShaderStorage && point.GetBoundObject())
                    g_shaderStorageWritesUnordered = true;
            }
        }

        void SyncAtomicCounterBuffers(const Vector<Int>& glBindings, Int esslBindingTop) {
            auto& context = *MG_State::pGLContext;
            for (const Int binding : glBindings) {
                const Int esslBinding = esslBindingTop - binding;
                if (binding < 0 || esslBinding < 0) continue;
                if (static_cast<SizeT>(binding) >=
                    context.GetTouchedBufferBindingPointCount(BufferTarget::AtomicCounter)) {
                    BindBufferBaseCached(GL_SHADER_STORAGE_BUFFER, esslBinding, 0);
                    continue;
                }
                BindBufferPoint(context.GetBufferBindingPoint(BufferTarget::AtomicCounter, binding),
                                GL_SHADER_STORAGE_BUFFER, esslBinding);
            }
        }
    } // namespace BufferImpl

    namespace XfbImpl {
        // One scratch ES buffer serves every scattered capture: only one span can be
        // recording at a time (the driver would reject a second Begin), so its contents
        // are consumed by the End that follows.
        GLuint g_scatterBufferId = 0;
        SizeT g_scatterBufferSize = 0;

        UnorderedMap<GLuint, XfbObjectState> g_xfbObjects;
        GLuint g_currentXfbName = 0;
        // Cached address of g_xfbObjects[g_currentXfbName]: PrepareForDraw consults
        // CurrentXfb on EVERY draw (StartPendingTransformFeedback) and the map
        // lookup was pure per-draw overhead for the overwhelmingly common no-capture
        // case. Open addressing keeps values in the bucket array, so ANY insert can
        // rehash and move them - and erase moves them too, by shifting the rest of the
        // probe cluster into the hole, which reaches entries other than the erased one.
        // Every site that mutates the map or rebinds the current name resets this to
        // null instead of reasoning about stability, and CurrentXfb re-resolves lazily.
        XfbObjectState* g_currentXfbState = nullptr;
        // P13 W6: one role - the record arm's (the frontend arm's GL-name keyed state went).
        Array<RoleXfbState, 1> g_roleXfbState;

        namespace {
            RoleXfbState& ActiveXfbState() {
                auto& state = g_roleXfbState[0];
                if (state.NativeGeneration != g_backendContextGeneration) {
                    state = {};
                    state.NativeGeneration = g_backendContextGeneration;
                }
                return state;
            }
        } // namespace

        XfbObjectState& CurrentXfb() {
            auto& state = ActiveXfbState();
            const Uint64 lifetime = MG_State::pGLContext->GetBoundTransformFeedbackLifetimeId();
            if (state.Current != lifetime || state.Cached == nullptr || state.NeedsBind)
                BindTransformFeedback(0); // identity is the applier's lifetime, not this argument
            auto& g_currentXfbState = state.Cached;
            auto& g_xfbObjects = state.Objects;
            const auto g_currentXfbName = state.Current;
            if (g_currentXfbState == nullptr) {
                g_currentXfbState = &g_xfbObjects[g_currentXfbName];
            }
            return *g_currentXfbState;
        }

        namespace {
            Bool AreTransformFeedbackObjectsSupported() {
                return g_GLESFuncs.glGenTransformFeedbacks != nullptr &&
                       g_GLESFuncs.glBindTransformFeedback != nullptr &&
                       g_GLESFuncs.glDeleteTransformFeedbacks != nullptr &&
                       g_GLESFuncs.glPauseTransformFeedback != nullptr &&
                       g_GLESFuncs.glResumeTransformFeedback != nullptr;
            }

            void ReadbackCapturedRanges(Vector<XfbCaptureTarget>& targets) {
                // The next CPU consumer synchronizes the native capture. Persistent read maps
                // use the same synchronization at fences and memory barriers.
                for (const auto& target : targets) {
                    if (target.buffer) target.buffer->MarkGpuWritten();
                }
                targets.clear();
            }

            // Distributes the gap-free records the driver captured into the application's
            // buffers at the offsets the GL layout asks for. Only the bytes a varying actually
            // occupies are written, so the holes gl_SkipComponents asks for keep whatever the
            // application had put there - which is the whole point of the feature.
            void ScatterCapturedRecords(XfbObjectState& xfb) {
                auto& g_scatterBufferId = xfb.serverScatterBuffer;
                const auto& layout = xfb.scatterLayout;
                if (!layout || xfb.targets.empty()) return;
                if (g_GLESFuncs.glMapBufferRange == nullptr || g_GLESFuncs.glUnmapBuffer == nullptr) return;

                const SizeT packedStride = layout->PackedStride;
                const SizeT modeledVertices =
                    static_cast<SizeT>(MG_State::pGLContext->GetTransformFeedbackCapturedVertices());
                const SizeT vertices = std::min<SizeT>(modeledVertices, xfb.scatterCapacityVertices);
                if (packedStride == 0 || vertices == 0) {
                    // Zero instances or a zero indirect count leave all destinations unchanged.
                    xfb.targets.clear();
                    return;
                }

                BufferImpl::BindBufferId(BufferImpl::TempBufferTarget, g_scatterBufferId);
                const void* packed = g_GLESFuncs.glMapBufferRange(
                    BufferImpl::TempBufferTarget, 0, static_cast<GLsizeiptr>(packedStride * vertices), GL_MAP_READ_BIT);
                if (packed == nullptr) {
                    MGLOG_E_ONCE("EndTransformFeedback: failed to map the scatter capture buffer");
                    return;
                }

                // Preserve skipped components without reading or uploading the untouched tail.
                for (SizeT targetIndex = 0; targetIndex < xfb.targets.size(); ++targetIndex) {
                    const auto& target = xfb.targets[targetIndex];
                    // By BUFFER index, not by position in the compacted list - see XfbCaptureTarget.
                    const SizeT stride = layout->Strides[target.bufferIndex];
                    if (stride == 0 || target.end <= target.start) continue;
                    const SizeT rangeBytes = std::min<SizeT>(vertices, (target.end - target.start) / stride) * stride;
                    const auto& buffer = target.buffer;
                    if (!rangeBytes || !buffer || !buffer->SyncGpuWrites(target.start, rangeBytes)) continue;
                    const auto* bytes = buffer->MappedData();
                    if (!bytes) continue;
                    Vector<Uint8> staged(rangeBytes);
                    Memcpy(staged.data(), bytes + target.start, rangeBytes);

                    for (const auto& varying : layout->Varyings) {
                        if (varying.bufferIndex != target.bufferIndex) continue;
                        for (SizeT v = 0; v < vertices; ++v) {
                            const SizeT dstOffset = v * stride + varying.offsetBytes;
                            if (dstOffset + varying.byteSize > rangeBytes) break;
                            Memcpy(staged.data() + dstOffset,
                                   static_cast<const Uint8*>(packed) + v * packedStride + varying.packedOffsetBytes,
                                   varying.byteSize);
                        }
                    }

                    BufferImpl::BindBufferId(BufferImpl::TempBufferTarget, target.backendId);
                    g_GLESFuncs.glBufferSubData(BufferImpl::TempBufferTarget, target.start, rangeBytes, staged.data());
                    if (auto* resource = BufferImpl::FindBufferResource(buffer.get());
                        resource && !resource->persistentMapped) {
                        buffer->WritebackFromBackend({staged.data(), rangeBytes}, target.start);
                        resource->syncedChangeSerial = buffer->GetChangeSerial();
                    } else {
                        buffer->MarkGpuWritten();
                    }
                    BufferImpl::BindBufferId(BufferImpl::TempBufferTarget, g_scatterBufferId);
                }
                g_GLESFuncs.glUnmapBuffer(BufferImpl::TempBufferTarget);
                xfb.targets.clear();
            }
        } // namespace

        Bool AreTransformFeedbacksSupported() {
            return g_GLESFuncs.glBeginTransformFeedback != nullptr && g_GLESFuncs.glEndTransformFeedback != nullptr &&
                   g_GLESFuncs.glTransformFeedbackVaryings != nullptr;
        }

        Bool IsCaptureSpanOpen() {
            const auto& xfb = CurrentXfb();
            return (xfb.pending || xfb.started) && !xfb.paused;
        }

        void BeginTransformFeedback(GLenum primitiveMode) {
            if (!AreTransformFeedbacksSupported()) return;
            auto& xfb = CurrentXfb();
            xfb.primitiveMode = primitiveMode;
            xfb.pending = true;
            xfb.started = false;
            xfb.paused = false;
            xfb.targets.clear();
            const auto& program = MG_State::pGLContext->GetTransformFeedbackProgram();
            xfb.captureBufferCount = program ? program->GetTransformFeedbackBufferCount() : 0;
            xfb.scatterLayout.reset();
            if (program && program->NeedsScatteredTransformFeedbackCapture()) {
                // The scatter offsets describe this span's executable, even across a pause or
                // a mutation of a shared program by another context.
                auto& layout = xfb.scatterLayout.emplace(XfbObjectState::ScatterLayout{});
                layout.PackedStride = program->GetTransformFeedbackPackedStride();
                layout.Varyings = program->GetTransformFeedbackVaryings();
                layout.Strides.resize(xfb.captureBufferCount);
                for (SizeT buffer = 0; buffer < xfb.captureBufferCount; ++buffer)
                    layout.Strides[buffer] = program->GetTransformFeedbackStride(static_cast<Uint32>(buffer));
            }
        }

        void EndTransformFeedback() {
            auto& xfb = CurrentXfb();
            const Bool wasPending = xfb.pending;
            xfb.pending = false;
            xfb.paused = false;
            if (!xfb.started) {
                xfb.scatterLayout.reset();
                // A span that never drew is legal and captures nothing by definition; one that
                // is STILL pending here drew nothing the backend saw, which for a span the
                // application expected data from is the whole bug in one line.
                MGLOG_D("EndTransformFeedback: closing a span the driver never opened (pending=%d)",
                        wasPending ? 1 : 0);
                return;
            }
            xfb.started = false;
            g_GLESFuncs.glEndTransformFeedback();
            if (const GLenum endError = TakeXfbDriverError(); endError != GL_NO_ERROR) {
                MGLOG_E_ONCE("EndTransformFeedback: the ES driver rejected glEndTransformFeedback with %s - the "
                             "driver's capture state and MobileGL's have diverged",
                             MG_Util::ConvertGLEnumToString(endError).c_str());
            }
            if (xfb.scattered) {
                if (const auto& counter = xfb.scatterLayout->Counter) {
                    SuspendScatterCount(counter);
                    Uint64 primitives = 0;
                    if (ReadScatterCount(counter, primitives)) {
                        const Uint64 width = xfb.primitiveMode == GL_TRIANGLES ? 3
                                             : xfb.primitiveMode == GL_LINES   ? 2
                                                                               : 1;
                        const Uint64 captured =
                            std::min<Uint64>(primitives, xfb.scatterCapacityVertices / width) * width;
                        MG_State::pGLContext->SetTransformFeedbackCapturedVertices(captured);
                    }
                }
                ScatterCapturedRecords(xfb);
                xfb.scattered = false;
                xfb.scatterLayout.reset();
            } else {
                ReadbackCapturedRanges(xfb.targets);
            }
        }

        void PauseTransformFeedback() {
            auto& xfb = CurrentXfb();
            xfb.paused = true;
            // A span the driver never opened (paused before the first draw) has nothing to
            // pause; the flag above is what holds the deferred Begin back until the resume.
            if (!xfb.started || g_GLESFuncs.glPauseTransformFeedback == nullptr) return;
            g_GLESFuncs.glPauseTransformFeedback();
            if (xfb.scattered && xfb.scatterLayout->Counter) SuspendScatterCount(xfb.scatterLayout->Counter);
        }

        void ResumeTransformFeedback() {
            auto& xfb = CurrentXfb();
            xfb.paused = false;
            if (!xfb.started || g_GLESFuncs.glResumeTransformFeedback == nullptr) return;
            if (xfb.scattered && xfb.scatterLayout->Counter) ResumeScatterCount(xfb.scatterLayout->Counter);
            g_GLESFuncs.glResumeTransformFeedback();
        }

        void BindTransformFeedback(GLuint name) {
            auto& roleState = ActiveXfbState();
            auto& g_currentXfbState = roleState.Cached;
            auto& g_xfbObjects = roleState.Objects;
            auto& g_currentXfbName = roleState.Current;
            const Uint64 key = MG_State::pGLContext->GetBoundTransformFeedbackLifetimeId();
            (void)name;
            roleState.NeedsBind = false;
            g_currentXfbState = nullptr; // name changes; operator[] below may also rehash
            // The capture buffer bindings are the OBJECT's, not the context's: the bind below
            // swaps all of them for whatever the target object holds, which the redundant-bind
            // shadow has never seen.
            BufferImpl::InvalidateTransformFeedbackBindingShadows();
            if (!AreTransformFeedbackObjectsSupported()) {
                // Without driver objects there is only the default span; keep the frontend
                // name so the bookkeeping below stays consistent.
                g_currentXfbName = key;
                return;
            }
            auto& xfb = g_xfbObjects[key];
            // Even each virtual context's name-0 object gets its own native object.
            if (xfb.esId == 0) {
                g_GLESFuncs.glGenTransformFeedbacks(1, &xfb.esId);
            }
            g_GLESFuncs.glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, xfb.esId);
            g_currentXfbName = key;
        }

        void DeleteTransformFeedback(GLuint name) {
            auto& roleState = ActiveXfbState();
            auto& g_currentXfbState = roleState.Cached;
            auto& g_xfbObjects = roleState.Objects;
            auto& g_currentXfbName = roleState.Current;
            const Uint64 key = MG_State::pGLContext->GetTransformFeedbackLifetimeId(name);
            (void)name;
            // A generated but never-bound name has no native object or lifetime.
            if (key == 0) return;
            const auto it = g_xfbObjects.find(key);
            if (it == g_xfbObjects.end()) return;
            if (it->second.esId != 0 && g_GLESFuncs.glDeleteTransformFeedbacks != nullptr) {
                g_GLESFuncs.glDeleteTransformFeedbacks(1, &it->second.esId);
            }
            g_currentXfbState = nullptr; // erase shifts the probe cluster, moving other entries
            g_xfbObjects.erase(it);
            // The frontend reverts to the default object when the bound one is deleted.
            if (g_currentXfbName == key) {
                // The following BindStreamOutput names this context's actual
                // default lifetime. Never create a native object for key 0.
                g_currentXfbName = 0;
                roleState.NeedsBind = true;
                BufferImpl::InvalidateTransformFeedbackBindingShadows();
                return;
            }
        }

        // The ES context went away (or is being torn down): the spans, their buffer ids, the
        // driver objects and the frontend objects they pinned all belonged to it.
        void OnBackendContextDestroyed() {
            for (auto& state : g_roleXfbState)
                state = {};
            g_currentXfbState = nullptr;
            g_xfbObjects.clear();
            g_currentXfbName = 0;
            g_scatterBufferId = 0;
            g_scatterBufferSize = 0;
            BufferImpl::InvalidateTransformFeedbackBindingShadows();
        }
    } // namespace XfbImpl

} // namespace MobileGL::MG_Backend::DirectGLES
