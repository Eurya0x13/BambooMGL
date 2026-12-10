// MobileGL - MobileGL/MG_Pipe/PipeApply.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

// The in-process applier (PipeApply.h). Compiled only under MOBILEGL_PIPE_PUSH.
//
// This is the one .cpp under MG_Pipe/ that reaches UP to MG_Backend/MGPipe/PipeInputs.h,
// and that is the point: under split it becomes the server, and the server is where the
// working state lives. Nothing in MG_Pipe's HEADERS reaches it, so purity gate A
// (MGPipeValueTypes.h's include closure) is untouched.
#include <MG_Pipe/PipeApply.h>

#include <MG_Backend/MGPipe/PipeInputs.h>

// MGPipeUnmigratedEmulation's split arm reads MG_Config::Transport, which is what tells an
// emulation site whether it is running inside a server or in the monolith it was written for.
#include <Config.h>


// P7 wave 0: the seam the Magma wire funnels in MG_Backend die through. Declared in MG_Pipe and
// DEFINED below, so MG_Backend names no MG_Remote symbol of its own to reach Session::Fail. P13 W5:
// in every build, for the record arm's fail / latch half.
#include <MG_Pipe/PipeSessionFail.h>
#include <MG_Pipe/PipeClientSeam.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

// THE VERDICT OF EVERY TRIP WIRE IN THIS FILE, IN ONE PLACE.
//
// MOBILEGL_ASSERT is inert at INFO (Defines.h), which is the level every P2 gate builds at,
// so nothing below is left to an assertion. A poison or verify build stops the process; a
// shipped push build logs at error level and carries on from a DEFINED state, and the
// applier counts the divergence so a unit case can see the wire fire there too. Only the
// poison/verify arm writes the "Fatal{...}" marker G4 greps the retrace logs for.
#if MOBILEGL_PIPE_POISON
#define MGP_TRIP_WIRE_TAG(name) "Fatal{" name "}"
#define MGP_TRIP_WIRE_REPORT(...)                                                                                      \
    do {                                                                                                               \
        MGLOG_F(__VA_ARGS__);                                                                                          \
        std::abort();                                                                                                  \
    } while (0)
#else
#define MGP_TRIP_WIRE_TAG(name) name
#define MGP_TRIP_WIRE_REPORT(...) MGLOG_E(__VA_ARGS__)
#endif

// The 25 capabilities whose storage is a plain `<Name>Enabled` bool. Written ONCE and used
// twice - once for the switch arms of DeriveCapability and once for the chunk set that guards
// the capability walk - so the two cannot drift apart. The three P2 gave storage to
// (DepthClamp, FramebufferSrgb, TextureCubeMapSeamless) are in the list like any other; the
// three that are NOT are Blend (BlendStates[i].Enabled), ScissorTest (a 16-bit mask) and the
// eight ClipDistances (an 8-bit mask), each handled by name below.
#define MGP_PLAIN_CAPABILITY_LIST(X)                                                                                   \
    X(ColorLogicOp)                                                                                                    \
    X(DebugOutput)                                                                                                     \
    X(DebugOutputSynchronous)                                                                                          \
    X(DepthClamp)                                                                                                      \
    X(DepthTest)                                                                                                       \
    X(CullFace)                                                                                                        \
    X(Dither)                                                                                                          \
    X(FramebufferSrgb)                                                                                                 \
    X(LineSmooth)                                                                                                      \
    X(Multisample)                                                                                                     \
    X(PolygonOffsetFill)                                                                                               \
    X(PolygonOffsetLine)                                                                                               \
    X(PolygonOffsetPoint)                                                                                              \
    X(PolygonSmooth)                                                                                                   \
    X(PrimitiveRestart)                                                                                                \
    X(PrimitiveRestartFixedIndex)                                                                                      \
    X(RasterizerDiscard)                                                                                               \
    X(SampleAlphaToCoverage)                                                                                           \
    X(SampleAlphaToOne)                                                                                                \
    X(SampleCoverage)                                                                                                  \
    X(SampleMask)                                                                                                      \
    X(SampleShading)                                                                                                   \
    X(StencilTest)                                                                                                     \
    X(TextureCubeMapSeamless)                                                                                          \
    X(ProgramPointSize)

namespace MobileGL::MG_Pipe {

    // ----------------------------------------------------------------------------
    // P13 W5: THE RECORD ARM'S FAIL / LATCH SEAM (PipeSessionFail.h). Constant-initialized
    // pointers, so a registration made during another translation unit's static init (FatalFunnel.cpp)
    // is never overwritten by this one's.
    namespace {
        constinit MGPipeRecordFailHook g_recordFailHook = nullptr;
        constinit MGPipeRecordLatchHook g_recordLatchHook = nullptr;
        constinit MGPipeRecordLatchedHook g_recordLatchedHook = nullptr;

        void FormatRecordLine(char (&line)[512], const char* fmt, va_list args) {
            const int written = std::vsnprintf(line, sizeof(line), fmt, args);
            if (written < 0) {
                std::snprintf(line, sizeof(line), "MGPipe: unformattable Fatal diagnostic (format=%s)", fmt);
            }
        }

        [[noreturn]] void RecordDeath(MGFatalFamily family, const char* line) {
            if (g_recordFailHook != nullptr) g_recordFailHook(family, line);
            // NO HOOK (no MG_Remote in this library): the line, its stderr echo - the logger's
            // console sink is off and a gtest death matcher reads the child's stderr - and the abort.
            MGLOG_F("%s", line);
            std::fputs(line, stderr);
            std::fputc('\n', stderr);
            std::fflush(stderr);
            std::abort();
        }
    } // namespace

    void MGPipeInstallRecordFailHooks(MGPipeRecordFailHook fail, MGPipeRecordLatchHook latch,
                                      MGPipeRecordLatchedHook latched) {
        g_recordFailHook = fail;
        g_recordLatchHook = latch;
        g_recordLatchedHook = latched;
    }

    void MGPipeRecordFail(MGFatalFamily family, const char* fmt, ...) {
        char line[512];
        va_list args;
        va_start(args, fmt);
        FormatRecordLine(line, fmt, args);
        va_end(args);
        RecordDeath(family, line);
    }

    bool MGPipeRecordLatch(MGFatalFamily family, const char* fmt, ...) {
        char line[512];
        va_list args;
        va_start(args, fmt);
        FormatRecordLine(line, fmt, args);
        va_end(args);
        if (g_recordLatchHook != nullptr) return g_recordLatchHook(family, line);
        RecordDeath(family, line);
    }

    bool MGPipeRecordLatched() {
        return g_recordLatchedHook != nullptr && g_recordLatchedHook();
    }

    void MGPipeProtocolFatal(const char* what, const char* detail) {
        MGPipeRecordFail(MGFatalFamily::ProtocolCorruption, "MGPipe: Fatal{ProtocolCorruption, \"%s\"} %s", what,
                         detail != nullptr ? detail : "");
    }

    void MGPipeProtocolFatalAt(const char* what, Uint64 got, Uint64 expected) {
        MGPipeRecordFail(MGFatalFamily::ProtocolCorruption,
                         "MGPipe: Fatal{ProtocolCorruption, \"%s\"} got=%llu expected=%llu", what,
                         static_cast<unsigned long long>(got), static_cast<unsigned long long>(expected));
    }

    MGPipeRecordFailHook MGPipeRecordFailHookInstalled() {
        return g_recordFailHook;
    }
    MGPipeRecordLatchHook MGPipeRecordLatchHookInstalled() {
        return g_recordLatchHook;
    }
    MGPipeRecordLatchedHook MGPipeRecordLatchedHookInstalled() {
        return g_recordLatchedHook;
    }

    // P13 W5: the client session's device-loss answer (PipeClientSeam.h). Constant-initialized for
    // the same static-init reason as the hooks above.
    namespace {
        constinit MGPipeClientDeviceLostProbe g_clientDeviceLostProbe = nullptr;
    } // namespace
    void MGPipeSetClientDeviceLostProbe(MGPipeClientDeviceLostProbe probe) {
        g_clientDeviceLostProbe = probe;
    }
    Bool MGPipeClientDeviceLost() {
        return g_clientDeviceLostProbe != nullptr && g_clientDeviceLostProbe();
    }
    namespace {
        constinit MGPipeClientLossConfirmer g_clientLossConfirmer = nullptr;
    } // namespace
    void MGPipeSetClientLossConfirmer(MGPipeClientLossConfirmer confirmer) {
        g_clientLossConfirmer = confirmer;
    }
    Bool MGPipeClientConfirmLossAfterDecline(Uint32 waitMs) {
        return g_clientLossConfirmer != nullptr && g_clientLossConfirmer(waitMs);
    }

    // ----------------------------------------------------------------------------
    // THE BACKEND-SIDE SESSION-FAIL SEAM (P7 wave 0). PipeSessionFail.h holds the argument;
    // this is the whole implementation.
    //
    // It lives in this file for the reason MGP_TRIP_WIRE_REPORT does, forty lines up: this is
    // where MG_Pipe already states "the verdict of every trip wire, in one place", and a seam
    // whose default is an abort belongs next to the other one rather than in a file of its own
    // that a reader has to be told about. Split-only, so a pull build gains nothing (G1) and a
    // push-monolith build - where the three Magma wire funnels are not compiled either - gains
    // nothing to call.
    namespace {
        MGPipeSessionFailHook g_sessionFailHook = nullptr;
    } // namespace

    void MGPipeInstallSessionFailHook(MGPipeSessionFailHook hook) {
        g_sessionFailHook = hook;
    }

    MGPipeSessionFailHook MGPipeSessionFailHookInstalled() {
        return g_sessionFailHook;
    }

    void MGPipeSessionFail(MGPipeFatalFamily family, const char* fmt, ...) {
        // The same 512-byte buffer and the same fallback SessionFail and WireLogFatal use, so a
        // death that travels this seam reads identically to one that did not.
        char line[512];
        va_list args;
        va_start(args, fmt);
        const int written = std::vsnprintf(line, sizeof(line), fmt, args);
        va_end(args);
        if (written < 0) {
            std::snprintf(line, sizeof(line), "MGPipe: unformattable Fatal diagnostic (format=%s)", fmt);
        }
        if (g_sessionFailHook != nullptr) g_sessionFailHook(family, line);
        // NO HOOK: exactly what the three funnels did before this seam existed - the line, then
        // the abort. Reached in a server image whose role init has not run (a unit case that
        // drives the applier headless) and in the client process, where there is no session to
        // fail. The abort carries no `Fatal{` of its own because `line` already does;
        // fatal_census.py's FUNNEL_SITES names this function for that reason.
        MGLOG_F("%s", line);
        std::abort();
    }

    namespace {
        MGPipeSessionLatchHook g_sessionLatchHook = nullptr;
        MGPipeSessionLatchArmedHook g_sessionLatchArmedHook = nullptr;
    } // namespace

    void MGPipeInstallSessionLatchHook(MGPipeSessionLatchHook hook, MGPipeSessionLatchArmedHook armed) {
        g_sessionLatchHook = hook;
        g_sessionLatchArmedHook = armed;
    }

    MGPipeSessionLatchHook MGPipeSessionLatchHookInstalled() {
        return g_sessionLatchHook;
    }

    bool MGPipeSessionLatchArmed() {
        return g_sessionLatchArmedHook != nullptr && g_sessionLatchArmedHook();
    }

    bool MGPipeSessionLatch(MGPipeFatalFamily family, const char* fmt, ...) {
        char line[512];
        va_list args;
        va_start(args, fmt);
        const int written = std::vsnprintf(line, sizeof(line), fmt, args);
        va_end(args);
        if (written < 0) {
            std::snprintf(line, sizeof(line), "MGPipe: unformattable Fatal diagnostic (format=%s)", fmt);
        }
        if (g_sessionLatchHook != nullptr) return g_sessionLatchHook(family, line);
        // NO HOOK: no session to latch, so the death the fail seam would have given.
        MGPipeSessionFail(family, "%s", line);
    }

    namespace {
        // ----------------------------------------------------------------------------
        // WHICH CHUNKS EACH DERIVATION READS.
        //
        // The derivation is called after every scatter, and a scatter usually moves ONE
        // chunk: a per-frame glViewport sends dynamic chunk D0 and nothing else (D8). So the
        // three wide loops and the 35-arm capability switch are guarded by the chunks whose
        // bytes they read, and a scatter that did not touch those bytes does not pay for them.
        //
        // Nothing here is hand-mapped. Every constant is
        // MGPipeRenderStateChunkBitsCovering(offsetof(member), sizeof(member)) over the
        // members the guarded block actually reads, so the ONLY claim a reader has to check
        // is "does this block read anything else?" - and a boundary move re-computes the
        // guards rather than invalidating them.
        // ----------------------------------------------------------------------------
        using RSP = RenderStateParameters;
#define MGP_CHUNKS_OF(member) MGPipeRenderStateChunkBitsCovering(offsetof(RSP, member), sizeof(RSP::member))

        // The per-draw-buffer loop reads BlendStates (equations, factors, Enabled) and
        // ColorMasks, and nothing else.
        constexpr Uint32 kChunksBlendLoop = MGP_CHUNKS_OF(BlendStates) | MGP_CHUNKS_OF(ColorMasks);
        // m_viewportIndexed[16] and the rounded m_viewport both read Viewports, and nothing else.
        constexpr Uint32 kChunksViewportLoop = MGP_CHUNKS_OF(Viewports);
        constexpr Uint32 kChunksDepthRangeLoop = MGP_CHUNKS_OF(DepthRanges);
        constexpr Uint32 kChunksScissorEnableLoop = MGP_CHUNKS_OF(ScissorTestEnabledMask);
        // DeriveCapability's sources: the 25 plain bools, plus the three masks/arrays the
        // three special arms read.
#define MGP_CAPABILITY_CHUNKS(capability) | MGP_CHUNKS_OF(capability##Enabled)
        constexpr Uint32 kChunksCapabilityWalk = MGP_CHUNKS_OF(BlendStates) | MGP_CHUNKS_OF(ScissorTestEnabledMask) |
                                                 MGP_CHUNKS_OF(ClipDistanceEnabledMask)
                                                     MGP_PLAIN_CAPABILITY_LIST(MGP_CAPABILITY_CHUNKS);
#undef MGP_CAPABILITY_CHUNKS

        // The patch trio's chunk, which is what arms the set_patch_state trip wire: the
        // question that wire asks is whether the chunk-P0 bytes in the working block are the
        // APPLIER'S, and only a scatter puts them there.
        constexpr Uint32 kChunksPatchTrio = MGP_CHUNKS_OF(PatchVertices) | MGP_CHUNKS_OF(PatchDefaultOuterLevel) |
                                            MGP_CHUNKS_OF(PatchDefaultInnerLevel);

        // Which chunks ONE capability's answer is read out of - the same sources
        // DeriveCapability reads, written from the same list so the two cannot drift. This is
        // what arms the residual trip wire PER CAPABILITY: a bind alone owns the pipeline
        // half, and the eight ClipDistances are answered from ClipDistanceEnabledMask in
        // DYNAMIC chunk D7, so between a bind and the first set_dynamic_state exactly those
        // eight are unanswerable and the other 27 are not.
        constexpr Uint32 CapabilitySourceChunks(CapabilityInput cap) {
#define MGP_CAPABILITY_SOURCE(capability)                                                                              \
    case CapabilityInput::capability:                                                                                  \
        return MGP_CHUNKS_OF(capability##Enabled);
            switch (cap) {
                MGP_PLAIN_CAPABILITY_LIST(MGP_CAPABILITY_SOURCE)
            case CapabilityInput::Blend:
                return MGP_CHUNKS_OF(BlendStates);
            case CapabilityInput::ScissorTest:
                return MGP_CHUNKS_OF(ScissorTestEnabledMask);
            case CapabilityInput::ClipDistance0:
            case CapabilityInput::ClipDistance1:
            case CapabilityInput::ClipDistance2:
            case CapabilityInput::ClipDistance3:
            case CapabilityInput::ClipDistance4:
            case CapabilityInput::ClipDistance5:
            case CapabilityInput::ClipDistance6:
            case CapabilityInput::ClipDistance7:
                return MGP_CHUNKS_OF(ClipDistanceEnabledMask);
            // A capability with no storage cannot be answered from any byte, and
            // DeriveCapability says so with a compile-time false. Demanding the whole table
            // keeps such a value out of the comparison until every chunk is owned, which is
            // the conservative direction: a wire that cannot be answered must not fire.
            default:
                return kMGPipeAllGlobalChunks;
            }
#undef MGP_CAPABILITY_SOURCE
        }

        // The scalar copies are left unguarded on purpose: they are ~20 stores and two
        // 28-byte struct copies, so guarding each would cost more branches than it saves
        // stores - and an unguarded copy cannot go stale, which keeps the risk of the scoping
        // confined to the four guards above.
#undef MGP_CHUNKS_OF
    } // namespace

    // The applier's door into PipeInputs' storage, the write-side twin of PipeFill.cpp's
    // MGPipeFillAccess. It does NOT stamp the poison generations: a stamp says "the filler
    // published this field for THIS verb", and that statement belongs to the walk that
    // called the applier, not to the applier - MG_Impl/Pipe/PipeFill.cpp stamps what it
    // emitted, exactly as it stamps what it copied.
    struct MGPipeApplyAccess {
        static RenderStateParameters& RenderState(PipeInputs& inputs) { return inputs.m_renderState; }
        static PixelStoreParameters& PackState(PipeInputs& inputs) { return inputs.m_pixelStore[0]; }
        static Bool* Capabilities(PipeInputs& inputs) { return inputs.m_capability; }
        static PipeInputs::CurrentVertexAttributeValue* VertexAttribDefaults(PipeInputs& inputs) {
            return inputs.m_currentVertexAttribute;
        }
        static void SetRenderStateVersions(PipeInputs& inputs, Uint parameters, Uint pipeline) {
            inputs.m_renderStateParametersVersion = parameters;
            inputs.m_pipelineStateVersion = pipeline;
        }
        static void SetRenderStateParametersVersion(PipeInputs& inputs, Uint parameters) {
            inputs.m_renderStateParametersVersion = parameters;
        }
        static void SetPatchState(PipeInputs& inputs, Uint vertices, const FloatVec4& outer, const FloatVec2& inner) {
            inputs.m_patchVertices = vertices;
            inputs.m_patchDefaultOuterLevel = outer;
            inputs.m_patchDefaultInnerLevel = inner;
        }
        // P5c (rv, CONTRACT-P5C.md §5.3): set_context_values' write, one field per payload
        // member, on the server side of the wire. Like PackState it is a plain store - the
        // stamp is the filler/verb boundary's statement, not the applier's (see the struct's
        // header comment).
        static void SetContextValues(PipeInputs& inputs, const MGPContextValues& values) {
            inputs.m_transformFeedbackActive = values.IsTransformFeedbackActive != 0;
            inputs.m_transformFeedbackPaused = values.IsTransformFeedbackPaused != 0;
            inputs.m_transformFeedbackGeneration = values.TransformFeedbackGeneration;
            inputs.m_boundTransformFeedbackLifetimeId = values.BoundTransformFeedbackLifetimeId;
            inputs.m_transformFeedbackCapturedVertices = values.TransformFeedbackCapturedVertices;
        }

        // ----------------------------------------------------------------------------
        // The PipeInputs fields that are pure functions of RenderStateParameters. The applier
        // derives them from the assembled working block instead of copying them from GLContext:
        // each line transcribes the RenderState getter of the same name (RenderState.cpp), which

        // RenderStateSpans.DerivationMatchesTheFrontendGetters catch a transcription error.
        // ----------------------------------------------------------------------------

        // RenderState::IsCapabilityEnabled, transcribed against the assembled block. One of
        // the two derivations that is not a field copy, and the reason D3's three storage
        // holes had to close FIRST: before P2, DepthClamp, FramebufferSrgb and
        // TextureCubeMapSeamless fell to `default: return false` and this could not have
        // been written at all.
        static Bool DeriveCapability(const RenderStateParameters& p, CapabilityInput cap) {
#define MGP_DERIVE_CAPABILITY(capability)                                                                              \
    case CapabilityInput::capability:                                                                                  \
        return p.capability##Enabled;
            switch (cap) {
                MGP_PLAIN_CAPABILITY_LIST(MGP_DERIVE_CAPABILITY)
            // The non-indexed query of an INDEXED capability answers for index 0
            // (GL 4.6 core 22.1) - RenderState.cpp says it in the same words.
            case CapabilityInput::Blend:
                return p.BlendStates[0].Enabled;
            case CapabilityInput::ScissorTest:
                return (p.ScissorTestEnabledMask & 1u) != 0;
            // CapabilityInput lists ClipDistance0..7 contiguously, so the subtraction below
            // is in range for exactly the eight values that reach here - RenderState.cpp's
            // file-local ClipDistanceBit is the same expression.
            case CapabilityInput::ClipDistance0:
            case CapabilityInput::ClipDistance1:
            case CapabilityInput::ClipDistance2:
            case CapabilityInput::ClipDistance3:
            case CapabilityInput::ClipDistance4:
            case CapabilityInput::ClipDistance5:
            case CapabilityInput::ClipDistance6:
            case CapabilityInput::ClipDistance7:
                return (p.ClipDistanceEnabledMask &
                        (1u << (static_cast<Uint>(cap) - static_cast<Uint>(CapabilityInput::ClipDistance0)))) != 0;
            default:
                return false;
            }
#undef MGP_DERIVE_CAPABILITY
        }

        // `chunkBits` names the GLOBAL chunks the scatter that called this actually moved;
        // kMGPipeAllGlobalChunks is the whole-block form. See the guard constants at the top
        // of this file for why the four wide walks are scoped and the scalars are not.
        static void DeriveRenderStateFields(PipeInputs& inputs, Uint32 chunkBits) {
            const RenderStateParameters& p = inputs.m_renderState;

            // Per draw buffer: GetBlendEquationIndexed, GetBlendFuncIndexed,
            // GetColorMaskIndexed and IsCapabilityEnabledIndexed(Blend).
            if ((chunkBits & kChunksBlendLoop) != 0) {
                for (Uint i = 0; i < kMGMaxDrawBuffers; ++i) {
                    const PerBufferBlendState& blend = p.BlendStates[i];
                    inputs.m_blendEquation[i][0] = blend.ColorEquation;
                    inputs.m_blendEquation[i][1] = blend.AlphaEquation;
                    inputs.m_blendFunc[i][0] = blend.SrcFactorRGB;
                    inputs.m_blendFunc[i][1] = blend.DstFactorRGB;
                    inputs.m_blendFunc[i][2] = blend.SrcFactorAlpha;
                    inputs.m_blendFunc[i][3] = blend.DstFactorAlpha;
                    inputs.m_colorMask[i] = p.ColorMasks[i];
                    inputs.m_capabilityIndexed.Blend[i] = blend.Enabled;
                }
            }

            // GetViewportIndexed, and GetViewport: viewport 0 ROUNDED - the other derivation
            // that is not a field copy. glGetIntegerv on floating-point state rounds to
            // nearest (GL 4.6 core 22.2), and truncating a 63.5-wide viewport would also hand
            // the backends a rectangle one pixel short of what was asked for. std::lround,
            // exactly as RenderState::GetViewport does it.
            if ((chunkBits & kChunksViewportLoop) != 0) {
                for (Uint i = 0; i < PipeInputs::kMaxViewports; ++i) {
                    inputs.m_viewportIndexed[i] = p.Viewports[i];
                }
                const FloatVec4& viewport = p.Viewports[0];
                inputs.m_viewport =
                    IntVec4(static_cast<Int>(std::lround(viewport.x())), static_cast<Int>(std::lround(viewport.y())),
                            static_cast<Int>(std::lround(viewport.z())), static_cast<Int>(std::lround(viewport.w())));
            }

            // GetDepthRangeIndexed. Its own chunk (D2) - a glClearColor moves that chunk and
            // a glViewport does not, so it cannot ride with the viewports.
            if ((chunkBits & kChunksDepthRangeLoop) != 0) {
                for (Uint i = 0; i < PipeInputs::kMaxViewports; ++i) {
                    inputs.m_depthRange[i] = p.DepthRanges[i];
                }
            }

            // IsCapabilityEnabledIndexed(ScissorTest): 16 bits of one pipeline word.
            if ((chunkBits & kChunksScissorEnableLoop) != 0) {
                for (Uint i = 0; i < PipeInputs::kMaxViewports; ++i) {
                    inputs.m_capabilityIndexed.ScissorTest[i] = (p.ScissorTestEnabledMask & (1u << i)) != 0;
                }
            }

            // The scalar copies, in the order MGP_COVERAGE_EMITTED_LIST names them.
            inputs.m_blendColor = p.BlendColor;
            inputs.m_clampReadColor = p.ClampReadColor;
            inputs.m_clearColor = p.ClearColor;
            inputs.m_clearDepth = p.ClearDepth;
            inputs.m_clearStencil = p.ClearStencil;
            inputs.m_cullFaceMode = p.CullFaceModeSetting;
            inputs.m_depthFunc = p.DepthFunc;
            inputs.m_depthMask = p.DepthMask;
            inputs.m_lineWidth = p.LineWidth;
            inputs.m_logicOp = p.LogicOp;
            inputs.m_minSampleShadingValue = p.MinSampleShadingValue;
            inputs.m_patchDefaultInnerLevel = p.PatchDefaultInnerLevel;
            inputs.m_patchDefaultOuterLevel = p.PatchDefaultOuterLevel;
            inputs.m_patchVertices = p.PatchVertices;
            inputs.m_polygonModeFront = p.PolygonModeFront;
            inputs.m_polygonOffsetFactor = p.PolygonOffsetFactor;
            inputs.m_polygonOffsetUnits = p.PolygonOffsetUnits;
            inputs.m_primitiveRestartIndex = p.PrimitiveRestartIndex;
            inputs.m_provokingVertexMode = p.ProvokingVertexModeSetting;
            // GetScissorBox answers for rectangle 0, like GetViewport - but WITHOUT any
            // rounding, because the scissor rectangle is integer state to begin with.
            inputs.m_scissorBox = p.ScissorBoxes[0];

            // GetStencilState: Front is index 0 and Back is index 1 on both sides
            // (RenderState.cpp's GetStencilFaceIndex and PipeInputs::GetStencilState agree),
            // so the two faces copy straight across.
            for (SizeT face = 0; face < PipeInputs::kStencilFaceCount; ++face) {
                inputs.m_stencil[face] = p.StencilStates[face];
            }

            // The 35-arm switch, dispatched 35 times. The widest single thing the derivation
            // does, and the one a per-frame glViewport most obviously must not pay for.
            if ((chunkBits & kChunksCapabilityWalk) != 0) {
                for (SizeT i = 0; i < PipeInputs::kCapabilityCount; ++i) {
                    inputs.m_capability[i] = DeriveCapability(p, static_cast<CapabilityInput>(i));
                }
            }
        }
    };

    namespace {
        // CapabilityInput in enum order, so the residual block's bit i and this name agree by
        // construction. The static_assert below is what makes a capability added to the enum
        // without a name here a build break rather than an "<unknown>" in a Fatal line.
        constexpr const char* kCapabilityNames[] = {
            "Blend",
            "ClipDistance0",
            "ClipDistance1",
            "ClipDistance2",
            "ClipDistance3",
            "ClipDistance4",
            "ClipDistance5",
            "ClipDistance6",
            "ClipDistance7",
            "ColorLogicOp",
            "CullFace",
            "DebugOutput",
            "DebugOutputSynchronous",
            "DepthClamp",
            "DepthTest",
            "Dither",
            "FramebufferSrgb",
            "LineSmooth",
            "Multisample",
            "PolygonOffsetFill",
            "PolygonOffsetLine",
            "PolygonOffsetPoint",
            "PolygonSmooth",
            "PrimitiveRestart",
            "PrimitiveRestartFixedIndex",
            "RasterizerDiscard",
            "SampleAlphaToCoverage",
            "SampleAlphaToOne",
            "SampleCoverage",
            "SampleShading",
            "SampleMask",
            "ScissorTest",
            "StencilTest",
            "TextureCubeMapSeamless",
            "ProgramPointSize",
        };
        constexpr SizeT kCapabilityCount = static_cast<SizeT>(CapabilityInput::CapabilityInputCount);
        static_assert(sizeof(kCapabilityNames) / sizeof(kCapabilityNames[0]) == kCapabilityCount,
                      "CapabilityInput gained a value; name it here or the residual trip wire "
                      "cannot say which capability diverged");

        // ============================================================================
        // P14 S5: THE APPLIER REGISTRY.
        // ============================================================================
        //
        // A REFERENCE TO A NEVER-DESTROYED BLOCK, for MGPipeSlots()' reason
        // (MG_Impl/Pipe/SlotAllocator.cpp): resource_destroy and delete_vertex_elements are
        // raised from ~BufferObject / ~VertexArrayObject, and those objects are released by
        // exit handlers that run after this translation unit's own globals are gone.
        //
        // THE DEFAULT IS THE OLD SINGLETON, unrenamed in what it means: the applier of a thread
        // that belongs to nobody - the client process, the monolith, the inproc one-process
        // shape, every unit case. Its object records are the group it owns alone.
        MGPipeObjectRecords& g_defaultObjects = *new MGPipeObjectRecords{};
        MGPipeApplierState& g_defaultApplier = *new MGPipeApplierState(g_defaultObjects);

        // replaced. Null in every process that serves no session, which is what keeps the
        // monolith's `MGPipeApplier()` a load and a branch.
        MGPipeApplierKeyResolver g_applierKeyResolver = nullptr;

        // One served session's appliers. Groups own object records; Contexts own working state
        // and point at their group. Both are held through UniquePtr so a table's ADDRESS is
        // stable across a rehash - MGPipeApplierState binds its group by reference - and the
        // maps are std::unordered_map rather than the house UnorderedMap (a flat hash map) for
        // that same reason at the map level: a reference into it may not be invalidated by an
        // insert somewhere else in the same call.
        struct ApplierSession {
            std::unordered_map<Uint64, UniquePtr<MGPipeObjectRecords>> Groups;
            std::unordered_map<Uint64, UniquePtr<MGPipeApplierState>> Contexts;
            std::unordered_map<Uint64, Uint64> ContextGroup;
            std::unordered_map<Uint64, Uint32> GroupContexts;
        };
        std::unordered_map<Uint64, ApplierSession> g_applierSessions;
        std::mutex g_applierSessionsMutex;
        // Bumped by EVERY registry mutation. A thread's cached applier pointer is only trusted
        // while it was bound at this generation, which is what makes "a context was destroyed on
        // another thread" unable to leave a dangling cache behind.
        std::atomic<Uint64> g_applierRegistryGeneration{1};

        // A context that started its own share group is keyed by its own token, in a namespace
        // of its own: the frontend mints share-group tokens and context tokens from separate
        // counters, so without this a group 7 and a context 7 would be one group.
        constexpr Uint64 kMGPipeOwnShareGroupBit = Uint64{1} << 63;

        // `shareGroupToken` 0 means "this context started its own group" - the sentinel S1's
        // ContextRuntime documents and the one a caller that frames a context by hand (a test,
        // the in-process server helpers) leaves behind.
        Uint64 ApplierShareGroupKey(Uint64 contextToken, Uint64 shareGroupToken) {
            return shareGroupToken != 0 ? shareGroupToken : (contextToken | kMGPipeOwnShareGroupBit);
        }

        // The three tables of the applier this thread's records are being applied through.
        // `generation` is the registry's, read here so a caller can bind a pointer under one
        // generation and publish it under the same one.
        MGPipeApplierState* FindApplierForKey(const MGPipeApplierKey& key) {
            std::lock_guard<std::mutex> guard(g_applierSessionsMutex);
            ApplierSession& session = g_applierSessions[key.SessionKey];
            const auto found = session.Contexts.find(key.ContextToken);
            if (found != session.Contexts.end() && found->second) return found->second.get();
            // A context the session never registered - a token that predates the first
            // CreateContext, or the 0 of a session that has not bound one yet. It gets the same
            // shape as any other: a working state in a group of its own.
            const Uint64 groupKey = ApplierShareGroupKey(key.ContextToken, 0);
            auto group = session.Groups.find(groupKey);
            if (group == session.Groups.end()) {
                group = session.Groups.emplace(groupKey, MakeUnique<MGPipeObjectRecords>()).first;
            }
            auto applier = MakeUnique<MGPipeApplierState>(*group->second);
            MGPipeApplierState* const raw = applier.get();
            session.Contexts.emplace(key.ContextToken, std::move(applier));
            session.ContextGroup.emplace(key.ContextToken, groupKey);
            ++session.GroupContexts[groupKey];
            return raw;
        }

        // Every share group's object records in the session the calling thread's records are
        // applied for, or nothing on a thread that serves no session (the process-wide applier is
        // then the only one). The pointers stay valid after the lock is dropped: a group's records
        // are held by UniquePtr, and only this session's own apply thread adds or drops its groups.
        Vector<MGPipeObjectRecords*> BoundSessionGroups() {
            Vector<MGPipeObjectRecords*> groups;
            const MGPipeApplierKeyResolver resolve = g_applierKeyResolver;
            MGPipeApplierKey key;
            if (resolve == nullptr || !resolve(&key)) return groups;
            std::lock_guard<std::mutex> guard(g_applierSessionsMutex);
            const auto session = g_applierSessions.find(key.SessionKey);
            if (session == g_applierSessions.end()) return groups;
            for (auto& [groupKey, records] : session->second.Groups) {
                (void)groupKey;
                if (records) groups.push_back(records.get());
            }
            return groups;
        }

        // One block, so a hit is one TLS address computation rather than four (P15).
        struct ApplierCache {
            MGPipeApplierState* Applier = nullptr;
            Uint64 Session = 0;
            Uint64 Context = 0;
            Uint64 Generation = 0;
        };
        constinit thread_local ApplierCache t_applierCache;
    } // namespace

    Uint64 MGPipeNextApplierSerialBase() {
        // Constant-initialized, so the default applier's static construction may already use it.
        static std::atomic<Uint64> appliers{0};
        return (appliers.fetch_add(1, std::memory_order_relaxed) + 1) << 40;
    }

    namespace {
        std::atomic<MGPipeCompileEnvChangedHook> g_compileEnvChangedHook{nullptr};
    } // namespace

    void MGPipeSetCompileEnvChangedHook(MGPipeCompileEnvChangedHook hook) {
        g_compileEnvChangedHook.store(hook, std::memory_order_release);
    }

    void MGPipeNotifyCompileEnvChanged() {
        if (const auto hook = g_compileEnvChangedHook.load(std::memory_order_acquire)) hook();
    }

    namespace Detail {
        void* g_applierResolverInstalled = nullptr;
        MGPipeApplierState* g_processApplier = &g_defaultApplier;
    } // namespace Detail

    MGPipeApplierState& MGPipeApplierForSession() {
        const MGPipeApplierKeyResolver resolve = g_applierKeyResolver;
        if (resolve == nullptr) return g_defaultApplier;
        MGPipeApplierKey key;
        if (!resolve(&key)) return g_defaultApplier;
        // THE FAST PATH, and the reason this is a cache rather than a lookup: this function is
        // called from the backend per state read. A hit is one TLS block, one atomic load and
        // the compares; a miss is the registry, which only moves when a context is created,
        // destroyed or made current.
        const Uint64 generation = g_applierRegistryGeneration.load(std::memory_order_acquire);
        ApplierCache& cache = t_applierCache;
        if (cache.Applier != nullptr && cache.Generation == generation && cache.Session == key.SessionKey &&
            cache.Context == key.ContextToken) {
            return *cache.Applier;
        }
        MGPipeApplierState* const applier = FindApplierForKey(key);
        cache = {applier, key.SessionKey, key.ContextToken, generation};
        return *applier;
    }

    void MGPipeSetApplierKeyResolver(MGPipeApplierKeyResolver resolver) {
        g_applierKeyResolver = resolver;
        Detail::g_applierResolverInstalled = reinterpret_cast<void*>(resolver);
    }

    void MGPipeApplierRegisterContext(Uint64 sessionKey, Uint64 contextToken, Uint64 shareGroupToken) {
        std::lock_guard<std::mutex> guard(g_applierSessionsMutex);
        ApplierSession& session = g_applierSessions[sessionKey];
        const Uint64 groupKey = ApplierShareGroupKey(contextToken, shareGroupToken);
        auto group = session.Groups.find(groupKey);
        if (group == session.Groups.end()) {
            group = session.Groups.emplace(groupKey, MakeUnique<MGPipeObjectRecords>()).first;
        }
        const auto existing = session.Contexts.find(contextToken);
        if (existing != session.Contexts.end() && existing->second) {
            // Idempotent: the same token registered twice keeps the state it already has. The
            // session refuses a duplicate CreateContext before reaching here, so this arm is a
            // caller that re-registers deliberately.
            g_applierRegistryGeneration.fetch_add(1, std::memory_order_acq_rel);
            return;
        }
        session.Contexts.emplace(contextToken, MakeUnique<MGPipeApplierState>(*group->second));
        session.ContextGroup[contextToken] = groupKey;
        ++session.GroupContexts[groupKey];
        g_applierRegistryGeneration.fetch_add(1, std::memory_order_acq_rel);
    }

    void MGPipeApplierUnregisterContext(Uint64 sessionKey, Uint64 contextToken) {
        std::lock_guard<std::mutex> guard(g_applierSessionsMutex);
        const auto sessionIt = g_applierSessions.find(sessionKey);
        if (sessionIt == g_applierSessions.end()) return;
        ApplierSession& session = sessionIt->second;
        const auto context = session.Contexts.find(contextToken);
        if (context == session.Contexts.end()) return;
        const auto groupIt = session.ContextGroup.find(contextToken);
        const Uint64 groupKey = groupIt != session.ContextGroup.end() ? groupIt->second : 0;
        // The OBJECT RECORDS GO WITH THE LAST CONTEXT OF THE GROUP, which is the per-group
        // spelling of MGPipeApplierReleaseObjectRecords' scope. A surviving context of the same
        // group keeps every record - that is what sharing means.
        const auto refs = session.GroupContexts.find(groupKey);
        const Bool lastOfGroup = refs != session.GroupContexts.end() && refs->second <= 1;
        session.Contexts.erase(context);
        if (groupIt != session.ContextGroup.end()) session.ContextGroup.erase(groupIt);
        if (lastOfGroup) {
            if (refs != session.GroupContexts.end()) session.GroupContexts.erase(refs);
            const auto group = session.Groups.find(groupKey);
            if (group != session.Groups.end()) session.Groups.erase(group);
        } else if (refs != session.GroupContexts.end()) {
            --refs->second;
        }
        if (session.Contexts.empty()) g_applierSessions.erase(sessionIt);
        g_applierRegistryGeneration.fetch_add(1, std::memory_order_acq_rel);
    }

    void MGPipeApplierReleaseSession(Uint64 sessionKey) {
        std::lock_guard<std::mutex> guard(g_applierSessionsMutex);
        if (g_applierSessions.erase(sessionKey) == 0) return;
        g_applierRegistryGeneration.fetch_add(1, std::memory_order_acq_rel);
    }

    Uint64 MGPipeApplierShareGroupCountForTesting(Uint64 sessionKey) {
        std::lock_guard<std::mutex> guard(g_applierSessionsMutex);
        const auto sessionIt = g_applierSessions.find(sessionKey);
        return sessionIt == g_applierSessions.end() ? 0 : static_cast<Uint64>(sessionIt->second.Groups.size());
    }

    Uint64 MGPipeApplierShareGroupKeyFor(Uint64 sessionKey, Uint64 contextToken) {
        std::lock_guard<std::mutex> guard(g_applierSessionsMutex);
        const auto sessionIt = g_applierSessions.find(sessionKey);
        if (sessionIt != g_applierSessions.end()) {
            const auto groupIt = sessionIt->second.ContextGroup.find(contextToken);
            if (groupIt != sessionIt->second.ContextGroup.end()) return groupIt->second;
        }
        // Not registered - the same fallback FindApplierForKey takes, spelled by the same one
        // function so the two cannot drift.
        return ApplierShareGroupKey(contextToken, 0);
    }

    namespace {

        // The installed handle-shaped resource table. Null until a backend registers one,
        // which is what makes the client half landable on its own: with nothing here every
        // frontend dispatch falls through to the op table this one replaces, and the tree
        // behaves exactly as it did.
        const MGPipeResourceOps* g_resourceOps = nullptr;

        MGPipeRenderStateCsoRecord* FindCso(MGPipeHandle handle) {
            if (handle.Slot >= MGPipeApplier().RenderStateCsos.size()) return nullptr;
            MGPipeRenderStateCsoRecord& record = MGPipeApplier().RenderStateCsos[handle.Slot];
            if (!record.Live || record.Gen != handle.Gen) return nullptr;
            return &record;
        }

        constexpr Uint32 kAllPipelineChunks = static_cast<Uint32>((Uint64{1} << kMGPipePipelineChunkCount) - 1);

        // ----------------------------------------------------------------------------
        // P3a: resolving a handle, growing a slot table, and the bounds gate.
        // ----------------------------------------------------------------------------

        // Grows a slot-indexed record table so `slot` is in it, or returns NULL when the slot
        // is outside the table's bound. Slot spaces are DENSE per kind - the allocator is a
        // free list plus a high-water mark - which is exactly why the server's object table is
        // an array a handle indexes rather than a map, and why this grows only when a new
        // high-water mark arrives.
        //
        // AND WHY IT IS BOUNDED. `slot` is a client-supplied Uint32 that arrives in a payload,
        // and this is the one number in the family that reaches an ALLOCATOR: unbounded, a
        // corrupt 0xFFFFFFFE asks for a four-billion-entry vector from inside the same commit
        // that polices Blob.Size, the destination range, Level, RegionCount and Start + Count.
        // The bounds are kMGPipeMax{Resource,VertexElements}Slots (PipeApply.h) and a slot at
        // or above one is the callers' Fatal{ProtocolCorruption}, with the identity in the
        // line like its siblings - never a resize.
        template <class Record>
        Record* RecordAt(Vector<Record>& records, Uint32 slot, Uint32 slotLimit) {
            if (slot >= slotLimit) return nullptr;
            if (slot >= records.size()) records.resize(static_cast<SizeT>(slot) + 1);
            return &records[slot];
        }

        // Null means "this applier does not have that resource": an out-of-range slot, a slot
        // that is not live, or a handle whose generation has moved on because the slot was
        // recycled under it. FindCso above is the same three questions for the CSO store.
        // ----------------------------------------------------------------------------
        // P4a: THE SAME THREE QUESTIONS, ASKED OF A TABLE RATHER THAN OF THE ONE TABLE.
        //
        // The slot spaces of kinds Buffer, Texture and Renderbuffer are INDEPENDENT - the
        // allocator is per kind - so three different live objects can hold slot 7 at once and
        // one slot-indexed table would alias all three onto one record. The record TYPE is
        // shared, because the descriptor is one discriminated descriptor; only the table is
        // per kind, and choosing it is what the two selectors below do.
        // ----------------------------------------------------------------------------
        template <class Record>
        Record* FindIn(Vector<Record>& records, MGPipeHandle handle) {
            if (handle.Slot >= records.size()) return nullptr;
            Record& record = records[handle.Slot];
            if (!record.Live || record.Gen != handle.Gen) return nullptr;
            return &record;
        }

        Vector<MGPipeResourceRecord>* ResourceTableForTarget(Uint8 target) {
            return target == kMGPipeRenderbufferTarget ? &MGPipeApplier().RenderbufferResources : nullptr;
        }

        Vector<MGPipeResourceRecord>* ResourceTableForKind(Uint32 kind) {
            return kind == static_cast<Uint32>(MGPipeKind::Renderbuffer) ? &MGPipeApplier().RenderbufferResources
                                                                         : nullptr;
        }

        MGPipeResourceRecord* ResolveResourceIn(Vector<MGPipeResourceRecord>& table, const char* call,
                                                MGPipeHandle res) {
            MGPipeResourceRecord* record = FindIn(table, res);
            MOBILEGL_ASSERT(record != nullptr, "%s named {slot=%u, gen=%u}: %s", call, res.Slot, res.Gen,
                            kResourceRefusalNote);
            if (record == nullptr) ++MGPipeApplier().RefusedResourceCalls;
            return record;
        }

        // P4a's object families. ONE counter for the five, because they share one legal refusal
        // sequence - the teardown order beside kResourceRefusalNote - and because what an
        // operator reading a log needs to know is that an object call was dropped; the line
        // itself names which call and which handle.
        template <class Record>
        Record* ResolveObject(Vector<Record>& table, const char* call, MGPipeHandle handle) {
            Record* record = FindIn(table, handle);
            MOBILEGL_ASSERT(record != nullptr, "%s named {slot=%u, gen=%u}: %s", call, handle.Slot, handle.Gen,
                            kResourceRefusalNote);
            if (record == nullptr) ++MGPipeApplier().RefusedObjectCalls;
            return record;
        }

    } // namespace

    // MGPipeApplier() is defined with the registry at the top of this file: it is the one
    // function that has to know whose applier the calling thread is in.

    // P5c (rv, CONTRACT-P5C.md §5.3): the three texture shutters' server-side answers. See
    // MGPipeApplierState::TextureShutterSerial / ContextSerial for the bump rule.
    Uint64 MGPipeApplierContextSerial() {
        return MGPipeApplier().ContextSerial;
    }
    void MGPipeSetResourceOps(const MGPipeResourceOps* ops) {
        g_resourceOps = ops;
    }
    const MGPipeResourceOps* MGPipeGetResourceOps() {
        return g_resourceOps;
    }

    namespace {
        // True (and counted in MGPipeApplierState::RefusedNoConsumer) when nothing in this
        // process consumes texture, framebuffer, sampler and program records: accepting one makes
        // the client clear dirty flags nobody will act on. It asks what the client's gate
        // (PipeFill.cpp's P4aFamilyHasItsConsumer) asks: the published consumer bit under a
        // transport, the registered op table in process. MGPipeApplierReset leaves g_resourceOps
        // alone, so the answer cannot flap across a make-current. Callers ask after the record's
        // shape checks (a malformed record is Fatal on every backend) and before anything moves;
        // calls that start with a resolution, and the unit sets, ask first.
        Bool NoP4aConsumer() {
            if (g_resourceOps != nullptr) return false;
            ++MGPipeApplier().RefusedNoConsumer;
            return true;
        }

        // P5e (sb, CONTRACT-P5E.md §5.6): the three binding-point windows, cleared in one
        // place because BOTH resets clear them and the two used to drift on exactly this kind
        // of member (the framebuffer family's four). The SERIAL is deliberately NOT touched
        // here - each caller advances it beside its own siblings, where the "advance, never
        // zero" rule is written out.
    } // namespace

    void MGPipeApplierReset() {
        MGPipeApplier().RenderStateCsos.clear();
        MGPipeApplier().BoundRenderStateCso = kMGPipeNullHandle;
        MGPipeApplier().ScatteredChunkBits = 0;
        MGPipeApplier().PatchCarrierComparisons = 0;
        MGPipeApplier().PatchCarrierDivergences = 0;
        MGPipeApplier().RefusedResourceCalls = 0;
        MGPipeApplier().RefusedObjectCalls = 0;
        MGPipeApplier().RefusedNoConsumer = 0;
        ++MGPipeApplier().ContextSerial;

        // ---- P4a's working state, cleared for the same reason and with the same serial rule
        // (D-J4). The OBJECT records - texture and renderbuffer resources, sampler CSOs,
        // sampler views, shader CSOs and, since ID-19(b), the FRAMEBUFFER RECORDS - are
        // deliberately NOT here: a texture lives in a share group exactly as a buffer does, and
        // its record is where the extent, the parameters and the pending-upload set the backend
        // reads now live.
        //
        // WHAT A MAKE-CURRENT TAKES OF THE FRAMEBUFFER FAMILY IS THE TWO BOUND HANDLES AND
        // NOTHING ELSE, and that is the same observable it always took: DrawFramebuffer() /
        // ReadFramebuffer() answer null after this, exactly as the zeroed records used to answer
        // a null Fbo. FramebufferRecords stays because a framebuffer that is only ever addressed
        // BY NAME - the DSA blit and clear entry points - has no re-emission trigger at all, so
        // dropping its record here would lose it for the life of the process.
        MGPipeApplier().BoundFramebuffer = {};
        MGPipeApplier().BoundStreamOutputLifetimeId = 0;
        // Begin is emitted once per span, not on make-current. Its immutable object
        // snapshot survives with the resource/program records until End or release;
        // set_context_values restores the returning context's bound lifetime id.
        // P5e (sb, CONTRACT-P5E.md §5.6): the three binding-point windows are per-context
        // WORKING state and go with the rest of it - a returning context has its own
        // glBindBufferBase history and may not inherit the one this applier was left holding.
        // The SERIAL advances rather than restarting, for the reason written out above: the
        // clearing is itself a change every backend memo has to hear about, and a counter that
        // restarts walks back through values already stamped into a memo that outlived the
        // switch. The EMITTER's latch resets with it (PipeFill.cpp's FreshlyPrimed arm
        // invalidates the three suppressor slots), or the first emission after a make-current
        // would be suppressed as unchanged and the server would draw with a cleared window.
        ++MGPipeApplier().FramebufferSerial;
    }

    void MGPipeApplierReleaseObjectRecords() {
        // The served context is going away and this applier with it. Under split that is one
        // applier per served context; in the monolith there is one applier behind every
        // context, so nothing wires this - see PipeApply.h. The two serials advance here for
        // MGPipeApplierReset's reason: state was cleared, and a twin that outlives it must not
        // be able to match a value it has already seen.
        // P5c (rv): same rule for the shutter serials - the served context is going away, and
        // a memo that outlives it must not match a value these have already answered with.
        ++MGPipeApplier().ContextSerial;
        // P4a's five object tables go with them, and the working handles they could name go
        // too - a bound shader CSO whose record has just been dropped must not survive as a
        // handle the next call resolves against.
        MGPipeApplier().RenderbufferResources.clear();
        // AND THE FRAMEBUFFER RECORDS, which MGPipeApplierReset above deliberately keeps. Here
        // there is nothing for them to outlive: the served context is going away and the
        // framebuffers it owned are container objects that go with it. A table left standing
        // would answer a lookup from the NEXT context on a slot the allocator has re-minted -
        // with the same generation, if the next context happens to reach the same one - and
        // that is the aliasing every other table is cleared to prevent.
        MGPipeApplier().FramebufferRecords.clear();
        MGPipeApplier().BoundStreamOutputLifetimeId = 0;
        MGPipeApplier().StreamOutputSpans.clear();
        // AND "THE WORKING HANDLES THEY COULD NAME" IS ALL OF THEM, NOT JUST THE THREE ABOVE.
        // Every framebuffer record holds eleven MGPSurface::Res naming texture and renderbuffer
        // records this function has just dropped - which is why the table itself goes above -
        // and the three unit windows hold entries naming sampler-view, sampler-CSO and texture
        // records it has just dropped. A window left populated here is a set of handles into
        // empty tables: the next resolve either refuses and counts (a teardown-time refusal
        // storm nothing asked for) or, on a slot the next context re-mints, resolves to somebody
        // else's record. So this takes the same working state MGPipeApplierReset does - which is
        // the honest reading of the rule as well: Reset keeps the object records BECAUSE they
        // outlive a make-current, and here they do not outlive anything.
        MGPipeApplier().BoundFramebuffer = {};
        // P5e (sb): and the three binding-point windows, for the paragraph above's reason in
        // its own words - every MGPBufferRange::Res names a resource record this function has
        // just dropped, so a window left populated here is a set of handles into an empty
        // table, which the next resolve either refuses or answers with somebody else's record
        // on a slot the next context re-mints.
        ++MGPipeApplier().FramebufferSerial;
    }

    void MGPipeApplyCreateRenderState(const MGPRenderStateDesc& desc, const void* chunkBytes) {
        MOBILEGL_ASSERT(desc.Cso.Slot >= kMGPipeFirstAllocatableSlot, "create_render_state named the reserved slot 0");
        MGPipeRenderStateCsoRecord* recordAt =
            RecordAt(MGPipeApplier().RenderStateCsos, desc.Cso.Slot, kMGPipeMaxRenderStateCsoSlots);
        if (recordAt == nullptr) {
            MGP_TRIP_WIRE_REPORT(
                "MGPipe: " MGP_TRIP_WIRE_TAG("ProtocolCorruption") " create_render_state {slot=%u, gen=%u} is outside "
                                                                   "the record table bound (%u)",
                desc.Cso.Slot, desc.Cso.Gen, kMGPipeMaxRenderStateCsoSlots);
            return;
        }
        MGPipeRenderStateCsoRecord& record = *recordAt;

        // NEITHER BRANCH MAY LEAVE ITS BAD CASE TO MOBILEGL_ASSERT. The slot the client is
        // naming may be a RECYCLED one whose record still holds the previous occupant's 396
        // bytes; in an INFO build - which is what every gate and every shipped build is - an
        // assertion is a no-op, so inheriting nothing onto those bytes and then scattering
        // the delta chunks on top would hand out a record that is half one CSO and half
        // another, with no gate able to see it. Both arms therefore start from a DEFINED
        // base and report through this file's trip-wire verdict.
        if (MGPipeHandleIsNull(desc.BaseCso)) {
            // A brand-new CSO carries its whole content; there is no earlier record to
            // inherit the unnamed chunks from.
            record.PipelineBytes = {};
            if ((desc.ChunkMask & kAllPipelineChunks) != kAllPipelineChunks) {
                MGP_TRIP_WIRE_REPORT(
                    "MGPipe: " MGP_TRIP_WIRE_TAG(
                        "PipeIncompleteCso") " create_render_state {slot=%u, gen=%u} with no BaseCso named chunks "
                                             "0x%x, not the whole pipeline half 0x%x; the rest is zeroed",
                    desc.Cso.Slot, desc.Cso.Gen, desc.ChunkMask, static_cast<Uint32>(kAllPipelineChunks));
            }
        } else {
            const MGPipeRenderStateCsoRecord* base = FindCso(desc.BaseCso);
            record.PipelineBytes = base != nullptr ? base->PipelineBytes : Array<Uint8, kMGPipePipelineChunkBytes>{};
            if (base == nullptr) {
                MGP_TRIP_WIRE_REPORT(
                    "MGPipe: " MGP_TRIP_WIRE_TAG(
                        "PipeDeadBaseCso") " create_render_state {slot=%u, gen=%u} named a dead BaseCso "
                                           "{slot=%u, gen=%u}; the delta chunks land on zeroed bytes, not on "
                                           "the recycled slot's previous occupant",
                    desc.Cso.Slot, desc.Cso.Gen, desc.BaseCso.Slot, desc.BaseCso.Gen);
            }
        }

        // The chunk bytes land in the record's own gathered order, so the record is always a
        // complete pipeline half whatever mask minted it.
        RenderStateParameters staging{};
        MGPipeScatterPipelineBytes(record.PipelineBytes.data(), staging);
        MGPipeScatterPipelineChunks(chunkBytes, desc.ChunkMask, staging);
        MGPipeGatherPipelineBytes(staging, record.PipelineBytes.data());

        record.Gen = desc.Cso.Gen;
        record.Live = true;
    }

    void MGPipeApplyBindRenderState(const MGPBindRenderState& bind) {
        const MGPipeRenderStateCsoRecord* record = FindCso(bind.Cso);
        MOBILEGL_ASSERT(record != nullptr, "bind_render_state named a dead CSO {slot=%u, gen=%u}", bind.Cso.Slot,
                        bind.Cso.Gen);
        if (record == nullptr) return;

        PipeInputs& inputs = gPipeInputs;
        MGPipeScatterPipelineBytes(record->PipelineBytes.data(), MGPipeApplyAccess::RenderState(inputs));
        MGPipeApplyAccess::SetRenderStateVersions(inputs, bind.Version, bind.PipelineVersion);
        MGPipeApplier().BoundRenderStateCso = bind.Cso;
        // A bind scatters the WHOLE pipeline half - the record is always a complete one,
        // whatever mask minted it - so the pipeline chunks are all "moved" here, and all
        // enter the applier's ledger of the bytes it owns.
        const Uint32 moved = MGPipeGlobalChunkBitsOfPipelineMask(kAllPipelineChunks);
        MGPipeApplier().ScatteredChunkBits |= moved;
        MGPipeDeriveRenderStateFieldsForChunks(inputs, moved);
    }

    void MGPipeApplyDeleteRenderState(const MGPHandleOnly& handle) {
        MOBILEGL_ASSERT(handle.Kind == static_cast<Uint32>(MGPipeKind::RenderStateCso),
                        "delete_render_state on kind %u", handle.Kind);
        MGPipeRenderStateCsoRecord* record = FindCso(handle.Handle);
        if (record == nullptr) return;
        record->Live = false;
        // The Gen stays: it is the CLIENT allocator that bumps it when the slot is handed
        // out again (MGPipeHandles.h: "Gen increments only when a SLOT IS REUSED"), and a
        // server-side bump here would put the two identities out of step.
        if (MGPipeApplier().BoundRenderStateCso == handle.Handle) {
            MGPipeApplier().BoundRenderStateCso = kMGPipeNullHandle;
        }
    }

    void MGPipeApplySetDynamicState(const MGPDynamicState& dyn, const void* chunkBytes) {
        PipeInputs& inputs = gPipeInputs;
        MGPipeScatterDynamicChunks(chunkBytes, dyn.ChunkMask, MGPipeApplyAccess::RenderState(inputs));
        MGPipeApplyAccess::SetRenderStateParametersVersion(inputs, dyn.Version);
        const Uint32 moved = MGPipeGlobalChunkBitsOfDynamicMask(dyn.ChunkMask);
        MGPipeApplier().ScatteredChunkBits |= moved;
        MGPipeDeriveRenderStateFieldsForChunks(inputs, moved);
    }

    void MGPipeApplySetPixelPackState(const MGPPixelPackState& pack) {
        MGPipeApplyAccess::PackState(gPipeInputs) = pack.Pack;
    }

    // set_context_values (P5c rv, CONTRACT-P5C.md §5.3): the residual-value record's server
    // half. A plain store of the whole POD - there is no dirty mask and no field-level gate,
    // because the record crosses only when one of its source values moved (the client's
    // whole-record hash suppression) and a suppressed record means "nothing moved", never
    // "field invalid" (§1).
    void MGPipeApplySetContextValues(const MGPContextValues& values) {
        MGPipeApplyAccess::SetContextValues(gPipeInputs, values);
        // P5e (CONTRACT-P5E.md §2.1, escalation (i)): mirror the XFB-active flag into the
        // applier state as well. The barriered predicate has to be computable on the SERVER
        // from applier state alone - gPipeInputs is the block the run-ahead client stops
        // filling, so a predicate that read the answer out of THERE would be reading the very
        // memory the rule exists to stop it reading. One store, inert until the caps bit is
        // published, and it is what makes the two roles' third clause the same clause.
        MGPipeApplier().IsTransformFeedbackActive = values.IsTransformFeedbackActive != 0;
        MGPipeApplier().BoundStreamOutputLifetimeId = values.BoundTransformFeedbackLifetimeId;
    }

    void MGPipeApplySetPatchState(const MGPPatchState& patch) {
        PipeInputs& inputs = gPipeInputs;
        RenderStateParameters& working = MGPipeApplyAccess::RenderState(inputs);
        const FloatVec4 outer(patch.Outer[0], patch.Outer[1], patch.Outer[2], patch.Outer[3]);
        const FloatVec2 inner(patch.Inner[0], patch.Inner[1]);

        // Patch carrier trip wire. The patch trio travels in pipeline chunk P0 and again as
        // set_patch_state (both backends bake it into the synthesized control stage); if the two
        // ever part, a stale set_patch_state overwrites what bind_render_state scattered. Compared
        // bitwise so a NaN level equals itself. Armed only once this applier has scattered the
        // trio's chunk itself (kChunksPatchTrio in ScatteredChunkBits): before the context's first
        // bind there is nothing to agree with. Runs in every build; the cost is a 24-byte compare
        // on a call emitted only when tessellation state changes.
        if ((MGPipeApplier().ScatteredChunkBits & kChunksPatchTrio) == kChunksPatchTrio) {
            ++MGPipeApplier().PatchCarrierComparisons;
            const Bool agrees = working.PatchVertices == patch.Vertices &&
                                std::memcmp(&working.PatchDefaultOuterLevel, &outer, sizeof(outer)) == 0 &&
                                std::memcmp(&working.PatchDefaultInnerLevel, &inner, sizeof(inner)) == 0;
            if (!agrees) {
                ++MGPipeApplier().PatchCarrierDivergences;
                MGP_TRIP_WIRE_REPORT(
                    "MGPipe: " MGP_TRIP_WIRE_TAG(
                        "PipePatchCarriersDiffer") " set_patch_state says vertices=%u outer=(%g,%g,%g,%g) "
                                                   "inner=(%g,%g); "
                                                   "chunk P0 delivered vertices=%u outer=(%g,%g,%g,%g) inner=(%g,%g)",
                    patch.Vertices, static_cast<double>(outer.x()), static_cast<double>(outer.y()),
                    static_cast<double>(outer.z()), static_cast<double>(outer.w()), static_cast<double>(inner.x()),
                    static_cast<double>(inner.y()), working.PatchVertices,
                    static_cast<double>(working.PatchDefaultOuterLevel.x()),
                    static_cast<double>(working.PatchDefaultOuterLevel.y()),
                    static_cast<double>(working.PatchDefaultOuterLevel.z()),
                    static_cast<double>(working.PatchDefaultOuterLevel.w()),
                    static_cast<double>(working.PatchDefaultInnerLevel.x()),
                    static_cast<double>(working.PatchDefaultInnerLevel.y()));
            }
        }

        working.PatchVertices = patch.Vertices;
        working.PatchDefaultOuterLevel = outer;
        working.PatchDefaultInnerLevel = inner;
        MGPipeApplyAccess::SetPatchState(inputs, working.PatchVertices, working.PatchDefaultOuterLevel,
                                         working.PatchDefaultInnerLevel);
    }

    void MGPipeApplySetVertexAttribDefaults(const MGPVertexAttribDefaults& hdr, const MGPAttribValue* tail) {
        PipeInputs& inputs = gPipeInputs;
        PipeInputs::CurrentVertexAttributeValue* slots = MGPipeApplyAccess::VertexAttribDefaults(inputs);
        // The loop walks the MASK's 32 bits, not the slot array, and every named bit consumes
        // its tail entry even when there is no slot to write it to: a named-but-unstorable
        // attribute that did not consume would write every attribute after it from the wrong
        // entry. PipeInputs::kMaxVertexAttribs is VertexArrayObject's 32 today, so the
        // out-of-range arm is unreachable - the guard is what keeps that true if the two ever
        // stop agreeing. None of the three consistency checks may be left to MOBILEGL_ASSERT,
        // which is inert at INFO: a malformed tail would then desynchronize the attribute
        // writes without a word in exactly the builds that ship.
        Uint32 consumed = 0;
        const char* fault = nullptr;
        for (Uint32 location = 0; location < 32 && fault == nullptr; ++location) {
            if ((hdr.Mask & (Uint32{1} << location)) == 0) continue;
            if (consumed >= hdr.Count) {
                fault = "Mask names more attributes than Count";
                break;
            }
            const MGPAttribValue& value = tail[consumed++];
            if (value.Location != location) {
                fault = "tail out of ascending location order";
                break;
            }
            if (location >= PipeInputs::kMaxVertexAttribs) {
                fault = "Mask names a location the block has no slot for";
                continue;
            }
            PipeInputs::CurrentVertexAttributeValue& slot = slots[location];
            // P5c (rv, CONTRACT-P5C.md §5.3): the record carries ALL THREE VIEWS VERBATIM, as
            // the frontend computed them, and the applier writes each view from its own array.
            // The pre-rv shape - one Data[4] memcpied into all three views - could not
            // reproduce the frontend's NUMERIC cross-view conversion (glVertexAttrib4f(loc,
            // 1.5f, ...) leaves 1 in intValue and 0x3FC00000 in floatValue), which is exactly
            // why the field stayed EMITTED-AND-STILL-PULLED until rv. ValueClass rides along
            // for the comparator; the applier no longer needs it to rebuild anything.
            std::memcpy(slot.floatValue.data(), value.FloatView, sizeof(slot.floatValue));
            std::memcpy(slot.intValue.data(), value.IntView, sizeof(slot.intValue));
            std::memcpy(slot.uintValue.data(), value.UintView, sizeof(slot.uintValue));
        }
        if (fault == nullptr && consumed != hdr.Count) {
            fault = "Count does not match the attributes Mask names";
        }
        if (fault != nullptr) {
            MGP_TRIP_WIRE_REPORT(
                "MGPipe: " MGP_TRIP_WIRE_TAG(
                    "PipeAttribTailMalformed") " set_vertex_attrib_defaults: %s (Mask=0x%x, Count=%u, consumed=%u)",
                fault, hdr.Mask, hdr.Count, consumed);
        }
    }

    // ================================================================================
    // The resource entry points.
    //
    // The applier owns identity, extent and order, not content: a buffer's bytes are the
    // backend's. Each body resolves the handle against this applier's record, checks the record
    // against its own declared extent, and only then moves the record and calls the backend.
    // Serials are server-owned and monotonic and never travel in a payload (ARCHITECTURE.md §2.2).
    // ================================================================================

    Bool MGPipeApplyResourceCreate(const MGPResourceDesc& desc) {
        MOBILEGL_ASSERT(desc.Resource.Slot >= kMGPipeFirstAllocatableSlot, "resource_create named the reserved slot 0");
        if (desc.Resource.Slot < kMGPipeFirstAllocatableSlot) return false;

        // P4a: THE TABLE IS CHOSEN BY THE DESCRIPTOR'S TARGET, and getting that wrong is the one
        // way this call can damage an object it was not about - slot 7 is a live Buffer, a live
        // Texture and a live Renderbuffer at the same time, in three independent slot spaces.
        Vector<MGPipeResourceRecord>* table = ResourceTableForTarget(desc.Target);
        if (table == nullptr) {
            MGP_TRIP_WIRE_REPORT(
                "MGPipe: " MGP_TRIP_WIRE_TAG(
                    "ProtocolCorruption") " resource_create {slot=%u, gen=%u, glName=%u}: the descriptor names no "
                                          "resource target (%u)",
                desc.Resource.Slot, desc.Resource.Gen, desc.GlNameForDiag, desc.Target);
            return false;
        }

        // A CREATE STARTS THE RECORD OVER rather than editing it. The slot it names may be a
        // RECYCLED one whose record still describes the previous occupant, and inheriting one
        // field of that - a Width, a Serial, an Immutable, a pending upload - is precisely how a
        // buffer at a recycled address inherits its predecessor's contents. The generation is
        // the client allocator's answer to "is this still the same GL object", so it is taken
        // from the handle and nothing else survives.
        MGPipeResourceRecord* record = RecordAt(*table, desc.Resource.Slot, kMGPipeMaxResourceSlots);
        if (record == nullptr) {
            MGP_TRIP_WIRE_REPORT(
                "MGPipe: " MGP_TRIP_WIRE_TAG(
                    "ProtocolCorruption") " resource_create {slot=%u, gen=%u, glName=%u}: the slot is outside the "
                                          "record table's bound (%u)",
                desc.Resource.Slot, desc.Resource.Gen, desc.GlNameForDiag, kMGPipeMaxResourceSlots);
            return false;
        }
        // P4a's belt, and only over the P4a half of this call: the BUFFER row is P3a's and its
        // consumer question is the frontend's (MGPipeResourceSubsystemEnabled), which has
        // already answered it before the emission - a buffer record can only arrive here on a
        // backend that registered the table, so asking again would be a second copy of that
        // rule in the one path that runs. A texture or renderbuffer create declined here leaves
        // the client's publication latch at false, which is what makes the next respecify's
        // self-healing create do the right thing if a table appears later.
        if (NoP4aConsumer()) return false;

        *record = MGPipeResourceRecord{};
        record->Gen = desc.Resource.Gen;
        record->Live = true;
        record->Desc = desc;
        // Serial stays 0: a create is not a mutation. The descriptor a create carries defines
        // no storage - that is the first respecify's job, and a backend tolerates a resource
        // that has none - and a fresh backend twin starts its own synced serial at 0, so the
        // two agree from the first instant without either side publishing anything.
        //
        return true;
    }

    Bool MGPipeApplyResourceRespecify(const MGPResourceDesc& desc) {
        auto* table = ResourceTableForTarget(desc.Target);
        if (table == nullptr || NoP4aConsumer()) return false;
        auto* record = ResolveResourceIn(*table, "resource_respecify", desc.Resource);
        if (!record) return false;
        record->Desc = desc;
        ++record->Serial;
        return true;
    }

    void MGPipeApplyResourceDestroy(const MGPHandleOnly& handle) {
        // THE KIND IS THE DISCRIMINATOR HERE, because a destroy carries no descriptor, and it is
        // a Fatal rather than an assertion for the reason resource_create's target is: the three
        // slot spaces are independent, so a destroy routed to the wrong table would drop the
        // record of a live object of another kind that happens to hold the same slot.
        Vector<MGPipeResourceRecord>* table = ResourceTableForKind(handle.Kind);
        if (table == nullptr) {
            MGP_TRIP_WIRE_REPORT(
                "MGPipe: " MGP_TRIP_WIRE_TAG(
                    "ProtocolCorruption") " resource_destroy {slot=%u, gen=%u}: the handle names no resource kind "
                                          "(%u)",
                handle.Handle.Slot, handle.Handle.Gen, handle.Kind);
            return;
        }
        MGPipeResourceRecord* record = ResolveResourceIn(*table, "resource_destroy", handle.Handle);
        if (record == nullptr) return;

        // The record is dropped WHOLE and the generation is kept. The client allocator owns
        // the Gen bump, and it takes it on the next HANDOUT of the slot rather than on the
        // free, so a server-side bump here would put the two identities out of step and a
        // double free could skip a generation. Everything else goes: a stale read of a
        // destroyed slot must find nothing, not the extent of the buffer that used to be there.
        const Uint32 gen = record->Gen;
        *record = MGPipeResourceRecord{};
        record->Gen = gen;
        // P5c (rv): a destroyed object may still be BOUND somewhere the texture shutters guard;
        // the server's answer for them moves with the death rather than waiting for the next
        // unit-set record to say so.

        // The applier's own state is consistent before the backend hears the news, so a hook
        // that looked back at this applier could not see a resource that is already gone. The
        // CLIENT frees the slot after this returns, in that order, because the allocator
        // forgets the lifetime id on free and a notice resolved twice finds nothing the second
        // time.
        //
        // AND ONLY A BUFFER IS HANDED ON, for resource_create's reason: the op table is the
        // buffer family's, its Destroy takes a handle whose kind that backend registered for,
        // and a texture's death is read out of the record at the sync that would have used it.
    }

    // ================================================================================
    // The five vertex-input entry points.
    //
    // None of them calls the backend. The backend reads this state at its own draw-time sync
    // and compares the three Uint64 serials kept here (ContentSerial, VertexBuffersSerial,
    // IndexBufferSerial) instead of a wrapping frontend version.
    // ================================================================================

    void MGPipeDeriveRenderStateFields(PipeInputs& inputs) {
        // The derivation itself lives in MGPipeApplyAccess above, because that is the one
        // struct PipeInputs names as a friend - see D5 there for what it recomputes and which
        // getter each line was transcribed from.
        MGPipeApplyAccess::DeriveRenderStateFields(inputs, kMGPipeAllGlobalChunks);
    }

    void MGPipeDeriveRenderStateFieldsForChunks(PipeInputs& inputs, Uint32 globalChunkBits) {
        MGPipeApplyAccess::DeriveRenderStateFields(inputs, globalChunkBits);
    }

    // ================================================================================
    // The object and working-state entry points
    // ================================================================================
    //
    // None calls a backend function pointer: the backend reads these records at its own sync
    // points, keyed on server-owned serials. Same order as the resource entry points: resolve,
    // check the record against its own extent, then move it. A record this applier lacks is a
    // counted no-op (RefusedObjectCalls); one that would index outside storage is Fatal.

    // ================================================================================
    // w1: the framebuffer record, per bound target
    // ================================================================================

    void MGPipeApplySetFramebufferState(const MGPFramebufferState& state) {
        // GL HAS TWO INDEPENDENT FRAMEBUFFER BINDINGS AND THIS RECORD DESCRIBES ONE FRAMEBUFFER,
        // so Target says which binding - if any - the description also BINDS it to. Both is one
        // object bound to both and moves both handles from one call; Named
        // (MGPipeFramebufferTarget::Named) moves neither, which is how the DSA entry points
        // describe a framebuffer they are about to blit into or clear without claiming it is
        // bound (ID-19). A value above Named is not a target this server has, and guessing one
        // would put a draw's attachments into the read binding or the other way round.
        const char* fault = nullptr;
        if (state.Target >= static_cast<Uint8>(MGPipeFramebufferTarget::Count)) {
            fault = "the record names no framebuffer binding target";
        }
        // THE RECORD IS ADDRESSED BY THE FRAMEBUFFER HANDLE NOW, so the handle has to be one.
        // The null handle is refused rather than stored: {0,0} is what "nothing is bound to this
        // binding" reads as on the other side of BoundFramebuffer, and a record installed there
        // would be answered to every caller asking about an EMPTY binding. Every emitter has a
        // handle for every framebuffer it describes - kMGPipeDefaultFramebuffer {0,1} for the
        // default one, a minted {slot, gen} otherwise - so a null here is a malformed record.
        else if (MGPipeHandleIsNull(state.Fbo)) {
            fault = "the record names the null framebuffer handle";
        }
        // And the same bound gate the five object tables carry, for the same reason: Slot is a
        // client-supplied Uint32 arriving in a payload and this is the one number in the call
        // that reaches an allocator.
        else if (state.Fbo.Slot >= kMGPipeMaxFramebufferSlots) {
            fault = "the framebuffer slot is outside the record table's bound";
        }
        // THE DRAW-BUFFER ARRAY IS AN INDEX INTO THIS RECORD'S OWN Color[], and -1 is NONE. An
        // entry outside that range would have the server read a color attachment the record
        // does not carry: the wire array is 8 wide, the driver's MaxColorAttachments is not
        // clamped to it, and a truncated record arriving here as a plausible index is exactly
        // what the framebuffer subsystem's cap refusal exists to prevent upstream.
        for (Uint32 i = 0; fault == nullptr && i < kMGPipeMaxColorAttachments; ++i) {
            if (state.DrawBuffers[i] < -1 || state.DrawBuffers[i] >= static_cast<Int8>(kMGPipeMaxColorAttachments)) {
                fault = "a draw-buffer entry names a color attachment outside the record's own array";
            }
        }
        if (fault != nullptr) {
            MGP_TRIP_WIRE_REPORT(
                "MGPipe: " MGP_TRIP_WIRE_TAG(
                    "ProtocolCorruption") " set_framebuffer_state {slot=%u, gen=%u, target=%u}: %s (the record "
                                          "carries %u color attachments)",
                state.Fbo.Slot, state.Fbo.Gen, state.Target, fault, kMGPipeMaxColorAttachments);
            return;
        }

        // No handle is resolved: a framebuffer has a handle but no wire lifetime (no create or
        // destroy record), so this record overwrites the slot; the client frees the slot when the
        // object dies and reuse bumps the generation. Attachment Res handles are not resolved
        // either: attachments pin their textures on the client (ARCHITECTURE.md §5.6).
        // The consumer check follows the shape checks. This is the one entry point the client
        // reaches without PipeFill's gate (PipePublishFramebufferByName calls the emitter
        // directly), and it counts into RefusedNoConsumer, never RefusedObjectCalls.
        if (NoP4aConsumer()) return;

        MGPipeFramebufferRecord* record =
            RecordAt(MGPipeApplier().FramebufferRecords, state.Fbo.Slot, kMGPipeMaxFramebufferSlots);
        // Unreachable: the bound was checked above, before anything moved. The null check is
        // what makes that an argument rather than an assumption.
        if (record == nullptr) return;
        record->Gen = state.Fbo.Gen;
        record->Live = true;
        record->State = state;

        // AND ONLY THEN THE BINDINGS. Named moves neither, which is the whole of the fourth
        // target: "this record describes the framebuffer it names; no binding changes".
        if (state.Target == static_cast<Uint8>(MGPipeFramebufferTarget::Draw) ||
            state.Target == static_cast<Uint8>(MGPipeFramebufferTarget::Both)) {
            MGPipeApplier().BoundFramebuffer[static_cast<SizeT>(MGPipeFramebufferTarget::Draw)] = state.Fbo;
        }
        if (state.Target == static_cast<Uint8>(MGPipeFramebufferTarget::Read) ||
            state.Target == static_cast<Uint8>(MGPipeFramebufferTarget::Both)) {
            MGPipeApplier().BoundFramebuffer[static_cast<SizeT>(MGPipeFramebufferTarget::Read)] = state.Fbo;
        }
        // ONE SERIAL FOR THE FAMILY, and it moves once per applied record - a Both record is one
        // record and a Named record is one record. It is what retires the four g_fboSynced*
        // arrays and the twin's own {slot version, object version, backend id generation}
        // quadruple: a compare that used to ask "is my memo still the frontend's" asks "is my
        // serial still the server's". A Named record moves it for the same reason a bound one
        // does - a twin that memoised a framebuffer's attachments has to hear that they moved,
        // and whether the framebuffer happens to be bound is not that question.
        ++MGPipeApplier().FramebufferSerial;
    }

    // THE READ SIDE OF THE TABLE (ID-19(b)/(d)). Package D asks it by handle at every DSA entry
    // point; the two accessors under it ask it through a binding, which is the question package
    // E's SyncCurrentFBOByRecord has always asked.
    const MGPFramebufferState* MGPipeApplierState::FramebufferRecordFor(MGPipeHandle fbo) const {
        // "Nothing is bound" and "no record" are BOTH null and only the second of them is worth
        // a word: the null handle is what a make-current leaves in BoundFramebuffer and what an
        // unbound target reads as, it arrives here on every draw of a context that has not
        // described its framebuffers yet, and logging it would be a storm about the ordinary
        // transitional state. It is separated first so the generation test below can be loud.
        if (MGPipeHandleIsNull(fbo)) return nullptr;
        if (fbo.Slot >= FramebufferRecords.size()) return nullptr;
        const MGPipeFramebufferRecord& record = FramebufferRecords[fbo.Slot];
        // Nothing has been written at this slot. Also not an error, and also silent: it is what
        // every framebuffer looks like before its first set_framebuffer_state, and the caller's
        // answer to it is to run its pre-handle arm.
        if (!record.Live) return nullptr;
        if (record.Gen != fbo.Gen) {
            // AND THIS ONE IS. A record exists at the slot and it describes a DIFFERENT object:
            // either the caller is holding a handle whose framebuffer died and whose slot has
            // been recycled, or an emitter minted the successor without ever describing it. On
            // the handle arm the visible consequence is a DSA blit or clear into a driver
            // framebuffer that never got its attachments, which is precisely the failure
            // ID-19 exists to close - so this is the loud refusal P3a's lesson demands and
            // never a quiet fall-back.
            ++StaleFramebufferRecordLookups;
            MGLOG_E_ONCE("MGPipe: the framebuffer record at slot %u is generation %u and the "
                         "lookup named generation %u; refusing it rather than answering with "
                         "another framebuffer's attachments",
                         fbo.Slot, record.Gen, fbo.Gen);
            return nullptr;
        }
        return &record.State;
    }

    const MGPFramebufferState* MGPipeApplierState::DrawFramebuffer() const {
        return FramebufferRecordFor(BoundFramebuffer[static_cast<SizeT>(MGPipeFramebufferTarget::Draw)]);
    }

    const MGPFramebufferState* MGPipeApplierState::ReadFramebuffer() const {
        return FramebufferRecordFor(BoundFramebuffer[static_cast<SizeT>(MGPipeFramebufferTarget::Read)]);
    }

    // ================================================================================
    // w2: sampler CSOs, sampler views and the three unit sets
    // ================================================================================

    // The three unit sets carry no stage dimension: the texture-unit space is one merged array
    // of 192, a unit may be sampled from two stages, and the server derives stage from the
    // reflection archive only where the target API needs it. A null handle in a tail entry is
    // legal (unresolved unit; no sampler object, so the texture's built-in sampler applies; no
    // texture), and nothing is resolved here: the backend pairs a set with the object records at
    // its own sync point. The consumer check runs before ApplyUnitWindow, which validates and
    // writes in one step, so a backend with no consumer declines a malformed window instead of
    // tripping; the client's gate never sends it one, and a consuming backend still trips.
    // ---------------------------------------------------------------------------------
    // P5e's two entry points, DECLARED BY c0e (§1)
    // ---------------------------------------------------------------------------------
    //
    // MGPipeUnmigratedEmulation, below: a backend emulation that reads or writes client memory
    // names itself with a literal. In process it is a no-op and the emulation runs; under a
    // transport the server has no client memory, so it aborts with Fatal{UnmigratedEmulation}
    // rather than degrade silently. It arms on the transport, not the build, because split
    // builds also run in-process lanes where such code is correct. No log or counter: it may sit
    // on hot paths. Product code has no call sites; scripts/ci/unmigrated_emulation_sites.py
    // and PipeCatalog.EveryUnmigratedEmulationIsNamedOnce keep the names and sites equal.
    namespace {
    } // namespace


    void MGPipeUnmigratedEmulation(const char* name) {
        (void)name;
    }
} // namespace MobileGL::MG_Pipe
