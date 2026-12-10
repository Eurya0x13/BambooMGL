// MobileGL - MobileGL/MG_Impl/Pipe/ClientFetchPlan.h
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header
#pragma once

#include <MG_Pipe/MGPipeTypes.h>
#include <MG_State/GLState/BufferState/BufferObject.h>
#include <algorithm>
#include <cstring>
#include <limits>

namespace MobileGL::MG_Pipe {

    struct MGPipeClientIndirect {
        Uint64 Offset = 0;
        Uint64 ParameterOffset = 0;
        Uint32 Stride = 0;
        Uint32 DrawCount = 0;
        Bool HasParameterBuffer = false;
    };

    // Borrow the application's draw argument arrays for the duration of the call.
    struct MGPipeClientDrawInputs {
        const GLint* Firsts = nullptr;
        const GLsizei* Counts = nullptr;
        const void* const* Indices = nullptr;
        const GLint* BaseVertices = nullptr;
        GLsizei DrawCount = 0;
        Uint32 InstanceCount = 1;
        Uint32 BaseInstance = 0;
        Uint8 IndexSize = 0;
        Bool ClientIndexPointers = false;
        Bool StageSingleIndexArray = false;
        Bool PrimitiveRestart = false;
        Uint32 RestartIndex = 0;
        const MGPipeClientIndirect* Indirect = nullptr;
        Bool WantVertices = false;
    };

    // Where a byte request is aimed. Both kinds are buffers a GL context names; they are
    // distinguished because the two roles resolve them from different places and a reader
    // that answered one for the other would size an upload off the wrong bytes.
    enum class MGPipeClientBufferKind : Uint8 {
        Element,         // the bound GL_ELEMENT_ARRAY_BUFFER, for the index stream
        IndirectCommand, // the bound GL_DRAW_INDIRECT_BUFFER, for the command block
        IndirectCount,   // the bound GL_PARAMETER_BUFFER, for an *IndirectCount form's count
    };

    // Reads `size` bytes at `offset` of the named buffer on the CPU. False when the bytes do
    // not exist on this side, which is a refusal rather than a guess.
    using MGPipeClientBufferReader = Bool (*)(void* user, MGPipeClientBufferKind kind, Uint64 offset, SizeT size,
                                              void* destination);

    struct MGPipeClientFetch {
        Uint64 Start = 0; // First vertex for arrays, byte offset for indexed draws.
        Uint32 Count = 0;
        Int32 BaseVertex = 0;
        Uint32 Instances = 1;
        Uint32 BaseInstance = 0;
        const void* Indices = nullptr;
    };

    // The reader for a buffer whose bytes this side owns - the wire client's staged shadow and
    // the monolith arm's frontend object are both read this way. Reconciles a pending GPU write
    // first, because a shader-written index or command block is exactly the case this plan
    // exists to handle.
    inline Bool MGPipeReadBufferShadow(const SharedPtr<MG_State::GLState::BufferObject>& buffer, Uint64 offset,
                                       SizeT size, void* destination) {
        if (!buffer || offset > buffer->GetSize() || size > buffer->GetSize() - offset) return false;
        if (!buffer->SyncGpuWrites()) return false;
        buffer->DownloadSubData(destination, static_cast<SizeT>(offset), size);
        return true;
    }

    class MGPipeClientFetchPlan {
    public:
        // False when the draw's fetched elements cannot be determined - an index or command
        // block this side cannot read, an index stream that leaves the client array, an index
        // that runs below the base vertex. A caller must then refuse the draw rather than
        // snapshot a guess: the elements it would leave out are the ones the draw reads.
        Bool Build(const MGPipeClientDrawInputs& inputs, MGPipeClientBufferReader reader, void* user) {
            m_inputs = inputs;
            m_fetches.clear();
            m_vertices.clear();
            if (inputs.Indirect && !ReadIndirectFetches(inputs, reader, user)) return false;
            if (!inputs.WantVertices) return true;
            return ReadVertices(inputs, reader, user);
        }

        // The vertex elements the draw fetches through a vertex-rate array, ascending and
        // unique. Only meaningful after a Build that wanted them.
        const Vector<Uint64>& Vertices() const { return m_vertices; }

        // The elements an attribute of `divisor` fetches: the vertex-rate set for divisor 0,
        // and one element per INSTANCE (baseInstance + instance / divisor) otherwise. Sorted
        // and unique, and `out` is left empty for a draw that fetches nothing.
        Bool Elements(Uint32 divisor, Vector<Uint64>& out) const {
            out.clear();
            if (divisor == 0) {
                // Vertex rate: every instance reads the same vertices, and the collection above
                // already deduplicated them across the draw's sub-ranges.
                out = m_vertices;
                return true;
            }
            for (SizeT draw = 0; draw < FetchCount(); ++draw) {
                const auto fetch = Fetch(draw);
                if (!fetch.Count || !fetch.Instances) continue;
                const Uint64 first = fetch.BaseInstance;
                const Uint64 last = first + (fetch.Instances - 1u) / divisor;
                for (Uint64 at = first; at <= last; ++at)
                    out.push_back(at);
            }
            std::sort(out.begin(), out.end());
            out.erase(std::unique(out.begin(), out.end()), out.end());
            return true;
        }

    private:
        SizeT FetchCount() const {
            return m_inputs.Indirect ? m_fetches.size() : static_cast<SizeT>(m_inputs.DrawCount);
        }

        MGPipeClientFetch Fetch(SizeT draw) const {
            if (m_inputs.Indirect) return m_fetches[draw];
            return {
                m_inputs.Firsts                ? static_cast<Uint64>(m_inputs.Firsts[draw])
                : m_inputs.ClientIndexPointers ? 0
                                               : reinterpret_cast<SizeT>(m_inputs.Indices[draw]),
                static_cast<Uint32>(m_inputs.Counts[draw]),
                m_inputs.BaseVertices ? m_inputs.BaseVertices[draw] : 0,
                m_inputs.InstanceCount,
                m_inputs.BaseInstance,
                m_inputs.ClientIndexPointers ? m_inputs.Indices[draw] : nullptr,
            };
        }

        Bool ReadIndirectFetches(const MGPipeClientDrawInputs& inputs, MGPipeClientBufferReader reader, void* user) {
            const MGPipeClientIndirect& indirect = *inputs.Indirect;
            Uint32 count = indirect.DrawCount;
            if (indirect.HasParameterBuffer) {
                Uint32 actual = 0;
                if (reader == nullptr || !reader(user, MGPipeClientBufferKind::IndirectCount, indirect.ParameterOffset,
                                                 sizeof(actual), &actual)) {
                    return false;
                }
                count = std::min(count, actual);
            }
            const Uint64 commandBytes = inputs.IndexSize ? 5 * sizeof(Uint32) : 4 * sizeof(Uint32);
            const Uint64 stride = indirect.Stride ? indirect.Stride : commandBytes;
            m_fetches.reserve(count);
            for (Uint32 i = 0; i < count; ++i) {
                const Uint64 displacement = static_cast<Uint64>(i) * stride;
                if (displacement > std::numeric_limits<Uint64>::max() - indirect.Offset) return false;
                Uint32 words[5]{};
                if (reader == nullptr || !reader(user, MGPipeClientBufferKind::IndirectCommand,
                                                 indirect.Offset + displacement, commandBytes, words)) {
                    return false;
                }
                Int32 bias = 0;
                if (inputs.IndexSize) std::memcpy(&bias, &words[3], sizeof(bias));
                const Uint64 start = inputs.IndexSize ? static_cast<Uint64>(words[2]) * inputs.IndexSize : words[2];
                m_fetches.push_back({start, words[0], bias, words[1], words[inputs.IndexSize ? 4 : 3]});
            }
            return true;
        }

        // The index stream's own answer. Arrays are contiguous by construction; an indexed
        // draw has to read the indices to learn which vertices it names, which is the whole
        // reason a GPU-written element buffer makes this a readback rather than arithmetic.
        Bool ReadVertices(const MGPipeClientDrawInputs& inputs, MGPipeClientBufferReader reader, void* user) {
            for (SizeT draw = 0; draw < FetchCount(); ++draw) {
                const auto fetch = Fetch(draw);
                if (!fetch.Count || !fetch.Instances) continue;
                if (!inputs.IndexSize) {
                    for (Uint64 n = 0; n < fetch.Count; ++n)
                        m_vertices.push_back(static_cast<Uint64>(fetch.Start) + n);
                    continue;
                }
                const Uint64 offset = fetch.Start;
                const Uint64 size = static_cast<Uint64>(fetch.Count) * inputs.IndexSize;
                if (size > std::numeric_limits<SizeT>::max()) return false;
                Vector<Uint8> indexBytes;
                const Uint8* data = nullptr;
                if (inputs.ClientIndexPointers) {
                    if (!fetch.Indices ||
                        size > std::numeric_limits<SizeT>::max() - reinterpret_cast<SizeT>(fetch.Indices))
                        return false;
                    data = static_cast<const Uint8*>(fetch.Indices);
                } else {
                    indexBytes.resize(static_cast<SizeT>(size));
                    if (reader == nullptr ||
                        !reader(user, MGPipeClientBufferKind::Element, offset, indexBytes.size(), indexBytes.data())) {
                        return false;
                    }
                    data = indexBytes.data();
                }
                for (Uint32 n = 0; n < fetch.Count; ++n) {
                    Uint32 index = 0;
                    std::memcpy(&index, data + static_cast<SizeT>(n) * inputs.IndexSize, inputs.IndexSize);
                    if (inputs.PrimitiveRestart && index == inputs.RestartIndex) continue;
                    const Int64 vertex = static_cast<Int64>(index) + fetch.BaseVertex;
                    if (vertex < 0) return false;
                    m_vertices.push_back(static_cast<Uint64>(vertex));
                }
            }
            // An array draw's single range arrives ascending already; sorting it again was most of
            // the client's time on a client-array draw.
            if (!std::is_sorted(m_vertices.begin(), m_vertices.end())) std::sort(m_vertices.begin(), m_vertices.end());
            m_vertices.erase(std::unique(m_vertices.begin(), m_vertices.end()), m_vertices.end());
            return true;
        }

        MGPipeClientDrawInputs m_inputs{};
        Vector<MGPipeClientFetch> m_fetches;
        Vector<Uint64> m_vertices;
    };
} // namespace MobileGL::MG_Pipe
