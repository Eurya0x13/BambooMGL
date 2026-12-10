// MobileGL - MobileGL/MG_IntegrationTest/Scenarios/MipmapShapeScenario.cpp
// Copyright (c) 2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include <array>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

#include "../Harness/HeadlessGL.h"
#include "../Harness/ScenarioFixture.h"

#ifdef GLAPI
#undef GLAPI
#endif
#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <GL/glext.h>

namespace MGITest {
    namespace {

        using Texel = std::array<int, 4>;

        using MipmapShapeScenario = ScenarioTest;

        // A 3D RGBA8 chain, 8x8x8 with its full storage, whose level-0 slices come in PAIRS of one
        // color: level 1's slice k is then pair k's color exactly, and every level below is the
        // average of two slices of the level above. A blit that loses the z axis (one slice only,
        // or slices read as array layers of a 2D image) cannot produce those numbers.
        TEST_F(MipmapShapeScenario, VolumeChainIsGeneratedAlongItsDepth) {
            if (!Ready() || IsSkipped()) return;
            constexpr int kSide = 8, kLevels = 4;
            const std::array<Texel, 4> pairs = {Texel{200, 40, 80, 255}, Texel{40, 200, 120, 255},
                                                Texel{100, 100, 240, 255}, Texel{240, 160, 0, 255}};
            GLuint volume = 0;
            glGenTextures(1, &volume);
            glBindTexture(GL_TEXTURE_3D, volume);
            glTexStorage3D(GL_TEXTURE_3D, kLevels, GL_RGBA8, kSide, kSide, kSide);
            std::vector<GLubyte> level0(static_cast<size_t>(kSide * kSide * kSide * 4));
            for (int z = 0; z < kSide; ++z) {
                const Texel& texel = pairs[static_cast<size_t>(z / 2)];
                for (int at = 0; at < kSide * kSide; ++at) {
                    for (int c = 0; c < 4; ++c)
                        level0[static_cast<size_t>((z * kSide * kSide + at) * 4 + c)] = static_cast<GLubyte>(texel[c]);
                }
            }
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, 0, kSide, kSide, kSide, GL_RGBA, GL_UNSIGNED_BYTE, level0.data());
            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
            ASSERT_EQ(FirstGLError(), GLenum(GL_NO_ERROR)) << "3D texture setup";
            glGenerateMipmap(GL_TEXTURE_3D);
            ASSERT_EQ(FirstGLError(), GLenum(GL_NO_ERROR)) << "glGenerateMipmap(GL_TEXTURE_3D)";

            const auto average = [](const Texel& a, const Texel& b) {
                return Texel{(a[0] + b[0]) / 2, (a[1] + b[1]) / 2, (a[2] + b[2]) / 2, (a[3] + b[3]) / 2};
            };
            // expected[level][slice]
            std::vector<std::vector<Texel>> expected(kLevels);
            expected[1].assign(pairs.begin(), pairs.end());
            expected[2] = {average(pairs[0], pairs[1]), average(pairs[2], pairs[3])};
            expected[3] = {average(expected[2][0], expected[2][1])};
            glPixelStorei(GL_PACK_ALIGNMENT, 4);
            for (int level = 1; level < kLevels; ++level) {
                const int side = kSide >> level;
                GLint width = 0, height = 0, depth = 0;
                glGetTexLevelParameteriv(GL_TEXTURE_3D, level, GL_TEXTURE_WIDTH, &width);
                glGetTexLevelParameteriv(GL_TEXTURE_3D, level, GL_TEXTURE_HEIGHT, &height);
                glGetTexLevelParameteriv(GL_TEXTURE_3D, level, GL_TEXTURE_DEPTH, &depth);
                EXPECT_EQ(width, side) << "level " << level;
                EXPECT_EQ(height, side) << "level " << level;
                EXPECT_EQ(depth, side) << "level " << level;
                std::vector<GLubyte> pixels(static_cast<size_t>(side * side * side * 4), 0x5a);
                glGetTexImage(GL_TEXTURE_3D, level, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                ASSERT_EQ(FirstGLError(), GLenum(GL_NO_ERROR)) << "readback of level " << level;
                for (int z = 0; z < side; ++z) {
                    const Texel& want = expected[static_cast<size_t>(level)][static_cast<size_t>(z)];
                    size_t wrong = 0;
                    Texel first{};
                    for (int at = 0; at < side * side; ++at) {
                        const size_t base = static_cast<size_t>((z * side * side + at) * 4);
                        bool ok = true;
                        for (int c = 0; c < 4; ++c) {
                            const int got = pixels[base + static_cast<size_t>(c)];
                            if (got < want[c] - 2 || got > want[c] + 2) ok = false;
                        }
                        if (!ok && wrong++ == 0) {
                            for (int c = 0; c < 4; ++c)
                                first[c] = pixels[base + static_cast<size_t>(c)];
                        }
                    }
                    EXPECT_EQ(wrong, 0u) << "level " << level << " slice " << z << ": expected (" << want[0] << ","
                                         << want[1] << "," << want[2] << "," << want[3] << "), first wrong texel ("
                                         << first[0] << "," << first[1] << "," << first[2] << "," << first[3] << ")";
                }
            }
            glBindTexture(GL_TEXTURE_3D, 0);
            glDeleteTextures(1, &volume);
        }

        // A 1D DEPTH chain with the native blit forced off: no mip arm renders a 1D image, so the
        // wire arm declines by name (MipmapShaderFormatOrShape) before growing the chain. Pinned:
        // no GL error, the session answering (two readback round trips), level 0 as uploaded, level
        // 1 still the application's own sentinel - and, where the server is this process, exactly
        // one MipmapShaderFormatOrShape decline counted.


    } // namespace
} // namespace MGITest
