// MobileGL - MobileGL/MG_Backend/DirectGLES/ManagersFramebuffers.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "DirectGLESInternal.h"
#include "ManagersInternal.h"

namespace MobileGL::MG_Backend::DirectGLES {
    namespace FramebufferImpl {
        namespace {
            // Per-context ownership keeps window and application FBO names in their native namespaces.
            struct FramebufferObjects {
                Vector<BackendFramebufferObject*> Live;
                Vector<GLuint> Retired;
            };
            UnorderedMap<Uint64, FramebufferObjects>& Framebuffers() {
                static auto& objects = *new UnorderedMap<Uint64, FramebufferObjects>();
                return objects;
            }

            void DeleteFramebuffer(GLuint id) {
                NoteFramebufferIdDeleted(id);
                TextureImpl::DeleteDrawTextureFramebuffer(id);
                g_GLESFuncs.glDeleteFramebuffers(1, &id);
            }
        } // namespace

        SizeT ColorAttachmentCount() {
            return std::clamp<Int>(g_GLESCapabilities.MaxColorAttachments, 0, 32);
        }

        BackendFramebufferObject::BackendFramebufferObject(const FramebufferObject& framebuffer)
            : m_framebuffer(framebuffer), m_nativeContextSerial(CurrentNativeContextSerial()),
              m_contextGeneration(g_backendContextGeneration) {
            m_frontendDrawBuffers.fill(FramebufferAttachmentType::None);
            m_frontendDrawBuffers[0] = FramebufferAttachmentType::Color0;
            for (Uint i = 0; i < ColorSlots; ++i)
                m_backendColorSlots[i] = GL_COLOR_ATTACHMENT0 + i;
            m_physicalAttachments.fill(NativeAttachment{});
            m_syncedDefaults = {0, 0, 0, 0, GL_FALSE};
            g_GLESFuncs.glGenFramebuffers(1, &m_backendFBOId);
            Framebuffers()[m_nativeContextSerial].Live.push_back(this);
        }

        BackendFramebufferObject::~BackendFramebufferObject() {
            if (InProcessTeardown()) return;
            const auto it = Framebuffers().find(m_nativeContextSerial);
            if (it == Framebuffers().end()) return;
            std::erase(it->second.Live, this);
            if (!m_backendFBOId || m_contextGeneration != g_backendContextGeneration) return;
            if (OwnsCurrentContext() && IsBackendContextCurrentOnThisThread()) {
                DeleteFramebuffer(m_backendFBOId);
            } else {
                it->second.Retired.push_back(m_backendFBOId);
            }
        }

        void OnNativeContextDestroyed(Uint64 serial) {
            Framebuffers().erase(serial);
        }

        void ForEachFramebufferTwin(const std::function<void(BackendFramebufferObject&)>& callback) {
            const auto it = Framebuffers().find(CurrentNativeContextSerial());
            if (it == Framebuffers().end()) return;
            for (auto* twin : it->second.Live) {
                if (twin->OwnsCurrentContext()) callback(*twin);
            }
        }

        Bool BackendFramebufferObject::OwnsCurrentContext() const {
            return m_nativeContextSerial == CurrentNativeContextSerial() &&
                   m_contextGeneration == g_backendContextGeneration;
        }

        BackendFramebufferObject* FindFramebufferTwin(const FramebufferObject* framebuffer) {
            auto* twin = framebuffer ? framebuffer->BackendFramebuffer().get() : nullptr;
            return twin && twin->OwnsCurrentContext() ? twin : nullptr;
        }

        BackendFramebufferObject& EnsureFramebufferTwin(const FramebufferObject& framebuffer) {
            auto& twin = framebuffer.BackendFramebuffer();
            if (!twin || !twin->OwnsCurrentContext()) twin = MakeShared<BackendFramebufferObject>(framebuffer);
            return *twin;
        }


        const FramebufferObject* BoundFramebuffer(FramebufferTarget target) {
            if (target == FramebufferTarget::Draw) {
                if (const auto* named = DirectGLESHotTls().namedDrawFramebuffer) return named;
            }
            return MG_State::pGLContext->GetFramebufferBindingSlot(target).GetBoundObject().get();
        }

        void DrainRetiredFramebuffers() {
            const auto it = Framebuffers().find(CurrentNativeContextSerial());
            if (it == Framebuffers().end()) return;
            for (GLuint id : it->second.Retired)
                DeleteFramebuffer(id);
            it->second.Retired.clear();
        }

        void BackendFramebufferObject::Bind(FramebufferTarget target) const {
#ifdef TRACY_ENABLE
            ZoneScopedC(TRACY_ZONECOLOR_BACKEND);
#endif
            if (target == FramebufferTarget::Read)
                BindFramebufferId(GL_READ_FRAMEBUFFER, m_backendFBOId);
            else
                BindFramebufferId(GL_DRAW_FRAMEBUFFER, m_backendFBOId);
        }

        namespace {
            // Driver-level framebuffer-binding shadow (see Managers.h). Indexed by
            // FramebufferTarget {Draw, Read}.
            Array<Uint, SizeT(FramebufferTarget::FramebufferTargetCount)> g_driverFBOBindings = {0, 0};
            Array<Bool, SizeT(FramebufferTarget::FramebufferTargetCount)> g_driverFBOBindingKnown = {false, false};
        } // namespace

        void BindFramebufferId(GLenum fbTarget, Uint id) {
            const Bool bindsDraw = fbTarget == GL_DRAW_FRAMEBUFFER || fbTarget == GL_FRAMEBUFFER;
            const Bool bindsRead = fbTarget == GL_READ_FRAMEBUFFER || fbTarget == GL_FRAMEBUFFER;
            const SizeT drawIdx = SizeT(FramebufferTarget::Draw);
            const SizeT readIdx = SizeT(FramebufferTarget::Read);
            const Bool drawMatches =
                !bindsDraw || (g_driverFBOBindingKnown[drawIdx] && g_driverFBOBindings[drawIdx] == id);
            const Bool readMatches =
                !bindsRead || (g_driverFBOBindingKnown[readIdx] && g_driverFBOBindings[readIdx] == id);
            if (drawMatches && readMatches) {
                return;
            }
            g_GLESFuncs.glBindFramebuffer(fbTarget, id);
            if (bindsDraw) {
                g_driverFBOBindings[drawIdx] = id;
                g_driverFBOBindingKnown[drawIdx] = true;
                if (!drawMatches) TextureImpl::NoteDrawTextureFramebuffer(id);
            }
            if (bindsRead) {
                g_driverFBOBindings[readIdx] = id;
                g_driverFBOBindingKnown[readIdx] = true;
            }
        }

        Uint CurrentFramebufferBinding(FramebufferTarget target) {
            const SizeT idx = SizeT(target);
            if (!g_driverFBOBindingKnown[idx]) {
                // Cold path: pin the shadow from the driver once (init probes and
                // pre-shadow code bind raw but restore what they found).
                GLint binding = 0;
                g_GLESFuncs.glGetIntegerv(target == FramebufferTarget::Read ? GL_READ_FRAMEBUFFER_BINDING
                                                                            : GL_DRAW_FRAMEBUFFER_BINDING,
                                          &binding);
                g_driverFBOBindings[idx] = static_cast<Uint>(binding);
                g_driverFBOBindingKnown[idx] = true;
            }
            return g_driverFBOBindings[idx];
        }

        void NoteFramebufferIdDeleted(Uint id) {
            if (id == 0) {
                return;
            }
            for (SizeT idx = 0; idx < g_driverFBOBindings.size(); ++idx) {
                if (g_driverFBOBindingKnown[idx] && g_driverFBOBindings[idx] == id) {
                    g_driverFBOBindings[idx] = 0; // glDeleteFramebuffers reverts a bound FBO to 0
                }
            }
        }

        void InvalidateFramebufferBindingCache() {
            g_driverFBOBindings = {0, 0};
            g_driverFBOBindingKnown = {false, false};
        }

        Bool BackendFramebufferObject::DetachTexture(GLuint name) {
            Bool detached = false;
            for (SizeT slot = 0; slot < m_physicalAttachments.size(); ++slot) {
                auto& binding = m_physicalAttachments[slot];
                if (!binding || !binding->Texture || binding->Name != name) continue;
                const GLenum point = slot == ColorSlots       ? GL_DEPTH_ATTACHMENT
                                     : slot == ColorSlots + 1 ? GL_STENCIL_ATTACHMENT
                                                              : GL_COLOR_ATTACHMENT0 + slot;
                Bind(FramebufferTarget::Draw);
                g_GLESFuncs.glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, point, GL_RENDERBUFFER, 0);
                binding = NativeAttachment{};
                detached = true;
            }
            if (detached) m_attachmentVersion = ~Uint64{0};
            return detached;
        }

        static Bool IsSnormFormat(TextureInternalFormat format) {
            switch (format) {
            case TextureInternalFormat::R8Snorm:
            case TextureInternalFormat::RG8Snorm:
            case TextureInternalFormat::RGB8Snorm:
            case TextureInternalFormat::RGBA8Snorm:
            case TextureInternalFormat::R16Snorm:
            case TextureInternalFormat::RG16Snorm:
            case TextureInternalFormat::RGB16Snorm:
            case TextureInternalFormat::RGBA16Snorm:
                return true;
            default:
                return false;
            }
        }

        static Bool IsUnormFormat(TextureInternalFormat format) {
            switch (format) {
            case TextureInternalFormat::R16:
            case TextureInternalFormat::RG16:
            case TextureInternalFormat::RGB16:
            case TextureInternalFormat::RGBA16:
                return true;
            default:
                return false;
            }
        }

        Uint32 g_alphaWidenedDrawBufferMask = 0;
        Uint32 g_integerColorDrawBufferMask = 0;

        static Bool IsIntegerColorFormat(TextureInternalFormat format) {
            switch (format) {
            case TextureInternalFormat::R8I:
            case TextureInternalFormat::R8UI:
            case TextureInternalFormat::R16I:
            case TextureInternalFormat::R16UI:
            case TextureInternalFormat::R32I:
            case TextureInternalFormat::R32UI:
            case TextureInternalFormat::RG8I:
            case TextureInternalFormat::RG8UI:
            case TextureInternalFormat::RG16I:
            case TextureInternalFormat::RG16UI:
            case TextureInternalFormat::RG32I:
            case TextureInternalFormat::RG32UI:
            case TextureInternalFormat::RGB8I:
            case TextureInternalFormat::RGB8UI:
            case TextureInternalFormat::RGB16I:
            case TextureInternalFormat::RGB16UI:
            case TextureInternalFormat::RGB32I:
            case TextureInternalFormat::RGB32UI:
            case TextureInternalFormat::RGBA8I:
            case TextureInternalFormat::RGBA8UI:
            case TextureInternalFormat::RGBA16I:
            case TextureInternalFormat::RGBA16UI:
            case TextureInternalFormat::RGBA32I:
            case TextureInternalFormat::RGBA32UI:
            case TextureInternalFormat::RGB10A2UI:
                return true;
            default:
                return false;
            }
        }

        static TextureTarget AttachmentTextureTarget(const FramebufferAttachmentObject& attachment) {
            const auto target = attachment.GetTexture()->GetTarget();
            return target == TextureTarget::External ? TextureTarget::Texture2D : target;
        }

        static TextureUploadTarget AttachmentUploadTarget(const FramebufferAttachmentObject& attachment) {
            const auto target = attachment.GetTextureUploadTarget();
            if (target != TextureUploadTarget::Unknown) return target;
            const auto& targets = attachment.GetTexture()->GetUploadTargets();
            return targets.size() == 1 ? targets.front() : TextureUploadTarget::Unknown;
        }

        // A depth-only scratch FBO can name the image already in the current render pass.
        // Leave its native attachments untouched until a command actually needs that FBO.
        Bool BackendFramebufferObject::ReuseBoundDepthForClear() {
            constexpr SizeT draw = SizeT(FramebufferTarget::Draw);
            if (!g_driverFBOBindingKnown[draw] || !g_driverFBOBindings[draw]) return false;
            const auto* requested = BoundFramebuffer(FramebufferTarget::Draw);
            if (!requested || requested->IsDefaultFramebuffer()) return false;
            const auto& depth = requested->GetAttachment(FramebufferAttachmentType::Depth);
            auto* texture = depth.GetTexture().get();
            if (!texture || texture->GetTarget() != TextureTarget::Texture2D || texture->IsTextureView() ||
                depth.IsLayered() || depth.IsMultiview() || !requested->CheckCompleteness())
                return false;
            for (const auto& attachment : requested->GetAllAttachmentObjects()) {
                if (&attachment != &depth && !attachment.IsEmpty()) return false;
            }

            const auto it = Framebuffers().find(CurrentNativeContextSerial());
            if (it == Framebuffers().end()) return false;
            for (const auto* bound : it->second.Live) {
                if (bound->m_backendFBOId != g_driverFBOBindings[draw]) continue;
                const auto& current = bound->m_framebuffer;
                if (&current == requested || !bound->OwnsCurrentContext() ||
                    bound->m_attachmentVersion != current.GetObjectVersion() ||
                    bound->m_drawVersion != current.GetObjectVersion() ||
                    bound->m_syncedBackendIdGeneration != g_attachmentBackendIdGeneration)
                    return false;
                const auto* twin = TextureImpl::FindTextureTwin(texture);
                if (!twin || !twin->GetBackendTextureId()) return false;
                const NativeAttachment expected{texture->GetLifetimeId(),
                                                twin->GetBackendTextureId(),
                                                depth.GetTextureLevel(),
                                                depth.GetTextureLayer(),
                                                0,
                                                AttachmentUploadTarget(depth),
                                                false,
                                                true};
                if (bound->m_physicalAttachments[ColorSlots] != expected || !current.CheckCompleteness()) return false;
                // A resized companion image can shrink the native clear rectangle.
                for (const auto& attachment : current.GetAllAttachmentObjects()) {
                    if (attachment.IsEmpty()) continue;
                    const auto* other = attachment.GetTexture().get();
                    if (!other || other->GetTarget() != TextureTarget::Texture2D || other->IsTextureView() ||
                        attachment.IsLayered() || attachment.IsMultiview())
                        return false;
                    const auto* storage = TextureImpl::FindTextureTwin(other);
                    if (!storage || !storage->IsStorageSyncClean(*other)) return false;
                }

                bound->ApplyDrawFormatMasks();
                TextureImpl::NoteDriverSideTextureWrite(*texture);
                return true;
            }
            return false;
        }

        static Bool AddsAlpha(const FramebufferAttachmentObject& attachment) {
            const auto format = attachment.GetInternalFormat();
            if (attachment.IsTexture()) {
                return TextureImpl::BackendTextureFormatAddsAlpha(format, AttachmentTextureTarget(attachment));
            }
            return attachment.IsRenderbuffer() && TextureImpl::BackendRenderbufferFormatAddsAlpha(format);
        }

        static const FramebufferAttachmentObject* ReadColorAttachment() {
            const auto* framebuffer = BoundFramebuffer(FramebufferTarget::Read);
            if (!framebuffer || framebuffer->IsDefaultFramebuffer()) return nullptr;
            const auto point = framebuffer->GetReadBuffer();
            if (point < FramebufferAttachmentType::Color0 || point > FramebufferAttachmentType::Color31) return nullptr;
            return &framebuffer->GetAttachment(point);
        }

        Bool IsAlphaWidenedFallbackReadAttachment() {
            const auto* attachment = ReadColorAttachment();
            return attachment && AddsAlpha(*attachment);
        }

        Bool IsFixedPointFallbackReadAttachment() {
            const auto* attachment = ReadColorAttachment();
            return attachment && IsSnormFormat(attachment->GetInternalFormat());
        }

        Bool AttachTextureSurface(GLenum target, GLenum attachment, const FramebufferAttachmentObject& surface,
                                  TextureImpl::BackendTextureObject& texture) {
            const Uint name = texture.GetBackendTextureId();
            if (!name) return false;
            const auto uploadTarget = AttachmentUploadTarget(surface);
            const Int level = surface.GetTextureLevel();
            const Int layer = surface.GetTextureLayer();
            if (surface.IsMultiview()) {
                if (!g_GLESCapabilities.SupportsMultiview || !g_GLESFuncs.glFramebufferTextureMultiviewOVR)
                    return false;
                g_GLESFuncs.glFramebufferTextureMultiviewOVR(target, attachment, name, level, layer,
                                                             surface.GetNumViews());
            } else if (surface.IsLayered()) {
                if (!g_GLESFuncs.glFramebufferTexture) return false;
                g_GLESFuncs.glFramebufferTexture(target, attachment, name, level);
            } else if (uploadTarget == TextureUploadTarget::Texture3D ||
                       uploadTarget == TextureUploadTarget::Texture2DArray ||
                       uploadTarget == TextureUploadTarget::Texture1DArray ||
                       uploadTarget == TextureUploadTarget::CubeMapArray ||
                       uploadTarget == TextureUploadTarget::Texture2DMultisampleArray) {
                if (!g_GLESFuncs.glFramebufferTextureLayer) return false;
                g_GLESFuncs.glFramebufferTextureLayer(target, attachment, name, level, layer);
            } else {
                auto glTarget = TextureImpl::ConvertTextureUploadTargetToBackendGLEnum(uploadTarget);
                if (glTarget == GL_UNKNOWN_MGL) {
                    glTarget = TextureImpl::ConvertTextureTargetToBackendGLEnum(AttachmentTextureTarget(surface));
                }
                const Bool cubeFace =
                    glTarget >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && glTarget <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z;
                if (!cubeFace && glTarget != GL_TEXTURE_2D && glTarget != GL_TEXTURE_2D_MULTISAMPLE) return false;
                if (!texture.HasBackendStorage()) texture.Bind(cubeFace ? GL_TEXTURE_CUBE_MAP : glTarget);
                g_GLESFuncs.glFramebufferTexture2D(target, attachment, glTarget, name, level);
            }
            return true;
        }

        void BackendFramebufferObject::SyncReadBuffer() {
            auto point = m_framebuffer.GetReadBuffer();
            if (point < FramebufferAttachmentType::Color0 || point > FramebufferAttachmentType::Color31 ||
                m_framebuffer.GetAttachment(point).IsEmpty())
                point = FramebufferAttachmentType::None;
            const GLenum selected = GetBackendAttachmentType(point);
            if (selected == m_backendReadBuffer) return;
            Bind(FramebufferTarget::Read);
            g_GLESFuncs.glReadBuffer(selected);
            m_backendReadBuffer = selected;
        }

        void BackendFramebufferObject::UpdateDrawFormatMasks() {
            m_snormMask = m_unormMask = m_widenedAlphaMask = m_integerMask = 0;
            for (Uint i = 0; i < m_frontendDrawBuffers.size(); ++i) {
                const auto point = m_frontendDrawBuffers[i];
                if (point < FramebufferAttachmentType::Color0 || point > FramebufferAttachmentType::Color31) continue;
                const auto& attachment = m_framebuffer.GetAttachment(point);
                if (attachment.IsEmpty()) continue;
                const auto format = attachment.GetInternalFormat();
                if (IsIntegerColorFormat(format)) m_integerMask |= 1u << i;
                if (AddsAlpha(attachment)) m_widenedAlphaMask |= 1u << i;
                if (!IsSnormFormat(format) && !IsUnormFormat(format)) continue;
                const Bool caveat =
                    attachment.IsTexture()
                        ? TextureImpl::ShouldUseCaveatTextureFormat(format, AttachmentTextureTarget(attachment))
                        : TextureImpl::ShouldUseCaveatRenderbufferFormat(format);
                if (caveat) (IsSnormFormat(format) ? m_snormMask : m_unormMask) |= 1u << i;
            }
        }

        void BackendFramebufferObject::ApplyDrawFormatMasks() const {
            PrgramImpl::g_snormFallbackClampOutputMask = m_snormMask;
            PrgramImpl::g_unormFallbackClampOutputMask = m_unormMask;
            g_alphaWidenedDrawBufferMask = m_widenedAlphaMask;
            g_integerColorDrawBufferMask = m_integerMask;
        }

        Bool BackendFramebufferObject::ReadyForIndexedDraw() const {
            if (!m_framebuffer.CheckCompleteness()) return false;
            for (const auto& attachment : m_framebuffer.GetAllAttachmentObjects()) {
                if (attachment.IsLayered() || attachment.IsMultiview()) return false;
                if (const auto* texture = attachment.GetTexture().get()) {
                    const auto* twin = TextureImpl::FindTextureTwin(texture);
                    if (!twin || !twin->IsDrawSyncClean(*texture)) return false;
                }
            }
            return true;
        }

        Bool BackendFramebufferObject::RecomputeBackendColorSlots(
            const FramebufferObject::FramebufferAttachmentArray& stateDrawBuffers) {
            // Only the first GL_MAX_COLOR_ATTACHMENTS points exist in the backend. The frontend's own
            // limit (ValidateColorAttachmentInRange, which reads the clamped
            // GetDynamicParameters().MaxColorAttachments) is never larger than this raw ES cap, so an
            // index the frontend accepted is always < slotCount. Indices at or above it can never own
            // an image and stay on their identity point - never touched, never a GL error.
            const Uint slotCount =
                std::min<Uint>(ColorSlots, static_cast<Uint>(std::max<Int>(g_GLESCapabilities.MaxColorAttachments, 1)));

            GLenum newSlots[ColorSlots];
            for (Uint i = 0; i < ColorSlots; ++i) {
                newSlots[i] = GL_COLOR_ATTACHMENT0 + i;
            }
            Bool assigned[ColorSlots] = {false};
            Bool slotTaken[ColorSlots] = {false};

            // 1. ES pins draw-buffer slot s to GL_COLOR_ATTACHMENTs, so an attachment named by draw
            //    buffer slot s has no choice: its image must sit at backend point s. This has to
            //    agree with the compaction the caller just pushed through glDrawBuffers.
            for (Uint s = 0; s < FramebufferObject::MAX_DRAW_BUFFERS && s < slotCount; ++s) {
                const auto frontendBuf = stateDrawBuffers[s];
                if (frontendBuf < FramebufferAttachmentType::Color0 ||
                    frontendBuf > FramebufferAttachmentType::Color31) {
                    continue; // GL_NONE, or a default-framebuffer FRONT/BACK token: never relocated.
                }
                const Uint a = static_cast<Uint>(frontendBuf) - static_cast<Uint>(FramebufferAttachmentType::Color0);
                // Neither guard may ever fire: a duplicate draw buffer is already INVALID_OPERATION
                // and an out-of-range one is rejected by ValidateColorAttachmentInRange. If one did
                // fire the table would disagree with the glDrawBuffers the caller already issued,
                // which is the exact non-injectivity this table exists to remove.
                MOBILEGL_ASSERT(a < slotCount && !assigned[a],
                                "Draw buffer %u names color attachment %u which is out of range or duplicated.", s, a);
                if (a >= slotCount || assigned[a]) {
                    continue;
                }
                newSlots[a] = GL_COLOR_ATTACHMENT0 + s;
                assigned[a] = true;
                slotTaken[s] = true;
            }

            // 2. Everything else keeps its identity point when that point survived step 1. This is
            //    what makes the ordinary drawBuffers[s] == COLOR_ATTACHMENTs case a strict no-op:
            //    the table stays identity, nothing moves, no attachment is re-issued.
            for (Uint a = 0; a < slotCount; ++a) {
                if (assigned[a] || slotTaken[a]) {
                    continue;
                }
                newSlots[a] = GL_COLOR_ATTACHMENT0 + a;
                assigned[a] = true;
                slotTaken[a] = true;
            }

            // 3. What is left are attachments whose identity point step 1 took away. Park them on the
            //    lowest free point. They are not draw buffers, so nothing is rendered through them;
            //    they only have to stay addressable for glReadBuffer and blits, and the map has to
            //    stay injective so reading one of them cannot land on another's image.
            for (Uint a = 0; a < slotCount; ++a) {
                if (assigned[a]) {
                    continue;
                }
                for (Uint s = 0; s < slotCount; ++s) {
                    if (!slotTaken[s]) {
                        newSlots[a] = GL_COLOR_ATTACHMENT0 + s;
                        assigned[a] = true;
                        slotTaken[s] = true;
                        break;
                    }
                }
            }

            Bool moved = false;
            for (Uint a = 0; a < ColorSlots; ++a) {
                if (m_backendColorSlots[a] == newSlots[a]) {
                    continue;
                }
                m_backendColorSlots[a] = newSlots[a];
                moved = true;
            }
            return moved;
        }

        Bool BackendFramebufferObject::AttachmentsCurrent() const {
            using SharedClock = MG_State::GLState::ShareGroupState::SharedClock;
            return m_attachmentVersion == m_framebuffer.GetObjectVersion() &&
                   m_syncedBackendIdGeneration == g_attachmentBackendIdGeneration &&
                   m_sharedAttachmentVersion ==
                       MG_State::pGLContext->GetShareGroup()->ReadSharedClock(SharedClock::FramebufferAttachment);
        }

        void BackendFramebufferObject::SyncToBackend(FramebufferTarget target) {
            using SharedClock = MG_State::GLState::ShareGroupState::SharedClock;
            const Uint64 sharedVersion =
                MG_State::pGLContext->GetShareGroup()->ReadSharedClock(SharedClock::FramebufferAttachment);
            const Uint64 version = m_framebuffer.GetObjectVersion();
            Bool remapped = false;
            if (target == FramebufferTarget::Draw && m_drawVersion != version) {
                const auto& drawBuffers = m_framebuffer.GetDrawBuffers();
                if (m_frontendDrawBuffers != drawBuffers) {
                    m_frontendDrawBuffers = drawBuffers;
                    remapped = RecomputeBackendColorSlots(drawBuffers);
                    decltype(m_backendDrawBuffers) backend{};
                    GLsizei count = 1;
                    for (Uint i = 0; i < drawBuffers.size(); ++i) {
                        if (drawBuffers[i] == FramebufferAttachmentType::None) continue;
                        backend[i] = GL_COLOR_ATTACHMENT0 + i;
                        count = i + 1;
                    }
                    if (backend != m_backendDrawBuffers) {
                        Bind(FramebufferTarget::Draw);
                        g_GLESFuncs.glDrawBuffers(count, backend.data());
                        m_backendDrawBuffers = backend;
                    }
                }
                m_drawVersion = version;
                UpdateDrawFormatMasks();
            }
            const Bool changed = remapped || version != m_attachmentVersion ||
                                 sharedVersion != m_sharedAttachmentVersion ||
                                 g_attachmentBackendIdGeneration != m_syncedBackendIdGeneration;
            if (changed) {
                SyncAttachments(target, version, sharedVersion);
                UpdateDrawFormatMasks();
            }
            if (remapped) m_syncedReadVersion = ~Uint64{0};
            if (target == FramebufferTarget::Read && (changed || m_syncedReadVersion != version)) {
                SyncReadBuffer();
                m_syncedReadVersion = version;
            }
            if (target == FramebufferTarget::Draw) ApplyDrawFormatMasks();
        }

        void BackendFramebufferObject::SyncAttachments(FramebufferTarget target, Uint64 version, Uint64 sharedVersion) {
            const GLenum glTarget = MG_Util::ConvertFramebufferTargetToGLEnum(target);
            Bool hasAttachment = false;
            Bool allSynced = true;
            const auto syncPoint = [&](FramebufferAttachmentType point, SizeT slot) {
                const auto& attachment = m_framebuffer.GetAttachment(point);
                const GLenum glPoint = GetBackendAttachmentType(point);
                auto& held = m_physicalAttachments[slot];
                NativeAttachment native;
                TextureImpl::BackendTextureObject* texture = nullptr;
                if (attachment.IsTexture()) {
                    auto& frontend = *attachment.GetTexture();
                    auto& twin = *TextureImpl::EnsureTextureTwin(frontend);
                    twin.SyncMipmapsToBackend(frontend);
                    TextureImpl::NoteDriverSideTextureWrite(frontend);
                    texture = &twin;
                    native = {frontend.GetLifetimeId(),     twin.GetBackendTextureId(),
                              attachment.GetTextureLevel(), attachment.GetTextureLayer(),
                              attachment.GetNumViews(),     AttachmentUploadTarget(attachment),
                              attachment.IsLayered(),       true};
                } else if (attachment.IsRenderbuffer()) {
                    const auto& frontend = *attachment.GetRenderbuffer();
                    auto& twin = RenderbufferImpl::EnsureRenderbufferTwin(frontend);
                    twin.SyncToBackend(frontend);
                    native = {frontend.GetLifetimeId(), twin.GetBackendRenderbufferId()};
                }
                hasAttachment |= !attachment.IsEmpty();
                if (held == native) return;
                Bind(target);
                if (texture) {
                    if (!AttachTextureSurface(glTarget, glPoint, attachment, *texture)) {
                        held.reset();
                        allSynced = false;
                        return;
                    }
                } else {
                    g_GLESFuncs.glFramebufferRenderbuffer(glTarget, glPoint, GL_RENDERBUFFER, native.Name);
                }
                held = native;
            };
            const Uint64 idGeneration = g_attachmentBackendIdGeneration;
            for (SizeT i = 0, count = ColorAttachmentCount(); i < count; ++i) {
                const auto point =
                    static_cast<FramebufferAttachmentType>(static_cast<SizeT>(FramebufferAttachmentType::Color0) + i);
                syncPoint(point, GetBackendAttachmentType(point) - GL_COLOR_ATTACHMENT0);
            }
            syncPoint(FramebufferAttachmentType::Depth, ColorSlots);
            syncPoint(FramebufferAttachmentType::Stencil, ColorSlots + 1);

            if (!hasAttachment) {
                const Array<Int, 5> values{
                    m_framebuffer.GetDefaultWidth(), m_framebuffer.GetDefaultHeight(), m_framebuffer.GetDefaultLayers(),
                    std::min(m_framebuffer.GetDefaultSamples(), g_GLESCapabilities.MaxFramebufferSamples),
                    m_framebuffer.GetDefaultFixedSampleLocations() ? GL_TRUE : GL_FALSE};
                constexpr Array<GLenum, 5> params{GL_FRAMEBUFFER_DEFAULT_WIDTH, GL_FRAMEBUFFER_DEFAULT_HEIGHT,
                                                  GL_FRAMEBUFFER_DEFAULT_LAYERS, GL_FRAMEBUFFER_DEFAULT_SAMPLES,
                                                  GL_FRAMEBUFFER_DEFAULT_FIXED_SAMPLE_LOCATIONS};
                for (SizeT i = 0; i < params.size(); ++i) {
                    if (values[i] == m_syncedDefaults[i] ||
                        (i == 2 && !g_GLESCapabilities.SupportsFramebufferDefaultLayers))
                        continue;
                    Bind(target);
                    g_GLESFuncs.glFramebufferParameteri(glTarget, params[i], values[i]);
                }
                m_syncedDefaults = values;
            }
            m_attachmentVersion = allSynced ? version : ~Uint64{0};
            m_sharedAttachmentVersion = sharedVersion;
            m_syncedBackendIdGeneration = idGeneration;
            // A texture view can remint a name that also appeared at an earlier point in the walk.
            if (idGeneration != g_attachmentBackendIdGeneration) SyncAttachments(target, version, sharedVersion);
        }

        GLenum BackendFramebufferObject::GetBackendAttachmentType(FramebufferAttachmentType frontendAtt) const {
            // Only color attachments are ever relocated; depth/stencil, the default framebuffer's
            // FRONT/BACK names and None map straight through.
            if (frontendAtt < FramebufferAttachmentType::Color0 || frontendAtt > FramebufferAttachmentType::Color31) {
                return MG_Util::ConvertFramebufferAttachmentTypeToGLEnum(frontendAtt);
            }
            // The table is a permutation of the backend color points, so this is the one point that
            // owns this attachment. Searching the draw-buffer array instead returned the identity
            // point for every attachment that was not a draw buffer - which is exactly the point a
            // relocated draw buffer had just taken over, so COLOR_ATTACHMENT0 read back the image of
            // whatever attachment was last made the draw buffer.
            const Uint index = static_cast<Uint>(frontendAtt) - static_cast<Uint>(FramebufferAttachmentType::Color0);
            return m_backendColorSlots[index];
        }

        Uint64 g_attachmentBackendIdGeneration = 0;
    } // namespace FramebufferImpl

    namespace ScratchFBOImpl {
        namespace {
            // ONE SET PER NATIVE CONTEXT: a framebuffer belongs to the context that made it
            // (DirectGLES.h, PerNativeContext), and so does the attachment shadow kept for it.
            struct ScratchSet {
                ScratchFramebuffer temp;
                ScratchFramebuffer blitRead;
                ScratchFramebuffer blitDraw;
                Uint completeTinyFBOId = 0;
                Uint completeTinyRBOId = 0;
            };
            PerNativeContext<ScratchSet> g_scratchSets;

            // Detach every point the shadow no longer vouches for. Used when the
            // shadow is unknown (context reset, texture id deleted while attached).
            void ScrubAllAttachments(ScratchFramebuffer& fb, GLenum fbTarget) {
                g_GLESFuncs.glFramebufferTexture2D(fbTarget, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
                g_GLESFuncs.glFramebufferTexture2D(fbTarget, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
                fb.colorTex = 0;
                fb.colorTarget = 0;
                fb.colorLevel = 0;
                fb.colorLayer = -1;
                fb.depthTex = 0;
                fb.depthTarget = 0;
                fb.depthLevel = 0;
                fb.depthLayer = -1;
                fb.depthHasStencil = false;
                fb.depthIsStencilOnly = false;
                fb.attachmentsKnown = true;
            }

            void PrepareForUse(ScratchFramebuffer& fb, GLenum fbTarget) {
                if (!fb.attachmentsKnown) {
                    ScrubAllAttachments(fb, fbTarget);
                }
            }

            void BeginScratchAttach() {
                if (!g_GLESCapabilities.IsMaliGRenderer) {
                    while (g_GLESFuncs.glGetError() != GL_NO_ERROR) {}
                }
            }

            Bool ScratchAttachmentMatches(GLenum target, GLenum attachment, Uint texture) {
                if (!g_GLESCapabilities.IsMaliGRenderer) return g_GLESFuncs.glGetError() == GL_NO_ERROR;
                const auto matchesPoint = [&](GLenum point) {
                    GLint name = 0;
                    g_GLESFuncs.glGetFramebufferAttachmentParameteriv(target, point,
                                                                      GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &name);
                    return static_cast<Uint>(name) == texture;
                };
                // A combined query is invalid when the two points do not hold the same image.
                const Bool attached = attachment == GL_DEPTH_STENCIL_ATTACHMENT
                                          ? matchesPoint(GL_DEPTH_ATTACHMENT) && matchesPoint(GL_STENCIL_ATTACHMENT)
                                          : matchesPoint(attachment);
                if (!attached) {
                    DrainDriverErrors("scratch framebuffer attachment");
                    g_GLESFuncs.glFramebufferRenderbuffer(target, attachment, GL_RENDERBUFFER, 0);
                }
                return attached;
            }

            // Record the color point as detached when the shadow said something was
            // there; the actual detach call is the caller's (it may be replaced by
            // the new attach directly when the point is being overwritten).
            void RecordNoColor(ScratchFramebuffer& fb) {
                fb.colorTex = 0;
                fb.colorTarget = 0;
                fb.colorLevel = 0;
                fb.colorLayer = -1;
            }

            void RecordNoDepth(ScratchFramebuffer& fb) {
                fb.depthTex = 0;
                fb.depthTarget = 0;
                fb.depthLevel = 0;
                fb.depthLayer = -1;
                fb.depthHasStencil = false;
                fb.depthIsStencilOnly = false;
            }
        } // namespace

        ScratchFramebuffer& TempFramebuffer() {
            return g_scratchSets.Current().temp;
        }
        ScratchFramebuffer& BlitReadFramebuffer() {
            return g_scratchSets.Current().blitRead;
        }
        ScratchFramebuffer& BlitDrawFramebuffer() {
            return g_scratchSets.Current().blitDraw;
        }

        Uint EnsureId(ScratchFramebuffer& fb) {
            if (fb.id == 0) {
                g_GLESFuncs.glGenFramebuffers(1, &fb.id);
                // A fresh FBO has nothing attached and COLOR_ATTACHMENT0 read/draw
                // buffers (the ES defaults for a non-default framebuffer).
                fb.attachmentsKnown = true;
                RecordNoColor(fb);
                RecordNoDepth(fb);
                fb.readBuffer = GL_COLOR_ATTACHMENT0;
                fb.drawBuffer = GL_COLOR_ATTACHMENT0;
            }
            return fb.id;
        }

        void EnsureColorAttachment2D(ScratchFramebuffer& fb, GLenum fbTarget, Uint tex, GLenum texTarget, GLint level) {
            PrepareForUse(fb, fbTarget);
            if (fb.depthTex != 0) {
                g_GLESFuncs.glFramebufferTexture2D(fbTarget, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
                RecordNoDepth(fb);
            }
            if (fb.colorTex == tex && fb.colorTarget == texTarget && fb.colorLevel == level && fb.colorLayer < 0) {
                return;
            }
            if (fb.colorTex != 0) {
                // Detach first: if the new attach fails, the point must read as
                // missing (incomplete FBO), not silently keep the old texture.
                g_GLESFuncs.glFramebufferTexture2D(fbTarget, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
            }
            if (tex == 0) {
                RecordNoColor(fb);
                return;
            }
            BeginScratchAttach();
            g_GLESFuncs.glFramebufferTexture2D(fbTarget, GL_COLOR_ATTACHMENT0, texTarget, tex, level);
            if (!ScratchAttachmentMatches(fbTarget, GL_COLOR_ATTACHMENT0, tex)) {
                RecordNoColor(fb);
                return;
            }
            fb.colorTex = tex;
            fb.colorTarget = texTarget;
            fb.colorLevel = level;
            fb.colorLayer = -1;
        }

        void EnsureColorAttachmentLayer(ScratchFramebuffer& fb, GLenum fbTarget, Uint tex, GLint level, GLint layer) {
            PrepareForUse(fb, fbTarget);
            if (fb.depthTex != 0) {
                g_GLESFuncs.glFramebufferTexture2D(fbTarget, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
                RecordNoDepth(fb);
            }
            if (fb.colorTex == tex && fb.colorTarget == 0 && fb.colorLevel == level && fb.colorLayer == layer) {
                return;
            }
            if (fb.colorTex != 0) {
                g_GLESFuncs.glFramebufferTexture2D(fbTarget, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
            }
            if (tex == 0) {
                RecordNoColor(fb);
                return;
            }
            BeginScratchAttach();
            g_GLESFuncs.glFramebufferTextureLayer(fbTarget, GL_COLOR_ATTACHMENT0, tex, level, layer);
            if (!ScratchAttachmentMatches(fbTarget, GL_COLOR_ATTACHMENT0, tex)) {
                RecordNoColor(fb);
                return;
            }
            fb.colorTex = tex;
            fb.colorTarget = 0;
            fb.colorLevel = level;
            fb.colorLayer = layer;
        }

        void EnsureDepthAttachment2D(ScratchFramebuffer& fb, GLenum fbTarget, Uint tex, GLenum texTarget, GLint level,
                                     Bool withStencil, Bool stencilOnly) {
            PrepareForUse(fb, fbTarget);
            if (fb.colorTex != 0) {
                g_GLESFuncs.glFramebufferTexture2D(fbTarget, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
                RecordNoColor(fb);
            }
            if (fb.depthTex == tex && fb.depthTarget == texTarget && fb.depthLevel == level && fb.depthLayer < 0 &&
                fb.depthHasStencil == withStencil && fb.depthIsStencilOnly == stencilOnly) {
                return;
            }
            if (fb.depthTex != 0) {
                // One call clears both depth and stencil points regardless of how
                // the previous attachment was made.
                g_GLESFuncs.glFramebufferTexture2D(fbTarget, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
            }
            if (tex == 0) {
                RecordNoDepth(fb);
                return;
            }
            BeginScratchAttach();
            // A stencil-only texture has no depth point to attach at, and a depth one has no
            // stencil point; GL_DEPTH_STENCIL_ATTACHMENT is only the combined texture's form.
            const GLenum attachment =
                stencilOnly ? GL_STENCIL_ATTACHMENT : (withStencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT);
            g_GLESFuncs.glFramebufferTexture2D(fbTarget, attachment, texTarget, tex, level);
            if (!ScratchAttachmentMatches(fbTarget, attachment, tex)) {
                RecordNoDepth(fb);
                return;
            }
            fb.depthTex = tex;
            fb.depthTarget = texTarget;
            fb.depthLayer = -1;
            fb.depthLevel = level;
            fb.depthHasStencil = withStencil;
            fb.depthIsStencilOnly = stencilOnly;
        }

        // The layer-point sibling of EnsureColorAttachmentLayer above, for a view's mip chain in
        // a depth-only storage owner. depthTarget == 0 is the marker that this point was made
        // with glFramebufferTextureLayer, exactly as colorTarget == 0 is on the color side, so a
        // later 2D attach to the same level is never deduped against it.
        void EnsureDepthAttachmentLayer(ScratchFramebuffer& fb, GLenum fbTarget, Uint tex, GLint level, GLint layer) {
            PrepareForUse(fb, fbTarget);
            if (fb.colorTex != 0) {
                g_GLESFuncs.glFramebufferTexture2D(fbTarget, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
                RecordNoColor(fb);
            }
            if (fb.depthTex == tex && fb.depthTarget == 0 && fb.depthLevel == level && fb.depthLayer == layer &&
                !fb.depthHasStencil && !fb.depthIsStencilOnly) {
                return;
            }
            if (fb.depthTex != 0) {
                g_GLESFuncs.glFramebufferTexture2D(fbTarget, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
            }
            if (tex == 0) {
                RecordNoDepth(fb);
                return;
            }
            BeginScratchAttach();
            g_GLESFuncs.glFramebufferTextureLayer(fbTarget, GL_DEPTH_ATTACHMENT, tex, level, layer);
            if (!ScratchAttachmentMatches(fbTarget, GL_DEPTH_ATTACHMENT, tex)) {
                RecordNoDepth(fb);
                return;
            }
            fb.depthTex = tex;
            fb.depthTarget = 0;
            fb.depthLevel = level;
            fb.depthLayer = layer;
            fb.depthHasStencil = false;
            fb.depthIsStencilOnly = false;
        }

        void EnsureReadBuffer(ScratchFramebuffer& fb, GLenum readBuffer) {
            if (fb.readBuffer == readBuffer) {
                return;
            }
            g_GLESFuncs.glReadBuffer(readBuffer);
            fb.readBuffer = readBuffer;
        }

        void EnsureDrawBuffer(ScratchFramebuffer& fb, GLenum drawBuffer) {
            if (fb.drawBuffer == drawBuffer) {
                return;
            }
            g_GLESFuncs.glDrawBuffers(1, &drawBuffer);
            fb.drawBuffer = drawBuffer;
        }

        Uint EnsureCompleteTinyFramebufferId() {
            ScratchSet& set = g_scratchSets.Current();
            Uint& g_completeTinyFBOId = set.completeTinyFBOId;
            Uint& g_completeTinyRBOId = set.completeTinyRBOId;
            if (g_completeTinyFBOId != 0) {
                return g_completeTinyFBOId;
            }
            // One-time creation: the renderbuffer binding is context state with no
            // shadow, so save/restore it by query here (cold path only).
            GLint prevRenderbuffer = 0;
            g_GLESFuncs.glGetIntegerv(GL_RENDERBUFFER_BINDING, &prevRenderbuffer);
            g_GLESFuncs.glGenFramebuffers(1, &g_completeTinyFBOId);
            g_GLESFuncs.glGenRenderbuffers(1, &g_completeTinyRBOId);
            FramebufferImpl::BindFramebufferId(GL_FRAMEBUFFER, g_completeTinyFBOId);
            g_GLESFuncs.glBindRenderbuffer(GL_RENDERBUFFER, g_completeTinyRBOId);
            g_GLESFuncs.glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, 1, 1);
            g_GLESFuncs.glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER,
                                                  g_completeTinyRBOId);
            const GLenum drawBuffer = GL_COLOR_ATTACHMENT0;
            g_GLESFuncs.glDrawBuffers(1, &drawBuffer);
            g_GLESFuncs.glReadBuffer(GL_COLOR_ATTACHMENT0);
            MOBILEGL_ASSERT(g_GLESFuncs.glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                            "Scratch 1x1 framebuffer is incomplete.");
            g_GLESFuncs.glBindRenderbuffer(GL_RENDERBUFFER, static_cast<Uint>(prevRenderbuffer));
            return g_completeTinyFBOId;
        }

        void NoteTextureIdDeleted(Uint textureId) {
            if (textureId == 0) {
                return;
            }
            // Textures ARE shared, so the deleted id may sit in any context's scratch FBO.
            g_scratchSets.ForEach([textureId](ScratchSet& set) {
                for (ScratchFramebuffer* fb : {&set.temp, &set.blitRead, &set.blitDraw}) {
                    if (fb->colorTex == textureId || fb->depthTex == textureId) {
                        fb->attachmentsKnown = false;
                    }
                }
            });
        }

        void OnBackendContextDestroyed() {
            g_scratchSets.Clear();
        }
    } // namespace ScratchFBOImpl

    namespace PixelStoreImpl {
        namespace {
            PackState g_packState;
            Bool g_packStateKnown = false;

            void PinPackState(const PackState& value) {
                g_GLESFuncs.glPixelStorei(GL_PACK_ALIGNMENT, value.Alignment);
                g_GLESFuncs.glPixelStorei(GL_PACK_ROW_LENGTH, value.RowLength);
                g_GLESFuncs.glPixelStorei(GL_PACK_SKIP_ROWS, value.SkipRows);
                g_GLESFuncs.glPixelStorei(GL_PACK_SKIP_PIXELS, value.SkipPixels);
                g_packState = value;
                g_packStateKnown = true;
            }
        } // namespace

        void ApplyPackState(const PackState& desired) {
            if (!g_packStateKnown) {
                PinPackState(desired);
                return;
            }
            if (desired.Alignment != g_packState.Alignment) {
                g_GLESFuncs.glPixelStorei(GL_PACK_ALIGNMENT, desired.Alignment);
                g_packState.Alignment = desired.Alignment;
            }
            if (desired.RowLength != g_packState.RowLength) {
                g_GLESFuncs.glPixelStorei(GL_PACK_ROW_LENGTH, desired.RowLength);
                g_packState.RowLength = desired.RowLength;
            }
            if (desired.SkipRows != g_packState.SkipRows) {
                g_GLESFuncs.glPixelStorei(GL_PACK_SKIP_ROWS, desired.SkipRows);
                g_packState.SkipRows = desired.SkipRows;
            }
            if (desired.SkipPixels != g_packState.SkipPixels) {
                g_GLESFuncs.glPixelStorei(GL_PACK_SKIP_PIXELS, desired.SkipPixels);
                g_packState.SkipPixels = desired.SkipPixels;
            }
        }

        PackState CurrentPackState() {
            if (!g_packStateKnown) {
                // Fresh/unknown context: pin to the GL defaults (what a new context
                // starts with; writing them makes the shadow authoritative either way).
                PinPackState(PackState{});
            }
            return g_packState;
        }

        void InvalidatePackStateCache() {
            g_packStateKnown = false;
        }
    } // namespace PixelStoreImpl

    namespace RenderbufferImpl {
        BackendRenderbufferObject& EnsureRenderbufferTwin(const RenderbufferObject& renderbuffer) {
            auto& twin = renderbuffer.BackendRenderbuffer();
            if (!twin || !twin->OwnsCurrentNamespace()) twin = MakeShared<BackendRenderbufferObject>();
            return *twin;
        }

        BackendRenderbufferObject::BackendRenderbufferObject()
            : m_contextGeneration(g_backendContextGeneration), m_nativeNamespace(ActiveNativeContext().Objects),
              m_nativeNamespaceSerial(CurrentNativeObjectNamespaceSerial()) {
            g_GLESFuncs.glGenRenderbuffers(1, &m_backendRBOId);
        }

        Bool BackendRenderbufferObject::OwnsCurrentNamespace() const {
            return m_contextGeneration == g_backendContextGeneration &&
                   m_nativeNamespaceSerial == CurrentNativeObjectNamespaceSerial();
        }

        BackendRenderbufferObject::~BackendRenderbufferObject() {
            if (InProcessTeardown() || !m_backendRBOId) return;
            if (m_contextGeneration != g_backendContextGeneration || !g_GLESFuncs.glDeleteRenderbuffers) return;
            if (OwnsCurrentNamespace() && IsBackendContextCurrentOnThisThread()) {
                g_GLESFuncs.glDeleteRenderbuffers(1, &m_backendRBOId);
            } else if (auto objects = m_nativeNamespace.lock()) {
                objects->RetireRenderbuffer(m_backendRBOId);
            }
        }

        void BackendRenderbufferObject::SyncToBackend(const RenderbufferObject& renderbuffer) {
            if (m_storageVersion == renderbuffer.GetStorageVersion()) return;
            g_GLESFuncs.glBindRenderbuffer(GL_RENDERBUFFER, m_backendRBOId);
            if (!renderbuffer.IsAllocated()) return;

            const auto format = renderbuffer.GetInternalFormat();
            GLenum glInternalFormat, glType, glFormat;
            TextureImpl::GenerateRenderbufferFormatInfo(format, &glInternalFormat, &glFormat, &glType);
            DebugImpl::ErrorLopper::Clear();
            const Int samples = renderbuffer.GetSamples();
            if (samples > 0) {
                const auto backendSamples = ClampSamplesToBackendSupport(GetRenderbufferFormatCapabilityTargetIndex(),
                                                                         format, glFormat, samples);
                g_GLESFuncs.glRenderbufferStorageMultisample(GL_RENDERBUFFER, backendSamples, glInternalFormat,
                                                             renderbuffer.GetWidth(), renderbuffer.GetHeight());
            } else {
                g_GLESFuncs.glRenderbufferStorage(GL_RENDERBUFFER, glInternalFormat, renderbuffer.GetWidth(),
                                                  renderbuffer.GetHeight());
            }
            if (g_GLESFuncs.glGetError() == GL_OUT_OF_MEMORY) {
                MG_State::pGLContext->RecordError(
                    ErrorCode::OutOfMemory,
                    MakeUnique<GenericErrorInfo>("DirectGLES", __func__, "Renderbuffer storage allocation failed."));
            }
            DebugImpl::ErrorLopper::Clear();
            m_storageVersion = renderbuffer.GetStorageVersion();
        }
    } // namespace RenderbufferImpl
} // namespace MobileGL::MG_Backend::DirectGLES
