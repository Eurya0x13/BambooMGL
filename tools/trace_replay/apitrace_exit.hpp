// MobileGL - tools/trace_replay/apitrace_exit.hpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once

#ifdef exit
#pragma push_macro("exit")
#undef exit
#define MOBILEGL_TRACE_RESTORE_EXIT_MACRO
#endif

#include <cstdlib>
#include <stdlib.h>

#ifdef MOBILEGL_TRACE_RESTORE_EXIT_MACRO
#pragma pop_macro("exit")
#undef MOBILEGL_TRACE_RESTORE_EXIT_MACRO
#endif

struct MobileGLRetraceExit {
    int status;
};

extern "C" [[noreturn]] void mobilegl_apitrace_exit(int status);
