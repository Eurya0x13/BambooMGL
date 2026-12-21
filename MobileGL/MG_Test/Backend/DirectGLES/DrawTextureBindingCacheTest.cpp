// MobileGL - MobileGL/MG_Test/Backend/DirectGLES/DrawTextureBindingCacheTest.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include <gtest/gtest.h>
#include <MG_Backend/DirectGLES/DirectGLESInternal.h>
#include <MG_State/GLState/Core.h>
#include <MG_State/GLState/ProgramState/ProgramObject.h>
#include <MG_State/GLState/ProgramState/ShaderObject.h>
#include <MG_State/GLState/TextureState/TextureObject.h>

namespace {
    using namespace MobileGL;
    using namespace MobileGL::MG_Backend::DirectGLES;
    using MobileGL::MG_State::GLState::GLContext;
    using MobileGL::MG_State::GLState::ITextureObject;
    using MobileGL::MG_State::GLState::ProgramObject;
    using MobileGL::MG_State::GLState::ShaderObject;
    using MobileGL::MG_State::GLState::TextureObjectMipmap;

    struct TextureBindRecord {
        Uint unit = 0;
        GLenum target = 0;
        GLuint texture = 0;
    };

    struct SamplerBindRecord {
        GLuint unit = 0;
        GLuint sampler = 0;
    };

    struct MockDriverState {
        GLuint nextTextureId = 1;
        GLuint nextSamplerId = 1;
        Uint activeUnit = 0;
        Vector<TextureBindRecord> textureBinds;
        Vector<SamplerBindRecord> samplerBinds;
    };

    MockDriverState* g_mock = nullptr;

    void GL_APIENTRY MockGenTextures(GLsizei n, GLuint* textures) {
        for (GLsizei i = 0; i < n; ++i) {
            textures[i] = g_mock ? g_mock->nextTextureId++ : 1u;
        }
    }

    void GL_APIENTRY MockDeleteTextures(GLsizei, const GLuint*) {}

    void GL_APIENTRY MockActiveTexture(GLenum texture) {
        if (g_mock && texture >= GL_TEXTURE0) {
            g_mock->activeUnit = static_cast<Uint>(texture - GL_TEXTURE0);
        }
    }

    void GL_APIENTRY MockBindTexture(GLenum target, GLuint texture) {
        if (g_mock) {
            g_mock->textureBinds.push_back({g_mock->activeUnit, target, texture});
        }
    }

    void GL_APIENTRY MockGenSamplers(GLsizei n, GLuint* samplers) {
        for (GLsizei i = 0; i < n; ++i) {
            samplers[i] = g_mock ? g_mock->nextSamplerId++ : 1u;
        }
    }

    void GL_APIENTRY MockDeleteSamplers(GLsizei, const GLuint*) {}

    void GL_APIENTRY MockBindSampler(GLuint unit, GLuint sampler) {
        if (g_mock) {
            g_mock->samplerBinds.push_back({unit, sampler});
        }
    }

    void GL_APIENTRY MockSamplerParameteri(GLuint, GLenum, GLint) {}
    void GL_APIENTRY MockSamplerParameterf(GLuint, GLenum, GLfloat) {}
    void GL_APIENTRY MockSamplerParameterfv(GLuint, GLenum, const GLfloat*) {}
    GLenum GL_APIENTRY MockGetError() {
        return GL_NO_ERROR;
    }

    struct ScopedMockDirectGLES {
        ScopedMockDirectGLES()
            : previousContext(MG_State::pGLContext.Take()), previousFunctions(g_GLESFuncs),
              previousActiveUnit(TextureImpl::g_activeTextureUnit) {
            MG_State::pGLContext = MakeUnique<GLContext>();
            TextureImpl::g_activeTextureUnit = 0;
            TextureImpl::ResetBoundTexturesCache();
            SamplerImpl::ResetBoundSamplersCache();
            ++g_backendContextGeneration;

            MG_External::GLESFunctionsTable functions{};
            functions.glGenTextures = MockGenTextures;
            functions.glDeleteTextures = MockDeleteTextures;
            functions.glActiveTexture = MockActiveTexture;
            functions.glBindTexture = MockBindTexture;
            functions.glGenSamplers = MockGenSamplers;
            functions.glDeleteSamplers = MockDeleteSamplers;
            functions.glBindSampler = MockBindSampler;
            functions.glSamplerParameteri = MockSamplerParameteri;
            functions.glSamplerParameterf = MockSamplerParameterf;
            functions.glSamplerParameterfv = MockSamplerParameterfv;
            functions.glGetError = MockGetError;
            SetGLESFuncsTable(functions);
            g_mock = &mock;
        }

        ~ScopedMockDirectGLES() {
            g_mock = nullptr;
            TextureImpl::ResetBoundTexturesCache();
            SamplerImpl::ResetBoundSamplersCache();
            ++g_backendContextGeneration;
            SetGLESFuncsTable(previousFunctions);
            TextureImpl::g_activeTextureUnit = previousActiveUnit;
            MG_State::pGLContext = Move(previousContext);
        }

        ScopedMockDirectGLES(const ScopedMockDirectGLES&) = delete;
        ScopedMockDirectGLES& operator=(const ScopedMockDirectGLES&) = delete;

        MockDriverState mock;

    private:
        SharedPtr<GLContext> previousContext;
        MG_External::GLESFunctionsTable previousFunctions;
        Uint previousActiveUnit;
    };

    SharedPtr<ProgramObject> LinkProgram(Uint name, const String& vsSource, const String& fsSource) {
        auto vs = MakeShared<ShaderObject>(ShaderStage::Vertex, name * 2 + 1);
        vs->SetShaderSource(vsSource);
        vs->Compile();
        EXPECT_TRUE(vs->GetCompileStatus()) << vs->GetInfoLog();

        auto fs = MakeShared<ShaderObject>(ShaderStage::Fragment, name * 2 + 2);
        fs->SetShaderSource(fsSource);
        fs->Compile();
        EXPECT_TRUE(fs->GetCompileStatus()) << fs->GetInfoLog();

        auto program = MakeShared<ProgramObject>(name);
        program->AttachShader(vs);
        program->AttachShader(fs);
        program->Link();
        EXPECT_TRUE(program->GetLinkStatus()) << program->GetInfoLog();
        return program;
    }

    SharedPtr<ITextureObject> BindComplete2DTexture(GLContext& ctx, Uint textureName, Int unit) {
        auto tex = ctx.CreateTextureObject(textureName, TextureTarget::Texture2D);
        tex->SetInternalFormat(TextureInternalFormat::RGBA8);
        tex->GetSamplerObject()->SetMipmapMode(SamplerMipmapMode::None);
        auto* mipmap = static_cast<TextureObjectMipmap*>(tex.get());
        MG_State::GLState::MipmapInput input{};
        input.texelSize = {1, 1, 1};
        input.byteSize = 4;
        mipmap->AllocateStorage(TextureUploadTarget::Texture2D, 0, input);
        ctx.GetTextureUnitObject(unit).GetBindingSlot(TextureTarget::Texture2D).Bind(tex);
        ctx.NoteTextureUnitTouched(unit, true);
        return tex;
    }

    constexpr const char* kSimpleVs = R"(#version 450 core
void main() {
    gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
}
)";

    TEST(DrawTextureBindingCacheTest, CyclingMoreThanFourProgramsPreservesCaptureMemo) {
        ScopedMockDirectGLES env;
        auto& ctx = *MG_State::pGLContext;

        auto tex0 = BindComplete2DTexture(ctx, 1, 0);
        auto tex1 = BindComplete2DTexture(ctx, 2, 1);

        constexpr const char* kFs = R"(#version 450 core
uniform vec4 uColor0;
uniform vec4 uColor1;
uniform sampler2D uTex0;
uniform sampler2D uTex1;
out vec4 fragColor;
void main() {
    fragColor = texture(uTex0, vec2(0.0)) * uColor0 + texture(uTex1, vec2(0.0)) * uColor1;
}
)";

        Vector<SharedPtr<ProgramObject>> programs;
        Vector<Uint64> firstCycleSerials;
        for (Uint i = 0; i < 6; ++i) {
            auto prog = LinkProgram(10 + i, kSimpleVs, kFs);
            const Int loc0 = prog->GetUniformLocation("uTex0");
            const Int loc1 = prog->GetUniformLocation("uTex1");
            ASSERT_GE(loc0, 0);
            ASSERT_GE(loc1, 0);
            prog->SetUniformSamplerOrImageUnitIndex(static_cast<Uint>(loc0), 0);
            prog->SetUniformSamplerOrImageUnitIndex(static_cast<Uint>(loc1), 1);
            EXPECT_EQ(prog->GetOpaqueUniformLocations().size(), 2u);
            programs.push_back(Move(prog));
        }

        for (const auto& prog : programs) {
            const auto keys = TextureImpl::CaptureDrawTextureSyncKeys(prog.get());
            ASSERT_EQ(keys.sampledTextures.size(), 2u);
            EXPECT_EQ(keys.sampledTextures[0].unit, 0u);
            EXPECT_EQ(keys.sampledTextures[0].texture, tex0.get());
            EXPECT_EQ(keys.sampledTextures[1].unit, 1u);
            EXPECT_EQ(keys.sampledTextures[1].texture, tex1.get());
            firstCycleSerials.push_back(keys.sampledSerial);
        }

        // Cycling 6 programs must not evict earlier entries in the capture memo.
        for (SizeT i = 0; i < programs.size(); ++i) {
            const auto keys = TextureImpl::CaptureDrawTextureSyncKeys(programs[i].get());
            EXPECT_EQ(keys.sampledSerial, firstCycleSerials[i]);
            ASSERT_EQ(keys.sampledTextures.size(), 2u);
            EXPECT_EQ(keys.sampledTextures[0].texture, tex0.get());
            EXPECT_EQ(keys.sampledTextures[1].texture, tex1.get());
        }
    }

    TEST(DrawTextureBindingCacheTest, StridedProgramLifetimesReuseDistinctCaptureAndBindRecords) {
        ScopedMockDirectGLES env;
        auto& ctx = *MG_State::pGLContext;
        auto texture = BindComplete2DTexture(ctx, 1, 0);
        auto twin = TextureImpl::EnsureTextureTwin(*texture);
        constexpr const char* kFs = R"(#version 450 core
uniform sampler2D uTex;
out vec4 fragColor;
void main() { fragColor = texture(uTex, vec2(0.0)); }
)";
        Array<SharedPtr<ProgramObject>, 3> programs;
        Array<Uint64, 3> serials{};
        for (Uint i = 0; i < programs.size(); ++i) {
            if (i) {
                for (Uint gap = 1; gap < 32; ++gap) {
                    ProgramObject unused(100 + gap);
                }
            }
            programs[i] = LinkProgram(i + 1, kSimpleVs, kFs);
            ASSERT_EQ(programs[i]->GetLifetimeId() - programs[0]->GetLifetimeId(), i * 32u);
            const auto keys = TextureImpl::CaptureDrawTextureSyncKeys(programs[i].get());
            BindCurrentTextures(keys, programs[i].get());
            serials[i] = keys.sampledSerial;
        }

        for (Uint i = 0; i < programs.size(); ++i) {
            const auto keys = TextureImpl::CaptureDrawTextureSyncKeys(programs[i].get());
            EXPECT_EQ(keys.sampledSerial, serials[i]);
            const auto& memo = g_resolvedTextureBindingMemos.at(keys.memoSlot);
            EXPECT_TRUE(memo.valid);
            EXPECT_EQ(memo.programLifetime, programs[i]->GetLifetimeId());
            EXPECT_EQ(memo.samplerViewsSerial, serials[i]);
        }
    }

    TEST(DrawTextureBindingCacheTest, RepeatedCaptureRestoresSparseUnitsAfterShadowReset) {
        ScopedMockDirectGLES env;
        auto& ctx = *MG_State::pGLContext;
        constexpr const char* kFs = R"(#version 450 core
uniform sampler2D uTex;
out vec4 fragColor;
void main() { fragColor = texture(uTex, vec2(0.0)); }
)";
        auto program = LinkProgram(1, kSimpleVs, kFs);
        const Int location = program->GetUniformLocation("uTex");
        ASSERT_GE(location, 0);
        auto sampler = ctx.CreateSamplerObject(1);
        for (Uint unit : {63u, 64u, 127u, 128u, 191u}) {
            auto texture = BindComplete2DTexture(ctx, unit + 1, unit);
            auto twin = TextureImpl::EnsureTextureTwin(*texture);
            ctx.GetTextureUnitObject(unit).SetSamplerObject(sampler);
            program->SetUniformSamplerOrImageUnitIndex(location, unit);
            const auto keys = TextureImpl::CaptureDrawTextureSyncKeys(program.get());
            ASSERT_EQ(keys.sampledTextures.size(), 1u);
            EXPECT_EQ(keys.sampledTextures.front().unit, unit);
            BindCurrentTextures(keys, program.get());
            TextureImpl::ResetBoundTexturesCache();
            SamplerImpl::ResetBoundSamplersCache();
            const auto repeat = TextureImpl::CaptureDrawTextureSyncKeys(program.get());
            EXPECT_EQ(repeat.sampledSerial, keys.sampledSerial);
            BindCurrentTextures(repeat, program.get());
            EXPECT_EQ(TextureImpl::g_boundTexturesCache[unit][static_cast<SizeT>(TextureTarget::Texture2D)],
                      twin.get());
            EXPECT_NE(SamplerImpl::g_boundSamplersCache[unit], nullptr);
            ctx.GetTextureUnitObject(unit).SetSamplerObject(nullptr);
            BindCurrentTextures(TextureImpl::CaptureDrawTextureSyncKeys(nullptr), nullptr);
            EXPECT_EQ(TextureImpl::g_nonEmptyTextureUnitsMask[unit / 64], 0u);
            EXPECT_EQ(SamplerImpl::g_nonEmptySamplerUnitsMask[unit / 64], 0u);
        }
    }

    TEST(DrawTextureBindingCacheTest, UniformBlockRebindDoesNotInvalidateOpaqueStateOrCapture) {
        ScopedMockDirectGLES env;
        auto& ctx = *MG_State::pGLContext;

        auto tex0 = BindComplete2DTexture(ctx, 1, 0);
        auto tex2 = BindComplete2DTexture(ctx, 2, 2);

        constexpr const char* kFs = R"(#version 450 core
layout(std140) uniform CameraBlock {
    vec4 viewParams;
};
uniform sampler2D uAlbedo;
out vec4 fragColor;
void main() {
    fragColor = texture(uAlbedo, vec2(0.0)) + viewParams;
}
)";
        auto prog = LinkProgram(30, kSimpleVs, kFs);
        const Int samplerLoc = prog->GetUniformLocation("uAlbedo");
        ASSERT_GE(samplerLoc, 0);
        const Uint blockIdx = prog->GetUniformBlockIndex("CameraBlock");
        ASSERT_NE(blockIdx, 0xFFFFFFFFu);

        const auto initialKeys = TextureImpl::CaptureDrawTextureSyncKeys(prog.get());
        ASSERT_EQ(initialKeys.sampledTextures.size(), 1u);
        EXPECT_EQ(initialKeys.sampledTextures[0].unit, 0u);
        EXPECT_EQ(initialKeys.sampledTextures[0].texture, tex0.get());

        const Uint32 backendBefore = prog->GetBackendStateVersion();
        const Uint32 opaqueBefore = prog->GetOpaqueUniformVersion();

        prog->SetUniformBlockBinding(blockIdx, 3);
        EXPECT_NE(prog->GetBackendStateVersion(), backendBefore);
        EXPECT_EQ(prog->GetOpaqueUniformVersion(), opaqueBefore);

        const auto afterUboKeys = TextureImpl::CaptureDrawTextureSyncKeys(prog.get());
        EXPECT_EQ(afterUboKeys.sampledSerial, initialKeys.sampledSerial);

        // Changing the sampler uniform must bump opaque version and re-resolve sampled textures.
        prog->SetUniformSamplerOrImageUnitIndex(static_cast<Uint>(samplerLoc), 2);
        EXPECT_NE(prog->GetOpaqueUniformVersion(), opaqueBefore);

        const auto afterSamplerKeys = TextureImpl::CaptureDrawTextureSyncKeys(prog.get());
        EXPECT_NE(afterSamplerKeys.sampledSerial, initialKeys.sampledSerial);
        ASSERT_EQ(afterSamplerKeys.sampledTextures.size(), 1u);
        EXPECT_EQ(afterSamplerKeys.sampledTextures[0].unit, 2u);
        EXPECT_EQ(afterSamplerKeys.sampledTextures[0].texture, tex2.get());
    }

    TEST(DrawTextureBindingCacheTest, RelinkArraysImagesAndLifetimeReuseInvalidateProperly) {
        ScopedMockDirectGLES env;
        auto& ctx = *MG_State::pGLContext;

        auto tex0 = BindComplete2DTexture(ctx, 1, 0);
        auto tex3 = BindComplete2DTexture(ctx, 2, 3);

        constexpr const char* kFsArrayAndImage = R"(#version 450 core
layout(binding = 3) uniform sampler2D uSamplers[2];
layout(binding = 5, rgba8) uniform readonly image2D uImage;
out vec4 fragColor;
void main() {
    fragColor = texture(uSamplers[0], vec2(0.0)) + texture(uSamplers[1], vec2(0.0)) + imageLoad(uImage, ivec2(0));
}
)";
        auto prog = LinkProgram(40, kSimpleVs, kFsArrayAndImage);
        const Int loc0 = prog->GetUniformLocation("uSamplers[0]");
        const Int loc1 = prog->GetUniformLocation("uSamplers[1]");
        ASSERT_GE(loc0, 0);
        ASSERT_GE(loc1, 0);
        // Assign out-of-order units (3 then 0) to verify sorted output in samplerUnits/sampledTextures.
        prog->SetUniformSamplerOrImageUnitIndex(static_cast<Uint>(loc0), 3);
        prog->SetUniformSamplerOrImageUnitIndex(static_cast<Uint>(loc1), 0);

        const auto keys = TextureImpl::CaptureDrawTextureSyncKeys(prog.get());
        ASSERT_EQ(keys.sampledTextures.size(), 2u);
        EXPECT_EQ(keys.sampledTextures[0].unit, 0u);
        EXPECT_EQ(keys.sampledTextures[0].texture, tex0.get());
        EXPECT_EQ(keys.sampledTextures[1].unit, 3u);
        EXPECT_EQ(keys.sampledTextures[1].texture, tex3.get());
        ASSERT_EQ(keys.imageUnits.size(), 1u);
        EXPECT_EQ(keys.imageUnits[0], 5u);

        // Relink the same ProgramObject with a different fragment shader (single sampler on unit 0, no images).
        constexpr const char* kFsSingle = R"(#version 450 core
layout(binding = 0) uniform sampler2D uOnly;
out vec4 fragColor;
void main() {
    fragColor = texture(uOnly, vec2(0.0));
}
)";
        auto fs2 = MakeShared<ShaderObject>(ShaderStage::Fragment, 99);
        fs2->SetShaderSource(kFsSingle);
        fs2->Compile();
        ASSERT_TRUE(fs2->GetCompileStatus());
        for (const auto& attached : prog->GetGLVisibleAttachedShaders()) {
            if (attached->GetShaderStage() == ShaderStage::Fragment) {
                prog->DetachShader(attached);
            }
        }
        prog->AttachShader(fs2);
        prog->Link();
        ASSERT_TRUE(prog->GetLinkStatus());

        const auto relinkedKeys = TextureImpl::CaptureDrawTextureSyncKeys(prog.get());
        EXPECT_NE(relinkedKeys.sampledSerial, keys.sampledSerial);
        ASSERT_EQ(relinkedKeys.sampledTextures.size(), 1u);
        EXPECT_EQ(relinkedKeys.sampledTextures[0].unit, 0u);
        EXPECT_TRUE(relinkedKeys.imageUnits.empty());

        // Reusing the same GL name in a new ProgramObject must not false-hit via lifetime id.
        auto reusedNameProg = LinkProgram(40, kSimpleVs, kFsArrayAndImage);
        EXPECT_NE(reusedNameProg->GetLifetimeId(), prog->GetLifetimeId());
        const auto reusedKeys = TextureImpl::CaptureDrawTextureSyncKeys(reusedNameProg.get());
        EXPECT_NE(reusedKeys.sampledSerial, relinkedKeys.sampledSerial);
        ASSERT_EQ(reusedKeys.imageUnits.size(), 1u);
        EXPECT_EQ(reusedKeys.imageUnits[0], 5u);
    }

    TEST(DrawTextureBindingCacheTest, BindCurrentTexturesTracksCacheVersionAndUnbindsOnlyActiveUnits) {
        ScopedMockDirectGLES env;
        auto& ctx = *MG_State::pGLContext;

        auto tex0 = BindComplete2DTexture(ctx, 1, 0);
        auto tex2 = BindComplete2DTexture(ctx, 2, 2);
        // Push maxTouchedUnit high without binding any textures on intermediate units.
        ctx.NoteTextureUnitTouched(63, false);

        auto twin0 = TextureImpl::EnsureTextureTwin(*tex0);
        auto twin2 = TextureImpl::EnsureTextureTwin(*tex2);

        constexpr const char* kFs = R"(#version 450 core
layout(binding = 0) uniform sampler2D uTex0;
layout(binding = 2) uniform sampler2D uTex2;
out vec4 fragColor;
void main() {
    fragColor = texture(uTex0, vec2(0.0)) + texture(uTex2, vec2(0.0));
}
)";
        auto prog = LinkProgram(50, kSimpleVs, kFs);

        const auto keys = TextureImpl::CaptureDrawTextureSyncKeys(prog.get());
        env.mock.textureBinds.clear();
        BindCurrentTextures(keys, prog.get());
        ASSERT_EQ(env.mock.textureBinds.size(), 2u);
        EXPECT_EQ(env.mock.textureBinds[0].unit, 0u);
        EXPECT_EQ(env.mock.textureBinds[0].texture, twin0->GetBackendTextureId());
        EXPECT_EQ(env.mock.textureBinds[1].unit, 2u);
        EXPECT_EQ(env.mock.textureBinds[1].texture, twin2->GetBackendTextureId());

        // Second call with unchanged cache version is a complete O(1) hit.
        env.mock.textureBinds.clear();
        BindCurrentTextures(keys, prog.get());
        EXPECT_TRUE(env.mock.textureBinds.empty());

        // Simulating a scratch texture bind on TempTextureUnit bumps the cache version and forces restore.
        auto scratch = MakeShared<TextureImpl::BackendTextureObject>();
        scratch->Bind(GL_TEXTURE_2D, TextureImpl::TempTextureUnit);
        env.mock.textureBinds.clear();
        BindCurrentTextures(keys, prog.get());
        ASSERT_EQ(env.mock.textureBinds.size(), 1u);
        EXPECT_EQ(env.mock.textureBinds[0].unit, 0u);
        EXPECT_EQ(env.mock.textureBinds[0].texture, twin0->GetBackendTextureId());

        // Unbinding unit 2 unbinds only unit 2 without scanning or unbinding untouched units.
        ctx.GetTextureUnitObject(2)
            .GetBindingSlot(TextureTarget::Texture2D)
            .Bind(ctx.GetDefaultTextureObject(TextureTarget::Texture2D));
        ctx.NoteTextureUnitTouched(2, true);
        const auto afterUnbindKeys = TextureImpl::CaptureDrawTextureSyncKeys(prog.get());
        env.mock.textureBinds.clear();
        BindCurrentTextures(afterUnbindKeys, prog.get());
        ASSERT_EQ(env.mock.textureBinds.size(), 1u);
        EXPECT_EQ(env.mock.textureBinds[0].unit, 2u);
        EXPECT_EQ(env.mock.textureBinds[0].texture, 0u);
    }

    TEST(DrawTextureBindingCacheTest, BindCurrentUnitSamplersIgnoresTextureOnlyBindsAndRestoresOverrides) {
        ScopedMockDirectGLES env;
        auto& ctx = *MG_State::pGLContext;

        ctx.NoteTextureUnitTouched(63, false);
        auto sampler = ctx.CreateSamplerObject(1);
        ctx.GetTextureUnitObject(3).SetSamplerObject(sampler);

        const auto keys1 = TextureImpl::CaptureDrawTextureSyncKeys(nullptr);
        env.mock.samplerBinds.clear();
        BindCurrentUnitSamplers(keys1);
        ASSERT_EQ(env.mock.samplerBinds.size(), 1u);
        EXPECT_EQ(env.mock.samplerBinds[0].unit, 3u);
        const GLuint expectedSamplerId = env.mock.samplerBinds[0].sampler;
        EXPECT_NE(expectedSamplerId, 0u);

        // Changing a texture binding bumps unitBindingsEpoch, not samplerBindingsEpoch.
        BindComplete2DTexture(ctx, 1, 0);
        const auto keys2 = TextureImpl::CaptureDrawTextureSyncKeys(nullptr);
        EXPECT_NE(keys2.unitBindingsEpoch, keys1.unitBindingsEpoch);
        EXPECT_EQ(keys2.samplerBindingsEpoch, keys1.samplerBindingsEpoch);

        env.mock.samplerBinds.clear();
        BindCurrentUnitSamplers(keys2);
        EXPECT_TRUE(env.mock.samplerBinds.empty());

        // An external backend sampler override (such as depth-fetch override) must be restored.
        auto overrideSampler = MakeShared<SamplerImpl::BackendSamplerObject>();
        overrideSampler->Bind(3);
        env.mock.samplerBinds.clear();
        BindCurrentUnitSamplers(keys2);
        ASSERT_EQ(env.mock.samplerBinds.size(), 1u);
        EXPECT_EQ(env.mock.samplerBinds[0].unit, 3u);
        EXPECT_EQ(env.mock.samplerBinds[0].sampler, expectedSamplerId);

        // Clearing the frontend sampler unbinds unit 3 cleanly.
        ctx.GetTextureUnitObject(3).SetSamplerObject(nullptr);
        const auto keys3 = TextureImpl::CaptureDrawTextureSyncKeys(nullptr);
        EXPECT_NE(keys3.samplerBindingsEpoch, keys2.samplerBindingsEpoch);
        env.mock.samplerBinds.clear();
        BindCurrentUnitSamplers(keys3);
        ASSERT_EQ(env.mock.samplerBinds.size(), 1u);
        EXPECT_EQ(env.mock.samplerBinds[0].unit, 3u);
        EXPECT_EQ(env.mock.samplerBinds[0].sampler, 0u);
    }

    TEST(DrawTextureBindingCacheTest, CrossContextSwitchAndTwinDeletionInvalidateMemos) {
        ScopedMockDirectGLES env;
        auto& ctx1 = *MG_State::pGLContext;

        auto tex1 = BindComplete2DTexture(ctx1, 1, 0);
        auto twin1 = TextureImpl::EnsureTextureTwin(*tex1);
        ctx1.NoteTextureUnitTouched(15, false);
        auto sampler1 = ctx1.CreateSamplerObject(1);
        ctx1.GetTextureUnitObject(15).SetSamplerObject(sampler1);

        constexpr const char* kFs = R"(#version 450 core
layout(binding = 0) uniform sampler2D uTex0;
out vec4 fragColor;
void main() {
    fragColor = texture(uTex0, vec2(0.0));
}
)";
        auto prog = LinkProgram(60, kSimpleVs, kFs);
        const auto ctx1Keys = TextureImpl::CaptureDrawTextureSyncKeys(prog.get());
        BindCurrentTextures(ctx1Keys, prog.get());
        ASSERT_EQ(TextureImpl::g_boundTexturesCache[0][static_cast<SizeT>(TextureTarget::Texture2D)], twin1.get());
        ASSERT_NE(SamplerImpl::g_boundSamplersCache[15], nullptr);

        // Destroying a bound backend texture scrubs both the cache and tracking masks and bumps cache version.
        const Uint64 texVersionBeforeDelete = TextureImpl::g_boundTexturesCacheVersion;
        auto transient = MakeShared<TextureImpl::BackendTextureObject>();
        transient->Bind(GL_TEXTURE_2D, 4);
        ASSERT_EQ(TextureImpl::g_boundTexturesCache[4][static_cast<SizeT>(TextureTarget::Texture2D)], transient.get());
        transient.reset();
        EXPECT_EQ(TextureImpl::g_boundTexturesCache[4][static_cast<SizeT>(TextureTarget::Texture2D)], nullptr);
        EXPECT_GT(TextureImpl::g_boundTexturesCacheVersion, texVersionBeforeDelete);

        // Switching to a second GLContext on the same native context must re-resolve textures
        // and unbind unit 15's residual sampler once ctx2 touches unit 15.
        auto savedCtx1 = MG_State::pGLContext.Take();
        MG_State::pGLContext = MakeUnique<GLContext>();
        auto& ctx2 = *MG_State::pGLContext;
        auto tex2 = BindComplete2DTexture(ctx2, 1, 0);
        auto twin2 = TextureImpl::EnsureTextureTwin(*tex2);

        const auto ctx2KeysLow = TextureImpl::CaptureDrawTextureSyncKeys(prog.get());
        EXPECT_NE(ctx2KeysLow.contextId, ctx1Keys.contextId);
        EXPECT_NE(ctx2KeysLow.sampledSerial, ctx1Keys.sampledSerial);
        env.mock.textureBinds.clear();
        BindCurrentTextures(ctx2KeysLow, prog.get());
        ASSERT_EQ(env.mock.textureBinds.size(), 1u);
        EXPECT_EQ(env.mock.textureBinds[0].unit, 0u);
        EXPECT_EQ(env.mock.textureBinds[0].texture, twin2->GetBackendTextureId());

        // Expanding maxTouchedUnit to 15 in ctx2 must clear ctx1's residual sampler on unit 15.
        ctx2.NoteTextureUnitTouched(15, false);
        const auto ctx2KeysHigh = TextureImpl::CaptureDrawTextureSyncKeys(prog.get());
        env.mock.samplerBinds.clear();
        BindCurrentUnitSamplers(ctx2KeysHigh);
        ASSERT_EQ(env.mock.samplerBinds.size(), 1u);
        EXPECT_EQ(env.mock.samplerBinds[0].unit, 15u);
        EXPECT_EQ(env.mock.samplerBinds[0].sampler, 0u);
        EXPECT_EQ(SamplerImpl::g_boundSamplersCache[15], nullptr);

        MG_State::pGLContext = Move(savedCtx1);
    }
} // namespace
