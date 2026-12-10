// BambooMGL - MobileGL/MG_Backend/DirectGLES/GpuWriteSet.h
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once

namespace BambooMGL_Backend::DirectGLES {
    void MarkGpuWritesForDraw();
    void MarkGpuWritesForDispatch();
    void MarkEndTransformFeedbackCaptureTargets();
} // namespace BambooMGL_Backend::DirectGLES
