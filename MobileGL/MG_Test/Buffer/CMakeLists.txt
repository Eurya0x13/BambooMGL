# MobileGL - MobileGL/MG_Test/Buffer/CMakeLists.txt
# Copyright (c) 2025-2026 MobileGL-Dev
# Copyright (c) 2026 Eurya0x13
# Licensed under the GNU Lesser General Public License v3.0:
#   https://www.gnu.org/licenses/gpl-3.0.txt
#   https://www.gnu.org/licenses/lgpl-3.0.txt
# SPDX-License-Identifier: LGPL-3.0-only
# End of Source File Header

cmake_minimum_required(VERSION 3.14)

add_executable(
        BufferTest
        BufferTest.cpp
        BufferShadowPoolTest.cpp
        DeferredShadowTest.cpp
)

target_include_directories(BufferTest PRIVATE
        ${MGL_ROOT}/include
        ${MGL_ROOT}/MobileGL
        ${MGL_ROOT}/3rdparty/xxHash
        ${MGL_ROOT}/3rdparty/SPIRV-Reflect
)

target_link_libraries(
        BufferTest PRIVATE
        MobileGLTestMain
        ${LINK_LIBRARIES}
)

if (MSVC)
        target_compile_options(BufferTest PRIVATE /Zc:preprocessor)
endif()

gtest_discover_tests(BufferTest DISCOVERY_TIMEOUT 30 PROPERTIES LABELS unit)
