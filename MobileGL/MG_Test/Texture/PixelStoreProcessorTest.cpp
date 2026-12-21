// MobileGL - MobileGL/MG_Test/Texture/PixelStoreProcessorTest.cpp
// Copyright (c) 2026 eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include <gtest/gtest.h>
#include <MG_Util/Texture/PixelStoreProcessor.h>

using namespace MobileGL;

TEST(PixelStoreProcessorTest, UnpackContiguousPixelsHonorsInitialSkipsAndLayerGaps) {
    Uint8 bytes[80];
    for (SizeT i = 0; i < sizeof(bytes); ++i)
        bytes[i] = static_cast<Uint8>(i);
    PixelStoreParameters params;
    params.SkipImages = 1;
    params.SkipRows = 1;
    params.SkipPixels = 1;
    for (const Int imageHeight : {2, 3}) {
        params.ImageHeight = imageHeight;
        SizeT size = 0;
        auto* result = static_cast<Uint8*>(MG_Util::PixelStoreProcessor::ProcessTexturePixelsDataUnpack(
            bytes, params, TextureInternalFormat::RGBA8, TextureInputFormat::RGBA, TexturePixelDataType::UnsignedByte,
            IntVec3(2, 2, 2), false, size));
        ASSERT_NE(result, nullptr);
        ASSERT_EQ(size, 32u);
        for (Int i = 0; i < 32; ++i) {
            EXPECT_EQ(result[i], bytes[12 + (1 + i / 16) * imageHeight * 8 + i % 16]);
        }
        free(result);
    }
}

TEST(PixelStoreProcessorTest, UnpackByteRowsPermutesBgraAndExpandsRgbAcrossPaddedRows) {
    constexpr Int width = 257;
    for (const auto format : {TextureInputFormat::BGRA, TextureInputFormat::RGB}) {
        const Bool bgra = format == TextureInputFormat::BGRA;
        const Int channels = bgra ? 4 : 3;
        const Int stride = (width * channels + 7) & ~7;
        Vector<Uint8> input(2 * stride);
        for (SizeT i = 0; i < input.size(); ++i)
            input[i] = static_cast<Uint8>(i);
        PixelStoreParameters params;
        params.Alignment = 8;
        SizeT size = 0;
        auto* result = static_cast<Uint8*>(MG_Util::PixelStoreProcessor::ProcessTexturePixelsDataUnpack(
            input.data(), params, TextureInternalFormat::RGBA8, format, TexturePixelDataType::UnsignedByte,
            IntVec3(width, 2, 1), false, size));
        ASSERT_NE(result, nullptr);
        ASSERT_EQ(size, width * 8u);
        for (Int i = 0; i < width * 2; ++i) {
            const auto* src = input.data() + (i / width) * stride + (i % width) * channels;
            EXPECT_EQ(result[i * 4], src[bgra ? 2 : 0]);
            EXPECT_EQ(result[i * 4 + 1], src[1]);
            EXPECT_EQ(result[i * 4 + 2], src[bgra ? 0 : 2]);
            EXPECT_EQ(result[i * 4 + 3], bgra ? src[3] : 255);
        }
        free(result);
    }
}

TEST(PixelStoreProcessorTest, DecodeRgba8PreservesEveryNormalizedByteAndReusedOutput) {
    Uint8 input[4 * 65];
    for (SizeT i = 0; i < sizeof(input); ++i)
        input[i] = static_cast<Uint8>(i);
    Vector<Uint8> wide(4096, 0xFF);
    Bool integer = true;
    Bool isSigned = true;
    for (const SizeT count : {65u, 1u, 0u}) {
        ASSERT_TRUE(MG_Util::PixelStoreProcessor::DecodeShadowDataToWideRGBA(TextureInternalFormat::RGBA8, input, count,
                                                                             wide, integer, isSigned));
        EXPECT_FALSE(integer);
        EXPECT_FALSE(isSigned);
        ASSERT_EQ(wide.size(), count * 16);
        for (SizeT i = 0; i < count * 4; ++i) {
            Float value;
            Memcpy(&value, wide.data() + i * sizeof(Float), sizeof(Float));
            EXPECT_EQ(value, static_cast<Float>(input[i]) / 255.0f);
        }
    }
}

TEST(PixelStoreProcessorTest, PackTightLayersCopiesBeforeApplyingByteAndChannelOrder) {
    Uint8 bytes[48];
    for (SizeT i = 0; i < sizeof(bytes); ++i)
        bytes[i] = static_cast<Uint8>(i);
    for (const Bool swap : {false, true}) {
        for (const auto format : {TextureInputFormat::RGBA, TextureInputFormat::BGRA}) {
            for (const auto type : {TexturePixelDataType::UnsignedByte, TexturePixelDataType::UnsignedInt8888}) {
                PixelStoreParameters params;
                params.SwapBytes = swap;
                SizeT size = 0;
                auto* result = static_cast<Uint8*>(MG_Util::PixelStoreProcessor::ProcessTexturePixelsDataPack(
                    bytes, params, TextureInternalFormat::RGBA, TexturePixelDataType::UnsignedByte, format, type,
                    IntVec3(3, 2, 2), false, size));
                ASSERT_NE(result, nullptr);
                ASSERT_EQ(size, sizeof(bytes));
                for (SizeT i = 0; i < size; ++i) {
                    SizeT ch = i % 4;
                    if (type == TexturePixelDataType::UnsignedInt8888) ch = 3 - ch;
                    if (format == TextureInputFormat::BGRA && (ch == 0 || ch == 2)) ch = 2 - ch;
                    if (swap) ch = 3 - ch;
                    EXPECT_EQ(result[i], i - i % 4 + ch);
                    EXPECT_EQ(bytes[i], i);
                }
                free(result);
            }
        }
    }
}

TEST(PixelStoreProcessorTest, SwizzlePreservesTailAndHandlesRepeatedChannels) {
    using Channel = TextureSwizzleParam;
    Uint8 bytes[4 * 33 + 2];
    for (SizeT i = 0; i < sizeof(bytes); ++i)
        bytes[i] = static_cast<Uint8>(i);
    const Vector<Channel> bgra{Channel::Blue, Channel::Green, Channel::Red, Channel::Alpha};
    MG_Util::PixelStoreProcessor::ProcessColorSwizzle(bytes + 1, 33, bgra);
    for (Int i = 0; i < 33; ++i) {
        EXPECT_EQ(bytes[4 * i + 1], 4 * i + 3);
        EXPECT_EQ(bytes[4 * i + 3], 4 * i + 1);
    }
    MG_Util::PixelStoreProcessor::ProcessColorSwizzle(bytes + 1, 33, bgra);
    MG_Util::PixelStoreProcessor::ProcessColorSwizzle(bytes + 1, 33,
                                                      {Channel::Red, Channel::Green, Channel::Blue, Channel::Alpha});
    for (SizeT i = 0; i < sizeof(bytes); ++i)
        EXPECT_EQ(bytes[i], i);
    MG_Util::PixelStoreProcessor::ProcessColorSwizzle(bytes + 1, 1,
                                                      {Channel::Blue, Channel::Green, Channel::Blue, Channel::Alpha});
    EXPECT_EQ(bytes[1], 3);
    EXPECT_EQ(bytes[3], 3);
}

TEST(PixelStoreProcessorTest, UnpackSwapBytesReversesEachComponentAcrossVectorTails) {
    Uint8 bytes[4 * 67 + 1];
    for (SizeT i = 0; i < sizeof(bytes); ++i)
        bytes[i] = static_cast<Uint8>(i);
    PixelStoreParameters params;
    params.Alignment = 1;
    params.SwapBytes = true;
    for (const SizeT elementSize : {2u, 4u}) {
        SizeT size = 0;
        auto* result = static_cast<Uint8*>(MG_Util::PixelStoreProcessor::ProcessTexturePixelsDataUnpack(
            bytes + 1, params, elementSize == 2 ? TextureInternalFormat::R16 : TextureInternalFormat::R32F,
            TextureInputFormat::Red,
            elementSize == 2 ? TexturePixelDataType::UnsignedShort : TexturePixelDataType::Float, IntVec3(67, 1, 1),
            false, size));
        ASSERT_NE(result, nullptr);
        ASSERT_EQ(size, elementSize * 67);
        for (SizeT i = 0; i < size; ++i)
            EXPECT_EQ(result[i], bytes[1 + (i ^ (elementSize - 1))]);
        free(result);
    }
}
