// MobileGL - MobileGL/MG_State/GLState/VertexArrayState/VertexArrayState.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "VertexArrayState.h"

namespace MobileGL::MG_State::GLState {
    namespace {
        // Shared "nothing bound" answer for GetBoundVertexArray/GetVertexArrayObject.
        // Function-local statics carry a guard check per access; this one is
        // constant-initialized and lives on the hot per-draw path.
        const SharedPtr<VertexArrayObject> kNullVertexArrayObject = nullptr;
    } // namespace

    VertexArrayState::VertexArrayState() : m_indexGenerator(1024, 1) {
        // Generate default VAO at index 0, which is not valid in core profile, but still remains for
        // compatibility reasons.
        m_indexGenerator.Insert(0);
        auto defaultVAO = MakeShared<VertexArrayObject>(0);
        m_vertexArrays.push_back(defaultVAO);
        m_boundVertexArrayRaw = defaultVAO.get();
        m_namedVertexArrays.push_back(nullptr);
    }

    const SharedPtr<VertexArrayObject>& VertexArrayState::GetVertexArrayObject(Uint index) {
        if (index >= m_vertexArrays.size()) {
            // FIXME: report a GL error here
            return kNullVertexArrayObject;
        }

        return m_vertexArrays[index];
    }

    void VertexArrayState::GenerateNames(Uint number, Vector<Uint>& arrays) {
        arrays.resize(number);
        m_indexGenerator.Generate(number, arrays.data());
    }

    void VertexArrayState::Bind(Uint index) {
        m_boundDetached.reset();
        m_boundVertexArrayRaw = index < m_vertexArrays.size() ? m_vertexArrays[index].get() : nullptr;
    }

    const SharedPtr<VertexArrayObject>& VertexArrayState::CreateVertexArrayObject(Uint index) {
        if (index >= m_vertexArrays.size()) {
            // power-of-2 reallocation
            m_vertexArrays.reserve(std::bit_ceil(index + 1));
            m_vertexArrays.resize(index + 1, nullptr);
            m_namedVertexArrays.resize(index + 1, nullptr);
        }
        auto& vao = m_vertexArrays[index];
        if (vao && vao.get() == m_boundVertexArrayRaw) {
            // Replacing the bound slot's live object: keep the OLD object alive and bound
            // (that is what the previous SharedPtr member provided) until the next Bind.
            // Unreachable through the GL entry points today - bind-time creation only fills
            // empty slots and generated names are never in use - but the invariant is
            // enforced here, not assumed.
            m_boundDetached = std::move(vao);
        }
        vao = MakeShared<VertexArrayObject>(index, m_indexGenerator.IsValid(index));
        m_namedVertexArrays[index] = vao->HasGeneratedName() ? vao.get() : nullptr;
        return vao;
    }

    void VertexArrayState::MarkVertexArrayForDeletion(Uint index) {
        if (m_indexGenerator.IsValid(index)) {
            if (m_boundVertexArrayRaw && m_boundVertexArrayRaw->GetExternalIndex() == index) {
                m_boundDetached.reset();
                if (index == 0) {
                    // Deleting slot 0 while it is bound (unreachable via the GL entry
                    // points, which filter name 0): the old SharedPtr member kept the
                    // object alive and bound across the slot null-out below; detach it
                    // to preserve that.
                    m_boundDetached = m_vertexArrays[0];
                }
                m_boundVertexArrayRaw = m_vertexArrays[0].get();
            }

            if (ValidateVertexArrayObject(index)) {
                m_namedVertexArrays[index] = nullptr;
                m_vertexArrays[index] = nullptr;
            }

            m_indexGenerator.Delete(index);
        }
        // FIXME: report GL error here?
    }

    Bool VertexArrayState::ValidateName(Uint index) const {
        return m_indexGenerator.IsValid(index);
    }

    Bool VertexArrayState::ValidateVertexArrayObject(Uint index) const {
        return index < m_vertexArrays.size() && m_vertexArrays[index] != nullptr;
    }

    const SharedPtr<VertexArrayObject>& VertexArrayState::GetBoundVertexArray() {
        // NOTE: like GetVertexArrayObject, the returned reference is a slot reference and
        // must not be held across CreateVertexArrayObject (vector growth) - existing
        // callers bind/create first and only then take the reference.
        if (m_boundDetached) [[unlikely]] {
            return m_boundDetached;
        }
        return m_boundVertexArrayRaw ? m_vertexArrays[m_boundVertexArrayRaw->GetExternalIndex()]
                                     : kNullVertexArrayObject;
    }
} // namespace MobileGL::MG_State::GLState
