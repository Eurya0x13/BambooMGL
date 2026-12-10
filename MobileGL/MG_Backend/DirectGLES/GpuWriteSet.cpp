// BambooMGL - MobileGL/MG_Backend/DirectGLES/GpuWriteSet.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "GpuWriteSet.h"

#include <MG_State/GLState/BufferState/BufferObject.h>
#include <MG_State/GLState/Core.h>
#include <MG_State/GLState/TextureState/TextureObjectBuffer.h>
#include <MG_State/GLState/TextureState/TextureState.h>

namespace BambooMGL_Backend::DirectGLES {
    using namespace MobileGL;

    using MG_State::GLState::BufferObject;
    using MG_State::GLState::ImageTextureBinding;
    using MobileGL::BufferTarget;

    namespace {
        void MarkBuffer(const SharedPtr<BufferObject>& buffer) {
            if (buffer) buffer->MarkGpuWritten();
        }

        // Per-row tallies. Diagnostics, and the only thing a unit case can assert on: an
        // over-approximating set has no observable difference when a row fires too OFTEN, so
        // "did this row fire at all, for this buffer" has to be readable directly.

        // The transform-feedback rows, shared by the draw walk (row 3) and by
        // glEndTransformFeedback (row 5). Both mark the SAME set - the capture targets of the
        // capture program - and the split exists only so the two can be counted apart.
        void MarkTransformFeedbackTargets(MG_State::GLState::GLContext* context) {
            if (!context) return;
            if (!context->IsTransformFeedbackActive()) return;
            const auto& program = context->GetTransformFeedbackProgram();
            if (program == nullptr) return;
            const SizeT declared = program->GetTransformFeedbackBufferCount();
            const SizeT count = declared < MG_State::GLState::GLContext::MAX_TRANSFORM_FEEDBACK_BUFFERS
                                    ? declared
                                    : static_cast<SizeT>(MG_State::GLState::GLContext::MAX_TRANSFORM_FEEDBACK_BUFFERS);
            for (SizeT i = 0; i < count; ++i) {
                const auto& point =
                    context->GetBufferBindingPoint(BufferTarget::TransformFeedback, static_cast<Uint>(i));
                MarkBuffer(point.GetBoundObject());
            }
        }

        void MarkShaderStorageBindings(MG_State::GLState::GLContext* context) {
            if (!context) return;
            // The TOUCHED count, exactly as the backend twin uses it
            // (SyncBufferBindingPointsByRecord, DirectGLESBuffers.cpp): the binding-point array is 84 entries wide and
            // walking all of them on every draw is what the high-water mark exists to avoid.
            const SizeT points = context->GetTouchedBufferBindingPointCount(BufferTarget::ShaderStorage);
            for (SizeT i = 0; i < points; ++i) {
                const auto& point = context->GetBufferBindingPoint(BufferTarget::ShaderStorage, static_cast<Uint>(i));
                MarkBuffer(point.GetBoundObject());
            }
        }

        void MarkAtomicCounterBindings(MG_State::GLState::GLContext* context) {
            if (!context) return;
            // WIDER THAN ITS BACKEND TWIN, ON PURPOSE AND IN THE SAFE DIRECTION.
            // SyncAtomicCounterBuffers (DirectGLESBuffers.cpp) walks the GL bindings the
            // TRANSPILED program declared, which is a subset of what is bound; the client has
            // the bindings but not that per-program list at this point, so it marks every
            // touched atomic-counter point. Over-approximating costs a readback the narrowing
            // channel then removes. Under-approximating reads a stale counter and says
            // nothing, which is the failure every atomic-counter conformance case is.
            const SizeT points = context->GetTouchedBufferBindingPointCount(BufferTarget::AtomicCounter);
            for (SizeT i = 0; i < points; ++i) {
                const auto& point = context->GetBufferBindingPoint(BufferTarget::AtomicCounter, static_cast<Uint>(i));
                MarkBuffer(point.GetBoundObject());
            }
        }

        void MarkWritableImageBufferTextures(MG_State::GLState::GLContext* context) {
            if (!context) return;
            // The client has no bitset of writable image-buffer units, so it sweeps them, bounded
            // by the context's image-unit high-water mark rather than a backend limit, which a
            // stale or absent backend object could shorten. glBindImageTexture sets the mark and
            // it only grows (unbinding leaves it), so it never excludes a bound unit; -1 means no
            // image unit was ever bound and the walk is one compare.
            const Int highest = context->GetMaxTouchedImageUnit();
            for (Int unit = 0; unit <= highest && unit < MG_State::GLState::TextureState::MAX_TEXTURE_IMAGE_UNITS;
                 ++unit) {
                const auto& binding = context->GetImageTextureBinding(unit);
                if (!binding.Texture || binding.Access == GL_READ_ONLY ||
                    binding.Texture->GetStorageType() != TextureStorageType::Buffer)
                    continue;
                auto* textureBuffer = static_cast<MG_State::GLState::TextureObjectBuffer*>(binding.Texture.get());
                MarkBuffer(textureBuffer->GetBufferBindingSlot().GetBoundObject());
            }
        }
    } // namespace

    void MarkGpuWritesForDraw() {
        auto* context = MG_State::pGLContext.get();
        MarkShaderStorageBindings(context);
        MarkAtomicCounterBindings(context);
        MarkWritableImageBufferTextures(context);
        MarkTransformFeedbackTargets(context);
    }

    void MarkGpuWritesForDispatch() {
        auto* context = MG_State::pGLContext.get();
        MarkShaderStorageBindings(context);
        MarkAtomicCounterBindings(context);
        MarkWritableImageBufferTextures(context);
    }

    void MarkEndTransformFeedbackCaptureTargets() {
        MarkTransformFeedbackTargets(MG_State::pGLContext.get());
    }
} // namespace BambooMGL_Backend::DirectGLES
