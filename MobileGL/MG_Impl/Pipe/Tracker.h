// MobileGL - MobileGL/MG_Impl/Pipe/Tracker.h
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once
#include <Includes.h>

// The frontend state tracker (ARCHITECTURE.md §5.2).
//
// Update() runs at the validate point, MGPipeValidateForVerb, which MGP_FILL expands to before
// every backend call (PipeFill.h), not in the GL setters: a glEnable/glDisable bracket around a
// batch then costs one push at the draws that observe it (ARCHITECTURE.md §5.1). It returns one
// MGPipeDirty bit per shutter that moved since the last push. A shutter may over-fire (one extra
// push) but must never under-fire (silently stale state, ARCHITECTURE.md §5.2.1), so each is
// coarser than the state it guards. Bit 17 is computed and counted but has no emitter.
#include <MG_Pipe/MGPipe.h>
#include <MG_Pipe/MGPipeValueTypes.h>
#include <MG_State/GLState/Core.h>
#include <MG_Util/Metrics/PipeStats.h>

#include <cstring>

namespace MobileGL::MG_Pipe {

    // One bit per row of the ARCHITECTURE.md 5.2 table, hand-written rather than generated:
    // the list is design, not derived data, and the generator has nothing to derive it from.
    enum class MGPipeDirty : Uint32 {
        // ---- value class: P2 emits for these five ----
        NewRenderState = 0,      // RenderState::m_version              -> set_dynamic_state
        NewPipelineState,        // RenderState::m_pipelineStateVersion -> create/bind_render_state
        NewPixelPack,            // PixelStoreParameters (pack)         -> set_pixel_pack_state
        NewPatchState,           // the patch trio, NaN legal           -> set_patch_state
        NewVertexAttribDefaults, // glVertexAttrib* defaults            -> set_vertex_attrib_defaults
        // ---- value class: NEW_VERTEX_ELEMENTS is emitted from P3a and the other three from
        // P4a - the program family, one subsystem, three bits because the frontend moves them
        // as three separate events ----
        NewVertexElements,  // the bound VAO's attribute configuration -> create/bind_vertex_elements
        NewShader,          // the current program's link version -> create/bind_shader_state,
                            //    set_draw_program, set_dispatch_program (P4a)
        NewShaderBindings,  // image units, block bindings, uniform write set (P4a)
        NewGlobalConstants, // the default-uniform-block image -> set_global_constants (P4a)
        // ---- object class. THE FIRST TWO ARE P3a's, not P3b/P4b's: the roadmap puts
        // set_vertex_buffers and set_index_buffer in the same phase as the vertex-elements
        // trio, and this comment said otherwise until the commit that wired them. THE NEXT
        // FOUR ARE P4a's. The last three are still computed and counted only, until P4b. ----
        NewVertexBuffers, // -> set_vertex_buffers (P3a)
        NewIndexBuffer,   // -> set_index_buffer   (P3a)
        NewFramebuffer,   // -> set_framebuffer_state, per bound target (P4a)
        NewSamplerViews,  // -> set_sampler_views   (P4a)
        NewSamplers,      // -> bind_sampler_states (P4a)
        NewShaderImages,  // -> set_shader_images   (P4a)
        NewConstBuffers,
        NewShaderBuffers,
        NewSoTargets,
        Count,
    };

    inline constexpr SizeT kMGPipeDirtyCount = static_cast<SizeT>(MGPipeDirty::Count);
    static_assert(kMGPipeDirtyCount <= 32, "the dirty mask is a Uint32");

    inline constexpr Uint32 MGPipeDirtyBit(MGPipeDirty bit) {
        return Uint32{1} << static_cast<Uint32>(bit);
    }

    // The five P2 emits for. Each phase's constant survives as the next phase's A/B control
    // and as what a test compares the subsystem map against, so none of them is edited in
    // place when a later phase takes more bits over.
    inline constexpr Uint32 kMGPipeDirtyEmittedAtP2 =
        MGPipeDirtyBit(MGPipeDirty::NewRenderState) | MGPipeDirtyBit(MGPipeDirty::NewPipelineState) |
        MGPipeDirtyBit(MGPipeDirty::NewPixelPack) | MGPipeDirtyBit(MGPipeDirty::NewPatchState) |
        MGPipeDirtyBit(MGPipeDirty::NewVertexAttribDefaults);

    // The three P3a adds: the vertex-input family, all on one subsystem.
    inline constexpr Uint32 kMGPipeDirtyEmittedAtP3a =
        kMGPipeDirtyEmittedAtP2 | MGPipeDirtyBit(MGPipeDirty::NewVertexElements) |
        MGPipeDirtyBit(MGPipeDirty::NewVertexBuffers) | MGPipeDirtyBit(MGPipeDirty::NewIndexBuffer);

    // The SEVEN P4a adds, across FOUR subsystems: bits 6/7/8 are the program family, 11 the
    // framebuffer, and 12/13/14 the sampler-view / sampler-state / image-unit sets. Added
    // rather than edited into the two above, for the reason those two exist: each phase's
    // constant survives as the next phase's A/B control and as what a test compares the
    // subsystem map against.
    //
    // EVERY ONE OF THESE SHUTTERS WAS ALREADY COMPUTED, LATCHED AND COUNTED before P4a; what
    // P4a adds is an emitter for them. That is why this is a one-line constant and not seven
    // new shutters - and it is also why the two narrowings below are stated as requirements.
    inline constexpr Uint32 kMGPipeDirtyEmittedAtP4a =
        kMGPipeDirtyEmittedAtP3a | MGPipeDirtyBit(MGPipeDirty::NewShader) |
        MGPipeDirtyBit(MGPipeDirty::NewShaderBindings) | MGPipeDirtyBit(MGPipeDirty::NewGlobalConstants) |
        MGPipeDirtyBit(MGPipeDirty::NewFramebuffer) | MGPipeDirtyBit(MGPipeDirty::NewSamplerViews) |
        MGPipeDirtyBit(MGPipeDirty::NewSamplers) | MGPipeDirtyBit(MGPipeDirty::NewShaderImages);

    // The THREE P5e adds, all one subsystem (kMGPipeSubsystemBufferBindings): the indexed
    // buffer binding points, whose three bits have been computed and counted since P2 and have
    // named no subsystem since. Added rather than edited in, for the reason above.
    //
    // NewSoTargets rides the same bit even though set_stream_output_targets stays UNEMITTED
    // for the whole of P5e (XFB is lockstep by escalation, CONTRACT-P5E.md §5.7): the bit is
    // "which A/B switch owns this family's legacy arm", and an operator clearing bit 13 has to
    // get the whole binding-point family's frontend walk back rather than two thirds of it -
    // the rule P3a's three and P4a's two triples already state.
    inline constexpr Uint32 kMGPipeDirtyEmittedAtP5e =
        kMGPipeDirtyEmittedAtP4a | MGPipeDirtyBit(MGPipeDirty::NewConstBuffers) |
        MGPipeDirtyBit(MGPipeDirty::NewShaderBuffers) | MGPipeDirtyBit(MGPipeDirty::NewSoTargets);

    inline constexpr const char* kMGPipeDirtyNames[kMGPipeDirtyCount] = {
        "NEW_RENDER_STATE",           "NEW_PIPELINE_STATE",  "NEW_PIXEL_PACK",    "NEW_PATCH_STATE",
        "NEW_VERTEX_ATTRIB_DEFAULTS", "NEW_VERTEX_ELEMENTS", "NEW_SHADER",        "NEW_SHADER_BINDINGS",
        "NEW_GLOBAL_CONSTANTS",       "NEW_VERTEX_BUFFERS",  "NEW_INDEX_BUFFER",  "NEW_FRAMEBUFFER",
        "NEW_SAMPLER_VIEWS",          "NEW_SAMPLERS",        "NEW_SHADER_IMAGES", "NEW_CONST_BUFFERS",
        "NEW_SHADER_BUFFERS",         "NEW_SO_TARGETS",
    };

    // Which runtime MOBILEGL_PIPE_PUSH subsystem bit gates a dirty bit's emission. Zero for
    // a bit P2 does not emit, which is what makes "the bitmask is a true per-subsystem A/B"
    // literally true rather than approximately.
    inline constexpr Uint64 MGPipeSubsystemForDirty(MGPipeDirty bit) {
        switch (bit) {
        case MGPipeDirty::NewRenderState:
        case MGPipeDirty::NewPipelineState:
            return kMGPipeSubsystemRenderState;
        case MGPipeDirty::NewPixelPack:
            return kMGPipeSubsystemPixelPack;
        case MGPipeDirty::NewPatchState:
            return kMGPipeSubsystemPatchState;
        case MGPipeDirty::NewVertexAttribDefaults:
            return kMGPipeSubsystemVertexAttribDefaults;
        // P3a's three, all one subsystem: create/bind_vertex_elements, set_vertex_buffers
        // and set_index_buffer are the vertex-input family and an operator switching it off
        // has to get the whole family's legacy arm, not two thirds of it.
        // PipeFill.cpp's SubsystemForEmitter carries the pairing static_asserts.
        case MGPipeDirty::NewVertexElements:
        case MGPipeDirty::NewVertexBuffers:
        case MGPipeDirty::NewIndexBuffer:
            return kMGPipeSubsystemVertexInput;
        // P4a's seven, across four subsystems. FOUR AND NOT ONE for P3a's reason one level
        // out: a framebuffer path that regressed, a texture path that regressed, a sampler
        // path that regressed and a program path that regressed are four different findings.
        //
        // The program family is three bits because the frontend moves them separately - a
        // relink, a binding change and a uniform write are three events - but one subsystem,
        // because an operator switching programs off has to get the whole family's legacy arm.
        // Same for the three unit sets: create_sampler_state, create_sampler_view and the
        // three kVarTail sets are one family, and half of it is not a control.
        case MGPipeDirty::NewShader:
        case MGPipeDirty::NewShaderBindings:
        case MGPipeDirty::NewGlobalConstants:
            return kMGPipeSubsystemPrograms;
        case MGPipeDirty::NewFramebuffer:
            return kMGPipeSubsystemFramebuffer;
        case MGPipeDirty::NewSamplerViews:
        case MGPipeDirty::NewSamplers:
        case MGPipeDirty::NewShaderImages:
            return kMGPipeSubsystemSamplers;
            // P5e's three, one subsystem (§1): the indexed buffer
            // binding points. Bits 15/16/17 have been computed and counted since P2 and have named
            // no subsystem since - "the remaining bits have no call of their own until P4b", which
            // the default arm below used to say for them. set_shader_buffers is the call, and
            // set_stream_output_targets stays unemitted while riding the same A/B bit, for the
            // reason kMGPipeDirtyEmittedAtP5e states.
            //
            // NAMING THE SUBSYSTEM IS NOT THE SAME AS EMITTING. The emission gate is five
            // conjuncts (PipeFill.cpp's `wants()`), one of which is kMGPipeWiredSubsystems - and
            // the buffer-binding family's wired constant is 0 until the package that gives the
            // emitter its body sets it, exactly as P4a's four families were. So this map moves
            // here, inert, and nothing is emitted and no field is skipped on its account yet.
        case MGPipeDirty::NewConstBuffers:
        case MGPipeDirty::NewShaderBuffers:
        case MGPipeDirty::NewSoTargets:
            return kMGPipeSubsystemBufferBindings;
        // NO BIT NAMES kMGPipeSubsystemTextureResources, and that is deliberate rather than an
        // omission: the texture and renderbuffer resource_* calls and set_texture_params are
        // dispatched from the GL entry points that cause them - a constructor, a storage
        // definition, a glTexParameter - not from a dirty walk, exactly as P3a's buffer family
        // is. Bit 10 gates those dispatch sites; there is no dirty bit to map onto it and
        // there must not be one, or the emission would be gated twice and disagree with itself.
        default:
            // Every dirty bit now names a subsystem; the arm stays because the switch is over
            // a value cast from an index and a future bit must not fall off the end.
            return 0;
        }
    }

    // The mix for composite shutters, built from several counters. It is a hash, so two states
    // can collide and miss a fire; over lifetime ids, versions and generations an application
    // cannot steer, that is about 2^-64 per pair, accepted instead of comparing the whole state
    // on every verb. The mix must avalanche: a hash_combine-style step collides outright on small
    // neighboring counters ((1, 64) and (2, 1)), and a missed bit-12 fire then leaves a draw
    // sampling the previous texture set. Each step is a bijection in either argument with the
    // other fixed, so a change to one input alone always changes the result.
    inline constexpr Uint64 MGPipeShutterAvalanche(Uint64 value) {
        value ^= value >> 30;
        value *= 0xbf58476d1ce4e5b9ull;
        value ^= value >> 27;
        value *= 0x94d049bb133111ebull;
        value ^= value >> 31;
        return value;
    }
    inline constexpr Uint64 MGPipeMixShutter(Uint64 accumulator, Uint64 value) {
        return MGPipeShutterAvalanche(accumulator ^ MGPipeShutterAvalanche(value + 0x9e3779b97f4a7c15ull));
    }

    // A Uint16 counter widened at the TRACKER boundary, never in MG_State
    // (ARCHITECTURE.md 5.2: MG_State is not changed for this). A decrease is a wrap and adds
    // 65536. A wrap is harmless locally - one extra re-push, never a missed one - which is
    // exactly what TrackerTest.WrapAroundRePushesButNeverMisses pins.
    //
    // THE ONE CASE IT CANNOT SEE, stated because "never a missed push" is otherwise stronger
    // than what is true: the wrap test is `now < m_last`, so a counter that advances by
    // EXACTLY 65536 (or a multiple) between two walks reads as unchanged. That needs 65536
    // render-state mutations inside one verb boundary, and it is pre-existing in class -
    // both backends already compare raw Uint16 versions the same way - so P2 records it
    // rather than widening MG_State's counters, which ARCHITECTURE.md 5.2 rules out.
    class MGPipeWidenedCounter {
    public:
        Uint64 Observe(Uint16 now) {
            if (m_started && now < m_last) m_high += 0x10000ull;
            m_started = true;
            m_last = now;
            return m_high + now;
        }
        void Reset() {
            m_high = 0;
            m_last = 0;
            m_started = false;
        }

    private:
        Uint64 m_high = 0;
        Uint16 m_last = 0;
        Bool m_started = false;
    };

    class MGPipeTracker {
    public:
        using GLContext = MG_State::GLState::GLContext;

        // The dirty walk. Compares every shutter against what was last pushed, LATCHES the
        // new values, counts the fires per verb class, and returns the mask. Latching here
        // rather than after emission is deliberate: a bit whose subsystem is switched off is
        // not emitted, but its fields are then still pulled by the residual fill, so the
        // pushed block is correct either way and a bit can never fire twice for one change.
        Uint32 Update(GLContext& ctx, MGPipeVerbClass verbClass) {
            // A different context is a different server: nothing the tracker latched about
            // the old one says anything about this one, and the first walk on a fresh
            // context must publish a COMPLETE state rather than an increment.
            //
            // KEYED ON THE CONTEXT'S NEVER-REUSED ID, NOT ITS ADDRESS: a context destroyed and
            // remade at the same heap address (Qt does this) is a fresh server-side applier
            // with empty windows, and an address compare would skip the re-prime that refills
            // them.
            if (m_context != &ctx || m_contextId != ctx.GetTextureContextId()) {
                Reset();
                m_context = &ctx;
                m_contextId = ctx.GetTextureContextId();
            }
            const Bool wasPrimed = m_primed;
            Uint32 dirty = 0;

            const Uint64 renderVer =
                m_renderStateVersion.Observe(static_cast<Uint16>(ctx.GetRenderStateParametersVersion()));
            if (!m_primed || renderVer != m_lastRenderVer) {
                dirty |= MGPipeDirtyBit(MGPipeDirty::NewRenderState);
                m_lastRenderVer = renderVer;
            }
            const Uint64 pipeVer = m_pipelineStateVersion.Observe(static_cast<Uint16>(ctx.GetPipelineStateVersion()));
            if (!m_primed || pipeVer != m_lastPipeVer) {
                dirty |= MGPipeDirtyBit(MGPipeDirty::NewPipelineState);
                m_lastPipeVer = pipeVer;
            }
            const Uint64 attribDefGen = ctx.GetAnyVertexAttribDefaultGeneration();
            if (!m_primed || attribDefGen != m_lastAttribDefGen) {
                dirty |= MGPipeDirtyBit(MGPipeDirty::NewVertexAttribDefaults);
                m_lastAttribDefGen = attribDefGen;
            }

            UpdateVertexInput(ctx, dirty);

            const auto& program = ctx.GetCurrentProgram();
            Bool shaderChanged = false;
            Bool opaqueUnitsChanged = false;
            Bool programImagesChanged = false;
            if (program) {
                const Uint64 progId = program->GetLifetimeId();
                const Uint64 progLink = program->GetLinkVersion();
                const Uint64 progImage = program->GetImageUnitVersion();
                const Uint64 progBackend = program->GetBackendStateVersion();
                const Uint64 progBlock = program->GetBlockBindingVersion();
                const Uint64 progWrite = program->GetUniformWriteSetVersion();
                const Uint64 progUbo = program->GetUBOContentVersion();
                if (!m_primed || !m_lastProgramValid || progId != m_lastProgId || progLink != m_lastProgLink) {
                    dirty |= MGPipeDirtyBit(MGPipeDirty::NewShader);
                    shaderChanged = true;
                    opaqueUnitsChanged = true;
                    programImagesChanged = true;
                }
                if (!m_primed || !m_lastProgramValid || progImage != m_lastProgImage ||
                    progBackend != m_lastProgBackend || progBlock != m_lastProgBlock || progWrite != m_lastProgWrite) {
                    dirty |= MGPipeDirtyBit(MGPipeDirty::NewShaderBindings);
                    if (progBackend != m_lastProgBackend) opaqueUnitsChanged = true;
                    if (progImage != m_lastProgImage) programImagesChanged = true;
                }
                if (!m_primed || !m_lastProgramValid || progId != m_lastProgId || progUbo != m_lastProgUbo) {
                    dirty |= MGPipeDirtyBit(MGPipeDirty::NewGlobalConstants);
                }
                if (!m_lastProgramValid || shaderChanged || progImage != m_lastProgImage ||
                    progBackend != m_lastProgBackend || progBlock != m_lastProgBlock || progWrite != m_lastProgWrite ||
                    progUbo != m_lastProgUbo) {
                    m_lastProgramValid = true;
                    m_lastProgId = progId;
                    m_lastProgLink = progLink;
                    m_lastProgImage = progImage;
                    m_lastProgBackend = progBackend;
                    m_lastProgBlock = progBlock;
                    m_lastProgWrite = progWrite;
                    m_lastProgUbo = progUbo;
                }
            } else if (const auto& pipeline = ctx.GetBoundProgramPipeline(); pipeline) {
                using Pipeline = MG_State::GLState::ProgramPipelineObject;
                static_assert(sizeof(Pipeline::DrawProgramSignature) ==
                                  2 * Pipeline::kGraphicsStageCount * sizeof(Uint64),
                              "bit 6 reads the {lifetimeId, linkVersion} pair per graphics "
                              "stage that ComputeDrawProgramSignature packs");
                static_assert(sizeof(Pipeline::UniformMirrorVersions) ==
                                  2 * Pipeline::kGraphicsStageCount * sizeof(Uint64),
                              "bits 7 and 8 read the four counters per graphics stage that "
                              "ComputeUniformMirrorVersions packs");
                Uint64 stageLinks = static_cast<Uint64>(ctx.GetBoundProgramPipelineName());
                Uint64 stageState = 0;
                Uint64 stageImages = 0;
                Uint64 stageOpaque = 0;
                for (SizeT stage = 0; stage < Pipeline::kGraphicsStageCount; ++stage) {
                    const auto& staged = pipeline->GetStageProgram(static_cast<ShaderStage>(stage));
                    if (!staged) continue;
                    stageLinks = MGPipeMixShutter(MGPipeMixShutter(stageLinks, staged->GetLifetimeId()),
                                                  staged->GetLinkVersion());
                    stageState = MGPipeMixShutter(
                        MGPipeMixShutter(
                            MGPipeMixShutter(stageState, staged->GetBackendStateVersion()),
                            MGPipeMixShutter(staged->GetUBOContentVersion(), staged->GetBlockBindingVersion())),
                        staged->GetUniformWriteSetVersion());
                    stageImages = MGPipeMixShutter(stageImages, staged->GetImageUnitVersion());
                    stageOpaque = MGPipeMixShutter(stageOpaque, staged->GetBackendStateVersion());
                }
                stageState = MGPipeMixShutter(stageLinks, stageState);
                const Uint64 pipeBindings = MGPipeMixShutter(stageState, stageImages);
                const Uint64 pipeProgImages = MGPipeMixShutter(stageLinks, stageImages);
                const Uint64 pipeOpaque = MGPipeMixShutter(stageLinks, stageOpaque);
                if (!m_primed || m_lastProgramValid || !m_lastPipelineValid || stageLinks != m_lastShader) {
                    dirty |= MGPipeDirtyBit(MGPipeDirty::NewShader);
                    shaderChanged = true;
                }
                if (!m_primed || m_lastProgramValid || !m_lastPipelineValid || pipeBindings != m_lastBindings) {
                    dirty |= MGPipeDirtyBit(MGPipeDirty::NewShaderBindings);
                }
                if (!m_primed || m_lastProgramValid || !m_lastPipelineValid || stageState != m_lastConstants) {
                    dirty |= MGPipeDirtyBit(MGPipeDirty::NewGlobalConstants);
                }
                if (!m_primed || m_lastProgramValid || !m_lastPipelineValid || pipeProgImages != m_lastProgramImages) {
                    programImagesChanged = true;
                }
                if (!m_primed || m_lastProgramValid || !m_lastPipelineValid || pipeOpaque != m_lastOpaqueUnits) {
                    opaqueUnitsChanged = true;
                }
                m_lastProgramValid = false;
                m_lastPipelineValid = true;
                m_lastShader = stageLinks;
                m_lastBindings = pipeBindings;
                m_lastConstants = stageState;
                m_lastProgramImages = pipeProgImages;
                m_lastOpaqueUnits = pipeOpaque;
            } else {
                if (!m_primed || m_lastProgramValid || m_lastPipelineValid) {
                    dirty |= MGPipeDirtyBit(MGPipeDirty::NewShader) | MGPipeDirtyBit(MGPipeDirty::NewShaderBindings) |
                             MGPipeDirtyBit(MGPipeDirty::NewGlobalConstants);
                    shaderChanged = true;
                    opaqueUnitsChanged = true;
                    programImagesChanged = true;
                    m_lastProgramValid = false;
                    m_lastPipelineValid = false;
                }
            }

            const Uint64 fbAttach = ctx.GetAnyFramebufferAttachmentGeneration();
            const Uint64 fbDraw =
                m_framebufferBind.Observe(ctx.GetFramebufferBindingSlot(FramebufferTarget::Draw).GetVersion());
            const Uint64 fbRead =
                m_readFramebufferBind.Observe(ctx.GetFramebufferBindingSlot(FramebufferTarget::Read).GetVersion());
            if (!m_primed || fbAttach != m_lastFbAttach || fbDraw != m_lastFbDraw || fbRead != m_lastFbRead) {
                dirty |= MGPipeDirtyBit(MGPipeDirty::NewFramebuffer);
                m_lastFbAttach = fbAttach;
                m_lastFbDraw = fbDraw;
                m_lastFbRead = fbRead;
            }

            const Uint64 textureContent = ctx.GetAnyTextureContentGeneration();
            const Uint64 textureParams = ctx.GetAnyTextureParamsGeneration();
            const Uint64 textureBind = ctx.GetTextureBindGeneration();
            const Uint64 samplingRes = ctx.GetSamplingResolutionGeneration();
            const Bool texContentChanged = !m_primed || textureContent != m_lastTexContent;
            const Bool texParamsChanged = !m_primed || textureParams != m_lastTexParams;
            const Bool texBindChanged = !m_primed || textureBind != m_lastTexBind;
            const Bool samplingResChanged = !m_primed || samplingRes != m_lastSamplingRes;
            if (texContentChanged || texParamsChanged || texBindChanged || opaqueUnitsChanged) {
                dirty |= MGPipeDirtyBit(MGPipeDirty::NewSamplerViews);
            }
            if (texParamsChanged || samplingResChanged || texBindChanged) {
                dirty |= MGPipeDirtyBit(MGPipeDirty::NewSamplers);
            }
            if (texContentChanged || texParamsChanged || texBindChanged || programImagesChanged) {
                dirty |= MGPipeDirtyBit(MGPipeDirty::NewShaderImages);
            }
            if (texContentChanged || texParamsChanged || texBindChanged || samplingResChanged) {
                m_lastTexContent = textureContent;
                m_lastTexParams = textureParams;
                m_lastTexBind = textureBind;
                m_lastSamplingRes = samplingRes;
            }

            const Uint64 uboBindGen = ctx.GetBufferBindPointGeneration(BufferTarget::Uniform);
            if (!m_primed || uboBindGen != m_lastUboBindGen || shaderChanged) {
                dirty |= MGPipeDirtyBit(MGPipeDirty::NewConstBuffers);
                m_lastUboBindGen = uboBindGen;
            }
            const Uint64 ssboBindGen = ctx.GetBufferBindPointGeneration(BufferTarget::ShaderStorage);
            const Uint64 acboBindGen = ctx.GetBufferBindPointGeneration(BufferTarget::AtomicCounter);
            if (!m_primed || ssboBindGen != m_lastSsboBindGen || acboBindGen != m_lastAcboBindGen) {
                dirty |= MGPipeDirtyBit(MGPipeDirty::NewShaderBuffers);
                m_lastSsboBindGen = ssboBindGen;
                m_lastAcboBindGen = acboBindGen;
            }
            const Uint64 xfbBindGen = ctx.GetBufferBindPointGeneration(BufferTarget::TransformFeedback);
            const Uint64 xfbGen = ctx.GetTransformFeedbackGeneration();
            if (!m_primed || xfbBindGen != m_lastXfbBindGen || xfbGen != m_lastXfbGen) {
                dirty |= MGPipeDirtyBit(MGPipeDirty::NewSoTargets);
                m_lastXfbBindGen = xfbBindGen;
                m_lastXfbGen = xfbGen;
            }

            const Int maxTextureUnit = ctx.GetMaxTouchedTextureUnit();
            if (!m_primed || maxTextureUnit != m_lastMaxTextureUnit) {
                dirty |= MGPipeDirtyBit(MGPipeDirty::NewSamplerViews) | MGPipeDirtyBit(MGPipeDirty::NewSamplers);
                m_lastMaxTextureUnit = maxTextureUnit;
            }

            const auto& group = *ctx.GetShareGroup();
            if (group.HasSeveralContexts()) {
                using SharedClock = MG_State::GLState::ShareGroupState::SharedClock;
                const SharedClocks clocks{group.ReadSharedClock(SharedClock::FramebufferAttachment),
                                          group.ReadSharedClock(SharedClock::TextureContent),
                                          group.ReadSharedClock(SharedClock::TextureParams),
                                          group.ReadSharedClock(SharedClock::SamplingResolution)};
                const Bool content = clocks.TextureContent != m_lastSharedClocks.TextureContent;
                const Bool params = clocks.TextureParams != m_lastSharedClocks.TextureParams;
                if (clocks.FramebufferAttachment != m_lastSharedClocks.FramebufferAttachment) {
                    dirty |= MGPipeDirtyBit(MGPipeDirty::NewFramebuffer);
                }
                if (content || params) {
                    dirty |=
                        MGPipeDirtyBit(MGPipeDirty::NewSamplerViews) | MGPipeDirtyBit(MGPipeDirty::NewShaderImages);
                }
                if (params || clocks.SamplingResolution != m_lastSharedClocks.SamplingResolution) {
                    dirty |= MGPipeDirtyBit(MGPipeDirty::NewSamplers);
                }
                m_lastSharedClocks = clocks;
            }

            const Uint64 packVersion = ctx.GetPixelStorePackVersion();
            if (!m_primed || packVersion != m_lastPackVersion) {
                const PixelStoreParameters pack = ctx.GetPixelStoreParameters(false);
                if (!m_primed || std::memcmp(&pack, &m_pack, sizeof(pack)) != 0) {
                    dirty |= MGPipeDirtyBit(MGPipeDirty::NewPixelPack);
                    m_pack = pack;
                }
                m_lastPackVersion = packVersion;
            }

            if (!m_primed || (dirty & MGPipeDirtyBit(MGPipeDirty::NewRenderState)) != 0) {
                const RenderStateParameters& render = ctx.GetRenderStateParameters();
                PatchTrio patch{};
                patch.PatchVertices = render.PatchVertices;
                for (SizeT i = 0; i < 4; ++i)
                    patch.Outer[i] = render.PatchDefaultOuterLevel[i];
                for (SizeT i = 0; i < 2; ++i)
                    patch.Inner[i] = render.PatchDefaultInnerLevel[i];
                if (!m_primed || std::memcmp(&patch, &m_patch, sizeof(patch)) != 0) {
                    dirty |= MGPipeDirtyBit(MGPipeDirty::NewPatchState);
                    m_patch = patch;
                }
            }

            m_primed = true;
            m_freshlyPrimed = !wasPrimed;
            m_lastDirty = dirty;

            if (MG_Util::PipeStats::Enabled()) {
                const SizeT cls = static_cast<SizeT>(verbClass);
                ++m_walks[cls];
                for (SizeT i = 0; i < kMGPipeDirtyCount; ++i) {
                    if (dirty & (Uint32{1} << static_cast<Uint32>(i))) ++m_fires[i][cls];
                }
            }
            return dirty;
        }

        // The caller has proved that only vertex bindings and ordinary vec3 uniforms
        // could change. Check program versions too, including first writes and relinks.
        Bool IndexedDrawProgramMatches(const GLContext& ctx, const MG_State::GLState::ProgramObject& program) const {
            if (!m_primed || m_contextId != ctx.GetTextureContextId() || !m_lastProgramValid ||
                m_pendingBaseInstance != 0)
                return false;
            return program.GetLifetimeId() == m_lastProgId && program.GetLinkVersion() == m_lastProgLink &&
                   program.GetImageUnitVersion() == m_lastProgImage &&
                   program.GetBackendStateVersion() == m_lastProgBackend &&
                   program.GetBlockBindingVersion() == m_lastProgBlock &&
                   program.GetUniformWriteSetVersion() == m_lastProgWrite;
        }

        Bool UpdateIndexedDraw(GLContext& ctx) {
            const auto* program = ctx.GetCurrentProgram().get();
            if (!program || !IndexedDrawProgramMatches(ctx, *program)) return false;

            m_lastDirty = 0;
            m_freshlyPrimed = false;
            UpdateVertexInput(ctx, m_lastDirty);
            const Uint64 constants = program->GetUBOContentVersion();
            if (constants != m_lastProgUbo) {
                m_lastProgUbo = constants;
                m_lastDirty |= MGPipeDirtyBit(MGPipeDirty::NewGlobalConstants);
            }
            return true;
        }

        // Context teardown, server reset, a unit test's fixture. The next Update returns
        // every bit set, which is what makes the first verb on a fresh context publish a
        // complete state rather than an increment. Deliberately does NOT clear the fire
        // tallies: they are a per-run measurement, not per-context state.
        //
        // AND IT DELIBERATELY DOES NOT CLEAR m_pendingBaseInstance. Everything else this
        // function clears is a LATCH describing what the server was last told; the pending
        // base instance is THIS CALL'S ARGUMENT, written by the draw entry point one
        // statement before MGP_FILL and not yet read by anybody. Update() calls Reset() from
        // inside itself whenever the current GLContext pointer moves, so clearing it here
        // meant that `eglMakeCurrent(ctxB); glDrawArraysInstancedBaseInstance(..., 7)` put a
        // BaseInstance of 0 on the wire - one silently mis-shifted instanced draw per context
        // switch, on the emulation path, with nothing to catch it. The value is cleared by the
        // verb that consumes it (PipeFill.cpp's step 3, and its no-context early return) and
        // by MGPipeLeaveVerb, which is where a per-call argument belongs.
        void Reset() {
            m_lastRenderVer = 0;
            m_lastPipeVer = 0;
            m_lastAttribDefGen = 0;
            m_lastVaoLifetime = 0;
            m_lastVaoConfig = 0;
            m_lastIndexObjKnown = false;
            m_lastProgramValid = false;
            m_lastPipelineValid = false;
            m_lastPackVersion = ~Uint64{0};
            m_lastMaxTextureUnit = -1;
            m_lastSharedClocks = SharedClocks{};
            m_renderStateVersion.Reset();
            m_pipelineStateVersion.Reset();
            m_framebufferBind.Reset();
            m_readFramebufferBind.Reset();
            m_indexSlotVersion.Reset();
            m_pack = PixelStoreParameters{};
            m_patch = PatchTrio{};
            m_staged = RenderStateParameters{};
            m_stagedAttribs = AttribDefaults{};
            m_context = nullptr;
            m_contextId = 0;
            m_lastDirty = 0;
            m_primed = false;
            m_freshlyPrimed = false;
        }

        void ResetCounters() {
            std::memset(m_fires, 0, sizeof(m_fires));
            std::memset(m_walks, 0, sizeof(m_walks));
        }

        Uint64 FireCount(MGPipeDirty bit, MGPipeVerbClass verbClass) const {
            return m_fires[Index(bit)][static_cast<SizeT>(verbClass)];
        }
        Uint64 FireCount(MGPipeDirty bit) const {
            Uint64 total = 0;
            for (SizeT i = 0; i < kMGPipeVerbClassCount; ++i)
                total += m_fires[Index(bit)][i];
            return total;
        }
        Uint64 WalkCount(MGPipeVerbClass verbClass) const { return m_walks[static_cast<SizeT>(verbClass)]; }
        Uint64 WalkCount() const {
            Uint64 total = 0;
            for (SizeT i = 0; i < kMGPipeVerbClassCount; ++i)
                total += m_walks[i];
            return total;
        }

        Uint32 LastDirty() const { return m_lastDirty; }
        Bool Primed() const { return m_primed; }
        // True when the LAST Update was the first one after a Reset - a fresh context, or a
        // server reset. The emission step reads it to send a COMPLETE state rather than an
        // increment against a staging mirror that describes a context that is gone.
        Bool FreshlyPrimed() const { return m_freshlyPrimed; }

        // "What the server has" (P2 brief D8). set_dynamic_state sends the dynamic chunks
        // that differ from this, which is the chunk-level suppressor; a chunk that
        // memcmp-matches is not sent at all.
        RenderStateParameters& Staged() { return m_staged; }
        const RenderStateParameters& Staged() const { return m_staged; }

        // The same mirror for the 32 glVertexAttrib* defaults: set_vertex_attrib_defaults
        // names only the attributes that differ from it, which is the var-tail's own
        // suppressor underneath D11's set-hash one.
        using AttribDefaults = Array<MG_State::GLState::CurrentVertexAttributeValue,
                                     MG_State::GLState::VertexArrayObject::MAX_VERTEX_ATTRIBS>;
        AttribDefaults& StagedAttribDefaults() { return m_stagedAttribs; }
        const AttribDefaults& StagedAttribDefaults() const { return m_stagedAttribs; }

        // The draw's vertex-fetch base instance, held here because bit 9's shutter mixes it in:
        // it is a field of set_vertex_buffers and an input to its content hash. The three
        // *BaseInstance draw entry points set it just before the fill. In production only the
        // validate point clears it, on both exits of PipeFill.cpp (after emission and on the
        // no-live-context early return); MGPipeLeaveVerb also clears it, but only tests call
        // that. Reset() must not clear it: it is the current call's argument, not a latch.
        void SetPendingBaseInstance(Uint32 baseInstance) { m_pendingBaseInstance = baseInstance; }
        Uint32 PendingBaseInstance() const { return m_pendingBaseInstance; }
        void ClearPendingBaseInstance() { m_pendingBaseInstance = 0; }

    private:
        void UpdateVertexInput(GLContext& ctx, Uint32& dirty) {
            const auto& vao = ctx.GetBoundVertexArray();
            const Uint64 vaoLifetime = vao ? vao->GetLifetimeId() : 0;
            const Uint32 vaoConfig = vao ? vao->GetConfigVersion() : 0;
            const Bool vaoChanged = !m_primed || vaoLifetime != m_lastVaoLifetime || vaoConfig != m_lastVaoConfig;
            if (vaoChanged) {
                dirty |= MGPipeDirtyBit(MGPipeDirty::NewVertexElements) |
                         MGPipeDirtyBit(MGPipeDirty::NewVertexBuffers) | MGPipeDirtyBit(MGPipeDirty::NewIndexBuffer);
                m_lastVaoLifetime = vaoLifetime;
                m_lastVaoConfig = vaoConfig;
            }

            const Uint64 vaoAttrGen = ctx.GetAnyVaoAttributeGeneration();
            if (!m_primed || vaoChanged || vaoAttrGen != m_lastVaoAttrGen ||
                m_pendingBaseInstance != m_lastBaseInstance) {
                dirty |= MGPipeDirtyBit(MGPipeDirty::NewVertexBuffers);
                m_lastVaoAttrGen = vaoAttrGen;
                m_lastBaseInstance = m_pendingBaseInstance;
            }

            if (vao) {
                const auto& indexSlot = vao->GetIndexBufferBindingSlot();
                const Uint64 indexSlotVer = m_indexSlotVersion.Observe(indexSlot.GetVersion());
                if (vaoChanged) {
                    m_lastIndexSlotVer = indexSlotVer;
                    m_lastIndexObjKnown = false;
                } else {
                    const auto& indexObject = indexSlot.GetBoundObject();
                    const Uint64 indexObjLifetime = indexObject ? indexObject->GetLifetimeId() : 0;
                    if (!m_primed || indexSlotVer != m_lastIndexSlotVer ||
                        (m_lastIndexObjKnown && indexObjLifetime != m_lastIndexObjLifetime)) {
                        dirty |= MGPipeDirtyBit(MGPipeDirty::NewIndexBuffer);
                    }
                    m_lastIndexSlotVer = indexSlotVer;
                    m_lastIndexObjLifetime = indexObjLifetime;
                    m_lastIndexObjKnown = true;
                }
            } else if (!m_primed || vaoChanged) {
                m_lastIndexSlotVer = 0;
                m_lastIndexObjLifetime = 0;
                m_lastIndexObjKnown = true;
            }
        }

        static constexpr SizeT Index(MGPipeDirty bit) { return static_cast<SizeT>(bit); }

        struct PatchTrio {
            Uint PatchVertices;
            Float Outer[4];
            Float Inner[2];
        };
        // The share group's four clocks as of this context's last walk (C8).
        struct SharedClocks {
            Uint64 FramebufferAttachment;
            Uint64 TextureContent;
            Uint64 TextureParams;
            Uint64 SamplingResolution;
        };

        Uint64 m_lastRenderVer = 0;
        Uint64 m_lastPipeVer = 0;
        Uint64 m_lastAttribDefGen = 0;
        Uint64 m_lastVaoLifetime = 0;
        Uint32 m_lastVaoConfig = 0;
        Bool m_lastIndexObjKnown = false;
        Bool m_lastProgramValid = false;
        Bool m_lastPipelineValid = false;
        Uint64 m_lastProgId = 0, m_lastProgLink = 0, m_lastProgImage = 0, m_lastProgBackend = 0;
        Uint64 m_lastProgBlock = 0, m_lastProgWrite = 0, m_lastProgUbo = 0;
        Uint64 m_lastShader = 0, m_lastBindings = 0, m_lastConstants = 0;
        Uint64 m_lastProgramImages = 0, m_lastOpaqueUnits = 0;
        Uint64 m_lastVaoAttrGen = 0;
        Uint32 m_lastBaseInstance = 0;
        Uint64 m_lastIndexSlotVer = 0, m_lastIndexObjLifetime = 0;
        Uint64 m_lastFbAttach = 0, m_lastFbDraw = 0, m_lastFbRead = 0;
        Uint64 m_lastTexContent = 0, m_lastTexParams = 0, m_lastTexBind = 0, m_lastSamplingRes = 0;
        Uint64 m_lastUboBindGen = 0;
        Uint64 m_lastSsboBindGen = 0, m_lastAcboBindGen = 0;
        Uint64 m_lastXfbBindGen = 0, m_lastXfbGen = 0;
        Uint64 m_lastPackVersion = ~Uint64{0};
        Int m_lastMaxTextureUnit = -1;
        SharedClocks m_lastSharedClocks{};
        MGPipeWidenedCounter m_renderStateVersion;
        MGPipeWidenedCounter m_pipelineStateVersion;
        // The draw framebuffer BINDING slot version, widened for the same reason: a Uint16
        // that wrapped would let a composite shutter repeat and cost a missed fire.
        MGPipeWidenedCounter m_framebufferBind;
        // P4a: the READ framebuffer binding slot's version, its own counter for the same
        // reason the draw one exists. Two counters rather than one over both slots: a single
        // widened counter fed two independent Uint16s reads a decrease as a wrap on every
        // alternation and would add 65536 per switch, which costs nothing in correctness
        // (over-firing) but makes the high word meaningless.
        MGPipeWidenedCounter m_readFramebufferBind;
        // The BOUND VAO's element-array slot version, widened for the same reason. One
        // counter over a slot that changes with the bound VAO: a stale high word can only
        // ADD a fire, never drop one, and the VAO identity in the same mix is what makes a
        // switch between two VAOs differ whatever their slot versions read.
        MGPipeWidenedCounter m_indexSlotVersion;
        Uint32 m_pendingBaseInstance = 0;
        // Bits 2 and 3 are BitwiseEqual shutters, not counters.
        PixelStoreParameters m_pack{};
        PatchTrio m_patch{};

        RenderStateParameters m_staged{};
        AttribDefaults m_stagedAttribs{};

        const void* m_context = nullptr;
        Uint64 m_contextId = 0;
        Uint32 m_lastDirty = 0;
        Bool m_primed = false;
        Bool m_freshlyPrimed = false;

        Uint64 m_fires[kMGPipeDirtyCount][kMGPipeVerbClassCount]{};
        Uint64 m_walks[kMGPipeVerbClassCount]{};
    };

    // ONE attribute default, flattened onto the wire (P2 brief D10, AMENDED at P5c rv). A
    // named function rather than four lines inside the emitter because this flattening is the
    // whole correctness question of set_vertex_attrib_defaults: a CurrentVertexAttributeValue
    // is one value in three views and GLContext converts NUMERICALLY between them, so four
    // words alone are not the value - glVertexAttrib4f(loc, 1.5f, ...) leaves 1 in intValue
    // and 0x3FC00000 in floatValue. Since rv the record carries ALL THREE VIEWS VERBATIM
    // (MGPAttribValue::FloatView/IntView/UintView, CONTRACT-P5C.md §5.3) and the applier writes
    // each view from its own array; ValueClass is the record of which view the application
    // wrote directly, kept for the comparator and for readers - the applier no longer needs
    // it to rebuild anything.
    inline void MGPipeFillAttribValue(Uint32 location, const MG_State::GLState::CurrentVertexAttributeValue& value,
                                      Uint32 writtenClass, MGPAttribValue& out) {
        out = MGPAttribValue{};
        out.Location = location;
        out.ValueClass = static_cast<Uint8>(writtenClass);
        static_assert(sizeof(out.FloatView) == sizeof(value.floatValue), "MGPAttribValue's views are four words each");
        static_assert(sizeof(out.IntView) == sizeof(value.intValue) && sizeof(out.UintView) == sizeof(value.uintValue),
                      "MGPAttribValue's views are four words each");
        std::memcpy(out.FloatView, value.floatValue.data(), sizeof(out.FloatView));
        std::memcpy(out.IntView, value.intValue.data(), sizeof(out.IntView));
        std::memcpy(out.UintView, value.uintValue.data(), sizeof(out.UintView));
    }

    // The monolith's one tracker. Under split there is one per client context; the context
    // identity check inside Update is what makes the single instance safe today.
    inline MGPipeTracker& MGPipeTrackerInstance() {
        // NEVER DESTROYED, for MGPipeSlots()' reason (MG_Impl/Pipe/SlotAllocator.cpp). The
        // rule is stated over the SET of MGPipe process singletons rather than over the two
        // that a frontend destructor reaches today: which of them a destructor reaches is a
        // property of the emitters, and the emitters change (C-1 added a second reaching
        // path in one commit). One allocation per process, no destructor to lose - this type
        // has none - and nothing can then answer a late call out of freed storage.
        static MGPipeTracker* tracker = new MGPipeTracker();
        return *tracker;
    }
} // namespace MobileGL::MG_Pipe
