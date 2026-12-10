// BambooMGL - MobileGL/MG_Backend/DirectGLES/OwnedDrawInputs.h
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header
//
// Client memory becomes ordinary owned buffer resources before a draw.
#pragma once

#include "ClientFetchPlan.h"
#include <MG_State/GLState/Core.h>
#include <MG_State/GLState/BufferState/BufferObject.h>
#include <algorithm>
#include <cstring>
#include <limits>

namespace BambooMGL_Backend::DirectGLES {
    using namespace MobileGL;

    // These private buffers have no GL name or frontend binding. Their normal
    // resource records own the bytes on the server, and normal resource retirement
    // keeps an already submitted draw alive after this client-side scope ends.
    // Restore the application's wire bindings before destroying the private handles.
    class OwnedDrawInputs {
    public:
        using Buffer = MG_State::GLState::BufferObject;
        using Context = MG_State::GLState::GLContext;

        explicit OwnedDrawInputs(Context& context) : m_context(context) {}
        const Array<Buffer*, MG_State::GLState::VertexArrayObject::MAX_VERTEX_ATTRIBS>& VertexBuffers() const {
            return m_vertexSources;
        }
        Buffer* IndexBuffer() const { return m_indexBuffer.get(); }

        ~OwnedDrawInputs() {
            // The bindings no longer name them: the buffers go back to the share group for the
            // next client-array draw. Their next respecify orphans the store this draw reads.
            auto& group = *m_context.GetShareGroup();
            for (auto& buffer : m_vertexBuffers)
                if (buffer) group.ReturnClientArrayBuffer(std::move(buffer));
            if (m_indexBuffer) group.ReturnClientArrayBuffer(std::move(m_indexBuffer));
        }

        Bool Prepare(ClientDrawInputs inputs, Bool hasClientVertices, const void* clientIndices,
                     Uint64 clientIndexBytes) {
            const auto& vao = m_context.GetBoundVertexArray();
            if (!vao) return !hasClientVertices && clientIndexBytes == 0;

            // Single indexed draws stage application indices in an owned element buffer.
            // MultiDraw passes the original pointers to its GLES index upload path.
            if (clientIndexBytes != 0) {
                if (!clientIndices || clientIndexBytes > std::numeric_limits<Uint32>::max()) return false;
                m_indexBuffer = MakeOwnedBuffer(m_context, clientIndices, static_cast<SizeT>(clientIndexBytes));
            }

            if (!hasClientVertices) return true;
            const auto& attributes = vao->GetAllAttributes();
            Bool needsVertexIndices = false;
            for (const auto& attribute : attributes)
                needsVertexIndices |= attribute.Enabled && !attribute.Buffer && attribute.Divisor == 0;

            // The element, command and parameter buffers are read through one reader for
            // WHICH elements this draw fetches, and that question lives in
            // ClientFetchPlan.h - the monolith arm asks the same one of the same bytes.
            const SharedPtr<Buffer> elementBuffer = vao->GetIndexBufferBindingSlot().GetBoundObject();
            const SharedPtr<Buffer> commandBuffer =
                m_context.GetBufferBindingSlot(BufferTarget::DrawIndirect).GetBoundObject();
            const SharedPtr<Buffer> parameterBuffer =
                m_context.GetBufferBindingSlot(BufferTarget::Parameter).GetBoundObject();
            ByteSources sources{&elementBuffer, &commandBuffer, &parameterBuffer};

            const Bool fixedRestart = m_context.IsCapabilityEnabled(CapabilityInput::PrimitiveRestartFixedIndex);
            inputs.PrimitiveRestart = fixedRestart || m_context.IsCapabilityEnabled(CapabilityInput::PrimitiveRestart);
            inputs.RestartIndex = fixedRestart ? (inputs.IndexSize == 1   ? 0xffu
                                                  : inputs.IndexSize == 2 ? 0xffffu
                                                                          : 0xffffffffu)
                                               : m_context.GetPrimitiveRestartIndex();
            inputs.WantVertices = needsVertexIndices;
            if (!m_plan.Build(inputs, &ReadBytes, &sources)) return false;

            Vector<Uint64> referenced;
            for (SizeT location = 0; location < attributes.size(); ++location) {
                const auto& attribute = attributes[location];
                if (!attribute.Enabled || attribute.Buffer) continue;
                const SizeT elementBytes = AttributeBytes(attribute);
                if (!elementBytes || attribute.Stride < 0) return false;
                if (!m_plan.Elements(static_cast<Uint32>(attribute.Divisor), referenced)) return false;
                const Uint64 stride = static_cast<Uint32>(attribute.Stride);
                const Uint64 last = referenced.empty() ? 0 : referenced.back();
                if (stride != 0 && last > (std::numeric_limits<Uint32>::max() - elementBytes) / stride) return false;
                const SizeT byteCount = static_cast<SizeT>(last * stride + elementBytes);
                Vector<Uint8> bytes(byteCount, 0);
                if (!referenced.empty()) {
                    if (attribute.Offset == 0 || byteCount > std::numeric_limits<SizeT>::max() - attribute.Offset)
                        return false;
                    const auto* source = reinterpret_cast<const Uint8*>(attribute.Offset);
                    const Uint64 first = referenced.front();
                    if (stride == 0) {
                        std::memcpy(bytes.data(), source, elementBytes);
                    } else if (last - first + 1 == referenced.size()) {
                        // Contiguous elements (every array draw, most indexed ones): the vertex
                        // records from the first fetched one to the end of the last, in one copy.
                        const SizeT begin = static_cast<SizeT>(first * stride);
                        std::memcpy(bytes.data() + begin, source + begin, byteCount - begin);
                    } else {
                        // Only dereference fetched elements: sparse indices and first>0
                        // do not grant permission to read intervening application memory.
                        for (const Uint64 vertex : referenced) {
                            const SizeT offset = static_cast<SizeT>(vertex * stride);
                            std::memcpy(bytes.data() + offset, source + offset, elementBytes);
                        }
                    }
                }
                m_vertexBuffers[location] = MakeOwnedBuffer(m_context, bytes.data(), bytes.size());
                m_vertexSources[location] = m_vertexBuffers[location].get();
            }
            return true;
        }

    private:
        // The three buffers one draw can fetch bytes out of, and the reader that resolves
        // them. `user` is a ByteSources owned by the caller's scope, so nothing here outlives
        // the Prepare that built it.
        struct ByteSources {
            const SharedPtr<Buffer>* Elements = nullptr;
            const SharedPtr<Buffer>* Commands = nullptr;
            const SharedPtr<Buffer>* Parameters = nullptr;
        };

        static Bool ReadBytes(void* user, ClientBufferKind kind, Uint64 offset, SizeT size, void* destination) {
            const auto& sources = *static_cast<const ByteSources*>(user);
            switch (kind) {
            case ClientBufferKind::Element:
                return ReadBufferShadow(*sources.Elements, offset, size, destination);
            case ClientBufferKind::IndirectCommand:
                return ReadBufferShadow(*sources.Commands, offset, size, destination);
            case ClientBufferKind::IndirectCount:
                return ReadBufferShadow(*sources.Parameters, offset, size, destination);
            }
            return false;
        }

        static SizeT AttributeBytes(const MG_State::GLState::VertexAttribute& attribute) {
            if (attribute.IsBgra || attribute.Type == DataType::Int2101010Rev ||
                attribute.Type == DataType::Uint2101010Rev)
                return 4;
            SizeT component = 0;
            switch (attribute.Type) {
            case DataType::Int8:
            case DataType::Uint8:
                component = 1;
                break;
            case DataType::Int16:
            case DataType::Uint16:
            case DataType::Float16:
                component = 2;
                break;
            case DataType::Int32:
            case DataType::Uint32:
            case DataType::Float32:
            case DataType::Fixed32:
                component = 4;
                break;
            case DataType::Float64:
                component = 8;
                break;
            default:
                return 0;
            }
            return attribute.Size > 0 && attribute.Size <= 4 ? component * attribute.Size : 0;
        }

        static UniquePtr<Buffer> MakeOwnedBuffer(Context& context, const void* bytes, SizeT size) {
            // A kept buffer is already a published resource: respecifying it is fire-and-forget,
            // where a new one costs a blocking create (and a destroy after the draw).
            auto buffer = context.GetShareGroup()->TakeClientArrayBuffer();
            if (!buffer) buffer = MakeUnique<Buffer>(0);
            buffer->SetUsage(BufferUsage::StreamDraw);
            buffer->Respecify(size, bytes);
            return buffer;
        }

        Context& m_context;
        ClientFetchPlan m_plan;
        Array<UniquePtr<Buffer>, MG_State::GLState::VertexArrayObject::MAX_VERTEX_ATTRIBS> m_vertexBuffers{};
        UniquePtr<Buffer> m_indexBuffer;
        Array<Buffer*, MG_State::GLState::VertexArrayObject::MAX_VERTEX_ATTRIBS> m_vertexSources{};
    };
} // namespace BambooMGL_Backend::DirectGLES
