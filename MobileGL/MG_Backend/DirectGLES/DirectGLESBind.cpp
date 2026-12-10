// MobileGL - MobileGL/MG_Backend/DirectGLES/DirectGLESBind.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "DirectGLESInternal.h"
#include <MG_Backend/IndexedDrawBatch.h>
#include <MG_Impl/Pipe/Verb/GpuWriteSet.h>
#include <MG_State/GLState/BufferState/PersistentMapTracker.h>
#include <MG_State/GLState/Core.h>

namespace MobileGL::MG_Backend::DirectGLES {
    namespace BufferImpl {
        inline Bool MarkBufferDrawRole(GLESBufferResource* resource, Uint8 role) {
            if (!resource) return false;
            if ((resource->drawRoleMask.load(std::memory_order_relaxed) & role) != 0) return false;
            resource->drawRoleMask.fetch_or(role, std::memory_order_release);
            return true;
        }

        void SyncDrawBuffers(VertexArrayImpl::BackendVertexArrayObject* twin,
                             const MG_State::GLState::VertexArrayObject* vao, Bool indexed, Bool indirect) {
            ProcessDeferredBufferReleases();
            if (twin && vao) {
                auto& memo = twin->GetResolvedDrawBuffersMemo();
                const Bool hasClientInputs = VertexArrayImpl::drawClientBuffers || VertexArrayImpl::drawClientIndices;
                const Uint64 vboEpoch = CurrentVertexBufferMutationEpoch();
                const Uint32 config = vao->GetConfigVersion();
                if (hasClientInputs || !memo.valid || memo.configVersion != config) {
                    memo.count = 0;
                    memo.vboCleanEpoch = 0;
                    const auto& attrs = vao->GetAllAttributes();
                    for (Uint i = 0; i < attrs.size(); ++i) {
                        const auto& attribute = attrs[i];
                        if (!attribute.Enabled) continue;
                        auto* buffer = attribute.Buffer.get();
                        if (!buffer && VertexArrayImpl::drawClientBuffers)
                            buffer = (*VertexArrayImpl::drawClientBuffers)[i];
                        if (!buffer) continue;
                        auto* first = memo.entries.data();
                        if (std::any_of(first, first + memo.count, [&](const auto& e) { return e.frontend == buffer; }))
                            continue;
                        memo.entries[memo.count++] = {buffer, FindBufferResource(buffer)};
                    }
                    memo.configVersion = config;
                    memo.valid = !hasClientInputs;
                }
                if (!memo.valid || memo.vboCleanEpoch != vboEpoch) {
                    Bool clean = true;
                    for (Uint i = 0; i < memo.count; ++i) {
                        auto& entry = memo.entries[i];
                        if (!IsBufferDrawClean(entry.frontend, entry.resource))
                            entry.resource = EnsureBufferResource(entry.frontend);
                        MarkBufferDrawRole(entry.resource, kBufferDrawRoleVertex);
                        clean &= IsBufferDrawClean(entry.frontend, entry.resource);
                    }
                    memo.vboCleanEpoch = clean && memo.valid ? vboEpoch : 0;
                }
                if (indexed) {
                    auto* buffer = VertexArrayImpl::BoundIndexBuffer();
                    const Uint64 lifetime = buffer ? buffer->GetLifetimeId() : 0;
                    const Uint64 epoch = CurrentIndexBufferMutationEpoch();
                    if (memo.indexLifetime != lifetime || memo.iboCleanEpoch != epoch) {
                        auto* resource = FindBufferResource(buffer);
                        if (!IsBufferDrawClean(buffer, resource)) resource = EnsureBufferResource(buffer);
                        MarkBufferDrawRole(resource, kBufferDrawRoleIndex);
                        memo.iboResource = resource;
                        memo.indexLifetime = lifetime;
                        memo.iboCleanEpoch = IsBufferDrawClean(buffer, resource) ? epoch : 0;
                    }
                }
            }
            if (indirect) {
                auto& slot = MG_State::pGLContext->GetBufferBindingSlot(BufferTarget::DrawIndirect);
                if (auto* resource = EnsureBufferResource(slot.GetBoundObject().get()); resource && resource->id)
                    BindBufferId(GL_DRAW_INDIRECT_BUFFER, resource->id);
            }
            SyncBufferBindingPoints(BufferTarget::ShaderStorage, GL_SHADER_STORAGE_BUFFER);
        }
    } // namespace BufferImpl

    namespace XfbImpl {
        namespace {
            // Binds a scratch buffer, sized for `capacityVertices` gap-free records, to
            // capture point 0 in place of the application's buffers. Returns false when the
            // scratch storage cannot be provided, in which case the caller falls back to the
            // direct binding (which produces a wrong layout, but is what happened before).
            Bool BindScatterCaptureBuffer(SizeT packedStride, SizeT capacityVertices) {
                auto& g_scatterBufferId = CurrentXfb().serverScatterBuffer;
                auto& g_scatterBufferSize = CurrentXfb().serverScatterSize;
                if (packedStride == 0 || capacityVertices == 0) return false;
                if (g_GLESFuncs.glGenBuffers == nullptr || g_GLESFuncs.glBufferData == nullptr) return false;
                const SizeT required = packedStride * capacityVertices;
                if (g_scatterBufferId == 0) {
                    g_GLESFuncs.glGenBuffers(1, &g_scatterBufferId);
                    if (g_scatterBufferId == 0) return false;
                    g_scatterBufferSize = 0;
                }
                if (g_scatterBufferSize < required) {
                    BufferImpl::BindBufferId(BufferImpl::TempBufferTarget, g_scatterBufferId);
                    g_GLESFuncs.glBufferData(BufferImpl::TempBufferTarget, static_cast<GLsizeiptr>(required), nullptr,
                                             GL_DYNAMIC_COPY);
                    g_scatterBufferSize = required;
                }
                // Point 0 carries every captured varying: the gl_NextBuffer / gl_SkipComponents
                // entries are consumed at link time and never reach the driver, so the ES
                // program is declared INTERLEAVED over a single buffer and point 0 is the only
                // point it can write (GL 4.6 core 13.2.2).
                //
                // The other points are therefore left exactly as they are. Clearing them - which
                // this used to do, across the application's whole touched high-water mark - is
                // both unnecessary (the ES program cannot write an unused point) and the precise
                // trigger for the Mali G1-Ultra capture loss: see
                // SyncTransformFeedbackBindingPoints for the mechanism and the device evidence.
                // KHR-GL46.transform_feedback.capture_special_interleaved_test is the case that
                // reaches this path.
                BufferImpl::BindBufferRangeCached(GL_TRANSFORM_FEEDBACK_BUFFER, 0, g_scatterBufferId, 0,
                                                  static_cast<GLsizeiptr>(required));
                return true;
            }
        } // namespace

        // Tail of PrepareForDraw: the program is bound and every buffer the draw needs
        // is up to date, so the capture buffers can be bound and the span opened.
        void StartPendingTransformFeedback() {
            auto& xfb = CurrentXfb();
            // A span that was paused before its first draw must not open here: the draw is
            // not captured, and opening the span would also subject it to the capture
            // primitive-mode rule the paused draw is exempt from.
            if (!xfb.pending || xfb.paused) return;
            xfb.pending = false;

            // Snapshot what the driver is about to capture into. GL forbids rebinding the
            // capture buffers while the span is open, so this stays valid until End, and
            // recording it here keeps End independent of the frontend capture state.
            const SizeT bufferCount = xfb.captureBufferCount;
            for (SizeT i = 0; i < bufferCount; ++i) {
                const auto& point = MG_State::pGLContext->GetBufferBindingPoint(BufferTarget::TransformFeedback, i);
                const auto& buffer = point.GetBoundObject();
                auto* resource = BufferImpl::EnsureBufferResource(buffer.get());
                if (!resource || !resource->id) continue;
                const auto range = point.GetRange();
                const SizeT start = std::min(range.start, buffer->GetSize());
                const SizeT end = std::min(range.end, buffer->GetSize());
                if (end <= start) continue;
                xfb.targets.push_back({buffer, resource->id, start, end, i});
                BufferImpl::BindBufferRangeCached(GL_TRANSFORM_FEEDBACK_BUFFER, static_cast<GLuint>(i), resource->id,
                                                  static_cast<GLintptr>(start), static_cast<GLsizeiptr>(end - start));
                continue;
            }

            // A layout with holes or several interleaved buffers is not expressible on ES:
            // capture gap-free into scratch storage and place the records at End instead.
            xfb.scattered = false;
            xfb.scatterCapacityVertices = 0;
            if (const auto& layout = xfb.scatterLayout) {
                SizeT capacityVertices = ~SizeT(0);
                for (const auto& target : xfb.targets) {
                    // By BUFFER index. Reading the stride at the target's POSITION made a
                    // capture list beginning with gl_NextBuffer - buffer 0 has stride 0 and
                    // nothing bound, so target 0 describes buffer 1 - read stride 0, skip every
                    // target, and leave the capacity at zero.
                    const SizeT stride = layout->Strides[target.bufferIndex];
                    if (stride == 0) continue;
                    capacityVertices = std::min<SizeT>(capacityVertices, (target.end - target.start) / stride);
                }
                if (capacityVertices == ~SizeT(0)) capacityVertices = 0;
                if (BindScatterCaptureBuffer(static_cast<SizeT>(layout->PackedStride), capacityVertices)) {
                    xfb.scattered = true;
                    xfb.scatterCapacityVertices = capacityVertices;
                } else {
                    // NO SPAN RATHER THAN A SPAN THAT WRITES SOMEWHERE ELSE. The ES program for a
                    // scattered capture is a single-buffer INTERLEAVED one (the gl_NextBuffer /
                    // gl_SkipComponents entries are consumed at link time and never reach the
                    // driver), so it writes capture point 0 and nothing else. Point 0 here is
                    // either unbound or - the dangerous case - still holds whatever an earlier
                    // capture in this process bound there, because the frontend's own
                    // glBindBufferBase is state-only and nothing else in the backend touches the
                    // indexed points. Opening the span would then have the driver capture over an
                    // application buffer that has nothing to do with this draw, and the frontend
                    // shadow would never learn of it.
                    //
                    // Leaving the span closed reproduces exactly what the old high-water clear
                    // loop achieved by binding 0 here and letting the driver refuse the Begin -
                    // the capture records nothing - without issuing a capture-point bind the
                    // application did not ask for, which is the thing that loses captures whole
                    // on Mali (see SyncTransformFeedbackBindingPoints).
                    MGLOG_E_ONCE("StartPendingTransformFeedback: no scratch storage for a scattered capture "
                                 "(packed stride %zu, capacity %zu vertices); leaving the driver span CLOSED so the "
                                 "capture cannot land in a stale binding. Nothing will be captured.",
                                 static_cast<SizeT>(layout->PackedStride), capacityVertices);
                    xfb.targets.clear();
                    return;
                }
            }

            // A capture program with buffers bound must have produced at least one target;
            // an empty list means End has nothing to mirror back and the application will
            // read its buffer's pre-draw bytes however well the GPU captured.
            if (xfb.targets.empty()) {
                MGLOG_E_ONCE("StartPendingTransformFeedback: opening a capture span with NO capture targets "
                             "(program declares %zu capture buffer(s), none of them resolved to a bound backend "
                             "buffer with a non-empty range); nothing will be read back",
                             bufferCount);
            }

            g_GLESFuncs.glBeginTransformFeedback(xfb.primitiveMode);
            // Unchecked before. Every ES error condition here (already active, a current
            // program with no capture set, a capture point the program uses with no buffer)
            // ends the same way: the driver records nothing, GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN
            // reads 0 and the application sees no error at all - MobileGL's own error state is
            // separate from the driver's, so a driver rejection here is invisible to it.
            if (const GLenum beginError = TakeXfbDriverError(); beginError != GL_NO_ERROR) {
                // The mode is printed as a number as well as a name: GL_POINTS is 0, which the
                // enum converter spells "GL_FALSE", and a reader chasing a lost capture should
                // not have to know that.
                MGLOG_E_ONCE("StartPendingTransformFeedback: the ES driver REJECTED "
                             "glBeginTransformFeedback(%s / 0x%04x) with %s - nothing will be captured. Backend "
                             "program %u, %zu capture buffer(s), %zu target(s).",
                             MG_Util::ConvertGLEnumToString(xfb.primitiveMode).c_str(),
                             static_cast<unsigned>(xfb.primitiveMode),
                             MG_Util::ConvertGLEnumToString(beginError).c_str(), PrgramImpl::g_lastUsedBackendProgramId,
                             bufferCount, xfb.targets.size());
            }
            xfb.started = true;
        }
    } // namespace XfbImpl

    namespace VertexArrayImpl {
        // SyncToBackend has already issued glDisableVertexAttribArray for these locations, so the ES
        // current value is what the shader will actually read.
        void SyncCurrentVertexAttributeValues(BackendVertexArrayObject* vaoTwin,
                                              const MG_State::GLState::ProgramObject* program) {
#ifdef TRACY_ENABLE
            ZoneScopedC(TRACY_ZONECOLOR_BACKEND);
#endif
            if (!program) return;
            if (!vaoTwin) return;

            const auto* vao = (*MG_State::pGLContext).GetBoundVertexArrayRaw();
            if (!vao) return;
            const Uint32 configVersion = vao->GetConfigVersion();

            const Uint32 activeAttribMask = program->GetActiveAttributeLocationMask();
            if (activeAttribMask == 0) return;

            // Which of the program's attributes lack an enabled array cannot change without
            // the VAO's config version moving (Enable/DisableAttribute bump it) or the
            // program's active mask changing, so the per-draw Enabled probes reduce to two
            // compares. The memo lives on the twin (1:1 with the VAO, no identity key
            // needed): a function-static single entry missed on every draw once the app
            // cycled section VAOs, re-reading the cold attribute slots each time; here a
            // cycle re-hits every VAO's own entry. The rebuild visits only ACTIVE locations.
            auto& memo = vaoTwin->GetPendingAttribValueMaskMemo();
            // The re-keyed memo: {elementsHandle, ContentSerial, activeMask}. Every
            // Enable/DisableVertexAttribArray moves the frontend configuration version, the
            // client re-emits create_vertex_elements on the same handle for it, and the
            // applier ++s ContentSerial - so this key opens exactly when the old one did
            // and never wraps (Managers.h states the strictly-stronger argument).
            if (!memo.valid || memo.configVersion != configVersion || activeAttribMask != memo.activeMask) {
                Uint32 pending = 0;
                for (Uint32 remaining = activeAttribMask; remaining != 0; remaining &= remaining - 1) {
                    const Uint32 location = static_cast<Uint32>(std::countr_zero(remaining));
                    // rec->Attributes[] IS what was last pushed for this configuration; the
                    // record carries all 32 slots and zeroes the tail
                    // (the frontend VAO), so a location past AttributeCount
                    // reads Enabled = 0, which is the same answer the frontend's cold
                    // attribute slot gave.
                    if (location >= MG_Pipe::kMGPipeMaxVertexAttribs || !vao->IsAttributeEnabled(location)) {
                        pending |= (1u << location);
                    }
                }
                memo.configVersion = configVersion;
                memo.activeMask = activeAttribMask;
                memo.pendingMask = pending;
                memo.valid = true;
            }
            // Plus the enabled arrays the walk had to disable (Managers.h, GetDisabledEnabledAttribMask).
            const Uint32 pendingMask = memo.pendingMask | (vaoTwin->GetDisabledEnabledAttribMask() & memo.activeMask);
            if (pendingMask == 0) return;

            for (Uint32 remaining = pendingMask; remaining != 0; remaining &= remaining - 1) {
                const Uint32 location = static_cast<Uint32>(std::countr_zero(remaining));

                const auto& currentValue = MG_Pipe::gPipeInputs->GetCurrentVertexAttribute(location);
                const auto typeInfo = MG_State::GLState::ClassifyVertexAttribType(program->GetAttribType(location));
                switch (typeInfo.baseType) {
                case MG_State::GLState::VertexAttribBaseType::Float:
                    g_GLESFuncs.glVertexAttrib4fv(location, currentValue.floatValue.data());
                    break;
                case MG_State::GLState::VertexAttribBaseType::Int:
                    g_GLESFuncs.glVertexAttribI4iv(location, currentValue.intValue.data());
                    break;
                case MG_State::GLState::VertexAttribBaseType::Uint:
                    g_GLESFuncs.glVertexAttribI4uiv(location, currentValue.uintValue.data());
                    break;
                case MG_State::GLState::VertexAttribBaseType::Unsupported:
                    MGLOG_E_ONCE(
                        "SyncCurrentVertexAttributeValues: program=%u location=%u has no enabled array and its "
                        "shader input type 0x%x is not supported as a current generic vertex attribute",
                        program->GetExternalIndex(), location, program->GetAttribType(location));
                    break;
                }
            }
        }

    } // namespace VertexArrayImpl

    void BindCurrentFBO(FramebufferTarget target) {
#ifdef TRACY_ENABLE
        ZoneScopedC(TRACY_ZONECOLOR_BACKEND);
#endif
        // The handle arm reads the record instead of the binding slot, which is one of the
        // five GetFramebufferBindingSlotChecked call sites this phase retires. Everything the
        // pre-handle arm below is careful about is careful here for the same reasons and in
        // the same order: NO FAST PATH on any version (the skip is BindFramebufferId's job and
        // its shadow is where the cost actually is), and the DEFAULT framebuffer is bound
        // THROUGH THE SHADOW, never raw. What changes is only where the two questions - "which
        // framebuffer" and "is it the default one" - are answered: the record's Fbo and its
        // IsDefault byte, rather than the bound object's address and a comparison against
        // pDefaultFramebufferInfo->defaultFBO.
        if (FramebufferImpl::g_fboRecordsTrusted) {
            const MG_Pipe::MGPFramebufferState* const recordPtr = BoundFramebufferRecord(target);
            // The record's own handle is the "has this binding ever been described" test, not
            // FramebufferSerial - which MGPipeApplierReset advances whether or not anything
            // was ever emitted (see SyncCurrentFBOByRecord). The trust latch above is the
            // other half: it says the sync that ran a moment ago found these two records
            // describing these two bindings.
            // P4a decline-site F5: FLIPPED AT THE VERIFICATION ROUND to an assertion, same
            //   argument and same shape as F7 above - the trust latch implies a record with a
            //   non-null handle on both targets, and a silent decline here would look exactly
            //   like a legitimate one.
            MOBILEGL_ASSERT(recordPtr != nullptr && !MG_Pipe::MGPipeHandleIsNull(recordPtr->Fbo));
            if (recordPtr != nullptr && !MG_Pipe::MGPipeHandleIsNull(recordPtr->Fbo)) {
                const MG_Pipe::MGPFramebufferState& record = *recordPtr;
                if (record.IsDefault == 0) {
                    auto* twinEntry = FramebufferImpl::g_backendFramebufferObjects.FindByHandle(record.Fbo);
                    // P4a decline-site F6: S - already loud, and it KEPT this shape at the
                    //   verification round: binding nothing is exactly what the pre-handle arm
                    //   does in the same situation, so the two arms stay at parity.
                    if (twinEntry && *twinEntry) {
                        (*twinEntry)->Bind(target);
                        return;
                    } else {
                        MGLOG_E_ONCE("No backend FBO found (maybe not synced) for the current %s FBO record, "
                                     "cannot bind FBO.",
                                     (target == FramebufferTarget::Read ? "READ" : "DRAW"));
                    }
                } else {
                    MGLOG_D("Binding default framebuffer as %s FBO",
                            (target == FramebufferTarget::Read ? "READ" : "DRAW"));
                    if (FramebufferImpl::CurrentFramebufferBinding(target) != 0) FlushAheadOfWindowBufferUse();
                    // Through the shadow: a raw bind here would leave the shadow claiming
                    // the previous user FBO, false-skipping its next re-bind.
                    FramebufferImpl::BindFramebufferId(
                        target == FramebufferTarget::Draw ? GL_DRAW_FRAMEBUFFER : GL_READ_FRAMEBUFFER, 0);
                    return;
                }
                return;
            }
        }
        // P5e (fb, §5.4): the pre-handle arm below reads the binding slot, so under a transport
        // reaching it is the same refusal SyncCurrentFBO takes. Reaching it means either the
        // sync's trust latch is clear - and the sync aborted before it could be - or this bind
        // ran with no sync in front of it, which the latch exists to catch.
        RefuseFramebufferBindingSlotRead();
        return;
    }

    static void RememberIndexedDrawPreparation(VertexArrayImpl::BackendVertexArrayObject* vao,
                                               MG_State::GLState::ProgramObject* frontendProgram,
                                               const TextureImpl::DrawTextureSyncKeys& keys);

    void PrepareForDraw(DrawSyncFlags syncBit) {
#ifdef TRACY_ENABLE
        ZoneScopedC(TRACY_ZONECOLOR_BACKEND);
#endif
        const auto* vao = (*MG_State::pGLContext).GetBoundVertexArrayRaw();
        auto* vaoTwin = VertexArrayImpl::GetVaoTwin(vao);
        const Bool indexed = Bool(syncBit & DrawSyncBit::IndexBuffer);
        const Uint32 baseInstance =
            VertexArrayImpl::BackendUsesNativeBaseInstance() ? 0 : VertexArrayImpl::drawBaseInstance;
        if (MG_Util::PipeStats::Enabled()) {
            MG_Util::PipeStats::AddCalls(MG_Util::PipeStats::CallClass::Draws, 1);
        }
        auto* frontendProgram = MG_State::pGLContext->GetProgramForDraw().get();
        const auto textureKeys = TextureImpl::CaptureDrawTextureSyncKeys(frontendProgram);

        BufferImpl::SyncDrawBuffers(vaoTwin, vao, indexed, Bool(syncBit & DrawSyncBit::IndirectBuffer));
        // The draw's integer arrays and the program's narrow-integer seeds.
        IntegerAttributePlan integerPlan = ResolveIntegerAttributePlanForDraw(frontendProgram);
        if (vaoTwin) vaoTwin->Sync(*vao, integerPlan, baseInstance, VertexArrayImpl::BoundIndexBuffer());
        TextureImpl::SyncNeccessaryTextures(textureKeys);
        // A draw reads and writes through its image units too, so the unit bindings have to be
        // as current as the sampled ones. Gated (see the sweep): a program with no image binding
        // pays one integer test, and one with images re-issues them only when a texture shape
        // moved under them.
        TextureImpl::SyncImageTextureBindings(textureKeys);
        if (!textureKeys.imageUnits.empty()) {
            if (const GLbitfield barriers = TextureImpl::TakeInPlaceTextureUploadBarrierBits();
                barriers && g_GLESFuncs.glMemoryBarrier)
                g_GLESFuncs.glMemoryBarrier(barriers);
        }
        FramebufferImpl::SyncCurrentFBO();
        auto* program = PrgramImpl::SyncCurrentProgram(frontendProgram, true, &integerPlan);
        if (DropRefusedNarrowIntegerSeeds(integerPlan, frontendProgram, program) && vaoTwin)
            vaoTwin->Sync(*vao, integerPlan, baseInstance, VertexArrayImpl::BoundIndexBuffer());
        RenderStateImpl::SyncRenderState();

        BindCurrentFBO(FramebufferTarget::Draw);

        {
#ifdef TRACY_ENABLE
            ZoneScopedNC("BindCurrentVAO", TRACY_ZONECOLOR_BACKEND);
#endif
            if (vaoTwin) {
                vaoTwin->Bind();
            } else {
                VertexArrayImpl::BindBackendVAOId(0);
            }
        }

        if (program) VertexArrayImpl::SyncCurrentVertexAttributeValues(vaoTwin, frontendProgram);

        BindCurrentTextures(textureKeys, frontendProgram);
        if (program) {
            BindCurrentProgramWithResources(textureKeys, *frontendProgram, *program);
            PushNarrowIntegerWidthsForDraw(integerPlan, program);
        }

        // Last: opening the capture span needs the program current and the capture
        // buffers bound, and ES rejects most binding changes once it is open.
        XfbImpl::StartPendingTransformFeedback();
        if (syncBit & DrawSyncBit::IndexBuffer) RememberIndexedDrawPreparation(vaoTwin, frontendProgram, textureKeys);
    }

    // Resolves every frontend texture unit's textures onto the backend context. Returns
    // false when the resolution could not be completed from the state it read - a bound
    // texture that has no backend object yet is skipped, and a later draw would bind it
    // without any of the memo keys below moving - so the caller must not memoise it.
    //
    Bool ResolveAndBindUnitTextures(const TextureImpl::DrawTextureSyncKeys& keys) {
        Bool fullyResolved = true;
        auto next = keys.sampledTextures.begin();
        for (Int unit = 0; unit <= keys.maxTouchedUnit; ++unit) {
            Array<Bool, static_cast<SizeT>(TextureTarget::TextureTargetCount)> boundBackendTargets{};
            if (next != keys.sampledTextures.end() && next->unit == static_cast<Uint>(unit)) {
                const auto target = next->texture->GetTarget();
                if (TextureImpl::IsSupportedTextureTarget(target)) {
                    if (auto* twin = TextureImpl::FindTextureTwin(next->texture)) {
                        twin->Bind(TextureImpl::ConvertTextureTargetToBackendGLEnum(target), unit);
                        boundBackendTargets[static_cast<SizeT>(TextureImpl::MapToBackendTextureTarget(target))] = true;
                    } else {
                        fullyResolved = false;
                    }
                }
                ++next;
            }
            // The backend half of glBindTexture(..., 0) for every native target this unit no
            // longer claims, driven by the server's own binding shadow.
            Array<Bool, (SizeT)TextureTarget::TextureTargetCount> visitedBackendTargets{};
            for (SizeT t = 0; t < (SizeT)TextureTarget::TextureTargetCount; ++t) {
                const auto target = static_cast<TextureTarget>(t);
                if (!TextureImpl::IsSupportedTextureTarget(target)) continue;
                const auto backendTargetIndex = static_cast<SizeT>(TextureImpl::MapToBackendTextureTarget(target));
                if (visitedBackendTargets[backendTargetIndex]) continue;
                visitedBackendTargets[backendTargetIndex] = true;
                if (boundBackendTargets[backendTargetIndex]) continue;
                if (TextureImpl::g_boundTexturesCache[static_cast<SizeT>(unit)][backendTargetIndex] == nullptr) {
                    continue;
                }
                TextureImpl::UnbindTexture(unit, TextureImpl::ConvertTextureTargetToBackendGLEnum(target));
            }
        }
        return fullyResolved;
    }

    Uint64 g_unitSamplerWalkContextId = 0;
    Uint64 g_unitSamplerWalkEpoch = 0;
    Int g_unitSamplerWalkMaxUnit = -1;
    Uint g_unitSamplerWalkContextGeneration = 0;
    Bool g_unitSamplerWalkValid = false;
    static decltype(SamplerImpl::g_boundSamplersCache) g_unitSamplerWalkRows{};
    static Uint64 g_unitSamplerWalkSamplingGeneration = 0;

    void BindCurrentUnitSamplers(const TextureImpl::DrawTextureSyncKeys& keys) {
        const Int maxTouchedUnit = keys.maxTouchedUnit;
        const SizeT rowBytes = static_cast<SizeT>(maxTouchedUnit + 1) * sizeof(SamplerImpl::g_boundSamplersCache[0]);
        if (g_unitSamplerWalkValid && g_unitSamplerWalkContextId == keys.contextId &&
            g_unitSamplerWalkEpoch == keys.unitBindingsEpoch &&
            g_unitSamplerWalkSamplingGeneration == keys.samplingGeneration &&
            g_unitSamplerWalkMaxUnit == maxTouchedUnit &&
            g_unitSamplerWalkContextGeneration == g_backendContextGeneration &&
            std::memcmp(g_unitSamplerWalkRows.data(), SamplerImpl::g_boundSamplersCache.data(), rowBytes) == 0) {
            return;
        }
        g_unitSamplerWalkValid = false;
        for (Int unit = 0; unit <= maxTouchedUnit; ++unit) {
            const auto& sampler = MG_State::pGLContext->GetTextureUnitObject(unit).GetSamplerObject();
            if (sampler) {
                SamplerImpl::SyncSampler(*sampler).Bind(unit);
            } else {
                SamplerImpl::UnbindSampler(unit);
            }
        }
        g_unitSamplerWalkContextId = keys.contextId;
        g_unitSamplerWalkEpoch = keys.unitBindingsEpoch;
        g_unitSamplerWalkSamplingGeneration = keys.samplingGeneration;
        g_unitSamplerWalkMaxUnit = maxTouchedUnit;
        g_unitSamplerWalkContextGeneration = g_backendContextGeneration;
        std::memcpy(g_unitSamplerWalkRows.data(), SamplerImpl::g_boundSamplersCache.data(), rowBytes);
        g_unitSamplerWalkValid = true;
    }
    // Small per-PROGRAM memo set, not one global: the program is part of the key
    // (it arbitrates aliased native targets), so a frame that cycles a handful of
    // programs over UNCHANGED unit bindings - Sodium issues 62 glUseProgram per
    // frame - invalidated a single memo on every switch and re-ran the full
    // three-pass slot walk for an answer that had not moved. Entries are selected
    // by raw program pointer; everything a recycled address could confuse is
    // caught by the full key compare (lifetime id) exactly as before. Round-robin
    // eviction; 4 entries cover the shader set a Minecraft-shaped frame cycles.
    Array<ResolvedTextureBindingMemo, 4> g_resolvedTextureBindingMemos;
    Uint32 g_resolvedTextureBindingMemoCursor = 0;

    // Rebinds every frontend texture unit's textures (and sampler objects) on the
    // backend context. Needed before draws AND compute dispatches: content syncs
    // (SyncTextureObjectToBackend) bind scratch textures on the active unit as a
    // side effect, so unit bindings must be re-established afterwards or shaders
    // sample whatever texture the last sync left behind (e.g. Flywheel's depth
    // pyramid downsample reading a stale unit-0 binding instead of the depth
    // attachment).
    //
    void BindCurrentTextures(const TextureImpl::DrawTextureSyncKeys& keys,
                             const MG_State::GLState::ProgramObject* program) {
#ifdef TRACY_ENABLE
        ZoneScopedNC("BindCurrentTextures", TRACY_ZONECOLOR_BACKEND);
#endif
        // Units past the frontend's high-water mark have provably-empty slots.
        const Int maxTouchedUnit = keys.maxTouchedUnit;

        const Uint64 programLifetime = program ? program->GetLifetimeId() : 0;
        const Uint32 programLinkVersion = program ? program->GetLinkVersion() : 0;
        const Uint32 programBindingVersion = program ? program->GetBackendStateVersion() : 0;
        const auto& state = MG_Pipe::MGPipeApplier();
        const Uint64 samplerViewsSerial = keys.sampledSerial;
        const Uint64 contextSerial = state.ContextSerial;
        ResolvedTextureBindingMemo* memoSlot = nullptr;
        for (auto& candidate : g_resolvedTextureBindingMemos) {
            if (candidate.valid && candidate.programLifetime == programLifetime) {
                memoSlot = &candidate;
                break;
            }
            continue;
        }
        if (!memoSlot) {
            g_resolvedTextureBindingMemoCursor =
                (g_resolvedTextureBindingMemoCursor + 1) % g_resolvedTextureBindingMemos.size();
            memoSlot = &g_resolvedTextureBindingMemos[g_resolvedTextureBindingMemoCursor];
        }
        auto& memo = *memoSlot;
        const SizeT shadowBytes = static_cast<SizeT>(maxTouchedUnit + 1) * sizeof(TextureImpl::g_boundTexturesCache[0]);
        const Bool keysMatch =
            (memo.valid && memo.maxTouchedUnit == maxTouchedUnit && memo.contextSerial == contextSerial &&
             memo.samplerViewsSerial == samplerViewsSerial && memo.programLifetime == programLifetime &&
             memo.programLinkVersion == programLinkVersion && memo.programBindingVersion == programBindingVersion &&
             memo.contextGeneration == g_backendContextGeneration);
        // Short-circuited: the shadow compare is only meaningful once the key (and with it the
        // snapshotted row count) matches.
        if (!keysMatch ||
            std::memcmp(memo.boundTextures.data(), TextureImpl::g_boundTexturesCache.data(), shadowBytes) != 0) {
            memo.valid = false;
            if (ResolveAndBindUnitTextures(keys)) {
                memo.maxTouchedUnit = maxTouchedUnit;
                memo.contextGeneration = g_backendContextGeneration;
                memo.programLifetime = programLifetime;
                memo.programLinkVersion = programLinkVersion;
                memo.programBindingVersion = programBindingVersion;
                memo.samplerViewsSerial = samplerViewsSerial;
                memo.contextSerial = contextSerial;
                std::memcpy(memo.boundTextures.data(), TextureImpl::g_boundTexturesCache.data(), shadowBytes);
                memo.valid = true;
            }
        }

        BindCurrentUnitSamplers(keys);
    }

    void BindCurrentTextures() {
        const auto* program = MG_State::pGLContext->GetProgramForDraw().get();
        BindCurrentTextures(TextureImpl::CaptureDrawTextureSyncKeys(program), program);
    }

    template <Bool usePreparedRing = false>
    static void UploadDrawGlobalConstants(PrgramImpl::BackendProgramObjectImpl& program, const void* bytes, Uint size,
                                          Uint32 version, SizeT bindSize, Uint64 frameSerial,
                                          [[maybe_unused]] BufferImpl::PersistentRing* nativeRing = nullptr) {
#ifdef TRACY_ENABLE
        ZoneScopedNC("UpdateGlobalUBO", TRACY_ZONECOLOR_BACKEND);
#endif
        // A fresh range keeps CPU writes away from in-flight uniform reads.
        auto& slot = program.GetGlobalUboRingAllocation();
        void* write = nullptr;
        Uint ringId = 0;
        const auto state = [&] {
            if constexpr (usePreparedRing)
                return BufferImpl::UboRingPrepareSlot(nativeRing, slot, version, frameSerial, bindSize, write, ringId);
            return BufferImpl::UboRingPrepareSlot(slot, version, frameSerial, bindSize, write, ringId);
        }();
        if (state == BufferImpl::UboRingSlotState::Allocated || state == BufferImpl::UboRingSlotState::Reused) {
            if (state == BufferImpl::UboRingSlotState::Allocated) {
                std::memcpy(write, bytes, size);
                if (MG_Util::PipeStats::Enabled())
                    MG_Util::PipeStats::AddBytes(MG_Util::PipeStats::ByteClass::StageUboGlobal, size);
            }
            BufferImpl::BindBufferRangeCached(GL_UNIFORM_BUFFER, 0, ringId, static_cast<GLintptr>(slot.offset),
                                              static_cast<GLsizeiptr>(bindSize));
            return;
        }

        const auto id = program.GetBackendGlobalUBOId();
        if (program.GetLastUploadedGlobalUboVersion() != version) {
            g_GLESFuncs.glBindBuffer(GL_UNIFORM_BUFFER, id);
            g_GLESFuncs.glBufferSubData(GL_UNIFORM_BUFFER, 0, size, bytes);
            if (MG_Util::PipeStats::Enabled())
                MG_Util::PipeStats::AddBytes(MG_Util::PipeStats::ByteClass::StageUboGlobal, size);
            g_GLESFuncs.glBindBuffer(GL_UNIFORM_BUFFER, 0);
            program.SetLastUploadedGlobalUboVersion(version);
        }
        BufferImpl::BindBufferBaseCached(GL_UNIFORM_BUFFER, 0, id);
    }

    static void SyncDrawGlobalConstants(PrgramImpl::BackendProgramObjectImpl& program,
                                        const MG_State::GLState::ProgramObject& frontend) {
        const Uint size = frontend.GetUBOSize();
        if (size == 0 || !program.HasGlobalUboBlock()) return;
        const SizeT bindSize = std::max<SizeT>(size, program.GetGlobalUboBackendBlockSize());
        UploadDrawGlobalConstants(program, frontend.GetUBOData(), size, frontend.GetUBOContentVersion(), bindSize,
                                  CurrentFrameSerial());
    }

    namespace {
        using namespace BambooMGL_Backend::IndexedDrawBatch;

        struct PreparedIndexedDraw {
            Uint64 context = 0;
            Uint64 frame = 0;
            Uint64 buffers = 0;
            Uint64 vaoLifetime = 0;
            Uint32 vaoConfig = 0;
            Uint64 indexLifetime = 0;
            Uint contextGeneration = 0;
            MG_State::GLState::GLContext* frontendContext = nullptr;
            MG_State::GLState::ProgramObject* frontendProgram = nullptr;
            PrgramImpl::BackendProgramObjectImpl* backendProgram = nullptr;
            MG_Record::PersistentMapTracker* persistentMaps = nullptr;
            const void* uboData = nullptr;
            Uint64 frontendProgramLifetime = 0;
            Uint32 frontendLinkVersion = 0;
            Uint32 uniformWriteSetVersion = 0;
            Uint globalUboSize = 0;
            SizeT globalUboBindSize = 0;
            BufferImpl::PersistentRing* globalUboRing = nullptr;
            Uint32 uboVersion = 0;
            Bool hasGpuWriteTargets = false;
        };
        thread_local PreparedIndexedDraw g_preparedIndexedDraw;

        void RememberNativeIndexedVao(VertexArrayImpl::BackendVertexArrayObject* twin) {
            auto* context = MG_State::pGLContext.get();
            if (!context || context->GetShareGroup()->HasSeveralContexts() || !twin ||
                !twin->CanBindForNativeIndexedDraw())
                return;
            const auto* vao = context->GetBoundVertexArray().get();
            const auto* program = context->GetCurrentProgram().get();
            const auto& buffers = twin->GetResolvedDrawBuffersMemo();
            using NativeVao = MG_State::GLState::VertexArrayObject::NativeIndexedDraw;
            if (!vao || !program || !buffers.valid || !buffers.iboResource ||
                buffers.count > NativeVao::MaxVertexBuffers ||
                buffers.vboCleanEpoch != BufferImpl::CurrentVertexBufferMutationEpoch() ||
                buffers.iboCleanEpoch != BufferImpl::CurrentIndexBufferMutationEpoch())
                return;
            const auto& indexSlot = vao->GetIndexBufferBindingSlot();
            const auto* index = indexSlot.GetBoundObject().get();
            const Uint32 active = program->GetActiveAttributeLocationMask();
            const auto& attribs = twin->GetPendingAttribValueMaskMemo();
            if (!index || (active && (!attribs.valid || attribs.activeMask != active || attribs.pendingMask))) return;

            auto& cached = vao->GetNativeIndexedDraw();
            cached = {
                .Twin = twin,
                .ProgramLifetime = program->GetLifetimeId(),
                .IndexLifetime = index->GetLifetimeId(),
                .BufferInvalidationGeneration =
                    BufferImpl::g_unscopedBufferMutationGeneration.load(std::memory_order_acquire),
                .BufferCount = static_cast<Uint8>(buffers.count + 1),
                .BufferIdGeneration = BufferImpl::g_bufferBackendIdGeneration,
                .TwinDestructionGeneration =
                    VertexArrayImpl::g_vaoTwinDestructionGeneration.load(std::memory_order_relaxed),
                .NativeContext = CurrentNativeContextSerial(),
                .BindingRevision = twin->NativeBindingRevision(),
                .ContextGeneration = g_backendContextGeneration,
                .ConfigVersion = vao->GetConfigVersion(),
                .ProgramLinkVersion = program->GetLinkVersion(),
                .IndexSlotVersion = indexSlot.GetVersion(),
            };
            const auto stamp = [](BufferImpl::GLESBufferResource& resource) -> NativeVao::BufferStamp {
                const auto& generation = resource.DirectDirtyGeneration();
                return {generation, generation->load(std::memory_order_acquire)};
            };
            cached.Buffers[0] = stamp(*buffers.iboResource);
            for (Uint i = 0; i < buffers.count; ++i)
                cached.Buffers[i + 1] = stamp(*buffers.entries[i].resource);
        }

        Bool TryNativeIndexedDraw(void* state, GLenum mode, GLsizei count, GLenum type, const void* indices,
                                  GLint baseVertex) {
            auto& prepared = *static_cast<PreparedIndexedDraw*>(state);
            auto& context = *prepared.frontendContext;
            auto& program = *prepared.frontendProgram;
            const auto* vao = context.GetBoundVertexArrayRaw();
            if (!vao || vao->GetExternalIndex() == 0 ||
                prepared.uniformWriteSetVersion != program.GetUniformWriteSetVersion())
                return false;
            // Tracked maps can publish writes without a GL entry point in between draws.
            if (prepared.persistentMaps) {
                prepared.persistentMaps->PushDrawConsumers();
                if (prepared.buffers != BufferImpl::CurrentBufferMutationEpoch()) return false;
            }

            const auto& cached = vao->GetNativeIndexedDraw();
            if (!cached.Twin || cached.ContextGeneration != prepared.contextGeneration ||
                cached.NativeContext != prepared.context ||
                cached.ProgramLifetime != prepared.frontendProgramLifetime ||
                cached.ProgramLinkVersion != prepared.frontendLinkVersion ||
                cached.ConfigVersion != vao->GetConfigVersion() ||
                cached.BufferIdGeneration != BufferImpl::g_bufferBackendIdGeneration ||
                cached.TwinDestructionGeneration !=
                    VertexArrayImpl::g_vaoTwinDestructionGeneration.load(std::memory_order_relaxed) ||
                cached.BufferInvalidationGeneration !=
                    BufferImpl::g_unscopedBufferMutationGeneration.load(std::memory_order_acquire))
                return false;

            const auto& slot = vao->GetIndexBufferBindingSlot();
            const auto* index = slot.GetBoundObject().get();
            if (!index || cached.IndexSlotVersion != slot.GetVersion() ||
                cached.IndexLifetime != index->GetLifetimeId())
                return false;
            for (Uint i = 0; i < cached.BufferCount; ++i) {
                const auto& buffer = cached.Buffers[i];
                if (buffer.Generation->load(std::memory_order_acquire) != buffer.Value) return false;
            }

            auto* twin = static_cast<VertexArrayImpl::BackendVertexArrayObject*>(cached.Twin);
            if (cached.BindingRevision != twin->NativeBindingRevision() || !twin->CanBindForNativeIndexedDraw() ||
                (baseVertex && !g_GLESFuncs.glDrawElementsBaseVertex))
                return false;
            if (type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_SHORT && type != GL_UNSIGNED_INT) return false;
            const auto offset = reinterpret_cast<std::uintptr_t>(indices);
            if (offset != 0) {
                const SizeT indexSize = MG_Util::GetGLTypeSize(type);
                if (offset % indexSize || offset / indexSize > std::numeric_limits<Uint32>::max()) return false;
            }

            if (prepared.hasGpuWriteTargets) MG_Record::MarkGpuWritesForDraw();
            twin->Bind();
            auto& backend = *prepared.backendProgram;
            const Uint32 version = program.GetUBOContentVersion();
            if (version != prepared.uboVersion && prepared.globalUboSize > 0) {
                UploadDrawGlobalConstants<true>(backend, prepared.uboData, prepared.globalUboSize, version,
                                                prepared.globalUboBindSize, prepared.frame, prepared.globalUboRing);
                prepared.uboVersion = version;
            }
            if (baseVertex) {
                backend.SetBaseVertex(baseVertex);
                g_GLESFuncs.glDrawElementsBaseVertex(mode, count, type, indices, baseVertex);
                backend.SetBaseVertex(0);
            } else {
                g_GLESFuncs.glDrawElements(mode, count, type, indices);
            }
            return true;
        }

        Bool DrawTextureReady(const MG_State::GLState::ITextureObject* texture) {
            if (!texture) return true;
            const auto* twin = TextureImpl::FindTextureTwin(texture);
            return twin && twin->IsDrawSyncClean(*texture);
        }

        Bool DrawFramebufferReady(FramebufferTarget target) {
            const auto* record = BoundFramebufferRecord(target);
            if (!record || !record->Complete) return false;
            if (record->IsDefault) return true;
            const auto ready = [](const MG_Pipe::MGPSurface& surface) {
                return !surface.Layered && !surface.NumViews &&
                       (surface.Kind != MG_Pipe::kMGPipeSurfaceKindTexture || DrawTextureReady(surface.Texture));
            };
            return ready(record->Depth) && ready(record->Stencil) &&
                   std::all_of(std::begin(record->Color), std::end(record->Color), ready);
        }
    } // namespace

    static void RememberIndexedDrawPreparation([[maybe_unused]] VertexArrayImpl::BackendVertexArrayObject* vao,
                                               MG_State::GLState::ProgramObject* frontendProgram,
                                               const TextureImpl::DrawTextureSyncKeys& keys) {
        indexedDraw.nativeBindingsReady = false;
        indexedDraw.tryNativeDraw = nullptr;
        if (!std::exchange(indexedDraw.canRememberBindings, false)) return;
        const auto& state = MG_Pipe::MGPipeApplier();
        auto* program = GetCurrentBackendProgram();
        constexpr Uint32 stages =
            (1u << static_cast<Uint32>(ShaderStage::Vertex)) | (1u << static_cast<Uint32>(ShaderStage::Fragment));
        if (!program || !frontendProgram || !program->IsBackendProgramUsable() || program->RoutesViewportIndex() ||
            (frontendProgram->GetLinkedStageMask() & ~stages) || state.IsTransformFeedbackActive ||
            !keys.imageUnits.empty() || !VertexArrayImpl::BoundIndexBuffer() ||
            !DrawFramebufferReady(FramebufferTarget::Draw) || !DrawFramebufferReady(FramebufferTarget::Read))
            return;
        if (program->NarrowIntegerSeeds().pushed8 || program->NarrowIntegerSeeds().pushed16) return;
        for (const auto& binding : keys.sampledTextures) {
            if (!DrawTextureReady(binding.texture)) return;
        }
        auto* context = MG_State::pGLContext.get();
        const auto* frontendVao = context ? context->GetBoundVertexArrayRaw() : nullptr;
        if (!frontendVao || frontendVao->UsesClientAttributes() || VertexArrayImpl::drawClientIndices) return;
        auto* index = VertexArrayImpl::BoundIndexBuffer();
        g_preparedIndexedDraw = {.context = CurrentNativeContextSerial(),
                                 .frame = CurrentFrameSerial(),
                                 .buffers = BufferImpl::CurrentBufferMutationEpoch(),
                                 .vaoLifetime = frontendVao->GetLifetimeId(),
                                 .vaoConfig = frontendVao->GetConfigVersion(),
                                 .indexLifetime = index->GetLifetimeId(),
                                 .contextGeneration = g_backendContextGeneration,
                                 .frontendProgram = frontendProgram,
                                 .backendProgram = program,
                                 .frontendProgramLifetime = frontendProgram->GetLifetimeId(),
                                 .frontendLinkVersion = frontendProgram->GetLinkVersion(),
                                 .uboVersion = frontendProgram->GetUBOContentVersion()};
        if (context->GetCurrentProgram().get() == frontendProgram && !context->GetShareGroup()->HasSeveralContexts() &&
            !context->ConditionalRenderDiscardsCommands() && !context->IsTransformFeedbackActive() &&
            !context->IsCapabilityEnabled(CapabilityInput::PrimitiveRestart) &&
            !context->IsCapabilityEnabled(CapabilityInput::PrimitiveRestartFixedIndex)) {
            auto& prepared = g_preparedIndexedDraw;
            auto& mapTracker = MG_Record::PersistentMapTracker::Instance();
            prepared.frontendContext = context;
            prepared.persistentMaps = mapTracker.MemberCount() ? &mapTracker : nullptr;
            prepared.uniformWriteSetVersion = frontendProgram->GetUniformWriteSetVersion();
            prepared.uboData = frontendProgram->GetUBOData();
            prepared.globalUboSize = program->HasGlobalUboBlock() ? frontendProgram->GetUBOSize() : 0;
            prepared.globalUboBindSize =
                std::max<SizeT>(prepared.globalUboSize, program->GetGlobalUboBackendBlockSize());
            if (prepared.globalUboSize > 0) prepared.globalUboRing = BufferImpl::PrepareIndexedDrawUboRing();
            prepared.hasGpuWriteTargets = context->GetTouchedBufferBindingPointCount(BufferTarget::ShaderStorage) ||
                                          context->GetTouchedBufferBindingPointCount(BufferTarget::AtomicCounter) ||
                                          context->GetMaxTouchedImageUnit() >= 0;
            RememberNativeIndexedVao(vao);
            TextureImpl::NoteDrawTextureReads();
            indexedDraw.nativeDrawState = &prepared;
            indexedDraw.tryNativeDraw = TryNativeIndexedDraw;
        }
        indexedDraw.nativeBindingsReady = true;
    }

    Bool TryPrepareIndexedDraw() {
        if (!indexedDraw.reuseBindings || !indexedDraw.nativeBindingsReady) return false;
        auto& prepared = g_preparedIndexedDraw;
        if (prepared.context != CurrentNativeContextSerial() ||
            prepared.contextGeneration != g_backendContextGeneration || prepared.frame != CurrentFrameSerial() ||
            prepared.buffers != BufferImpl::CurrentBufferMutationEpoch())
            return false;

        auto* program = GetCurrentBackendProgram();
        const auto* frontendProgram = MG_State::pGLContext->GetProgramForDraw().get();
        if (!frontendProgram || frontendProgram != prepared.frontendProgram ||
            frontendProgram->GetLifetimeId() != prepared.frontendProgramLifetime ||
            frontendProgram->GetLinkVersion() != prepared.frontendLinkVersion || !program ||
            program->GetBackendProgramId() != PrgramImpl::g_lastUsedBackendProgramId)
            return false;
        const auto* frontend = (*MG_State::pGLContext).GetBoundVertexArrayRaw();
        auto* index = VertexArrayImpl::BoundIndexBuffer();
        if (!frontend || !index || frontend->UsesClientAttributes() || VertexArrayImpl::drawClientIndices) return false;
        if (prepared.vaoLifetime != frontend->GetLifetimeId() || prepared.vaoConfig != frontend->GetConfigVersion() ||
            prepared.indexLifetime != index->GetLifetimeId()) {
            auto* vao = VertexArrayImpl::GetVaoTwin(frontend);
            if (!vao) return false;
            const auto plan = ResolveIntegerAttributePlanForDraw(frontendProgram);
            if (plan.NeedsSeeds() || program->NarrowIntegerSeeds().pushed8 || program->NarrowIntegerSeeds().pushed16)
                return false;
            BufferImpl::SyncDrawBuffers(vao, frontend, true, false);
            if (prepared.buffers != BufferImpl::CurrentBufferMutationEpoch()) return false;
            vao->Sync(*frontend, plan, 0, index);
            vao->Bind();
            VertexArrayImpl::SyncCurrentVertexAttributeValues(vao, frontendProgram);
            RememberNativeIndexedVao(vao);
            prepared.vaoLifetime = frontend->GetLifetimeId();
            prepared.vaoConfig = frontend->GetConfigVersion();
            prepared.indexLifetime = index->GetLifetimeId();
        }
        const Uint32 version = frontendProgram->GetUBOContentVersion();
        if (prepared.uboVersion != version) {
            SyncDrawGlobalConstants(*program, *frontendProgram);
            prepared.uboVersion = version;
        }
        return true;
    }

    // Binds the current program's backend object and re-establishes its per-program
    // resources: global UBO contents, uniform-block bindings, and sampler uniform
    // units (layout(binding=N) qualifiers are stripped from transpiled ESSL, so the
    // association must be rebuilt through the API). Compute dispatches depend on
    // this as much as draws do — e.g. Flywheel's cull shader reads the
    // _FlwFrameUniforms block and the _flw_depthPyramid sampler.
    void BindCurrentProgramWithResources(const TextureImpl::DrawTextureSyncKeys& keys,
                                         const MG_State::GLState::ProgramObject& frontendProgram,
                                         PrgramImpl::BackendProgramObjectImpl& backendProgram) {
#ifdef TRACY_ENABLE
        ZoneScopedNC("BindCurrentProgram", TRACY_ZONECOLOR_BACKEND);
#endif
        backendProgram.Use();
        SyncDrawGlobalConstants(backendProgram, frontendProgram);

        {
#ifdef TRACY_ENABLE
            ZoneScopedNC("UpdateUBO", TRACY_ZONECOLOR_BACKEND);
#endif
            // Normal UBOs: backend block indices and glUniformBlockBinding
            // assignments are cached at link time; per draw only the buffer
            // bindings are re-established (they follow frontend binding points).
            const auto& blockBackendIndices = backendProgram.GetUniformBlockBackendIndices();
            const auto uboCount = static_cast<Int>(blockBackendIndices.size());
            // Pre-loop epoch read; the per-resource drawCleanEpoch stamps below
            // follow the same stamp-the-pre-read-value rule as the VAO memo
            // (Managers.h documents the contract and the mutation-site list).
            const Uint64 bufferEpoch = uboCount > 0 ? BufferImpl::CurrentUniformBufferMutationEpoch() : 0;
            Uint lastUBOBinding = 0; // binding 0 is reserved for the global UBO
            for (Int i = 0; i < uboCount; ++i) {
                ++lastUBOBinding;
                if (blockBackendIndices[i] < 0) {
                    continue;
                }

                // Connect buffer to backend binding point.
                //
                const Uint binding = frontendProgram.GetUniformBlockBinding(i);
                auto& ctx = *MG_State::pGLContext;
                if (binding >= ctx.GetTouchedBufferBindingPointCount(BufferTarget::Uniform)) continue;
                const auto& point = ctx.GetBufferBindingPoint(BufferTarget::Uniform, binding);
                auto* buffer = point.GetBoundObject().get();
                if (!buffer) continue;
                // The clean probe is the SAME five questions IsBufferDrawClean asks
                // the frontend object, asked by handle: the twin's identity, the
                // resource record's Serial against the twin's synced one, and the
                // pending-work sets - all server-owned (D-A4). The drawCleanEpoch
                // short-circuit is unchanged; it was never the point read.
                auto* backendResource = BufferImpl::FindBufferResource(buffer);
                if (!backendResource || backendResource->drawCleanEpoch != bufferEpoch) {
                    if (backendResource && BufferImpl::IsBufferDrawClean(buffer, backendResource)) {
                        const Bool roleAdded =
                            BufferImpl::MarkBufferDrawRole(backendResource, BufferImpl::kBufferDrawRoleUniform);
                        backendResource->drawCleanEpoch = roleAdded ? 0 : bufferEpoch;
                    } else {
                        backendResource = BufferImpl::EnsureBufferResource(buffer);
                        const Bool roleAdded =
                            BufferImpl::MarkBufferDrawRole(backendResource, BufferImpl::kBufferDrawRoleUniform);
                        if (backendResource && !roleAdded && BufferImpl::IsBufferDrawClean(buffer, backendResource)) {
                            backendResource->drawCleanEpoch = bufferEpoch;
                        }
                    }
                }
                if (backendResource && backendResource->id != 0) {
                    // WHOLE-VS-RANGE IS THE RECORD's TEST, not `range.end == 0`: a
                    // base binding travels as kMGPipeWholeBuffer precisely so the
                    // extent is re-resolved HERE, against the storage this server
                    // holds, rather than frozen at the client's emission.
                    const auto range = point.GetRange();
                    if (!point.HasExplicitRange()) {
                        BufferImpl::BindBufferBaseCached(GL_UNIFORM_BUFFER, lastUBOBinding, backendResource->id);
                    } else {
                        const SizeT storage = backendResource->storageSize;
                        const SizeT rangeStart = std::min<SizeT>(range.start, storage);
                        const SizeT rangeEnd = std::min<SizeT>(range.end, storage);
                        BufferImpl::BindBufferRangeCached(GL_UNIFORM_BUFFER, lastUBOBinding, backendResource->id,
                                                          static_cast<GLintptr>(rangeStart),
                                                          static_cast<GLsizeiptr>(rangeEnd - rangeStart));
                    }
                } else {
                    MGLOG_E_ONCE("No backend buffer found for UBO binding, cannot bind UBO.");
                }
                continue;
            }
        }

        // Atomic counter buffers. Bound here rather than beside the storage-buffer sync
        // in SyncNeccessaryBuffers because the reserved slot the transpiled ESSL reads
        // them at is PROGRAM state: it is `top - GL binding` for the counter blocks THIS
        // program declares, and no other program's blocks live there. Both the draw and
        // the dispatch path reach this, which is what a compute-shader counter needs.
        if (!backendProgram.GetAtomicCounterBindings().empty()) {
            BufferImpl::SyncAtomicCounterBuffers(backendProgram.GetAtomicCounterBindings(),
                                                 backendProgram.GetAtomicCounterEsslBindingTop());
        }

        {
#ifdef TRACY_ENABLE
            ZoneScopedNC("BindSamplerUnit", TRACY_ZONECOLOR_BACKEND);
#endif
            // Sampler unit binding: backend locations are cached at link time;
            // glUniform1i is program state, so it is only re-issued when the
            // frontend-assigned unit differs from what this program last saw.
            //
            // The whole pass sits behind the per-twin SamplerPassMemo (see its
            // declaration for the invalidation enumeration): while the keys hold
            // and every previously touched unit's sampler-shadow row is exactly
            // what this pass last left there, re-running it is a provable no-op.
            auto& samplerPassMemo = backendProgram.GetSamplerPassMemo();
            const Uint32 programBackendStateVersion = frontendProgram.GetBackendStateVersion();
            Bool samplerPassClean = samplerPassMemo.valid && samplerPassMemo.contextId == keys.contextId &&
                                    samplerPassMemo.unitBindingsEpoch == keys.unitBindingsEpoch &&
                                    samplerPassMemo.samplingGeneration == keys.samplingGeneration &&
                                    samplerPassMemo.backendStateVersion == programBackendStateVersion &&
                                    samplerPassMemo.textureContextGeneration == g_backendContextGeneration;
            if (samplerPassClean) {
                for (Uint i = 0; i < samplerPassMemo.count; ++i) {
                    if (SamplerImpl::g_boundSamplersCache[samplerPassMemo.units[i]] != samplerPassMemo.rows[i]) {
                        samplerPassClean = false;
                        break;
                    }
                }
            }
            if (!samplerPassClean) {
                constexpr SizeT kMaxMemoEntries = PrgramImpl::BackendProgramObjectImpl::SamplerPassMemo::kMaxEntries;
                samplerPassMemo.valid = false;
                samplerPassMemo.count = 0;
                Bool memoisable = true;
                for (auto& samplerBinding : backendProgram.GetSamplerUniformBindings()) {
                    const Int unit = frontendProgram.GetUniformSamplerOrImageUnitIndex(samplerBinding.frontendLocation);
                    if (unit == -1) continue;
                    // Record the touched unit for the memo; a pass touching more
                    // units than the memo can carry (or an out-of-range unit)
                    // simply never memoises.
                    if (memoisable && samplerPassMemo.count < kMaxMemoEntries && unit >= 0 &&
                        unit < static_cast<Int>(SamplerImpl::g_boundSamplersCache.size())) {
                        samplerPassMemo.units[samplerPassMemo.count++] = static_cast<Uint8>(unit);
                    } else {
                        memoisable = false;
                    }
                    if (samplerBinding.lastAssignedUnit != unit) {
                        g_GLESFuncs.glUniform1i(samplerBinding.backendLocation, unit);
                        samplerBinding.lastAssignedUnit = unit;
                    }

                    const auto index = static_cast<Uint32>(unit);
                    if (index >= SamplerImpl::g_boundSamplersCache.size()) continue;
                    const auto found =
                        std::ranges::find(keys.sampledTextures, index, &TextureImpl::SampledTextureBinding::unit);
                    const auto* texture = found == keys.sampledTextures.end() ? nullptr : found->texture;
                    const auto& sampler = MG_State::pGLContext->GetTextureUnitObject(unit).GetSamplerObject();
                    const auto* effective = sampler   ? sampler.get()
                                            : texture ? texture->GetSamplerObject().get()
                                                      : nullptr;

                    if (samplerBinding.lodBiasLocation >= 0) {
                        const Float lodBias = effective ? effective->GetLodBias() : 0.0f;
                        if (lodBias != samplerBinding.lastAssignedLodBias) {
                            g_GLESFuncs.glUniform1f(samplerBinding.lodBiasLocation, lodBias);
                            samplerBinding.lastAssignedLodBias = lodBias;
                        }
                    }

                    // The last sample a usampler2DMS fetch may name, from the texture
                    // actually bound: a stencil texture's real count is not an integer
                    // color texture's. Keyed like the bias above - a texture's storage or
                    // a unit's binding moving is what invalidates this pass's memo.
                    if (samplerBinding.msSampleMaxLocation >= 0) {
                        const Int sampleMax = std::max(TextureBackendSampleCount(texture), 1) - 1;
                        if (sampleMax != samplerBinding.lastAssignedMsSampleMax) {
                            g_GLESFuncs.glUniform1i(samplerBinding.msSampleMaxLocation, sampleMax);
                            samplerBinding.lastAssignedMsSampleMax = sampleMax;
                        }
                    }

                    if (samplerBinding.uniformType == GL_SAMPLER_2D && texture &&
                        texture->GetTarget() == TextureTarget::Texture2D && effective &&
                        NeedsRawDepthFetchSampler(effective->GetAllSamplerParameters(), texture->GetFormat())) {
                        GetRawDepthFetchSampler()->Bind(unit);
                    } else if (sampler) {
                        SamplerImpl::SyncSampler(*sampler).Bind(unit);
                    } else {
                        SamplerImpl::UnbindSampler(unit);
                    }
                    continue;
                }
                if (memoisable) {
                    // Snapshot the rows AFTER the pass: they are exactly what a
                    // clean replay must find untouched.
                    for (Uint i = 0; i < samplerPassMemo.count; ++i) {
                        samplerPassMemo.rows[i] = SamplerImpl::g_boundSamplersCache[samplerPassMemo.units[i]];
                    }
                    samplerPassMemo.contextId = keys.contextId;
                    samplerPassMemo.unitBindingsEpoch = keys.unitBindingsEpoch;
                    samplerPassMemo.samplingGeneration = keys.samplingGeneration;
                    samplerPassMemo.backendStateVersion = programBackendStateVersion;
                    samplerPassMemo.textureContextGeneration = g_backendContextGeneration;
                    samplerPassMemo.valid = true;
                }
            }
        }
    }

    // Borrowed from the frontend program for the duration of the prepared command.
    PrgramImpl::BackendProgramObjectImpl* GetCurrentBackendProgram() {
        return PrgramImpl::g_currentDrawBackendProgram;
    }

    void SetCurrentBaseInstance(Uint32 baseInstance) {
        if (const auto program = GetCurrentBackendProgram()) {
            program->SetBaseInstance(baseInstance);
        }
    }

    void SetCurrentDrawID(Uint32 drawId) {
        if (const auto program = GetCurrentBackendProgram()) {
            program->SetDrawID(drawId);
        }
    }

    void SetCurrentBaseVertex(Int32 baseVertex) {
        if (const auto program = GetCurrentBackendProgram()) {
            program->SetBaseVertex(baseVertex);
        }
    }

    Bool CurrentProgramReadsDrawID() {
        const auto program = GetCurrentBackendProgram();
        return program != nullptr && program->ReadsDrawID();
    }

    Bool CurrentProgramReadsBaseVertex() {
        const auto program = GetCurrentBackendProgram();
        return program != nullptr && program->ReadsBaseVertex();
    }

    // The two questions above, asked from BEFORE PrepareForDraw - where neither can be
    // answered honestly. GetCurrentBackendProgram only sees a twin that a previous draw
    // already synced, and a twin from before a relink still carries the previous link's
    // uniform locations, so "no" there means "not known yet" at least as often as it
    // means no. The multi-draw compute tier has to decide whether to flatten a batch
    // before PrepareForDraw runs (its dispatch cannot come after the draw state), and
    // flattening a batch that turns out to need per-sub-draw values is unrecoverable -
    // so an unanswerable program counts as needing them.
    Bool CurrentProgramMayNeedPerSubDrawBuiltins(Bool batchCarriesBaseVertices) {
        const auto* frontendProgram = MG_State::pGLContext->GetProgramForDraw().get();
        if (!frontendProgram) return true;
        const auto* program = PrgramImpl::FindProgramTwin(frontendProgram);
        if (!program || program->GetSyncedLinkVersion() != frontendProgram->GetLinkVersion()) return true;
        return program->ReadsDrawID() || (batchCarriesBaseVertices && program->ReadsBaseVertex());
    }
} // namespace MobileGL::MG_Backend::DirectGLES
