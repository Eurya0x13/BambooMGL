// BambooMGL - MobileGL/MG_IntegrationTest/Harness/NativeTexturePeek.h
// Copyright (c) 2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header
//
#pragma once

namespace MGITest {
    struct EsprytAppliedTextureParamsPeek {
        // The driver name Espryt minted for this texture, for the caller's message.
        unsigned BackendTextureId;
        int Swizzle[4];
        int DepthStencilMode;
        // False when the driver rejected the depth/stencil query - a non-depth texture, or an ES
        // level without GL_DEPTH_STENCIL_TEXTURE_MODE. The swizzle half is still valid.
        bool DepthStencilModeIsReadable;
    };

    bool PeekEsprytAppliedTextureParams(unsigned glTextureName, unsigned glTarget, EsprytAppliedTextureParamsPeek* out);
}
