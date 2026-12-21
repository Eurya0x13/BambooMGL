// MobileGL - MobileGL/MG_Backend/DirectGLES/DirectGLESTextures.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "DirectGLESInternal.h"
#include "DrawTextureReads.h"

namespace MobileGL::MG_Backend::DirectGLES {
    namespace TextureImpl {
        namespace {
            struct CaptureMemo {
                DrawTextureSyncKeys keys;
                Uint64 lifetime = ~Uint64{0}; // Zero identifies draws without a program.
                Uint32 link = 0;
                Uint32 opaqueVersion = 0;
                Vector<std::pair<Uint, TextureTarget>> samplerUnits;
                Vector<SampledTextureBinding> textures;
                Vector<Uint> images;
            };
            struct CaptureCache {
                Array<CaptureMemo, kResolvedTextureBindingMemoSetCount * kResolvedTextureBindingMemoWays> memos;
                CaptureMemo* last = &memos[0];
                Array<Uint8, kResolvedTextureBindingMemoSetCount> lru{};
                Uint64 serial = 0;
            };
            // Each record owns the storage behind its spans. Draw-read tracking consumes
            // the last capture directly, without a second copy of the prepared keys.
            thread_local CaptureCache g_captureCache;
            PerNativeContext<DrawTextureReads> g_drawTextureReads;
        } // namespace

        void NoteDrawTextureFramebuffer(Uint framebuffer) {
            if (CurrentNativeContextSerial() != 0) g_drawTextureReads.Current().BindFramebuffer(framebuffer);
        }

        void DeleteDrawTextureFramebuffer(Uint framebuffer) {
            if (CurrentNativeContextSerial() != 0) g_drawTextureReads.Current().DeleteFramebuffer(framebuffer);
        }

        void EndDrawTextureBatch() {
            if (CurrentNativeContextSerial() != 0) g_drawTextureReads.Current().EndBatch();
        }

        Bool WasTextureReadInDrawBatch(Uint64 storageLifetime) {
            return CurrentNativeContextSerial() != 0 && g_drawTextureReads.Current().WasRead(storageLifetime);
        }

        void NoteDrawTextureReads() {
            if (CurrentNativeContextSerial() == 0) return;
            auto& reads = g_drawTextureReads.Current();
            const auto& keys = g_captureCache.last->keys;
            if (!reads.NeedsSamplerWalk(keys.contextId, keys.sampledSerial)) return;
            for (const auto& binding : keys.sampledTextures) {
                const auto& owner = binding.texture->GetViewStorageOwner();
                reads.NoteRead((owner ? owner.get() : binding.texture)->GetLifetimeId());
            }
            reads.RecordSamplerWalk(keys.contextId, keys.sampledSerial);
        }

        struct AttachmentTextures {
            Uint64 lifetime = 0;
            Uint64 version = 0;
            Vector<MG_State::GLState::ITextureObject*> textures;

            void Sync(const FramebufferImpl::FramebufferObject* framebuffer) {
                if (!framebuffer || framebuffer->IsDefaultFramebuffer()) return;
                if (lifetime != framebuffer->GetLifetimeId() || version != framebuffer->GetObjectVersion()) {
                    textures.clear();
                    for (const auto& attachment : framebuffer->GetAllAttachmentObjects()) {
                        auto* texture = attachment.GetTexture().get();
                        if (texture && std::find(textures.begin(), textures.end(), texture) == textures.end())
                            textures.push_back(texture);
                    }
                    lifetime = framebuffer->GetLifetimeId();
                    version = framebuffer->GetObjectVersion();
                }
                for (auto* texture : textures) {
                    const auto* twin = FindTextureTwin(texture);
                    if (!twin || !twin->IsDrawSyncClean(*texture)) SyncTexture(*texture);
                }
            }
        };

        static TextureTarget SamplerUniformTextureTarget(GLenum uniformType) {
            switch (uniformType) {
            // GL_OES_EGL_image_external: the unit's external binding, whose texture is a 2D one below.
            case GL_SAMPLER_EXTERNAL_OES:
                return TextureTarget::External;
            case GL_SAMPLER_1D:
            case GL_INT_SAMPLER_1D:
            case GL_UNSIGNED_INT_SAMPLER_1D:
            case GL_SAMPLER_1D_SHADOW:
                return TextureTarget::Texture1D;
            case GL_SAMPLER_2D:
            case GL_INT_SAMPLER_2D:
            case GL_UNSIGNED_INT_SAMPLER_2D:
            case GL_SAMPLER_2D_SHADOW:
                return TextureTarget::Texture2D;
            case GL_SAMPLER_3D:
            case GL_INT_SAMPLER_3D:
            case GL_UNSIGNED_INT_SAMPLER_3D:
                return TextureTarget::Texture3D;
            case GL_SAMPLER_CUBE:
            case GL_INT_SAMPLER_CUBE:
            case GL_UNSIGNED_INT_SAMPLER_CUBE:
            case GL_SAMPLER_CUBE_SHADOW:
                return TextureTarget::TextureCubeMap;
            case GL_SAMPLER_1D_ARRAY:
            case GL_INT_SAMPLER_1D_ARRAY:
            case GL_UNSIGNED_INT_SAMPLER_1D_ARRAY:
            case GL_SAMPLER_1D_ARRAY_SHADOW:
                return TextureTarget::Texture1DArray;
            case GL_SAMPLER_2D_ARRAY:
            case GL_INT_SAMPLER_2D_ARRAY:
            case GL_UNSIGNED_INT_SAMPLER_2D_ARRAY:
            case GL_SAMPLER_2D_ARRAY_SHADOW:
                return TextureTarget::Texture2DArray;
            case GL_SAMPLER_CUBE_MAP_ARRAY:
            case GL_INT_SAMPLER_CUBE_MAP_ARRAY:
            case GL_UNSIGNED_INT_SAMPLER_CUBE_MAP_ARRAY:
            case GL_SAMPLER_CUBE_MAP_ARRAY_SHADOW:
                return TextureTarget::TextureCubeMapArray;
            case GL_SAMPLER_2D_RECT:
            case GL_INT_SAMPLER_2D_RECT:
            case GL_UNSIGNED_INT_SAMPLER_2D_RECT:
            case GL_SAMPLER_2D_RECT_SHADOW:
                return TextureTarget::TextureRectangle;
            case GL_SAMPLER_2D_MULTISAMPLE:
            case GL_INT_SAMPLER_2D_MULTISAMPLE:
            case GL_UNSIGNED_INT_SAMPLER_2D_MULTISAMPLE:
                return TextureTarget::Texture2DMultisample;
            case GL_SAMPLER_2D_MULTISAMPLE_ARRAY:
            case GL_INT_SAMPLER_2D_MULTISAMPLE_ARRAY:
            case GL_UNSIGNED_INT_SAMPLER_2D_MULTISAMPLE_ARRAY:
                return TextureTarget::Texture2DMultisampleArray;
            case GL_SAMPLER_BUFFER:
            case GL_INT_SAMPLER_BUFFER:
            case GL_UNSIGNED_INT_SAMPLER_BUFFER:
                return TextureTarget::TextureBuffer;
            default:
                return TextureTarget::Unknown;
            }
        }

        DrawTextureSyncKeys CaptureDrawTextureSyncKeys(const MG_State::GLState::ProgramObject* program) {
            auto& ctx = *MG_State::pGLContext;
            auto& cache = g_captureCache;
            const Uint64 lifetime = program ? program->GetLifetimeId() : 0;
            const Uint32 link = program ? program->GetLinkVersion() : 0;
            const Uint32 opaqueVersion = program ? program->GetOpaqueUniformVersion() : 0;
            const Uint64 sampling = ctx.GetShareGroup()->ReadSharedClock(
                MG_State::GLState::ShareGroupState::SharedClock::SamplingResolution);

            // Repeated draws already have the most recently used slot. Only a program switch changes the LRU.
            auto* selected = cache.last;
            if (selected->lifetime != lifetime) {
                // Spread IDs separated by 32 while keeping the first 64 programs in distinct slots.
                static_assert(kResolvedTextureBindingMemoSetCount == 32 && kResolvedTextureBindingMemoWays == 2);
                const Uint64 index = program ? lifetime - 1 : 0;
                const SizeT setIndex = (index ^ (index >> 5)) & (kResolvedTextureBindingMemoSetCount - 1);
                const SizeT base = setIndex * kResolvedTextureBindingMemoWays;
                auto* ways = &cache.memos[base];
                SizeT way = cache.lru[setIndex];
                if (ways[0].lifetime == lifetime) {
                    way = 0;
                } else if (ways[1].lifetime == lifetime) {
                    way = 1;
                }
                cache.lru[setIndex] = static_cast<Uint8>(way ^ 1u);
                selected = &ways[way];
                cache.last = selected;
                selected->keys.memoSlot = static_cast<Uint>(base + way);
            }
            auto& memo = *selected;
            auto& keys = memo.keys;
            const Bool programChanged =
                memo.lifetime != lifetime || memo.link != link || memo.opaqueVersion != opaqueVersion;
            const Uint64 context = ctx.GetTextureContextId();
            const Uint64 epoch = ctx.GetTextureBindGeneration();
            const Int maxTouchedUnit = ctx.GetMaxTouchedTextureUnit();
            const Uint64 samplerEpoch = ctx.GetSamplerBindGeneration();
            const Bool resolve = programChanged || keys.contextId != context || keys.unitBindingsEpoch != epoch ||
                                 keys.samplingGeneration != sampling || keys.maxTouchedUnit != maxTouchedUnit;
            if (!resolve && keys.samplerBindingsEpoch == samplerEpoch) return keys;
            if (programChanged) {
                memo.samplerUnits.clear();
                memo.images.clear();
                if (program && program->GetLinkStatus()) {
                    const auto& opaqueLocations = program->GetOpaqueUniformLocations();
                    constexpr SizeT kMaxUnits = MG_State::GLState::TextureState::MAX_TEXTURE_IMAGE_UNITS;
                    static_assert(kMaxUnits <= 192);
                    Array<Uint64, 3> seenSamplerUnits{};
                    Int lastSamplerUnit = -1;
                    Bool needsSort = false;
                    for (const auto& entry : opaqueLocations) {
                        const Int unit = program->GetUniformSamplerOrImageUnitIndex(entry.location);
                        if (unit < 0 || static_cast<SizeT>(unit) >= kMaxUnits) continue;
                        if (entry.isImage) {
                            if (std::ranges::find(memo.images, static_cast<Uint>(unit)) == memo.images.end())
                                memo.images.push_back(static_cast<Uint>(unit));
                            continue;
                        }
                        const auto target = SamplerUniformTextureTarget(entry.type);
                        if (target == TextureTarget::Unknown) continue;
                        const Uint u = static_cast<Uint>(unit);
                        const Uint64 bit = Uint64{1} << (u & 63u);
                        if ((seenSamplerUnits[u >> 6u] & bit) != 0) continue;
                        seenSamplerUnits[u >> 6u] |= bit;
                        if (unit < lastSamplerUnit) needsSort = true;
                        lastSamplerUnit = unit;
                        memo.samplerUnits.emplace_back(u, target);
                    }
                    if (needsSort) {
                        std::sort(memo.samplerUnits.begin(), memo.samplerUnits.end(),
                                  [](const auto& a, const auto& b) { return a.first < b.first; });
                    }
                }
                memo.lifetime = lifetime;
                memo.link = link;
                memo.opaqueVersion = opaqueVersion;
            }

            // Opaque uniform assignments depend on the link and uniform writes. Resolve the
            // actual textures separately, since a bind can change them without touching the program.
            if (resolve) {
                memo.textures.clear();
                for (const auto& [unit, target] : memo.samplerUnits) {
                    if (static_cast<Int>(unit) > maxTouchedUnit) break;
                    auto& bindings = ctx.GetTextureUnitObject(unit);
                    auto* texture = bindings.GetBindingSlot(target).GetBoundObject().get();
                    const auto* sampler = bindings.GetSamplerObject().get();
                    if (!texture || MG_State::GLState::IsUndefinedDefaultTexture(texture)) continue;
                    if (!sampler) sampler = texture->GetSamplerObject().get();
                    if (MG_State::GLState::SamplesAsIncompleteTexture(texture, sampler)) continue;
                    memo.textures.push_back({unit, texture});
                }
                keys.sampledSerial = ++cache.serial;
            }
            keys.contextId = context;
            keys.maxTouchedUnit = maxTouchedUnit;
            keys.samplingGeneration = sampling;
            keys.unitBindingsEpoch = epoch;
            keys.samplerBindingsEpoch = samplerEpoch;
            keys.sampledTextures = memo.textures;
            keys.imageUnits = memo.images;

            return keys;
        }

        static void SyncFramebufferAttachmentTextures() {
            static AttachmentTextures drawTextures, readTextures;
            const auto* draw = FramebufferImpl::BoundFramebuffer(FramebufferTarget::Draw);
            const auto* read = FramebufferImpl::BoundFramebuffer(FramebufferTarget::Read);
            drawTextures.Sync(draw);
            if (read != draw) readTextures.Sync(read);
        }

        void SyncNeccessaryTextures(const DrawTextureSyncKeys& keys) {
            Bool attemptedBatch = false;
            for (const auto& binding : keys.sampledTextures) {
                auto& texture = *binding.texture;
                const auto* twin = FindTextureTwin(&texture);
                if (twin && twin->IsDrawSyncClean(texture)) continue;
                if (!attemptedBatch && keys.sampledTextures.size() > 1) {
                    attemptedBatch = true;
                    BackendTextureObject::BatchSampledTextureUploads(keys.sampledTextures);
                }
                SyncTexture(texture);
            }
            SyncFramebufferAttachmentTextures();
        }

        void SyncNeccessaryTextures() {
            SyncFramebufferAttachmentTextures();
        }

        // Whether glBindImageTexture's `layered` means anything for this target - asked of the
        // target the DRIVER will see, not the one the application named. A GL_TEXTURE_1D_ARRAY
        // is stored as an ES 2D array (MapToBackendTextureTarget), and so is layerable; asking
        // the state target instead answered "no" for it and pinned every 1D-array image binding
        // to layer 0, whatever the application passed.
        //
        // `layer` travels with the answer, because GL 4.6 core 8.26 (and ES 3.2 8.22, word for
        // word) makes them one rule: "If the texture identified by texture does not have
        // multiple layers or faces, the entire texture level is bound, regardless of the values
        // of layered and layer." REGARDLESS means ignored - not clamped, and not an error - so
        // the driver must not be handed a layer index the texture has no room for. Adreno takes
        // such a request literally and leaves the image unit reading zero, which is what failed
        // KHR-GL42.bind_image_texture.single_layer's layer:1 rows on GL_TEXTURE_2D and on the
        // GL_TEXTURE_1D that is stored as one. Normalizing here and not in the frontend shadow
        // is deliberate: GL_IMAGE_BINDING_LAYER must keep echoing what the application passed.
        static Bool SupportsLayeredImageBinding(TextureTarget target) {
            const TextureTarget backendTarget = TextureImpl::MapToBackendTextureTarget(target);
            return backendTarget == TextureTarget::Texture3D || backendTarget == TextureTarget::TextureCubeMap ||
                   backendTarget == TextureTarget::Texture2DArray ||
                   backendTarget == TextureTarget::TextureCubeMapArray ||
                   backendTarget == TextureTarget::Texture2DMultisampleArray;
        }

        // Translate the application's image format to the carrier used by the GLES texture.
        // NOLINTNEXTLINE(readability-function-cognitive-complexity)
        static void IssueImageTextureBind(Uint unit, BackendTextureObject& backendTexture, TextureTarget textureTarget,
                                          TextureInternalFormat textureFormat, GLenum appFormat, GLint level,
                                          Bool layeredRequested, GLint layerRequested, GLenum access) {
            const Bool layerable = SupportsLayeredImageBinding(textureTarget);
            const GLboolean layered = layerable ? static_cast<GLboolean>(layeredRequested) : GL_FALSE;
            const GLint layer = layerable ? layerRequested : 0;
            // The bind half of the image-format widening. The storage sync has just allocated
            // this texture's storage in the core carrier of its format (the call above is the
            // one that marks it image-bindable), and glBindImageTexture's `format` has to name
            // the storage the texture really has: a GL_RG32F bind is GL_INVALID_VALUE on Adreno
            // for nineteen of the twenty-six non-core formats and on both Malis for twenty-five,
            // and every driver that DOES accept a narrow texture through a wide image accepts it
            // silently, reading and writing out of bounds. The frontend's own ImageTextureBinding
            // keeps the application's format untouched, so GL_IMAGE_BINDING_FORMAT still answers
            // what was passed in.
            //
            // Widened from the format the APPLICATION named rather than from the texture's own,
            // because GL lets the two differ inside one format class and the shader was widened
            // from the class the application named too (an r32ui view of an r32f image is a legal
            // reinterpretation). The two carriers always have the same texel size - every format
            // in a class widens to the four-channel form of that same class - so the storage
            // still describes what the bind claims. Gated on the TEXTURE having been widened, so
            // a bind format that names a class the storage does not have is left alone: GL
            // already calls that undefined, and inventing a carrier for it would only make the
            // out-of-class read wider.
            //
            // A BUFFER texture is excluded from the WIDENING on both sides: it has no storage of
            // its own to widen (its texels are the application's buffer object), so
            // WidenImageFormatsPass declines to widen every buffer image and the bind must decline
            // with it, or the driver would be handed a carrier the shader never addressed. See the
            // Dim::Buffer guard there for the 32-byte GL_RG32F measurement that pinned it.
            //
            // What a buffer image takes instead is the SPLIT, which is the same three-layer move
            // through a different door: a private glTexBuffer view names the single-channel base
            // format, the bind below names it too, and the shader subscripts it two components per
            // original texel. Same gate on all three, so they cannot disagree.
            //
            // The split view is a SEPARATE texture name over the same buffer, and the bind has to
            // name it rather than the application's own: the application's texture keeps the
            // format it asked for so that a samplerBuffer reading the same buffer texture - which
            // is NOT subscript-rewritten - still sees whole texels. See
            // BackendTextureObject::m_bufferImageSplitViewId.
            GLenum bindFormat = appFormat;
            GLuint bindTextureId = backendTexture.GetBackendTextureId();
            if (textureTarget == TextureTarget::TextureBuffer) {
                if (TextureImpl::GetImageBindableBufferSplitFormat(textureFormat) != GL_UNKNOWN_MGL) {
                    if (const GLenum boundFormatSplit = TextureImpl::GetImageBindableBufferSplitFormat(
                            MG_Util::ConvertGLEnumToTextureInternalFormat(appFormat));
                        boundFormatSplit != GL_UNKNOWN_MGL) {
                        bindFormat = boundFormatSplit;
                        if (const Uint splitViewId = backendTexture.GetBufferImageSplitViewId(); splitViewId != 0) {
                            bindTextureId = splitViewId;
                        }
                    }
                }
            } else if (TextureImpl::GetImageBindableStorageWidening(textureFormat)) {
                const auto boundFormatWidening = TextureImpl::GetImageBindableStorageWidening(
                    MG_Util::ConvertGLEnumToTextureInternalFormat(appFormat));
                if (boundFormatWidening) {
                    bindFormat = boundFormatWidening.InternalFormat;
                }
            }
            g_GLESFuncs.glBindImageTexture(unit, bindTextureId, level, layered, layer, access, bindFormat);
        }

        struct InvalidImagePlaceholder {
            GLuint Id = 0;
            GLenum Target = 0;
            GLenum InternalFormat = 0;
        };
        static Array<InvalidImagePlaceholder, MG_State::GLState::TextureState::MAX_TEXTURE_IMAGE_UNITS>
            g_invalidImagePlaceholders{};

        // Zero when the shape has no 1x1 ES form (multisample, buffer) or the driver refused it;
        // the caller then leaves the unit empty, which is right for every channel but alpha.
        static GLuint EnsureInvalidImagePlaceholder(Uint unit, TextureTarget textureTarget, GLenum internalFormat) {
            GLenum target = 0;
            GLsizei depth = 1;
            switch (TextureImpl::MapToBackendTextureTarget(textureTarget)) {
            case TextureTarget::Texture2D:
                target = GL_TEXTURE_2D;
                break;
            case TextureTarget::Texture2DArray:
                target = GL_TEXTURE_2D_ARRAY;
                break;
            case TextureTarget::Texture3D:
                target = GL_TEXTURE_3D;
                break;
            case TextureTarget::TextureCubeMap:
                target = GL_TEXTURE_CUBE_MAP;
                break;
            case TextureTarget::TextureCubeMapArray:
                target = GL_TEXTURE_CUBE_MAP_ARRAY;
                depth = 6;
                break;
            default:
                return 0;
            }
            GLenum format = 0, type = 0;
            MG_Util::TextureFormatProcessor::NormalizePixelFormat(
                internalFormat, Flags<PixelFormatNormalizeOptionBit>{}, nullptr, &format, &type);
            if (format == 0 || type == 0) return 0;
            InvalidImagePlaceholder& slot = g_invalidImagePlaceholders[unit];
            if (slot.Id != 0 && (slot.Target != target || slot.InternalFormat != internalFormat)) {
                g_GLESFuncs.glDeleteTextures(1, &slot.Id);
                slot = {};
            }
            GLint previous = 0;
            const GLenum bindingQuery = target == GL_TEXTURE_2D         ? GL_TEXTURE_BINDING_2D
                                        : target == GL_TEXTURE_2D_ARRAY ? GL_TEXTURE_BINDING_2D_ARRAY
                                        : target == GL_TEXTURE_3D       ? GL_TEXTURE_BINDING_3D
                                        : target == GL_TEXTURE_CUBE_MAP ? GL_TEXTURE_BINDING_CUBE_MAP
                                                                        : GL_TEXTURE_BINDING_CUBE_MAP_ARRAY;
            g_GLESFuncs.glGetIntegerv(bindingQuery, &previous);
            DebugImpl::ErrorLopper::Clear();
            if (slot.Id == 0) {
                g_GLESFuncs.glGenTextures(1, &slot.Id);
                g_GLESFuncs.glBindTexture(target, slot.Id);
                if (depth > 1 || target == GL_TEXTURE_2D_ARRAY || target == GL_TEXTURE_3D) {
                    g_GLESFuncs.glTexStorage3D(target, 1, internalFormat, 1, 1, depth);
                } else {
                    g_GLESFuncs.glTexStorage2D(target, 1, internalFormat, 1, 1);
                }
                slot.Target = target;
                slot.InternalFormat = internalFormat;
            } else {
                g_GLESFuncs.glBindTexture(target, slot.Id);
            }
            // Six faces of the widest texel (rgba32) is the most any shape here holds.
            static constexpr Uint8 kZeros[6 * 16] = {};
            // The backend unpack state rests at the ES default (Managers.cpp
            // ScopedDefaultUnpackState), and a single row ignores the alignment.
            BufferImpl::BindPixelUnpackBufferId(0);
            if (target == GL_TEXTURE_CUBE_MAP) {
                for (GLenum face = 0; face < 6; ++face)
                    g_GLESFuncs.glTexSubImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, 0, 0, 1, 1, format, type,
                                                kZeros);
            } else if (target == GL_TEXTURE_2D) {
                g_GLESFuncs.glTexSubImage2D(target, 0, 0, 0, 1, 1, format, type, kZeros);
            } else {
                g_GLESFuncs.glTexSubImage3D(target, 0, 0, 0, 0, 1, 1, depth, format, type, kZeros);
            }
            g_GLESFuncs.glBindTexture(target, static_cast<GLuint>(previous));
            Bool failed = false;
            DebugImpl::ErrorLopper::Loop([&failed, internalFormat](GLenum err) {
                failed = true;
                MGLOG_D("DirectGLES: invalid-image placeholder (%s) refused: %s",
                        MG_Util::ConvertGLEnumToString(internalFormat).c_str(),
                        MG_Util::ConvertGLEnumToString(err).c_str());
            });
            if (failed) {
                g_GLESFuncs.glDeleteTextures(1, &slot.Id);
                slot = {};
            }
            return slot.Id;
        }

        static Bool ImageBindingIsAccessible(const MG_State::GLState::ImageTextureBinding& binding) {
            using namespace MG_State::GLState;
            const auto& texture = *binding.Texture;
            const TextureTarget target = texture.GetTarget();
            const auto* mipmaps = AsMipmapTexture(&texture);
            if (mipmaps == nullptr) return binding.Level == 0;
            if (binding.Level < 0) return false;
            const Uint level = static_cast<Uint>(binding.Level);
            const auto& range = texture.GetLevelRange();
            if (level < range.x() || level > range.y()) return false;
            const Bool immutable = texture.IsImmutable() || texture.IsTextureView();
            if (level >= (immutable ? texture.GetAddressableLevelCount() : mipmaps->GetMipmapLevelCount()))
                return false;

            const auto& targets = texture.GetUploadTargets();
            if (!binding.Layered && SupportsLayeredImageBinding(target)) {
                if (binding.Layer < 0 || targets.empty()) return false;
                const IntVec3 extent = mipmaps->GetMipmapTexelSize(targets.front(), level);
                const Int layers = target == TextureTarget::TextureCubeMap   ? 6
                                   : target == TextureTarget::Texture1DArray ? extent.y()
                                                                             : extent.z();
                if (binding.Layer >= layers) return false;
            }
            if (immutable) return true;
            for (const auto uploadTarget : targets) {
                const IntVec3 size = mipmaps->GetMipmapTexelSize(uploadTarget, level);
                if (size.x() <= 0 || size.y() <= 0 || size.z() <= 0) return false;
            }
            return IsMipmapCompleteForFilter(&texture, /*mipmapped=*/level != range.x());
        }

        static void SyncImageTextureBinding(Uint unit, const MG_State::GLState::ImageTextureBinding& binding) {
            auto* texture = binding.Texture.get();
            if (texture == nullptr) {
                g_GLESFuncs.glBindImageTexture(unit, 0, 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA8);
                return;
            }
            const auto target = texture->GetTarget();
            if (!ImageBindingIsAccessible(binding)) {
                GLuint placeholder = 0;
                GLenum format = binding.Format;
                if (g_GLESCapabilities.UseInvalidImagePlaceholder) {
                    if (const auto widening =
                            GetImageBindableStorageWidening(MG_Util::ConvertGLEnumToTextureInternalFormat(format))) {
                        format = widening.InternalFormat;
                    }
                    placeholder = EnsureInvalidImagePlaceholder(unit, target, format);
                }
                g_GLESFuncs.glBindImageTexture(unit, placeholder, 0, placeholder ? binding.Layered : GL_FALSE, 0,
                                               placeholder ? binding.Access : GL_READ_ONLY,
                                               placeholder ? format : GL_RGBA8);
                return;
            }
            const auto& twin = SyncTexture(*texture, /*imageBindable=*/true);
            if (!twin->HasBackendStorage() || !twin->RequiresImageBindableStorage()) {
                g_GLESFuncs.glBindImageTexture(unit, 0, 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA8);
                return;
            }
            IssueImageTextureBind(unit, *twin, target, texture->GetFormat(), binding.Format, binding.Level,
                                  binding.Layered, binding.Layer, binding.Access);
            if (binding.Access != GL_READ_ONLY) NoteDriverSideTextureWrite(*texture);
        }

        void SyncImageTextureBindings(const DrawTextureSyncKeys& keys) {
            auto& ctx = *MG_State::pGLContext;
            for (const auto unit : keys.imageUnits) {
                if (unit >= static_cast<Uint>(g_GLESCapabilities.MaxImageUnits)) continue;
                SyncImageTextureBinding(unit, ctx.GetImageTextureBinding(unit));
            }
        }
    } // namespace TextureImpl
} // namespace MobileGL::MG_Backend::DirectGLES
