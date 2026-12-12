// MobileGL - MobileGL/MG_Backend/DirectGLES/DirectGLESState.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "DirectGLESInternal.h"

namespace MobileGL::MG_Backend::DirectGLES {
    static Bool IsDualSourceBlendFactor(BlendFactor v) {
        switch (v) {
        case BlendFactor::Src1Color:
        case BlendFactor::OneMinusSrc1Color:
        case BlendFactor::Src1Alpha:
        case BlendFactor::OneMinusSrc1Alpha:
            return true;
        default:
            return false;
        }
    }

    namespace FramebufferImpl {
        void SyncDrawFramebuffer() {
            const auto* draw = BoundFramebuffer(FramebufferTarget::Draw);
            if (draw && !draw->IsDefaultFramebuffer()) {
                EnsureFramebufferTwin(*draw).SyncToBackend(FramebufferTarget::Draw);
            } else {
                PrgramImpl::g_snormFallbackClampOutputMask = 0;
                PrgramImpl::g_unormFallbackClampOutputMask = 0;
                g_alphaWidenedDrawBufferMask = 0;
                g_integerColorDrawBufferMask = 0;
            }
        }

        void SyncCurrentFBO() {
            SyncDrawFramebuffer();
            const auto* read = BoundFramebuffer(FramebufferTarget::Read);
            if (read && !read->IsDefaultFramebuffer()) {
                EnsureFramebufferTwin(*read).SyncToBackend(FramebufferTarget::Read);
            }
        }
    } // namespace FramebufferImpl

    namespace RenderStateImpl {
        static Uint g_syncedRenderStateVersion = 0;
        static Bool g_hasSyncedRenderState = false;
        RenderStateParameters g_syncedRenderStateParameters;
        static IntVec4 g_syncedBackendViewport = IntVec4(-1, -1, -1, -1);
        // The RESOLVED scissor rectangle last pushed (see the scissor block in SyncRenderState);
        // an impossible value so the first sync always pushes.
        static IntVec4 g_syncedBackendScissorBox = IntVec4(-1, -1, -1, -1);
        // GLES starts with sRGB framebuffer encoding on, so the first sync always has to push the
        // frontend's (desktop-GL default) disabled state down.
        static Bool g_syncedSrgbFramebufferWrites = true;
        // Set when the shadow below stops describing the real ES context. The ES context
        // OUTLIVES every MobileGL context, so a MobileGL context switch leaves it holding the
        // previous context's enable state while the frontend's parameter block AND its
        // version counter both restart from defaults. Every "differs from what I last pushed"
        // test in SyncRenderState would then agree that nothing needs pushing, and the
        // leftover state silently applies to the new context - the class of bug the CTS
        // caught as GL_FRAMEBUFFER_SRGB surviving from vertex_attrib_binding into
        // direct_state_access.renderbuffers_storage. One unconditional push settles the whole
        // block rather than the one cap that happened to be noticed.
        static Bool g_forceFullRenderStateResync = true;
        // Which draw buffers' alpha channel the color mask last pushed to the driver had forced
        // OFF - i.e. the value of `appliedWidenMask` in the last SyncRenderState that reached the
        // color-mask block. NOT derivable from the frontend parameter block: it depends on the
        // bound DRAW framebuffer's attachment formats and on whether the caller is a draw or a
        // clear, neither of which bumps the frontend render-state version. Without it a
        // clear-then-draw pair on an unchanged parameter block early-outs and the draw inherits
        // the clear's undoctored mask.
        Uint32 g_syncedColorMaskAlphaWidenMask = 0;
        // Scratch for the dual-source-blend decline path in the blend block below. File-scope
        // rather than a local so the ordinary draw pays nothing for it: it is written only on a
        // driver with no GL_EXT_blend_func_extended that is also handed a GL_SRC1_* factor, and
        // SyncRenderState runs on the GL thread only.
        static Array<PerBufferBlendState, MG_State::GLState::FramebufferObject::MAX_DRAW_BUFFERS>
            g_dualSourceDeclinedBlendStates;

        void InvalidateSyncedRenderState() {
            g_forceFullRenderStateResync = true;
            g_hasSyncedRenderState = false;
            g_syncedBackendViewport = IntVec4(-1, -1, -1, -1);
            g_syncedBackendScissorBox = IntVec4(-1, -1, -1, -1);
        }

        // Whether the shadow's bits are the current native context's. An invalidation (a context
        // switch, the backend's turn moving to another session's thread) only raises flags - the
        // bits stay, and they are then another context's.
        static Bool SyncedRenderStateDescribesCurrentContext() {
            if (!g_hasSyncedRenderState || g_forceFullRenderStateResync) return false;
            return true;
        }

        Bool DriverScissorTestEnabled() {
            if (SyncedRenderStateDescribesCurrentContext())
                return (g_syncedRenderStateParameters.ScissorTestEnabledMask & 1u) != 0;
            return g_GLESFuncs.glIsEnabled != nullptr && g_GLESFuncs.glIsEnabled(GL_SCISSOR_TEST) == GL_TRUE;
        }

        Bool DriverRasterizerDiscardEnabled() {
            if (SyncedRenderStateDescribesCurrentContext())
                return g_syncedRenderStateParameters.RasterizerDiscardEnabled;
            return g_GLESFuncs.glIsEnabled && g_GLESFuncs.glIsEnabled(GL_RASTERIZER_DISCARD) == GL_TRUE;
        }

        void SetSyncedScissorTestForTesting(Bool enabled) {
            g_syncedRenderStateParameters.ScissorTestEnabledMask = enabled ? 1u : 0u;
            g_hasSyncedRenderState = true;
            g_forceFullRenderStateResync = false;
        }

        void SyncRenderState(Bool forColorClear) {
#ifdef TRACY_ENABLE
            ZoneScopedC(TRACY_ZONECOLOR_BACKEND);
#endif
            Uint currentRenderStateVersion = MG_State::pGLContext->GetRenderStateParametersVersion();
            const Bool forceFullPush = g_forceFullRenderStateResync;
            g_forceFullRenderStateResync = false;
            // The alpha discipline for widened color attachments (see the header comment on
            // SyncRenderState): a DRAW must not be able to move the stored alpha off 1.0, a CLEAR
            // is what puts it there. So the draw path masks alpha off on every widened draw
            // buffer and the clear path masks nothing.
            const Uint32 appliedWidenMask = forColorClear ? 0u : FramebufferImpl::g_alphaWidenedDrawBufferMask;
            const Bool colorMaskWidenDirty = appliedWidenMask != g_syncedColorMaskAlphaWidenMask;
            if (!forceFullPush && !colorMaskWidenDirty && g_hasSyncedRenderState &&
                currentRenderStateVersion == g_syncedRenderStateVersion) {
                // Gate 1 of section 2.3.1: the steady-state cost of this whole function is
                // the one Uint16 read above plus this compare.
                return;
            }

            const auto& parameters = MG_State::pGLContext->GetRenderStateParameters();

            // The frontend has ONE version for the whole parameter block, so a per-draw blend
            // toggle used to re-diff all ~40 pieces of state field by field on every draw
            // (Blaze3D brackets every batch with glEnable/glDisable(GL_BLEND), making this the
            // hottest thing mc_state_toggle did). Split the struct into three contiguous byte
            // spans - the head (viewport/point/line/polygon-offset scalars), the blend array,
            // and everything after it - and let one memcmp per span decide whether its blocks
            // run at all. memcmp can false-DIFFER on padding bytes (harmless: the field-wise
            // block runs and finds nothing) but can never false-match, and after the first full
            // sync the tail memcpy below makes the shadow byte-identical, padding included, so
            // in the steady state a span memcmp is exact. Blocks whose inputs are NOT in the
            // parameter struct (the surface-size viewport fallback, the sRGB context
            // capability) stay outside the gates.
            static_assert(std::is_trivially_copyable_v<RenderStateParameters>,
                          "span memcmp/memcpy below treats the parameter block as raw bytes");
            constexpr SizeT kBlendSpanBegin = offsetof(RenderStateParameters, BlendStates);
            constexpr SizeT kBlendSpanEnd = offsetof(RenderStateParameters, LogicOp);
            const auto* currentBytes = reinterpret_cast<const unsigned char*>(&parameters);
            const auto* syncedBytes = reinterpret_cast<const unsigned char*>(&g_syncedRenderStateParameters);
            const Bool headSpanDirty =
                !g_hasSyncedRenderState || std::memcmp(currentBytes, syncedBytes, kBlendSpanBegin) != 0;
            const Bool blendSpanDirty =
                !g_hasSyncedRenderState || std::memcmp(currentBytes + kBlendSpanBegin, syncedBytes + kBlendSpanBegin,
                                                       kBlendSpanEnd - kBlendSpanBegin) != 0;
            const Bool tailSpanDirty =
                !g_hasSyncedRenderState || std::memcmp(currentBytes + kBlendSpanEnd, syncedBytes + kBlendSpanEnd,
                                                       sizeof(RenderStateParameters) - kBlendSpanEnd) != 0;

            IntVec4 backendViewport = MG_State::pGLContext->GetViewport();
            if (backendViewport.z() <= 0 || backendViewport.w() <= 0) {
                Int surfaceWidth = 0;
                Int surfaceHeight = 0;
                if (QueryCurrentSurfaceSize(surfaceWidth, surfaceHeight)) {
                    backendViewport = IntVec4(0, 0, surfaceWidth, surfaceHeight);
                }
            }
            if (backendViewport != g_syncedBackendViewport) {
                g_GLESFuncs.glViewport(backendViewport.x(), backendViewport.y(), backendViewport.z(),
                                       backendViewport.w());
                g_syncedBackendViewport = backendViewport;
            }

            // Every capability bool (and the scissor-test mask below) lives after LogicOp in the
            // struct, i.e. in the tail span.
            if (tailSpanDirty) {
#define SYNC_CAPABILITY(cap_mg, cap_gl)                                                                                \
    if (forceFullPush || parameters.cap_mg##Enabled != g_syncedRenderStateParameters.cap_mg##Enabled) {                \
        if (parameters.cap_mg##Enabled) {                                                                              \
            g_GLESFuncs.glEnable(cap_gl);                                                                              \
        } else {                                                                                                       \
            g_GLESFuncs.glDisable(cap_gl);                                                                             \
        }                                                                                                              \
    }
                SYNC_CAPABILITY(DepthTest, GL_DEPTH_TEST);
                SYNC_CAPABILITY(ColorLogicOp, GL_COLOR_LOGIC_OP);
                SYNC_CAPABILITY(Dither, GL_DITHER);
                SYNC_CAPABILITY(Multisample, GL_MULTISAMPLE);
                SYNC_CAPABILITY(SampleAlphaToCoverage, GL_SAMPLE_ALPHA_TO_COVERAGE);
                SYNC_CAPABILITY(SampleCoverage, GL_SAMPLE_COVERAGE);
                SYNC_CAPABILITY(SampleMask, GL_SAMPLE_MASK);
                SYNC_CAPABILITY(PolygonOffsetFill, GL_POLYGON_OFFSET_FILL);
                SYNC_CAPABILITY(RasterizerDiscard, GL_RASTERIZER_DISCARD);
                SYNC_CAPABILITY(StencilTest, GL_STENCIL_TEST);
                SYNC_CAPABILITY(CullFace, GL_CULL_FACE);

#undef SYNC_CAPABILITY

                // GL_SCISSOR_TEST is per-viewport enable state (ARB_viewport_array), so it is a
                // 16-bit mask and not a "<Name>Enabled" bool the macro above could key off. ES
                // has exactly one scissor rectangle and one scissor enable, so only bit 0 - the
                // index every ES draw rasterizes against - can be forwarded; a program that
                // enables the test for viewport 3 alone gets viewport 0's answer here. That is
                // the same limitation as the unemulated gl_ViewportIndex on this backend and is
                // why the multi-viewport half of KHR-GL43.viewport_array stays red on Espryt.
                {
                    const Bool scissorTest = (parameters.ScissorTestEnabledMask & 1u) != 0;
                    const Bool syncedScissorTest = (g_syncedRenderStateParameters.ScissorTestEnabledMask & 1u) != 0;
                    if (forceFullPush || scissorTest != syncedScissorTest) {
                        scissorTest ? g_GLESFuncs.glEnable(GL_SCISSOR_TEST) : g_GLESFuncs.glDisable(GL_SCISSOR_TEST);
                    }
                }
            }

            if (tailSpanDirty && g_GLESCapabilities.SupportsClipDistance && !g_GLESCapabilities.EmulatesClipDistance) {
                // gl_ClipDistance clipping is per-distance enable state in GL, and ES reaches it
                // only through GL_EXT_clip_cull_distance. That extension reuses the desktop enum
                // values for CLIP_DISTANCE0_EXT..7_EXT, but the token is absent from the ES
                // headers this file compiles against, hence the local name. Without the
                // extension there is nowhere to put the state and the shader could not have
                // compiled either, so the whole block is gated rather than silently no-op'ing.
                constexpr GLenum kClipDistance0 = 0x3000;
                constexpr Uint kClipDistanceCount = 8;
                const Uint32 mask = parameters.ClipDistanceEnabledMask;
                const Uint32 syncedMask = g_syncedRenderStateParameters.ClipDistanceEnabledMask;
                if (forceFullPush || mask != syncedMask) {
                    const Uint32 changed = forceFullPush ? ~0u : (mask ^ syncedMask);
                    for (Uint i = 0; i < kClipDistanceCount; ++i) {
                        const Uint32 bit = 1u << i;
                        if ((changed & bit) == 0) continue;
                        const GLenum cap = static_cast<GLenum>(kClipDistance0 + i);
                        (mask & bit) ? g_GLESFuncs.glEnable(cap) : g_GLESFuncs.glDisable(cap);
                    }
                }
            }

            { // sRGB framebuffer writes. GLES core always encodes a write into an sRGB attachment,
              // while GL_FRAMEBUFFER_SRGB is disabled by default in desktop GL and the frontend
              // never turns it on, so the driver has to be told to write raw. Without this a render
              // into an sRGB color buffer comes back encoded once too often (the shader's own
              // decode on the next fetch then leaves the value one conversion short).
                const Bool srgbWrites = MG_State::pGLContext->IsCapabilityEnabled(CapabilityInput::FramebufferSrgb);
                if (g_GLESCapabilities.SupportsSrgbWriteControl &&
                    (forceFullPush || srgbWrites != g_syncedSrgbFramebufferWrites)) {
                    srgbWrites ? g_GLESFuncs.glEnable(GL_FRAMEBUFFER_SRGB) : g_GLESFuncs.glDisable(GL_FRAMEBUFFER_SRGB);
                    g_syncedSrgbFramebufferWrites = srgbWrites;
                }
            }

            if (tailSpanDirty) { // Primitive restart. GLES core has only GL_PRIMITIVE_RESTART_FIXED_INDEX (fixed
                // all-ones value); both the fixed cap and the (fixed-valued) arbitrary GL_PRIMITIVE_RESTART map to
                // it. An arbitrary non-fixed restart index is rejected at draw time (see DrawElements).
                const Bool restart = parameters.PrimitiveRestartFixedIndexEnabled || parameters.PrimitiveRestartEnabled;
                const Bool syncedRestart = g_syncedRenderStateParameters.PrimitiveRestartFixedIndexEnabled ||
                                           g_syncedRenderStateParameters.PrimitiveRestartEnabled;
                if (forceFullPush || restart != syncedRestart) {
                    restart ? g_GLESFuncs.glEnable(GL_PRIMITIVE_RESTART_FIXED_INDEX)
                            : g_GLESFuncs.glDisable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
                }
            }

            const auto& ToGLBoolean = [](Bool b) -> GLboolean { return b ? GL_TRUE : GL_FALSE; };

            // Which draw buffers the blend block below DECLINED (see it for why). Needed again at
            // the shadow write-back at the end of this function: the span memcpy there clones the
            // FRONTEND block, which for a declined draw buffer is not what the driver was handed.
            Uint32 dualSourceDeclinedMask = 0;

            if (blendSpanDirty) { // Blend State
                using FBO = MG_State::GLState::FramebufferObject;
                auto& syncedStates = g_syncedRenderStateParameters.BlendStates;

                // Dual-source blending (GL_SRC1_* factors from glBlendFunc paired with
                // glBindFragDataLocationIndexed) needs GL_EXT_blend_func_extended; GLES core has none.
                // Detected at load and surfaced in the POST. There is no fallback that BLENDS
                // correctly, so a draw that asks for a SRC1 factor on a driver without the extension
                // gets the blend DECLINED: that draw buffer is pushed with blending off and neutral
                // One/Zero factors, and the loss is logged once. The two rejected alternatives are
                // both worse - pushing GL_SRC1_* at glBlendFuncSeparate leaves the driver to raise
                // GL_INVALID_ENUM and keep whatever factors were there before (a silent mis-blend
                // against stale state), and throwing, which is what this did until now, takes the
                // whole process down over one unsupported blend factor. Declining is defined,
                // survivable and visible in the log.
                //
                // NOT gated on Enabled, deliberately, and the same way the Vulkan twin is not gated
                // on effectiveBlendEnabled: what has to be kept away from the driver is the FACTOR
                // ENUM, and the factor push below never consults Enabled - one glBlendFuncSeparate
                // serves every draw buffer when they agree, and the per-index arm diffs factors
                // alone. So `glDisable(GL_BLEND); glBlendFunc(GL_SRC1_ALPHA, ...)` followed by any
                // draw OR clear would otherwise hand a GL_SRC1_ALPHA to a driver that answers
                // GL_INVALID_ENUM, leaving a spurious error in ITS queue for the next internal
                // no-error probe to read as its own, and leaving this shadow recording factors the
                // ES context rejected. Blending being off makes the picture unaffected; it does not
                // make the enum acceptable.
                const auto* effectiveBlendStates = &parameters.BlendStates;
                if (!g_GLESCapabilities.SupportsDualSourceBlend) {
                    Uint32 declinedWithBlendingOnMask = 0;
                    for (Uint i = 0; i < FBO::MAX_DRAW_BUFFERS; ++i) {
                        const auto& s = parameters.BlendStates[i];
                        if (IsDualSourceBlendFactor(s.SrcFactorRGB) || IsDualSourceBlendFactor(s.DstFactorRGB) ||
                            IsDualSourceBlendFactor(s.SrcFactorAlpha) || IsDualSourceBlendFactor(s.DstFactorAlpha)) {
                            dualSourceDeclinedMask |= 1u << i;
                            if (s.Enabled) declinedWithBlendingOnMask |= 1u << i;
                        }
                    }
                    if (dualSourceDeclinedMask != 0) {
                        // Two masks in the message because they mean different things to whoever
                        // reads the log: the second one is where a PICTURE was lost. A draw buffer
                        // in the first mask but not the second had blending off anyway, so nothing
                        // was blended and nothing was dropped - only the unusable enum was kept out
                        // of the driver.
                        MGLOG_E_ONCE("SyncRenderState: a GL_SRC1_* (dual-source) blend factor was set on draw buffer "
                                     "mask 0x%x, but the GLES driver does not expose GL_EXT_blend_func_extended (see "
                                     "the dual-source blend row in the driver POST). Those draw buffers are pushed "
                                     "with neutral One/Zero factors instead. Blending was actually ENABLED on mask "
                                     "0x%x, and only there is anything lost: the fragment's first output is written "
                                     "unblended and the second source is dropped.",
                                     dualSourceDeclinedMask, declinedWithBlendingOnMask);
                        g_dualSourceDeclinedBlendStates = parameters.BlendStates;
                        for (Uint i = 0; i < FBO::MAX_DRAW_BUFFERS; ++i) {
                            if ((dualSourceDeclinedMask & (1u << i)) == 0) continue;
                            auto& s = g_dualSourceDeclinedBlendStates[i];
                            // Both halves, for the same reason the Vulkan arm neutralises both: the
                            // enable so nothing blends against a source the driver cannot produce,
                            // the factors so no GL_SRC1_* enum is ever handed over. Clearing Enabled
                            // on a buffer that was already off is a no-op, which is what makes one
                            // ungated rule serve both cases.
                            s.Enabled = false;
                            s.SrcFactorRGB = BlendFactor::One;
                            s.DstFactorRGB = BlendFactor::Zero;
                            s.SrcFactorAlpha = BlendFactor::One;
                            s.DstFactorAlpha = BlendFactor::Zero;
                        }
                        effectiveBlendStates = &g_dualSourceDeclinedBlendStates;
                    }
                }
                // The rest of the block reads the EFFECTIVE state. The per-field writes it makes
                // into `syncedStates` are provisional - the span memcpy at the end of this function
                // overwrites the whole blend span with the frontend's own bytes - so the declined
                // draw buffers are put back there, see the write-back below.
                const auto& targetStates = *effectiveBlendStates;

                Bool allEnabled = true;
                Bool allDisabled = true;
                Bool anyCapDirty = forceFullPush;

                for (Uint i = 0; i < FBO::MAX_DRAW_BUFFERS; ++i) {
                    Bool enabled = targetStates[i].Enabled;
                    if (enabled)
                        allDisabled = false;
                    else
                        allEnabled = false;

                    if (enabled != syncedStates[i].Enabled) {
                        anyCapDirty = true;
                    }
                }

                if (anyCapDirty) {
                    if (allEnabled) {
                        g_GLESFuncs.glEnable(GL_BLEND);
                        for (auto& s : syncedStates)
                            s.Enabled = true;
                    } else if (allDisabled) {
                        g_GLESFuncs.glDisable(GL_BLEND);
                        for (auto& s : syncedStates)
                            s.Enabled = false;
                    } else {
                        for (Uint i = 0; i < FBO::MAX_DRAW_BUFFERS; ++i) {
                            if (forceFullPush || targetStates[i].Enabled != syncedStates[i].Enabled) {
                                syncedStates[i].Enabled = targetStates[i].Enabled;
                                syncedStates[i].Enabled ? g_GLESFuncs.glEnablei(GL_BLEND, i)
                                                        : g_GLESFuncs.glDisablei(GL_BLEND, i);
                            }
                        }
                    }
                }

                Bool allFuncsSame = true;
                Bool anyFuncDirty = forceFullPush;
                const auto& first = targetStates[0];

                for (Uint i = 0; i < FBO::MAX_DRAW_BUFFERS; ++i) {
                    const auto& cur = targetStates[i];
                    const auto& syn = syncedStates[i];

                    Bool isDiffFromSyn =
                        (cur.SrcFactorRGB != syn.SrcFactorRGB || cur.DstFactorRGB != syn.DstFactorRGB ||
                         cur.SrcFactorAlpha != syn.SrcFactorAlpha || cur.DstFactorAlpha != syn.DstFactorAlpha);

                    if (isDiffFromSyn) anyFuncDirty = true;

                    if (allFuncsSame && i > 0) {
                        if (cur.SrcFactorRGB != first.SrcFactorRGB || cur.DstFactorRGB != first.DstFactorRGB ||
                            cur.SrcFactorAlpha != first.SrcFactorAlpha || cur.DstFactorAlpha != first.DstFactorAlpha) {
                            allFuncsSame = false;
                        }
                    }
                }

                if (anyFuncDirty) {
                    if (allFuncsSame) {
                        g_GLESFuncs.glBlendFuncSeparate(MG_Util::ConvertBlendFactorToGLEnum(first.SrcFactorRGB),
                                                        MG_Util::ConvertBlendFactorToGLEnum(first.DstFactorRGB),
                                                        MG_Util::ConvertBlendFactorToGLEnum(first.SrcFactorAlpha),
                                                        MG_Util::ConvertBlendFactorToGLEnum(first.DstFactorAlpha));

                        for (auto& syn : syncedStates) {
                            syn.SrcFactorRGB = first.SrcFactorRGB;
                            syn.DstFactorRGB = first.DstFactorRGB;
                            syn.SrcFactorAlpha = first.SrcFactorAlpha;
                            syn.DstFactorAlpha = first.DstFactorAlpha;
                        }
                    } else {
                        for (Uint i = 0; i < FBO::MAX_DRAW_BUFFERS; ++i) {
                            const auto& cur = targetStates[i];
                            auto& syn = syncedStates[i];

                            if (forceFullPush || cur.SrcFactorRGB != syn.SrcFactorRGB ||
                                cur.DstFactorRGB != syn.DstFactorRGB || cur.SrcFactorAlpha != syn.SrcFactorAlpha ||
                                cur.DstFactorAlpha != syn.DstFactorAlpha) {
                                syn.SrcFactorRGB = cur.SrcFactorRGB;
                                syn.DstFactorRGB = cur.DstFactorRGB;
                                syn.SrcFactorAlpha = cur.SrcFactorAlpha;
                                syn.DstFactorAlpha = cur.DstFactorAlpha;

                                g_GLESFuncs.glBlendFuncSeparatei(
                                    i, MG_Util::ConvertBlendFactorToGLEnum(cur.SrcFactorRGB),
                                    MG_Util::ConvertBlendFactorToGLEnum(cur.DstFactorRGB),
                                    MG_Util::ConvertBlendFactorToGLEnum(cur.SrcFactorAlpha),
                                    MG_Util::ConvertBlendFactorToGLEnum(cur.DstFactorAlpha));
                            }
                        }
                    }
                }

                Bool allEquationsSame = true;
                Bool anyEquationDirty = forceFullPush;

                for (Uint i = 0; i < FBO::MAX_DRAW_BUFFERS; ++i) {
                    const auto& cur = targetStates[i];
                    const auto& syn = syncedStates[i];

                    if (cur.ColorEquation != syn.ColorEquation || cur.AlphaEquation != syn.AlphaEquation) {
                        anyEquationDirty = true;
                    }

                    if (allEquationsSame && i > 0) {
                        if (cur.ColorEquation != first.ColorEquation || cur.AlphaEquation != first.AlphaEquation) {
                            allEquationsSame = false;
                        }
                    }
                }

                if (anyEquationDirty) {
                    if (allEquationsSame) {
                        g_GLESFuncs.glBlendEquationSeparate(MG_Util::ConvertBlendEquationToGLEnum(first.ColorEquation),
                                                            MG_Util::ConvertBlendEquationToGLEnum(first.AlphaEquation));

                        for (auto& syn : syncedStates) {
                            syn.ColorEquation = first.ColorEquation;
                            syn.AlphaEquation = first.AlphaEquation;
                        }
                    } else {
                        for (Uint i = 0; i < FBO::MAX_DRAW_BUFFERS; ++i) {
                            const auto& cur = targetStates[i];
                            auto& syn = syncedStates[i];

                            if (forceFullPush || cur.ColorEquation != syn.ColorEquation ||
                                cur.AlphaEquation != syn.AlphaEquation) {
                                syn.ColorEquation = cur.ColorEquation;
                                syn.AlphaEquation = cur.AlphaEquation;

                                g_GLESFuncs.glBlendEquationSeparatei(
                                    i, MG_Util::ConvertBlendEquationToGLEnum(cur.ColorEquation),
                                    MG_Util::ConvertBlendEquationToGLEnum(cur.AlphaEquation));
                            }
                        }
                    }
                }
            }

            if (tailSpanDirty) { // Depth state
                if (forceFullPush || parameters.DepthFunc != g_syncedRenderStateParameters.DepthFunc) {
                    g_GLESFuncs.glDepthFunc(MG_Util::ConvertDepthTestFuncToGLEnum(parameters.DepthFunc));
                }
                if (forceFullPush || parameters.DepthMask != g_syncedRenderStateParameters.DepthMask) {
                    g_GLESFuncs.glDepthMask(parameters.DepthMask ? GL_TRUE : GL_FALSE);
                }
                if (forceFullPush || parameters.DepthRanges[0] != g_syncedRenderStateParameters.DepthRanges[0]) {
                    g_GLESFuncs.glDepthRangef(parameters.DepthRanges[0].x(), parameters.DepthRanges[0].y());
                }
            }

            if (tailSpanDirty) { // Stencil state
                for (SizeT faceIndex = 0; faceIndex < parameters.StencilStates.size(); ++faceIndex) {
                    const StencilFaceState& current = parameters.StencilStates[faceIndex];
                    const StencilFaceState& synced = g_syncedRenderStateParameters.StencilStates[faceIndex];
                    const GLenum glFace = faceIndex == 0 ? GL_FRONT : GL_BACK;

                    if (forceFullPush || current.Func != synced.Func || current.Ref != synced.Ref ||
                        current.ValueMask != synced.ValueMask) {
                        g_GLESFuncs.glStencilFuncSeparate(glFace, MG_Util::ConvertDepthTestFuncToGLEnum(current.Func),
                                                          current.Ref, current.ValueMask);
                    }
                    if (forceFullPush || current.WriteMask != synced.WriteMask) {
                        g_GLESFuncs.glStencilMaskSeparate(glFace, current.WriteMask);
                    }
                    if (forceFullPush || current.FailOp != synced.FailOp ||
                        current.PassDepthFailOp != synced.PassDepthFailOp ||
                        current.PassDepthPassOp != synced.PassDepthPassOp) {
                        g_GLESFuncs.glStencilOpSeparate(
                            glFace, MG_Util::ConvertStencilOperationToGLEnum(current.FailOp),
                            MG_Util::ConvertStencilOperationToGLEnum(current.PassDepthFailOp),
                            MG_Util::ConvertStencilOperationToGLEnum(current.PassDepthPassOp));
                    }
                }
            }

            if (tailSpanDirty || colorMaskWidenDirty) { // Color mask. Uniform masks use the non-indexed glColorMask
                // (works everywhere); divergent per-draw-buffer masks use the indexed glColorMaski when
                // draw_buffers_indexed is available, otherwise fall back to broadcasting draw buffer 0.
                // Mirrors the blend block.
                using FBO = MG_State::GLState::FramebufferObject;
                const auto& targetMasks = parameters.ColorMasks;
                const auto& syncedMasks = g_syncedRenderStateParameters.ColorMasks;

                // What the DRIVER is told for draw buffer i. Identical to the application's mask
                // except on a widened attachment during a draw, where alpha is forced off; the
                // frontend's own array is never written, so glGet(GL_COLOR_WRITEMASK) keeps
                // answering with the application's value.
                const auto driverMask = [&](Uint i) -> BoolVec4 {
                    BoolVec4 m = targetMasks[i];
                    if (i < 32 && (appliedWidenMask & (1u << i)) != 0) {
                        m.w() = false;
                    }
                    return m;
                };

                Bool anyDirty = forceFullPush || colorMaskWidenDirty;
                Bool allSame = true;
                const BoolVec4 driverMask0 = driverMask(0);
                for (Uint i = 0; i < FBO::MAX_DRAW_BUFFERS; ++i) {
                    if (targetMasks[i] != syncedMasks[i]) anyDirty = true;
                    if (i > 0 && driverMask(i) != driverMask0) allSame = false;
                }

                if (anyDirty) {
                    if (allSame || !g_GLESCapabilities.SupportsIndexedColorMask) {
                        // Without draw_buffers_indexed there is only one mask for the whole
                        // framebuffer, so a widened draw buffer 0 costs every other buffer its
                        // alpha writes. ES 3.2 makes glColorMaski core and ES 3.1 has it as
                        // EXT/OES; the only devices that reach this line are ES 3.0-class, where
                        // MRT with a mixed widened/native color attachment set is already rare.
                        const BoolVec4& m = driverMask0;
                        g_GLESFuncs.glColorMask(ToGLBoolean(m.x()), ToGLBoolean(m.y()), ToGLBoolean(m.z()),
                                                ToGLBoolean(m.w()));
                    } else {
                        const auto colorMaskiFn = g_GLESFuncs.glColorMaski      ? g_GLESFuncs.glColorMaski
                                                  : g_GLESFuncs.glColorMaskiEXT ? g_GLESFuncs.glColorMaskiEXT
                                                                                : g_GLESFuncs.glColorMaskiOES;
                        for (Uint i = 0; i < FBO::MAX_DRAW_BUFFERS; ++i) {
                            // colorMaskWidenDirty forces every slot: the previous push may have
                            // been the non-indexed glColorMask above (which set all of them), and
                            // the per-slot diff below only knows about the application's array.
                            if (forceFullPush || colorMaskWidenDirty || targetMasks[i] != syncedMasks[i]) {
                                const BoolVec4 m = driverMask(i);
                                colorMaskiFn(i, ToGLBoolean(m.x()), ToGLBoolean(m.y()), ToGLBoolean(m.z()),
                                             ToGLBoolean(m.w()));
                            }
                        }
                    }
                }
                g_syncedColorMaskAlphaWidenMask = appliedWidenMask;
            }

            if (tailSpanDirty) { // Polygon mode. GLES core has no glPolygonMode; use NV/ANGLE_polygon_mode when
                                 // present.
                                 // Without the extension the mode stays FILL and non-FILL requests are dropped.
                if ((forceFullPush || parameters.PolygonModeFront != g_syncedRenderStateParameters.PolygonModeFront) &&
                    g_GLESCapabilities.SupportsPolygonMode) {
                    const auto polygonModeFn =
                        g_GLESFuncs.glPolygonModeNV ? g_GLESFuncs.glPolygonModeNV : g_GLESFuncs.glPolygonModeANGLE;
                    polygonModeFn(GL_FRONT_AND_BACK, parameters.PolygonModeFront);
                }
            }

            if (tailSpanDirty) { // Clear values
                if (forceFullPush || parameters.ClearColor != g_syncedRenderStateParameters.ClearColor) {
                    const FloatVec4& clearCol = parameters.ClearColor;
                    g_GLESFuncs.glClearColor(clearCol.x(), clearCol.y(), clearCol.z(), clearCol.w());
                }
                if (forceFullPush || parameters.ClearDepth != g_syncedRenderStateParameters.ClearDepth) {
                    g_GLESFuncs.glClearDepthf(parameters.ClearDepth);
                }
                if (forceFullPush || parameters.ClearStencil != g_syncedRenderStateParameters.ClearStencil) {
                    g_GLESFuncs.glClearStencil(static_cast<GLint>(parameters.ClearStencil));
                }
                if (forceFullPush || parameters.BlendColor != g_syncedRenderStateParameters.BlendColor) {
                    const FloatVec4& blendColor = parameters.BlendColor;
                    g_GLESFuncs.glBlendColor(blendColor.x(), blendColor.y(), blendColor.z(), blendColor.w());
                }
            }

            if (tailSpanDirty) { // Cull face mode
                if (forceFullPush ||
                    parameters.CullFaceModeSetting != g_syncedRenderStateParameters.CullFaceModeSetting) {
                    const CullFaceMode& cfm = parameters.CullFaceModeSetting;
                    g_GLESFuncs.glCullFace(MG_Util::ConvertCullFaceModeToGLEnum(cfm));
                }
                if (forceFullPush ||
                    parameters.FrontFaceModeSetting != g_syncedRenderStateParameters.FrontFaceModeSetting) {
                    const FrontFaceMode& ffm = parameters.FrontFaceModeSetting;
                    g_GLESFuncs.glFrontFace(MG_Util::ConvertFrontFaceModeToGLEnum(ffm));
                }
            }

            if (tailSpanDirty) { // Scissor box. Resolved and shadowed like the viewport above, and
                                 // for the same reason: what has to reach the driver is NOT simply the parameter
                                 // field. RenderStateParameters::ScissorBoxes starts all-zero, which means "the
                                 // application has never called glScissor" - it is not a GL scissor box. GL's
                                 // initial box is the whole window, which the frontend has no way to spell before a
                                 // surface exists. The pre-resync code got away with pushing the field verbatim only
                                 // by accident: the shadow held the same default, the field never compared unequal,
                                 // and the ES context kept its own correct default. Under the forced full push that
                                 // accident is gone, glScissor(0,0,0,0) shrinks the scissor to an EMPTY rectangle,
                                 // and everything drawn with GL_SCISSOR_TEST enabled before the app's first
                                 // glScissor is clipped away - Minecraft 26.2 keeps only its unscissored sky and
                                 // hand and loses the terrain and the whole GUI.
                                 //
                                 // The condition is the WRITTEN FLAG, not the extent. An empty rectangle is a
                                 // perfectly legal thing to ask for - glScissor(0,0,0,0) means "the scissor test
                                 // rejects every fragment" - so testing `width <= 0 || height <= 0` substituted the
                                 // whole surface for a deliberately empty box and inverted the request into "accept
                                 // every fragment", no matter how many times the application had already called
                                 // glScissor. KHR-GL43.viewport_array.scissor_zero_dimension is exactly that: all 16
                                 // boxes zero-sized with the test enabled, requiring the draw to be clipped away
                                 // entirely. Reading the flag preserves the Minecraft protection bit-for-bit - before
                                 // the first glScissor the bit is clear and the surface size is still substituted -
                                 // while an explicit empty box now reaches the driver verbatim. Negative extents
                                 // cannot arrive here at all: all three entry points reject them with
                                 // GL_INVALID_VALUE before storing (GL_RenderState.cpp's ValidateNonNegativeExtent).
                IntVec4 backendScissorBox = parameters.ScissorBoxes[0];
                if ((parameters.ScissorBoxWrittenMask & 1u) == 0) {
                    Int surfaceWidth = 0;
                    Int surfaceHeight = 0;
                    if (QueryCurrentSurfaceSize(surfaceWidth, surfaceHeight)) {
                        backendScissorBox = IntVec4(0, 0, surfaceWidth, surfaceHeight);
                    }
                }
                // Compared against what was actually PUSHED, not against the parameter field, so
                // the resolved value and the diff can never disagree.
                if (backendScissorBox != g_syncedBackendScissorBox) {
                    g_GLESFuncs.glScissor(backendScissorBox.x(), backendScissorBox.y(), backendScissorBox.z(),
                                          backendScissorBox.w());
                    g_syncedBackendScissorBox = backendScissorBox;
                }
            }

            if (tailSpanDirty) { // Logic op (first field of the tail span)
                                 // glLogicOp is GLES 1.x / EXT only - eglGetProcAddress returns null for it on a
                                 // plain ES 3.x driver. Before the forced resync it was reached only when an app
                                 // actually set a logic op; now every MakeCurrent would call it, so the null check
                                 // is mandatory rather than defensive.
                if (g_GLESFuncs.glLogicOp &&
                    (forceFullPush || parameters.LogicOp != g_syncedRenderStateParameters.LogicOp)) {
                    g_GLESFuncs.glLogicOp(MG_Util::ConvertLogicOperationToGLEnum(parameters.LogicOp));
                }
            }

            if (headSpanDirty) { // Polygon offset (head-span scalars, like line width / point size below)
                if (forceFullPush ||
                    parameters.PolygonOffsetFactor != g_syncedRenderStateParameters.PolygonOffsetFactor ||
                    parameters.PolygonOffsetUnits != g_syncedRenderStateParameters.PolygonOffsetUnits ||
                    parameters.PolygonOffsetClamp != g_syncedRenderStateParameters.PolygonOffsetClamp) {
                    // glPolygonOffset IS glPolygonOffsetClampEXT(factor, units, 0), so where the
                    // driver has the clamp entry point it carries all three values; without it the
                    // clamp cannot be expressed and the offset goes through unclamped.
                    if (g_GLESCapabilities.SupportsPolygonOffsetClamp) {
                        g_GLESFuncs.glPolygonOffsetClampEXT(parameters.PolygonOffsetFactor,
                                                            parameters.PolygonOffsetUnits,
                                                            parameters.PolygonOffsetClamp);
                    } else {
                        g_GLESFuncs.glPolygonOffset(parameters.PolygonOffsetFactor, parameters.PolygonOffsetUnits);
                    }
                }
            }

            if (headSpanDirty) { // Clip control. GL_ARB_clip_control is only advertised where the
                                 // driver has GL_EXT_clip_control, so without it the state can only be the default.
                if (g_GLESCapabilities.SupportsClipControl &&
                    (forceFullPush || parameters.ClipOrigin != g_syncedRenderStateParameters.ClipOrigin ||
                     parameters.ClipDepthMode != g_syncedRenderStateParameters.ClipDepthMode)) {
                    g_GLESFuncs.glClipControlEXT(parameters.ClipOrigin, parameters.ClipDepthMode);
                }
            }

            if (headSpanDirty) { // Line width
                if (forceFullPush || parameters.LineWidth != g_syncedRenderStateParameters.LineWidth) {
                    g_GLESFuncs.glLineWidth(parameters.LineWidth);
                }
            }

            if (headSpanDirty) { // Point size (GLES 1.x only - ES 2+ sets it from gl_PointSize,
                                 // so the entry point is absent on most drivers; see the glLogicOp note above)
                if (g_GLESFuncs.glPointSize &&
                    (forceFullPush || parameters.PointSize != g_syncedRenderStateParameters.PointSize)) {
                    g_GLESFuncs.glPointSize(parameters.PointSize);
                }
            }

            if (tailSpanDirty) { // Sample coverage
                if (forceFullPush ||
                    parameters.SampleCoverageValue != g_syncedRenderStateParameters.SampleCoverageValue ||
                    parameters.SampleCoverageInvert != g_syncedRenderStateParameters.SampleCoverageInvert) {
                    g_GLESFuncs.glSampleCoverage(parameters.SampleCoverageValue,
                                                 ToGLBoolean(parameters.SampleCoverageInvert));
                }
            }

            if (tailSpanDirty) { // Sample mask
                if (g_GLESFuncs.glSampleMaski &&
                    (forceFullPush || parameters.SampleMaskValue != g_syncedRenderStateParameters.SampleMaskValue)) {
                    g_GLESFuncs.glSampleMaski(0, parameters.SampleMaskValue);
                }
            }

            if (tailSpanDirty) { // Sample shading (ARB_sample_shading; ES 3.2 core)
                // Both halves are gated on the same entry point rather than on a version check:
                // GL_SAMPLE_SHADING and glMinSampleShading arrived together (ES 3.2 core /
                // OES_sample_shading), so a null pointer means glEnable(GL_SAMPLE_SHADING) would
                // only push an INVALID_ENUM into the driver's queue. This is NOT part of the
                // SYNC_CAPABILITY block above for exactly that reason - that macro has nowhere to
                // put a guard.
                if (g_GLESFuncs.glMinSampleShading) {
                    if (forceFullPush ||
                        parameters.SampleShadingEnabled != g_syncedRenderStateParameters.SampleShadingEnabled) {
                        if (parameters.SampleShadingEnabled) {
                            g_GLESFuncs.glEnable(GL_SAMPLE_SHADING);
                        } else {
                            g_GLESFuncs.glDisable(GL_SAMPLE_SHADING);
                        }
                    }
                    if (forceFullPush ||
                        parameters.MinSampleShadingValue != g_syncedRenderStateParameters.MinSampleShadingValue) {
                        g_GLESFuncs.glMinSampleShading(parameters.MinSampleShadingValue);
                    }
                }
            }

            if (tailSpanDirty && g_GLESCapabilities.SupportsFragmentShadingRate) { // GL_EXT_fragment_shading_rate
                // The frontend stores the packed rate and op indices; the driver takes the enums.
                // Only forwarded where the driver has the extension, which is also the only place
                // the frontend advertised it - so a non-default value cannot exist anywhere else.
                if (forceFullPush || parameters.ShadingRate != g_syncedRenderStateParameters.ShadingRate) {
                    const GLenum rate = MGUnpackShadingRate(parameters.ShadingRate);
                    g_GLESFuncs.glShadingRateEXT(rate != GL_NONE ? rate : GL_SHADING_RATE_1X1_PIXELS_EXT);
                }
                if (forceFullPush ||
                    parameters.ShadingRateCombinerOp0 != g_syncedRenderStateParameters.ShadingRateCombinerOp0 ||
                    parameters.ShadingRateCombinerOp1 != g_syncedRenderStateParameters.ShadingRateCombinerOp1) {
                    g_GLESFuncs.glShadingRateCombinerOpsEXT(
                        MGShadingRateCombinerOpEnum(parameters.ShadingRateCombinerOp0),
                        MGShadingRateCombinerOpEnum(parameters.ShadingRateCombinerOp1));
                }
            }

            g_syncedRenderStateVersion = currentRenderStateVersion;
            // Byte copy, not member copy: it also clones the frontend struct's padding bytes,
            // which is what lets the span memcmps above answer "unchanged" exactly instead of
            // tripping on indeterminate padding every draw. Only the dirty spans need copying -
            // a clean span's bytes are already identical by the very memcmp that skipped it.
            auto* syncedBytesMut = reinterpret_cast<unsigned char*>(&g_syncedRenderStateParameters);
            if (headSpanDirty) {
                std::memcpy(syncedBytesMut, currentBytes, kBlendSpanBegin);
            }
            if (blendSpanDirty) {
                std::memcpy(syncedBytesMut + kBlendSpanBegin, currentBytes + kBlendSpanBegin,
                            kBlendSpanEnd - kBlendSpanBegin);
                // ...except for a draw buffer whose dual-source blend was DECLINED, where the
                // frontend block is precisely what did NOT reach the driver. The shadow has to hold
                // what was pushed or the next diff compares against state the ES context never got:
                // going from a SRC1 factor to an ordinary one leaves Enabled equal on both sides,
                // the enable block finds nothing to do, and blending stays off from the decline.
                // The span stays permanently "dirty" against the frontend as a result, which costs
                // one memcmp plus this block per render-state VERSION change - the top-of-function
                // version early-out still skips repeat draws entirely.
                for (Uint i = 0; i < MG_State::GLState::FramebufferObject::MAX_DRAW_BUFFERS; ++i) {
                    if ((dualSourceDeclinedMask & (1u << i)) == 0) continue;
                    g_syncedRenderStateParameters.BlendStates[i] = g_dualSourceDeclinedBlendStates[i];
                }
            }
            if (tailSpanDirty) {
                std::memcpy(syncedBytesMut + kBlendSpanEnd, currentBytes + kBlendSpanEnd,
                            sizeof(RenderStateParameters) - kBlendSpanEnd);
            }
            g_hasSyncedRenderState = true;
        }
    } // namespace RenderStateImpl

    namespace PrgramImpl {

        static void ResolveFragColorBroadcastCount() {
            const auto* draw = FramebufferImpl::BoundFramebuffer(FramebufferTarget::Draw);
            static Uint64 lifetime = 0;
            static Uint64 version = 0;
            static Uint count = 1;
            if (!draw) {
                g_fragColorBroadcastCount = 1;
                return;
            }
            if (lifetime != draw->GetLifetimeId() || version != draw->GetObjectVersion()) {
                const auto& buffers = draw->GetDrawBuffers();
                count = 1;
                for (Uint i = 0; i < buffers.size(); ++i) {
                    if (buffers[i] != FramebufferAttachmentType::None) count = i + 1;
                }
                lifetime = draw->GetLifetimeId();
                version = draw->GetObjectVersion();
            }
            g_fragColorBroadcastCount = count;
        }

        BackendProgramObjectImpl* SyncCurrentProgram(MG_State::GLState::ProgramObject* program, Bool forDraw,
                                                     const IntegerAttributePlan* plan) {
#ifdef TRACY_ENABLE
            ZoneScopedC(TRACY_ZONECOLOR_BACKEND);
#endif
            DirectGLESHotTls().currentDrawProgram = nullptr;
            if (!program || !program->GetLinkStatus() || !program->GetSpirvStatus()) {
                g_GLESFuncs.glUseProgram(0);
                g_lastUsedBackendProgramId = 0;
                return nullptr;
            }
            if (forDraw) ResolveFragColorBroadcastCount();

            auto* twin = EnsureProgramTwin(*program);
            if (plan && plan->NeedsSeeds()) twin->NarrowIntegerSeeds().wanted = true;
            if (!twin->GetBackendProgramId() || twin->GetSyncedLinkVersion() != program->GetLinkVersion() ||
                twin->NarrowIntegerSeeds().Stale() ||
                twin->GetSyncedImageUnitVersion() != program->GetImageUnitVersion() ||
                twin->GetSnormFallbackClampOutputMask() != g_snormFallbackClampOutputMask ||
                twin->GetUnormFallbackClampOutputMask() != g_unormFallbackClampOutputMask ||
                twin->GetFragColorBroadcastCount() != g_fragColorBroadcastCount ||
                twin->GetSyncedStorageBindingVersion() != program->GetStorageBlockBindingVersion() ||
                !twin->ImageUnitFormatsStillMatch() ||
                (twin->GetPassthroughTessControlPatchVertices() >= 0 &&
                 (twin->GetPassthroughTessControlPatchVertices() !=
                      static_cast<Int>(MG_State::pGLContext->GetPatchVertices()) ||
                  !BitwiseEqual(twin->GetPassthroughTessControlOuterLevel(),
                                MG_State::pGLContext->GetPatchDefaultOuterLevel()) ||
                  !BitwiseEqual(twin->GetPassthroughTessControlInnerLevel(),
                                MG_State::pGLContext->GetPatchDefaultInnerLevel())))) {
                twin->Sync(*program);
            }
            DirectGLESHotTls().currentDrawProgram = twin;
            return twin;
        }
    } // namespace PrgramImpl
} // namespace MobileGL::MG_Backend::DirectGLES
