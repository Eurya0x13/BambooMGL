// MobileGL - MobileGL/MG_State/GLState/TextureState/TextureUnit.h
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once
#include <Includes.h>
#include <MG_State/GLState/SamplerState/SamplerObject.h>
#include "TextureObject.h"

namespace MobileGL::MG_State::GLState {
    class TextureState;

    class TextureUnit {
    public:
        TextureUnit();
        void AttachToState(TextureState* owner, Int unitIndex) {
            m_owner = owner;
            m_unitIndex = unitIndex;
        }
        BindingSlot<ITextureObject>& GetBindingSlot(TextureTarget target);
        const SharedPtr<SamplerObject>& GetSamplerObject() const;
        Array<BindingSlot<ITextureObject>, (int)TextureTarget::TextureTargetCount>& GetAllBindingSlots();
        void SetSamplerObject(const SharedPtr<SamplerObject>& sampler);

    private:
        Array<BindingSlot<ITextureObject>, (int)TextureTarget::TextureTargetCount> m_slots;
        SharedPtr<SamplerObject> m_sampler;
        TextureState* m_owner = nullptr;
        Int m_unitIndex = -1;
    };
} // namespace MobileGL::MG_State::GLState
