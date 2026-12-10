// BambooMGL - MobileGL/MG_Backend/DirectGLES/LocalCommands.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "LocalCommands.h"

#include "DirectGLESInternal.h"
#include <MG_Impl/GLImpl/Texture/MipmapGenerationPlan.h>
#include <MG_Impl/Pipe/FramebufferEmit.h>
#include <MG_Impl/Pipe/OwnedDrawInputs.h>
#include <MG_Pipe/PipeSessionFail.h>
#include <MG_Impl/Pipe/PipeFill.h>
#include <MG_Impl/Pipe/ProgramEmit.h>
#include <MG_Impl/Pipe/TextureEmit.h>
#include <MG_Impl/Pipe/Verb/GpuWriteSet.h>
#include <MG_State/GLState/BufferState/PersistentMapTracker.h>
#include <MG_Util/Converters/GLToMG/TextureEnumConverter.h>
#include <MG_Util/Converters/MGToGL/TextureEnumConverter.h>
#include <MG_Util/Debug/Log.h>
#include <MG_Util/Metrics/TextureMetrics.h>

#include <algorithm>
#include <limits>
#include <utility>

namespace BambooMGL_Backend::DirectGLES {
    using namespace MobileGL;
    using namespace MobileGL::MG_Pipe;
    namespace Native = MobileGL::MG_Backend::DirectGLES;

    namespace {
        void BeforeReadOnlyCommand() {
            MG_Record::PushPersistentMapsBeforeVerb();
            MGPipeDrainDeferredDestroys();
        }

        // The fills at the GL entry point publish texture/sampler windows before either
        // execution path starts. Check their coverage on the paths that consume them here.
        Bool TextureWindowsCoverBoundUnits() {
            const auto& state = MGPipeApplier();
            if (!state.SamplerViewCount && !state.SamplerStateCount) return true;
            const Int maxTouched = gPipeInputs->GetMaxTouchedTextureUnit();
            if (maxTouched < 0) return true;
            const auto required = static_cast<Uint32>(maxTouched) + 1;
            if (!state.SamplerViewStart && !state.SamplerStateStart && state.SamplerViewCount >= required &&
                state.SamplerStateCount >= required)
                return true;
            MGLOG_E_ONCE("Draw or dispatch skipped: the published sampler windows omit a bound texture unit");
            return false;
        }

        auto BufferHandle(BufferTarget target) {
            const auto& buffer = MG_State::pGLContext->GetBufferBindingSlot(target).GetBoundObject();
            return buffer ? MGPipeResourceTrackerInstance().Find(*buffer) : kMGPipeNullHandle;
        }

        constexpr Uint8 IndexSize(GLenum type) {
            switch (type) {
            case GL_UNSIGNED_BYTE:
                return 1;
            case GL_UNSIGNED_SHORT:
                return 2;
            case GL_UNSIGNED_INT:
                return 4;
            default:
                return 0;
            }
        }

        void DrawInputError(const char* caller) {
            MG_State::pGLContext->RecordError(
                ErrorCode::InvalidOperation,
                MakeUnique<GenericErrorInfo>("MG_Impl/GLImpl", caller,
                                             "The client vertex or index fetch exceeds its addressable storage."));
        }

        void BeforeDraw() {
            MG_Record::PersistentMapTracker::Instance().PushDrawConsumers();
            MGPipeDrainDeferredDestroys();
        }

        template <typename Issue>
        void WithClientDrawInputs(const char* caller, MGPipeClientDrawInputs& inputs, Issue&& issue) {
            auto& context = *MG_State::pGLContext;
            const auto& vao = context.GetBoundVertexArray();
            auto& emitter = MGPipeVertexInputEmitterInstance();
            const Bool hasClientVertices =
                vao && !emitter.KnownWithoutClientArrays(*vao) &&
                std::any_of(vao->GetAllAttributes().begin(), vao->GetAllAttributes().end(),
                            [](const auto& attribute) { return attribute.Enabled && !attribute.Buffer; });
            inputs.ClientIndexPointers = inputs.Indices && vao && !vao->GetIndexBufferBindingSlot().GetBoundObject();
            const void* clientIndices = nullptr;
            Uint64 clientIndexBytes = 0;
            if (inputs.ClientIndexPointers && inputs.DrawCount == 1 && inputs.StageSingleIndexArray) {
                clientIndices = inputs.Indices[0];
                if (clientIndices && inputs.Counts[0] > 0)
                    clientIndexBytes = static_cast<Uint64>(inputs.Counts[0]) * inputs.IndexSize;
            }
            // Resolve earlier GPU writes before marking this draw's potential writes.
            if (hasClientVertices || clientIndexBytes) {
                MGPipeOwnedDrawInputs owned(context);
                if (!owned.Prepare(inputs, hasClientVertices, clientIndices, clientIndexBytes)) {
                    DrawInputError(caller);
                    return;
                }
                MG_Record::MarkGpuWritesForDraw();
                issue(clientIndexBytes != 0);
                return;
            }
            MG_Record::MarkGpuWritesForDraw();
            issue(false);
        }

        template <typename Issue>
        void DrawArraysWithInputs(const char* caller, const GLint* first, const GLsizei* count, GLsizei draws,
                                  GLsizei instances, GLuint baseInstance, Issue&& issue) {
            BeforeDraw();
            if (!TextureWindowsCoverBoundUnits()) return;
            MGPipeClientDrawInputs inputs{};
            inputs.Firsts = first;
            inputs.Counts = count;
            inputs.DrawCount = draws;
            inputs.InstanceCount = instances;
            inputs.BaseInstance = baseInstance;
            WithClientDrawInputs(caller, inputs, [&](Bool) { issue(); });
        }

        template <typename Issue>
        void DrawIndexedWithInputs(const char* caller, GLenum type, GLsizei count, const void* indices,
                                   GLint baseVertex, GLsizei instances, GLuint baseInstance, Issue&& issue) {
            BeforeDraw();
            if (!TextureWindowsCoverBoundUnits()) return;
            const auto& state = MGPipeApplier();
            const auto& vao = MG_State::pGLContext->GetBoundVertexArray();
            if (vao && !MGPipeHandleIsNull(state.IndexBuffer.Res) &&
                MGPipeVertexInputEmitterInstance().KnownWithoutClientArrays(*vao)) {
                MG_Record::MarkGpuWritesForDraw();
                issue(indices);
                return;
            }
            MGPipeClientDrawInputs inputs{};
            inputs.IndexSize = IndexSize(type);
            inputs.Counts = &count;
            inputs.Indices = &indices;
            inputs.BaseVertices = &baseVertex;
            inputs.DrawCount = 1;
            inputs.InstanceCount = instances;
            inputs.BaseInstance = baseInstance;
            inputs.StageSingleIndexArray = true;
            WithClientDrawInputs(caller, inputs, [&](Bool staged) { issue(staged ? nullptr : indices); });
        }

        template <typename Issue>
        void DrawIndirectWithInputs(const char* caller, GLenum type, const void* indirect, GLsizei drawcount,
                                    GLsizei stride, GLintptr parameterOffset, Bool counted, Issue&& issue) {
            BeforeDraw();
            if (!TextureWindowsCoverBoundUnits()) return;
            auto& state = MGPipeApplier();
            const auto commandBuffer = BufferHandle(BufferTarget::DrawIndirect);
            const auto parameterBuffer = counted ? BufferHandle(BufferTarget::Parameter) : kMGPipeNullHandle;
            if (MGPipeHandleIsNull(commandBuffer) || (counted && MGPipeHandleIsNull(parameterBuffer))) {
                DrawInputError(caller);
                return;
            }
            const MGPipeClientIndirect commands{reinterpret_cast<SizeT>(indirect), static_cast<Uint64>(parameterOffset),
                                                static_cast<Uint32>(stride), static_cast<Uint32>(drawcount), counted};
            MGPipeClientDrawInputs inputs{};
            inputs.IndexSize = IndexSize(type);
            inputs.Indirect = &commands;
            WithClientDrawInputs(caller, inputs, [&](Bool) {
                state.VerbIndirectBuffer = commandBuffer;
                state.VerbIndirectParameterBuffer = parameterBuffer;
                issue();
                state.VerbIndirectBuffer = state.VerbIndirectParameterBuffer = kMGPipeNullHandle;
            });
        }

        void MultiDrawIndexed(GLenum mode, const GLsizei* count, GLenum type, const void* const* indices,
                              GLsizei drawcount, const GLint* basevertex) {
            if (drawcount <= 0 || !count || !indices) return;
            BeforeDraw();
            if (!TextureWindowsCoverBoundUnits()) return;
            MGPipeClientDrawInputs inputs{};
            inputs.IndexSize = IndexSize(type);
            inputs.Counts = count;
            inputs.Indices = indices;
            inputs.BaseVertices = basevertex;
            inputs.DrawCount = drawcount;
            WithClientDrawInputs("MultiDrawElements", inputs, [&](Bool) {
                Native::MultiDrawElementsBaseVertex(mode, count, type, indices, drawcount, basevertex);
            });
        }
    } // namespace

    void DrawArrays(GLenum mode, GLint first, GLsizei count) {
        DrawArraysWithInputs(__func__, &first, &count, 1, 1, 0, [&] { Native::DrawArrays(mode, first, count); });
    }

    void DrawElements(GLenum mode, GLsizei count, GLenum type, const void* indices) {
        DrawIndexedWithInputs(__func__, type, count, indices, 0, 1, 0,
                              [&](const void* offset) { Native::DrawElements(mode, count, type, offset); });
    }

    void DrawElementsBaseVertex(GLenum mode, GLsizei count, GLenum type, const void* indices, GLint basevertex) {
        DrawIndexedWithInputs(__func__, type, count, indices, basevertex, 1, 0, [&](const void* offset) {
            if (basevertex == 0)
                Native::DrawElements(mode, count, type, offset);
            else
                Native::DrawElementsBaseVertex(mode, count, type, offset, basevertex);
        });
    }

    void DrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const void* indices) {
        DrawIndexedWithInputs(__func__, type, count, indices, 0, 1, 0, [&](const void* offset) {
            Native::DrawRangeElements(mode, start, end, count, type, offset);
        });
    }

    void DrawRangeElementsBaseVertex(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type,
                                     const void* indices, GLint basevertex) {
        DrawIndexedWithInputs(__func__, type, count, indices, basevertex, 1, 0, [&](const void* offset) {
            if (basevertex == 0)
                Native::DrawRangeElements(mode, start, end, count, type, offset);
            else
                Native::DrawRangeElementsBaseVertex(mode, start, end, count, type, offset, basevertex);
        });
    }

    void DrawElementsInstanced(GLenum mode, GLsizei count, GLenum type, const void* indices, GLsizei instancecount) {
        DrawIndexedWithInputs(__func__, type, count, indices, 0, instancecount, 0, [&](const void* offset) {
            if (instancecount == 1) {
                Native::DrawElements(mode, count, type, offset);
                return;
            }
            Native::DrawElementsInstanced(mode, count, type, offset, instancecount);
        });
    }

    void DrawElementsInstancedBaseVertex(GLenum mode, GLsizei count, GLenum type, const void* indices,
                                         GLsizei instancecount, GLint basevertex) {
        DrawIndexedWithInputs(__func__, type, count, indices, basevertex, instancecount, 0, [&](const void* offset) {
            if (instancecount == 1) {
                if (basevertex)
                    Native::DrawElementsBaseVertex(mode, count, type, offset, basevertex);
                else
                    Native::DrawElements(mode, count, type, offset);
                return;
            }
            if (basevertex)
                Native::DrawElementsInstancedBaseVertex(mode, count, type, offset, instancecount, basevertex);
            else
                Native::DrawElementsInstanced(mode, count, type, offset, instancecount);
        });
    }

    void DrawElementsInstancedBaseInstance(GLenum mode, GLsizei count, GLenum type, const void* indices,
                                           GLsizei instancecount, GLuint baseinstance) {
        DrawIndexedWithInputs(__func__, type, count, indices, 0, instancecount, baseinstance, [&](const void* offset) {
            if (instancecount == 1 && baseinstance == 0) {
                Native::DrawElements(mode, count, type, offset);
                return;
            }
            if (baseinstance)
                Native::DrawElementsInstancedBaseInstance(mode, count, type, offset, instancecount, baseinstance);
            else
                Native::DrawElementsInstanced(mode, count, type, offset, instancecount);
        });
    }

    void DrawElementsInstancedBaseVertexBaseInstance(GLenum mode, GLsizei count, GLenum type, const void* indices,
                                                     GLsizei instancecount, GLint basevertex, GLuint baseinstance) {
        DrawIndexedWithInputs(
            __func__, type, count, indices, basevertex, instancecount, baseinstance, [&](const void* offset) {
                if (instancecount == 1 && baseinstance == 0) {
                    if (basevertex)
                        Native::DrawElementsBaseVertex(mode, count, type, offset, basevertex);
                    else
                        Native::DrawElements(mode, count, type, offset);
                    return;
                }
                if (baseinstance && basevertex)
                    Native::DrawElementsInstancedBaseVertexBaseInstance(mode, count, type, offset, instancecount,
                                                                        basevertex, baseinstance);
                else if (baseinstance)
                    Native::DrawElementsInstancedBaseInstance(mode, count, type, offset, instancecount, baseinstance);
                else if (basevertex)
                    Native::DrawElementsInstancedBaseVertex(mode, count, type, offset, instancecount, basevertex);
                else
                    Native::DrawElementsInstanced(mode, count, type, offset, instancecount);
            });
    }

    void DrawArraysInstanced(GLenum mode, GLint first, GLsizei count, GLsizei instancecount) {
        DrawArraysWithInputs(__func__, &first, &count, 1, instancecount, 0, [&] {
            if (instancecount == 1)
                Native::DrawArrays(mode, first, count);
            else
                Native::DrawArraysInstanced(mode, first, count, instancecount);
        });
    }

    void DrawArraysInstancedBaseInstance(GLenum mode, GLint first, GLsizei count, GLsizei instancecount,
                                         GLuint baseinstance) {
        DrawArraysWithInputs(__func__, &first, &count, 1, instancecount, baseinstance, [&] {
            if (instancecount == 1 && baseinstance == 0)
                Native::DrawArrays(mode, first, count);
            else if (baseinstance)
                Native::DrawArraysInstancedBaseInstance(mode, first, count, instancecount, baseinstance);
            else
                Native::DrawArraysInstanced(mode, first, count, instancecount);
        });
    }

    void MultiDrawArrays(GLenum mode, const GLint* first, const GLsizei* count, GLsizei drawcount) {
        if (drawcount <= 0 || !first || !count) return;
        DrawArraysWithInputs(__func__, first, count, drawcount, 1, 0,
                             [&] { Native::MultiDrawArrays(mode, first, count, drawcount); });
    }

    void MultiDrawElements(GLenum mode, const GLsizei* count, GLenum type, const GLvoid* const* indices,
                           GLsizei drawcount) {
        MultiDrawIndexed(mode, count, type, indices, drawcount, nullptr);
    }

    void MultiDrawElementsBaseVertex(GLenum mode, const GLsizei* count, GLenum type, const GLvoid* const* indices,
                                     GLsizei drawcount, const GLint* basevertex) {
        MultiDrawIndexed(mode, count, type, indices, drawcount, basevertex);
    }

    void DrawArraysIndirect(GLenum mode, const void* indirect) {
        DrawIndirectWithInputs(__func__, 0, indirect, 1, 0, 0, false,
                               [&] { Native::DrawArraysIndirect(mode, indirect); });
    }

    void DrawElementsIndirect(GLenum mode, GLenum type, const void* indirect) {
        DrawIndirectWithInputs(__func__, type, indirect, 1, 0, 0, false,
                               [&] { Native::DrawElementsIndirect(mode, type, indirect); });
    }

    void MultiDrawArraysIndirect(GLenum mode, const void* indirect, GLsizei drawcount, GLsizei stride) {
        DrawIndirectWithInputs(__func__, 0, indirect, drawcount, stride, 0, false, [&] {
            if (drawcount == 1 && stride == 0)
                Native::DrawArraysIndirect(mode, indirect);
            else
                Native::MultiDrawArraysIndirect(mode, indirect, drawcount, stride);
        });
    }

    void MultiDrawElementsIndirect(GLenum mode, GLenum type, const void* indirect, GLsizei drawcount, GLsizei stride) {
        DrawIndirectWithInputs(__func__, type, indirect, drawcount, stride, 0, false, [&] {
            if (drawcount == 1 && stride == 0)
                Native::DrawElementsIndirect(mode, type, indirect);
            else
                Native::MultiDrawElementsIndirect(mode, type, indirect, drawcount, stride);
        });
    }

    void MultiDrawArraysIndirectCount(GLenum mode, const void* indirect, GLintptr drawcount, GLsizei maxdrawcount,
                                      GLsizei stride) {
        DrawIndirectWithInputs(__func__, 0, indirect, maxdrawcount, stride, drawcount, true, [&] {
            Native::MultiDrawArraysIndirectCount(mode, indirect, drawcount, maxdrawcount, stride);
        });
    }

    void MultiDrawElementsIndirectCount(GLenum mode, GLenum type, const void* indirect, GLintptr drawcount,
                                        GLsizei maxdrawcount, GLsizei stride) {
        DrawIndirectWithInputs(__func__, type, indirect, maxdrawcount, stride, drawcount, true, [&] {
            Native::MultiDrawElementsIndirectCount(mode, type, indirect, drawcount, maxdrawcount, stride);
        });
    }

    namespace {
        using Texture = MG_State::GLState::ITextureObject;
        using Framebuffer = MG_State::GLState::FramebufferObject;

        const SharedPtr<Texture>& BoundTexture(GLenum target) {
            auto& context = *MG_State::pGLContext;
            return context.GetTextureUnitObject(context.GetActiveTextureUnit())
                .GetBindingSlot(MG_Util::ConvertGLEnumToTextureTarget(target))
                .GetBoundObject();
        }

        template <typename Clear>
        void ClearNamed(const Framebuffer& fbo, Clear&& clear) {
            BeforeReadOnlyCommand();
            auto& state = MGPipeApplier();
            const auto handle = MGPipeFramebufferEmitter::HandleFor(fbo);
            if (!MGPipeHandleIsNull(handle) && !state.FramebufferRecordFor(handle)) {
                MGLOG_E_ONCE("Named clear skipped: framebuffer state has not been published");
                return;
            }
            const auto previous = std::exchange(state.BoundFramebuffer[0], handle);
            clear();
            state.BoundFramebuffer[0] = previous;
        }

        MGPipeHandle PublishedHandle(MGPipeKind kind, Uint64 lifetime) {
            return MGPipeSlots().FindByLifetimeId(kind, lifetime);
        }

        MG_Backend::CopyImageEndpoint PublishedEndpoint(const MG_Backend::CopyImageEndpoint& image) {
            MG_Backend::CopyImageEndpoint endpoint;
            if (image.IsRenderbuffer()) {
                endpoint.RenderbufferHandle =
                    PublishedHandle(MGPipeKind::Renderbuffer, image.Renderbuffer->GetLifetimeId());
            } else {
                endpoint.TextureHandle = PublishedHandle(MGPipeKind::Texture, image.Texture->GetLifetimeId());
            }
            return endpoint;
        }

        void GenerateMipmapFor(const Texture& texture, GLenum target) {
            BeforeReadOnlyCommand();
            auto& state = MGPipeApplier();
            state.VerbMipRes = MGPipeTextureEmitterInstance().FindTexture(texture);
            state.VerbMipBaseLevel = texture.GetLevelRange().x();
            const auto* mipmap = dynamic_cast<const MG_State::GLState::TextureObjectMipmap*>(&texture);
            if (mipmap && !texture.GetUploadTargets().empty()) {
                const auto range =
                    MG_Impl::GLImpl::ComputeMipmapGenerationRange(*mipmap, texture.GetUploadTargets()[0]);
                state.VerbMipLevelCount = std::min<Uint>(range.End, mipmap->GetMipmapLevelCount());
            }
            Native::GenerateMipmap(target);
            state.VerbMipRes = kMGPipeNullHandle;
            state.VerbMipBaseLevel = state.VerbMipLevelCount = 0;
        }

        template <typename Copy>
        void CopyToTexture(const Texture& texture, Copy&& copy) {
            BeforeReadOnlyCommand();
            auto& state = MGPipeApplier();
            state.VerbCopyTexDst = MGPipeTextureEmitterInstance().FindTexture(texture);
            copy();
            state.VerbCopyTexDst = kMGPipeNullHandle;
        }
    } // namespace

    void Clear(GLbitfield mask) {
        BeforeReadOnlyCommand();
        Native::Clear(mask);
    }

    void ClearBufferfi(GLenum buffer, GLint drawbuffer, GLfloat depth, GLint stencil) {
        BeforeReadOnlyCommand();
        Native::ClearBufferfi(buffer, drawbuffer, depth, stencil);
    }

    void ClearBufferfv(GLenum buffer, GLint drawbuffer, const GLfloat* value) {
        BeforeReadOnlyCommand();
        Native::ClearBufferfv(buffer, drawbuffer, value);
    }

    void ClearBufferiv(GLenum buffer, GLint drawbuffer, const GLint* value) {
        BeforeReadOnlyCommand();
        Native::ClearBufferiv(buffer, drawbuffer, value);
    }

    void ClearBufferuiv(GLenum buffer, GLint drawbuffer, const GLuint* value) {
        BeforeReadOnlyCommand();
        Native::ClearBufferuiv(buffer, drawbuffer, value);
    }

    void PauseTransformFeedback() {
        BeforeReadOnlyCommand();
        Native::XfbImpl::PauseTransformFeedback();
    }

    void ResumeTransformFeedback() {
        BeforeReadOnlyCommand();
        Native::XfbImpl::ResumeTransformFeedback();
    }

    void ClearNamedFramebufferfi(const SharedPtr<MG_State::GLState::FramebufferObject>& fbo, GLenum buffer,
                                 GLint drawbuffer, GLfloat depth, GLint stencil) {
        ClearNamed(*fbo, [&] { Native::ClearBufferfi(buffer, drawbuffer, depth, stencil); });
    }

    void ClearNamedFramebufferfv(const SharedPtr<MG_State::GLState::FramebufferObject>& fbo, GLenum buffer,
                                 GLint drawbuffer, const GLfloat* value) {
        ClearNamed(*fbo, [&] { Native::ClearBufferfv(buffer, drawbuffer, value); });
    }

    void ClearNamedFramebufferiv(const SharedPtr<MG_State::GLState::FramebufferObject>& fbo, GLenum buffer,
                                 GLint drawbuffer, const GLint* value) {
        ClearNamed(*fbo, [&] { Native::ClearBufferiv(buffer, drawbuffer, value); });
    }

    void ClearNamedFramebufferuiv(const SharedPtr<MG_State::GLState::FramebufferObject>& fbo, GLenum buffer,
                                  GLint drawbuffer, const GLuint* value) {
        ClearNamed(*fbo, [&] { Native::ClearBufferuiv(buffer, drawbuffer, value); });
    }

    void BlitFramebuffer(GLint srcX0, GLint srcY0, GLint srcX1, GLint srcY1, GLint dstX0, GLint dstY0, GLint dstX1,
                         GLint dstY1, GLbitfield mask, GLenum filter) {
        BeforeReadOnlyCommand();
        Native::BlitFramebuffer(srcX0, srcY0, srcX1, srcY1, dstX0, dstY0, dstX1, dstY1, mask, filter);
    }

    void BlitNamedFramebuffer(const SharedPtr<MG_State::GLState::FramebufferObject>& read,
                              const SharedPtr<MG_State::GLState::FramebufferObject>& draw, GLint srcX0, GLint srcY0,
                              GLint srcX1, GLint srcY1, GLint dstX0, GLint dstY0, GLint dstX1, GLint dstY1,
                              GLbitfield mask, GLenum filter) {
        MGPipeValidateForVerb(MGPipeVerb::BlitNamedFramebuffer);
        BeforeReadOnlyCommand();
        Native::BlitNamedFramebuffer(MGPipeFramebufferEmitter::HandleFor(*read),
                                     MGPipeFramebufferEmitter::HandleFor(*draw), srcX0, srcY0, srcX1, srcY1, dstX0,
                                     dstY0, dstX1, dstY1, mask, filter);
    }

    void GenerateMipmap(GLenum target) {
        GenerateMipmapFor(*BoundTexture(target), target);
    }

    void GenerateTextureMipmap(const SharedPtr<MG_State::GLState::ITextureObject>& texture, GLenum target) {
        GenerateMipmapFor(*texture, target);
    }

    void CopyTexImage2D(GLenum target, GLint level, GLenum format, GLint x, GLint y, GLsizei width, GLsizei height,
                        GLint border) {
        CopyToTexture(*BoundTexture(target),
                      [&] { Native::CopyTexImage2D(target, level, format, x, y, width, height, border); });
    }

    void CopyTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint x, GLint y, GLsizei width,
                           GLsizei height) {
        CopyToTexture(*BoundTexture(target),
                      [&] { Native::CopyTexSubImage2D(target, level, xoffset, yoffset, x, y, width, height); });
    }

    void CopyTextureSubImage2D(const SharedPtr<MG_State::GLState::ITextureObject>& texture, GLenum target, GLint level,
                               GLint xoffset, GLint yoffset, GLint x, GLint y, GLsizei width, GLsizei height) {
        CopyToTexture(*texture,
                      [&] { Native::CopyTexSubImage2D(target, level, xoffset, yoffset, x, y, width, height); });
    }

    void CopyImageSubData(const MG_Backend::CopyImageEndpoint& src, GLenum srcTarget, GLint srcLevel, GLint srcX,
                          GLint srcY, GLint srcZ, const MG_Backend::CopyImageEndpoint& dst, GLenum dstTarget,
                          GLint dstLevel, GLint dstX, GLint dstY, GLint dstZ, GLsizei srcWidth, GLsizei srcHeight,
                          GLsizei srcDepth) {
        const auto source = PublishedEndpoint(src);
        const auto destination = PublishedEndpoint(dst);
        if ((MGPipeHandleIsNull(source.TextureHandle) && MGPipeHandleIsNull(source.RenderbufferHandle)) ||
            (MGPipeHandleIsNull(destination.TextureHandle) && MGPipeHandleIsNull(destination.RenderbufferHandle))) {
            MGLOG_E_ONCE("Image copy skipped: source or destination storage has not been published");
            return;
        }
        Native::CopyImageSubData(source, srcTarget, srcLevel, srcX, srcY, srcZ, destination, dstTarget, dstLevel, dstX,
                                 dstY, dstZ, srcWidth, srcHeight, srcDepth);
    }

    void BindImageTexture(GLuint unit, GLuint texture, GLint level, GLboolean layered, GLint layer, GLenum access,
                          GLenum format) {
        Native::BindImageTexture(unit, texture, level, layered, layer, access, format);
        MGPipeApplierNoteTextureStateMoved();
    }

    void ShaderStorageBlockBinding(GLuint program, const GLchar* storageBlockName, GLuint storageBlockBinding) {
        if (!storageBlockName) return;
        BeforeReadOnlyCommand();
        auto& state = MGPipeApplier();
        const auto& object = MG_State::pGLContext->GetProgramObject(program);
        if (object) {
            object->JoinLinkAndSpirv();
            Uint64 bytes = 0;
            auto& emitter = MGPipeProgramEmitterInstance();
            state.VerbStorageBlockProgram = emitter.AcquireShaderCso(*object, bytes);
            emitter.EmitProgramBindings(*object, state.VerbStorageBlockProgram);
        }
        Native::ShaderStorageBlockBinding(program, storageBlockName, storageBlockBinding);
        state.VerbStorageBlockProgram = kMGPipeNullHandle;
    }

    void DispatchCompute(GLuint numGroupsX, GLuint numGroupsY, GLuint numGroupsZ) {
        MG_Record::PersistentMapTracker::Instance().PushDrawConsumers();
        MG_Record::MarkGpuWritesForDispatch();
        if (TextureWindowsCoverBoundUnits()) Native::DispatchCompute(numGroupsX, numGroupsY, numGroupsZ);
    }

    void DispatchComputeIndirect(GLintptr indirect) {
        MG_Record::PersistentMapTracker::Instance().PushDrawConsumers();
        MG_Record::MarkGpuWritesForDispatch();
        if (!TextureWindowsCoverBoundUnits()) return;
        auto& buffer = MGPipeApplier().VerbDispatchIndirectBuffer;
        const auto& bound = MG_State::pGLContext->GetBufferBindingSlot(BufferTarget::DispatchIndirect).GetBoundObject();
        if (bound) buffer = PublishedHandle(MGPipeKind::Buffer, bound->GetLifetimeId());
        Native::DispatchComputeIndirect(indirect);
        buffer = kMGPipeNullHandle;
    }

    void BeginTransformFeedback(GLenum primitiveMode) {
        BeforeReadOnlyCommand();
        auto& state = MGPipeApplier();
        StreamOutputSpan span{};
        auto& context = *MG_State::pGLContext;
        state.BoundStreamOutputLifetimeId = context.GetBoundTransformFeedbackLifetimeId();
        const auto& program = context.GetTransformFeedbackProgram();
        if (program) {
            Uint64 bytes = 0;
            span.CaptureProgram = MG_Pipe::MGPipeProgramEmitterInstance().AcquireShaderCso(*program, bytes);
        }
        static_assert(MG_State::GLState::GLContext::MAX_TRANSFORM_FEEDBACK_BUFFERS == 4);
        for (Uint i = 0; i < 4; ++i) {
            const auto& point = context.GetBufferBindingPoint(BufferTarget::TransformFeedback, i);
            const auto& buffer = point.GetBoundObject();
            if (!buffer) continue;
            const auto range = point.GetRange();
            const SizeT start = std::min(range.start, buffer->GetSize());
            const SizeT end = std::min(range.end, buffer->GetSize());
            span.Targets[i] = {MG_Pipe::MGPipeResourceTrackerInstance().Find(*buffer), start,
                               end > start ? end - start : 0};
        }
        state.StreamOutputSpans[state.BoundStreamOutputLifetimeId] = span;
        Native::XfbImpl::BeginTransformFeedback(primitiveMode);
    }

    void EndTransformFeedback() {
        BeforeReadOnlyCommand();
        Native::XfbImpl::EndTransformFeedback();
        auto& state = MGPipeApplier();
        state.StreamOutputSpans.erase(state.BoundStreamOutputLifetimeId);
    }

    void BindTransformFeedback(GLuint name) {
        BeforeReadOnlyCommand();
        MGPipeApplier().BoundStreamOutputLifetimeId = MG_State::pGLContext->GetBoundTransformFeedbackLifetimeId();
        Native::XfbImpl::BindTransformFeedback(name);
    }

    void DeleteTransformFeedback(GLuint name) {
        BeforeReadOnlyCommand();
        const auto& context = *MG_State::pGLContext;
        auto& state = MGPipeApplier();
        const auto lifetime = context.GetTransformFeedbackLifetimeId(name);
        if (lifetime) {
            state.StreamOutputSpans.erase(lifetime);
            if (state.BoundStreamOutputLifetimeId == lifetime) state.BoundStreamOutputLifetimeId = 0;
        }
        state.VerbDeleteStreamOutputLifetimeId = lifetime;
        Native::XfbImpl::DeleteTransformFeedback(name);
        state.VerbDeleteStreamOutputLifetimeId = 0;
        if (context.GetBoundTransformFeedbackName() == name) {
            state.BoundStreamOutputLifetimeId = context.GetTransformFeedbackLifetimeId(0);
            Native::XfbImpl::BindTransformFeedback(0);
        }
    }

    namespace {
        using Buffer = MG_State::GLState::BufferObject;

        struct ReadbackLayout {
            Uint64 RowBytes = 0, RowStride = 0, ImageStride = 0, Start = 0, End = 0, Tight = 0;
        };

        Bool CheckedReadbackLayout(Uint64 width, Uint64 height, Uint64 depth, Uint64 bpp,
                                   const PixelStoreParameters& pack, Bool imagePack, ReadbackLayout& out) {
            constexpr Uint64 limit = std::numeric_limits<SizeT>::max();
            auto mul = [&](Uint64 a, Uint64 b, Uint64& result) {
                if (a && b > limit / a) return false;
                result = a * b; return true;
            };
            auto add = [&](Uint64 a, Uint64 b, Uint64& result) {
                if (a > limit || b > limit - a) return false;
                result = a + b; return true;
            };
            if (!width || !height || !depth || !bpp) return false;
            const Uint64 align = std::max<Int>(pack.Alignment, 1);
            Uint64 rawRow = 0, rounded = 0, skipRows = 0, skipPixels = 0, skipImages = 0;
            Uint64 lastImage = 0, lastRow = 0;
            if (!mul(width, bpp, out.RowBytes) ||
                !mul(pack.RowLength > 0 ? pack.RowLength : width, bpp, rawRow) ||
                !add(rawRow, align - 1, rounded) ||
                !mul(rounded / align, align, out.RowStride) ||
                !mul(imagePack && pack.ImageHeight > 0 ? pack.ImageHeight : height, out.RowStride, out.ImageStride) ||
                !mul(pack.SkipRows, out.RowStride, skipRows) || !mul(pack.SkipPixels, bpp, skipPixels) ||
                !mul(imagePack ? pack.SkipImages : 0, out.ImageStride, skipImages) ||
                !add(skipRows, skipPixels, out.Start) || !add(out.Start, skipImages, out.Start) ||
                !mul(depth - 1, out.ImageStride, lastImage) || !mul(height - 1, out.RowStride, lastRow) ||
                !add(out.Start, lastImage, out.End) || !add(out.End, lastRow, out.End) ||
                !add(out.End, out.RowBytes, out.End) || !mul(out.RowBytes, height, out.Tight) ||
                !mul(out.Tight, depth, out.Tight)) return false;
            return true;
        }

        void RecordReadbackRangeError(const char* caller) {
            MG_State::pGLContext->RecordError(
                ErrorCode::InvalidOperation,
                MakeUnique<GenericErrorInfo>("MG_Impl/GLImpl", caller,
                                             "Pixel packing exceeds the destination or its addressable range."));
        }

        Uint32 ReadbackSwapGroup(GLenum type, const PixelStoreParameters& pack) {
            if (!pack.SwapBytes) return 0;
            const auto dataType = MG_Util::ConvertGLEnumToTexturePixelDataType(type);
            SizeT group = MG_Util::GetSizedTexturePixelDataTypeSize(dataType);
            if (group == 0) group = MG_Util::GetBaseTexturePixelDataTypeSize(dataType);
            // This packed depth/stencil type contains two independent 32-bit words.
            if (type == GL_FLOAT_32_UNSIGNED_INT_24_8_REV) group = 4;
            return group <= 1 ? 0 : static_cast<Uint32>(group);
        }

        void ApplyReadbackByteSwap(void* pixels, Uint64 bytes, GLenum type, const PixelStoreParameters& pack) {
            const SizeT group = ReadbackSwapGroup(type, pack);
            if (group == 0 || pixels == nullptr) return;
            auto* data = static_cast<Uint8*>(pixels);
            for (Uint64 at = 0; at + group <= bytes; at += group) {
                for (SizeT i = 0; i < group / 2; ++i) {
                    std::swap(data[at + i], data[at + group - 1 - i]);
                }
            }
        }

        SizeT ReadbackBytesPerPixel(GLenum format, GLenum type) {
            return MG_Util::GetInputBytesPerPixel(MG_Util::ConvertGLEnumToTextureInputFormat(format),
                                                  MG_Util::ConvertGLEnumToTexturePixelDataType(type));
        }

        const SharedPtr<Buffer>& PackBuffer() {
            return MG_State::pGLContext->GetBufferBindingSlot(BufferTarget::PixelPack).GetBoundObject();
        }

        // Driver reads use neutral pack state. Apply the desktop pack layout here, where
        // an application pointer and a pixel-pack buffer offset are unambiguous.
        class NeutralPackScope {
        public:
            NeutralPackScope() : m_saved{gPipeInputs->GetPixelStoreParameters(false)} {
                MGPipeApplySetPixelPackState(MGPipeNeutralReadPixelsPack());
            }
            ~NeutralPackScope() { MGPipeApplySetPixelPackState(m_saved); }

        private:
            MGPPixelPackState m_saved;
        };

        class ReadbackDestination {
        public:
            ReadbackDestination(const SharedPtr<Buffer>& pbo, void* pixels)
                : m_buffer(pbo.get()), m_pixels(pixels), m_offset(reinterpret_cast<SizeT>(pixels)) {}

            Bool Prepare(Uint64 end) {
                if (!m_buffer) return true;
                if (m_offset > m_buffer->GetSize() || end > m_buffer->GetSize() - m_offset) return false;
                if (m_offset + end <= 0x7fffffffu && !m_buffer->IsMapped() &&
                    MG_Record::BufferWritebackIsReachable(*m_buffer)) {
                    m_handle = PublishedHandle(MGPipeKind::Buffer, m_buffer->GetLifetimeId());
                }
                return true;
            }

            Bool Begin(MGPipeVerb command) const {
                if (!m_buffer) return true;
                if (!MGPipeHandleIsNull(m_handle)) {
                    MG_Record::MarkReadPixelsPackBuffer();
                    return true;
                }
                MGPipeValidateForVerbBarriered(command);
                return m_buffer->SyncGpuWrites();
            }

            Bool IsClient() const { return !m_buffer; }

            Bool Write(Uint64 offset, Uint8* bytes, SizeT size) const {
                if (!m_buffer) {
                    if (m_pixels) Memcpy(static_cast<Uint8*>(m_pixels) + offset, bytes, size);
                    return true;
                }
                offset += m_offset;
                if (MGPipeHandleIsNull(m_handle)) {
                    m_buffer->UploadSubData({bytes, size}, offset);
                    return true;
                }
                MGPSubData write{};
                write.Res = m_handle;
                write.Target = kMGPipeResourceTargetBuffer;
                if (!MGPipeSetSubDataBufferRange(write, offset, size)) return false;
                const MGPipeServerOriginatedWriteScope readbackWrite;
                return MGPipeApplyResourceSubData(write, bytes, nullptr);
            }

        private:
            Buffer* m_buffer;
            void* m_pixels;
            SizeT m_offset;
            MGPipeHandle m_handle = kMGPipeNullHandle;
        };

        Bool WritePacked(const ReadbackDestination& destination, const ReadbackLayout& layout, Uint64 rows,
                         Uint64 images, Uint8* bytes) {
            if (layout.RowStride == layout.RowBytes) {
                const Uint64 imageBytes = layout.RowBytes * rows;
                if (images == 1 || layout.ImageStride == imageBytes)
                    return destination.Write(layout.Start, bytes, imageBytes * images);
                for (Uint64 image = 0; image < images; ++image) {
                    if (!destination.Write(layout.Start + image * layout.ImageStride, bytes + image * imageBytes,
                                           imageBytes))
                        return false;
                }
                return true;
            }
            for (Uint64 image = 0; image < images; ++image) {
                for (Uint64 row = 0; row < rows; ++row) {
                    if (!destination.Write(layout.Start + image * layout.ImageStride + row * layout.RowStride,
                                           bytes + (image * rows + row) * layout.RowBytes, layout.RowBytes))
                        return false;
                }
            }
            return true;
        }

        GLint OffsetReadOrigin(GLint origin, Uint64 offset) {
            return static_cast<GLint>(std::min<Int64>(static_cast<Int64>(origin) + static_cast<Int64>(offset),
                                                      std::numeric_limits<GLint>::max()));
        }
    } // namespace

    void ReadPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, void* pixels) {
        BeforeReadOnlyCommand();
        if (width <= 0 || height <= 0) return;
        const auto pack = MG_State::pGLContext->GetPixelStoreParameters(false);
        const SizeT bpp = ReadbackBytesPerPixel(format, type);
        ReadbackLayout layout;
        ReadbackDestination destination(PackBuffer(), pixels);
        if (!CheckedReadbackLayout(width, height, 1, bpp, pack, false, layout) || !destination.Prepare(layout.End)) {
            RecordReadbackRangeError("ReadPixels");
            return;
        }
        if (!destination.Begin(MGPipeVerb::ReadPixels)) return;

        // Bound temporary memory for large framebuffer reads. A band has either
        // whole rows or one fragment of a row, so a tight client layout can be read directly.
        constexpr Uint64 maxBandBytes = 0x7fffffffu;
        const Uint64 columns = std::min<Uint64>(width, maxBandBytes / bpp);
        const Uint64 rows = columns == static_cast<Uint64>(width) ? maxBandBytes / layout.RowBytes : 1;
        const Bool direct = destination.IsClient() && pixels && !layout.Start && layout.RowStride == layout.RowBytes;
        Vector<Uint8> scratch;
        for (Uint64 row = 0; row < static_cast<Uint64>(height); row += rows) {
            const Uint64 bandRows = std::min<Uint64>(rows, height - row);
            for (Uint64 col = 0; col < static_cast<Uint64>(width); col += columns) {
                const Uint64 bandColumns = std::min<Uint64>(columns, width - col);
                const Uint64 rowBytes = bandColumns * bpp;
                const Uint64 bandBytes = bandRows * rowBytes;
                const Uint64 offset = layout.Start + row * layout.RowStride + col * bpp;
                auto* output = direct ? static_cast<Uint8*>(pixels) + offset : nullptr;
                if (!direct) {
                    scratch.resize(bandBytes);
                    output = scratch.data();
                }
                {
                    const NeutralPackScope neutral;
                    Native::ReadPixels(OffsetReadOrigin(x, col), OffsetReadOrigin(y, row),
                                       static_cast<GLsizei>(bandColumns), static_cast<GLsizei>(bandRows), format, type,
                                       output);
                }
                if (MGPipeRecordLatched()) return;
                ApplyReadbackByteSwap(output, bandBytes, type, pack);
                if (!direct && !WritePacked(destination, {rowBytes, layout.RowStride, 0, offset}, bandRows, 1, output))
                    return;
            }
        }
    }

    void GetTextureImage(const SharedPtr<MG_State::GLState::ITextureObject>& texture, TextureUploadTarget uploadTarget,
                         GLint level, GLenum format, GLenum type, GLsizei bufSize, void* pixels) {
        if (!texture || texture->GetStorageType() != TextureStorageType::Mipmap) return;
        const auto& mipmap = static_cast<const MG_State::GLState::TextureObjectMipmap&>(*texture);
        const auto target = texture->GetTarget();
        const Bool wholeCube = target == TextureTarget::TextureCubeMap && uploadTarget == TextureUploadTarget::Unknown;
        const auto firstTarget = wholeCube ? TextureUploadTarget::CubeMapPositiveX : uploadTarget;
        const IntVec3 size = mipmap.GetMipmapTexelSize(firstTarget, level);
        if (size.x() <= 0 || size.y() <= 0 || size.z() <= 0) return;

        const auto pack = MG_State::pGLContext->GetPixelStoreParameters(false);
        const SizeT bpp = ReadbackBytesPerPixel(format, type);
        const Uint64 depth = wholeCube ? 6 : static_cast<Uint64>(size.z());
        const Bool imagePack = wholeCube || target == TextureTarget::Texture3D ||
                               target == TextureTarget::Texture2DArray || target == TextureTarget::TextureCubeMapArray;
        ReadbackLayout layout;
        ReadbackDestination destination(PackBuffer(), pixels);
        if (!CheckedReadbackLayout(size.x(), size.y(), depth, bpp, pack, imagePack, layout) ||
            (bufSize >= 0 && layout.End > static_cast<Uint64>(bufSize)) || !destination.Prepare(layout.End)) {
            RecordReadbackRangeError("GetTextureImage");
            return;
        }

        BeforeReadOnlyCommand();
        MGPipeTextureEmitterInstance().DrainTextureSubData(*MG_State::pGLContext);
        if (!destination.Begin(MGPipeVerb::GetTextureImage)) return;
        const auto handle = PublishedHandle(MGPipeKind::Texture, texture->GetLifetimeId());
        const GLenum glTarget =
            wholeCube ? GL_TEXTURE_CUBE_MAP : MG_Util::ConvertTextureUploadTargetToGLEnum(uploadTarget);
        Vector<Uint8> bytes;
        if (!Native::ReadTextureImageTight(handle, glTarget, level, size, format, type, bytes) ||
            bytes.size() != layout.Tight) {
            MGPipeRecordLatch(MGFatalFamily::ReplyError, "Texture readback failed to produce the requested level.");
            return;
        }
        ApplyReadbackByteSwap(bytes.data(), layout.Tight, type, pack);
        WritePacked(destination, layout, size.y(), depth, bytes.data());
    }

    void GetTexImage(GLenum target, GLint level, GLenum format, GLenum type, void* pixels) {
        GetTextureImage(BoundTexture(target), MG_Util::ConvertGLEnumToTextureUploadTarget(target), level, format, type,
                        -1, pixels);
    }
} // namespace BambooMGL_Backend::DirectGLES
