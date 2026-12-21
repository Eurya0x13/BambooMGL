// MobileGL - MobileGL/MG_Backend/DirectGLES/ManagersTextures.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "ManagersInternal.h"
#include "DirectGLESInternal.h"
#include <MG_Util/Metrics/TextureMetrics.h>
#include <bit>

namespace MobileGL::MG_Backend::DirectGLES {
    static Bool IsAngleLlvmpipeRenderer() {
        return g_GLESCapabilities.IsAngleLlvmpipeRenderer;
    }

    namespace TextureImpl {
        namespace {
            static_assert(static_cast<SizeT>(TextureTarget::TextureTargetCount) <= 16);

            void SetBoundTextureCacheSlot(Uint unit, SizeT targetN, BackendTextureObject* object) {
                g_boundTexturesCache[unit][targetN] = object;
                const Uint16 targetBit = static_cast<Uint16>(Uint16{1} << targetN);
                if (object != nullptr) {
                    g_boundTextureTargetsMask[unit] |= targetBit;
                    g_nonEmptyTextureUnitsMask[unit >> 6u] |= (Uint64{1} << (unit & 63u));
                } else {
                    g_boundTextureTargetsMask[unit] &= static_cast<Uint16>(~targetBit);
                    if (g_boundTextureTargetsMask[unit] == 0) {
                        g_nonEmptyTextureUnitsMask[unit >> 6u] &= ~(Uint64{1} << (unit & 63u));
                    }
                }
                ++g_boundTexturesCacheVersion;
            }

            void ScrubBoundTextureFromCache(const BackendTextureObject* object) {
                for (SizeT wordIdx = 0; wordIdx < g_nonEmptyTextureUnitsMask.size(); ++wordIdx) {
                    Uint64 word = g_nonEmptyTextureUnitsMask[wordIdx];
                    while (word != 0) {
                        const Uint bit = static_cast<Uint>(std::countr_zero(word));
                        word &= word - 1;
                        const Uint unit = static_cast<Uint>(wordIdx * 64) + bit;
                        Uint16 targetMask = g_boundTextureTargetsMask[unit];
                        while (targetMask != 0) {
                            const SizeT targetN = static_cast<SizeT>(std::countr_zero(targetMask));
                            targetMask &= static_cast<Uint16>(targetMask - 1);
                            if (g_boundTexturesCache[unit][targetN] == object) {
                                SetBoundTextureCacheSlot(unit, targetN, nullptr);
                            }
                        }
                    }
                }
            }

            struct RetiredTexture {
                TwinKey owner;
                Uint generation;
                Array<GLuint, 2> names;
            };

            auto& RetiredTextures() {
                static auto& textures = *new Vector<RetiredTexture>();
                return textures;
            }

            TwinKey TextureOwner() {
                TwinKey owner{};
                CurrentTwinKey(&owner);
                return owner;
            }

            void DrainRetiredTextures() {
                auto& retired = RetiredTextures();
                if (retired.empty() || !IsBackendContextCurrentOnThisThread()) return;
                const auto owner = TextureOwner();
                std::erase_if(retired, [&](const RetiredTexture& texture) {
                    if (texture.generation != g_backendContextGeneration) return true;
                    if (texture.owner != owner) return false;
                    g_GLESFuncs.glDeleteTextures(texture.names.size(), texture.names.data());
                    return true;
                });
            }
        } // namespace

        BackendTextureObject* FindTextureTwin(const MG_State::GLState::ITextureObject* texture) {
            auto* twin = texture ? texture->BackendTexture().get() : nullptr;
            return twin && twin->OwnsCurrentNamespace() ? twin : nullptr;
        }

        const SharedPtr<BackendTextureObject>& EnsureTextureTwin(MG_State::GLState::ITextureObject& texture) {
            auto& twin = texture.BackendTexture();
            DrainRetiredTextures();
            if (!twin || !twin->OwnsCurrentNamespace()) twin = MakeShared<BackendTextureObject>();
            return twin;
        }

        void OnShareGroupDestroyed(TwinKey owner) {
            std::erase_if(RetiredTextures(), [owner](const RetiredTexture& texture) { return texture.owner == owner; });
        }

        Bool BackendTextureObject::OwnsCurrentNamespace() const {
            return m_contextGeneration == g_backendContextGeneration && m_owner == TextureOwner();
        }

        BackendTextureObject::BackendTextureObject() : m_owner(TextureOwner()) {
#ifdef TRACY_ENABLE
            ZoneScopedC(TRACY_ZONECOLOR_BACKEND);
#endif
            g_GLESFuncs.glGenTextures(1, &m_backendTextureId);
            m_contextGeneration = g_backendContextGeneration;
            if (m_backendTextureId == 0) {
                MGLOG_E_ONCE("Failed to generate texture object.");
                MGLOG_E_ONCE("ES glGetError(): %s", MG_Util::ConvertGLEnumToString(g_GLESFuncs.glGetError()).c_str());
            } else {
                MGLOG_D("Generated texture object with ID: %u.", m_backendTextureId);
            }
        }

        BackendTextureObject::~BackendTextureObject() {
            if (InProcessTeardown()) {
                return; // see InProcessTeardown(): the driver may be unloaded already
            }
            if (m_backendTextureId == 0) {
                return;
            }
            InvalidatePackedUploadIdentity();
            // Scrub every driver-state shadow that could false-skip when the name
            // or this heap address is recycled - regardless of whether the id can
            // still be deleted.
            ScratchFBOImpl::NoteTextureIdDeleted(m_backendTextureId);
            ScrubBoundTextureFromCache(this);
            // TEMP-EXP (leak texture deletes): /sdcard/MG/exp_leak_texture_deletes.
            // Discriminator for the mali-mem-purge hiccup theory: never hand the
            // driver a texture free, so the purge daemon has nothing to reclaim.
            static const Bool s_expLeakTextureDeletes = [] {
                FILE* f = std::fopen("/sdcard/MG/exp_leak_texture_deletes", "rb");
                if (!f) return false;
                std::fclose(f);
                return true;
            }();
            if (m_contextGeneration == g_backendContextGeneration && g_GLESFuncs.glDeleteTextures &&
                !s_expLeakTextureDeletes) {
                if (OwnsCurrentNamespace() && IsBackendContextCurrentOnThisThread()) {
                    g_GLESFuncs.glDeleteTextures(1, &m_backendTextureId);
                    if (m_bufferImageSplitViewId != 0) g_GLESFuncs.glDeleteTextures(1, &m_bufferImageSplitViewId);
                } else {
                    RetiredTextures().push_back(
                        {m_owner, m_contextGeneration, {m_backendTextureId, m_bufferImageSplitViewId}});
                }
            }
            m_backendTextureId = 0;
            m_bufferImageSplitViewId = 0;
        }

        void BackendTextureObject::Bind(GLenum target, Uint unit) {
#ifdef TRACY_ENABLE
            ZoneScopedC(TRACY_ZONECOLOR_BACKEND);
#endif
            if (g_activeTextureUnit != unit) {
                ActivateTextureUnit(unit);
            }

            auto targetN = static_cast<SizeT>(MG_Util::ConvertGLEnumToTextureTarget(target));
            if (this == g_boundTexturesCache[unit][targetN]) return;

            g_GLESFuncs.glBindTexture(target, m_backendTextureId);
            SetBoundTextureCacheSlot(unit, targetN, this);
        }

        Uint BackendTextureObject::GetBackendTextureId() const {
#ifdef TRACY_ENABLE
            ZoneScopedC(TRACY_ZONECOLOR_BACKEND);
#endif
            return m_backendTextureId;
        }

        // P5e (tx2), CONTRACT-P5E §5.2 / scout G-S2-5. See the declaration.
        // Replaces one level's shadow bytes with what the driver texture holds for it, then copies
        // back the client writes the driver has not been sent yet - exactly the texels written
        // (the level's dirty footprint), not the union box or the rect list, which also span texels
        // the client never wrote and which only the driver's copy holds correctly. Returns false,
        // leaving the shadow untouched, when the driver's copy cannot stand in for the shadow: the
        // client wrote every texel of the level, the level is stored compressed, the driver has no
        // image at this level and extent (defined after the last sync), or the readback cannot be
        // served (a multisample image, a format the driver will not attach to a framebuffer).
        //
        static Bool AdoptDriverLevelIntoShadow(GLuint backendTextureId, BackendTextureObject& backendTexture,
                                               const MG_State::GLState::ITextureObject& stateTextureObject,
                                               MG_State::GLState::TextureObjectMipmap& mipmapObject,
                                               TextureUploadTarget uploadTarget, Uint level) {
            const IntVec3 texelSize = mipmapObject.GetMipmapTexelSize(uploadTarget, level);
            const IntVec3 extent{texelSize.x(), texelSize.y(), std::max(texelSize.z(), 1)};
            const SizeT texelCount =
                static_cast<SizeT>(extent.x()) * static_cast<SizeT>(extent.y()) * static_cast<SizeT>(extent.z());
            Vector<MG_State::GLState::MipmapDirtyRegion> pending;
            mipmapObject.GetStorageDirtyFootprint(uploadTarget, level, pending);
            // Disjoint boxes, so their texels add up; a union box spanning the level is not enough.
            SizeT pendingTexels = 0;
            for (const auto& box : pending) {
                pendingTexels += box.TexelCount();
            }
            if (pendingTexels >= texelCount) return true;
            if (mipmapObject.GetMipmapCompressedFormat(uploadTarget, level) != GL_NONE) return false;
            if (!g_GLESFuncs.glGetTexLevelParameteriv) return false;

            const TextureTarget target = stateTextureObject.GetTarget();
            const GLenum nativeTarget = ConvertTextureTargetToBackendGLEnum(target);
            const GLenum faceTarget = ConvertTextureUploadTargetToBackendGLEnum(uploadTarget);
            const IntVec3 backendExtent = GetBackendUploadSize(target, texelSize);
            GLint driverWidth = 0, driverHeight = 0, driverDepth = 0;
            backendTexture.Bind(nativeTarget);
            g_GLESFuncs.glGetTexLevelParameteriv(faceTarget, static_cast<GLint>(level), GL_TEXTURE_WIDTH, &driverWidth);
            g_GLESFuncs.glGetTexLevelParameteriv(faceTarget, static_cast<GLint>(level), GL_TEXTURE_HEIGHT,
                                                 &driverHeight);
            g_GLESFuncs.glGetTexLevelParameteriv(faceTarget, static_cast<GLint>(level), GL_TEXTURE_DEPTH, &driverDepth);
            if (driverWidth != backendExtent.x() || driverHeight != backendExtent.y() ||
                std::max(driverDepth, 1) != std::max(backendExtent.z(), 1)) {
                // The frontend defined this extent after the last driver sync.
                return true;
            }

            const TextureInternalFormat format = stateTextureObject.GetFormat();
            GLenum shadowFormat = GL_NONE, shadowType = GL_NONE;
            MG_Util::TextureFormatProcessor::NormalizePixelFormat(MG_Util::ConvertTextureInternalFormatToGLEnum(format),
                                                                  {}, nullptr, &shadowFormat, &shadowType);
            Vector<Uint8> snapshot;
            if (!ReadTextureLevelTight(backendTextureId, target, uploadTarget, format, static_cast<GLint>(level),
                                       texelSize, /*sourceUsesImageCarrier=*/false, shadowFormat, shadowType,
                                       snapshot)) {
                return false;
            }
            const SizeT shadowBytes = mipmapObject.GetMipmapByteSize(uploadTarget, level);
            auto* shadow = static_cast<Uint8*>(mipmapObject.MapMipmapData(uploadTarget, level));
            if (shadow == nullptr || snapshot.size() != shadowBytes || texelCount == 0 || shadowBytes % texelCount) {
                return false;
            }

            if (!pending.empty()) {
                // The boxes index the SHADOW's texel grid (a 1D array's layers are its rows), which
                // is also the snapshot's byte order.
                const SizeT bpp = shadowBytes / texelCount;
                const SizeT rowBytes = static_cast<SizeT>(extent.x()) * bpp;
                const SizeT sliceBytes = static_cast<SizeT>(extent.y()) * rowBytes;
                for (const auto& box : pending) {
                    if (box.Empty()) continue;
                    const SizeT spanBytes = static_cast<SizeT>(box.hi.x() - box.lo.x()) * bpp;
                    for (Int z = box.lo.z(); z < box.hi.z(); ++z) {
                        for (Int y = box.lo.y(); y < box.hi.y(); ++y) {
                            const SizeT offset = static_cast<SizeT>(z) * sliceBytes + static_cast<SizeT>(y) * rowBytes +
                                                 static_cast<SizeT>(box.lo.x()) * bpp;
                            Memcpy(snapshot.data() + offset, shadow + offset, spanBytes);
                        }
                    }
                }
            }
            Memcpy(shadow, snapshot.data(), shadowBytes);
            return true;
        }

        void BackendTextureObject::RequireImageBindableStorage(MG_State::GLState::ITextureObject& texture) {
            if (m_imageBindableStorageRequired) return;

            auto* frontend = &texture;
            const auto format = frontend->GetFormat();
            if (m_isInitialized && m_backendStorageImmutable && !GetImageBindableStorageWidening(format) &&
                frontend->GetStorageType() != TextureStorageType::Buffer) {
                m_imageBindableStorageRequired = true;
                m_forceTextureParamsResync = true;
                return;
            }

            auto* mipmap = MG_State::GLState::AsMipmapTexture(frontend);
            if (mipmap != nullptr && !frontend->IsTextureView()) {
                static const Bool forceReadbackFailure =
                    std::getenv("MGITEST_ESPRYT_FORCE_REMINT_READBACK_FAILURE") != nullptr;
                Vector<std::pair<TextureUploadTarget, Uint>> levels;
                for (const auto uploadTarget : frontend->GetUploadTargets()) {
                    for (Uint level = 0; level < mipmap->GetMipmapLevelCount(); ++level) {
                        const auto extent = mipmap->GetMipmapTexelSize(uploadTarget, level);
                        if (extent.x() <= 0 || extent.y() <= 0 || extent.z() <= 0) continue;
                        if (m_isInitialized && m_cpuShadowStale &&
                            (forceReadbackFailure || !AdoptDriverLevelIntoShadow(m_backendTextureId, *this, *frontend,
                                                                                 *mipmap, uploadTarget, level))) {
                            MGLOG_E_ONCE("Cannot preserve GPU-written pixels during image storage conversion.");
                            return;
                        }
                        levels.emplace_back(uploadTarget, level);
                    }
                }
                if (m_isInitialized && forceReadbackFailure) {
                    MGLOG_D("remint-readback-fallback: frontend pixels are current");
                }
                for (const auto& [target, level] : levels)
                    mipmap->MarkStorageDirty(target, level);
            }
            m_imageBindableStorageRequired = true;
            m_isInitialized = false;
            m_forceTextureParamsResync = true;
        }

        void BackendTextureObject::RecreateBackendTexture() {
            InvalidatePackedUploadIdentity();
            if (m_backendTextureId != 0) {
                ScratchFBOImpl::NoteTextureIdDeleted(m_backendTextureId);
                // Application FBO twins that attached the dying id memoize on FRONTEND
                // attachment versions, which this backend-side re-mint does not move;
                // without this bump their driver FBOs would keep the deleted name
                // attached forever (see g_attachmentBackendIdGeneration).
                ++FramebufferImpl::g_attachmentBackendIdGeneration;
                if (m_contextGeneration == g_backendContextGeneration) {
                    g_GLESFuncs.glDeleteTextures(1, &m_backendTextureId);
                }
                ScrubBoundTextureFromCache(this);
            }

            g_GLESFuncs.glGenTextures(1, &m_backendTextureId);
            m_contextGeneration = g_backendContextGeneration;
            if (m_backendTextureId == 0) {
                MGLOG_E_ONCE("Failed to regenerate texture object.");
                MGLOG_E_ONCE("ES glGetError(): %s", MG_Util::ConvertGLEnumToString(g_GLESFuncs.glGetError()).c_str());
            } else {
                MGLOG_D("Regenerated texture object with ID: %u.", m_backendTextureId);
            }
            m_isInitialized = false;
            m_backendStorageImmutable = false;
            m_prevTextureInfo = {};
            // The new ES texture starts at the ES defaults, so every parameter this object had
            // already pushed onto the old one is gone. The change-detection caches below would
            // otherwise still claim those values are in force and SyncTextureParamsToBackend
            // would skip the whole pass on the unchanged params version, leaving the driver
            // texture at defaults for the rest of its life. Latent for swizzle, LOD range and
            // border color long before GL_DEPTH_STENCIL_TEXTURE_MODE joined them; the mode
            // makes it visible because falling back to the default silently samples the wrong
            // aspect rather than merely mis-filtering.
            m_cacheLodRange = {0, 1000};
            m_cacheBorderColor = {0.0f, 0.0f, 0.0f, 0.0f};
            m_cacheBorderColorI = {};
            m_cacheBorderColorUI = {};
            m_cacheBorderColorForm = BorderColorForm::Float;
            m_cacheSwizzleParams = {TextureSwizzleParam::Red, TextureSwizzleParam::Green, TextureSwizzleParam::Blue,
                                    TextureSwizzleParam::Alpha};
            m_cacheDepthStencilTextureMode = GL_DEPTH_COMPONENT;
            m_forceTextureParamsResync = true;
            // The filter/wrap/LOD cache belongs to the name that just went away, and its gate is
            // the frontend SAMPLER's version, which a backend re-mint does not move - so without
            // this the new driver texture keeps the ES defaults for life. See m_forceSamplerResync.
            m_cacheSamplerParameters = SamplerParameters{};
            m_forceSamplerResync = true;
        }

        void ExerciseDefaultUnpackScopeForTesting() {
            const ScopedDefaultUnpackState scope;
        }

        // See Managers.h. One flag for every context, like the image-unit high-water mark: a
        // dispatch on another context can consume an upload's flag before the uploading
        // context's own dispatch sees it - a hole only a shared texture re-uploaded on one context
        // and image-accessed on another can fall into, and GL wants a fence between those anyway.
        static Bool g_inPlaceTextureUploadPending = false;

        void NoteInPlaceTextureUpload() {
            g_inPlaceTextureUploadPending = true;
        }

        GLbitfield TakeInPlaceTextureUploadBarrierBits() {
            if (!g_inPlaceTextureUploadPending) return 0;
            g_inPlaceTextureUploadPending = false;
            return GL_TEXTURE_UPDATE_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT;
        }

        // Components per texel the frontend format's client data carries. Only the three-channel
        // formats that can be widened to a four-channel render target need an answer (see
        // PrepareChannelWidenedUpload); everything else keeps its own layout and reports 0.
        Uint GetWidenableClientComponentCount(TextureInternalFormat format) {
            switch (format) {
            case TextureInternalFormat::RGB8Snorm:
            case TextureInternalFormat::RGB16Snorm:
            case TextureInternalFormat::RGB16:
            case TextureInternalFormat::RGB10: // stored as RGB16 (UNorm16 shadow)
            case TextureInternalFormat::RGB12: // stored as RGB16 (UNorm16 shadow)
            case TextureInternalFormat::RGB16F:
            case TextureInternalFormat::RGB32F:
            case TextureInternalFormat::SRGB8:
            case TextureInternalFormat::RGB8I:
            case TextureInternalFormat::RGB8UI:
            case TextureInternalFormat::RGB16I:
            case TextureInternalFormat::RGB16UI:
            case TextureInternalFormat::RGB32I:
            case TextureInternalFormat::RGB32UI:
                return 3;
            default:
                return 0;
            }
        }

        // True when the widened format's client data is integer rather than normalized. The two
        // classes share every narrow component type - GL_RGB8I and GL_RGB8_SNORM are both uploaded
        // as GL_BYTE - but their "1.0" differs: an integer channel's one is the integer 1, a
        // normalized channel's is the saturated field. The type alone cannot tell them apart, so
        // the source format has to.
        Bool IsIntegerWidenableFormat(TextureInternalFormat format) {
            switch (format) {
            case TextureInternalFormat::RGB8I:
            case TextureInternalFormat::RGB8UI:
            case TextureInternalFormat::RGB16I:
            case TextureInternalFormat::RGB16UI:
            case TextureInternalFormat::RGB32I:
            case TextureInternalFormat::RGB32UI:
                return true;
            default:
                return false;
            }
        }
        // The ES entry point for EXT/OES_texture_view, whichever spelling this driver brought.
        // Callers must have checked g_GLESCapabilities.SupportsTextureView first - the capability
        // is the extension AND the pointer, because eglGetProcAddress hands back live-looking
        // stubs (see AcquireGLESFunctions).
        static MG_External::GLES::glTextureViewEXT_PTR ResolveTextureViewEntryPoint() {
            if (g_GLESFuncs.glTextureViewEXT != nullptr) {
                return g_GLESFuncs.glTextureViewEXT;
            }
            return reinterpret_cast<MG_External::GLES::glTextureViewEXT_PTR>(g_GLESFuncs.glTextureViewOES);
        }

        void BackendTextureObject::SyncTextureViewToBackend(const MG_State::GLState::ITextureObject& view) {
            if (!g_GLESCapabilities.SupportsTextureView) {
                MGLOG_E_ONCE("Texture view %u requires EXT/OES_texture_view.", view.GetExternalIndex());
                return;
            }

            const auto& owner = view.GetViewStorageOwner();
            const auto& storage = SyncTexture(*owner, m_imageBindableStorageRequired);
            if (!storage || !storage->HasBackendStorage()) return;

            const Uint storageId = storage->GetBackendTextureId();
            if (m_isInitialized && m_viewSourceBackendTextureId == storageId) {
                m_syncedShapeVersion = owner->GetShapeVersion();
                m_syncedContentVersion = owner->GetContentVersion();
                return;
            }

            const auto target = view.GetTarget();
            const GLenum nativeTarget = ConvertTextureTargetToBackendGLEnum(target);
            GLenum internalFormat = 0, transferFormat = 0, transferType = 0;
            GenerateTextureFormatInfo(view.GetFormat(), &internalFormat, &transferFormat, &transferType, target);

            // Native texture view names cannot be rebound to different storage.
            RecreateBackendTexture();
            DebugImpl::ErrorLopper::Clear();
            ResolveTextureViewEntryPoint()(m_backendTextureId, nativeTarget, storageId, internalFormat,
                                           view.GetViewMinLevel(), view.GetViewNumLevels(), view.GetViewMinLayer(),
                                           view.GetViewNumLayers());
            const GLenum error = g_GLESFuncs.glGetError();
            if (error != GL_NO_ERROR) {
                MGLOG_F("Failed to create native texture view %u: error 0x%x", view.GetExternalIndex(), error);
                std::abort();
            }
            const auto size = view.GetBaseSize();
            m_viewSourceBackendTextureId = storageId;
            m_isInitialized = true;
            m_backendStorageImmutable = true;
            m_prevTextureInfo = {view.GetFormat(),
                                 static_cast<SizeT>(size.x()),
                                 static_cast<SizeT>(size.y()),
                                 static_cast<SizeT>(size.z()),
                                 view.GetViewNumLevels(),
                                 0,
                                 view.GetSamples(),
                                 view.HasFixedSampleLocations()};
            m_syncedShapeVersion = owner->GetShapeVersion();
            m_syncedContentVersion = owner->GetContentVersion();
        }

        void BackendTextureObject::SyncBuiltinSamplerToBackend(
            const MG_State::GLState::ITextureObject& stateTextureObject) {
#ifdef TRACY_ENABLE
            ZoneScopedC(TRACY_ZONECOLOR_BACKEND);
#endif

            const auto& sampler = stateTextureObject.GetSamplerObject();
            const auto version = sampler->GetVersion();
            if (m_samplerSynced && m_syncedSamplerVersion == version && !m_forceSamplerResync) return;

            m_samplerSynced = true;
            m_syncedSamplerVersion = version;
            m_forceSamplerResync = false;
            const auto targetInternal = stateTextureObject.GetTarget();
            GLenum target = ConvertTextureTargetToBackendGLEnum(targetInternal);
            MGLOG_D("    Texture target for syncing is %s",
                    MG_Util::ConvertTextureTargetToString(targetInternal).c_str());
            if (!IsSupportedTextureTarget(targetInternal)) {
                MGLOG_E_ONCE("    Texture target %s is not supported, skipping.",
                             MG_Util::ConvertTextureTargetToString(targetInternal).c_str());
                return;
            }

            const auto& samplerParams = sampler->GetAllSamplerParameters();
            if (TextureImpl::IsMultisampleTextureTarget(targetInternal)) {
                m_cacheSamplerParameters = samplerParams;
                return;
            }

            Bind(target);
            DebugImpl::ErrorLopper::Loop([file = __FILE__, line = __LINE__, func = __func__](GLenum err) {
                MGLOG_D("%s(%s:%d) ES error: %s", func, file, line, MG_Util::ConvertGLEnumToString(err).c_str());
            });

            // Update built-in sampler parameters
            MGLOG_D("Updating sampler parameters for texture with ID: %u", m_backendTextureId);

#define SYNC_TEX_SAMPLER_PARAM_IF_CHANGED(internalName, glName, type)                                                  \
    if (m_cacheSamplerParameters.internalName != samplerParams.internalName) {                                         \
        g_GLESFuncs.glTexParameteri(target, glName,                                                                    \
                                    MG_Util::ConvertSampler##type##ToGLEnum(samplerParams.internalName));              \
        m_cacheSamplerParameters.internalName = samplerParams.internalName;                                            \
        DebugImpl::ErrorLopper::Loop(                                                                                  \
            [file = __FILE__, line = __LINE__, func = __func__,                                                        \
             t = MG_Util::ConvertSampler##type##ToGLEnum(samplerParams.internalName)](GLenum err) {                    \
                MGLOG_D("%s(%s:%d) ES error %s, GL_TEXTURE_MIN_FILTER = %s", func, file, line,                         \
                        MG_Util::ConvertGLEnumToString(err).c_str(), MG_Util::ConvertGLEnumToString(t).c_str());       \
            });                                                                                                        \
    }

            if (m_cacheSamplerParameters.minFilter != samplerParams.minFilter ||
                m_cacheSamplerParameters.mipmapMode != samplerParams.mipmapMode) {
                g_GLESFuncs.glTexParameteri(target, GL_TEXTURE_MIN_FILTER,
                                            (GLint)ResolveBackendMinFilter(samplerParams, IsAngleLlvmpipeRenderer()));
                m_cacheSamplerParameters.minFilter = samplerParams.minFilter;
                m_cacheSamplerParameters.mipmapMode = samplerParams.mipmapMode;
            }
            if (m_cacheSamplerParameters.magFilter != samplerParams.magFilter) {
                g_GLESFuncs.glTexParameteri(
                    target, GL_TEXTURE_MAG_FILTER,
                    (GLint)MG_Util::ConvertSamplerFilterModeToGLEnum(samplerParams.magFilter, SamplerMipmapMode::None));
                m_cacheSamplerParameters.magFilter = samplerParams.magFilter;
            }
            DebugImpl::ErrorLopper::Loop([file = __FILE__, line = __LINE__, func = __func__](GLenum err) {
                MGLOG_D("%s(%s:%d) ES error %s", func, file, line, MG_Util::ConvertGLEnumToString(err).c_str());
            });

            SYNC_TEX_SAMPLER_PARAM_IF_CHANGED(wrapS, GL_TEXTURE_WRAP_S, WrapMode)
            SYNC_TEX_SAMPLER_PARAM_IF_CHANGED(wrapT, GL_TEXTURE_WRAP_T, WrapMode)
            if (SupportsWrapR(targetInternal)) {
                SYNC_TEX_SAMPLER_PARAM_IF_CHANGED(wrapR, GL_TEXTURE_WRAP_R, WrapMode)
            } else {
                m_cacheSamplerParameters.wrapR = samplerParams.wrapR;
            }
            SYNC_TEX_SAMPLER_PARAM_IF_CHANGED(compareFunc, GL_TEXTURE_COMPARE_FUNC, CompareFunc)
            SYNC_TEX_SAMPLER_PARAM_IF_CHANGED(compareMode, GL_TEXTURE_COMPARE_MODE, CompareMode)
            if (m_cacheSamplerParameters.minLod != samplerParams.minLod) {
                g_GLESFuncs.glTexParameterf(target, GL_TEXTURE_MIN_LOD, samplerParams.minLod);
                m_cacheSamplerParameters.minLod = samplerParams.minLod;
            }
            if (m_cacheSamplerParameters.maxLod != samplerParams.maxLod) {
                g_GLESFuncs.glTexParameterf(target, GL_TEXTURE_MAX_LOD, samplerParams.maxLod);
                m_cacheSamplerParameters.maxLod = samplerParams.maxLod;
            }
            if (m_cacheSamplerParameters.maxAnisotropy != samplerParams.maxAnisotropy) {
                if (g_GLESCapabilities.SupportsTextureFilterAnisotropy) {
                    g_GLESFuncs.glTexParameterf(target, GL_TEXTURE_MAX_ANISOTROPY_EXT, samplerParams.maxAnisotropy);
                }
                // Unsupported GLES backends intentionally treat anisotropy as a
                // frontend-only no-op; remember the observed value so the cache
                // remains coherent without issuing an illegal enum every sync.
                m_cacheSamplerParameters.maxAnisotropy = samplerParams.maxAnisotropy;
            }
            DebugImpl::ErrorLopper::Loop([file = __FILE__, line = __LINE__, func = __func__](GLenum err) {
                MGLOG_D("%s(%s:%d) ES error %s", func, file, line, MG_Util::ConvertGLEnumToString(err).c_str());
            });
#undef SYNC_TEX_SAMPLER_PARAM_IF_CHANGED
        }

        void BackendTextureObject::SyncTextureParamsToBackend(
            const MG_State::GLState::ITextureObject& stateTextureObject) {
#ifdef TRACY_ENABLE
            ZoneScopedC(TRACY_ZONECOLOR_BACKEND);
#endif

            const auto version = stateTextureObject.GetTextureParamsVersion();
            if (m_paramsSynced && m_syncedTextureParamsVersion == version && !m_forceTextureParamsResync) return;

            m_paramsSynced = true;
            m_syncedTextureParamsVersion = version;
            m_forceTextureParamsResync = false;
            const auto targetInternal = stateTextureObject.GetTarget();
            GLenum target = ConvertTextureTargetToBackendGLEnum(targetInternal);
            MGLOG_D("    Texture target for syncing is %s",
                    MG_Util::ConvertTextureTargetToString(targetInternal).c_str());
            if (!IsSupportedTextureTarget(targetInternal)) {
                MGLOG_E_ONCE("    Texture target %s is not supported, skipping.",
                             MG_Util::ConvertTextureTargetToString(targetInternal).c_str());
                return;
            }

            // Multisample targets reject the *sampler* parameters (LOD range, border color) but
            // GL_TEXTURE_SWIZZLE_* is texture state, not sampler state, and ES accepts it on them.
            // Bailing out entirely used to drop every swizzle write on the floor, which is what the
            // frontend already assumes is legal (see GL_Texture.cpp's MS-invalid pname list, which
            // deliberately omits the swizzle enums). Note the caches for the skipped parameters are
            // still refreshed so they never look stale, but m_cacheSwizzleParams must NOT be, or the
            // change detection below would swallow the very writes we came here to emit.
            const Bool isMultisampleTarget = TextureImpl::IsMultisampleTextureTarget(targetInternal);
            if (isMultisampleTarget) {
                m_cacheLodRange = stateTextureObject.GetLevelRange();
                m_cacheBorderColor = stateTextureObject.GetBorderColor();
            }

            Bind(target);
            DebugImpl::ErrorLopper::Loop([file = __FILE__, line = __LINE__, func = __func__](GLenum err) {
                MGLOG_D("%s(%s:%d) ES error: %s", func, file, line, MG_Util::ConvertGLEnumToString(err).c_str());
            });

            // Update texture parameters
            MGLOG_D("Updating texture parameters for texture with ID: %u", m_backendTextureId);

            const auto& levelRange = stateTextureObject.GetLevelRange();

            if (!isMultisampleTarget && m_cacheLodRange.x() != levelRange.x()) {
                g_GLESFuncs.glTexParameteri(target, GL_TEXTURE_BASE_LEVEL, static_cast<GLint>(levelRange.x()));
                m_cacheLodRange.x() = levelRange.x();
            }
            DebugImpl::ErrorLopper::Loop([file = __FILE__, line = __LINE__, func = __func__](GLenum err) {
                MGLOG_D("%s(%s:%d) ES error %s", func, file, line, MG_Util::ConvertGLEnumToString(err).c_str());
            });
            if (!isMultisampleTarget && m_cacheLodRange.y() != levelRange.y()) {
                g_GLESFuncs.glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(levelRange.y()));
                m_cacheLodRange.y() = levelRange.y();
            }
            DebugImpl::ErrorLopper::Loop([file = __FILE__, line = __LINE__, func = __func__](GLenum err) {
                MGLOG_D("%s(%s:%d) ES error %s", func, file, line, MG_Util::ConvertGLEnumToString(err).c_str());
            });

            // A three-channel format widened to four to keep the image color-renderable (see
            // NormalizePixelFormat) gains an alpha channel the frontend format does not have, and
            // whatever the draw that filled it wrote there is not what GL would report: a format
            // without alpha reads back as 1.0. Answer the ALPHA swizzle source with ONE so the
            // promotion stays invisible, composed with the swizzle the application asked for.
            Vec4<TextureSwizzleParam> swizzleParams = stateTextureObject.GetAllSwizzleParams();
            if (TextureImpl::BackendTextureFormatAddsAlpha(stateTextureObject.GetFormat(), targetInternal)) {
                for (SizeT channel = 0; channel < 4; ++channel) {
                    if (swizzleParams[channel] == TextureSwizzleParam::Alpha) {
                        swizzleParams[channel] = TextureSwizzleParam::One;
                    }
                }
            }
            // The same composition for the image-format widening, which can add TWO or THREE
            // channels rather than one (GL_R8UI carried in a GL_RGBA8UI). GL reads a channel the
            // format does not have as 0, except alpha, which reads as 1 - so a sampler must see
            // those constants and not whatever the widened storage holds. The upload and the
            // shader's own store mask already keep them at exactly these values; this covers
            // storage nothing has written yet (glTexStorage with no upload), whose surplus
            // channels are undefined. Composed with the application's own swizzle for the same
            // reason as the alpha case above: GL_TEXTURE_SWIZZLE names a SOURCE channel of the
            // logical texel, so it is the source that is substituted, never the destination.
            if (const auto imageWidening =
                    m_imageBindableStorageRequired
                        ? TextureImpl::GetImageBindableStorageWidening(stateTextureObject.GetFormat())
                        : TextureImpl::ImageBindableStorageWidening{}) {
                for (SizeT channel = 0; channel < 4; ++channel) {
                    switch (swizzleParams[channel]) {
                    case TextureSwizzleParam::Green:
                        if (imageWidening.SourceChannels < 2) swizzleParams[channel] = TextureSwizzleParam::Zero;
                        break;
                    case TextureSwizzleParam::Blue:
                        if (imageWidening.SourceChannels < 3) swizzleParams[channel] = TextureSwizzleParam::Zero;
                        break;
                    case TextureSwizzleParam::Alpha:
                        if (imageWidening.SourceChannels < 4) swizzleParams[channel] = TextureSwizzleParam::One;
                        break;
                    default:
                        break;
                    }
                }
            }
            if (swizzleParams != m_cacheSwizzleParams) {
#define SYNC_TEX_SWIZZLE_PARAM_IF_CHANGED(func, glEnum)                                                                \
    if (m_cacheSwizzleParams.func != swizzleParams.func) {                                                             \
        g_GLESFuncs.glTexParameteri(target, glEnum, MG_Util::ConvertTextureSwizzleParamToGLEnum(swizzleParams.func));  \
        m_cacheSwizzleParams.func = swizzleParams.func;                                                                \
    }
                SYNC_TEX_SWIZZLE_PARAM_IF_CHANGED(r(), GL_TEXTURE_SWIZZLE_R);
                SYNC_TEX_SWIZZLE_PARAM_IF_CHANGED(g(), GL_TEXTURE_SWIZZLE_G);
                SYNC_TEX_SWIZZLE_PARAM_IF_CHANGED(b(), GL_TEXTURE_SWIZZLE_B);
                SYNC_TEX_SWIZZLE_PARAM_IF_CHANGED(a(), GL_TEXTURE_SWIZZLE_A);
#undef SYNC_TEX_SWIZZLE_PARAM_IF_CHANGED
                m_cacheSwizzleParams = swizzleParams;
                DebugImpl::ErrorLopper::Loop([file = __FILE__, line = __LINE__, func = __func__](GLenum err) {
                    MGLOG_D("%s(%s:%d) ES error %s", func, file, line, MG_Util::ConvertGLEnumToString(err).c_str());
                });
            }

            // GL_TEXTURE_BORDER_COLOR needs ES 3.2 or EXT/OES_texture_border_clamp; on a driver
            // without it every such call is INVALID_ENUM, so the parameter is simply not synced.
            //
            // The FORM has to be forwarded along with the value. A border color set through
            // glTexParameterIiv/Iuiv is an integer one, and an isampler2D/usampler2D fetch of the
            // border returns whatever the driver's integer border register holds - so pushing it
            // through glTexParameterfv handed the driver float 255.0 and the shader read back
            // 1132396544, the bit pattern of that float. glTexParameterIiv/Iuiv are ES 3.2 core
            // beside GL_TEXTURE_BORDER_COLOR itself, so they sit behind the same capability gate;
            // the entry-point null check covers a driver that advertises the extension without them.
            // The redundancy filter has to look at the AUTHORITATIVE representation, not just the
            // float one: two integer borders that differ above 2^24 (16777216 and 16777217, say)
            // collapse onto the same float, so a float-only comparison would skip the second sync and
            // leave the driver holding the first value forever.
            // m-3: GATED, because on the handle arm an unreadable border means the CSO record is
            // missing and the block below is skipped with the refusal already named - so v1's
            // unconditional initializer was a live frontend read on a switched-over path whose
            // value nothing then used. The value a skipped block sees is the cache's own, which
            // cannot make the condition true.
            const auto borderColorForm = stateTextureObject.GetBorderColorForm();
            if (!isMultisampleTarget && g_GLESCapabilities.SupportsTextureBorderClamp &&
                (m_cacheBorderColor != stateTextureObject.GetBorderColor() ||
                 m_cacheBorderColorI != stateTextureObject.GetBorderColorI() ||
                 m_cacheBorderColorUI != stateTextureObject.GetBorderColorUI() ||
                 m_cacheBorderColorForm != borderColorForm)) {
                if (borderColorForm == BorderColorForm::Int && g_GLESFuncs.glTexParameterIiv) {
                    const auto& borderColorI = stateTextureObject.GetBorderColorI();
                    const GLint borderColorArray[4] = {borderColorI.x(), borderColorI.y(), borderColorI.z(),
                                                       borderColorI.w()};
                    g_GLESFuncs.glTexParameterIiv(target, GL_TEXTURE_BORDER_COLOR, borderColorArray);
                } else if (borderColorForm == BorderColorForm::Uint && g_GLESFuncs.glTexParameterIuiv) {
                    const auto& borderColorUI = stateTextureObject.GetBorderColorUI();
                    const GLuint borderColorArray[4] = {borderColorUI.x(), borderColorUI.y(), borderColorUI.z(),
                                                        borderColorUI.w()};
                    g_GLESFuncs.glTexParameterIuiv(target, GL_TEXTURE_BORDER_COLOR, borderColorArray);
                } else {
                    const auto& borderColor = stateTextureObject.GetBorderColor();
                    const GLfloat borderColorArray[4] = {borderColor.x(), borderColor.y(), borderColor.z(),
                                                         borderColor.w()};
                    g_GLESFuncs.glTexParameterfv(target, GL_TEXTURE_BORDER_COLOR, borderColorArray);
                }
                m_cacheBorderColor = stateTextureObject.GetBorderColor();
                m_cacheBorderColorI = stateTextureObject.GetBorderColorI();
                m_cacheBorderColorUI = stateTextureObject.GetBorderColorUI();
                m_cacheBorderColorForm = borderColorForm;
                DebugImpl::ErrorLopper::Loop([file = __FILE__, line = __LINE__, func = __func__](GLenum err) {
                    MGLOG_D("%s(%s:%d) ES error %s", func, file, line, MG_Util::ConvertGLEnumToString(err).c_str());
                });
            }

            // GL_DEPTH_STENCIL_TEXTURE_MODE (GL_ARB_stencil_texturing / ES 3.1 core): which aspect
            // of a packed depth/stencil image a sampler reads. Until this was forwarded the
            // frontend kept the mode as a pure shadow - glGetTexParameter answered it, sampling
            // ignored it - so a usampler2D bound to a D24S8 texture in STENCIL_INDEX mode read the
            // depth aspect. Texture state rather than sampler state, so multisample targets take
            // it too (ES 3.1 8.10 lists it among the three pnames they accept). It is only sent
            // when it has moved, which for the overwhelming majority of textures is never.
            const Bool supportsStencilTextureMode =
                g_GLESCapabilities.GLESVersion.Major > 3 ||
                (g_GLESCapabilities.GLESVersion.Major == 3 && g_GLESCapabilities.GLESVersion.Minor >= 1);
            if (supportsStencilTextureMode) {
                const GLenum depthStencilTextureMode = stateTextureObject.GetDepthStencilTextureMode();
                if (m_cacheDepthStencilTextureMode != depthStencilTextureMode) {
                    g_GLESFuncs.glTexParameteri(target, GL_DEPTH_STENCIL_TEXTURE_MODE,
                                                static_cast<GLint>(depthStencilTextureMode));
                    m_cacheDepthStencilTextureMode = depthStencilTextureMode;
                    DebugImpl::ErrorLopper::Loop([file = __FILE__, line = __LINE__, func = __func__](GLenum err) {
                        MGLOG_D("%s(%s:%d) ES error %s", func, file, line, MG_Util::ConvertGLEnumToString(err).c_str());
                    });
                }
            }
        }

        void ActivateTextureUnit(Uint unit) {
            if (unit == g_activeTextureUnit) {
                return;
            }
            g_GLESFuncs.glActiveTexture(GL_TEXTURE0 + unit);
            g_activeTextureUnit = unit;
        }

        void UnbindTexture(Uint unit, GLenum target) { // Activates `unit` when an unbind is issued
            auto targetN = static_cast<SizeT>(MG_Util::ConvertGLEnumToTextureTarget(target));
            if (g_boundTexturesCache[unit][targetN] == nullptr) return;

            ActivateTextureUnit(unit);
            g_GLESFuncs.glBindTexture(target, 0);
            SetBoundTextureCacheSlot(unit, targetN, nullptr);
        }

        void ClearBoundTextureCacheSlot(Uint unit, TextureTarget target) {
            const auto targetN = static_cast<SizeT>(target);
            if (g_boundTexturesCache[unit][targetN] == nullptr) return;
            SetBoundTextureCacheSlot(unit, targetN, nullptr);
        }

        void ResetBoundTexturesCache() {
            g_boundTexturesCache = {};
            g_boundTextureTargetsMask = {};
            g_nonEmptyTextureUnitsMask = {};
            ++g_boundTexturesCacheVersion;
        }

        void RebuildBoundTexturesCacheTracking() {
            g_boundTextureTargetsMask = {};
            g_nonEmptyTextureUnitsMask = {};
            for (Uint unit = 0; unit < g_boundTexturesCache.size(); ++unit) {
                Uint16 mask = 0;
                for (SizeT targetN = 0; targetN < g_boundTexturesCache[unit].size(); ++targetN) {
                    if (g_boundTexturesCache[unit][targetN] != nullptr) {
                        mask |= static_cast<Uint16>(Uint16{1} << targetN);
                    }
                }
                g_boundTextureTargetsMask[unit] = mask;
                if (mask != 0) {
                    g_nonEmptyTextureUnitsMask[unit >> 6u] |= (Uint64{1} << (unit & 63u));
                }
            }
            ++g_boundTexturesCacheVersion;
        }

        Uint g_activeTextureUnit = 0;
        Array<Array<BackendTextureObject*, (SizeT)TextureTarget::TextureTargetCount>,
              MG_State::GLState::TextureState::MAX_TEXTURE_IMAGE_UNITS>
            g_boundTexturesCache;
        Array<Uint16, MG_State::GLState::TextureState::MAX_TEXTURE_IMAGE_UNITS> g_boundTextureTargetsMask{};
        Array<Uint64, MG_State::GLState::TextureState::UNIT_BITMASK_WORDS> g_nonEmptyTextureUnitsMask{};
        Uint64 g_boundTexturesCacheVersion = 0;

        // P5e (id), CONTRACT-P5E §4.1. See Managers.h for the contract.
        void NoteDriverSideTextureWrite(MG_State::GLState::ITextureObject& texture, Bool followsInShadow) {
            const auto& owner = texture.GetViewStorageOwner();
            auto& twin = *EnsureTextureTwin(owner ? *owner : texture);
            twin.NoteDriverSideWrite();
            if (!followsInShadow) twin.MarkCpuShadowStale();
        }

        Bool FollowCopyImageInTextureShadow(MG_State::GLState::ITextureObject& source, Uint32 sourceLevel,
                                            const IntVec3& sourceOrigin, MG_State::GLState::ITextureObject& destination,
                                            Uint32 destinationLevel, const IntVec3& destinationOrigin,
                                            const IntVec3& size) {
            auto* src = MG_State::GLState::AsMipmapTexture(&source);
            auto* dst = MG_State::GLState::AsMipmapTexture(&destination);
            const auto* srcTwin = FindTextureTwin(&source);
            const auto* dstTwin = FindTextureTwin(&destination);
            if (!src || !dst || !srcTwin || !dstTwin || srcTwin->CpuShadowStale() || dstTwin->CpuShadowStale() ||
                src->IsTextureView() || dst->IsTextureView() || src->GetUploadTargets().size() != 1 ||
                dst->GetUploadTargets().size() != 1 || src->GetTarget() == TextureTarget::Texture1DArray ||
                dst->GetTarget() == TextureTarget::Texture1DArray || src->GetSamples() > 0 || dst->GetSamples() > 0) {
                return false;
            }

            const auto srcTarget = src->GetUploadTargets().front();
            const auto dstTarget = dst->GetUploadTargets().front();
            if (src->GetMipmapCompressedFormat(srcTarget, sourceLevel) != GL_NONE ||
                dst->GetMipmapCompressedFormat(dstTarget, destinationLevel) != GL_NONE)
                return false;
            const auto srcExtent = src->GetMipmapTexelSize(srcTarget, sourceLevel);
            const auto dstExtent = dst->GetMipmapTexelSize(dstTarget, destinationLevel);
            const auto fits = [&](const IntVec3& start, const IntVec3& extent) {
                for (Int axis = 0; axis < 3; ++axis) {
                    if (size[axis] <= 0 || start[axis] < 0 ||
                        static_cast<Int64>(start[axis]) + size[axis] > extent[axis])
                        return false;
                }
                return true;
            };
            if (!fits(sourceOrigin, srcExtent) || !fits(destinationOrigin, dstExtent)) return false;

            const SizeT texelBytes = MG_Util::GetSizedInternalFormatSizeInBytes(src->GetFormat());
            if (!texelBytes || texelBytes != MG_Util::GetSizedInternalFormatSizeInBytes(dst->GetFormat())) return false;
            const auto bytesAtExtent = [&](const IntVec3& extent) {
                return static_cast<SizeT>(extent.x()) * extent.y() * extent.z() * texelBytes;
            };
            if (src->GetMipmapByteSize(srcTarget, sourceLevel) != bytesAtExtent(srcExtent) ||
                dst->GetMipmapByteSize(dstTarget, destinationLevel) != bytesAtExtent(dstExtent))
                return false;

            const auto* read = static_cast<const Uint8*>(src->MapMipmapData(srcTarget, sourceLevel));
            auto* write = static_cast<Uint8*>(dst->MapMipmapData(dstTarget, destinationLevel));
            const SizeT rowBytes = static_cast<SizeT>(size.x()) * texelBytes;
            const auto offset = [&](const IntVec3& e, const IntVec3& origin, Int y, Int z) {
                return ((static_cast<SizeT>(origin.z() + z) * e.y() + origin.y() + y) * e.x() + origin.x()) *
                       texelBytes;
            };
            // The GL copy forbids overlapping regions of one mip level.
            for (Int z = 0; z < size.z(); ++z) {
                for (Int y = 0; y < size.y(); ++y) {
                    Memcpy(write + offset(dstExtent, destinationOrigin, y, z),
                           read + offset(srcExtent, sourceOrigin, y, z), rowBytes);
                }
            }
            return true;
        }
    } // namespace TextureImpl

    // =====================================================================================
    // P5e SEAMS: DECLARED AND REFUSED HERE, BODIED BY THE FAMILY PACKAGES
    // (the contract §4.2; BRIEF-P5E §1's "each such seam is a declared signature
    // in c0e so both sides compile from day one")
    // =====================================================================================
    //
    // WHY THEY ARE ALL IN ONE BLOCK AND WHY THE BODIES ABORT. P5e lands as eight packages in
    // eight parallel worktrees, and five of them are on opposite sides of these calls: tx2
    // writes SyncTextureToBackendByHandle and SyncMipmapsToBackendByHandle while fb's
    // attachment sync and image sweep CALL them; fb writes the two SyncToBackendByHandle
    // overloads while tx2's detach walk needs the reverse index behind them; id rekeys the
    // registries the three resolvers read. A package that had to add its own declaration would
    // collide with the package that added the other half, which is the merge trap P4a's
    // contract package was written to avoid.
    //
    // So the signature is fixed HERE, once, and each family's commit replaces a body. The body
    // ABORTS BY NAME rather than returning null or doing nothing: a resolver that answered null
    // would render a blank draw and a sync that did nothing would render stale pixels, and both
    // would be green lanes. Nothing calls any of them at this commit - every call site is still
    // on the frontend overload beside it - so the abort is a link-time seam, not a runtime one.
    //
    // A package REPLACES the body in place and deletes the matching comment; it does not add a
    // second definition elsewhere, or the linker's answer depends on link order.

    namespace TextureImpl {
        const SharedPtr<BackendTextureObject>& SyncTexture(MG_State::GLState::ITextureObject& texture,
                                                           Bool imageBindable) {
            const auto& twin = EnsureTextureTwin(texture);
            if (twin->IsDrawSyncClean(texture) && (!imageBindable || twin->RequiresImageBindableStorage())) return twin;
            if (imageBindable || texture.HasShaderImageBinding()) twin->RequireImageBindableStorage(texture);
            twin->SyncMipmapsToBackend(texture);
            twin->SyncTextureParamsToBackend(texture);
            twin->SyncBuiltinSamplerToBackend(texture);
            return twin;
        }

        Bool BackendTextureObject::IsDrawSyncClean(const MG_State::GLState::ITextureObject& texture) const {
            if (!m_isInitialized || (!m_imageBindableStorageRequired && texture.HasShaderImageBinding()) ||
                !m_paramsSynced || !m_samplerSynced || NeedsParameterResync() ||
                m_syncedTextureParamsVersion != texture.GetTextureParamsVersion() ||
                m_syncedSamplerVersion != texture.GetSamplerObject()->GetVersion()) {
                return false;
            }
            if (const auto& owner = texture.GetViewStorageOwner()) {
                const auto* twin = FindTextureTwin(owner.get());
                return twin && twin->GetBackendTextureId() == m_viewSourceBackendTextureId &&
                       twin->IsStorageSyncClean(*owner);
            }
            return IsStorageSyncClean(texture);
        }
    } // namespace TextureImpl

    // FramebufferImpl::BackendFramebufferObject::SyncToBackendByHandle and
    // RenderbufferImpl::BackendRenderbufferObject::SyncToBackendByHandle LANDED with package fb
    // (P5e); their bodies are beside the object forms they overload, where the attachment walk
    // and the storage allocation they share can be read side by side.

    // PrgramImpl's seam is GONE, not stubbed: package pg wrote
    // BackendProgramObjectImpl::SyncToBackendByHandle's real body beside the frontend overload
    // it is the twin of (above, with the two ProgramArchiveSource heads). A second definition
    // here would make the linker's answer depend on link order, which is the one failure this
    // block's own comment was written to prevent.
} // namespace MobileGL::MG_Backend::DirectGLES
