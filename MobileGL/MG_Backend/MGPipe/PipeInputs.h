// MobileGL - MobileGL/MG_Backend/MGPipe/PipeInputs.h
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once
#include <MG_Pipe/MGPipe.h>
#include <MG_State/GLState/Core.h>

// Track local fill generations in debug builds.
#if (MOBILEGL_LOG_ACTIVE_LEVEL <= MOBILEGL_LOG_LEVEL_DEBUG)
#define MOBILEGL_PIPE_POISON 1
#else
#define MOBILEGL_PIPE_POISON 0
#endif

namespace MobileGL::MG_Pipe {
// TABLE 2 (CONTRACT-P5.md section 3, R-7): the four ownership classes, one per field, plus
// the seven sticky forwards' own rows. Included HERE rather than from MG_Pipe/MGPipe.h with
// gen_pipe.py's seven outputs, deliberately: MGPipe.h is in the PULL build's include closure
// and G1 admitted no symbol motion there (until P13 retired the pull build), while this header is
// what the backends include directly. It is also exactly the header the poison check below and the
// server's verb stamp both already see.
#include <MG_Pipe/generated/PipeFieldOwnership.inc>

    // PipeInputs.cpp. The poison Fatal with the verb's name ("<none>" before the first
    // verb): MGLOG_F + std::abort(), live at every log level on purpose - this is not
    // MOBILEGL_ASSERT, which is inert in INFO builds.
    [[noreturn]] void MGPipeInputPoisonFatalForVerb(MGPipeInputField field, MGPipeVerb verb);
    // kMGPipeVerbNames[verb], or "<none>" for kVerbCount (no verb has been filled yet).
    const char* MGPipeVerbName(MGPipeVerb verb);

#if MOBILEGL_PIPE_POISON
#define MGP_INPUT_CHECK(Field)                                                                                         \
    do {                                                                                                               \
        if (!::MobileGL::MG_Pipe::MGPipeInputFieldIsFresh(m_filled, (Field))) {                                        \
            ::MobileGL::MG_Pipe::MGPipeInputPoisonFatalForVerb((Field), m_currentVerb);                                \
        }                                                                                                              \
    } while (0)
#else
#define MGP_INPUT_CHECK(Field) ((void)0)
#endif

    // The V/O storage of every field that has storage, by field id. The seven F-class
    // (forwarded) fields have none. PipeInputs::VisitStorage dispatches on this list, which
    // is what keeps the comparator and the corruption injector one function each instead of
    // two sixty-way switches.
    // clang-format off
#define MGP_INPUT_STORAGE_LIST(X)                                                    \
    X(GetActiveTextureUnit,                        m_activeTextureUnit)              \
    X(GetBlendColor,                               m_blendColor)                     \
    X(GetBlendEquationIndexed,                     m_blendEquation)                  \
    X(GetBlendFuncIndexed,                         m_blendFunc)                      \
    X(GetBoundTransformFeedbackName,               m_boundTransformFeedbackName)     \
    X(GetBoundVertexArray,                         m_boundVertexArray)               \
    X(GetBufferBindingSlot,                        m_bufferBindingSlot)              \
    X(GetBufferBindingPoint,                       m_bufferBindingPointBase)         \
    X(GetTouchedBufferBindingPointCount,           m_touchedBindingPointCount)       \
    X(GetClampReadColor,                           m_clampReadColor)                 \
    X(GetClearColor,                               m_clearColor)                     \
    X(GetClearDepth,                               m_clearDepth)                     \
    X(GetClearStencil,                             m_clearStencil)                   \
    X(GetColorMaskIndexed,                         m_colorMask)                      \
    X(GetCullFaceMode,                             m_cullFaceMode)                   \
    X(GetCurrentVertexAttribute,                   m_currentVertexAttribute)         \
    X(GetDepthFunc,                                m_depthFunc)                      \
    X(GetDepthMask,                                m_depthMask)                      \
    X(GetDepthRangeIndexed,                        m_depthRange)                     \
    X(GetFramebufferBindingSlot,                   m_framebufferBindingSlot)         \
    X(GetImageTextureBinding,                      m_imageTextureBindingBase)        \
    X(GetLineWidth,                                m_lineWidth)                      \
    X(GetLogicOp,                                  m_logicOp)                        \
    X(GetMaxTouchedTextureUnit,                    m_maxTouchedTextureUnit)          \
    X(GetMinSampleShadingValue,                    m_minSampleShadingValue)          \
    X(GetPatchDefaultInnerLevel,                   m_patchDefaultInnerLevel)         \
    X(GetPatchDefaultOuterLevel,                   m_patchDefaultOuterLevel)         \
    X(GetPatchVertices,                            m_patchVertices)                  \
    X(GetPipelineStateVersion,                     m_pipelineStateVersion)           \
    X(GetPixelStoreParameters,                     m_pixelStore)                     \
    X(GetPolygonModeFront,                         m_polygonModeFront)               \
    X(GetPolygonOffsetFactor,                      m_polygonOffsetFactor)            \
    X(GetPolygonOffsetUnits,                       m_polygonOffsetUnits)             \
    X(GetPrimitiveRestartIndex,                    m_primitiveRestartIndex)          \
    X(GetProgramForDispatch,                       m_programForDispatch)             \
    X(GetProgramForDraw,                           m_programForDraw)                 \
    X(GetProvokingVertexMode,                      m_provokingVertexMode)            \
    X(GetRenderStateParameters,                    m_renderState)                    \
    X(GetRenderStateParametersVersion,             m_renderStateParametersVersion)   \
    X(GetSamplingResolutionGeneration,             m_samplingResolutionGeneration)   \
    X(GetScissorBox,                               m_scissorBox)                     \
    X(GetStencilState,                             m_stencil)                        \
    X(GetTextureBindGeneration,                    m_textureBindGeneration)          \
    X(GetTextureContextId,                         m_textureContextId)               \
    X(GetTextureUnitObject,                        m_textureUnitBase)                \
    X(GetTransformFeedbackCapturedVertices,        m_transformFeedbackCapturedVertices) \
    X(GetTransformFeedbackGeneration,              m_transformFeedbackGeneration)    \
    X(GetTransformFeedbackPausedPrimitiveCounter,  m_transformFeedbackPausedPrimitiveCounter) \
    X(GetTransformFeedbackProgram,                 m_transformFeedbackProgram)       \
    X(GetViewport,                                 m_viewport)                       \
    X(GetViewportIndexed,                          m_viewportIndexed)                \
    X(IsCapabilityEnabled,                         m_capability)                     \
    X(IsCapabilityEnabledIndexed,                  m_capabilityIndexed)              \
    X(IsTransformFeedbackActive,                   m_transformFeedbackActive)        \
    X(IsTransformFeedbackPaused,                   m_transformFeedbackPaused)        \
    X(GetBoundTransformFeedbackLifetimeId,         m_boundTransformFeedbackLifetimeId)
    // clang-format on

    // The seven F-class fields, for the arithmetic below and for the sticky table's proof.
    // The forwarded set IS the sticky set (PipeFields.def marks the same seven rows F and
    // sticky), so an eighth sticky row without a forwarder is refused here, not by a test.
    inline constexpr SizeT kMGPipeForwardedFieldCount = 7;
    static_assert(kMGPipeForwardedFieldCount == kMGPipeInputStickyFieldCount,
                  "the forwarded (F-class) fields and the sticky fields of PipeFields.def are the same seven rows");

    // The block the backends read instead of GLContext (ARCHITECTURE.md §9.2). Each accessor
    // keeps the name, parameters and return type of its GLContext counterpart (Core.h).
    //   V (value)    copied from GLContext at fill time through the same accessor, so no
    //                derivation is re-implemented here.
    //   O (object)   a SharedPtr copy, or a raw pointer into a GLContext-owned slot or array.
    //   F (forward)  argument-keyed lookups and reverse-channel calls, defined in PipeFill.cpp
    //                (MG_Impl/Pipe); sticky, stamped by the first fill that sees a live context.
    // Other accessors run MGP_INPUT_CHECK then MGP_INPUT_VERIFY_READ; both compile away when off.
    struct PipeInputs {
        using GLContext = MG_State::GLState::GLContext;
        using BufferObject = MG_State::GLState::BufferObject;
        using BufferTarget = ::MobileGL::BufferTarget;
        using FramebufferObject = MG_State::GLState::FramebufferObject;
        using FramebufferTarget = ::MobileGL::FramebufferTarget;
        using VertexArrayObject = MG_State::GLState::VertexArrayObject;
        using ProgramObject = MG_State::GLState::ProgramObject;
        using ITextureObject = MG_State::GLState::ITextureObject;
        using TextureUnit = MG_State::GLState::TextureUnit;
        using ImageTextureBinding = MG_State::GLState::ImageTextureBinding;
        using CurrentVertexAttributeValue = MG_State::GLState::CurrentVertexAttributeValue;

        static constexpr SizeT kBufferTargetCount = static_cast<SizeT>(BufferTarget::BufferTargetCount);
        static constexpr SizeT kFramebufferTargetCount = static_cast<SizeT>(FramebufferTarget::FramebufferTargetCount);
        static constexpr SizeT kCapabilityCount = static_cast<SizeT>(CapabilityInput::CapabilityInputCount);
        static constexpr SizeT kMaxViewports = RenderStateParameters::MAX_VIEWPORTS;
        static constexpr SizeT kMaxVertexAttribs = VertexArrayObject::MAX_VERTEX_ATTRIBS;
        static constexpr SizeT kStencilFaceCount = static_cast<SizeT>(StencilFace::StencilFaceCount);

        // IsCapabilityEnabledIndexed's two indexed capabilities, the only ones GLContext keeps
        // indexed state for (RenderState::IsCapabilityEnabledIndexed).
        struct IndexedCapabilities {
            Bool Blend[kMGMaxDrawBuffers];
            Bool ScissorTest[kMaxViewports];
        };

        // ---- identity / liveness (not fields) ----
        // Whether a live GLContext exists. Forwarded (PipeFill.cpp): under push gPipeInputs
        // must be true as soon as a context exists, fill or no fill, which is what today's
        // null-context guards test.
        Bool IsLive() const;
        // The live GLContext's address at the last fill; serves gPipeInputs.
        const void* ContextIdentity() const { return m_contextIdentity; }
        // The verb of the last fill, kVerbCount before the first one.
        MGPipeVerb CurrentVerb() const { return m_currentVerb; }
#if MOBILEGL_PIPE_POISON
        const MGPipeFilledState& FilledState() const { return m_filled; }
#endif
        // ---- V: values ----
        Int GetActiveTextureUnit() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetActiveTextureUnit);
            return m_activeTextureUnit;
        }
        const FloatVec4& GetBlendColor() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetBlendColor);
            return m_blendColor;
        }
        void GetBlendEquationIndexed(Uint index, BlendEquation& color, BlendEquation& alpha) const {
            MGP_INPUT_CHECK(MGPipeInputField::GetBlendEquationIndexed);
            if (index >= kMGMaxDrawBuffers) {
                MOBILEGL_ASSERT(false, "Blend equation index out of range: %u", index);
                return;
            }
            color = m_blendEquation[index][0];
            alpha = m_blendEquation[index][1];
        }
        void GetBlendFuncIndexed(Uint index, BlendFactor& srcRGB, BlendFactor& dstRGB, BlendFactor& srcAlpha,
                                 BlendFactor& dstAlpha) const {
            MGP_INPUT_CHECK(MGPipeInputField::GetBlendFuncIndexed);
            if (index >= kMGMaxDrawBuffers) {
                MOBILEGL_ASSERT(false, "Blend func index out of range: %u", index);
                return;
            }
            srcRGB = m_blendFunc[index][0];
            dstRGB = m_blendFunc[index][1];
            srcAlpha = m_blendFunc[index][2];
            dstAlpha = m_blendFunc[index][3];
        }
        // Dead field: filled, read by no backend since the D21 XFB counter-slot rekey; kept so
        // the vendored inventory row keeps its mapping (Coverage.def).
        Uint GetBoundTransformFeedbackName() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetBoundTransformFeedbackName);
            return m_boundTransformFeedbackName;
        }
        SizeT GetTouchedBufferBindingPointCount(BufferTarget target) const {
            MGP_INPUT_CHECK(MGPipeInputField::GetTouchedBufferBindingPointCount);
            return m_touchedBindingPointCount[static_cast<SizeT>(target)];
        }
        GLenum GetClampReadColor() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetClampReadColor);
            return m_clampReadColor;
        }
        const FloatVec4& GetClearColor() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetClearColor);
            return m_clearColor;
        }
        Float GetClearDepth() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetClearDepth);
            return m_clearDepth;
        }
        Uint32 GetClearStencil() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetClearStencil);
            return m_clearStencil;
        }
        BoolVec4 GetColorMaskIndexed(Uint index) const {
            MGP_INPUT_CHECK(MGPipeInputField::GetColorMaskIndexed);
            return m_colorMask[index];
        }
        CullFaceMode GetCullFaceMode() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetCullFaceMode);
            return m_cullFaceMode;
        }
        const CurrentVertexAttributeValue& GetCurrentVertexAttribute(Uint index) const {
            MGP_INPUT_CHECK(MGPipeInputField::GetCurrentVertexAttribute);
            if (index >= kMaxVertexAttribs) {
                static const CurrentVertexAttributeValue defaultValue{};
                MGLOG_E_ONCE("PipeInputs::GetCurrentVertexAttribute: index %u is out of range", index);
                return defaultValue;
            }
            return m_currentVertexAttribute[index];
        }
        DepthTestFunc GetDepthFunc() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetDepthFunc);
            return m_depthFunc;
        }
        Bool GetDepthMask() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetDepthMask);
            return m_depthMask;
        }
        const FloatVec2& GetDepthRangeIndexed(Uint index) const {
            MGP_INPUT_CHECK(MGPipeInputField::GetDepthRangeIndexed);
            if (index >= kMaxViewports) {
                MOBILEGL_ASSERT(false, "Depth range index out of range: %u", index);
                return m_depthRange[0];
            }
            return m_depthRange[index];
        }
        Float GetLineWidth() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetLineWidth);
            return m_lineWidth;
        }
        LogicOperation GetLogicOp() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetLogicOp);
            return m_logicOp;
        }
        Int GetMaxTouchedTextureUnit() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetMaxTouchedTextureUnit);
            return m_maxTouchedTextureUnit;
        }
        Float GetMinSampleShadingValue() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetMinSampleShadingValue);
            return m_minSampleShadingValue;
        }
        const FloatVec2& GetPatchDefaultInnerLevel() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetPatchDefaultInnerLevel);
            return m_patchDefaultInnerLevel;
        }
        const FloatVec4& GetPatchDefaultOuterLevel() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetPatchDefaultOuterLevel);
            return m_patchDefaultOuterLevel;
        }
        Uint GetPatchVertices() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetPatchVertices);
            return m_patchVertices;
        }
        Uint GetPipelineStateVersion() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetPipelineStateVersion);
            return m_pipelineStateVersion;
        }
        Uint GetRenderStateParametersVersion() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetRenderStateParametersVersion);
            return m_renderStateParametersVersion;
        }
        // THE ONE FIELD TABLE 2 NARROWS BY ARGUMENT. m_pixelStore[2] is one array indexed by
        // this accessor's own argument, exactly as m_bufferBindingSlot[15] is indexed by a
        // BufferTarget, and Coverage.def's GetBufferBindingSlot row already rules that such a field stays ONE row.
        // Only [0] (pack) has a carrier - set_pixel_pack_state, which the applier writes
        // (MGPipeApplySetPixelPackState) - so the field is APPLIER-DERIVED and the UNPACK half is FATAL:
        // every gPipeInputs->GetPixelStoreParameters site in the tree passes false
        // (DirectGLES.cpp's PackStateFromContext, StoreReadbackRowsToClient and ReadPixels, Utils.cpp's
        // ClientReadback::StoreClientRows, RecordVerbSink::ReadBoundFramebufferTight and
        // VulkanRenderer::ReadDepthStencilImageToClient), and PipeFill.cpp's EmitPixelPackState says the same from
        // the other side: "nothing on the far side of the boundary reads unpack state".
        PixelStoreParameters GetPixelStoreParameters(Bool isUnpack) const {
            MGP_INPUT_CHECK(MGPipeInputField::GetPixelStoreParameters);
            return m_pixelStore[isUnpack ? 1 : 0];
        }
        GLenum GetPolygonModeFront() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetPolygonModeFront);
            return m_polygonModeFront;
        }
        Float GetPolygonOffsetFactor() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetPolygonOffsetFactor);
            return m_polygonOffsetFactor;
        }
        Float GetPolygonOffsetUnits() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetPolygonOffsetUnits);
            return m_polygonOffsetUnits;
        }
        Uint32 GetPrimitiveRestartIndex() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetPrimitiveRestartIndex);
            return m_primitiveRestartIndex;
        }
        ProvokingVertexMode GetProvokingVertexMode() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetProvokingVertexMode);
            return m_provokingVertexMode;
        }
        const RenderStateParameters& GetRenderStateParameters() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetRenderStateParameters);
            return m_renderState;
        }
        Uint64 GetSamplingResolutionGeneration() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetSamplingResolutionGeneration);
            return m_samplingResolutionGeneration;
        }
        const IntVec4& GetScissorBox() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetScissorBox);
            return m_scissorBox;
        }
        const StencilFaceState& GetStencilState(StencilFace face) const {
            MGP_INPUT_CHECK(MGPipeInputField::GetStencilState);
            return m_stencil[face == StencilFace::Back ? 1 : 0];
        }
        Uint64 GetTextureBindGeneration() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetTextureBindGeneration);
            return m_textureBindGeneration;
        }
        Uint64 GetTextureContextId() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetTextureContextId);
            return m_textureContextId;
        }
        Uint64 GetTransformFeedbackCapturedVertices() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetTransformFeedbackCapturedVertices);
            return m_transformFeedbackCapturedVertices;
        }
        Uint64 GetTransformFeedbackGeneration() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetTransformFeedbackGeneration);
            return m_transformFeedbackGeneration;
        }
        Uint64 GetTransformFeedbackPausedPrimitiveCounter() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetTransformFeedbackPausedPrimitiveCounter);
            return m_transformFeedbackPausedPrimitiveCounter;
        }
        Uint64 GetBoundTransformFeedbackLifetimeId() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetBoundTransformFeedbackLifetimeId);
            return m_boundTransformFeedbackLifetimeId;
        }
        IntVec4 GetViewport() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetViewport);
            return m_viewport;
        }
        const FloatVec4& GetViewportIndexed(Uint index) const {
            MGP_INPUT_CHECK(MGPipeInputField::GetViewportIndexed);
            if (index >= kMaxViewports) {
                MOBILEGL_ASSERT(false, "Viewport index out of range: %u", index);
                return m_viewportIndexed[0];
            }
            return m_viewportIndexed[index];
        }
        Bool IsCapabilityEnabled(CapabilityInput cap) const {
            MGP_INPUT_CHECK(MGPipeInputField::IsCapabilityEnabled);
            const auto index = static_cast<SizeT>(cap);
            return index < kCapabilityCount ? m_capability[index] : false;
        }
        // Blend and ScissorTest are the only indexed capabilities GLContext keeps; no backend
        // asks for another (VulkanRenderer asks Blend). Any other cap is a read the fill cannot
        // have served: Fatal{UnmigratedPipeInput} naming the field and the verb, the cap in a
        // preceding MGLOG_E.
        Bool IsCapabilityEnabledIndexed(CapabilityInput cap, Uint index) const {
            MGP_INPUT_CHECK(MGPipeInputField::IsCapabilityEnabledIndexed);
            if (cap == CapabilityInput::Blend) {
                return index < kMGMaxDrawBuffers ? m_capabilityIndexed.Blend[index] : false;
            }
            if (cap == CapabilityInput::ScissorTest) {
                return index < kMaxViewports ? m_capabilityIndexed.ScissorTest[index] : false;
            }
            MGLOG_E("PipeInputs::IsCapabilityEnabledIndexed: no indexed storage for cap=%d (index=%u)",
                    static_cast<int>(cap), index);
            MGPipeInputPoisonFatalForVerb(MGPipeInputField::IsCapabilityEnabledIndexed, m_currentVerb);
        }
        Bool IsTransformFeedbackActive() const {
            MGP_INPUT_CHECK(MGPipeInputField::IsTransformFeedbackActive);
            return m_transformFeedbackActive;
        }
        Bool IsTransformFeedbackPaused() const {
            MGP_INPUT_CHECK(MGPipeInputField::IsTransformFeedbackPaused);
            return m_transformFeedbackPaused;
        }

        // ---- O: object references ----
        const SharedPtr<VertexArrayObject>& GetBoundVertexArray() {
            MGP_INPUT_CHECK(MGPipeInputField::GetBoundVertexArray);
            return m_boundVertexArray;
        }
        // A target the fill left null (one outside GlobalBufferTargets / BufferBindPointTargets,
        // or a read before any fill) is a read the fill cannot have served: the poison Fatal,
        // the target in a preceding MGLOG_E.
        BindingSlot<BufferObject>& GetBufferBindingSlot(BufferTarget target) {
            MGP_INPUT_CHECK(MGPipeInputField::GetBufferBindingSlot);
            const auto index = static_cast<SizeT>(target);
            if (index >= kBufferTargetCount || m_bufferBindingSlot[index] == nullptr) {
                MGLOG_E("PipeInputs::GetBufferBindingSlot: no slot for target=%d", static_cast<int>(target));
                MGPipeInputPoisonFatalForVerb(MGPipeInputField::GetBufferBindingSlot, m_currentVerb);
            }
            return *m_bufferBindingSlot[index];
        }
        BindingSlotRange1D<BufferObject>& GetBufferBindingPoint(BufferTarget target, Uint index) {
            MGP_INPUT_CHECK(MGPipeInputField::GetBufferBindingPoint);
            const auto targetIndex = static_cast<SizeT>(target);
            if (targetIndex >= kBufferTargetCount || m_bufferBindingPointBase[targetIndex] == nullptr) {
                MGLOG_E("PipeInputs::GetBufferBindingPoint: no binding points for target=%d (index=%u)",
                        static_cast<int>(target), index);
                MGPipeInputPoisonFatalForVerb(MGPipeInputField::GetBufferBindingPoint, m_currentVerb);
            }
            // The live storage is Array<Array<BindingSlotRange1D, BufferBindingPointCount>, N>
            // (BufferState.h), so base[index] is the live slot GLContext would hand out.
            return m_bufferBindingPointBase[targetIndex][index];
        }
        BindingSlot<FramebufferObject>& GetFramebufferBindingSlot(FramebufferTarget target) {
            MGP_INPUT_CHECK(MGPipeInputField::GetFramebufferBindingSlot);
            const auto index = static_cast<SizeT>(target);
            if (index >= kFramebufferTargetCount || m_framebufferBindingSlot[index] == nullptr) {
                MGLOG_E("PipeInputs::GetFramebufferBindingSlot: no slot for target=%d", static_cast<int>(target));
                MGPipeInputPoisonFatalForVerb(MGPipeInputField::GetFramebufferBindingSlot, m_currentVerb);
            }
            return *m_framebufferBindingSlot[index];
        }
        ImageTextureBinding& GetImageTextureBinding(Int unit) {
            MGP_INPUT_CHECK(MGPipeInputField::GetImageTextureBinding);
            if (m_imageTextureBindingBase == nullptr) {
                MGPipeInputPoisonFatalForVerb(MGPipeInputField::GetImageTextureBinding, m_currentVerb);
            }
            return m_imageTextureBindingBase[unit];
        }
        const ImageTextureBinding& GetImageTextureBinding(Int unit) const {
            MGP_INPUT_CHECK(MGPipeInputField::GetImageTextureBinding);
            if (m_imageTextureBindingBase == nullptr) {
                MGPipeInputPoisonFatalForVerb(MGPipeInputField::GetImageTextureBinding, m_currentVerb);
            }
            return m_imageTextureBindingBase[unit];
        }
        const SharedPtr<ProgramObject>& GetProgramForDispatch() {
            MGP_INPUT_CHECK(MGPipeInputField::GetProgramForDispatch);
            return m_programForDispatch;
        }
        const SharedPtr<ProgramObject>& GetProgramForDraw() {
            MGP_INPUT_CHECK(MGPipeInputField::GetProgramForDraw);
            return m_programForDraw;
        }
        const SharedPtr<ProgramObject>& GetTransformFeedbackProgram() const {
            MGP_INPUT_CHECK(MGPipeInputField::GetTransformFeedbackProgram);
            return m_transformFeedbackProgram;
        }
        TextureUnit& GetTextureUnitObject(Int unit) {
            MGP_INPUT_CHECK(MGPipeInputField::GetTextureUnitObject);
            if (m_textureUnitBase == nullptr) {
                MGPipeInputPoisonFatalForVerb(MGPipeInputField::GetTextureUnitObject, m_currentVerb);
            }
            return m_textureUnitBase[unit];
        }

        // ---- F: forwarded to the live context (MG_Impl/Pipe/PipeFill.cpp); sticky ----
        // Each takes an argument that is not verb state - a GL name, a lifetime id, a target -
        // i.e. it is a lookup or a reverse-channel write, not a state read; there is no value
        // the filler could copy and no verb whose fill could make it stale. Phase C replaces
        // them with handle tables and callbacks.
        // They carry no MGP_INPUT_CHECK / MGP_INPUT_VERIFY_READ (the declared exception to
        // P1 brief D4's "every accessor body"): a forward is a live call, not a stored value,
        // and InvalidateCompileEnv is reached from backend initialization before any verb has
        // filled, where a check would be Fatal{...@<none>} on every start. Their sticky stamp
        // is therefore consulted by no accessor; the tests pin it through
        // MGPipeInputFieldIsFresh directly.
        SizeT GetBufferBindingPointCount(BufferTarget target) const;
        const SharedPtr<ProgramObject>& GetProgramObject(Uint index);
        const SharedPtr<ITextureObject>& GetTextureObject(Uint index);
        Bool HasOpenTransformFeedbackSpan(Uint64 lifetimeId) const;
        void InvalidateCompileEnv();
        Bool ValidateProgramName(Uint index) const;
        // Dropped with an MGLOG_E_ONCE when no context is live; today's guarded sites never
        // reach it without one.
        void RecordError(ErrorCode code, UniquePtr<ErrorInfo> info);

        // ---- the storage visitor ----
        // Calls fn(a.<member>, b.<member>) for the field's storage and returns its result; returns
        // false without calling fn for a forwarded field, which has none. The comparator's
        // per-field equality and the verify corruption injector are both one call of this.
        template <class Fn>
        static Bool VisitStorage(MGPipeInputField field, PipeInputs& a, PipeInputs& b, Fn&& fn) {
            switch (field) {
#define MGP_INPUT_VISIT(Field, Member)                                                                                 \
    case MGPipeInputField::Field:                                                                                      \
        return fn(a.Member, b.Member);
                MGP_INPUT_STORAGE_LIST(MGP_INPUT_VISIT)
#undef MGP_INPUT_VISIT
            default:
                return false;
            }
        }
        template <class Fn>
        static Bool VisitStorage(MGPipeInputField field, const PipeInputs& a, const PipeInputs& b, Fn&& fn) {
            switch (field) {
#define MGP_INPUT_VISIT(Field, Member)                                                                                 \
    case MGPipeInputField::Field:                                                                                      \
        return fn(a.Member, b.Member);
                MGP_INPUT_STORAGE_LIST(MGP_INPUT_VISIT)
#undef MGP_INPUT_VISIT
            default:
                return false;
            }
        }

    private:
        // The one door into the storage from the client side (MG_Impl/Pipe/PipeFill.cpp):
        // the filler's per-field copies and stamps, and the verify snapshot.
        friend struct MGPipeFillAccess;
        // The other door, and the one that exists because of what this block IS after P2:
        // the server's working RenderStateParameters. MG_Pipe/PipeApply.cpp scatters
        // bind_render_state's and set_dynamic_state's chunks straight into m_renderState,
        // which is why DirectGLES' SyncRenderState is not one line changed. It deliberately
        // does NOT stamp the poison generations - a stamp says "the filler published this
        // for THIS verb", which is the walk's statement, not the applier's.
        friend struct MGPipeApplyAccess;
        // THE THIRD DOOR, and the one the split phase needed that neither of the two above
        // could be: the SERVER's verb-boundary stamp (PipeInputs.cpp). MGPipeApplyAccess
        // deliberately does not stamp - see its comment above - and MGPipeFillAccess lives in
        // MG_Impl, which is the role the server does not have. So the stamp gets a door of its
        // own rather than a relaxation of either existing one.

        // ---- identity ----
        const void* m_contextIdentity = nullptr;
        Bool m_live = false;
        MGPipeVerb m_currentVerb = MGPipeVerb::kVerbCount;
#if MOBILEGL_PIPE_POISON
        MGPipeFilledState m_filled{};
#endif

        // ---- V ----
        Int m_activeTextureUnit = 0;
        FloatVec4 m_blendColor{};
        BlendEquation m_blendEquation[kMGMaxDrawBuffers][2]{};
        BlendFactor m_blendFunc[kMGMaxDrawBuffers][4]{};
        Uint m_boundTransformFeedbackName = 0;
        SizeT m_touchedBindingPointCount[kBufferTargetCount]{};
        GLenum m_clampReadColor = 0;
        FloatVec4 m_clearColor{};
        Float m_clearDepth = 0.f;
        Uint32 m_clearStencil = 0;
        BoolVec4 m_colorMask[kMGMaxDrawBuffers]{};
        CullFaceMode m_cullFaceMode{};
        CurrentVertexAttributeValue m_currentVertexAttribute[kMaxVertexAttribs]{};
        DepthTestFunc m_depthFunc{};
        Bool m_depthMask = false;
        FloatVec2 m_depthRange[kMaxViewports]{};
        Float m_lineWidth = 0.f;
        LogicOperation m_logicOp{};
        Int m_maxTouchedTextureUnit = -1;
        Float m_minSampleShadingValue = 0.f;
        FloatVec2 m_patchDefaultInnerLevel{};
        FloatVec4 m_patchDefaultOuterLevel{};
        Uint m_patchVertices = 0;
        Uint m_pipelineStateVersion = 0;
        Uint m_renderStateParametersVersion = 0;
        PixelStoreParameters m_pixelStore[2]{}; // [0] = pack, [1] = unpack
        GLenum m_polygonModeFront = 0;
        Float m_polygonOffsetFactor = 0.f;
        Float m_polygonOffsetUnits = 0.f;
        Uint32 m_primitiveRestartIndex = 0;
        ProvokingVertexMode m_provokingVertexMode{};
        RenderStateParameters m_renderState{};
        Uint64 m_samplingResolutionGeneration = 0;
        Uint64 m_textureBindGeneration = 0;
        Uint64 m_textureContextId = 0;
        IntVec4 m_scissorBox{};
        StencilFaceState m_stencil[kStencilFaceCount]{};
        Uint64 m_transformFeedbackCapturedVertices = 0;
        Uint64 m_transformFeedbackGeneration = 0;
        Uint64 m_transformFeedbackPausedPrimitiveCounter = 0;
        Uint64 m_boundTransformFeedbackLifetimeId = 0;
        IntVec4 m_viewport{};
        FloatVec4 m_viewportIndexed[kMaxViewports]{};
        Bool m_capability[kCapabilityCount]{};
        IndexedCapabilities m_capabilityIndexed{};
        Bool m_transformFeedbackActive = false;
        Bool m_transformFeedbackPaused = false;

        // ---- O ----
        SharedPtr<VertexArrayObject> m_boundVertexArray;
        BindingSlot<BufferObject>* m_bufferBindingSlot[kBufferTargetCount]{};
        BindingSlotRange1D<BufferObject>* m_bufferBindingPointBase[kBufferTargetCount]{};
        BindingSlot<FramebufferObject>* m_framebufferBindingSlot[kFramebufferTargetCount]{};
        ImageTextureBinding* m_imageTextureBindingBase = nullptr;
        SharedPtr<ProgramObject> m_programForDispatch;
        SharedPtr<ProgramObject> m_programForDraw;
        SharedPtr<ProgramObject> m_transformFeedbackProgram;
        TextureUnit* m_textureUnitBase = nullptr;
    };

    // The process-wide block, used by every thread outside a served session (see gPipeInputs
    // below). Deliberately leaked at exit, like pGLContext and pActiveBackendObject: its O-class
    // members can hold the last reference to frontend objects (a deleted but still bound VAO),
    // and destroying them from exit handlers would reach the slot allocator, emitters, applier
    // and backend twin tables after they are gone. A live context releases these references at
    // the fill point.
    inline PipeInputs& gPipeInputsDefault = *new PipeInputs();

    // ============================================================================
    // Which block `gPipeInputs` names
    // ============================================================================
    // Keep the shared input block address cached on each calling thread.
    class PipeInputsThreadSlot {
    public:
        constexpr PipeInputsThreadSlot() = default;
        PipeInputsThreadSlot(const PipeInputsThreadSlot&) = delete;
        PipeInputsThreadSlot& operator=(const PipeInputsThreadSlot&) = delete;
        // The block's address is `&*gPipeInputs`; the slot's own address names nothing.
        void operator&() const = delete;

        PipeInputs& Get() {
            PipeInputs* bound = m_bound;
            if (bound == nullptr) [[unlikely]]
                bound = m_bound = &gPipeInputsDefault;
            return *bound;
        }
        PipeInputs* operator->() { return &Get(); }
        PipeInputs& operator*() { return Get(); }
        operator PipeInputs&() { return Get(); }

    private:
        PipeInputs* m_bound = nullptr;
    };
    inline constinit thread_local PipeInputsThreadSlot gPipeInputs;

    // Every field has storage or is forwarded, and nothing else.
#define MGP_INPUT_COUNT_ONE(Field, Member) +1
    static_assert(0 MGP_INPUT_STORAGE_LIST(MGP_INPUT_COUNT_ONE) + kMGPipeForwardedFieldCount == kMGPipeInputFieldCount,
                  "MGP_INPUT_STORAGE_LIST plus the seven forwarded fields is not the PipeInputs field set");
#undef MGP_INPUT_COUNT_ONE
    // The docs budget ~20 KB; the block is a few KB.
    static_assert(sizeof(PipeInputs) < 20 * 1024, "PipeInputs outgrew its budget");

} // namespace MobileGL::MG_Pipe
