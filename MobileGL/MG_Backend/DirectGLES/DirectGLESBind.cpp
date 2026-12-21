// MobileGL - MobileGL/MG_Backend/DirectGLES/DirectGLESBind.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "BambooFrameTrace.h"
#include "DirectGLESInternal.h"
#include "GpuWriteSet.h"
#include <MG_Backend/IndexedDrawBatch.h>
#include <MG_State/GLState/BufferState/PersistentMapTracker.h>
#include <MG_State/GLState/Core.h>
#include <bit>

namespace MobileGL::MG_Backend::DirectGLES {
    namespace BufferImpl {
        void SyncDrawBuffers(VertexArrayImpl::BackendVertexArrayObject* twin,
                             const MG_State::GLState::VertexArrayObject* vao, Bool indexed, Bool indirect) {
            ProcessDeferredBufferReleases();
            if (twin && vao) {
                auto& tls = DirectGLESHotTls();
                auto& memo = twin->GetResolvedDrawBuffersMemo();
                const Bool hasClientInputs = tls.clientVertices || tls.clientIndices;
                const Uint64 vboEpoch = CurrentVertexBufferMutationEpoch();
                const Uint64 config = vao->GetConfigVersion();
                if (hasClientInputs || !memo.valid || memo.configVersion != config) {
                    memo.count = 0;
                    memo.vboCleanEpoch = 0;
                    const auto& attrs = vao->GetAllAttributes();
                    for (Uint i = 0; i < attrs.size(); ++i) {
                        const auto& attribute = attrs[i];
                        if (!attribute.Enabled) continue;
                        auto* buffer = attribute.Buffer;
                        if (!buffer && tls.clientVertices) buffer = (*tls.clientVertices)[i];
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
                        entry.mutationSerial =
                            entry.resource ? entry.resource->drawMutationSerial.load(std::memory_order_acquire) : 0;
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
                        memo.iboMutationSerial =
                            resource ? resource->drawMutationSerial.load(std::memory_order_acquire) : 0;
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

            // A later indexed draw can enable restart mid-capture. Count from
            // the first draw so unused scatter records remain untouched, even
            // when indirect commands and indices only exist on the GPU.
            if (xfb.scattered) xfb.scatterLayout->Counter = BeginScatterCount();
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

            const auto* vao = MG_State::pGLContext->GetBoundVertexArrayRaw();
            if (!vao) return;
            const Uint64 configVersion = vao->GetConfigVersion();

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
                    if (location >= MG_State::GLState::VertexArrayObject::MAX_VERTEX_ATTRIBS ||
                        !vao->IsAttributeEnabled(location)) {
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

                const auto& currentValue = MG_State::pGLContext->GetCurrentVertexAttribute(location);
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
        const auto* framebuffer = FramebufferImpl::BoundFramebuffer(target);
        if (const auto* twin = framebuffer ? framebuffer->BackendFramebuffer().get() : nullptr) {
            twin->Bind(target);
            return;
        }
        if (FramebufferImpl::CurrentFramebufferBinding(target) != 0) FlushAheadOfWindowBufferUse();
        FramebufferImpl::BindFramebufferId(MG_Util::ConvertFramebufferTargetToGLEnum(target), 0);
    }

    static void RememberIndexedDrawPreparation(VertexArrayImpl::BackendVertexArrayObject* vao,
                                               MG_State::GLState::ProgramObject* frontendProgram,
                                               const TextureImpl::DrawTextureSyncKeys& keys);

    void PrepareForDraw(DrawSyncFlags syncBit) {
#ifdef TRACY_ENABLE
        ZoneScopedC(TRACY_ZONECOLOR_BACKEND);
#endif
        auto& tls = DirectGLESHotTls();
        auto& context = *MG_State::pGLContext;
        const auto* vao = context.GetBoundVertexArrayRaw();
        auto* vaoTwin = VertexArrayImpl::GetVaoTwin(vao);
        const Bool indexed = Bool(syncBit & DrawSyncBit::IndexBuffer);
        const Uint32 baseInstance = VertexArrayImpl::BackendUsesNativeBaseInstance() ? 0 : tls.drawBaseInstance;
        auto* frontendProgram = context.GetProgramForDraw().get();
        const auto textureKeys = TextureImpl::CaptureDrawTextureSyncKeys(frontendProgram);

        BufferImpl::SyncDrawBuffers(vaoTwin, vao, indexed, Bool(syncBit & DrawSyncBit::IndirectBuffer));
        // The draw's integer arrays and the program's narrow-integer seeds.
        IntegerAttributePlan integerPlan = ResolveIntegerAttributePlanForDraw(frontendProgram);
        if (vaoTwin) vaoTwin->Sync(*vao, integerPlan, baseInstance, VertexArrayImpl::BoundIndexBuffer());
        // Start the next draw framebuffer's texture batch before deciding how to upload its textures.
        // Framebuffer synchronization may leave the previous native binding in place until the draw.
        const auto* drawFramebuffer =
            FramebufferImpl::FindFramebufferTwin(FramebufferImpl::BoundFramebuffer(FramebufferTarget::Draw));
        TextureImpl::NoteDrawTextureFramebuffer(drawFramebuffer ? drawFramebuffer->GetBackendFramebufferId() : 0);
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
        FramebufferImpl::SyncDrawFramebuffer();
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
        if (keys.maxTouchedUnit < 0) return fullyResolved;

        // Only the prefix populated below is read. Leave the other units uninitialized.
        struct KeptTarget {
            Uint unit;
            Uint16 mask;
        };
        Array<KeptTarget, MG_State::GLState::TextureState::MAX_TEXTURE_IMAGE_UNITS> keptTargets;
        SizeT keptCount = 0;
        for (const auto& binding : keys.sampledTextures) {
            if (static_cast<Int>(binding.unit) > keys.maxTouchedUnit) break;
            const auto target = binding.texture->GetTarget();
            if (!TextureImpl::IsSupportedTextureTarget(target)) continue;
            if (auto* twin = TextureImpl::FindTextureTwin(binding.texture)) {
                twin->Bind(TextureImpl::ConvertTextureTargetToBackendGLEnum(target), binding.unit);
                const auto backendTargetIndex = static_cast<SizeT>(TextureImpl::MapToBackendTextureTarget(target));
                keptTargets[keptCount++] = {binding.unit, static_cast<Uint16>(Uint16{1} << backendTargetIndex)};
            } else {
                fullyResolved = false;
            }
        }

        // The backend half of glBindTexture(..., 0) for every native target that a unit no
        // longer claims, scanning only units with active entries in the driver binding shadow.
        SizeT keptIndex = 0;
        for (SizeT wordIdx = 0; wordIdx < TextureImpl::g_nonEmptyTextureUnitsMask.size(); ++wordIdx) {
            const Int wordBase = static_cast<Int>(wordIdx * 64);
            if (wordBase > keys.maxTouchedUnit) break;
            Uint64 word = TextureImpl::g_nonEmptyTextureUnitsMask[wordIdx];
            if (keys.maxTouchedUnit < wordBase + 63) {
                const Uint lastBit = static_cast<Uint>(keys.maxTouchedUnit - wordBase);
                word &= (~Uint64{0} >> (63u - lastBit));
            }
            while (word != 0) {
                const Uint bit = static_cast<Uint>(std::countr_zero(word));
                word &= word - 1;
                const Uint unit = static_cast<Uint>(wordBase) + bit;
                while (keptIndex < keptCount && keptTargets[keptIndex].unit < unit) {
                    ++keptIndex;
                }
                const Uint16 keepMask =
                    (keptIndex < keptCount && keptTargets[keptIndex].unit == unit) ? keptTargets[keptIndex].mask : 0;
                Uint16 staleTargets = TextureImpl::g_boundTextureTargetsMask[unit] & static_cast<Uint16>(~keepMask);
                while (staleTargets != 0) {
                    const SizeT targetN = static_cast<SizeT>(std::countr_zero(staleTargets));
                    staleTargets &= static_cast<Uint16>(staleTargets - 1);
                    const auto backendTarget = static_cast<TextureTarget>(targetN);
                    if (!TextureImpl::IsSupportedTextureTarget(backendTarget)) continue;
                    TextureImpl::UnbindTexture(unit, MG_Util::ConvertTextureTargetToGLEnum(backendTarget));
                }
            }
        }
        return fullyResolved;
    }

    Uint64 g_unitSamplerWalkContextId = 0;
    Uint64 g_unitSamplerWalkEpoch = 0;
    Int g_unitSamplerWalkMaxUnit = -1;
    Uint g_unitSamplerWalkContextGeneration = 0;
    Bool g_unitSamplerWalkValid = false;
    static Uint64 g_unitSamplerWalkSamplingGeneration = 0;
    static Uint64 g_unitSamplerWalkCacheVersion = 0;

    void BindCurrentUnitSamplers(const TextureImpl::DrawTextureSyncKeys& keys) {
        const Int maxTouchedUnit = keys.maxTouchedUnit;
        if (g_unitSamplerWalkValid && g_unitSamplerWalkContextId == keys.contextId &&
            g_unitSamplerWalkEpoch == keys.samplerBindingsEpoch &&
            g_unitSamplerWalkSamplingGeneration == keys.samplingGeneration &&
            g_unitSamplerWalkMaxUnit == maxTouchedUnit &&
            g_unitSamplerWalkContextGeneration == g_backendContextGeneration &&
            g_unitSamplerWalkCacheVersion == SamplerImpl::g_boundSamplersCacheVersion) {
            return;
        }
        g_unitSamplerWalkValid = false;
        if (maxTouchedUnit >= 0) {
            auto& ctx = *MG_State::pGLContext;
            const auto& frontendMask = ctx.GetBoundSamplerUnitsMask();
            for (SizeT wordIdx = 0; wordIdx < frontendMask.size(); ++wordIdx) {
                const Int wordBase = static_cast<Int>(wordIdx * 64);
                if (wordBase > maxTouchedUnit) break;
                Uint64 word = frontendMask[wordIdx] | SamplerImpl::g_nonEmptySamplerUnitsMask[wordIdx];
                if (maxTouchedUnit < wordBase + 63) {
                    const Uint lastBit = static_cast<Uint>(maxTouchedUnit - wordBase);
                    word &= (~Uint64{0} >> (63u - lastBit));
                }
                while (word != 0) {
                    const Uint bit = static_cast<Uint>(std::countr_zero(word));
                    word &= word - 1;
                    const Int unit = wordBase + static_cast<Int>(bit);
                    const auto& sampler = ctx.GetTextureUnitObject(unit).GetSamplerObject();
                    if (sampler) {
                        SamplerImpl::SyncSampler(*sampler).Bind(static_cast<Uint>(unit));
                    } else {
                        SamplerImpl::UnbindSampler(static_cast<Uint>(unit));
                    }
                }
            }
        }
        g_unitSamplerWalkContextId = keys.contextId;
        g_unitSamplerWalkEpoch = keys.samplerBindingsEpoch;
        g_unitSamplerWalkSamplingGeneration = keys.samplingGeneration;
        g_unitSamplerWalkMaxUnit = maxTouchedUnit;
        g_unitSamplerWalkContextGeneration = g_backendContextGeneration;
        g_unitSamplerWalkCacheVersion = SamplerImpl::g_boundSamplersCacheVersion;
        g_unitSamplerWalkValid = true;
    }

    // Two-way set-associative per-program memo keyed by monotonic lifetime id and
    // validated against the driver texture-binding cache version in O(1) time.
    Array<ResolvedTextureBindingMemo, kResolvedTextureBindingMemoSetCount * kResolvedTextureBindingMemoWays>
        g_resolvedTextureBindingMemos;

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
        const Uint32 programOpaqueUniformVersion = program ? program->GetOpaqueUniformVersion() : 0;
        const Uint64 samplerViewsSerial = keys.sampledSerial;
        const Uint64 contextSerial = keys.contextId;
        auto& memo = g_resolvedTextureBindingMemos[keys.memoSlot];
        const Bool keysMatch =
            (memo.valid && memo.maxTouchedUnit == maxTouchedUnit && memo.contextSerial == contextSerial &&
             memo.samplerViewsSerial == samplerViewsSerial && memo.programLifetime == programLifetime &&
             memo.programLinkVersion == programLinkVersion &&
             memo.programOpaqueUniformVersion == programOpaqueUniformVersion &&
             memo.contextGeneration == g_backendContextGeneration &&
             memo.boundTexturesCacheVersion == TextureImpl::g_boundTexturesCacheVersion);
        if (!keysMatch) {
            memo.valid = false;
            if (ResolveAndBindUnitTextures(keys)) {
                memo.maxTouchedUnit = maxTouchedUnit;
                memo.contextGeneration = g_backendContextGeneration;
                memo.programLifetime = programLifetime;
                memo.programLinkVersion = programLinkVersion;
                memo.programOpaqueUniformVersion = programOpaqueUniformVersion;
                memo.samplerViewsSerial = samplerViewsSerial;
                memo.contextSerial = contextSerial;
                memo.boundTexturesCacheVersion = TextureImpl::g_boundTexturesCacheVersion;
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
            }
            BufferImpl::BindBufferRangeCached(GL_UNIFORM_BUFFER, 0, ringId, static_cast<GLintptr>(slot.offset),
                                              static_cast<GLsizeiptr>(bindSize));
            return;
        }

        const auto id = program.GetBackendGlobalUBOId();
        if (program.GetLastUploadedGlobalUboVersion() != version) {
            g_GLESFuncs.glBindBuffer(GL_UNIFORM_BUFFER, id);
            g_GLESFuncs.glBufferSubData(GL_UNIFORM_BUFFER, 0, size, bytes);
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

    static void BindUniformRange(Uint binding, const BindingSlotRange1D<MG_State::GLState::BufferObject>& point,
                                 const BufferImpl::GLESBufferResource& resource) {
        if (!point.HasExplicitRange()) {
            BufferImpl::BindBufferBaseCached(GL_UNIFORM_BUFFER, binding, resource.id);
            return;
        }
        const auto range = point.GetRange();
        const SizeT start = std::min<SizeT>(range.start, resource.storageSize);
        const SizeT end = std::min<SizeT>(range.end, resource.storageSize);
        BufferImpl::BindBufferRangeCached(GL_UNIFORM_BUFFER, binding, resource.id, static_cast<GLintptr>(start),
                                          static_cast<GLsizeiptr>(end - start));
    }

    namespace {
        using namespace BambooMGL_Backend::IndexedDrawBatch;

        void RememberNativeIndexedVao(VertexArrayImpl::BackendVertexArrayObject* twin, PreparedIndexedDraw& prepared) {
            auto* context = MG_State::pGLContext.get();
            if (!context || context->GetShareGroup()->HasSeveralContexts() || !twin ||
                !twin->CanBindForNativeIndexedDraw())
                return;
            const auto* vao = context->GetBoundVertexArrayRaw();
            const auto* program = context->GetCurrentProgram().get();
            const auto& buffers = twin->GetResolvedDrawBuffersMemo();
            if (!vao || !program || !buffers.valid || !buffers.iboResource ||
                buffers.vboCleanEpoch != BufferImpl::CurrentVertexBufferMutationEpoch() ||
                buffers.iboCleanEpoch != BufferImpl::CurrentIndexBufferMutationEpoch())
                return;
            const auto* index = vao->GetIndexBufferBindingSlot().GetBoundObject().get();
            const Uint32 active = program->GetActiveAttributeLocationMask();
            const auto& attribs = twin->GetPendingAttribValueMaskMemo();
            if (!index || (active && (!attribs.valid || attribs.activeMask != active || attribs.pendingMask))) return;

            const auto* first = buffers.entries.data();
            const Bool cacheAcrossPreparations =
                BufferImpl::CanCacheIndexedBuffer(*buffers.iboResource, prepared.frame) &&
                std::all_of(first, first + buffers.count, [&](const auto& entry) {
                    return BufferImpl::CanCacheIndexedBuffer(*entry.resource, prepared.frame);
                });
            if (cacheAcrossPreparations) {
                for (Uint i = 0; i < buffers.count; ++i)
                    BufferImpl::MarkBufferDrawRole(buffers.entries[i].resource,
                                                   BufferImpl::kBufferDrawRoleIndexedBatch);
                BufferImpl::MarkBufferDrawRole(buffers.iboResource, BufferImpl::kBufferDrawRoleIndexedBatch);
            } else {
                prepared.transientVaoLifetime = vao->GetLifetimeId();
            }
            auto& cached = vao->GetNativeIndexedDraw();
            cached = {
                .BufferIdGeneration = twin->BufferIdGeneration(),
                .ProgramLifetime = program->GetLifetimeId(),
                .IndexLifetime = index->GetLifetimeId(),
                .BatchBufferEpoch = cacheAcrossPreparations ? prepared.batchBufferEpoch : 0,
                .NativeContext = CurrentNativeContextSerial(),
                .ConfigVersion = vao->GetConfigVersion(),
                .ContextGeneration = g_backendContextGeneration,
                .ProgramLinkVersion = program->GetLinkVersion(),
                .BackendVaoId = twin->GetBackendVertexArrayId(),
                .UsesStaticBatchEpoch = cacheAcrossPreparations,
                .Twin = twin,
            };
        }

        Bool SyncIndexedUniformRanges(const PreparedIndexedDraw& prepared, const BindingChanges& changes,
                                      Bool contentChanged) {
            const auto& blocks = prepared.backendProgram->GetUniformBlockBackendIndices();
            auto& context = *prepared.frontendContext;
            for (Uint i = 0; i < blocks.size(); ++i) {
                if (blocks[i] < 0) continue;
                const Uint binding = prepared.frontendProgram->GetUniformBlockBinding(i);
                // Multiple blocks may share a frontend point. A mapped write can affect any of them.
                if (!contentChanged && !changes.UniformBindingChanged(binding)) continue;
                if (binding >= context.GetTouchedBufferBindingPointCount(BufferTarget::Uniform)) continue;
                const auto& point = context.GetBufferBindingPoint(BufferTarget::Uniform, binding);
                auto* buffer = point.GetBoundObject().get();
                auto* resource = BufferImpl::FindBufferResource(buffer);
                if (!resource) return false;
                const auto range = point.GetRange();
                if (point.HasExplicitRange() && (range.end <= range.start || range.end > resource->storageSize))
                    return false;
                if (!BufferImpl::SyncIndexedUniformBuffer(*buffer, *resource)) return false;
                BufferImpl::MarkBufferDrawRole(resource, BufferImpl::kBufferDrawRoleUniform);
                BindUniformRange(i + 1, point, *resource);
            }
            return true;
        }

        Bool RefreshIndexedBufferEpochs(VertexArrayImpl::BackendVertexArrayObject& twin,
                                        MG_State::GLState::VertexArrayObject::NativeIndexedDraw& cached,
                                        Uint64 batchBufferEpoch, const BindingChanges& changes) {
            const auto& memo = twin.GetResolvedDrawBuffersMemo();
            // The VAO holds these buffers alive while its binding versions still match.
            // New bindings use the residency checks in SyncIndexedBindings.
            if (changes.vertices || changes.indices || !memo.valid || memo.configVersion != cached.ConfigVersion ||
                memo.indexLifetime != cached.IndexLifetime)
                return false;
            const auto clean = [](const BufferImpl::GLESBufferResource& resource, Uint64 serial) {
                return BufferImpl::IsIndexedBatchBuffer(resource) &&
                       resource.drawMutationSerial.load(std::memory_order_acquire) == serial;
            };
            for (Uint i = 0; i < memo.count; ++i) {
                const auto& entry = memo.entries[i];
                if (!clean(*entry.resource, entry.mutationSerial)) return false;
            }
            if (!clean(*memo.iboResource, memo.iboMutationSerial)) return false;

            cached.BatchBufferEpoch = batchBufferEpoch;
            return true;
        }

        Bool TryNativeIndexedDraw(State& batch, GLenum mode, GLsizei count, GLenum type, const void* indices,
                                  GLint baseVertex, GLsizei instanceCount) {
            MGL_TRACE_WORK(DRAW_PATH);
            auto& prepared = *static_cast<PreparedIndexedDraw*>(batch.nativeDrawState);
            auto& context = *prepared.frontendContext;
            auto& program = *prepared.frontendProgram;
            const auto* vao = context.GetBoundVertexArrayRaw();
            if (!vao || vao->GetExternalIndex() == 0 ||
                prepared.uniformWriteSetVersion != program.GetUniformWriteSetVersion())
                return false;
            // The stream lock excludes sibling GL commands. Tracked maps can still
            // publish host writes without a GL entry point in between draws.
            Bool uniformDataChanged = false;
            if (prepared.persistentMaps) {
                prepared.persistentMaps->PushDrawConsumers();
                const Uint64 buffers = BufferImpl::CurrentBufferMutationEpoch();
                if (prepared.buffers != buffers) {
                    prepared.batchBufferEpoch = BufferImpl::CurrentIndexedBatchBufferMutationEpoch();
                    // A newly bound buffer may publish its first write before it has a draw role.
                    uniformDataChanged = true;
                    prepared.buffers = buffers;
                }
            }
            if (prepared.bufferIdGeneration != BufferImpl::g_bufferBackendIdGeneration) return false;

            const auto& changes = batch.bindingChanges;
            if (changes.vertexArray && changes.vertexArray != vao->GetLifetimeId()) return false;
            auto& cached = vao->GetNativeIndexedDraw();
            if (!cached.BackendVaoId || cached.ContextGeneration != prepared.contextGeneration ||
                cached.BufferIdGeneration != prepared.bufferIdGeneration || cached.NativeContext != prepared.context ||
                cached.ProgramLifetime != prepared.frontendProgramLifetime ||
                cached.ProgramLinkVersion != prepared.frontendLinkVersion ||
                (!changes.vertices && cached.ConfigVersion != vao->GetConfigVersion()))
                return false;

            const Uint64 index = vao->BoundIndexLifetime();
            const Bool instanced = instanceCount > 1;
            if (!index || (!changes.indices && cached.IndexLifetime != index)) return false;
            if (instanced) {
                if (baseVertex ? !g_GLESFuncs.glDrawElementsInstancedBaseVertex : !g_GLESFuncs.glDrawElementsInstanced)
                    return false;
            } else if (baseVertex && !g_GLESFuncs.glDrawElementsBaseVertex) {
                return false;
            }
            SizeT indexSize;
            switch (type) {
            case GL_UNSIGNED_BYTE:
                indexSize = 1;
                break;
            case GL_UNSIGNED_SHORT:
                indexSize = 2;
                break;
            case GL_UNSIGNED_INT:
                indexSize = 4;
                break;
            default:
                return false;
            }
            const auto offset = reinterpret_cast<std::uintptr_t>(indices);
            if ((offset & (indexSize - 1)) || offset > Uint64{std::numeric_limits<Uint32>::max()} * indexSize)
                return false;

            auto* twin = static_cast<VertexArrayImpl::BackendVertexArrayObject*>(cached.Twin);
            if (!cached.UsesStaticBatchEpoch) {
                if (prepared.transientVaoLifetime != vao->GetLifetimeId()) return false;
                if (prepared.persistentMaps &&
                    (prepared.vertexBufferEpoch != BufferImpl::CurrentVertexBufferMutationEpoch() ||
                     prepared.indexBufferEpoch != BufferImpl::CurrentIndexBufferMutationEpoch()))
                    return false;
            } else if (cached.BatchBufferEpoch != prepared.batchBufferEpoch &&
                       !RefreshIndexedBufferEpochs(*twin, cached, prepared.batchBufferEpoch, changes)) {
                return false;
            }
            if (changes.Any() && prepared.hasGpuWriteTargets) return false;
            if (uniformDataChanged || changes.uniformBindings) {
                if (!SyncIndexedUniformRanges(prepared, changes, uniformDataChanged)) return false;
            }
            const Bool vertexBindingsChanged = changes.vertices || changes.indices;
            if (changes.Any()) {
                if (vertexBindingsChanged) {
                    const auto* buffer =
                        changes.indices ? vao->GetIndexBufferBindingSlot().GetBoundObject().get() : nullptr;
                    Bool cacheAcrossPreparations = cached.UsesStaticBatchEpoch;
                    if (!twin->SyncIndexedBindings(*vao, changes.vertices, buffer, cacheAcrossPreparations))
                        return false;
                    cached.ConfigVersion = vao->GetConfigVersion();
                    cached.IndexLifetime = index;
                    if (!cacheAcrossPreparations) {
                        cached.UsesStaticBatchEpoch = false;
                        prepared.transientVaoLifetime = vao->GetLifetimeId();
                    }
                }
                batch.bindingChanges = {};
                if (batch.incrementalDrawCount) ++*batch.incrementalDrawCount;
            }
            if (prepared.hasGpuWriteTargets) BambooMGL_Backend::DirectGLES::MarkGpuWritesForDraw();
            if (!vertexBindingsChanged) VertexArrayImpl::BindBackendVAOId(cached.BackendVaoId);
            auto& backend = *prepared.backendProgram;
            const Uint32 version = program.GetUBOContentVersion();
            if (version != prepared.uboVersion && prepared.globalUboSize > 0) {
                UploadDrawGlobalConstants<true>(backend, prepared.uboData, prepared.globalUboSize, version,
                                                prepared.globalUboBindSize, prepared.frame, prepared.globalUboRing);
                prepared.uboVersion = version;
            }
            if (baseVertex) {
                backend.SetBaseVertex(baseVertex);
                if (instanced)
                    MGL_TRACE_DRIVER(DRAW, g_GLESFuncs.glDrawElementsInstancedBaseVertex(mode, count, type, indices,
                                                                                         instanceCount, baseVertex));
                else
                    MGL_TRACE_DRIVER(DRAW,
                                     g_GLESFuncs.glDrawElementsBaseVertex(mode, count, type, indices, baseVertex));
                backend.SetBaseVertex(0);
            } else if (instanced) {
                MGL_TRACE_DRIVER(DRAW, g_GLESFuncs.glDrawElementsInstanced(mode, count, type, indices, instanceCount));
            } else {
                MGL_TRACE_DRIVER(DRAW, g_GLESFuncs.glDrawElements(mode, count, type, indices));
            }
            return true;
        }

        Bool DrawTextureReady(const MG_State::GLState::ITextureObject* texture) {
            if (!texture) return true;
            const auto* twin = TextureImpl::FindTextureTwin(texture);
            return twin && twin->IsDrawSyncClean(*texture);
        }

        Bool DrawFramebufferReady() {
            // A separate read target can remain unrealized until a read, copy or blit.
            const auto* framebuffer = FramebufferImpl::BoundFramebuffer(FramebufferTarget::Draw);
            if (!framebuffer) return false;
            if (framebuffer->IsDefaultFramebuffer()) return true;
            const auto* twin = framebuffer->BackendFramebuffer().get();
            return twin && twin->ReadyForIndexedDraw();
        }
    } // namespace

    static void RememberIndexedDrawPreparation([[maybe_unused]] VertexArrayImpl::BackendVertexArrayObject* vao,
                                               MG_State::GLState::ProgramObject* frontendProgram,
                                               const TextureImpl::DrawTextureSyncKeys& keys) {
        auto& indexedDraw = BambooMGL_Backend::IndexedDrawBatch::Current();
        indexedDraw.nativeBindingsReady = false;
        indexedDraw.bindingChanges = {};
        indexedDraw.tryNativeDraw = nullptr;
        if (!std::exchange(indexedDraw.canRememberBindings, false)) return;
        auto* program = GetCurrentBackendProgram();
        constexpr Uint32 stages =
            (1u << static_cast<Uint32>(ShaderStage::Vertex)) | (1u << static_cast<Uint32>(ShaderStage::Fragment));
        if (!program || !frontendProgram || !program->IsBackendProgramUsable() || program->RoutesViewportIndex() ||
            (frontendProgram->GetLinkedStageMask() & ~stages) || MG_State::pGLContext->IsTransformFeedbackActive() ||
            !keys.imageUnits.empty() || !VertexArrayImpl::BoundIndexBuffer() || !DrawFramebufferReady())
            return;
        if (program->NarrowIntegerSeeds().pushed8 || program->NarrowIntegerSeeds().pushed16) return;
        for (const auto& binding : keys.sampledTextures) {
            if (!DrawTextureReady(binding.texture)) return;
        }
        auto& tls = DirectGLESHotTls();
        auto* context = MG_State::pGLContext.get();
        const auto* frontendVao = context ? context->GetBoundVertexArrayRaw() : nullptr;
        if (!frontendVao || frontendVao->UsesClientAttributes() || tls.clientIndices) return;
        tls.preparedIndexedDraw = {.context = CurrentNativeContextSerial(),
                                   .frame = CurrentFrameSerial(),
                                   .buffers = BufferImpl::CurrentBufferMutationEpoch(),
                                   .batchBufferEpoch = BufferImpl::CurrentIndexedBatchBufferMutationEpoch(),
                                   .vertexBufferEpoch = BufferImpl::CurrentVertexBufferMutationEpoch(),
                                   .indexBufferEpoch = BufferImpl::CurrentIndexBufferMutationEpoch(),
                                   .bufferIdGeneration = BufferImpl::g_bufferBackendIdGeneration,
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
            auto& prepared = tls.preparedIndexedDraw;
            auto& mapTracker = MG_State::GLState::PersistentMapTracker::Instance();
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
            RememberNativeIndexedVao(vao, prepared);
            TextureImpl::NoteDrawTextureReads();
            indexedDraw.nativeDrawState = &prepared;
            indexedDraw.tryNativeDraw = TryNativeIndexedDraw;
        }
        indexedDraw.nativeBindingsReady = true;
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
                    BindUniformRange(lastUBOBinding, point, *backendResource);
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
            const Uint32 programOpaqueUniformVersion = frontendProgram.GetOpaqueUniformVersion();
            Bool samplerPassClean = samplerPassMemo.valid && samplerPassMemo.contextId == keys.contextId &&
                                    samplerPassMemo.unitBindingsEpoch == keys.unitBindingsEpoch &&
                                    samplerPassMemo.samplingGeneration == keys.samplingGeneration &&
                                    samplerPassMemo.backendStateVersion == programOpaqueUniformVersion &&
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
                    samplerPassMemo.backendStateVersion = programOpaqueUniformVersion;
                    samplerPassMemo.textureContextGeneration = g_backendContextGeneration;
                    samplerPassMemo.valid = true;
                }
            }
        }
    }

    // Borrowed from the frontend program for the duration of the prepared command.
    PrgramImpl::BackendProgramObjectImpl* GetCurrentBackendProgram() {
        return DirectGLESHotTls().currentDrawProgram;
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
