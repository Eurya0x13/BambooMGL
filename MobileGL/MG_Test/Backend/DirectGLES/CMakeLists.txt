# MobileGL - MobileGL/MG_Test/Backend/DirectGLES/CMakeLists.txt
# Copyright (c) 2025-2026 MobileGL-Dev
# Copyright (c) 2026 Eurya0x13
# Licensed under the GNU Lesser General Public License v3.0:
#   https://www.gnu.org/licenses/gpl-3.0.txt
#   https://www.gnu.org/licenses/lgpl-3.0.txt
# SPDX-License-Identifier: LGPL-3.0-only
# End of Source File Header

cmake_minimum_required(VERSION 3.14)

add_executable(
        EsslShaderPassTest
        EsslShaderPassTest.cpp
)

target_include_directories(EsslShaderPassTest PRIVATE
        ${MGL_ROOT}/include
        ${MGL_ROOT}/MobileGL
)

target_link_libraries(
        EsslShaderPassTest PRIVATE
        MobileGLTestMain
        ${LINK_LIBRARIES}
)

add_executable(
        BaseInstanceInjectionTest
        BaseInstanceInjectionTest.cpp
)

target_include_directories(BaseInstanceInjectionTest PRIVATE
        ${MGL_ROOT}/include
        ${MGL_ROOT}/MobileGL
)

target_link_libraries(
        BaseInstanceInjectionTest PRIVATE
        MobileGLTestMain
        ${LINK_LIBRARIES}
)

add_executable(
        ViewportIndexRoutingTest
        ViewportIndexRoutingTest.cpp
)

target_include_directories(ViewportIndexRoutingTest PRIVATE
        ${MGL_ROOT}/include
        ${MGL_ROOT}/MobileGL
)

target_link_libraries(
        ViewportIndexRoutingTest PRIVATE
        MobileGLTestMain
        ${LINK_LIBRARIES}
)

include(GoogleTest)
add_executable(CapabilityLimitsTest CapabilityLimitsTest.cpp)
target_include_directories(CapabilityLimitsTest PRIVATE ${MGL_ROOT}/include ${MGL_ROOT}/MobileGL)
target_link_libraries(CapabilityLimitsTest PRIVATE MobileGLTestMain ${LINK_LIBRARIES})
gtest_discover_tests(CapabilityLimitsTest DISCOVERY_TIMEOUT 30 PROPERTIES LABELS unit)

# The record of texture storage sampled in the current offscreen draw batch.
add_executable(DrawTextureReadsTest DrawTextureReadsTest.cpp)
target_include_directories(DrawTextureReadsTest PRIVATE ${MGL_ROOT}/include ${MGL_ROOT}/MobileGL)
target_link_libraries(DrawTextureReadsTest PRIVATE MobileGLTestMain ${LINK_LIBRARIES})
gtest_discover_tests(DrawTextureReadsTest DISCOVERY_TIMEOUT 30 PROPERTIES LABELS unit)

# Per-draw texture and unit-sampler binding memos.
add_executable(DrawTextureBindingCacheTest DrawTextureBindingCacheTest.cpp)
target_include_directories(DrawTextureBindingCacheTest PRIVATE ${MGL_ROOT}/include ${MGL_ROOT}/MobileGL)
target_link_libraries(DrawTextureBindingCacheTest PRIVATE MobileGLTestMain ${LINK_LIBRARIES})
gtest_discover_tests(DrawTextureBindingCacheTest DISCOVERY_TIMEOUT 30 PROPERTIES LABELS unit)

# Framebuffer invalidation translation and forwarding.
add_executable(FramebufferInvalidateTest FramebufferInvalidateTest.cpp)
target_include_directories(FramebufferInvalidateTest PRIVATE ${MGL_ROOT}/include ${MGL_ROOT}/MobileGL)
target_link_libraries(FramebufferInvalidateTest PRIVATE MobileGLTestMain ${LINK_LIBRARIES})
gtest_discover_tests(FramebufferInvalidateTest DISCOVERY_TIMEOUT 30 PROPERTIES LABELS unit)

# Persistent DirectGLES program binary cache.
add_executable(ProgramBinaryCacheTest ProgramBinaryCacheTest.cpp)
target_include_directories(ProgramBinaryCacheTest PRIVATE ${MGL_ROOT}/include ${MGL_ROOT}/MobileGL)
target_link_libraries(ProgramBinaryCacheTest PRIVATE MobileGLTestMain ${LINK_LIBRARIES})
gtest_discover_tests(ProgramBinaryCacheTest DISCOVERY_TIMEOUT 30 PROPERTIES LABELS unit)

# DirectGLES's narrow integer attributes: the per-draw plan, and an armed vertex stage's ESSL.
add_executable(IntegerAttributePlanTest IntegerAttributePlanTest.cpp)
target_include_directories(IntegerAttributePlanTest PRIVATE ${MGL_ROOT}/include ${MGL_ROOT}/MobileGL)
target_link_libraries(IntegerAttributePlanTest PRIVATE MobileGLTestMain ${LINK_LIBRARIES})
gtest_discover_tests(IntegerAttributePlanTest DISCOVERY_TIMEOUT 30 PROPERTIES LABELS unit)

add_executable(NarrowIntegerEsslTest NarrowIntegerEsslTest.cpp)
target_include_directories(NarrowIntegerEsslTest PRIVATE ${MGL_ROOT}/include ${MGL_ROOT}/MobileGL)
target_link_libraries(NarrowIntegerEsslTest PRIVATE MobileGLTestMain glslang-default-resource-limits ${LINK_LIBRARIES})
gtest_discover_tests(NarrowIntegerEsslTest DISCOVERY_TIMEOUT 30 PROPERTIES LABELS unit)
gtest_discover_tests(EsslShaderPassTest DISCOVERY_TIMEOUT 30 PROPERTIES LABELS unit)
gtest_discover_tests(BaseInstanceInjectionTest DISCOVERY_TIMEOUT 30 PROPERTIES LABELS unit)
gtest_discover_tests(ViewportIndexRoutingTest DISCOVERY_TIMEOUT 30 PROPERTIES LABELS unit)

# GL_OVR_multiview's ESSL: num_views through glslang, the capability strip and the text pass.
add_executable(MultiviewEsslTest MultiviewEsslTest.cpp)
target_include_directories(MultiviewEsslTest PRIVATE ${MGL_ROOT}/include ${MGL_ROOT}/MobileGL)
target_link_libraries(MultiviewEsslTest PRIVATE MobileGLTestMain glslang-default-resource-limits ${LINK_LIBRARIES})
gtest_discover_tests(MultiviewEsslTest DISCOVERY_TIMEOUT 30 PROPERTIES LABELS unit)
