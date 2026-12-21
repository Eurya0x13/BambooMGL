// MobileGL - MobileGL/MG_Backend/DirectGLES/ManagersSamplers.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "ManagersInternal.h"
#include "DirectGLESInternal.h"
#include <bit>

namespace MobileGL::MG_Backend::DirectGLES {
    static Bool ShouldAvoidSamplerMipmapMinFilterOnAngleLlvmpipe() {
        // IsAngleLlvmpipeRenderer combined with the
        // MOBILEGL_ESPRYT_AVOID_SAMPLER_MIPMAP_MIN_FILTER feature toggle,
        // both resolved in FillInGLESCapabilities.
        return g_GLESCapabilities.AvoidSamplerMipmapMinFilter;
    }

    namespace SamplerImpl {
        namespace {
            void SetBoundSamplerCacheSlot(Uint unit, BackendSamplerObject* object) {
                g_boundSamplersCache[unit] = object;
                const SizeT word = unit >> 6u;
                const Uint64 bit = Uint64{1} << (unit & 63u);
                if (object != nullptr) {
                    g_nonEmptySamplerUnitsMask[word] |= bit;
                } else {
                    g_nonEmptySamplerUnitsMask[word] &= ~bit;
                }
                ++g_boundSamplersCacheVersion;
            }

            void ScrubBoundSamplerFromCache(const BackendSamplerObject* object) {
                for (SizeT wordIdx = 0; wordIdx < g_nonEmptySamplerUnitsMask.size(); ++wordIdx) {
                    Uint64 word = g_nonEmptySamplerUnitsMask[wordIdx];
                    while (word != 0) {
                        const Uint bit = static_cast<Uint>(std::countr_zero(word));
                        word &= word - 1;
                        const Uint unit = static_cast<Uint>(wordIdx * 64) + bit;
                        if (g_boundSamplersCache[unit] == object) {
                            SetBoundSamplerCacheSlot(unit, nullptr);
                        }
                    }
                }
            }

            struct RetiredSampler {
                TwinKey owner;
                Uint generation;
                GLuint name;
            };

            auto& RetiredSamplers() {
                static auto& samplers = *new Vector<RetiredSampler>();
                return samplers;
            }

            TwinKey SamplerOwner() {
                TwinKey owner{};
                CurrentTwinKey(&owner);
                return owner;
            }

            void DrainRetiredSamplers() {
                auto& retired = RetiredSamplers();
                if (retired.empty() || !IsBackendContextCurrentOnThisThread()) return;
                const auto owner = SamplerOwner();
                std::erase_if(retired, [&](const RetiredSampler& sampler) {
                    if (sampler.generation != g_backendContextGeneration) return true;
                    if (sampler.owner != owner) return false;
                    g_GLESFuncs.glDeleteSamplers(1, &sampler.name);
                    return true;
                });
            }
        } // namespace

        void OnShareGroupDestroyed(TwinKey owner) {
            std::erase_if(RetiredSamplers(), [owner](const RetiredSampler& sampler) { return sampler.owner == owner; });
        }

        Bool BackendSamplerObject::OwnsCurrentNamespace() const {
            return m_contextGeneration == g_backendContextGeneration && m_owner == SamplerOwner();
        }

        BackendSamplerObject& SyncSampler(const MG_State::GLState::SamplerObject& sampler) {
            DrainRetiredSamplers();
            auto& resource = sampler.BackendSampler();
            auto* twin = static_cast<BackendSamplerObject*>(resource.get());
            if (!twin || !twin->OwnsCurrentNamespace()) {
                auto next = MakeShared<BackendSamplerObject>();
                twin = next.get();
                resource = std::move(next);
            }
            twin->SyncToBackend(sampler);
            return *twin;
        }

        BackendSamplerObject::BackendSamplerObject() : m_owner(SamplerOwner()) {
#ifdef TRACY_ENABLE
            ZoneScopedC(TRACY_ZONECOLOR_BACKEND);
#endif
            g_GLESFuncs.glGenSamplers(1, &m_backendSamplerId);
            m_contextGeneration = g_backendContextGeneration;
            if (m_backendSamplerId == 0) {
                MGLOG_E_ONCE("Failed to generate sampler object.");
                MGLOG_E_ONCE("ES glGetError(): %s", MG_Util::ConvertGLEnumToString(g_GLESFuncs.glGetError()).c_str());
            } else {
                MGLOG_D("Generated sampler object with ID: %u.", m_backendSamplerId);
            }
        }

        BackendSamplerObject::~BackendSamplerObject() {
            if (InProcessTeardown()) {
                return; // see InProcessTeardown(): the driver may be unloaded already
            }
            if (m_backendSamplerId == 0) {
                return;
            }
            // Scrub the unit shadow whether or not the id can still be deleted - the next
            // twin can land on this heap address and would otherwise false-skip its Bind.
            ScrubBoundSamplerFromCache(this);
            if (m_contextGeneration == g_backendContextGeneration && g_GLESFuncs.glDeleteSamplers) {
                if (OwnsCurrentNamespace() && IsBackendContextCurrentOnThisThread()) {
                    g_GLESFuncs.glDeleteSamplers(1, &m_backendSamplerId);
                } else {
                    RetiredSamplers().push_back({m_owner, m_contextGeneration, m_backendSamplerId});
                }
            }
            m_backendSamplerId = 0;
        }

        void BackendSamplerObject::SyncToBackend(const MG_State::GLState::SamplerObject& sampler) {
            const auto version = sampler.GetVersion();
            if (m_isInitialized && m_syncedSamplerVersion == version) return;
            m_syncedSamplerVersion = version;
            ApplyParameters(sampler.GetAllSamplerParameters());
        }

        void BackendSamplerObject::ApplyParameters(const SamplerParameters& samplerParams) {
#define SYNC_SAMPLER_PARAM_IF_CHANGED(internalName, glName, type)                                                      \
    if (m_cacheSamplerParameters.internalName != samplerParams.internalName) {                                         \
        g_GLESFuncs.glSamplerParameteri(m_backendSamplerId, glName,                                                    \
                                        (GLint)MG_Util::ConvertSampler##type##ToGLEnum(samplerParams.internalName));   \
        m_cacheSamplerParameters.internalName = samplerParams.internalName;                                            \
    }

            if (m_cacheSamplerParameters.minFilter != samplerParams.minFilter ||
                m_cacheSamplerParameters.mipmapMode != samplerParams.mipmapMode) {
                g_GLESFuncs.glSamplerParameteri(
                    m_backendSamplerId, GL_TEXTURE_MIN_FILTER,
                    (GLint)ResolveBackendMinFilter(samplerParams, ShouldAvoidSamplerMipmapMinFilterOnAngleLlvmpipe()));
                m_cacheSamplerParameters.minFilter = samplerParams.minFilter;
                m_cacheSamplerParameters.mipmapMode = samplerParams.mipmapMode;
            }
            if (m_cacheSamplerParameters.magFilter != samplerParams.magFilter) {
                g_GLESFuncs.glSamplerParameteri(
                    m_backendSamplerId, GL_TEXTURE_MAG_FILTER,
                    (GLint)MG_Util::ConvertSamplerFilterModeToGLEnum(samplerParams.magFilter, SamplerMipmapMode::None));
                m_cacheSamplerParameters.magFilter = samplerParams.magFilter;
            }

            SYNC_SAMPLER_PARAM_IF_CHANGED(wrapS, GL_TEXTURE_WRAP_S, WrapMode)
            SYNC_SAMPLER_PARAM_IF_CHANGED(wrapT, GL_TEXTURE_WRAP_T, WrapMode)
            SYNC_SAMPLER_PARAM_IF_CHANGED(wrapR, GL_TEXTURE_WRAP_R, WrapMode)
            SYNC_SAMPLER_PARAM_IF_CHANGED(compareFunc, GL_TEXTURE_COMPARE_FUNC, CompareFunc)
            SYNC_SAMPLER_PARAM_IF_CHANGED(compareMode, GL_TEXTURE_COMPARE_MODE, CompareMode)
            if (m_cacheSamplerParameters.minLod != samplerParams.minLod) {
                g_GLESFuncs.glSamplerParameterf(m_backendSamplerId, GL_TEXTURE_MIN_LOD, samplerParams.minLod);
                m_cacheSamplerParameters.minLod = samplerParams.minLod;
            }
            if (m_cacheSamplerParameters.maxLod != samplerParams.maxLod) {
                g_GLESFuncs.glSamplerParameterf(m_backendSamplerId, GL_TEXTURE_MAX_LOD, samplerParams.maxLod);
                m_cacheSamplerParameters.maxLod = samplerParams.maxLod;
            }
            if (m_cacheSamplerParameters.maxAnisotropy != samplerParams.maxAnisotropy) {
                if (g_GLESCapabilities.SupportsTextureFilterAnisotropy) {
                    g_GLESFuncs.glSamplerParameterf(m_backendSamplerId, GL_TEXTURE_MAX_ANISOTROPY_EXT,
                                                    samplerParams.maxAnisotropy);
                }
                m_cacheSamplerParameters.maxAnisotropy = samplerParams.maxAnisotropy;
            }
            if (m_cacheSamplerParameters.borderColor != samplerParams.borderColor ||
                m_cacheSamplerParameters.borderColorI != samplerParams.borderColorI ||
                m_cacheSamplerParameters.borderColorUI != samplerParams.borderColorUI ||
                m_cacheSamplerParameters.borderColorForm != samplerParams.borderColorForm) {
                // Same gate as the texture-side border color above, and the same reason for
                // branching on the form: an integer border color must reach the driver through
                // glSamplerParameterIiv/Iuiv or an integer sampler reads the float's bit pattern
                // back instead of the value.
                if (g_GLESCapabilities.SupportsTextureBorderClamp) {
                    if (samplerParams.borderColorForm == BorderColorForm::Int && g_GLESFuncs.glSamplerParameterIiv) {
                        const GLint borderColorArray[4] = {
                            samplerParams.borderColorI.x(), samplerParams.borderColorI.y(),
                            samplerParams.borderColorI.z(), samplerParams.borderColorI.w()};
                        g_GLESFuncs.glSamplerParameterIiv(m_backendSamplerId, GL_TEXTURE_BORDER_COLOR,
                                                          borderColorArray);
                    } else if (samplerParams.borderColorForm == BorderColorForm::Uint &&
                               g_GLESFuncs.glSamplerParameterIuiv) {
                        const GLuint borderColorArray[4] = {
                            samplerParams.borderColorUI.x(), samplerParams.borderColorUI.y(),
                            samplerParams.borderColorUI.z(), samplerParams.borderColorUI.w()};
                        g_GLESFuncs.glSamplerParameterIuiv(m_backendSamplerId, GL_TEXTURE_BORDER_COLOR,
                                                           borderColorArray);
                    } else if (g_GLESFuncs.glSamplerParameterfv) {
                        const GLfloat borderColorArray[4] = {
                            samplerParams.borderColor.x(), samplerParams.borderColor.y(), samplerParams.borderColor.z(),
                            samplerParams.borderColor.w()};
                        g_GLESFuncs.glSamplerParameterfv(m_backendSamplerId, GL_TEXTURE_BORDER_COLOR, borderColorArray);
                    }
                }
                m_cacheSamplerParameters.borderColor = samplerParams.borderColor;
                m_cacheSamplerParameters.borderColorI = samplerParams.borderColorI;
                m_cacheSamplerParameters.borderColorUI = samplerParams.borderColorUI;
                m_cacheSamplerParameters.borderColorForm = samplerParams.borderColorForm;
            }
#undef SYNC_SAMPLER_PARAM_IF_CHANGED
            m_isInitialized = true;
        }

        void BackendSamplerObject::Bind(Uint unit) {
#ifdef TRACY_ENABLE
            ZoneScopedC(TRACY_ZONECOLOR_BACKEND);
#endif
            if (g_boundSamplersCache[unit] == this) return;

            g_GLESFuncs.glBindSampler(static_cast<GLenum>(unit), m_backendSamplerId);
            SetBoundSamplerCacheSlot(unit, this);
        }

        Uint BackendSamplerObject::GetBackendSamplerId() const {
#ifdef TRACY_ENABLE
            ZoneScopedC(TRACY_ZONECOLOR_BACKEND);
#endif
            return m_backendSamplerId;
        }

        void UnbindSampler(Uint unit) {
            if (g_boundSamplersCache[unit] == nullptr) return;

            g_GLESFuncs.glBindSampler(static_cast<GLenum>(unit), 0);
            SetBoundSamplerCacheSlot(unit, nullptr);
        }

        void ResetBoundSamplersCache() {
            g_boundSamplersCache = {};
            g_nonEmptySamplerUnitsMask = {};
            ++g_boundSamplersCacheVersion;
        }

        Array<BackendSamplerObject*, MG_State::GLState::TextureState::MAX_TEXTURE_IMAGE_UNITS> g_boundSamplersCache;
        Array<Uint64, MG_State::GLState::TextureState::UNIT_BITMASK_WORDS> g_nonEmptySamplerUnitsMask{};
        Uint64 g_boundSamplersCacheVersion = 0;
    } // namespace SamplerImpl
} // namespace MobileGL::MG_Backend::DirectGLES
