// MobileGL - MobileGL/MG_Backend/DirectGLES/DirectGLESCopy.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "DirectGLESInternal.h"
#include "ManagersInternal.h"
#include <Config.h>
#include <MG_Impl/GLImpl/Texture/MipmapGenerationPlan.h>

namespace MobileGL::MG_Backend::DirectGLES {
    namespace BufferImpl {
        // Called by the application's own glMemoryBarrier: a barrier that orders storage writes
        // already did the work.
        static void NoteShaderStorageWritesOrdered() {
            g_shaderStorageWritesUnordered = false;
        }

        void SyncComputeBuffers(Bool includeDispatchIndirectBuffer) {
#ifdef TRACY_ENABLE
            ZoneScopedC(TRACY_ZONECOLOR_BACKEND);
#endif
            ProcessDeferredBufferReleases();
            // THE COMPUTE PATH IS THE ONE THAT NEEDS THE FRONTEND-INDEXED UNIFORM PASS, and it
            // is why the uniform class is emitted at all: compute does NOT go through the
            // per-program block remap in BindCurrentProgramWithResources, so these are the
            // points a compute shader actually reads.
            SyncBufferBindingPoints(BufferTarget::Uniform, GL_UNIFORM_BUFFER);
            SyncBufferBindingPoints(BufferTarget::ShaderStorage, GL_SHADER_STORAGE_BUFFER);
            if (includeDispatchIndirectBuffer) {
                const auto& slot = MG_State::pGLContext->GetBufferBindingSlot(BufferTarget::DispatchIndirect);
                if (auto* resource = EnsureBufferResource(slot.GetBoundObject().get()); resource && resource->id)
                    BindBufferId(GL_DISPATCH_INDIRECT_BUFFER, resource->id);
            }
        }
    } // namespace BufferImpl

    void PrepareForCompute(Bool includeDispatchIndirectBuffer) {
#ifdef TRACY_ENABLE
        ZoneScopedC(TRACY_ZONECOLOR_BACKEND);
#endif
        // Single per-dispatch program resolve and texture-key capture, as in
        // PrepareForDraw (nothing below can move either). The DISPATCH accessor: with a
        // pipeline bound this is its compute stage program, which is a whole program on its
        // own - the graphics composite a draw builds carries no compute stage.
        //
        auto* frontendProgram = MG_State::pGLContext->GetProgramForDispatch().get();
        const auto textureKeys = TextureImpl::CaptureDrawTextureSyncKeys(frontendProgram);

        // Read BEFORE this dispatch's own binding walk sets it again (see the flag's comment).
        const Bool storageWritesUnordered = BufferImpl::g_shaderStorageWritesUnordered;
        BufferImpl::g_shaderStorageWritesUnordered = false;
        BufferImpl::SyncComputeBuffers(includeDispatchIndirectBuffer);
        TextureImpl::SyncNeccessaryTextures(textureKeys);
        TextureImpl::SyncImageTextureBindings(textureKeys);
        // Both syncs above may have re-uploaded a texture this dispatch reads or stores
        // (Managers.h, NoteInPlaceTextureUpload), and the previous shader work may have left
        // storage writes unordered; one barrier covers whichever of the two applies.
        {
            GLbitfield barriers = TextureImpl::TakeInPlaceTextureUploadBarrierBits();
            if (storageWritesUnordered) barriers |= GL_SHADER_STORAGE_BARRIER_BIT;
            if (barriers != 0 && g_GLESFuncs.glMemoryBarrier) g_GLESFuncs.glMemoryBarrier(barriers);
        }
        auto* program = PrgramImpl::SyncCurrentProgram(frontendProgram, false);
        if (!program) return;

        // Compute shaders sample textures through the same unit bindings as draws
        // (e.g. Flywheel's depth-pyramid downsample reads the depth attachment on
        // unit 0), so re-establish unit bindings after the content syncs above.
        BindCurrentTextures(textureKeys, frontendProgram);
        // Compute programs need the same per-program resource sync as draws:
        // uniform-block bindings and sampler units only exist through the API
        // because layout(binding) is stripped from the transpiled ESSL.
        BindCurrentProgramWithResources(textureKeys, *frontendProgram, *program);
    }

    static Bool IsDepthOnlyFormat(TextureInternalFormat format) {
        return MG_Util::IsDepthFormatInternalFormat(format) && !MG_Util::IsStencilFormatInternalFormat(format);
    }

    static Bool IsColorOnlyFormat(TextureInternalFormat format) {
        return !MG_Util::IsDepthFormatInternalFormat(format) && !MG_Util::IsStencilFormatInternalFormat(format);
    }

    static Bool IsIntegerColorFormat(TextureInternalFormat format) {
        switch (format) {
        case TextureInternalFormat::RGB10A2UI:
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
            return true;
        default:
            return false;
        }
    }

    using MG_Impl::GLImpl::ComputeMipmapGenerationRange;
    using MG_Impl::GLImpl::MipmapGenerationRange;
    using MG_State::GLState::ITextureObject;
    using MG_State::GLState::TextureObjectMipmap;

    static void AssertNoGLError(const char* operation) {
        const GLenum err = g_GLESFuncs.glGetError();
        MOBILEGL_ASSERT(err == GL_NO_ERROR, "%s failed: %s", operation, MG_Util::ConvertGLEnumToString(err).c_str());
    }

    static ErrorCode ConvertGLESErrorToErrorCode(GLenum err) {
        switch (err) {
        case GL_INVALID_ENUM:
            return ErrorCode::InvalidEnum;
        case GL_INVALID_VALUE:
            return ErrorCode::InvalidValue;
        case GL_INVALID_FRAMEBUFFER_OPERATION:
            return ErrorCode::InvalidFramebufferOperation;
        case GL_OUT_OF_MEMORY:
            return ErrorCode::OutOfMemory;
        case GL_INVALID_OPERATION:
        default:
            return ErrorCode::InvalidOperation;
        }
    }

    static Bool RecordGLError(const char* operation, GLenum target, TextureInternalFormat format) {
        const GLenum err = g_GLESFuncs.glGetError();
        if (err == GL_NO_ERROR) {
            return true;
        }

        MGLOG_E_ONCE("%s failed: %s. target=%s, format=%s", operation, MG_Util::ConvertGLEnumToString(err).c_str(),
                     MG_Util::ConvertGLEnumToString(target).c_str(),
                     MG_Util::ConvertTextureInternalFormatToString(format).c_str());
        MG_State::pGLContext->RecordError(
            ConvertGLESErrorToErrorCode(err),
            MakeUnique<GenericErrorInfo>("DirectGLES", operation, MG_Util::ConvertGLEnumToString(err)));
        return false;
    }

    // Binds a guaranteed-complete 1x1 scratch framebuffer at both targets for the
    // scope (GenerateMipmap must respecify texture storage while no incomplete
    // user FBO is bound); restores the previous bindings on exit.
    class ScopedCompleteFramebufferBinding {
    public:
        ScopedCompleteFramebufferBinding() : m_binding(/*saveRead=*/true, /*saveDraw=*/true) {
            FramebufferImpl::BindFramebufferId(GL_FRAMEBUFFER, ScratchFBOImpl::EnsureCompleteTinyFramebufferId());
        }

    private:
        ScopedFramebufferBinding m_binding;
    };

    class ScopedDetachedFramebufferTexture {
    public:
        explicit ScopedDetachedFramebufferTexture(GLuint name) {
            FramebufferImpl::ForEachFramebufferTwin([&](FramebufferImpl::BackendFramebufferObject& framebuffer) {
                if (framebuffer.DetachTexture(name)) m_detached.push_back(&framebuffer);
            });
        }

        ~ScopedDetachedFramebufferTexture() {
            for (auto* framebuffer : m_detached)
                framebuffer->SyncToBackend(FramebufferTarget::Draw);
            if (const auto* twin =
                    FramebufferImpl::FindFramebufferTwin(FramebufferImpl::BoundFramebuffer(FramebufferTarget::Draw))) {
                twin->ApplyDrawFormatMasks();
            }
        }

    private:
        ScopedFramebufferBinding m_restore{/*saveRead=*/false, /*saveDraw=*/true};
        Vector<FramebufferImpl::BackendFramebufferObject*> m_detached;
    };

    // Binds the scratch blit READ/DRAW framebuffers with scissor forced off (blits
    // are scissored) for one texture-to-texture copy; restores the bindings and the
    // scissor state on exit. Attachments on the two scratch FBOs are managed by the
    // blit helpers through the ScratchFBOImpl attachment shadow.
    class ScopedDepthBlitState {
    public:
        ScopedDepthBlitState() : m_binding(/*saveRead=*/true, /*saveDraw=*/true) {
            FramebufferImpl::BindFramebufferId(GL_READ_FRAMEBUFFER,
                                               ScratchFBOImpl::EnsureId(ScratchFBOImpl::BlitReadFramebuffer()));
            AssertNoGLError("bind depth blit read framebuffer");
            FramebufferImpl::BindFramebufferId(GL_DRAW_FRAMEBUFFER,
                                               ScratchFBOImpl::EnsureId(ScratchFBOImpl::BlitDrawFramebuffer()));
            AssertNoGLError("bind depth blit draw framebuffer");
        }

    private:
        ScopedScissorDisable m_scissorOff;
        ScopedFramebufferBinding m_binding;
    };

    static void BlitDepthTexture2D(GLuint srcTexture, GLint srcLevel, GLint srcX, GLint srcY, GLsizei srcWidth,
                                   GLsizei srcHeight, GLuint dstTexture, GLint dstLevel, GLint dstX, GLint dstY,
                                   GLsizei dstWidth, GLsizei dstHeight) {
        MOBILEGL_ASSERT(srcTexture != 0 && dstTexture != 0, "Depth blit requires valid backend textures.");
        MOBILEGL_ASSERT(srcLevel >= 0 && dstLevel >= 0, "Depth blit mip levels must be non-negative.");
        MOBILEGL_ASSERT(srcWidth > 0 && srcHeight > 0 && dstWidth > 0 && dstHeight > 0,
                        "Depth blit dimensions must be positive.");

        ClearGLErrors();
        ScopedDepthBlitState state;
        auto& readFB = ScratchFBOImpl::BlitReadFramebuffer();
        auto& drawFB = ScratchFBOImpl::BlitDrawFramebuffer();
        ScratchFBOImpl::EnsureDepthAttachment2D(readFB, GL_READ_FRAMEBUFFER, srcTexture, GL_TEXTURE_2D, srcLevel,
                                                /*withStencil=*/false);
        AssertNoGLError("attach depth blit source texture");
        ScratchFBOImpl::EnsureDepthAttachment2D(drawFB, GL_DRAW_FRAMEBUFFER, dstTexture, GL_TEXTURE_2D, dstLevel,
                                                /*withStencil=*/false);
        AssertNoGLError("attach depth blit destination texture");
        ScratchFBOImpl::EnsureReadBuffer(readFB, GL_NONE);
        AssertNoGLError("set depth blit read buffer");
        ScratchFBOImpl::EnsureDrawBuffer(drawFB, GL_NONE);
        AssertNoGLError("set depth blit draw buffer");
        MOBILEGL_ASSERT(g_GLESFuncs.glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                        "Depth blit read framebuffer is incomplete.");
        AssertNoGLError("check depth blit read framebuffer");
        MOBILEGL_ASSERT(g_GLESFuncs.glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                        "Depth blit draw framebuffer is incomplete.");
        AssertNoGLError("check depth blit draw framebuffer");

        g_GLESFuncs.glBlitFramebuffer(srcX, srcY, srcX + srcWidth, srcY + srcHeight, dstX, dstY, dstX + dstWidth,
                                      dstY + dstHeight, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
        AssertNoGLError("depth texture blit");
    }

    static void BlitColorTexture2D(GLuint srcTexture, GLint srcLevel, GLint srcX, GLint srcY, GLsizei srcWidth,
                                   GLsizei srcHeight, GLuint dstTexture, GLint dstLevel, GLint dstX, GLint dstY,
                                   GLsizei dstWidth, GLsizei dstHeight, GLenum filter) {
        MOBILEGL_ASSERT(srcTexture != 0 && dstTexture != 0, "Color blit requires valid backend textures.");
        MOBILEGL_ASSERT(srcLevel >= 0 && dstLevel >= 0, "Color blit mip levels must be non-negative.");
        MOBILEGL_ASSERT(srcWidth > 0 && srcHeight > 0 && dstWidth > 0 && dstHeight > 0,
                        "Color blit dimensions must be positive.");
        MOBILEGL_ASSERT(filter == GL_NEAREST || filter == GL_LINEAR, "Color blit filter must be nearest or linear.");

        ClearGLErrors();
        ScopedDepthBlitState state;
        auto& readFB = ScratchFBOImpl::BlitReadFramebuffer();
        auto& drawFB = ScratchFBOImpl::BlitDrawFramebuffer();
        ScratchFBOImpl::EnsureColorAttachment2D(readFB, GL_READ_FRAMEBUFFER, srcTexture, GL_TEXTURE_2D, srcLevel);
        AssertNoGLError("attach color blit source texture");
        ScratchFBOImpl::EnsureColorAttachment2D(drawFB, GL_DRAW_FRAMEBUFFER, dstTexture, GL_TEXTURE_2D, dstLevel);
        AssertNoGLError("attach color blit destination texture");
        ScratchFBOImpl::EnsureReadBuffer(readFB, GL_COLOR_ATTACHMENT0);
        AssertNoGLError("set color blit read buffer");
        ScratchFBOImpl::EnsureDrawBuffer(drawFB, GL_COLOR_ATTACHMENT0);
        AssertNoGLError("set color blit draw buffer");
        MOBILEGL_ASSERT(g_GLESFuncs.glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                        "Color blit read framebuffer is incomplete.");
        AssertNoGLError("check color blit read framebuffer");
        MOBILEGL_ASSERT(g_GLESFuncs.glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                        "Color blit draw framebuffer is incomplete.");
        AssertNoGLError("check color blit draw framebuffer");

        g_GLESFuncs.glBlitFramebuffer(srcX, srcY, srcX + srcWidth, srcY + srcHeight, dstX, dstY, dstX + dstWidth,
                                      dstY + dstHeight, GL_COLOR_BUFFER_BIT, filter);
        AssertNoGLError("color texture blit");
    }

    // The layer-point siblings of the two blits above, for a texture VIEW's mip chain: those
    // texels live in the storage owner's layers [MinLayer, MinLayer + NumLayers) and a 2D
    // attach would address layer 0 of every one of them. One layer's extents are the whole
    // rectangle, exactly as in the 2D helpers.
    static void BlitDepthTextureLayer(GLuint srcTexture, GLint srcLevel, GLint srcLayer, GLsizei srcWidth,
                                      GLsizei srcHeight, GLuint dstTexture, GLint dstLevel, GLint dstLayer,
                                      GLsizei dstWidth, GLsizei dstHeight) {
        MOBILEGL_ASSERT(srcTexture != 0 && dstTexture != 0, "Depth blit requires valid backend textures.");
        MOBILEGL_ASSERT(srcLevel >= 0 && dstLevel >= 0, "Depth blit mip levels must be non-negative.");
        MOBILEGL_ASSERT(srcLayer >= 0 && dstLayer >= 0, "Depth blit layers must be non-negative.");
        MOBILEGL_ASSERT(srcWidth > 0 && srcHeight > 0 && dstWidth > 0 && dstHeight > 0,
                        "Depth blit dimensions must be positive.");

        ClearGLErrors();
        ScopedDepthBlitState state;
        auto& readFB = ScratchFBOImpl::BlitReadFramebuffer();
        auto& drawFB = ScratchFBOImpl::BlitDrawFramebuffer();
        ScratchFBOImpl::EnsureDepthAttachmentLayer(readFB, GL_READ_FRAMEBUFFER, srcTexture, srcLevel, srcLayer);
        AssertNoGLError("attach depth blit source layer");
        ScratchFBOImpl::EnsureDepthAttachmentLayer(drawFB, GL_DRAW_FRAMEBUFFER, dstTexture, dstLevel, dstLayer);
        AssertNoGLError("attach depth blit destination layer");
        ScratchFBOImpl::EnsureReadBuffer(readFB, GL_NONE);
        AssertNoGLError("set depth blit read buffer");
        ScratchFBOImpl::EnsureDrawBuffer(drawFB, GL_NONE);
        AssertNoGLError("set depth blit draw buffer");
        MOBILEGL_ASSERT(g_GLESFuncs.glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                        "Depth blit read framebuffer is incomplete.");
        AssertNoGLError("check depth blit read framebuffer");
        MOBILEGL_ASSERT(g_GLESFuncs.glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                        "Depth blit draw framebuffer is incomplete.");
        AssertNoGLError("check depth blit draw framebuffer");

        g_GLESFuncs.glBlitFramebuffer(0, 0, srcWidth, srcHeight, 0, 0, dstWidth, dstHeight, GL_DEPTH_BUFFER_BIT,
                                      GL_NEAREST);
        AssertNoGLError("depth texture layer blit");
    }

    static void BlitColorTextureLayer(GLuint srcTexture, GLint srcLevel, GLint srcLayer, GLsizei srcWidth,
                                      GLsizei srcHeight, GLuint dstTexture, GLint dstLevel, GLint dstLayer,
                                      GLsizei dstWidth, GLsizei dstHeight, GLenum filter) {
        MOBILEGL_ASSERT(srcTexture != 0 && dstTexture != 0, "Color blit requires valid backend textures.");
        MOBILEGL_ASSERT(srcLevel >= 0 && dstLevel >= 0, "Color blit mip levels must be non-negative.");
        MOBILEGL_ASSERT(srcLayer >= 0 && dstLayer >= 0, "Color blit layers must be non-negative.");
        MOBILEGL_ASSERT(srcWidth > 0 && srcHeight > 0 && dstWidth > 0 && dstHeight > 0,
                        "Color blit dimensions must be positive.");
        MOBILEGL_ASSERT(filter == GL_NEAREST || filter == GL_LINEAR, "Color blit filter must be nearest or linear.");

        ClearGLErrors();
        ScopedDepthBlitState state;
        auto& readFB = ScratchFBOImpl::BlitReadFramebuffer();
        auto& drawFB = ScratchFBOImpl::BlitDrawFramebuffer();
        ScratchFBOImpl::EnsureColorAttachmentLayer(readFB, GL_READ_FRAMEBUFFER, srcTexture, srcLevel, srcLayer);
        AssertNoGLError("attach color blit source layer");
        ScratchFBOImpl::EnsureColorAttachmentLayer(drawFB, GL_DRAW_FRAMEBUFFER, dstTexture, dstLevel, dstLayer);
        AssertNoGLError("attach color blit destination layer");
        ScratchFBOImpl::EnsureReadBuffer(readFB, GL_COLOR_ATTACHMENT0);
        AssertNoGLError("set color blit read buffer");
        ScratchFBOImpl::EnsureDrawBuffer(drawFB, GL_COLOR_ATTACHMENT0);
        AssertNoGLError("set color blit draw buffer");
        MOBILEGL_ASSERT(g_GLESFuncs.glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                        "Color blit read framebuffer is incomplete.");
        AssertNoGLError("check color blit read framebuffer");
        MOBILEGL_ASSERT(g_GLESFuncs.glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                        "Color blit draw framebuffer is incomplete.");
        AssertNoGLError("check color blit draw framebuffer");

        g_GLESFuncs.glBlitFramebuffer(0, 0, srcWidth, srcHeight, 0, 0, dstWidth, dstHeight, GL_COLOR_BUFFER_BIT,
                                      filter);
        AssertNoGLError("color texture layer blit");
    }

    // A mip chain generated inside a texture VIEW's window. Only the LAYER axis needs the
    // manual path: BASE_LEVEL/MAX_LEVEL are the view's own parameters, so the native
    // glGenerateMipmap already clips the LEVEL axis the way the view describes - but it writes
    // every layer of the storage the view aliases, and a view's layer window is a subset of
    // those.
    //
    // The levels here are the VIEW's own (level 0 aliases the storage's MinLevel), because that
    // is the space a view's descriptor extents and the frontend's own level sizes are measured
    // in. The blits are the one place the two systems meet, so the storage level a blit names is
    // MinLevel + the view's level.
    struct MipmapViewWindow {
        GLuint StorageTextureId = 0;
        Uint32 MinLevel = 0;
        Uint32 MinLayer = 0;
        Uint32 NumLayers = 1;
        Uint32 LogicalBase = 0;
        Uint32 LogicalEnd = 0; // view-relative, end-exclusive
        Bool Depth = false;
        GLenum Filter = GL_LINEAR;
    };

    template <typename ExtentAtLevel>
    static void GenerateMipmapThroughViewWindow(const MipmapViewWindow& window, ExtentAtLevel&& extentAtLevel) {
        if (window.StorageTextureId == 0 || window.NumLayers == 0) return;
        for (Uint32 level = window.LogicalBase + 1; level < window.LogicalEnd; ++level) {
            const IntVec3 srcSize = extentAtLevel(level - 1);
            const IntVec3 dstSize = extentAtLevel(level);
            MOBILEGL_ASSERT(srcSize.x() > 0 && srcSize.y() > 0 && dstSize.x() > 0 && dstSize.y() > 0,
                            "View mipmap generation needs non-empty source and destination extents.");
            const GLint srcLevel = static_cast<GLint>(window.MinLevel + level - 1);
            const GLint dstLevel = static_cast<GLint>(window.MinLevel + level);
            for (Uint32 i = 0; i < window.NumLayers; ++i) {
                const GLint layer = static_cast<GLint>(window.MinLayer + i);
                if (window.Depth) {
                    BlitDepthTextureLayer(window.StorageTextureId, srcLevel, layer, static_cast<GLsizei>(srcSize.x()),
                                          static_cast<GLsizei>(srcSize.y()), window.StorageTextureId, dstLevel, layer,
                                          static_cast<GLsizei>(dstSize.x()), static_cast<GLsizei>(dstSize.y()));
                } else {
                    BlitColorTextureLayer(window.StorageTextureId, srcLevel, layer, static_cast<GLsizei>(srcSize.x()),
                                          static_cast<GLsizei>(srcSize.y()), window.StorageTextureId, dstLevel, layer,
                                          static_cast<GLsizei>(dstSize.x()), static_cast<GLsizei>(dstSize.y()),
                                          window.Filter);
                }
            }
        }
    }

    static void CopyR32FTexture2D(GLuint srcTexture, GLint srcLevel, GLint srcX, GLint srcY, GLsizei width,
                                  GLsizei height, GLuint dstTexture, GLenum dstTarget, GLint dstLevel, GLint dstX,
                                  GLint dstY) {
        MOBILEGL_ASSERT(srcTexture != 0 && dstTexture != 0, "R32F copy requires valid backend textures.");
        MOBILEGL_ASSERT(dstTarget == GL_TEXTURE_2D, "R32F copy only supports GL_TEXTURE_2D destinations.");
        MOBILEGL_ASSERT(srcLevel >= 0 && dstLevel >= 0, "R32F copy mip levels must be non-negative.");
        MOBILEGL_ASSERT(width > 0 && height > 0, "R32F copy dimensions must be positive.");

        ClearGLErrors();
        ScopedDepthBlitState state;
        auto& readFB = ScratchFBOImpl::BlitReadFramebuffer();
        ScratchFBOImpl::EnsureColorAttachment2D(readFB, GL_READ_FRAMEBUFFER, srcTexture, GL_TEXTURE_2D, srcLevel);
        AssertNoGLError("attach R32F copy source texture");
        ScratchFBOImpl::EnsureReadBuffer(readFB, GL_COLOR_ATTACHMENT0);
        AssertNoGLError("set R32F copy read buffer");
        MOBILEGL_ASSERT(g_GLESFuncs.glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                        "R32F copy read framebuffer is incomplete.");
        AssertNoGLError("check R32F copy read framebuffer");

        Vector<Float> pixels(static_cast<SizeT>(width) * static_cast<SizeT>(height));
        {
            ScopedPixelPackBuffer packBuffer(0);
            ScopedPackState packState(PixelStoreImpl::PackState{4, 0, 0, 0});
            g_GLESFuncs.glReadPixels(srcX, srcY, width, height, GL_RED, GL_FLOAT, pixels.data());
            AssertNoGLError("read R32F copy pixels");
        }

        // Upload side: the rows are tightly packed floats, which the resting driver
        // UNPACK state (4/0/0/0, maintained by ScopedDefaultUnpackState) parses
        // correctly; the unpack-PBO binding rests at 0 by the same discipline (the
        // call below no-ops unless something diverged).
        BufferImpl::BindPixelUnpackBufferId(0);
        TextureImpl::ActivateTextureUnit(TextureImpl::TempTextureUnit);
        g_GLESFuncs.glBindTexture(dstTarget, dstTexture);
        g_GLESFuncs.glTexSubImage2D(dstTarget, dstLevel, dstX, dstY, width, height, GL_RED, GL_FLOAT, pixels.data());
        AssertNoGLError("upload R32F copy pixels");
        // Re-bind what the texture-binding cache says lives on the temp unit so the
        // cache stays truthful without a driver query.
        auto* cachedBound =
            TextureImpl::g_boundTexturesCache[TextureImpl::TempTextureUnit]
                                             [static_cast<SizeT>(MG_Util::ConvertGLEnumToTextureTarget(dstTarget))];
        g_GLESFuncs.glBindTexture(dstTarget, cachedBound ? cachedBound->GetBackendTextureId() : 0);
    }

    static Bool GenerateMipmapThroughViewWindow(TextureObjectMipmap& texture, const MipmapGenerationRange& range) {
        const auto& owner = texture.GetViewStorageOwner();
        if (!owner || texture.GetSamples() != 0) return false;
        const auto format = texture.GetFormat();
        const Bool depth = IsDepthOnlyFormat(format);
        if (!depth && !IsColorOnlyFormat(format)) return false;
        if (texture.GetViewMinLayer() == 0 && texture.GetViewNumLayers() >= owner->GetViewNumLayers()) return false;

        MipmapViewWindow window;
        window.MinLevel = texture.GetViewMinLevel();
        window.MinLayer = texture.GetViewMinLayer();
        window.NumLayers = texture.GetViewNumLayers();
        window.LogicalBase = range.Base;
        window.LogicalEnd = range.End;
        window.Depth = depth;
        window.Filter = IsIntegerColorFormat(format) ? GL_NEAREST : GL_LINEAR;
        if (window.LogicalEnd <= window.LogicalBase + 1) return true;

        const auto& storage = TextureImpl::SyncTexture(*owner);
        if (!storage->GetBackendTextureId()) return true;
        window.StorageTextureId = storage->GetBackendTextureId();
        GenerateMipmapThroughViewWindow(window, [&](Uint32 level) {
            return texture.GetMipmapTexelSize(texture.GetUploadTargets().front(), level);
        });
        return true;
    }

    static void GenerateFramebufferMipmap(TextureObjectMipmap& texture, GLuint id, const MipmapGenerationRange& window,
                                          Bool depth) {
        const GLenum filter = IsIntegerColorFormat(texture.GetFormat()) ? GL_NEAREST : GL_LINEAR;
        const auto target = texture.GetUploadTargets().front();
        for (Uint level = window.Base + 1; level < window.End; ++level) {
            const auto src = texture.GetMipmapTexelSize(target, level - 1);
            const auto dst = texture.GetMipmapTexelSize(target, level);
            if (depth) {
                BlitDepthTexture2D(id, level - 1, 0, 0, src.x(), src.y(), id, level, 0, 0, dst.x(), dst.y());
            } else {
                BlitColorTexture2D(id, level - 1, 0, 0, src.x(), src.y(), id, level, 0, 0, dst.x(), dst.y(), filter);
            }
        }
    }

    void CopyTexImage2D(ITextureObject& texture, GLenum target, GLint level, GLenum internalformat, GLint x, GLint y,
                        GLsizei width, GLsizei height, GLint border) {
#if MOBILEGL_LOG_ACTIVE_LEVEL <= MOBILEGL_LOG_LEVEL_DEBUG
        DebugImpl::OpenGLScopeMarker marker(__func__);
#endif
        DebugImpl::ErrorLopper errorLopper;
        MGLOG_D("%s: Backend", __func__);
        TextureImpl::SyncNeccessaryTextures();
        DebugImpl::ErrorLopper::Loop([file = __FILE__, line = __LINE__](auto err) {
            MGLOG_D("ES error (%s:%d): %s", file, line, MG_Util::ConvertGLEnumToString(err).c_str());
        });
        FramebufferImpl::SyncCurrentFBO();
        DebugImpl::ErrorLopper::Loop([file = __FILE__, line = __LINE__](auto err) {
            MGLOG_D("ES error (%s:%d): %s", file, line, MG_Util::ConvertGLEnumToString(err).c_str());
        });
        RenderStateImpl::SyncRenderState();
        DebugImpl::ErrorLopper::Loop([file = __FILE__, line = __LINE__](auto err) {
            MGLOG_D("ES error (%s:%d): %s", file, line, MG_Util::ConvertGLEnumToString(err).c_str());
        });

        // Bind necessary FBO and texture
        BindCurrentFBO(FramebufferTarget::Read);
        Uint activeTextureUnit = MG_State::pGLContext->GetActiveTextureUnit();
        const auto& dstBackendTexture = TextureImpl::SyncTexture(texture);
        const auto mgInternalFormat = texture.GetFormat();
        dstBackendTexture->Bind(target, activeTextureUnit);
        TextureImpl::NoteDriverSideTextureWrite(texture);

        GLenum format = GL_DEPTH_COMPONENT;
        GLenum type = GL_UNSIGNED_INT;
        TextureImpl::GenerateTextureFormatInfo(mgInternalFormat, &internalformat, &format, &type,
                                               MG_Util::ConvertGLEnumToTextureTarget(target));
        MOBILEGL_ASSERT(format != GL_NONE && type != GL_NONE,
                        "%s: cannot GenerateTextureFormatInfo(%s): out internalformat=%s, format=%s, type=%s",
                        MG_Util::ConvertTextureInternalFormatToString(mgInternalFormat).c_str(),
                        MG_Util::ConvertGLEnumToString(internalformat).c_str(),
                        MG_Util::ConvertGLEnumToString(format).c_str(), MG_Util::ConvertGLEnumToString(type).c_str());
        TexturePixelDataType texturePixelDataType = MG_Util::ConvertGLEnumToTexturePixelDataType(type);

        Bool isDepthFormat =
            MG_Util::IsDepthFormatInternalFormat(MG_Util::ConvertGLEnumToTextureInternalFormat(internalformat));
        Bool isStencilFormat =
            MG_Util::IsStencilFormatInternalFormat(MG_Util::ConvertGLEnumToTextureInternalFormat(internalformat));

        if (!isDepthFormat) {
            g_GLESFuncs.glCopyTexImage2D(target, level, internalformat, x, y, width, height, border);
            DebugImpl::ErrorLopper::Loop([file = __FILE__, line = __LINE__](auto err) {
                MGLOG_D("ES error (%s:%d): %s", file, line, MG_Util::ConvertGLEnumToString(err).c_str());
            });
        } else {
            MGLOG_D("%s: Backend depth", __func__);
            // nullptr means "uninitialized storage" only while no unpack PBO is
            // bound; enforce the resting 0 state instead of assuming it (no-op
            // through the binding cache unless something diverged).
            BufferImpl::BindPixelUnpackBufferId(0);
            g_GLESFuncs.glTexImage2D(target, level, (GLint)internalformat, width, height, border, format, type,
                                     nullptr);
            DebugImpl::ErrorLopper::Loop([file = __FILE__, line = __LINE__](auto err) {
                MGLOG_D("ES error (%s:%d): %s", file, line, MG_Util::ConvertGLEnumToString(err).c_str());
            });

            auto currentTex = (GLint)dstBackendTexture->GetBackendTextureId();
            DebugImpl::ErrorLopper::Loop([file = __FILE__, line = __LINE__](auto err) {
                MGLOG_D("ES error (%s:%d): %s", file, line, MG_Util::ConvertGLEnumToString(err).c_str());
            });

            TempFBOBinder tempFBOBinder(false);
            ScopedScissorDisable scissorOff; // the depth-copy blit below is scissored like any blit
            ScratchFBOImpl::EnsureDepthAttachment2D(tempFBOBinder.Framebuffer(), GL_DRAW_FRAMEBUFFER,
                                                    static_cast<Uint>(currentTex), target, level, isStencilFormat);

            if (g_GLESFuncs.glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
                MGLOG_E_ONCE("ES glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE");
                return;
            }

            g_GLESFuncs.glBlitFramebuffer(x, y, x + width, y + height, 0, 0, width, height,
                                          GL_DEPTH_BUFFER_BIT | (isStencilFormat ? GL_STENCIL_BUFFER_BIT : 0),
                                          GL_NEAREST);
            DebugImpl::ErrorLopper::Loop([file = __FILE__, line = __LINE__](auto err) {
                MGLOG_D("ES error (%s:%d): %s", file, line, MG_Util::ConvertGLEnumToString(err).c_str());
            });
        }
    }

    void CopyTexSubImage2D(ITextureObject& texture, GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint x,
                           GLint y, GLsizei width, GLsizei height) {
#if MOBILEGL_LOG_ACTIVE_LEVEL <= MOBILEGL_LOG_LEVEL_DEBUG && MOBILEGL_ENABLE_SCOPE_MARKER
        DebugImpl::OpenGLScopeMarker marker(__func__);
#endif
        DebugImpl::ErrorLopper errorLopper;

        MGLOG_D("%s: Backend", __func__);
        TextureImpl::SyncNeccessaryTextures();
        DebugImpl::ErrorLopper::Loop([file = __FILE__, line = __LINE__](auto err) {
            MGLOG_D("ES error (%s:%d): %s", file, line, MG_Util::ConvertGLEnumToString(err).c_str());
        });
        FramebufferImpl::SyncCurrentFBO();
        DebugImpl::ErrorLopper::Loop([file = __FILE__, line = __LINE__](auto err) {
            MGLOG_D("ES error (%s:%d): %s", file, line, MG_Util::ConvertGLEnumToString(err).c_str());
        });
        RenderStateImpl::SyncRenderState();
        DebugImpl::ErrorLopper::Loop([file = __FILE__, line = __LINE__](auto err) {
            MGLOG_D("ES error (%s:%d): %s", file, line, MG_Util::ConvertGLEnumToString(err).c_str());
        });

        // Bind necessary FBO and texture
        BindCurrentFBO(FramebufferTarget::Read);
        auto activeTextureUnit = MG_State::pGLContext->GetActiveTextureUnit();
        const auto& dstBackendTexture = TextureImpl::SyncTexture(texture);
        dstBackendTexture->Bind(target, activeTextureUnit);
        TextureImpl::NoteDriverSideTextureWrite(texture);

        DebugImpl::ErrorLopper::Loop([file = __FILE__, line = __LINE__](auto err) {
            MGLOG_D("ES error (%s:%d): %s", file, line, MG_Util::ConvertGLEnumToString(err).c_str());
        });
        GLenum internalFormat;
        g_GLESFuncs.glGetTexLevelParameteriv(target, level, GL_TEXTURE_INTERNAL_FORMAT, (GLint*)&internalFormat);
        DebugImpl::ErrorLopper::Loop([file = __FILE__, line = __LINE__](auto err) {
            MGLOG_D("ES error (%s:%d): %s", file, line, MG_Util::ConvertGLEnumToString(err).c_str());
        });
        auto mgInternalFormat = MG_Util::ConvertGLEnumToTextureInternalFormat(internalFormat);

        Bool isDepthFormat = MG_Util::IsDepthFormatInternalFormat(mgInternalFormat);
        Bool isStencilFormat = MG_Util::IsStencilFormatInternalFormat(mgInternalFormat);

        if (!isDepthFormat) {
            g_GLESFuncs.glCopyTexSubImage2D(target, level, xoffset, yoffset, x, y, width, height);
            DebugImpl::ErrorLopper::Loop([file = __FILE__, line = __LINE__](auto err) {
                MGLOG_D("ES error (%s:%d): %s", file, line, MG_Util::ConvertGLEnumToString(err).c_str());
            });
        } else {
            MGLOG_D("%s: Backend depth", __func__);
            auto currentTex = dstBackendTexture->GetBackendTextureId();
            DebugImpl::ErrorLopper::Loop([file = __FILE__, line = __LINE__](auto err) {
                MGLOG_D("ES error (%s:%d): %s", file, line, MG_Util::ConvertGLEnumToString(err).c_str());
            });
            TempFBOBinder tempFBOBinder(false);
            ScopedScissorDisable scissorOff; // the depth-copy blit below is scissored like any blit
            ScratchFBOImpl::EnsureDepthAttachment2D(tempFBOBinder.Framebuffer(), GL_DRAW_FRAMEBUFFER, currentTex,
                                                    target, level, isStencilFormat);
            DebugImpl::ErrorLopper::Loop([file = __FILE__, line = __LINE__](auto err) {
                MGLOG_D("ES error (%s:%d): %s", file, line, MG_Util::ConvertGLEnumToString(err).c_str());
            });
            if (g_GLESFuncs.glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
                MGLOG_E_ONCE("ES glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE");
                return;
            }

            g_GLESFuncs.glBlitFramebuffer(
                x, y, x + width, y + height, xoffset, yoffset, xoffset + width, yoffset + height,
                GL_DEPTH_BUFFER_BIT | (isStencilFormat ? GL_STENCIL_BUFFER_BIT : 0), GL_NEAREST);
            DebugImpl::ErrorLopper::Loop([file = __FILE__, line = __LINE__](auto err) {
                MGLOG_D("ES error (%s:%d): %s", file, line, MG_Util::ConvertGLEnumToString(err).c_str());
            });
        }
    }

    // P8-B2: RGB16F / RGB32F MIP GENERATION ON THE SERVER, FROM THE SERVER'S OWN LEVEL.
    //
    // ES generates a chain only for a color-renderable, filterable format, and whether the
    // driver's storage for these two is one depends on the driver: Espryt stores them natively
    // where the driver renders the three-channel form and widens them to RGBA16F / RGBA32F where
    // it does not (TextureImpl::BackendTextureFormatAddsAlpha), and a widened RGBA32F still needs
    // OES_texture_float_linear to be filterable. So GenerateMipmapByRecord asks the driver first
    // and comes here only when it refuses - or when MGITEST_ESPRYT_FORCE_CPU_MIPMAP says to, which
    // is the only way a host whose driver never refuses reaches this arm.
    //
    // THE SOURCE IS THE SERVER'S LEVEL, NEVER THE CLIENT'S. The base level is read back from the
    // driver (ReadTextureLevelTight), because a render target's texels exist only there - the
    // monolith arm (GenerateThreeChannelFloatMipmapOnCpu) filters the frontend's level shadow
    // instead and reads a stale base after a draw. Only when the driver cannot read the level back
    // (storage it cannot attach) does the staged store answer, and a store that does not cover the
    // level declines by name rather than inventing texels.
    static Bool ForcedServerCpuMipmap() {
        // The R-16 control. Read by the SERVER, like the MGITEST_MAGMA_FORCE_* knobs.
        static const Bool s_forced = std::getenv("MGITEST_ESPRYT_FORCE_CPU_MIPMAP") != nullptr;
        return s_forced;
    }

    // The base level as tight RGB floats: the driver's texels first, the staged store second.
    //
    // P8-SE: THE STORE ANSWERS ONLY FOR A TEXTURE THE DRIVER NEVER WROTE (P8-E's sticky mark). A
    // render target's level 0 lives on the driver; the store still holds whatever crossed before
    // the draw, and filtering it would hand the chain stale texels. `driverWrittenBefore` is the
    // mark as it stood BEFORE this generation noted its own write (GenerateMipmap's split arm),
    // because that note is unconditional and would otherwise decline every store read. Anything
    // the store cannot stand for is a named decline, `declined` says why.
    static Bool ReadThreeChannelFloatLevel(TextureObjectMipmap& texture,
                                           const SharedPtr<TextureImpl::BackendTextureObject>& backendTexture,
                                           TextureTarget textureTarget, TextureUploadTarget face, Uint32 level,
                                           const IntVec3& extent, Bool driverWrittenBefore, Vector<Float>& rgb,
                                           const char*& declined) {
        const auto format = texture.GetFormat();
        const SizeT texels = static_cast<SizeT>(extent.x()) * static_cast<SizeT>(extent.y());
        Vector<Uint8> bytes;
        if (!WireTextureReadbackRefusedForTesting(extent) &&
            ReadTextureLevelTight(backendTexture->GetBackendTextureId(), textureTarget, face, format,
                                  static_cast<GLint>(level), extent, backendTexture->RequiresImageBindableStorage(),
                                  GL_RGB, GL_FLOAT, bytes) &&
            bytes.size() == texels * 3 * sizeof(Float)) {
            rgb.resize(texels * 3);
            Memcpy(rgb.data(), bytes.data(), bytes.size());
            return true;
        }
        const Bool half = format == TextureInternalFormat::RGB16F;
        const SizeT componentBytes = half ? sizeof(Uint16) : sizeof(Float);
        if (texture.IsTextureView() || driverWrittenBefore || texture.GetMipmapTexelSize(face, level) != extent ||
            texture.GetMipmapByteSize(face, level) != texels * 3 * componentBytes) {
            declined = "the frontend shadow cannot supply this mip level";
            return false;
        }
        const auto* staged = static_cast<const Uint8*>(texture.MapMipmapData(face, level));
        rgb.resize(texels * 3);
        for (SizeT i = 0; i < texels * 3; ++i) {
            if (half) {
                Uint16 bits = 0;
                Memcpy(&bits, staged + i * componentBytes, sizeof(bits));
                rgb[i] = MG_Util::DecodeHalfBitsToFloat(bits);
            } else {
                Memcpy(&rgb[i], staged + i * componentBytes, sizeof(Float));
            }
        }
        MGLOG_W_ONCE("GenerateMipmap CPU fallback: texture %u level %u could not be read back from "
                     "the driver; filtering its frontend shadow instead",
                     texture.GetExternalIndex(), level);
        return true;
    }

    static void GenerateThreeChannelFloatMipmap(TextureObjectMipmap& texture,
                                                const SharedPtr<TextureImpl::BackendTextureObject>& backendTexture,
                                                const MipmapGenerationRange& window, Bool driverWrittenBefore,
                                                const char* why) {
        const auto format = texture.GetFormat();
        const auto textureTarget = texture.GetTarget();
        if (window.End <= window.Base + 1) return;
        Vector<TextureUploadTarget> faces;
        if (textureTarget == TextureTarget::Texture2D) {
            faces.push_back(TextureUploadTarget::Texture2D);
        } else if (textureTarget == TextureTarget::TextureCubeMap) {
            for (Int face = 0; face < 6; ++face)
                faces.push_back(
                    static_cast<TextureUploadTarget>(static_cast<Int>(TextureUploadTarget::CubeMapPositiveX) + face));
        }
        // The upload spelling the driver's storage takes: GL_FLOAT is legal for all four float
        // internal formats (ES 3.2 table 8.2), and the channel count follows the storage.
        GLenum esInternal = GL_NONE, esFormat = GL_NONE, esType = GL_NONE;
        TextureImpl::GenerateTextureFormatInfo(format, &esInternal, &esFormat, &esType, textureTarget);
        const Bool fourChannel = esInternal == GL_RGBA16F || esInternal == GL_RGBA32F;
        if (faces.empty() || (!fourChannel && esInternal != GL_RGB16F && esInternal != GL_RGB32F)) {
            MGLOG_E_ONCE("GenerateMipmap CPU fallback declines texture %u: target %s stored as %s has "
                         "no server CPU arm (%s); levels %u..%u are left as they are",
                         texture.GetExternalIndex(), MG_Util::ConvertTextureTargetToString(textureTarget).c_str(),
                         MG_Util::ConvertGLEnumToString(esInternal).c_str(), why, window.Base + 1, window.End - 1);
            return;
        }
        MGLOG_I_ONCE("GenerateMipmap CPU fallback: %s levels filtered on the server's CPU from its own "
                     "level (%s)",
                     MG_Util::ConvertTextureInternalFormatToString(format).c_str(), why);

        const GLuint textureId = backendTexture->GetBackendTextureId();
        const GLenum bindTarget = TextureImpl::ConvertTextureTargetToBackendGLEnum(textureTarget);
        for (const TextureUploadTarget face : faces) {
            IntVec3 extent = texture.GetMipmapTexelSize(face, window.Base);
            Vector<Float> level;
            const char* declined = nullptr;
            if (!ReadThreeChannelFloatLevel(texture, backendTexture, textureTarget, face, window.Base, extent,
                                            driverWrittenBefore, level, declined)) {
                MGLOG_E_ONCE("GenerateMipmap CPU fallback declines texture %u: base level %u could not "
                             "be read back from the driver and the staged store cannot stand for it (%s); levels "
                             "%u..%u are left as they are - DECLINED (generate-mipmap-store-declined)",
                             texture.GetExternalIndex(), window.Base, declined != nullptr ? declined : "?",
                             window.Base + 1, window.End - 1);
                return;
            }
            for (Uint32 dst = window.Base + 1; dst < window.End; ++dst) {
                const IntVec3 dstExtent = texture.GetMipmapTexelSize(face, dst);
                // The monolith's box filter: the 2x2 source footprint, clamped where a dimension
                // is already 1 (GL 4.6 core 8.14.4 leaves the filter to the implementation).
                Vector<Float> next(static_cast<SizeT>(dstExtent.x()) * static_cast<SizeT>(dstExtent.y()) * 3);
                const auto at = [&](Int x, Int y, Int c) {
                    return level[(static_cast<SizeT>(y) * static_cast<SizeT>(extent.x()) + static_cast<SizeT>(x)) * 3 +
                                 static_cast<SizeT>(c)];
                };
                for (Int y = 0; y < dstExtent.y(); ++y) {
                    for (Int x = 0; x < dstExtent.x(); ++x) {
                        const Int x0 = std::min(x * 2, extent.x() - 1), x1 = std::min(x * 2 + 1, extent.x() - 1);
                        const Int y0 = std::min(y * 2, extent.y() - 1), y1 = std::min(y * 2 + 1, extent.y() - 1);
                        for (Int c = 0; c < 3; ++c)
                            next[(static_cast<SizeT>(y) * static_cast<SizeT>(dstExtent.x()) + static_cast<SizeT>(x)) *
                                     3 +
                                 static_cast<SizeT>(c)] =
                                0.25f * (at(x0, y0, c) + at(x1, y0, c) + at(x0, y1, c) + at(x1, y1, c));
                    }
                }
                Vector<Float> upload;
                if (fourChannel) {
                    const SizeT count = next.size() / 3;
                    upload.resize(count * 4);
                    for (SizeT i = 0; i < count; ++i) {
                        upload[i * 4] = next[i * 3];
                        upload[i * 4 + 1] = next[i * 3 + 1];
                        upload[i * 4 + 2] = next[i * 3 + 2];
                        upload[i * 4 + 3] = 1.0f;
                    }
                }
                // Tight float rows are a multiple of four bytes, which the resting UNPACK state
                // (4/0/0/0, and the unpack-PBO binding at 0) parses as they are - CopyR32FTexture2D's
                // discipline, including the re-bind that keeps the binding cache truthful.
                ClearGLErrors();
                BufferImpl::BindPixelUnpackBufferId(0);
                TextureImpl::ActivateTextureUnit(TextureImpl::TempTextureUnit);
                g_GLESFuncs.glBindTexture(bindTarget, textureId);
                g_GLESFuncs.glTexSubImage2D(TextureImpl::ConvertTextureUploadTargetToBackendGLEnum(face),
                                            static_cast<GLint>(dst), 0, 0, static_cast<GLsizei>(dstExtent.x()),
                                            static_cast<GLsizei>(dstExtent.y()), fourChannel ? GL_RGBA : GL_RGB,
                                            GL_FLOAT, fourChannel ? upload.data() : next.data());
                const GLenum err = g_GLESFuncs.glGetError();
                auto* cachedBound =
                    TextureImpl::g_boundTexturesCache[TextureImpl::TempTextureUnit][static_cast<SizeT>(textureTarget)];
                g_GLESFuncs.glBindTexture(bindTarget, cachedBound ? cachedBound->GetBackendTextureId() : 0);
                if (err != GL_NO_ERROR) {
                    MGLOG_E_ONCE("GenerateMipmap CPU fallback: uploading level %u of texture %u "
                                 "failed: %s",
                                 dst, texture.GetExternalIndex(), MG_Util::ConvertGLEnumToString(err).c_str());
                    return;
                }
                level = Move(next);
                extent = dstExtent;
            }
        }
    }

    void GenerateMipmap(TextureObjectMipmap& texture) {
        if (texture.GetUploadTargets().empty()) return;
        const auto window = ComputeMipmapGenerationRange(texture, texture.GetUploadTargets().front());
        if (window.End <= window.Base + 1) return;

        const auto& backendTexture = TextureImpl::SyncTexture(texture);
        const auto& owner = texture.GetViewStorageOwner();
        const auto* storage = owner ? TextureImpl::FindTextureTwin(owner.get()) : backendTexture.get();
        const Bool driverWrittenBefore = storage && storage->CpuShadowStale();
        TextureImpl::NoteDriverSideTextureWrite(texture);
        const auto format = texture.GetFormat();
        const auto textureTarget = texture.GetTarget();
        const Bool threeChannelFloat =
            format == TextureInternalFormat::RGB16F || format == TextureInternalFormat::RGB32F;

        if (GenerateMipmapThroughViewWindow(texture, window)) return;
        if (IsDepthOnlyFormat(format) ||
            (format == TextureInternalFormat::R11FG11FB10F && textureTarget == TextureTarget::Texture2D)) {
            GenerateFramebufferMipmap(texture, backendTexture->GetBackendTextureId(), window,
                                      IsDepthOnlyFormat(format));
            return;
        }
        if (threeChannelFloat && ForcedServerCpuMipmap()) {
            GenerateThreeChannelFloatMipmap(texture, backendTexture, window, driverWrittenBefore,
                                            "forced by MGITEST_ESPRYT_FORCE_CPU_MIPMAP");
            return;
        }
        if (threeChannelFloat && g_GLESCapabilities.IsMaliGRenderer &&
            (textureTarget == TextureTarget::Texture2D || textureTarget == TextureTarget::TextureCubeMap)) {
            GLenum storage = GL_NONE, transferFormat = GL_NONE, transferType = GL_NONE;
            TextureImpl::GenerateTextureFormatInfo(format, &storage, &transferFormat, &transferType, textureTarget);
            // GenerateMipmap requires color-renderable storage. RGB32F is outside
            // EXT_color_buffer_float, and RGB16F needs the half-float extension.
            if (storage == GL_RGB32F || (storage == GL_RGB16F && !g_GLESCapabilities.SupportsColorBufferHalfFloat)) {
                GenerateThreeChannelFloatMipmap(texture, backendTexture, window, driverWrittenBefore,
                                                "the native RGB float storage is not color-renderable");
                return;
            }
        }

        const GLenum backendTarget = TextureImpl::ConvertTextureTargetToBackendGLEnum(textureTarget);
        GLenum refused = GL_NO_ERROR;
        {
            // TempTextureUnit, not the active unit: the scratch bind is the backend's own and
            // BindCurrentTextures re-establishes the sampling bindings regardless. The ACTIVE unit
            // was never anything but the frontend's way of naming the texture, and the record
            // names it now.
            backendTexture->Bind(backendTarget, TextureImpl::TempTextureUnit);
            // ANGLE and some other drivers may validate the currently bound FBO while generating mipmaps, so the
            // source texture is temporarily detached from application framebuffers.
            const ScopedDetachedFramebufferTexture detached(backendTexture->GetBackendTextureId());
            ScopedCompleteFramebufferBinding completeFramebuffer;
            ClearGLErrors();
            g_GLESFuncs.glGenerateMipmap(backendTarget);
            if (!threeChannelFloat) {
                RecordGLError("glGenerateMipmap", backendTarget, format);
                return;
            }
            // The driver's refusal of a three-channel float chain is not the application's
            // error: the CPU arm below answers it.
            refused = g_GLESFuncs.glGetError();
        }
        if (refused == GL_NO_ERROR) return;
        GenerateThreeChannelFloatMipmap(texture, backendTexture, window, driverWrittenBefore,
                                        "the driver refused glGenerateMipmap");
    }

    void PatchParameteri(GLenum pname, GLint value) {
        if (g_GLESFuncs.glPatchParameteri == nullptr) return;
        g_GLESFuncs.glPatchParameteri(pname, value);
    }

    const GLubyte* GetString(GLenum name) {
        return g_GLESFuncs.glGetString(name);
    }

    void DispatchCompute(GLuint numGroupsX, GLuint numGroupsY, GLuint numGroupsZ) {
#if MOBILEGL_LOG_ACTIVE_LEVEL <= MOBILEGL_LOG_LEVEL_DEBUG && MOBILEGL_ENABLE_SCOPE_MARKER
        DebugImpl::OpenGLScopeMarker marker(__func__);
#endif
        PrepareForCompute(false);
        g_GLESFuncs.glDispatchCompute(numGroupsX, numGroupsY, numGroupsZ);
    }

    void DispatchComputeIndirect(GLintptr indirect) {
#if MOBILEGL_LOG_ACTIVE_LEVEL <= MOBILEGL_LOG_LEVEL_DEBUG && MOBILEGL_ENABLE_SCOPE_MARKER
        DebugImpl::OpenGLScopeMarker marker(__func__);
#endif
        PrepareForCompute(true);
        g_GLESFuncs.glDispatchComputeIndirect(indirect);
    }

    // An atomic counter is a shader storage block by the time it reaches the ES driver (glslang
    // lowers every atomic_uint onto one), so an application that asks only for the counter
    // barrier is asking about memory the driver knows as storage-buffer memory. Ordering one
    // does not oblige a driver to order the other, so the counter bit implies the storage bit
    // here - which is what the lowering costs and the only place it can be paid.
    static GLbitfield LowerAtomicCounterBarrierBits(GLbitfield barriers) {
        if ((barriers & GL_ATOMIC_COUNTER_BARRIER_BIT) != 0) {
            barriers |= GL_SHADER_STORAGE_BARRIER_BIT;
        }
        return barriers;
    }

    void MemoryBarrier(GLbitfield barriers) {
        barriers = LowerAtomicCounterBarrierBits(barriers);
        if ((barriers & GL_SHADER_STORAGE_BARRIER_BIT) != 0) BufferImpl::NoteShaderStorageWritesOrdered();
        g_GLESFuncs.glMemoryBarrier(barriers);
        if (g_GLESCapabilities.IsAngleRenderer) {
            g_GLESFuncs.glFlush();
        }
    }

    void MemoryBarrierByRegion(GLbitfield barriers) {
        g_GLESFuncs.glMemoryBarrierByRegion(LowerAtomicCounterBarrierBits(barriers));
    }

    // One endpoint of a glCopyImageSubData, expressed the way the ES driver stores it.
    //
    // The frontend hands this backend the target the APPLICATION named, and three of the
    // targets core GL has do not exist in ES at all. They are not missing here either - the
    // texture managers already store a 1D texture as a height-1 2D one, a 1D array as a
    // height-1 2D array and a rectangle texture as a plain 2D one (MapToBackendTextureTarget) -
    // but glCopyImageSubData was the one path that never asked for that translation and passed
    // 0x84F5 / 0x0DE0 / 0x8C18 straight through. ES rejects the enum, the copy does not happen,
    // and with the error only asserted on (asserts are compiled out of an INFO build) the
    // destination silently keeps whatever it held.
    //
    // The 1D-array case is not just a rename: GL addresses its layers with y/height while the
    // ES 2D array that backs it addresses them with z/depth, so the two axes swap with the
    // target.
    //
    // GL_RENDERBUFFER is the exception that must NOT be translated: ES 3.2 core (and
    // GL_EXT_copy_image) take it as a srcTarget/dstTarget verbatim, while
    // ConvertGLEnumToTextureTarget answers Unknown for it and the translation below would hand
    // the driver GL_UNKNOWN_MGL.
    struct GLESCopyImageEndpoint {
        GLenum target = GL_TEXTURE_2D;
        // Exactly one of the two is set. The backend object is kept rather than its id, because
        // the id is only stable until the OTHER endpoint syncs (a sync can re-mint a texture),
        // so it is read at the point of use.
        SharedPtr<TextureImpl::BackendTextureObject> texture;
        SharedPtr<RenderbufferImpl::BackendRenderbufferObject> renderbuffer;
        GLint x = 0;
        GLint y = 0;
        GLint z = 0;

        Bool IsRenderbuffer() const { return renderbuffer != nullptr; }
        GLuint Name() const {
            if (renderbuffer) return renderbuffer->GetBackendRenderbufferId();
            return texture ? texture->GetBackendTextureId() : 0u;
        }
    };

    static Bool MakeGLESCopyImageEndpoint(const CopyImageEndpoint& endpoint, GLenum appTarget, GLint x, GLint y,
                                          GLint z, GLESCopyImageEndpoint& out) {
        if (endpoint.IsRenderbuffer()) {
            auto& twin = RenderbufferImpl::EnsureRenderbufferTwin(*endpoint.Renderbuffer);
            twin.SyncToBackend(*endpoint.Renderbuffer);
            out.renderbuffer = endpoint.Renderbuffer->BackendRenderbuffer();
            out.target = GL_RENDERBUFFER;
            out.x = x;
            out.y = y;
            out.z = z;
            return true;
        }
        // BY VALUE, not by reference. SyncTextureObjectToBackend hands back a reference to a
        // slot inside the backend texture registry, and the second call mutates that very map:
        // GetOrCreate indexes it (an insert relocates entries - by rehashing, and also by
        // robin-hood displacement well under the load factor), and Find drops any
        // entry whose state object has expired - which, with the map open-addressed and erasing
        // by shifting the probe cluster backwards, relocates entries other than the erased one.
        // Either way a reference taken by the first call is stale by the time the second returns,
        // and it is read four more times below. Copying the SharedPtr costs two refcount bumps on
        // a path that is already doing a texture copy.
        // An endpoint that named nothing is the frontend validator's INVALID_VALUE and never
        // reaches here - but the assertion that says so is compiled out of a release build, and
        // SyncTextureObjectToBackend would register a null state object.
        if (!endpoint.Texture) return false;
        out.texture = TextureImpl::SyncTexture(*endpoint.Texture);
        if (!out.texture) return false;
        const TextureTarget stateTarget = MG_Util::ConvertGLEnumToTextureTarget(appTarget);
        out.target = TextureImpl::ConvertTextureTargetToBackendGLEnum(stateTarget);
        // No axis remap for GL_TEXTURE_1D_ARRAY. The frontend STORES a 1D array with its layers
        // on y (GetBackendUploadSize moves them across to the ES 2D array's z), but this entry
        // point does not ADDRESS it that way: GL 4.6 core 18.3.2 treats every array texture as a
        // stack of slices on z and gives a 1D array a height of 1 - exactly the shape the ES 2D
        // array has - so GL's (x, 0, layer) and the ES image's (x, 0, layer) already agree.
        // Remapping y into z here fetched the wrong slice for every call that spelled the layer
        // the way GL defines it.
        out.x = x;
        out.y = y;
        out.z = z;
        return true;
    }

    static TextureInternalFormat GetCopyImageEndpointFormat(const CopyImageEndpoint& endpoint) {
        if (endpoint.IsRenderbuffer()) return endpoint.Renderbuffer->GetInternalFormat();
        return endpoint.Texture ? endpoint.Texture->GetFormat() : TextureInternalFormat::Unknown;
    }

    void CopyImageSubData(const CopyImageEndpoint& srcEndpoint, GLenum srcTarget, GLint srcLevel, GLint srcX,
                          GLint srcY, GLint srcZ, const CopyImageEndpoint& dstEndpoint, GLenum dstTarget,
                          GLint dstLevel, GLint dstX, GLint dstY, GLint dstZ, GLsizei srcWidth, GLsizei srcHeight,
                          GLsizei srcDepth) {
        GLESCopyImageEndpoint src{};
        GLESCopyImageEndpoint dst{};
        if (!MakeGLESCopyImageEndpoint(srcEndpoint, srcTarget, srcX, srcY, srcZ, src) ||
            !MakeGLESCopyImageEndpoint(dstEndpoint, dstTarget, dstX, dstY, dstZ, dst)) {
            MGLOG_E_ONCE("%s: source or destination image failed to sync; declining the copy", __func__);
            return;
        }
        const auto noteCopy = [&](Bool exact) {
            if (!dstEndpoint.Texture) return;
            const Bool followed = exact && srcEndpoint.Texture &&
                                  TextureImpl::FollowCopyImageInTextureShadow(
                                      *srcEndpoint.Texture, static_cast<Uint32>(srcLevel), IntVec3{srcX, srcY, srcZ},
                                      *dstEndpoint.Texture, static_cast<Uint32>(dstLevel), IntVec3{dstX, dstY, dstZ},
                                      IntVec3{srcWidth, srcHeight, srcDepth});
            TextureImpl::NoteDriverSideTextureWrite(*dstEndpoint.Texture, followed);
        };

        // Verbatim: GL already spells a 1D array's extent the way the ES 2D array it maps onto
        // wants it (height 1, layers on depth) - see MakeGLESCopyImageEndpoint.
        const GLsizei copyHeight = srcHeight;
        const GLsizei copyDepth = srcDepth;

        const TextureInternalFormat srcFormat = GetCopyImageEndpointFormat(srcEndpoint);
        const TextureInternalFormat dstFormat = GetCopyImageEndpointFormat(dstEndpoint);
        // Both emulation fallbacks below are written against TEXTURE ids and texture targets, so
        // an endpoint that is a renderbuffer takes the native ES copy - which accepts
        // GL_RENDERBUFFER on both sides - and reports rather than mis-dispatches if the driver
        // turns it down.
        const Bool anyRenderbuffer = src.IsRenderbuffer() || dst.IsRenderbuffer();

        const Bool srcIsDepth = MG_Util::IsDepthFormatInternalFormat(srcFormat);
        const Bool dstIsDepth = MG_Util::IsDepthFormatInternalFormat(dstFormat);
        const Bool srcStencil = MG_Util::IsStencilFormatInternalFormat(srcFormat);
        const Bool dstStencil = MG_Util::IsStencilFormatInternalFormat(dstFormat);
        if (!anyRenderbuffer && (srcIsDepth || dstIsDepth || srcStencil || dstStencil)) {
            MOBILEGL_ASSERT(srcIsDepth && dstIsDepth && !srcStencil && !dstStencil,
                            "DirectGLES CopyImageSubData only supports depth-only image copies.");
            MOBILEGL_ASSERT(src.target == GL_TEXTURE_2D && dst.target == GL_TEXTURE_2D,
                            "DirectGLES depth CopyImageSubData only supports GL_TEXTURE_2D.");
            MOBILEGL_ASSERT(src.z == 0 && dst.z == 0 && copyDepth == 1,
                            "DirectGLES depth CopyImageSubData only supports single-layer copies.");
            BlitDepthTexture2D(src.Name(), srcLevel, src.x, src.y, srcWidth, copyHeight, dst.Name(), dstLevel, dst.x,
                               dst.y, srcWidth, copyHeight);
            noteCopy(false);
            return;
        }

        if (!anyRenderbuffer &&
            (srcFormat == TextureInternalFormat::R32F || dstFormat == TextureInternalFormat::R32F)) {
            // The single glGetError below decides the fallback dispatch, and
            // ErrorLopper::Clear is compiled out at the default log level - drain
            // with the always-live helper so a stale flag cannot misroute a
            // succeeded native copy into the 2D-only fallback.
            ClearGLErrors();
            g_GLESFuncs.glCopyImageSubData(src.Name(), src.target, srcLevel, src.x, src.y, src.z, dst.Name(),
                                           dst.target, dstLevel, dst.x, dst.y, dst.z, srcWidth, copyHeight, copyDepth);
            const GLenum copyImageError = g_GLESFuncs.glGetError();
            if (copyImageError == GL_NO_ERROR) {
                noteCopy(true);
                return;
            }
            MOBILEGL_ASSERT(IsColorOnlyFormat(srcFormat) && IsColorOnlyFormat(dstFormat),
                            "DirectGLES CopyImageSubData only supports color-only or depth-only copies.");
            MOBILEGL_ASSERT(src.target == GL_TEXTURE_2D && dst.target == GL_TEXTURE_2D,
                            "DirectGLES color CopyImageSubData only supports GL_TEXTURE_2D.");
            MOBILEGL_ASSERT(src.z == 0 && dst.z == 0 && copyDepth == 1,
                            "DirectGLES color CopyImageSubData only supports single-layer copies.");
            CopyR32FTexture2D(src.Name(), srcLevel, src.x, src.y, srcWidth, copyHeight, dst.Name(), dst.target,
                              dstLevel, dst.x, dst.y);
            noteCopy(false);
            return;
        }

        ClearGLErrors();
        g_GLESFuncs.glCopyImageSubData(src.Name(), src.target, srcLevel, src.x, src.y, src.z, dst.Name(), dst.target,
                                       dstLevel, dst.x, dst.y, dst.z, srcWidth, copyHeight, copyDepth);
        // Every error condition glCopyImageSubData has was already ruled out by the frontend
        // validator, so a driver error here is an internal invariant violation, not something
        // the application can provoke. Say so where an INFO build can still see it, then trap
        // in the builds that trap - the previous bare assert left a release build with a
        // destination that silently kept its old contents.
        const GLenum copyImageError = g_GLESFuncs.glGetError();
        if (copyImageError != GL_NO_ERROR) {
            MGLOG_E_ONCE(
                "glCopyImageSubData failed: %s. src target=%s (app %s), dst target=%s (app %s)",
                MG_Util::ConvertGLEnumToString(copyImageError).c_str(),
                MG_Util::ConvertGLEnumToString(src.target).c_str(), MG_Util::ConvertGLEnumToString(srcTarget).c_str(),
                MG_Util::ConvertGLEnumToString(dst.target).c_str(), MG_Util::ConvertGLEnumToString(dstTarget).c_str());
            MOBILEGL_ASSERT(false, "glCopyImageSubData failed after frontend validation accepted the request.");
            return;
        }
        noteCopy(true);
    }

    void BindImageTexture(GLuint, GLuint, GLint, GLboolean, GLint, GLenum, GLenum) {
        // The frontend stores the binding. Draw and dispatch sync the units their program uses.
    }

    // Only the pnames MG_Impl/GLImpl/Getter/GL_Getter.cpp has no case for reach here. Every
    // indexed pname naming FRONTEND state - the indexed buffer bindings, the per-unit
    // texture/sampler bindings, the image-unit bindings, the viewport rectangles, the indexed
    // capabilities - is answered there and returns before the table is consulted, so the arms
    // this function used to carry for GL_SHADER_STORAGE_BUFFER_* and GL_IMAGE_BINDING_* were
    // unreachable duplicates of the frontend's, and they did not even agree with it (the
    // frontend reports the range glBindBufferRange was ASKED for, verbatim and unclamped; these
    // clamped it to the buffer's current storage). In practice what arrives is
    // GL_MAX_COMPUTE_WORK_GROUP_COUNT / _SIZE, which the driver owns.
    void GetIntegeri_v(GLenum target, GLuint index, GLint* data) {
        if (!data) return;
        if (g_GLESFuncs.glGetIntegeri_v) {
            g_GLESFuncs.glGetIntegeri_v(target, index, data);
        } else {
            *data = 0;
        }
    }

    // NOTE the shape here, and do not "simplify" it back to GetBackendProgramId(): this entry
    // point must never be the thing that BUILDS a backend program.
    //
    // The frontend has already recorded the rebinding on the program object
    // (SetShaderStorageBlockBinding) - that record is what GL_BUFFER_BINDING reports and what
    // BackendProgramObjectImpl::SyncToBackend replays onto every driver program it builds. So
    // the only work left here is an optimization: push the change straight onto a driver
    // program that is ALREADY built and already current with this link, so the next draw does
    // not have to be preceded by a rebuild.
    //
    // Calling GetBackendProgramId() instead would sync-on-demand from a non-draw entry point,
    // i.e. transpile and compile the whole program while the draw-path globals that the ESSL
    // is generated against (PrgramImpl::g_fragColorBroadcastCount, the snorm/unorm clamp
    // masks - established by SyncCurrentProgram) still hold another program's values. That
    // bakes a program against the wrong state, and under CPU load it was also observed to
    // fail the driver compile outright. Deferring is spec-fine: a binding only has to take
    // effect by the block's next use.
    void ShaderStorageBlockBinding(GLuint program, const GLchar* storageBlockName, GLuint storageBlockBinding) {
        if (!storageBlockName) return;
        const auto* frontend = MG_State::pGLContext->GetProgramObject(program).get();
        auto* twin = PrgramImpl::FindProgramTwin(frontend);
        if (twin && twin->GetBackendProgramId()) {
            PrgramImpl::ApplyShaderStorageBlockBinding(twin->GetBackendProgramId(), storageBlockName,
                                                       storageBlockBinding);
        }
    }

    void ClearBufferfi(GLenum buffer, GLint drawbuffer, GLfloat depth, GLint stencil) {
        TextureImpl::SyncNeccessaryTextures();
        FramebufferImpl::SyncDrawFramebuffer();
        RenderStateImpl::SyncRenderState();

        BindCurrentFBO(FramebufferTarget::Draw);
        if (buffer == GL_DEPTH_STENCIL && drawbuffer == 0)
        g_GLESFuncs.glClearBufferfi(buffer, drawbuffer, depth, stencil);
    }

    namespace {
        // A color attachment the backend widened from three channels to four has to end up
        // holding alpha 1.0 - the value GL reports for a channel the application's format does
        // not have - so an explicit per-buffer clear of it writes 1.0 rather than whatever the
        // application passed (SubstituteWidenedClearAlpha, in Managers.h). Draws can never move
        // it again: their alpha write mask is forced off, see SyncRenderState. That pairing is
        // what makes GL_DST_ALPHA blending, glReadPixels and glBlitFramebuffer all see the right
        // value without any of them being intercepted.

        // Whether draw buffer `drawbuffer` of the framebuffer currently bound as DRAW is such an
        // attachment. Answered from the mask SyncDrawFramebuffer just recomputed, so it costs nothing.
        Bool IsWidenedBoundDrawBuffer(GLenum buffer, GLint drawbuffer) {
            return buffer == GL_COLOR && drawbuffer >= 0 && drawbuffer < 32 &&
                   (FramebufferImpl::g_alphaWidenedDrawBufferMask & (1u << drawbuffer)) != 0;
        }
    } // namespace

    void ClearBufferfv(GLenum buffer, GLint drawbuffer, const GLfloat* value) {
        TextureImpl::SyncNeccessaryTextures();
        FramebufferImpl::SyncDrawFramebuffer();
        RenderStateImpl::SyncRenderState(/*forColorClear=*/buffer == GL_COLOR);

        BindCurrentFBO(FramebufferTarget::Draw);
        GLfloat widenedValue[4] = {};
        g_GLESFuncs.glClearBufferfv(
            buffer, drawbuffer,
            SubstituteWidenedClearAlpha(value, IsWidenedBoundDrawBuffer(buffer, drawbuffer), 1.0f, widenedValue));
    }

    void ClearBufferiv(GLenum buffer, GLint drawbuffer, const GLint* value) {
        TextureImpl::SyncNeccessaryTextures();
        FramebufferImpl::SyncDrawFramebuffer();
        RenderStateImpl::SyncRenderState(/*forColorClear=*/buffer == GL_COLOR);

        // SyncDrawFramebuffer early-outs for the default framebuffer, so without this
        // bind a user-FBO -> default-FBO switch would leave the clear landing on
        // the stale driver DRAW binding (the fi/fv/uiv siblings all bind too).
        BindCurrentFBO(FramebufferTarget::Draw);
        GLint widenedValue[4] = {};
        g_GLESFuncs.glClearBufferiv(
            buffer, drawbuffer,
            SubstituteWidenedClearAlpha(value, IsWidenedBoundDrawBuffer(buffer, drawbuffer), GLint(1), widenedValue));
    }

    void ClearBufferuiv(GLenum buffer, GLint drawbuffer, const GLuint* value) {
        TextureImpl::SyncNeccessaryTextures();
        FramebufferImpl::SyncDrawFramebuffer();
        RenderStateImpl::SyncRenderState(/*forColorClear=*/buffer == GL_COLOR);

        BindCurrentFBO(FramebufferTarget::Draw);
        GLuint widenedValue[4] = {};
        g_GLESFuncs.glClearBufferuiv(
            buffer, drawbuffer,
            SubstituteWidenedClearAlpha(value, IsWidenedBoundDrawBuffer(buffer, drawbuffer), GLuint(1), widenedValue));
    }

    void InvalidateFramebuffer(const MG_State::GLState::FramebufferObject& framebuffer, GLsizei numAttachments,
                               const GLenum* attachments, Bool isSub, GLint x, GLint y, GLsizei width, GLsizei height) {
        if (MG_Config::Features.EsprytFboInvalidate == MG_Config::QuirkOverride::ForceOff) return;
        if (numAttachments <= 0 || !attachments) return;
        if (isSub && (width <= 0 || height <= 0)) return;
        if (isSub ? !g_GLESFuncs.glInvalidateSubFramebuffer : !g_GLESFuncs.glInvalidateFramebuffer) return;

        const Bool isDefault = framebuffer.IsDefaultFramebuffer();
        const auto* twin = isDefault ? nullptr : FramebufferImpl::FindFramebufferTwin(&framebuffer);
        GLuint backendFboId = 0;
        if (!isDefault) {
            // A stale twin may still hold an image the application wants to keep.
            if (!twin || !twin->AttachmentsCurrent()) return;
            backendFboId = twin->GetBackendFramebufferId();
            if (backendFboId == 0) return;
        }

        // Translate desktop GL tokens into ES 3.x attachment tokens, dropping stereo-only
        // right buffers and color attachments past the driver's limit so the ES call stays valid.
        Array<GLenum, 35> translated{};
        GLsizei translatedCount = 0;
        const auto appendUnique = [&](GLenum esAttachment) {
            for (GLsizei i = 0; i < translatedCount; ++i) {
                if (translated[static_cast<SizeT>(i)] == esAttachment) return;
            }
            if (static_cast<SizeT>(translatedCount) < translated.size()) {
                translated[static_cast<SizeT>(translatedCount++)] = esAttachment;
            }
        };

        const Int maxColorAttachments = std::max(g_GLESCapabilities.MaxColorAttachments, 0);
        for (GLsizei i = 0; i < numAttachments; ++i) {
            const GLenum attachment = attachments[i];
            if (isDefault) {
                switch (attachment) {
                case GL_COLOR:
                case GL_FRONT_LEFT:
                case GL_BACK_LEFT:
                    appendUnique(GL_COLOR);
                    break;
                case GL_DEPTH:
                    appendUnique(GL_DEPTH);
                    break;
                case GL_STENCIL:
                    appendUnique(GL_STENCIL);
                    break;
                default:
                    break;
                }
                continue;
            }

            if (attachment == GL_DEPTH_ATTACHMENT || attachment == GL_STENCIL_ATTACHMENT ||
                attachment == GL_DEPTH_STENCIL_ATTACHMENT) {
                appendUnique(attachment);
                continue;
            }
            if (attachment >= GL_COLOR_ATTACHMENT0 && attachment <= GL_COLOR_ATTACHMENT31) {
                const Int index = static_cast<Int>(attachment - GL_COLOR_ATTACHMENT0);
                if (index < maxColorAttachments) {
                    appendUnique(
                        twin->GetBackendAttachmentType(MG_Util::ConvertGLEnumToFramebufferAttachmentType(attachment)));
                }
            }
        }
        if (translatedCount == 0) return;

        const GLuint previousDraw = FramebufferImpl::CurrentFramebufferBinding(FramebufferTarget::Draw);
        const GLuint previousRead = FramebufferImpl::CurrentFramebufferBinding(FramebufferTarget::Read);
        const GLenum esTarget = backendFboId == previousDraw ? GL_DRAW_FRAMEBUFFER : GL_READ_FRAMEBUFFER;
        const Bool restoreRead = esTarget == GL_READ_FRAMEBUFFER && backendFboId != previousRead;
        if (restoreRead) {
            FramebufferImpl::BindFramebufferId(GL_READ_FRAMEBUFFER, backendFboId);
        }

        if (isSub) {
            g_GLESFuncs.glInvalidateSubFramebuffer(esTarget, translatedCount, translated.data(), x, y, width, height);
        } else {
            g_GLESFuncs.glInvalidateFramebuffer(esTarget, translatedCount, translated.data());
        }

        if (restoreRead) {
            FramebufferImpl::BindFramebufferId(GL_READ_FRAMEBUFFER, previousRead);
        }
    }
} // namespace MobileGL::MG_Backend::DirectGLES
