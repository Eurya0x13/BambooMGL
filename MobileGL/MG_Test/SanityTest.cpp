// MobileGL - MobileGL/MG_Test/SanityTest.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include <MG_Backend/SubgroupImplementation.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include <MG_Backend/DirectGLES/BackendObject_DirectGLES.h>
#include <MG_Backend/DirectGLES/Managers.h>
#include <MG_Backend/BackendObjects.h>
#include <MG_Impl/GLImpl/Buffer/GL_Buffer.h>
#include <MG_Impl/GLImpl/Getter/GL_Getter.h>
#include <MG_Impl/GLImpl/RenderState/GL_RenderState.h>
#include <MG_Impl/GLImpl/Texture/GL_Texture.h>
#include <MG_Impl/GLImpl/VertexArray/Validators.h>
#include <MG_State/GLState/Core.h>
#include <MG_State/GLState/FramebufferState/FramebufferObject.h>
#include <MG_State/GLState/TextureState/TextureState.h>
#include <MG_Test/ScopedPipeVerb.h>
// P5 b1: MGPipeResourceTrackerInstance(), so the split probe case can ask the PRODUCTION
// tracker for a buffer's handle instead of minting one by hand.
#include <MG_Impl/Pipe/ResourceTracker.h>
#include <MG_Impl/Pipe/Verb/VerbPort.h>
#include <MG_Util/Math/HalfFloat.h>
#include <MG_Util/ShaderTranspiler/ShaderCompiler.h>
#include <MG_Util/ShaderTranspiler/CompileEnv.h>
#include <MG_Util/ShaderTranspiler/ShaderSourceProcessor.h>
#include <MG_Util/Debug/Log.h>

#include <MG_Util/BackendLoaders/OpenGL/Loader.h>
#include <MG_Util/Types.h>
#include <Config.h>
#include <MG_Pipe/MGPipe.h>
#include <MG_State/GLState/ProgramState/ProgramObject.h>
#include <MG_State/GLState/RenderbufferState/RenderbufferObject.h>
#include <MG_State/GLState/SamplerState/SamplerObject.h>
#include <MG_State/GLState/StateObjectDeathNotice.h>
#include <MG_State/GLState/TextureState/TextureObject2D.h>
#include <MG_State/GLState/VertexArrayState/VertexArrayObject.h>
#include <csignal>
#include <chrono>
#include <limits>
#include <set>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

// PipeApply.h does not guard itself (its push-only property comes from the root
// CMakeLists), so it is included from inside this arm and nowhere else.
#include <MG_Pipe/PipeApply.h>
#include <MG_State/GLState/BufferState/BufferObject.h>

namespace {
    // Which arm of the twin table this binary runs on.
    //
    // SanityTest never calls MG_ConfigLoader::Init, so MG_Config::Features keeps its static
    // defaults - and Features.PipePush's static default is 0 ("pull everything", Config.h),
    // which is the value a PULL build ships. Without this the D13 "must not break" cases
    // (the scratch-FBO scrub, the three context-generation guards on the texture /
    // framebuffer / renderbuffer twins, the sampled-set staleness walk and the whole-registry
    // ScopedDirectGLESTextureBindings fixture) exercised the legacy UnorderedMap arm in EVERY
    // build directory - so a push build's 82 sanity cases said nothing about the code this
    // package actually changed.
    //
    // P13 W3b: bits 0-13 are fixed on (ConfigLoader refuses any other mask), so the default is
    // kMGPipeSubsystemsMigratedAtP5e. Before that it was kMGPipeSubsystemsMigratedAtP2, and the
    // text below is the history of why it is set here at all.
    //
    // The default here is therefore ConfigLoader's own push-build default
    // (kMGPipeSubsystemsMigratedAtP2, ConfigLoader.cpp), i.e. this binary runs the arm that
    // SHIPS in the build it was compiled for: legacy in build-linux (where the handle arm is
    // not compiled at all and every DirectGLESSlotTable case skips), handles in build-push and
    // build-verify. MOBILEGL_PIPE_PUSH in the environment overrides it with the same
    // decimal/0x contract ConfigLoader.cpp:172-192 gives it, so `MOBILEGL_PIPE_PUSH=0
    // ctest -R Sanity` is the legacy-arm run of the same binary and the A/B is one env var.
    //
    // It runs as a gtest Environment rather than a static initializer on purpose:
    // MG_Config::Features has a String member, so it is dynamically initialized, and writing
    // to it from another TU's static initializer would be an initialization-order race.
    // SetUp() runs inside RUN_ALL_TESTS, long after every static initializer, and before the
    // first test - hence before anything can latch EsprytSlotTablesEnabled().
    class EsprytSlotArmEnvironment final : public ::testing::Environment {
    public:
        void SetUp() override {
            MobileGL::Uint64 bits = MobileGL::MG_Pipe::kMGPipeSubsystemsMigratedAtP5e;
            const char* knob = std::getenv("MOBILEGL_PIPE_PUSH");
            if (knob != nullptr && *knob != '\0') {
                bits = std::strtoull(knob, nullptr, 0);
            }
            MobileGL::MG_Config::Features.PipePush = bits;
        }
    };

    const ::testing::Environment* g_esprytSlotArmEnvironment =
        ::testing::AddGlobalTestEnvironment(new EsprytSlotArmEnvironment());
} // namespace

namespace {
    class DynamicParameterBackend final : public MobileGL::MG_Backend::BackendObject {
    public:
        // `type` defaults to Unknown, which is what every existing case wanted: a limits-only
        // double with no backend identity. A case that captures a CompileEnv from it and then
        // compares the result against glGetIntegerv has to pass a REAL type, because
        // CompileEnv::HasBackend() is what BuildTBuiltInResource bounds gl_MaxVertexAttribs by
        // while the getter bounds it by "a backend object exists" - two spellings of the same
        // thing in production, and only in production.
        explicit DynamicParameterBackend(MobileGL::MG_Backend::DynamicBackendParameters params,
                                         MobileGL::BackendType type = MobileGL::BackendType::Unknown)
            : m_params(params), m_type(type) {}

        void Initialize() override {}
        MobileGL::Bool InitCapabilities() override { return true; }
        MobileGL::Bool InitWindowSurface() override { return true; }
        const MobileGL::RendererInfo& GetRendererInfo() const override { return m_info; }
        MobileGL::String GetBackendAPIVersionString() const override { return "test"; }
        const MobileGL::MG_Backend::GlobalBackendFunctionsTable& GetBackendFunctions() const override {
            return m_functions;
        }
        const MobileGL::MG_Backend::DynamicBackendParameters& GetDynamicParameters() const override { return m_params; }
        MobileGL::BackendType GetBackendType() const override { return m_type; }

    private:
        MobileGL::MG_Backend::DynamicBackendParameters m_params;
        MobileGL::BackendType m_type = MobileGL::BackendType::Unknown;
        MobileGL::MG_Backend::GlobalBackendFunctionsTable m_functions{};
        MobileGL::RendererInfo m_info{.RendererName = "Test",
                                      .BackendName = "DynamicParameterBackend",
                                      .ExtraVendor = MobileGL::Nullopt,
                                      .RendererGLInfo = {.TargetGLVersion = {3, 3, 0},
                                                         .TargetGLSLVersion = {4, 6, 0},
                                                         .Extensions = {},
                                                         .IsCompatibilityProfile = false},
                                      .StaticBackendCapability = {.AllowVSOnlyPrograms = false}};
    };

    void SetEnvVar(const char* name, const char* value) {
#if defined(_WIN32)
        _putenv_s(name, value);
#else
        setenv(name, value, 1);
#endif
    }

    void UnsetEnvVar(const char* name) {
#if defined(_WIN32)
        _putenv_s(name, "");
#else
        unsetenv(name);
#endif
    }

    MobileGL::SizeT CountOccurrences(const MobileGL::String& haystack, const MobileGL::String& needle) {
        MobileGL::SizeT count = 0;
        for (MobileGL::SizeT pos = haystack.find(needle); pos != MobileGL::String::npos;
             pos = haystack.find(needle, pos + needle.size())) {
            ++count;
        }
        return count;
    }

    // Snapshots the DirectGLES capability globals on construction and restores them on
    // destruction, so tests that mutate g_GLESCapabilities cannot leak state into later
    // tests even if an assertion or exception unwinds the test body early.
    struct ScopedGLESCapabilitiesOverride {
        ScopedGLESCapabilitiesOverride() : m_snapshot(MobileGL::MG_Backend::DirectGLES::g_GLESCapabilities) {}
        ~ScopedGLESCapabilitiesOverride() { MobileGL::MG_Backend::DirectGLES::g_GLESCapabilities = m_snapshot; }
        ScopedGLESCapabilitiesOverride(const ScopedGLESCapabilitiesOverride&) = delete;
        ScopedGLESCapabilitiesOverride& operator=(const ScopedGLESCapabilitiesOverride&) = delete;

    private:
        MobileGL::MG_External::GLESCapabilities m_snapshot;
    };

    struct TextureBindCall {
        GLenum target;
        GLuint texture;
    };

    MobileGL::Vector<TextureBindCall>* g_textureBindCalls = nullptr;
    GLuint g_nextBackendTextureId = 73;

    void RecordTextureBind(GLenum target, GLuint texture) {
        if (g_textureBindCalls) {
            g_textureBindCalls->push_back({target, texture});
        }
    }

    void GenerateBackendTextures(GLsizei count, GLuint* textures) {
        for (GLsizei i = 0; i < count; ++i) {
            textures[i] = g_nextBackendTextureId++;
        }
    }

    void DeleteBackendTextures(GLsizei, const GLuint*) {}

    GLenum NoBackendError() {
        return GL_NO_ERROR;
    }

    // Isolates the DirectGLES globals touched by the binding-cache regression test. The test
    // installs only the native ES entry points needed to construct/bind a backend texture and
    // restores the process-wide state even when a gtest assertion unwinds the test body.
    struct ScopedDirectGLESTextureBindings {
        ScopedDirectGLESTextureBindings()
            : previousContext(MobileGL::MG_State::pGLContext.Take()),
              previousFunctions(MobileGL::MG_Backend::DirectGLES::g_GLESFuncs),
              previousActiveUnit(MobileGL::MG_Backend::DirectGLES::TextureImpl::g_activeTextureUnit),
              previousCache(MobileGL::MG_Backend::DirectGLES::TextureImpl::g_boundTexturesCache),
              previousRegistry(MobileGL::MG_Backend::DirectGLES::TextureImpl::g_backendTextureObjects) {
            MobileGL::MG_State::pGLContext = MobileGL::MakeUnique<MobileGL::MG_State::GLState::GLContext>();
            MobileGL::MG_Backend::DirectGLES::TextureImpl::g_activeTextureUnit = 0;
            MobileGL::MG_Backend::DirectGLES::TextureImpl::g_boundTexturesCache = {};
            MobileGL::MG_Backend::DirectGLES::TextureImpl::g_backendTextureObjects = {};

            MobileGL::MG_External::GLESFunctionsTable functions{};
            functions.glBindTexture = RecordTextureBind;
            functions.glDeleteTextures = DeleteBackendTextures;
            functions.glGenTextures = GenerateBackendTextures;
            functions.glGetError = NoBackendError;
            MobileGL::MG_Backend::DirectGLES::SetGLESFuncsTable(functions);
            g_textureBindCalls = &bindCalls;
        }

        ~ScopedDirectGLESTextureBindings() {
            g_textureBindCalls = nullptr;
            MobileGL::MG_Backend::DirectGLES::TextureImpl::g_boundTexturesCache = {};
            MobileGL::MG_Backend::DirectGLES::TextureImpl::g_backendTextureObjects = previousRegistry;
            MobileGL::MG_Backend::DirectGLES::SetGLESFuncsTable(previousFunctions);
            MobileGL::MG_Backend::DirectGLES::TextureImpl::g_activeTextureUnit = previousActiveUnit;
            MobileGL::MG_Backend::DirectGLES::TextureImpl::g_boundTexturesCache = previousCache;
            MobileGL::MG_State::pGLContext = MobileGL::Move(previousContext);
        }

        ScopedDirectGLESTextureBindings(const ScopedDirectGLESTextureBindings&) = delete;
        ScopedDirectGLESTextureBindings& operator=(const ScopedDirectGLESTextureBindings&) = delete;

        MobileGL::Vector<TextureBindCall> bindCalls;

    private:
        MobileGL::SharedPtr<MobileGL::MG_State::GLState::GLContext> previousContext;
        MobileGL::MG_External::GLESFunctionsTable previousFunctions;
        MobileGL::Uint previousActiveUnit;
        decltype(MobileGL::MG_Backend::DirectGLES::TextureImpl::g_boundTexturesCache) previousCache;
        decltype(MobileGL::MG_Backend::DirectGLES::TextureImpl::g_backendTextureObjects) previousRegistry;
    };
} // namespace

TEST(Sanity, BasicAssertions) {
    // Expect two strings not to be equal.
    EXPECT_STRNE("hello", "world");
    // Expect equality.
    EXPECT_EQ(7 * 6, 42);
}

TEST(DirectGLESSanity, AdvertisesDepthTextureForGlmarkShadowScenes) {
    MobileGL::MG_Backend::DirectGLES::BackendObject_DirectGLES backend;
    const auto& extensions = backend.GetRendererInfo().RendererGLInfo.Extensions;

    EXPECT_NE(std::find(extensions.begin(), extensions.end(), MobileGL::E_GL_ARB_depth_texture), extensions.end());
}

// Two strings that name capabilities MobileGL has always had, and that were missing from the
// advertised list for as long as it existed.
//
// GL_ARB_uniform_buffer_object is the one with teeth: applications gate the ENTRY POINTS on the
// string rather than on the context version. KHR-GL4x.transform_feedback.draw_xfb_instanced_test
// resolves glGetUniformBlockIndex / glUniformBlockBinding only inside `if (is_arb_ubo)`, then
// calls them unconditionally because the context claims >= 4.2 - so a missing string turned into
// a call through a null pointer and took the whole process down with SIGSEGV. Withdrawing it
// again would restore that crash on both backends.
//
// GL_ARB_stencil_texturing is what makes DEPTH_STENCIL_TEXTURE_MODE = GL_STENCIL_INDEX reachable
// at all before GL 4.3, which is the whole of KHR-GL3x.packed_depth_stencil.stencil_texturing.
TEST(DirectGLESSanity, AdvertisesUniformBufferObjectAndStencilTexturing) {
    MobileGL::MG_Backend::DirectGLES::BackendObject_DirectGLES backend;
    const auto& extensions = backend.GetRendererInfo().RendererGLInfo.Extensions;

    EXPECT_NE(std::find(extensions.begin(), extensions.end(), MobileGL::E_GL_ARB_uniform_buffer_object),
              extensions.end());
    EXPECT_NE(std::find(extensions.begin(), extensions.end(), MobileGL::E_GL_ARB_stencil_texturing), extensions.end());
}



// P11 M: THE SERVER HALF OF A SPLIT eglSwapInterval. The client's emit-table slot forwards the
// call as one control frame (ServerLoopTest.TheEmitTableSwapIntervalSlotCrossesAsOneDispatchedFrame,
// P10 B) and the server answers it with backend->SetEGLSwapInterval, whose base implementation
// calls the backend table's SetSwapInterval. Magma's slot was null until dev@c60639db, so the
// request was dropped there on every arm. Through the backend object, as the server calls it:
// the request has to land where the next renderer and Present read it. No renderer exists here,
// so nothing is rebuilt.


// Voxy only ever needed the extensions, which stay advertised whatever the version is; the version
// assertion just pins what the backend really reports, now that V_OpenGL40 is in the list.
TEST(DirectGLESSanity, AdvertisesVoxyRequiredRenderingExtensions) {
    MobileGL::MG_Backend::DirectGLES::BackendObject_DirectGLES backend;
    const auto& rendererInfo = backend.GetRendererInfo().RendererGLInfo;
    const auto& extensions = rendererInfo.Extensions;

    EXPECT_EQ(rendererInfo.TargetGLVersion.Major, 4);
    EXPECT_EQ(rendererInfo.TargetGLVersion.Minor, 6);
    EXPECT_EQ(rendererInfo.TargetGLVersion.Patch, 0);

    EXPECT_NE(std::find(extensions.begin(), extensions.end(), MobileGL::E_GL_ARB_compute_shader), extensions.end());
    EXPECT_NE(std::find(extensions.begin(), extensions.end(), MobileGL::E_GL_ARB_shader_storage_buffer_object),
              extensions.end());
    EXPECT_NE(std::find(extensions.begin(), extensions.end(), MobileGL::E_GL_ARB_texture_storage), extensions.end());
    EXPECT_NE(std::find(extensions.begin(), extensions.end(), MobileGL::E_GL_ARB_direct_state_access),
              extensions.end());
    EXPECT_NE(std::find(extensions.begin(), extensions.end(), MobileGL::E_GL_ARB_multi_draw_indirect),
              extensions.end());
    EXPECT_NE(std::find(extensions.begin(), extensions.end(), MobileGL::E_GL_ARB_indirect_parameters),
              extensions.end());
    EXPECT_NE(std::find(extensions.begin(), extensions.end(), MobileGL::E_GL_ARB_shader_draw_parameters),
              extensions.end());
    EXPECT_EQ(std::find(extensions.begin(), extensions.end(), MobileGL::E_GL_ARB_gpu_shader_int64), extensions.end());
    EXPECT_EQ(std::find(extensions.begin(), extensions.end(), MobileGL::E_GL_KHR_shader_subgroup), extensions.end());
}

TEST(DirectGLESSanity, ProvidesNamedFramebufferBlitForDirectStateAccess) {
    MobileGL::MG_Backend::DirectGLES::BackendObject_DirectGLES backend;
    // P13 W6: the backend applies a blit (BlitFramebuffer, which the record sink calls with the
    // verb's framebuffer handles); the named-framebuffer DSA entries are the verb port's alone -
    // they record a verb naming the framebuffer, and the backend never sees a frontend object.
    const auto& funcs = backend.GetBackendFunctions().GL;
    EXPECT_NE(funcs.BlitFramebuffer, nullptr);
    EXPECT_EQ(funcs.ClearNamedFramebufferfv, nullptr);
    EXPECT_EQ(funcs.BlitNamedFramebuffer, nullptr);

    MobileGL::MG_Backend::GlobalBackendFunctionsTable table = backend.GetBackendFunctions();
    MobileGL::MG_Record::InstallMonolithVerbPort(table);
    EXPECT_NE(table.GL.ClearNamedFramebufferfv, nullptr);
    EXPECT_NE(table.GL.ClearNamedFramebufferfi, nullptr);
    EXPECT_NE(table.GL.BlitFramebuffer, nullptr);
    EXPECT_NE(table.GL.BlitNamedFramebuffer, nullptr);
}

TEST(DirectGLESSanity, RewritesBaseInstanceBuiltinForEsslVertexShaders) {
    const MobileGL::String source = R"(#version 320 es
void main() {
    uint drawId = gl_BaseInstance;
    uint untouched = my_gl_BaseInstance_value;
}
)";

    const auto rewritten =
        MobileGL::MG_Backend::DirectGLES::EmulateBaseInstanceInVertexShader(source, GL_VERTEX_SHADER);

    EXPECT_NE(rewritten.find("uniform highp int mg_BaseInstance;"), MobileGL::String::npos);
    EXPECT_NE(rewritten.find("uint drawId = mg_BaseInstance;"), MobileGL::String::npos);
    EXPECT_NE(rewritten.find("my_gl_BaseInstance_value"), MobileGL::String::npos);
    EXPECT_EQ(rewritten.find("uint drawId = gl_BaseInstance;"), MobileGL::String::npos);
}

TEST(DirectGLESSanity, LeavesBaseInstanceBuiltinAloneOutsideVertexShaders) {
    const MobileGL::String source = "#version 320 es\nuint value = gl_BaseInstance;\n";

    const auto rewritten =
        MobileGL::MG_Backend::DirectGLES::EmulateBaseInstanceInVertexShader(source, GL_FRAGMENT_SHADER);

    EXPECT_EQ(rewritten, source);
}

TEST(DirectGLESSanity, RebasesInstanceIdWhenIndirectDrawsLeakBaseInstance) {
    const ScopedGLESCapabilitiesOverride capsGuard;
    auto& caps = MobileGL::MG_Backend::DirectGLES::g_GLESCapabilities;
    caps.IndirectDrawInstanceIdIncludesBaseInstance = true;
    // Deliberately not the GLESCapabilities default (8): the injected block must land at
    // MaxShaderStorageBufferBindings - 1 = 12, so a regression that stops reading the
    // probed cap and falls back to the struct default would surface as "binding = 7".
    caps.MaxShaderStorageBufferBindings = 13;
    // The indirect lowering reads its baseInstance through a storage block declared in the
    // VERTEX stage, which is optional in both APIs and which the GLESCapabilities default
    // (0, the spec minimum) therefore denies. This suite is pinning the shape of that
    // lowering, so it has to describe a driver that can actually have it - see
    // VertexStageStorageBlockUsable and the BaseInstanceInjectionGate suite for the
    // zero case.
    caps.MaxVertexShaderStorageBlocks = 1;

    const MobileGL::String source = R"(#version 310 es
highp int mg_BaseInstanceLowered;
void main() {
    int instance = gl_InstanceID + mg_BaseInstanceLowered;
    gl_Position = vec4(float(instance));
}
)";

    const auto rewritten =
        MobileGL::MG_Backend::DirectGLES::PromoteDrawParameterGlobalsToUniforms(source, GL_VERTEX_SHADER);

    EXPECT_NE(rewritten.find("int instance = mg_ZeroBasedInstanceID + mg_BaseInstanceLowered;"),
              MobileGL::String::npos);
    // One-based word index: zero is the "not an indirect draw" sentinel because that is
    // the value a GLSL uniform starts at and no draw path writes it before the first draw.
    EXPECT_NE(rewritten.find("#define mg_ZeroBasedInstanceID (gl_InstanceID - ((mg_BaseInstanceWordIndex > 0) ? "
                             "int(mg_indirectWords[uint(mg_BaseInstanceWordIndex - 1)]) : 0))"),
              MobileGL::String::npos);
    EXPECT_NE(rewritten.find(
                  "layout(std430, binding = 12) readonly buffer mg_IndirectParams { highp uint mg_indirectWords[]; };"),
              MobileGL::String::npos);
    // The one inside the #define machinery must be the only surviving gl_InstanceID.
    EXPECT_EQ(CountOccurrences(rewritten, "gl_InstanceID"), 1u);
}

// The sentinel itself, on the builtin it exists for. A zero-based index with a
// negative "off" value made every NON-indirect draw of such a program read
// mg_indirectWords[0] out of a storage buffer nothing had bound - the uniform starts
// at zero and no non-indirect draw path writes it - which is where the CTS
// shader_draw_parameters cases lost their geometry on Adreno. Pinned as text because
// this contract lives in two places at once: the generated ESSL below and the +1 that
// BackendProgramObjectImpl::SetBaseInstanceWordIndex applies.
TEST(DirectGLESSanity, TheIndirectWordIndexIsOneBasedSoItsUnwrittenValueMeansNotIndirect) {
    const ScopedGLESCapabilitiesOverride capsGuard;
    auto& caps = MobileGL::MG_Backend::DirectGLES::g_GLESCapabilities;
    caps.IndirectDrawInstanceIdIncludesBaseInstance = false;
    caps.MaxShaderStorageBufferBindings = 13;
    // See RebasesInstanceIdWhenIndirectDrawsLeakBaseInstance: without a vertex-stage
    // storage block there is no word index to be one-based about.
    caps.MaxVertexShaderStorageBlocks = 1;

    const MobileGL::String source = R"(#version 310 es
highp int mg_BaseInstanceLowered;
void main() {
    gl_Position = vec4(float(mg_BaseInstanceLowered));
}
)";

    const auto rewritten =
        MobileGL::MG_Backend::DirectGLES::PromoteDrawParameterGlobalsToUniforms(source, GL_VERTEX_SHADER);

    EXPECT_NE(rewritten.find("#define mg_BaseInstanceLowered ((mg_BaseInstanceWordIndex > 0) ? "
                             "int(mg_indirectWords[uint(mg_BaseInstanceWordIndex - 1)]) : mg_BaseInstance)"),
              MobileGL::String::npos)
        << rewritten;
    // A zero-based form would spell either of these; neither may survive.
    EXPECT_EQ(rewritten.find("mg_BaseInstanceWordIndex >= 0"), MobileGL::String::npos);
    EXPECT_EQ(rewritten.find("uint(mg_BaseInstanceWordIndex)"), MobileGL::String::npos);
}

TEST(DirectGLESSanity, KeepsInstanceIdWhenIndirectDrawsAreConforming) {
    const ScopedGLESCapabilitiesOverride capsGuard;
    auto& caps = MobileGL::MG_Backend::DirectGLES::g_GLESCapabilities;
    caps.IndirectDrawInstanceIdIncludesBaseInstance = false;
    caps.MaxShaderStorageBufferBindings = 13;
    // Set explicitly even though the assertions below would also hold on the degraded path:
    // this case is about a CONFORMING driver leaving gl_InstanceID alone, and it would be a
    // silent weakening for it to be exercising the no-storage-block fallback instead.
    caps.MaxVertexShaderStorageBlocks = 1;

    const MobileGL::String source = R"(#version 310 es
highp int mg_BaseInstanceLowered;
void main() {
    int instance = gl_InstanceID + mg_BaseInstanceLowered;
    gl_Position = vec4(float(instance));
}
)";

    const auto rewritten =
        MobileGL::MG_Backend::DirectGLES::PromoteDrawParameterGlobalsToUniforms(source, GL_VERTEX_SHADER);

    EXPECT_EQ(rewritten.find("mg_ZeroBasedInstanceID"), MobileGL::String::npos);
    EXPECT_NE(rewritten.find("int instance = gl_InstanceID + mg_BaseInstanceLowered;"), MobileGL::String::npos);
    // The indirect view is present on this driver, so the fallback must NOT have fired.
    EXPECT_NE(rewritten.find("buffer mg_IndirectParams"), MobileGL::String::npos);
}

TEST(DirectGLESSanity, LeavesDrawParameterGlobalsAloneOutsideVertexShaders) {
    const ScopedGLESCapabilitiesOverride capsGuard;
    auto& caps = MobileGL::MG_Backend::DirectGLES::g_GLESCapabilities;
    caps.IndirectDrawInstanceIdIncludesBaseInstance = true;
    caps.MaxShaderStorageBufferBindings = 13;

    const MobileGL::String source =
        "#version 310 es\nhighp int mg_BaseInstanceLowered;\nint value = gl_InstanceID + mg_BaseInstanceLowered;\n";

    const auto rewritten =
        MobileGL::MG_Backend::DirectGLES::PromoteDrawParameterGlobalsToUniforms(source, GL_FRAGMENT_SHADER);

    EXPECT_EQ(rewritten, source);
}



// A sampled view of a combined depth/stencil image may name exactly one aspect, and
// GL_DEPTH_STENCIL_TEXTURE_MODE picks which - the whole of GL_ARB_stencil_texturing on this
// backend. Depth remains the answer for everything that does not ask for stencil, including
// depth-only images asked for the stencil aspect they do not have.




// See the DirectGLES twin above: the target version follows the advertised list, the extensions are
// what matter.






TEST(DirectGLESSanity, PreservesHostPerStageImageUniformLimits) {
    using namespace MobileGL;

    MG_Backend::DirectGLES::BackendObject_DirectGLES backend;
    MG_External::GLESCapabilities caps;
    caps.MaxImageUnits = 8;
    caps.MaxCombinedImageUniforms = 16;
    caps.MaxVertexImageUniforms = 2;
    caps.MaxTessControlImageUniforms = 6;
    caps.MaxTessEvaluationImageUniforms = 7;
    caps.MaxGeometryImageUniforms = 3;
    caps.MaxFragmentImageUniforms = 4;
    caps.MaxComputeImageUniforms = 5;
    backend.ApplyGLESCapabilitiesForTesting(caps);

    const auto& params = backend.GetDynamicParameters();
    EXPECT_EQ(params.MaxVertexImageUniforms, 2);
    EXPECT_EQ(params.MaxTessControlImageUniforms, 6);
    EXPECT_EQ(params.MaxTessEvaluationImageUniforms, 7);
    EXPECT_EQ(params.MaxGeometryImageUniforms, 3);
    EXPECT_EQ(params.MaxFragmentImageUniforms, 4);
    EXPECT_EQ(params.MaxComputeImageUniforms, 5);
}

// GL_LAYER_PROVOKING_VERTEX / GL_VIEWPORT_INDEX_PROVOKING_VERTEX were a hard-coded
// GL_LAST_VERTEX_CONVENTION for both backends, derived from nothing, and wrong on both test
// devices in opposite directions. DirectGLES now forwards what its loader resolved; DirectVulkan
// reports GL_UNDEFINED_VERTEX, which GL 4.6 table 23.65 permits and which is what the backend
// honestly implements - the provoking mode is chosen per pipeline out of VK_EXT_provoking_vertex,
// provokingVertexModePerPipeline and the topology.

TEST(FragmentInterpolationCapabilities, ReportsGlesCapabilities) {
    using namespace MobileGL;

    MG_External::GLESCapabilities glesCaps;
    glesCaps.MinFragmentInterpolationOffset = -0.75f;
    glesCaps.MaxFragmentInterpolationOffset = 0.625f;
    glesCaps.FragmentInterpolationOffsetBits = 6;
    MG_Backend::DirectGLES::BackendObject_DirectGLES glesBackend;
    glesBackend.ApplyGLESCapabilitiesForTesting(glesCaps);
    EXPECT_FLOAT_EQ(glesBackend.GetDynamicParameters().MinFragmentInterpolationOffset, -0.75f);
    EXPECT_FLOAT_EQ(glesBackend.GetDynamicParameters().MaxFragmentInterpolationOffset, 0.625f);
    EXPECT_EQ(glesBackend.GetDynamicParameters().FragmentInterpolationOffsetBits, 6);
}

// Native subgroups whenever Vulkan reports usable support; otherwise the 32-lane compute
// emulation by default, and nothing at all when MOBILEGL_SUBGROUP_EMULATION is ForceOff.






// GL_MAX_VERTEX_ATTRIBS must follow the backend but never exceed the state layer's current-value
// storage: the DirectVulkan draw path indexes that array by shader input location, so advertising more
// than it can hold is an out-of-bounds read waiting to happen.
TEST(GetterSanity, ClampsMaxVertexAttribsToCurrentValueStorageCapacity) {
    using namespace MobileGL;
    constexpr GLint capacity = MG_State::GLState::VertexArrayObject::MAX_VERTEX_ATTRIBS;

    MG_State::pGLContext = MakeUnique<MG_State::GLState::GLContext>();

    // A driver reporting more attributes than MobileGL can store gets clamped.
    {
        MG_Backend::DynamicBackendParameters params;
        params.MaxVertexAttribs = capacity * 2;
        MG_Backend::pActiveBackendObject = MakeUnique<DynamicParameterBackend>(params);

        EXPECT_EQ(MG_Impl::GLImpl::VertexArrayImpl::GetMaxVertexAttribs(), static_cast<Uint>(capacity));
        GLint reported = 0;
        MG_Impl::GLImpl::GetIntegerv(GL_MAX_VERTEX_ATTRIBS, &reported);
        EXPECT_EQ(reported, capacity);
        MG_Backend::pActiveBackendObject.reset();
    }

    // A driver below the capacity is followed exactly, and validation enforces that same bound.
    {
        MG_Backend::DynamicBackendParameters params;
        params.MaxVertexAttribs = 16;
        MG_Backend::pActiveBackendObject = MakeUnique<DynamicParameterBackend>(params);

        EXPECT_EQ(MG_Impl::GLImpl::VertexArrayImpl::GetMaxVertexAttribs(), 16u);
        GLint reported = 0;
        MG_Impl::GLImpl::GetIntegerv(GL_MAX_VERTEX_ATTRIBS, &reported);
        EXPECT_EQ(reported, 16);

        MG_State::pGLContext->ClearErrors();
        EXPECT_FALSE(MG_Impl::GLImpl::VertexArrayImpl::ValidateVertexAttributeIndex(16));
        EXPECT_TRUE(MG_State::pGLContext->HasGLError());
        MG_State::pGLContext->ClearErrors();
        EXPECT_TRUE(MG_Impl::GLImpl::VertexArrayImpl::ValidateVertexAttributeIndex(15));
        EXPECT_FALSE(MG_State::pGLContext->HasGLError());

        MG_Backend::pActiveBackendObject.reset();
    }

    // With no active backend the storage capacity is the bound, and nothing dereferences a null backend.
    EXPECT_EQ(MG_Impl::GLImpl::VertexArrayImpl::GetMaxVertexAttribs(), static_cast<Uint>(capacity));

    MG_State::pGLContext.reset();
}

TEST(GetterSanity, ReportsFragmentInterpolationLimitsForFloatAndIntegerQueries) {
    using namespace MobileGL;

    auto previousContext = MG_State::pGLContext.Take();
    auto previousBackend = Move(MG_Backend::pActiveBackendObject);
    MG_State::pGLContext = MakeUnique<MG_State::GLState::GLContext>();

    MG_Backend::DynamicBackendParameters params;
    params.MinFragmentInterpolationOffset = -0.75f;
    params.MaxFragmentInterpolationOffset = 0.4375f;
    params.FragmentInterpolationOffsetBits = 6;
    MG_Backend::pActiveBackendObject = MakeUnique<DynamicParameterBackend>(params);

    GLfloat floatValue = 0.0f;
    MG_Impl::GLImpl::GetFloatv(GL_MIN_FRAGMENT_INTERPOLATION_OFFSET, &floatValue);
    EXPECT_FLOAT_EQ(floatValue, -0.75f);
    MG_Impl::GLImpl::GetFloatv(GL_MAX_FRAGMENT_INTERPOLATION_OFFSET, &floatValue);
    EXPECT_FLOAT_EQ(floatValue, 0.4375f);
    MG_Impl::GLImpl::GetFloatv(GL_FRAGMENT_INTERPOLATION_OFFSET_BITS, &floatValue);
    EXPECT_FLOAT_EQ(floatValue, 6.0f);

    GLint intValue = 0;
    MG_Impl::GLImpl::GetIntegerv(GL_MIN_FRAGMENT_INTERPOLATION_OFFSET, &intValue);
    EXPECT_EQ(intValue, -1);
    MG_Impl::GLImpl::GetIntegerv(GL_MAX_FRAGMENT_INTERPOLATION_OFFSET, &intValue);
    EXPECT_EQ(intValue, 0);
    MG_Impl::GLImpl::GetIntegerv(GL_FRAGMENT_INTERPOLATION_OFFSET_BITS, &intValue);
    EXPECT_EQ(intValue, 6);

    GLboolean boolValue = GL_FALSE;
    MG_Impl::GLImpl::GetBooleanv(GL_MIN_FRAGMENT_INTERPOLATION_OFFSET, &boolValue);
    EXPECT_EQ(boolValue, GL_TRUE);
    MG_Impl::GLImpl::GetBooleanv(GL_MAX_FRAGMENT_INTERPOLATION_OFFSET, &boolValue);
    EXPECT_EQ(boolValue, GL_TRUE);
    MG_Impl::GLImpl::GetBooleanv(GL_FRAGMENT_INTERPOLATION_OFFSET_BITS, &boolValue);
    EXPECT_EQ(boolValue, GL_TRUE);
    EXPECT_EQ(MG_Impl::GLImpl::GetError(), GL_NO_ERROR);

    MG_Backend::pActiveBackendObject = Move(previousBackend);
    MG_State::pGLContext = Move(previousContext);
}

// GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT used to be answered with the UNIFORM buffer
// alignment. The two are separate limits and the storage one is the larger on real hardware
// (Adreno 830: 32 uniform, 64 storage), so the substitution under-reported it - and an
// under-reported alignment is silent all the way down: the frontend validator accepts the
// offset, the ES driver accepts the glBindBufferRange too without raising an error, and the
// shader's stores land at an address the application never bound. The two values are
// deliberately different here so a query that reads the wrong field cannot coincide with the
// right answer.
TEST(GetterSanity, StorageAndUniformBufferOffsetAlignmentsAreSeparateLimits) {
    using namespace MobileGL;

    auto previousContext = MG_State::pGLContext.Take();
    auto previousBackend = Move(MG_Backend::pActiveBackendObject);
    MG_State::pGLContext = MakeUnique<MG_State::GLState::GLContext>();

    MG_Backend::DynamicBackendParameters params;
    params.UniformBufferOffsetAlignment = 32;
    params.ShaderStorageBufferOffsetAlignment = 64;
    MG_Backend::pActiveBackendObject = MakeUnique<DynamicParameterBackend>(params);

    GLint uniformAlignment = 0;
    MG_Impl::GLImpl::GetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &uniformAlignment);
    EXPECT_EQ(uniformAlignment, 32);

    GLint storageAlignment = 0;
    MG_Impl::GLImpl::GetIntegerv(GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT, &storageAlignment);
    EXPECT_EQ(storageAlignment, 64);

    // And the other way round, so the test fails on a getter that simply swapped the two fields.
    params.UniformBufferOffsetAlignment = 128;
    params.ShaderStorageBufferOffsetAlignment = 16;
    MG_Backend::pActiveBackendObject = MakeUnique<DynamicParameterBackend>(params);

    MG_Impl::GLImpl::GetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &uniformAlignment);
    EXPECT_EQ(uniformAlignment, 128);
    MG_Impl::GLImpl::GetIntegerv(GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT, &storageAlignment);
    EXPECT_EQ(storageAlignment, 16);
    EXPECT_EQ(MG_Impl::GLImpl::GetError(), GL_NO_ERROR);

    MG_Backend::pActiveBackendObject = Move(previousBackend);
    MG_State::pGLContext = Move(previousContext);
}

TEST(GetterSanity, PerStageImageUniformQueriesMatchShaderCompilerLimits) {
    using namespace MobileGL;

    MG_Backend::DynamicBackendParameters params;
    params.MaxImageUnits = 8;
    params.MaxCombinedImageUniforms = 8;
    params.MaxVertexImageUniforms = 1;
    params.MaxTessControlImageUniforms = 5;
    params.MaxTessEvaluationImageUniforms = 6;
    params.MaxGeometryImageUniforms = 2;
    params.MaxFragmentImageUniforms = 3;
    params.MaxComputeImageUniforms = 4;
    MG_Backend::pActiveBackendObject = MakeUnique<DynamicParameterBackend>(params);

    GLint reported = -1;
    MG_Impl::GLImpl::GetIntegerv(GL_MAX_VERTEX_IMAGE_UNIFORMS, &reported);
    EXPECT_EQ(reported, 1);
    MG_Impl::GLImpl::GetIntegerv(GL_MAX_TESS_CONTROL_IMAGE_UNIFORMS, &reported);
    EXPECT_EQ(reported, 5);
    MG_Impl::GLImpl::GetIntegerv(GL_MAX_TESS_EVALUATION_IMAGE_UNIFORMS, &reported);
    EXPECT_EQ(reported, 6);
    MG_Impl::GLImpl::GetIntegerv(GL_MAX_GEOMETRY_IMAGE_UNIFORMS, &reported);
    EXPECT_EQ(reported, 2);
    MG_Impl::GLImpl::GetIntegerv(GL_MAX_FRAGMENT_IMAGE_UNIFORMS, &reported);
    EXPECT_EQ(reported, 3);
    MG_Impl::GLImpl::GetIntegerv(GL_MAX_COMPUTE_IMAGE_UNIFORMS, &reported);
    EXPECT_EQ(reported, 4);

    const String vertexImageStore = R"(#version 430 core
layout(r32ui, binding = 0) uniform uimage2D targetImages[gl_MaxVertexImageUniforms];
void main() {
    imageStore(targetImages[0], ivec2(0), uvec4(1));
    gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
}
)";
    auto supported = MG_Util::ShaderTranspiler::ShaderCompiler::CompileShader({
        .shaderType = GL_VERTEX_SHADER,
        .sourceStr = vertexImageStore,
    });
    EXPECT_TRUE(supported) << (supported ? "" : supported.error().log);

    params.MaxVertexImageUniforms = 0;
    MG_Backend::pActiveBackendObject = MakeUnique<DynamicParameterBackend>(params);
    MG_Impl::GLImpl::GetIntegerv(GL_MAX_VERTEX_IMAGE_UNIFORMS, &reported);
    EXPECT_EQ(reported, 0);
    auto unsupported = MG_Util::ShaderTranspiler::ShaderCompiler::CompileShader({
        .shaderType = GL_VERTEX_SHADER,
        .sourceStr = vertexImageStore,
    });
    EXPECT_FALSE(unsupported);

    MG_Backend::pActiveBackendObject.reset();
}

// KHR-GL43.shader_atomic_counters.basic-glsl-built-in, .basic-buffer-bind and .basic-api-get.
// The atomic-counter limits used to live in two unreconciled tables - glslang compiled every
// shader against ONE binding while glGetIntegerv advertised thirty-six - and three of the enums
// had no case in the getter at all, so the query raised INVALID_ENUM and left the caller reading
// whatever was in its own stack slot.
TEST(GetterSanity, AtomicCounterQueriesMatchShaderCompilerLimits) {
    using namespace MobileGL;
    namespace Transpiler = MG_Util::ShaderTranspiler;

    auto previousContext = MG_State::pGLContext.Take();
    auto previousBackend = Move(MG_Backend::pActiveBackendObject);
    MG_State::pGLContext = MakeUnique<MG_State::GLState::GLContext>();
    MG_Backend::pActiveBackendObject = MakeUnique<DynamicParameterBackend>(MG_Backend::DynamicBackendParameters{});

    GLint reported = -1;
    MG_Impl::GLImpl::GetIntegerv(GL_MAX_ATOMIC_COUNTER_BUFFER_BINDINGS, &reported);
    EXPECT_EQ(reported, static_cast<GLint>(Transpiler::MAX_ATOMIC_COUNTER_BUFFER_BINDINGS));
    MG_Impl::GLImpl::GetIntegerv(GL_MAX_ATOMIC_COUNTER_BUFFER_SIZE, &reported);
    EXPECT_EQ(reported, static_cast<GLint>(Transpiler::MAX_ATOMIC_COUNTER_BUFFER_SIZE));
    for (const GLenum pname : {GL_MAX_COMBINED_ATOMIC_COUNTER_BUFFERS, GL_MAX_FRAGMENT_ATOMIC_COUNTER_BUFFERS,
                               GL_MAX_COMPUTE_ATOMIC_COUNTER_BUFFERS}) {
        reported = -1;
        MG_Impl::GLImpl::GetIntegerv(pname, &reported);
        EXPECT_EQ(reported, static_cast<GLint>(Transpiler::MAX_ATOMIC_COUNTER_BUFFERS_PER_STAGE)) << "pname " << pname;
    }
    EXPECT_EQ(MG_Impl::GLImpl::GetError(), GL_NO_ERROR);

    // glBindBufferBase sets the GENERIC binding point too (GL 4.6 6.1.1), and this is the one
    // indexed-buffer family whose non-indexed query had no case.
    reported = -1;
    MG_Impl::GLImpl::GetIntegerv(GL_ATOMIC_COUNTER_BUFFER_BINDING, &reported);
    EXPECT_EQ(reported, 0);
    EXPECT_EQ(MG_Impl::GLImpl::GetError(), GL_NO_ERROR);

    GLuint buffer = 0;
    MG_Impl::GLImpl::GenBuffers(1, &buffer);
    MG_Impl::GLImpl::BindBuffer(GL_ATOMIC_COUNTER_BUFFER, buffer);
    MG_Impl::GLImpl::BufferData(GL_ATOMIC_COUNTER_BUFFER, 64, nullptr, GL_STATIC_DRAW);
    MG_Impl::GLImpl::BindBufferBase(GL_ATOMIC_COUNTER_BUFFER, 2, buffer);
    MG_Impl::GLImpl::GetIntegerv(GL_ATOMIC_COUNTER_BUFFER_BINDING, &reported);
    EXPECT_EQ(static_cast<GLuint>(reported), buffer);
    EXPECT_EQ(MG_Impl::GLImpl::GetError(), GL_NO_ERROR);

    // The advertised ceiling is also the one glBindBufferBase and the indexed getter enforce.
    // A limit nothing validates against is how these tables drifted apart in the first place:
    // the binding-point ARRAY is 36 deep, and it used to be that number an application saw.
    constexpr GLuint pastLastBinding = static_cast<GLuint>(Transpiler::MAX_ATOMIC_COUNTER_BUFFER_BINDINGS);
    MG_Impl::GLImpl::BindBufferBase(GL_ATOMIC_COUNTER_BUFFER, pastLastBinding, buffer);
    EXPECT_EQ(MG_Impl::GLImpl::GetError(), static_cast<GLenum>(GL_INVALID_VALUE));
    MG_Impl::GLImpl::GetIntegeri_v(GL_ATOMIC_COUNTER_BUFFER_BINDING, pastLastBinding, &reported);
    EXPECT_EQ(MG_Impl::GLImpl::GetError(), static_cast<GLenum>(GL_INVALID_VALUE));

    // ...and the shading language has to expand the same numbers. Each array is sized by a
    // built-in constant and indexed at its last element with a literal, so the stage only
    // compiles when that constant is at least what glGetIntegerv just reported - which it was
    // not while the resource table said one.
    const String lastBinding = std::to_string(Transpiler::MAX_ATOMIC_COUNTER_BUFFER_BINDINGS - 1);
    const String lastBuffer = std::to_string(Transpiler::MAX_ATOMIC_COUNTER_BUFFERS_PER_STAGE - 1);
    const String source = R"(#version 430 core
out vec4 color;
int mgBindings[gl_MaxAtomicCounterBindings];
int mgCombinedBuffers[gl_MaxCombinedAtomicCounterBuffers];
int mgFragmentBuffers[gl_MaxFragmentAtomicCounterBuffers];
layout(binding = )" + lastBinding +
                          R"(, offset = 0) uniform atomic_uint mgCounter;
void main() {
    color = vec4(float(mgBindings[)" +
                          lastBinding + R"(] + mgCombinedBuffers[)" + lastBuffer + R"(] + mgFragmentBuffers[)" +
                          lastBuffer + R"(] + int(atomicCounterIncrement(mgCounter))));
}
)";
    auto compiled = MG_Util::ShaderTranspiler::ShaderCompiler::CompileShader({
        .shaderType = GL_FRAGMENT_SHADER,
        .sourceStr = source,
    });
    EXPECT_TRUE(compiled) << (compiled ? "" : compiled.error().log);

    MG_Backend::pActiveBackendObject = Move(previousBackend);
    MG_State::pGLContext = Move(previousContext);
}

// Every per-stage atomic-counter limit follows the backend's per-stage STORAGE-BLOCK budget,
// because both backends serve a counter buffer as a lowered storage block in any stage: a stage
// with storage blocks gets counter buffers (up to the binding count) and a full buffer's worth of
// counters, a stage without gets 0 of both. glGetIntegerv and the gl_Max*AtomicCounter*
// constants must say the same thing (KHR-GL43.shader_atomic_counters.basic-glsl-built-in).
TEST(GetterSanity, AtomicCounterLimitsFollowTheStageStorageBlockBudget) {
    using namespace MobileGL;
    namespace Transpiler = MG_Util::ShaderTranspiler;

    auto previousContext = MG_State::pGLContext.Take();
    auto previousBackend = Move(MG_Backend::pActiveBackendObject);
    MG_State::pGLContext = MakeUnique<MG_State::GLState::GLContext>();
    MG_Backend::DynamicBackendParameters params{};
    params.MaxShaderStorageBufferBindings = 24;
    params.MaxCombinedShaderStorageBlocks = 24;
    params.MaxVertexShaderStorageBlocks = 4;
    params.MaxTessControlShaderStorageBlocks = 0;
    params.MaxTessEvaluationShaderStorageBlocks = 0;
    params.MaxGeometryShaderStorageBlocks = 2;
    params.MaxFragmentShaderStorageBlocks = 4;
    params.MaxComputeShaderStorageBlocks = 24;
    MG_Backend::pActiveBackendObject = MakeUnique<DynamicParameterBackend>(params);

    const GLint fullBuffer = static_cast<GLint>(Transpiler::MAX_ATOMIC_COUNTER_BUFFER_SIZE / 4);
    const struct {
        GLenum buffersPname;
        GLenum countersPname;
        GLint buffers;
        GLint counters;
        const char* buffersConstant;
        const char* countersConstant;
    } expected[] = {
        {GL_MAX_VERTEX_ATOMIC_COUNTER_BUFFERS, GL_MAX_VERTEX_ATOMIC_COUNTERS, 4, fullBuffer,
         "gl_MaxVertexAtomicCounterBuffers", "gl_MaxVertexAtomicCounters"},
        {GL_MAX_TESS_CONTROL_ATOMIC_COUNTER_BUFFERS, GL_MAX_TESS_CONTROL_ATOMIC_COUNTERS, 0, 0,
         "gl_MaxTessControlAtomicCounterBuffers", "gl_MaxTessControlAtomicCounters"},
        {GL_MAX_TESS_EVALUATION_ATOMIC_COUNTER_BUFFERS, GL_MAX_TESS_EVALUATION_ATOMIC_COUNTERS, 0, 0,
         "gl_MaxTessEvaluationAtomicCounterBuffers", "gl_MaxTessEvaluationAtomicCounters"},
        {GL_MAX_GEOMETRY_ATOMIC_COUNTER_BUFFERS, GL_MAX_GEOMETRY_ATOMIC_COUNTERS, 2, fullBuffer,
         "gl_MaxGeometryAtomicCounterBuffers", "gl_MaxGeometryAtomicCounters"},
        {GL_MAX_FRAGMENT_ATOMIC_COUNTER_BUFFERS, GL_MAX_FRAGMENT_ATOMIC_COUNTERS, 4, fullBuffer,
         "gl_MaxFragmentAtomicCounterBuffers", "gl_MaxFragmentAtomicCounters"},
        {GL_MAX_COMPUTE_ATOMIC_COUNTER_BUFFERS, GL_MAX_COMPUTE_ATOMIC_COUNTERS,
         static_cast<GLint>(Transpiler::MAX_ATOMIC_COUNTER_BUFFER_BINDINGS), fullBuffer,
         "gl_MaxComputeAtomicCounterBuffers", "gl_MaxComputeAtomicCounters"},
        // The combined pair: the stage sum (4 + 2 + 4 + 8 buffers), bounded by the combined
        // storage-block budget the lowered blocks draw from.
        {GL_MAX_COMBINED_ATOMIC_COUNTER_BUFFERS, GL_MAX_COMBINED_ATOMIC_COUNTERS, 18, 4 * fullBuffer,
         "gl_MaxCombinedAtomicCounterBuffers", "gl_MaxCombinedAtomicCounters"},
    };
    String checks;
    for (const auto& limit : expected) {
        GLint reported = -1;
        MG_Impl::GLImpl::GetIntegerv(limit.buffersPname, &reported);
        EXPECT_EQ(reported, limit.buffers) << limit.buffersConstant;
        reported = -1;
        MG_Impl::GLImpl::GetIntegerv(limit.countersPname, &reported);
        EXPECT_EQ(reported, limit.counters) << limit.countersConstant;
        // A negative array size is a compile error, so each line compiles only while the
        // constant expands to exactly the number glGetIntegerv answers.
        checks += "int mg_" + String(limit.buffersConstant) + "[" + limit.buffersConstant +
                  " == " + std::to_string(limit.buffers) + " ? 1 : -1];\n";
        checks += "int mg_" + String(limit.countersConstant) + "[" + limit.countersConstant +
                  " == " + std::to_string(limit.counters) + " ? 1 : -1];\n";
    }
    EXPECT_EQ(MG_Impl::GLImpl::GetError(), GL_NO_ERROR);

    const String source = "#version 430 core\nout vec4 color;\n" + checks + "void main() { color = vec4(1.0); }\n";
    auto compiled = MG_Util::ShaderTranspiler::ShaderCompiler::CompileShader({
        .shaderType = GL_FRAGMENT_SHADER,
        .sourceStr = source,
    });
    EXPECT_TRUE(compiled) << (compiled ? "" : compiled.error().log);

    MG_Backend::pActiveBackendObject = Move(previousBackend);
    MG_State::pGLContext = Move(previousContext);
}

// KHR-GL43.compute_shader.max: the test queries every GL_MAX_COMPUTE_* value through the API and
// then makes a compute shader compare the matching gl_MaxCompute* constant against it. The two
// used to be independent tables and gl_MaxComputeWorkGroupSize.z disagreed - glslang compiled
// against a permissive 1024 while the context advertises the 64 the GL 4.6 minimum (and every ES
// driver) reports.
TEST(GetterSanity, ComputeWorkGroupQueriesMatchShaderCompilerLimits) {
    using namespace MobileGL;

    auto previousContext = MG_State::pGLContext.Take();
    auto previousBackend = Move(MG_Backend::pActiveBackendObject);
    MG_State::pGLContext = MakeUnique<MG_State::GLState::GLContext>();
    MG_Backend::pActiveBackendObject = MakeUnique<DynamicParameterBackend>(MG_Backend::DynamicBackendParameters{});

    GLint size[3] = {0, 0, 0};
    GLint count[3] = {0, 0, 0};
    for (GLuint index = 0; index < 3; ++index) {
        MG_Impl::GLImpl::GetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_SIZE, index, &size[index]);
        MG_Impl::GLImpl::GetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_COUNT, index, &count[index]);
    }
    EXPECT_EQ(MG_Impl::GLImpl::GetError(), GL_NO_ERROR);

    // The compile runs against a captured env, exactly as the pipeline's does. That is the whole
    // invariant: the env holds the same floored driver answer GetIntegeri_v just returned, so the
    // resource table and the query agree BY CONSTRUCTION rather than by two tables happening to
    // carry the same literals.
    const auto env = MG_Util::ShaderTranspiler::CaptureCompileEnv();
    for (GLuint index = 0; index < 3; ++index) {
        EXPECT_EQ(static_cast<GLint>(env->maxComputeWorkGroupSize[index]), size[index]) << "index " << index;
        EXPECT_EQ(static_cast<GLint>(env->maxComputeWorkGroupCount[index]), count[index]) << "index " << index;
    }

    // A negative array size is a compile error, so the stage only compiles when EVERY component
    // of both built-in constants equals what the query above reported. Two-sided by construction:
    // a resource table that is too permissive fails it exactly like one that is too tight.
    const String source =
        R"(#version 430 core
layout(local_size_x = 1) in;
const int mgAgree = (gl_MaxComputeWorkGroupSize == ivec3()" +
        std::to_string(size[0]) + ", " + std::to_string(size[1]) + ", " + std::to_string(size[2]) + R"() &&
                     gl_MaxComputeWorkGroupCount == ivec3()" +
        std::to_string(count[0]) + ", " + std::to_string(count[1]) + ", " + std::to_string(count[2]) + R"()) ? 1 : -1;
int mgProbe[mgAgree];
void main() {
    mgProbe[0] = 0;
}
)";
    auto compiled = MG_Util::ShaderTranspiler::ShaderCompiler::CompileShader({
        .shaderType = GL_COMPUTE_SHADER,
        .sourceStr = source,
        .env = env.get(),
    });
    EXPECT_TRUE(compiled) << (compiled ? "" : compiled.error().log);

    // The z ceiling is also what glslang checks a declared local_size_z against, so it has to
    // reject one invocation past the advertised limit and accept the limit itself.
    const String atLimit =
        "#version 430 core\nlayout(local_size_z = " + std::to_string(size[2]) + ") in;\nvoid main() {}\n";
    const String pastLimit =
        "#version 430 core\nlayout(local_size_z = " + std::to_string(size[2] + 1) + ") in;\nvoid main() {}\n";
    EXPECT_TRUE(MG_Util::ShaderTranspiler::ShaderCompiler::CompileShader({
        .shaderType = GL_COMPUTE_SHADER,
        .sourceStr = atLimit,
        .env = env.get(),
    }));
    EXPECT_FALSE(MG_Util::ShaderTranspiler::ShaderCompiler::CompileShader({
        .shaderType = GL_COMPUTE_SHADER,
        .sourceStr = pastLimit,
        .env = env.get(),
    }));

    MG_Backend::pActiveBackendObject = Move(previousBackend);
    MG_State::pGLContext = Move(previousContext);
}

// THE invariant every KHR-GL45.limits.* case checks, in one place. When the conformance table
// gives a limit both a glGetIntegerv pname and a GLSL built-in constant, it reads the query and
// then compiles a shader that writes the built-in into an SSBO and demands EXACT equality - so a
// limit answered from two unreconciled tables fails the SECOND half of the case, with a message
// about a number rather than about the two tables. Seven of them did: gl_MaxVertexAttribs said 64
// against a query of 32, gl_MaxDrawBuffers 32 against 8, gl_MaxCombinedTextureImageUnits 80
// against 96, gl_MaxVaryingComponents 60 against 64, gl_MaxCombinedShaderOutputResources 8
// against 29.
//
// KEEP THIS TABLE GROWING. Every pname added to GL_Getter that also has a gl_Max* built-in
// belongs here; that is what stops the next one from drifting.
TEST(GetterSanity, EveryLimitWithABuiltinAgreesWithItsQuery) {
    using namespace MobileGL;

    auto previousContext = MG_State::pGLContext.Take();
    auto previousBackend = Move(MG_Backend::pActiveBackendObject);
    MG_State::pGLContext = MakeUnique<MG_State::GLState::GLContext>();
    // Distinct non-zero image-uniform limits, so the per-stage pairs below cannot agree by both
    // falling back to the same default.
    MG_Backend::DynamicBackendParameters params;
    params.MaxVertexImageUniforms = 1;
    params.MaxTessControlImageUniforms = 2;
    params.MaxTessEvaluationImageUniforms = 3;
    params.MaxGeometryImageUniforms = 4;
    params.MaxFragmentImageUniforms = 5;
    params.MaxComputeImageUniforms = 6;
    params.MaxCombinedImageUniforms = 7;
    MG_Backend::pActiveBackendObject = MakeUnique<DynamicParameterBackend>(params, BackendType::DirectGLES);

    struct LimitPair {
        GLenum pname;
        const char* builtin;
    };
    const LimitPair pairs[] = {
        {GL_MAX_VERTEX_ATTRIBS, "gl_MaxVertexAttribs"},
        {GL_MAX_VERTEX_UNIFORM_COMPONENTS, "gl_MaxVertexUniformComponents"},
        {GL_MAX_VERTEX_UNIFORM_VECTORS, "gl_MaxVertexUniformVectors"},
        {GL_MAX_VERTEX_OUTPUT_COMPONENTS, "gl_MaxVertexOutputComponents"},
        {GL_MAX_VARYING_COMPONENTS, "gl_MaxVaryingComponents"},
        {GL_MAX_VARYING_VECTORS, "gl_MaxVaryingVectors"},
        {GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS, "gl_MaxVertexTextureImageUnits"},
        {GL_MAX_TEXTURE_IMAGE_UNITS, "gl_MaxTextureImageUnits"},
        {GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, "gl_MaxCombinedTextureImageUnits"},
        {GL_MAX_FRAGMENT_UNIFORM_COMPONENTS, "gl_MaxFragmentUniformComponents"},
        {GL_MAX_FRAGMENT_UNIFORM_VECTORS, "gl_MaxFragmentUniformVectors"},
        {GL_MAX_FRAGMENT_INPUT_COMPONENTS, "gl_MaxFragmentInputComponents"},
        {GL_MAX_DRAW_BUFFERS, "gl_MaxDrawBuffers"},
        {GL_MAX_IMAGE_UNITS, "gl_MaxImageUnits"},
        {GL_MAX_VERTEX_IMAGE_UNIFORMS, "gl_MaxVertexImageUniforms"},
        {GL_MAX_TESS_CONTROL_IMAGE_UNIFORMS, "gl_MaxTessControlImageUniforms"},
        {GL_MAX_TESS_EVALUATION_IMAGE_UNIFORMS, "gl_MaxTessEvaluationImageUniforms"},
        {GL_MAX_GEOMETRY_IMAGE_UNIFORMS, "gl_MaxGeometryImageUniforms"},
        {GL_MAX_FRAGMENT_IMAGE_UNIFORMS, "gl_MaxFragmentImageUniforms"},
        {GL_MAX_COMPUTE_IMAGE_UNIFORMS, "gl_MaxComputeImageUniforms"},
        {GL_MAX_COMBINED_IMAGE_UNIFORMS, "gl_MaxCombinedImageUniforms"},
        // The SAME token (0x8F39) under two spellings, and the two glslang fields behind them
        // must therefore carry the same value.
        {GL_MAX_COMBINED_IMAGE_UNITS_AND_FRAGMENT_OUTPUTS, "gl_MaxCombinedImageUnitsAndFragmentOutputs"},
        {GL_MAX_COMBINED_SHADER_OUTPUT_RESOURCES, "gl_MaxCombinedShaderOutputResources"},
        {GL_MAX_CLIP_DISTANCES, "gl_MaxClipDistances"},
        {GL_MAX_CULL_DISTANCES, "gl_MaxCullDistances"},
        {GL_MAX_COMBINED_CLIP_AND_CULL_DISTANCES, "gl_MaxCombinedClipAndCullDistances"},
        {GL_MAX_SAMPLES, "gl_MaxSamples"},
        {GL_MIN_PROGRAM_TEXEL_OFFSET, "gl_MinProgramTexelOffset"},
        {GL_MAX_PROGRAM_TEXEL_OFFSET, "gl_MaxProgramTexelOffset"},
        {GL_MAX_GEOMETRY_INPUT_COMPONENTS, "gl_MaxGeometryInputComponents"},
        {GL_MAX_GEOMETRY_OUTPUT_COMPONENTS, "gl_MaxGeometryOutputComponents"},
        {GL_MAX_GEOMETRY_TEXTURE_IMAGE_UNITS, "gl_MaxGeometryTextureImageUnits"},
        {GL_MAX_GEOMETRY_OUTPUT_VERTICES, "gl_MaxGeometryOutputVertices"},
        {GL_MAX_GEOMETRY_TOTAL_OUTPUT_COMPONENTS, "gl_MaxGeometryTotalOutputComponents"},
        {GL_MAX_GEOMETRY_UNIFORM_COMPONENTS, "gl_MaxGeometryUniformComponents"},
        {GL_MAX_PATCH_VERTICES, "gl_MaxPatchVertices"},
        {GL_MAX_TESS_GEN_LEVEL, "gl_MaxTessGenLevel"},
        {GL_MAX_TESS_CONTROL_INPUT_COMPONENTS, "gl_MaxTessControlInputComponents"},
        {GL_MAX_TESS_CONTROL_OUTPUT_COMPONENTS, "gl_MaxTessControlOutputComponents"},
        {GL_MAX_TESS_CONTROL_TEXTURE_IMAGE_UNITS, "gl_MaxTessControlTextureImageUnits"},
        {GL_MAX_TESS_CONTROL_UNIFORM_COMPONENTS, "gl_MaxTessControlUniformComponents"},
        {GL_MAX_TESS_CONTROL_TOTAL_OUTPUT_COMPONENTS, "gl_MaxTessControlTotalOutputComponents"},
        {GL_MAX_TESS_EVALUATION_INPUT_COMPONENTS, "gl_MaxTessEvaluationInputComponents"},
        {GL_MAX_TESS_EVALUATION_OUTPUT_COMPONENTS, "gl_MaxTessEvaluationOutputComponents"},
        {GL_MAX_TESS_EVALUATION_TEXTURE_IMAGE_UNITS, "gl_MaxTessEvaluationTextureImageUnits"},
        {GL_MAX_TESS_EVALUATION_UNIFORM_COMPONENTS, "gl_MaxTessEvaluationUniformComponents"},
        {GL_MAX_TESS_PATCH_COMPONENTS, "gl_MaxTessPatchComponents"},
        {GL_MAX_TRANSFORM_FEEDBACK_BUFFERS, "gl_MaxTransformFeedbackBuffers"},
        {GL_MAX_TRANSFORM_FEEDBACK_INTERLEAVED_COMPONENTS, "gl_MaxTransformFeedbackInterleavedComponents"},
        // gl_MaxAtomicCounterBindings is glslang's name for the binding count; the GL spelling is
        // GL_MAX_ATOMIC_COUNTER_BUFFER_BINDINGS.
        {GL_MAX_ATOMIC_COUNTER_BUFFER_BINDINGS, "gl_MaxAtomicCounterBindings"},
        {GL_MAX_ATOMIC_COUNTER_BUFFER_SIZE, "gl_MaxAtomicCounterBufferSize"},
    };

    // The compile runs against a captured env, exactly as the pipeline's does - that is what
    // makes "the resource table" mean the same thing here as it does in production.
    const auto env = MG_Util::ShaderTranspiler::CaptureCompileEnv();
    for (const LimitPair& pair : pairs) {
        GLint reported = -424242;
        MG_Impl::GLImpl::GetIntegerv(pair.pname, &reported);
        EXPECT_EQ(MG_Impl::GLImpl::GetError(), GL_NO_ERROR) << pair.builtin << "'s pname is not answerable at all";

        // A negative array size is a compile error, so the stage only compiles when the built-in
        // equals what the query just reported. Two-sided by construction: a resource table that
        // is too permissive fails it exactly like one that is too tight. One shader per pair, so
        // a failure names the limit instead of reporting "something disagreed".
        const String source = String("#version 460 core\nout vec4 mgColor;\nconst int mgAgree = (") + pair.builtin +
                              " == " + std::to_string(reported) +
                              ") ? 1 : -1;\nint mgProbe[mgAgree];\nvoid main() { mgProbe[0] = 0; mgColor = "
                              "vec4(float(mgProbe[0])); }\n";
        auto compiled = MG_Util::ShaderTranspiler::ShaderCompiler::CompileShader({
            .shaderType = GL_FRAGMENT_SHADER,
            .sourceStr = source,
            .env = env.get(),
        });
        EXPECT_TRUE(compiled) << pair.builtin << " does not equal glGetIntegerv's " << reported << ":\n"
                              << (compiled ? String() : compiled.error().log);
    }

    MG_Backend::pActiveBackendObject = Move(previousBackend);
    MG_State::pGLContext = Move(previousContext);
}

// GL_MAX_ELEMENT_INDEX is 64-bit state whose required value (2^32-1) does not fit a GLint, so it
// needs its own case in BOTH widths: the 64-bit query has to answer 4294967295 and the 32-bit one
// has to saturate, per the GL state-query conversion rules. It used to be a single `1024 * 1024;
// // TODO` in the 32-bit table, and glGetInteger64v - which is how the conformance suite reads it
// - widened that.
TEST(GetterSanity, MaxElementIndexIsTheFull32BitIndexCeiling) {
    using namespace MobileGL;

    auto previousContext = MG_State::pGLContext.Take();
    auto previousBackend = Move(MG_Backend::pActiveBackendObject);
    MG_State::pGLContext = MakeUnique<MG_State::GLState::GLContext>();
    MG_Backend::pActiveBackendObject = MakeUnique<DynamicParameterBackend>(MG_Backend::DynamicBackendParameters{});

    GLint64 wide = -1;
    MG_Impl::GLImpl::GetInteger64v(GL_MAX_ELEMENT_INDEX, &wide);
    EXPECT_EQ(wide, static_cast<GLint64>(0xFFFFFFFFLL));
    EXPECT_EQ(MG_Impl::GLImpl::GetError(), GL_NO_ERROR);

    GLint narrow = -1;
    MG_Impl::GLImpl::GetIntegerv(GL_MAX_ELEMENT_INDEX, &narrow);
    EXPECT_EQ(narrow, INT32_MAX) << "the 32-bit query must saturate, not truncate or wrap";
    EXPECT_EQ(MG_Impl::GLImpl::GetError(), GL_NO_ERROR);

    MG_Backend::pActiveBackendObject = Move(previousBackend);
    MG_State::pGLContext = Move(previousContext);
}

// GL 4.6 core table 23.53 gives GL_MAX_SAMPLES a minimum of four and the three per-category
// ceilings a minimum of ONE. Flooring the latter at four is the advertised-caps lie that made
// KHR-GL46.sample_variables.mask.rgba8i run at all: the frontend promised four integer samples,
// the backend clamped the realized allocation to the one the driver can back, and the application
// wrote per-sample data it could never read.
TEST(GetterSanity, PerCategoryMultisampleCeilingsAreProbedRatherThanFlooredAtFour) {
    using namespace MobileGL;

    auto previousContext = MG_State::pGLContext.Take();
    auto previousBackend = Move(MG_Backend::pActiveBackendObject);
    MG_State::pGLContext = MakeUnique<MG_State::GLState::GLContext>();

    MG_Backend::DynamicBackendParameters params;
    params.MaxSamples = 4;
    params.MaxColorTextureSamples = 4;
    params.MaxDepthTextureSamples = 2;
    params.MaxIntegerSamples = 1;
    MG_Backend::pActiveBackendObject = MakeUnique<DynamicParameterBackend>(params);

    GLint reported = -1;
    MG_Impl::GLImpl::GetIntegerv(GL_MAX_INTEGER_SAMPLES, &reported);
    EXPECT_EQ(reported, 1) << "an integer multisample texture is backed by one sample here, and "
                              "saying otherwise is what the application allocates against";
    MG_Impl::GLImpl::GetIntegerv(GL_MAX_DEPTH_TEXTURE_SAMPLES, &reported);
    EXPECT_EQ(reported, 2);
    MG_Impl::GLImpl::GetIntegerv(GL_MAX_COLOR_TEXTURE_SAMPLES, &reported);
    EXPECT_EQ(reported, 4);
    // ...while GL_MAX_SAMPLES keeps its floor of four, which is the one the spec really requires.
    params.MaxSamples = 1;
    MG_Backend::pActiveBackendObject = MakeUnique<DynamicParameterBackend>(params);
    MG_Impl::GLImpl::GetIntegerv(GL_MAX_SAMPLES, &reported);
    EXPECT_EQ(reported, 4);
    EXPECT_EQ(MG_Impl::GLImpl::GetError(), GL_NO_ERROR);

    MG_Backend::pActiveBackendObject = Move(previousBackend);
    MG_State::pGLContext = Move(previousContext);
}

// GL_ARB_cull_distance below #version 450, which is the band the conformance suite actually
// compiles in: cull_distance.coverage emits its compute shader at "#version 420 core" with
// `#extension GL_ARB_cull_distance : require` and reads gl_MaxCullDistances. Registering the
// extension name alone was not enough - `require` started succeeding while the constants stayed
// gated on 450, so the shader traded one error for another.
//
// The three cases below are the whole contract: the macro must be true exactly where the feature
// is, the constants must exist under the extension, and using the feature WITHOUT the extension
// must still fail (otherwise the gate is decorative).
TEST(ShaderCompilerSanity, ArbCullDistanceIsUsableBelow450) {
    using namespace MobileGL;

    auto previousContext = MG_State::pGLContext.Take();
    auto previousBackend = Move(MG_Backend::pActiveBackendObject);
    MG_State::pGLContext = MakeUnique<MG_State::GLState::GLContext>();
    MG_Backend::pActiveBackendObject = MakeUnique<DynamicParameterBackend>(MG_Backend::DynamicBackendParameters{});
    const auto env = MG_Util::ShaderTranspiler::CaptureCompileEnv();

    const auto compileFragment = [&env](const String& source) {
        return MG_Util::ShaderTranspiler::ShaderCompiler::CompileShader({
            .shaderType = GL_FRAGMENT_SHADER,
            .sourceStr = source,
            .env = env.get(),
        });
    };

    // The coverage shader's shape, reduced to a fragment stage: require the extension, then read
    // the constant it brings.
    const String withExtension = R"(#version 420 core
#extension GL_ARB_cull_distance : require
out vec4 mgColor;
void main() { mgColor = vec4(float(gl_MaxCullDistances + gl_MaxCombinedClipAndCullDistances)); }
)";
    auto extensionCompiled = compileFragment(withExtension);
    EXPECT_TRUE(extensionCompiled) << (extensionCompiled ? String() : extensionCompiled.error().log);

    // The macro has to agree with that, or the standard `#ifdef` probe lies in one direction or
    // the other. It is defined from 400 up, where the built-ins exist...
    const String macroProbe420 = R"(#version 420 core
out vec4 mgColor;
#ifndef GL_ARB_cull_distance
#error GL_ARB_cull_distance should be defined at 420
#endif
void main() { mgColor = vec4(0.0); }
)";
    auto macro420 = compileFragment(macroProbe420);
    EXPECT_TRUE(macro420) << (macro420 ? String() : macro420.error().log);

    // ...and NOT below it, where they do not. A shader whose `#ifdef GL_ARB_cull_distance` branch
    // reads gl_MaxCullDistances used to take that branch at 330 and fail to compile.
    const String macroProbe330 = R"(#version 330 core
out vec4 mgColor;
#ifdef GL_ARB_cull_distance
#error GL_ARB_cull_distance must not be advertised where the built-ins do not exist
#endif
void main() { mgColor = vec4(0.0); }
)";
    auto macro330 = compileFragment(macroProbe330);
    EXPECT_TRUE(macro330) << (macro330 ? String() : macro330.error().log);

    // The gate is real: below 450 the constants are reachable ONLY through the extension.
    const String withoutExtension = R"(#version 420 core
out vec4 mgColor;
void main() { mgColor = vec4(float(gl_MaxCullDistances)); }
)";
    EXPECT_FALSE(compileFragment(withoutExtension))
        << "gl_MaxCullDistances must require GL_ARB_cull_distance below #version 450";

    // ...and at 450 it is core, so no directive is needed.
    const String core450 = R"(#version 450 core
out vec4 mgColor;
void main() { mgColor = vec4(float(gl_MaxCullDistances)); }
)";
    auto coreCompiled = compileFragment(core450);
    EXPECT_TRUE(coreCompiled) << (coreCompiled ? String() : coreCompiled.error().log);

    MG_Backend::pActiveBackendObject = Move(previousBackend);
    MG_State::pGLContext = Move(previousContext);
}

// GL_EXT_shader_integer_mix (KHR-GL4x.shader_integer_mix.*): a 3.30 shader that requires the
// extension must see its macro and must be able to mix integer and boolean vectors under a
// boolean selector. Both backends carry the result: SPIR-V lowers the call to OpSelect, which
// ESSL 3.10+ and GLSL 4.50 print back as a core boolean mix.
TEST(ShaderCompilerSanity, ExtShaderIntegerMixIsUsableAt330) {
    using namespace MobileGL;

    auto previousContext = MG_State::pGLContext.Take();
    auto previousBackend = Move(MG_Backend::pActiveBackendObject);
    MG_State::pGLContext = MakeUnique<MG_State::GLState::GLContext>();
    MG_Backend::pActiveBackendObject = MakeUnique<DynamicParameterBackend>(MG_Backend::DynamicBackendParameters{});
    const auto env = MG_Util::ShaderTranspiler::CaptureCompileEnv();

    const auto compile = [&env](GLenum stage, const String& source) {
        return MG_Util::ShaderTranspiler::ShaderCompiler::CompileShader({
            .shaderType = stage,
            .sourceStr = source,
            .env = env.get(),
        });
    };

    const String defineProbe = R"(#version 330
#extension GL_EXT_shader_integer_mix: require
#if !defined GL_EXT_shader_integer_mix
#  error GL_EXT_shader_integer_mix is not defined
#elif GL_EXT_shader_integer_mix != 1
#  error GL_EXT_shader_integer_mix is not equal to 1
#endif
void main(void) { gl_Position = vec4(0); }
)";
    auto define = compile(GL_VERTEX_SHADER, defineProbe);
    EXPECT_TRUE(define) << (define ? String() : define.error().log);

    const String mixes = R"(#version 330
#extension GL_EXT_shader_integer_mix: enable
uniform ivec4 a; uniform ivec4 b; uniform uvec4 c; uniform uvec4 d; uniform bvec4 sel;
flat out ivec4 i; flat out uvec4 u; flat out ivec4 bo;
void main(void) {
    i = mix(a, b, sel);
    u = mix(c, d, sel);
    bo = ivec4(mix(bvec4(a), bvec4(b), sel));
    gl_Position = vec4(0);
}
)";
    auto mixed = compile(GL_VERTEX_SHADER, mixes);
    EXPECT_TRUE(mixed) << (mixed ? String() : mixed.error().log);

    MG_Backend::pActiveBackendObject = Move(previousBackend);
    MG_State::pGLContext = Move(previousContext);
}

TEST(GetterSanity, ReportsKhrSubgroupDynamicParameters) {
    using namespace MobileGL;

    MG_State::pGLContext = MakeUnique<MG_State::GLState::GLContext>();

    MG_Backend::DynamicBackendParameters params;
    params.SubgroupSize = 32;
    params.SubgroupSupportedStages = GL_VERTEX_SHADER_BIT | GL_FRAGMENT_SHADER_BIT | GL_COMPUTE_SHADER_BIT;
    params.SubgroupSupportedFeatures = GL_SUBGROUP_FEATURE_BASIC_BIT_KHR | GL_SUBGROUP_FEATURE_ARITHMETIC_BIT_KHR |
                                       GL_SUBGROUP_FEATURE_CLUSTERED_BIT_KHR | GL_SUBGROUP_FEATURE_QUAD_BIT_KHR;
    params.SubgroupQuadOperationsInAllStages = true;
    MG_Backend::pActiveBackendObject = MakeUnique<DynamicParameterBackend>(params);

    GLint intValue = 0;
    MG_Impl::GLImpl::GetIntegerv(GL_SUBGROUP_SIZE_KHR, &intValue);
    EXPECT_EQ(intValue, 32);
    MG_Impl::GLImpl::GetIntegerv(GL_SUBGROUP_SUPPORTED_STAGES_KHR, &intValue);
    EXPECT_EQ(intValue, static_cast<GLint>(params.SubgroupSupportedStages));
    MG_Impl::GLImpl::GetIntegerv(GL_SUBGROUP_SUPPORTED_FEATURES_KHR, &intValue);
    EXPECT_EQ(intValue, static_cast<GLint>(params.SubgroupSupportedFeatures));
    MG_Impl::GLImpl::GetIntegerv(GL_SUBGROUP_QUAD_ALL_STAGES_KHR, &intValue);
    EXPECT_EQ(intValue, GL_TRUE);

    GLint64 int64Value = 0;
    MG_Impl::GLImpl::GetInteger64v(GL_SUBGROUP_SUPPORTED_FEATURES_KHR, &int64Value);
    EXPECT_EQ(int64Value, static_cast<GLint64>(params.SubgroupSupportedFeatures));
    EXPECT_EQ(MG_Impl::GLImpl::GetError(), GL_NO_ERROR);

    MG_Backend::pActiveBackendObject.reset();
    MG_State::pGLContext.reset();
}

























// The image half of the same question, which the sampler form above deliberately answers
// Unknown. It decides the format of the placeholder descriptor an UNBOUND image unit gets, and a
// `writeonly` declaration carries no format qualifier for it to fall back on - so an Unknown here
// is a lost draw, not a cosmetic gap.




TEST(RenderStateSanity, ProvokingVertexUpdatesStateAndValidatesEnum) {
    using namespace MobileGL;

    MG_State::pGLContext = MakeUnique<MG_State::GLState::GLContext>();
    MG_Backend::pActiveBackendObject = MakeUnique<MG_Backend::DirectGLES::BackendObject_DirectGLES>();

    GLint mode = 0;
    MG_Impl::GLImpl::GetIntegerv(GL_PROVOKING_VERTEX, &mode);
    EXPECT_EQ(mode, GL_LAST_VERTEX_CONVENTION);

    const Uint initialVersion = MG_State::pGLContext->GetRenderStateParametersVersion();
    MG_Impl::GLImpl::ProvokingVertex(GL_FIRST_VERTEX_CONVENTION);
    MG_Impl::GLImpl::GetIntegerv(GL_PROVOKING_VERTEX, &mode);
    EXPECT_EQ(mode, GL_FIRST_VERTEX_CONVENTION);
    EXPECT_GT(MG_State::pGLContext->GetRenderStateParametersVersion(), initialVersion);

    const Uint updatedVersion = MG_State::pGLContext->GetRenderStateParametersVersion();
    MG_Impl::GLImpl::ProvokingVertex(GL_FIRST_VERTEX_CONVENTION);
    EXPECT_EQ(MG_State::pGLContext->GetRenderStateParametersVersion(), updatedVersion);

    MG_Impl::GLImpl::ProvokingVertex(GL_TRIANGLES);
    EXPECT_EQ(MG_Impl::GLImpl::GetError(), GL_INVALID_ENUM);
    MG_Impl::GLImpl::GetIntegerv(GL_PROVOKING_VERTEX, &mode);
    EXPECT_EQ(mode, GL_FIRST_VERTEX_CONVENTION);

    MG_Backend::pActiveBackendObject.reset();
    MG_State::pGLContext.reset();
}

TEST(LogSanity, UsesEnvOverrideForFilePath) {
    namespace fs = std::filesystem;

    MobileGL::MG_Util::Debug::Close();

    const fs::path logPath = fs::temp_directory_path() / "mobilegl-log-env-override-test.log";
    const std::string message = "mobilegl-log-env-override-regression";
    fs::remove(logPath);

    SetEnvVar("MOBILEGL_LOG_FILE_PATH", logPath.string().c_str());
    MobileGL::MG_Util::Debug::Log("INFO", ANDROID_LOG_INFO, "%s", message.c_str());
    MobileGL::MG_Util::Debug::Close();
    UnsetEnvVar("MOBILEGL_LOG_FILE_PATH");

    {
        // P6: the sink writes ONE FILE PER ROLE, so the base name is not itself a file. This
        // process logs on the main thread - the client role - so the line landed in the
        // client-derived path. In a pull build there is no split and the base IS the file.
        const fs::path readPath = logPath;
        std::ifstream logFile(readPath);
        ASSERT_TRUE(logFile.good());

        const std::string contents((std::istreambuf_iterator<char>(logFile)), std::istreambuf_iterator<char>());
        EXPECT_NE(contents.find(message), std::string::npos);
    }

    fs::remove(logPath);
}

// ---- Pure-state entry points: glHint / glPointParameter* / glPixelStoref / glGetDoublev -----------

TEST(RenderStateSanity, HintStoresAndReadsBack) {
    using namespace MobileGL;
    using namespace MobileGL::MG_Impl::GLImpl;
    MG_State::pGLContext = MakeUnique<MG_State::GLState::GLContext>();

    // Default is GL_DONT_CARE.
    GLint value = -1;
    GetIntegerv(GL_LINE_SMOOTH_HINT, &value);
    EXPECT_EQ(value, GL_DONT_CARE);

    // Each of the 4 core targets round-trips.
    Hint(GL_LINE_SMOOTH_HINT, GL_NICEST);
    Hint(GL_POLYGON_SMOOTH_HINT, GL_FASTEST);
    Hint(GL_TEXTURE_COMPRESSION_HINT, GL_NICEST);
    Hint(GL_FRAGMENT_SHADER_DERIVATIVE_HINT, GL_FASTEST);
    EXPECT_EQ(GetError(), GL_NO_ERROR);

    GetIntegerv(GL_LINE_SMOOTH_HINT, &value);
    EXPECT_EQ(value, GL_NICEST);
    GetIntegerv(GL_POLYGON_SMOOTH_HINT, &value);
    EXPECT_EQ(value, GL_FASTEST);
    GetIntegerv(GL_TEXTURE_COMPRESSION_HINT, &value);
    EXPECT_EQ(value, GL_NICEST);
    GetIntegerv(GL_FRAGMENT_SHADER_DERIVATIVE_HINT, &value);
    EXPECT_EQ(value, GL_FASTEST);

    // glGetBooleanv on a hint is always GL_TRUE (all hint enums are non-zero).
    GLboolean b = GL_FALSE;
    GetBooleanv(GL_LINE_SMOOTH_HINT, &b);
    EXPECT_EQ(b, GL_TRUE);

    // A compatibility-only target and a bad mode both raise GL_INVALID_ENUM and change nothing.
    Hint(GL_PERSPECTIVE_CORRECTION_HINT, GL_NICEST);
    EXPECT_EQ(GetError(), GL_INVALID_ENUM);
    Hint(GL_LINE_SMOOTH_HINT, GL_LINEAR);
    EXPECT_EQ(GetError(), GL_INVALID_ENUM);
    GetIntegerv(GL_LINE_SMOOTH_HINT, &value);
    EXPECT_EQ(value, GL_NICEST); // unchanged by the failed calls

    MG_State::pGLContext.reset();
}

TEST(RenderStateSanity, PointParameterStoresAndReadsBack) {
    using namespace MobileGL;
    using namespace MobileGL::MG_Impl::GLImpl;
    MG_State::pGLContext = MakeUnique<MG_State::GLState::GLContext>();

    // Defaults: fade threshold 1.0, coord origin GL_UPPER_LEFT.
    GLfloat f = -1.0f;
    GetFloatv(GL_POINT_FADE_THRESHOLD_SIZE, &f);
    EXPECT_FLOAT_EQ(f, 1.0f);
    GLint origin = -1;
    GetIntegerv(GL_POINT_SPRITE_COORD_ORIGIN, &origin);
    EXPECT_EQ(origin, GL_UPPER_LEFT);

    // Scalar float sets the fade threshold; GetFloatv keeps the fractional part, GetIntegerv rounds.
    PointParameterf(GL_POINT_FADE_THRESHOLD_SIZE, 2.5f);
    GetFloatv(GL_POINT_FADE_THRESHOLD_SIZE, &f);
    EXPECT_FLOAT_EQ(f, 2.5f);
    GLint fi = 0;
    GetIntegerv(GL_POINT_FADE_THRESHOLD_SIZE, &fi);
    EXPECT_EQ(fi, 3); // 2.5 rounds to nearest (to even or up; lround gives 3)

    // The v-form reads params[0]; the integer form sets the coord-origin enum.
    const GLint lowerLeft = GL_LOWER_LEFT;
    PointParameteriv(GL_POINT_SPRITE_COORD_ORIGIN, &lowerLeft);
    GetIntegerv(GL_POINT_SPRITE_COORD_ORIGIN, &origin);
    EXPECT_EQ(origin, GL_LOWER_LEFT);
    EXPECT_EQ(GetError(), GL_NO_ERROR);

    // Errors: negative fade -> GL_INVALID_VALUE; bad coord-origin -> GL_INVALID_ENUM; compat pname ->
    // GL_INVALID_ENUM. None change state.
    PointParameterf(GL_POINT_FADE_THRESHOLD_SIZE, -1.0f);
    EXPECT_EQ(GetError(), GL_INVALID_VALUE);
    PointParameteri(GL_POINT_SPRITE_COORD_ORIGIN, GL_FASTEST);
    EXPECT_EQ(GetError(), GL_INVALID_ENUM);
    PointParameterf(GL_POINT_SIZE_MIN, 0.0f);
    EXPECT_EQ(GetError(), GL_INVALID_ENUM);

    GetFloatv(GL_POINT_FADE_THRESHOLD_SIZE, &f);
    EXPECT_FLOAT_EQ(f, 2.5f); // unchanged
    GetIntegerv(GL_POINT_SPRITE_COORD_ORIGIN, &origin);
    EXPECT_EQ(origin, GL_LOWER_LEFT); // unchanged

    MG_State::pGLContext.reset();
}

TEST(RenderStateSanity, PixelStorefRoundsAndZeroTestsBooleans) {
    using namespace MobileGL;
    using namespace MobileGL::MG_Impl::GLImpl;
    MG_State::pGLContext = MakeUnique<MG_State::GLState::GLContext>();

    // Integer pname: round to nearest.
    PixelStoref(GL_UNPACK_ROW_LENGTH, 7.4f);
    GLint iv = 0;
    GetIntegerv(GL_UNPACK_ROW_LENGTH, &iv);
    EXPECT_EQ(iv, 7);
    PixelStoref(GL_UNPACK_ROW_LENGTH, 7.6f);
    GetIntegerv(GL_UNPACK_ROW_LENGTH, &iv);
    EXPECT_EQ(iv, 8);

    // Boolean pname: a fractional value must map to TRUE via a zero-test, NOT round-to-zero.
    PixelStoref(GL_PACK_SWAP_BYTES, 0.4f);
    GLboolean bv = GL_FALSE;
    GetBooleanv(GL_PACK_SWAP_BYTES, &bv);
    EXPECT_EQ(bv, GL_TRUE);
    PixelStoref(GL_PACK_SWAP_BYTES, 0.0f);
    GetBooleanv(GL_PACK_SWAP_BYTES, &bv);
    EXPECT_EQ(bv, GL_FALSE);

    // glPixelStoref matches glPixelStorei for an integer pname.
    PixelStorei(GL_PACK_ALIGNMENT, 8);
    GLint viaI = 0;
    GetIntegerv(GL_PACK_ALIGNMENT, &viaI);
    PixelStoref(GL_PACK_ALIGNMENT, 8.0f);
    GLint viaF = 0;
    GetIntegerv(GL_PACK_ALIGNMENT, &viaF);
    EXPECT_EQ(viaI, viaF);
    EXPECT_EQ(GetError(), GL_NO_ERROR);

    MG_State::pGLContext.reset();
}

TEST(RenderStateSanity, GetDoublevMatchesGetFloatvWidened) {
    using namespace MobileGL;
    using namespace MobileGL::MG_Impl::GLImpl;
    MG_State::pGLContext = MakeUnique<MG_State::GLState::GLContext>();

    // Single-component pname.
    PointParameterf(GL_POINT_FADE_THRESHOLD_SIZE, 2.5f);
    GLdouble d1[4] = {-1, -1, -1, -1};
    GetDoublev(GL_POINT_FADE_THRESHOLD_SIZE, d1);
    EXPECT_DOUBLE_EQ(d1[0], 2.5);
    EXPECT_DOUBLE_EQ(d1[1], -1.0); // second component untouched (1-component pname)

    // 2-component pname: GL_DEPTH_RANGE (default 0..1).
    GLdouble d2[2] = {-1, -1};
    GetDoublev(GL_DEPTH_RANGE, d2);
    EXPECT_DOUBLE_EQ(d2[0], 0.0);
    EXPECT_DOUBLE_EQ(d2[1], 1.0);

    // 4-component pname: GL_COLOR_CLEAR_VALUE (default 0,0,0,1) matches GetFloatv widened.
    GLfloat cf[4] = {};
    GetFloatv(GL_COLOR_CLEAR_VALUE, cf);
    GLdouble cd[4] = {};
    GetDoublev(GL_COLOR_CLEAR_VALUE, cd);
    for (int i = 0; i < 4; ++i)
        EXPECT_DOUBLE_EQ(cd[i], static_cast<GLdouble>(cf[i]));

    // Null params -> GL_INVALID_VALUE.
    GetDoublev(GL_DEPTH_RANGE, nullptr);
    EXPECT_EQ(GetError(), GL_INVALID_VALUE);

    MG_State::pGLContext.reset();
}

TEST(RenderStateSanity, ClampColorStoresAndReadsBack) {
    using namespace MobileGL;
    using namespace MobileGL::MG_Impl::GLImpl;
    MG_State::pGLContext = MakeUnique<MG_State::GLState::GLContext>();

    // Default GL_CLAMP_READ_COLOR is GL_FIXED_ONLY (NOT GL_TRUE/GL_FALSE). glGetIntegerv is the only
    // getter that faithfully round-trips the tri-state.
    GLint value = -1;
    GetIntegerv(GL_CLAMP_READ_COLOR, &value);
    EXPECT_EQ(value, GL_FIXED_ONLY);

    // All three legal clamp values round-trip.
    ClampColor(GL_CLAMP_READ_COLOR, GL_TRUE);
    EXPECT_EQ(GetError(), GL_NO_ERROR);
    GetIntegerv(GL_CLAMP_READ_COLOR, &value);
    EXPECT_EQ(value, GL_TRUE);

    ClampColor(GL_CLAMP_READ_COLOR, GL_FALSE);
    GetIntegerv(GL_CLAMP_READ_COLOR, &value);
    EXPECT_EQ(value, GL_FALSE);

    // GL_FIXED_ONLY MUST be accepted: the Khronos man page's Errors section wrongly omits it, but the
    // spec lists it as legal and it is the default. A man-page-faithful implementation would reject
    // this call -- this assertion is the guard against that regression.
    ClampColor(GL_CLAMP_READ_COLOR, GL_FIXED_ONLY);
    EXPECT_EQ(GetError(), GL_NO_ERROR);
    GetIntegerv(GL_CLAMP_READ_COLOR, &value);
    EXPECT_EQ(value, GL_FIXED_ONLY);

    // glGetBooleanv converts nonzero to GL_TRUE, so GL_FIXED_ONLY reads back as GL_TRUE (and cannot be
    // distinguished from GL_TRUE); only GL_FALSE reads GL_FALSE.
    GLboolean b = GL_FALSE;
    GetBooleanv(GL_CLAMP_READ_COLOR, &b);
    EXPECT_EQ(b, GL_TRUE);
    ClampColor(GL_CLAMP_READ_COLOR, GL_FALSE);
    GetBooleanv(GL_CLAMP_READ_COLOR, &b);
    EXPECT_EQ(b, GL_FALSE);

    // Errors leave state unchanged. A non-GL_CLAMP_READ_COLOR target (here GL_FRONT, standing in for
    // any illegal/compat target) and a bad clamp value both raise GL_INVALID_ENUM.
    ClampColor(GL_FRONT, GL_TRUE);
    EXPECT_EQ(GetError(), GL_INVALID_ENUM);
    ClampColor(GL_CLAMP_READ_COLOR, GL_NICEST);
    EXPECT_EQ(GetError(), GL_INVALID_ENUM);
    GetIntegerv(GL_CLAMP_READ_COLOR, &value);
    EXPECT_EQ(value, GL_FALSE); // unchanged by the failed calls

    MG_State::pGLContext.reset();
}

TEST(RenderStateSanity, PolygonModeStoresAndReadsBack) {
    using namespace MobileGL;
    using namespace MobileGL::MG_Impl::GLImpl;
    MG_State::pGLContext = MakeUnique<MG_State::GLState::GLContext>();

    // GL_POLYGON_MODE reports TWO values (front, back); default GL_FILL for both.
    GLint mode[2] = {-1, -1};
    GetIntegerv(GL_POLYGON_MODE, mode);
    EXPECT_EQ(mode[0], GL_FILL);
    EXPECT_EQ(mode[1], GL_FILL);

    // Core sets both faces together; each legal mode round-trips into both slots.
    PolygonMode(GL_FRONT_AND_BACK, GL_LINE);
    EXPECT_EQ(GetError(), GL_NO_ERROR);
    GetIntegerv(GL_POLYGON_MODE, mode);
    EXPECT_EQ(mode[0], GL_LINE);
    EXPECT_EQ(mode[1], GL_LINE);

    PolygonMode(GL_FRONT_AND_BACK, GL_POINT);
    GetIntegerv(GL_POLYGON_MODE, mode);
    EXPECT_EQ(mode[0], GL_POINT);
    EXPECT_EQ(mode[1], GL_POINT);

    // Core rejects separate faces: GL_FRONT/GL_BACK were removed in 3.1 core -> GL_INVALID_ENUM, no
    // state change. (Some desktop drivers leniently accept them; this guards against copying that.)
    PolygonMode(GL_FRONT, GL_FILL);
    EXPECT_EQ(GetError(), GL_INVALID_ENUM);
    PolygonMode(GL_BACK, GL_FILL);
    EXPECT_EQ(GetError(), GL_INVALID_ENUM);
    // A bad mode also raises GL_INVALID_ENUM.
    PolygonMode(GL_FRONT_AND_BACK, GL_LINEAR);
    EXPECT_EQ(GetError(), GL_INVALID_ENUM);

    GetIntegerv(GL_POLYGON_MODE, mode);
    EXPECT_EQ(mode[0], GL_POINT); // unchanged by the failed calls
    EXPECT_EQ(mode[1], GL_POINT);

    MG_State::pGLContext.reset();
}

TEST(RenderStateSanity, ColorMaskIndexedStoresAndReadsBack) {
    using namespace MobileGL;
    using namespace MobileGL::MG_Impl::GLImpl;
    constexpr GLuint kMaxDrawBuffers = MG_State::GLState::FramebufferObject::MAX_DRAW_BUFFERS;
    MG_State::pGLContext = MakeUnique<MG_State::GLState::GLContext>();

    // Default: every draw buffer's writemask is all-true.
    GLboolean b0[4] = {GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE};
    GetBooleanv(GL_COLOR_WRITEMASK, b0);
    EXPECT_EQ(b0[0], GL_TRUE);
    EXPECT_EQ(b0[1], GL_TRUE);
    EXPECT_EQ(b0[2], GL_TRUE);
    EXPECT_EQ(b0[3], GL_TRUE);
    GLboolean bi[4] = {GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE};
    GetBooleani_v(GL_COLOR_WRITEMASK, 3, bi);
    EXPECT_EQ(bi[0], GL_TRUE);
    EXPECT_EQ(bi[3], GL_TRUE);
    EXPECT_EQ(GetError(), GL_NO_ERROR);

    // glColorMaski sets ONLY the addressed draw buffer; buffer 0 stays untouched, and the non-indexed
    // glGetBooleanv still reports buffer 0.
    ColorMaski(2, GL_FALSE, GL_TRUE, GL_FALSE, GL_TRUE);
    EXPECT_EQ(GetError(), GL_NO_ERROR);
    GetBooleani_v(GL_COLOR_WRITEMASK, 2, bi);
    EXPECT_EQ(bi[0], GL_FALSE);
    EXPECT_EQ(bi[1], GL_TRUE);
    EXPECT_EQ(bi[2], GL_FALSE);
    EXPECT_EQ(bi[3], GL_TRUE);
    GetBooleanv(GL_COLOR_WRITEMASK, b0);
    EXPECT_EQ(b0[0], GL_TRUE);
    EXPECT_EQ(b0[1], GL_TRUE); // buffer 0 unchanged by ColorMaski(2, ...)

    // GLboolean coercion: any nonzero byte enables the component (NOT == GL_TRUE).
    ColorMaski(1, static_cast<GLboolean>(2), static_cast<GLboolean>(0), static_cast<GLboolean>(2),
               static_cast<GLboolean>(0));
    GetBooleani_v(GL_COLOR_WRITEMASK, 1, bi);
    EXPECT_EQ(bi[0], GL_TRUE);  // 2 -> TRUE
    EXPECT_EQ(bi[1], GL_FALSE); // 0 -> FALSE
    EXPECT_EQ(bi[2], GL_TRUE);
    EXPECT_EQ(bi[3], GL_FALSE);

    // glColorMask (non-indexed) broadcasts to EVERY draw buffer, overwriting the per-buffer masks.
    ColorMask(GL_FALSE, GL_FALSE, GL_TRUE, GL_TRUE);
    GetBooleani_v(GL_COLOR_WRITEMASK, 2, bi);
    EXPECT_EQ(bi[0], GL_FALSE);
    EXPECT_EQ(bi[2], GL_TRUE); // buffer 2 was overwritten by the broadcast
    GetBooleani_v(GL_COLOR_WRITEMASK, 1, bi);
    EXPECT_EQ(bi[0], GL_FALSE);
    EXPECT_EQ(bi[3], GL_TRUE);

    // Out-of-range index -> GL_INVALID_VALUE, no state change.
    ColorMaski(kMaxDrawBuffers, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    EXPECT_EQ(GetError(), GL_INVALID_VALUE);
    GetBooleani_v(GL_COLOR_WRITEMASK, 2, bi);
    EXPECT_EQ(bi[0], GL_FALSE); // unchanged (still the broadcast value)
    EXPECT_EQ(bi[2], GL_TRUE);

    MG_State::pGLContext.reset();
}

TEST(RenderStateSanity, PrimitiveRestartIndexStoresAndReadsBack) {
    using namespace MobileGL;
    using namespace MobileGL::MG_Impl::GLImpl;
    MG_State::pGLContext = MakeUnique<MG_State::GLState::GLContext>();

    // Default is 0.
    GLint value = -1;
    GetIntegerv(GL_PRIMITIVE_RESTART_INDEX, &value);
    EXPECT_EQ(value, 0);

    // Any GLuint round-trips and generates no error.
    PrimitiveRestartIndex(0xFFFFu);
    EXPECT_EQ(GetError(), GL_NO_ERROR);
    GetIntegerv(GL_PRIMITIVE_RESTART_INDEX, &value);
    EXPECT_EQ(value, 0xFFFF);

    // The full 32-bit range round-trips (read back as the same bit pattern).
    PrimitiveRestartIndex(0xFFFFFFFFu);
    GetIntegerv(GL_PRIMITIVE_RESTART_INDEX, &value);
    EXPECT_EQ(static_cast<GLuint>(value), 0xFFFFFFFFu);
    EXPECT_EQ(GetError(), GL_NO_ERROR);

    MG_State::pGLContext.reset();
}

// ---- DirectGLES readback driver-state shadows ----------------------------------------------------
// Regression coverage for the readback-path state-leak overhaul: the pixel-PBO
// binding cache, the framebuffer-binding shadow, the PACK pixel-store shadow and
// the scratch-FBO attachment shadow must (a) leave the driver in the documented
// resting state, (b) skip redundant GL calls, and (c) scrub correctly on
// deletion. All drive the real Managers.cpp implementations against a recording
// mock GLES table.
namespace {
    struct StateGuardCallLog {
        MobileGL::Vector<MobileGL::String> calls;

        MobileGL::SizeT Count(const MobileGL::String& prefix) const {
            MobileGL::SizeT n = 0;
            for (const auto& c : calls) {
                if (c.compare(0, prefix.size(), prefix) == 0) ++n;
            }
            return n;
        }
    };

    StateGuardCallLog* g_stateGuardLog = nullptr;
    GLuint g_nextStateGuardFBOId = 201;

    void SG_Log(MobileGL::String entry) {
        if (g_stateGuardLog) g_stateGuardLog->calls.push_back(MobileGL::Move(entry));
    }
    void SG_BindBuffer(GLenum target, GLuint buffer) {
        SG_Log("BindBuffer:" + std::to_string(target) + ":" + std::to_string(buffer));
    }
    void SG_BindFramebuffer(GLenum target, GLuint framebuffer) {
        SG_Log("BindFramebuffer:" + std::to_string(target) + ":" + std::to_string(framebuffer));
    }
    void SG_GetIntegerv(GLenum pname, GLint* data) {
        SG_Log("GetIntegerv:" + std::to_string(pname));
        if (data) *data = 0;
    }
    void SG_PixelStorei(GLenum pname, GLint param) {
        SG_Log("PixelStorei:" + std::to_string(pname) + ":" + std::to_string(param));
    }
    void SG_GenFramebuffers(GLsizei count, GLuint* framebuffers) {
        for (GLsizei i = 0; i < count; ++i)
            framebuffers[i] = g_nextStateGuardFBOId++;
    }
    void SG_FramebufferTexture2D(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level) {
        SG_Log("FramebufferTexture2D:" + std::to_string(target) + ":" + std::to_string(attachment) + ":" +
               std::to_string(textarget) + ":" + std::to_string(texture) + ":" + std::to_string(level));
    }
    void SG_FramebufferTextureLayer(GLenum target, GLenum attachment, GLuint texture, GLint level, GLint layer) {
        SG_Log("FramebufferTextureLayer:" + std::to_string(target) + ":" + std::to_string(attachment) + ":" +
               std::to_string(texture) + ":" + std::to_string(level) + ":" + std::to_string(layer));
    }
    void SG_ReadBuffer(GLenum src) {
        SG_Log("ReadBuffer:" + std::to_string(src));
    }
    void SG_DrawBuffers(GLsizei n, const GLenum* bufs) {
        SG_Log("DrawBuffers:" + std::to_string(n) + ":" + std::to_string(n > 0 && bufs ? bufs[0] : 0));
    }
    GLenum SG_NoError() {
        return GL_NO_ERROR;
    }

    // Installs the recording table and resets every readback driver-state shadow on
    // both ends, so these tests cannot bleed into (or inherit from) other tests.
    struct ScopedStateGuardMocks {
        ScopedStateGuardMocks() : previousFunctions(MobileGL::MG_Backend::DirectGLES::g_GLESFuncs) {
            ResetShadows();
            MobileGL::MG_External::GLESFunctionsTable functions{};
            functions.glBindBuffer = SG_BindBuffer;
            functions.glBindFramebuffer = SG_BindFramebuffer;
            functions.glGetIntegerv = SG_GetIntegerv;
            functions.glPixelStorei = SG_PixelStorei;
            functions.glGenFramebuffers = SG_GenFramebuffers;
            functions.glFramebufferTexture2D = SG_FramebufferTexture2D;
            functions.glFramebufferTextureLayer = SG_FramebufferTextureLayer;
            functions.glReadBuffer = SG_ReadBuffer;
            functions.glDrawBuffers = SG_DrawBuffers;
            functions.glGetError = SG_NoError;
            MobileGL::MG_Backend::DirectGLES::SetGLESFuncsTable(functions);
            g_stateGuardLog = &log;
        }

        ~ScopedStateGuardMocks() {
            g_stateGuardLog = nullptr;
            MobileGL::MG_Backend::DirectGLES::SetGLESFuncsTable(previousFunctions);
            ResetShadows();
        }

        ScopedStateGuardMocks(const ScopedStateGuardMocks&) = delete;
        ScopedStateGuardMocks& operator=(const ScopedStateGuardMocks&) = delete;

        static void ResetShadows() {
            MobileGL::MG_Backend::DirectGLES::BufferImpl::InvalidatePixelBufferBindingCaches();
            MobileGL::MG_Backend::DirectGLES::FramebufferImpl::InvalidateFramebufferBindingCache();
            MobileGL::MG_Backend::DirectGLES::PixelStoreImpl::InvalidatePackStateCache();
            MobileGL::MG_Backend::DirectGLES::ScratchFBOImpl::OnBackendContextDestroyed();
        }

        StateGuardCallLog log;
        MobileGL::MG_External::GLESFunctionsTable previousFunctions;
    };
} // namespace

TEST(DirectGLESStateGuards, PixelPackBindingCacheSkipsRedundantBindsAndRestsAtZero) {
    using namespace MobileGL::MG_Backend::DirectGLES;
    ScopedStateGuardMocks mocks;

    BufferImpl::BindPixelPackBufferId(5);
    EXPECT_EQ(mocks.log.Count("BindBuffer:"), 1u);
    BufferImpl::BindPixelPackBufferId(5); // redundant: must not reach the driver
    EXPECT_EQ(mocks.log.Count("BindBuffer:"), 1u);
    BufferImpl::BindPixelPackBufferId(0); // scope exit: resting state
    EXPECT_EQ(mocks.log.Count("BindBuffer:"), 2u);
    BufferImpl::BindPixelPackBufferId(0);
    EXPECT_EQ(mocks.log.Count("BindBuffer:"), 2u);

    // After invalidation (MakeCurrent / context reset) the first bind must reach
    // the driver again even for the same value.
    BufferImpl::InvalidatePixelBufferBindingCaches();
    BufferImpl::BindPixelPackBufferId(0);
    EXPECT_EQ(mocks.log.Count("BindBuffer:"), 3u);
}

TEST(DirectGLESStateGuards, FramebufferBindingShadowPinsOnceThenSkips) {
    using namespace MobileGL::MG_Backend::DirectGLES;
    ScopedStateGuardMocks mocks;

    // Cold path: one driver query pins the shadow; further reads are free.
    (void)FramebufferImpl::CurrentFramebufferBinding(MobileGL::FramebufferTarget::Read);
    EXPECT_EQ(mocks.log.Count("GetIntegerv:"), 1u);
    (void)FramebufferImpl::CurrentFramebufferBinding(MobileGL::FramebufferTarget::Read);
    EXPECT_EQ(mocks.log.Count("GetIntegerv:"), 1u);

    FramebufferImpl::BindFramebufferId(GL_READ_FRAMEBUFFER, 7);
    EXPECT_EQ(mocks.log.Count("BindFramebuffer:"), 1u);
    FramebufferImpl::BindFramebufferId(GL_READ_FRAMEBUFFER, 7);
    EXPECT_EQ(mocks.log.Count("BindFramebuffer:"), 1u);
    // GL_FRAMEBUFFER touches both targets; DRAW is still unknown so it must bind.
    FramebufferImpl::BindFramebufferId(GL_FRAMEBUFFER, 7);
    EXPECT_EQ(mocks.log.Count("BindFramebuffer:"), 2u);
    // Both halves now match: no further calls for either single target.
    FramebufferImpl::BindFramebufferId(GL_DRAW_FRAMEBUFFER, 7);
    FramebufferImpl::BindFramebufferId(GL_READ_FRAMEBUFFER, 7);
    FramebufferImpl::BindFramebufferId(GL_FRAMEBUFFER, 7);
    EXPECT_EQ(mocks.log.Count("BindFramebuffer:"), 2u);
    EXPECT_EQ(FramebufferImpl::CurrentFramebufferBinding(MobileGL::FramebufferTarget::Draw), 7u);
    EXPECT_EQ(mocks.log.Count("GetIntegerv:"), 1u); // shadow answered, no new query
}

TEST(DirectGLESStateGuards, PackStateShadowAppliesMinimalDeltas) {
    using namespace MobileGL::MG_Backend::DirectGLES;
    ScopedStateGuardMocks mocks;

    // First application pins all four parameters.
    PixelStoreImpl::ApplyPackState(PixelStoreImpl::PackState{4, 0, 0, 0});
    EXPECT_EQ(mocks.log.Count("PixelStorei:"), 4u);
    // Identical state: zero driver calls.
    PixelStoreImpl::ApplyPackState(PixelStoreImpl::PackState{4, 0, 0, 0});
    EXPECT_EQ(mocks.log.Count("PixelStorei:"), 4u);
    // One field changed: exactly one driver call.
    PixelStoreImpl::ApplyPackState(PixelStoreImpl::PackState{1, 0, 0, 0});
    EXPECT_EQ(mocks.log.Count("PixelStorei:"), 5u);

    const auto current = PixelStoreImpl::CurrentPackState();
    EXPECT_EQ(current.Alignment, 1);
    EXPECT_EQ(current.RowLength, 0);
    EXPECT_EQ(current.SkipRows, 0);
    EXPECT_EQ(current.SkipPixels, 0);
}

TEST(DirectGLESStateGuards, ScratchFBODetachesCrossAspectResidue) {
    using namespace MobileGL::MG_Backend::DirectGLES;
    ScopedStateGuardMocks mocks;

    auto& fb = ScratchFBOImpl::TempFramebuffer();
    EXPECT_NE(ScratchFBOImpl::EnsureId(fb), 0u);

    // A depth copy leaves a DEPTH_STENCIL attachment (the pre-fix code never
    // detached it, wedging every later color readback through this FBO).
    ScratchFBOImpl::EnsureDepthAttachment2D(fb, GL_DRAW_FRAMEBUFFER, 11, GL_TEXTURE_2D, 0, /*withStencil=*/true);
    const MobileGL::String dsAttach = "FramebufferTexture2D:" + std::to_string(GL_DRAW_FRAMEBUFFER) + ":" +
                                      std::to_string(GL_DEPTH_STENCIL_ATTACHMENT);
    EXPECT_EQ(mocks.log.Count(dsAttach), 1u);

    // The next color use must detach the stale depth-stencil attachment exactly once.
    mocks.log.calls.clear();
    ScratchFBOImpl::EnsureColorAttachment2D(fb, GL_READ_FRAMEBUFFER, 22, GL_TEXTURE_2D, 0);
    const MobileGL::String dsDetach = "FramebufferTexture2D:" + std::to_string(GL_READ_FRAMEBUFFER) + ":" +
                                      std::to_string(GL_DEPTH_STENCIL_ATTACHMENT) + ":" +
                                      std::to_string(GL_TEXTURE_2D) + ":0:0";
    const MobileGL::String colorAttach = "FramebufferTexture2D:" + std::to_string(GL_READ_FRAMEBUFFER) + ":" +
                                         std::to_string(GL_COLOR_ATTACHMENT0) + ":" + std::to_string(GL_TEXTURE_2D) +
                                         ":22:0";
    EXPECT_EQ(mocks.log.Count(dsDetach), 1u);
    EXPECT_EQ(mocks.log.Count(colorAttach), 1u);

    // Back-to-back identical color use: no driver traffic at all.
    mocks.log.calls.clear();
    ScratchFBOImpl::EnsureColorAttachment2D(fb, GL_READ_FRAMEBUFFER, 22, GL_TEXTURE_2D, 0);
    EXPECT_EQ(mocks.log.Count("FramebufferTexture2D:"), 0u);
}

TEST(DirectGLESStateGuards, ScratchFBOTextureDeletionForcesFullScrub) {
    using namespace MobileGL::MG_Backend::DirectGLES;
    ScopedStateGuardMocks mocks;

    auto& fb = ScratchFBOImpl::TempFramebuffer();
    ScratchFBOImpl::EnsureId(fb);
    ScratchFBOImpl::EnsureColorAttachment2D(fb, GL_READ_FRAMEBUFFER, 22, GL_TEXTURE_2D, 0);

    // The attached texture id dies: the shadow can no longer vouch for the FBO
    // (ES does not auto-detach from unbound FBOs, and the name may be recycled),
    // so the next use must scrub and re-attach instead of skipping.
    ScratchFBOImpl::NoteTextureIdDeleted(22);
    mocks.log.calls.clear();
    ScratchFBOImpl::EnsureColorAttachment2D(fb, GL_READ_FRAMEBUFFER, 22, GL_TEXTURE_2D, 0);
    EXPECT_GE(mocks.log.Count("FramebufferTexture2D:"), 2u); // scrub (color + depth) ...
    const MobileGL::String colorAttach = "FramebufferTexture2D:" + std::to_string(GL_READ_FRAMEBUFFER) + ":" +
                                         std::to_string(GL_COLOR_ATTACHMENT0) + ":" + std::to_string(GL_TEXTURE_2D) +
                                         ":22:0";
    EXPECT_EQ(mocks.log.Count(colorAttach), 1u); // ... then the real re-attach
}

TEST(DirectGLESStateGuards, ScratchFBOReadDrawBufferStateCached) {
    using namespace MobileGL::MG_Backend::DirectGLES;
    ScopedStateGuardMocks mocks;

    auto& fb = ScratchFBOImpl::BlitReadFramebuffer();
    ScratchFBOImpl::EnsureId(fb);

    // Fresh FBOs default to COLOR_ATTACHMENT0 for both buffers: no call needed.
    ScratchFBOImpl::EnsureReadBuffer(fb, GL_COLOR_ATTACHMENT0);
    EXPECT_EQ(mocks.log.Count("ReadBuffer:"), 0u);
    // Depth blits want GL_NONE; the transition costs one call, repeats are free.
    ScratchFBOImpl::EnsureReadBuffer(fb, GL_NONE);
    ScratchFBOImpl::EnsureReadBuffer(fb, GL_NONE);
    EXPECT_EQ(mocks.log.Count("ReadBuffer:"), 1u);
    ScratchFBOImpl::EnsureDrawBuffer(fb, GL_NONE);
    ScratchFBOImpl::EnsureDrawBuffer(fb, GL_NONE);
    EXPECT_EQ(mocks.log.Count("DrawBuffers:"), 1u);
}

namespace {
    MobileGL::Vector<GLuint>* g_deletedTextureIds = nullptr;

    void SG_DeleteTextures(GLsizei count, const GLuint* textures) {
        if (!g_deletedTextureIds) return;
        for (GLsizei i = 0; i < count; ++i)
            g_deletedTextureIds->push_back(textures[i]);
    }

    // Clears the recording hook even when a gtest assertion unwinds the test body
    // (a dangling pointer to the dead stack vector would corrupt later tests).
    struct ScopedDeletedTextureRecording {
        explicit ScopedDeletedTextureRecording(MobileGL::Vector<GLuint>& sink) { g_deletedTextureIds = &sink; }
        ~ScopedDeletedTextureRecording() { g_deletedTextureIds = nullptr; }
        ScopedDeletedTextureRecording(const ScopedDeletedTextureRecording&) = delete;
        ScopedDeletedTextureRecording& operator=(const ScopedDeletedTextureRecording&) = delete;
    };
} // namespace

TEST(DirectGLESBackendTexture, DestructorDeletesIdAndScrubsBindingCache) {
    using namespace MobileGL::MG_Backend::DirectGLES;
    ScopedDirectGLESTextureBindings scoped; // installs glGenTextures/glBindTexture mocks + resets caches
    MobileGL::Vector<GLuint> deleted;
    ScopedDeletedTextureRecording recording(deleted);
    auto functions = g_GLESFuncs;
    functions.glDeleteTextures = SG_DeleteTextures;
    SetGLESFuncsTable(functions);

    const auto texture2DSlot = static_cast<MobileGL::SizeT>(MobileGL::TextureTarget::Texture2D);
    GLuint id = 0;
    {
        auto backendTexture = MobileGL::MakeShared<TextureImpl::BackendTextureObject>();
        id = backendTexture->GetBackendTextureId();
        ASSERT_NE(id, 0u);
        backendTexture->Bind(GL_TEXTURE_2D, 0);
        ASSERT_EQ(TextureImpl::g_boundTexturesCache[0][texture2DSlot], backendTexture.get());
    }
    // Frontend glDeleteTextures used to leak the backend id forever and leave the
    // cache pointer dangling (heap-address reuse then false-skips a later Bind).
    ASSERT_EQ(deleted.size(), 1u);
    EXPECT_EQ(deleted[0], id);
    EXPECT_EQ(TextureImpl::g_boundTexturesCache[0][texture2DSlot], nullptr);

    // A wrapper whose context died must NOT delete a foreign (recycled) name.
    {
        auto backendTexture = MobileGL::MakeShared<TextureImpl::BackendTextureObject>();
        ++g_backendContextGeneration;
        backendTexture.reset();
        --g_backendContextGeneration; // restore for later tests
        EXPECT_EQ(deleted.size(), 1u);
    }
}

// ---- DirectGLES backend twins release their driver ids --------------------------------------
// Framebuffers, renderbuffers and samplers had no destructor at all: every frontend object the
// application deleted leaked its ES twin for the whole process lifetime. An application that
// creates a framebuffer per readback (GL CTS packed_pixels.varied_rectangle makes ~3300 of them
// per case) walked the driver into a gigabyte of dead framebuffers, and past that point every
// readback through a freshly attached framebuffer came back with stale pixels.
namespace {
    struct TwinDeletionSinks {
        MobileGL::Vector<GLuint> framebuffers;
        MobileGL::Vector<GLuint> renderbuffers;
        MobileGL::Vector<GLuint> samplers;
    };

    TwinDeletionSinks* g_twinDeletionSinks = nullptr;
    GLuint g_nextTwinDriverId = 900;

    void TW_GenFramebuffers(GLsizei count, GLuint* ids) {
        for (GLsizei i = 0; i < count; ++i)
            ids[i] = g_nextTwinDriverId++;
    }
    void TW_DeleteFramebuffers(GLsizei count, const GLuint* ids) {
        if (!g_twinDeletionSinks) return;
        for (GLsizei i = 0; i < count; ++i)
            g_twinDeletionSinks->framebuffers.push_back(ids[i]);
    }
    void TW_GenRenderbuffers(GLsizei count, GLuint* ids) {
        for (GLsizei i = 0; i < count; ++i)
            ids[i] = g_nextTwinDriverId++;
    }
    void TW_DeleteRenderbuffers(GLsizei count, const GLuint* ids) {
        if (!g_twinDeletionSinks) return;
        for (GLsizei i = 0; i < count; ++i)
            g_twinDeletionSinks->renderbuffers.push_back(ids[i]);
    }
    void TW_GenSamplers(GLsizei count, GLuint* ids) {
        for (GLsizei i = 0; i < count; ++i)
            ids[i] = g_nextTwinDriverId++;
    }
    void TW_DeleteSamplers(GLsizei count, const GLuint* ids) {
        if (!g_twinDeletionSinks) return;
        for (GLsizei i = 0; i < count; ++i)
            g_twinDeletionSinks->samplers.push_back(ids[i]);
    }
    void TW_BindFramebuffer(GLenum target, GLuint framebuffer) {
        SG_Log("BindFramebuffer:" + std::to_string(target) + ":" + std::to_string(framebuffer));
    }
    void TW_BindSampler(GLuint, GLuint) {}
    void TW_BindRenderbuffer(GLenum, GLuint) {}

    // Installs a table that can create and destroy all three twin kinds, and unwinds it (plus the
    // recording pointer) even when an assertion aborts the test body.
    struct ScopedBackendTwinMocks {
        ScopedBackendTwinMocks() : previousFunctions(MobileGL::MG_Backend::DirectGLES::g_GLESFuncs) {
            MobileGL::MG_Backend::DirectGLES::FramebufferImpl::InvalidateFramebufferBindingCache();
            MobileGL::MG_External::GLESFunctionsTable functions{};
            functions.glGenFramebuffers = TW_GenFramebuffers;
            functions.glDeleteFramebuffers = TW_DeleteFramebuffers;
            functions.glBindFramebuffer = TW_BindFramebuffer;
            functions.glGenRenderbuffers = TW_GenRenderbuffers;
            functions.glDeleteRenderbuffers = TW_DeleteRenderbuffers;
            functions.glBindRenderbuffer = TW_BindRenderbuffer;
            functions.glGenSamplers = TW_GenSamplers;
            functions.glDeleteSamplers = TW_DeleteSamplers;
            functions.glBindSampler = TW_BindSampler;
            functions.glGetError = SG_NoError;
            MobileGL::MG_Backend::DirectGLES::SetGLESFuncsTable(functions);
            g_twinDeletionSinks = &sinks;
            g_stateGuardLog = &log;
        }

        ~ScopedBackendTwinMocks() {
            g_stateGuardLog = nullptr;
            g_twinDeletionSinks = nullptr;
            MobileGL::MG_Backend::DirectGLES::SetGLESFuncsTable(previousFunctions);
            MobileGL::MG_Backend::DirectGLES::FramebufferImpl::InvalidateFramebufferBindingCache();
        }

        ScopedBackendTwinMocks(const ScopedBackendTwinMocks&) = delete;
        ScopedBackendTwinMocks& operator=(const ScopedBackendTwinMocks&) = delete;

        TwinDeletionSinks sinks;
        StateGuardCallLog log;
        MobileGL::MG_External::GLESFunctionsTable previousFunctions;
    };
} // namespace

TEST(DirectGLESBackendFramebuffer, DestructorDeletesIdAndScrubsBindingShadow) {
    using namespace MobileGL::MG_Backend::DirectGLES;
    ScopedBackendTwinMocks mocks;

    GLuint id = 0;
    {
        auto backendFBO = MobileGL::MakeShared<FramebufferImpl::BackendFramebufferObject>();
        id = backendFBO->GetBackendFramebufferId();
        ASSERT_NE(id, 0u);
        backendFBO->Bind(MobileGL::FramebufferTarget::Draw);
        ASSERT_EQ(FramebufferImpl::CurrentFramebufferBinding(MobileGL::FramebufferTarget::Draw), id);
    }
    ASSERT_EQ(mocks.sinks.framebuffers.size(), 1u);
    EXPECT_EQ(mocks.sinks.framebuffers[0], id);
    // ES resets any target bound to the deleted framebuffer to 0.
    EXPECT_EQ(FramebufferImpl::CurrentFramebufferBinding(MobileGL::FramebufferTarget::Draw), 0u);

    // A successor context can reuse the same name for its own framebuffer.
    auto& boundSerial = t_nativeContextThread.BoundSerial;
    const auto previousSerial = boundSerial;
    boundSerial = 1;
    auto oldFBO = MobileGL::MakeShared<FramebufferImpl::BackendFramebufferObject>();
    const auto reusedId = oldFBO->GetBackendFramebufferId();
    boundSerial = 2;
    FramebufferImpl::BindFramebufferId(GL_READ_FRAMEBUFFER, reusedId);
    oldFBO.reset();
    EXPECT_EQ(mocks.sinks.framebuffers.size(), 1u);
    EXPECT_EQ(FramebufferImpl::CurrentFramebufferBinding(MobileGL::FramebufferTarget::Read), reusedId);
    boundSerial = previousSerial;
}

TEST(DirectGLESBackendRenderbuffer, DestructorDeletesId) {
    using namespace MobileGL::MG_Backend::DirectGLES;
    ScopedBackendTwinMocks mocks;

    GLuint id = 0;
    {
        auto backendRBO = MobileGL::MakeShared<RenderbufferImpl::BackendRenderbufferObject>();
        id = backendRBO->GetBackendRenderbufferId();
        ASSERT_NE(id, 0u);
    }
    ASSERT_EQ(mocks.sinks.renderbuffers.size(), 1u);
    EXPECT_EQ(mocks.sinks.renderbuffers[0], id);

    {
        auto backendRBO = MobileGL::MakeShared<RenderbufferImpl::BackendRenderbufferObject>();
        ++g_backendContextGeneration;
        backendRBO.reset();
        --g_backendContextGeneration;
        EXPECT_EQ(mocks.sinks.renderbuffers.size(), 1u);
    }
}

TEST(DirectGLESBackendSampler, DestructorDeletesIdAndScrubsUnitCache) {
    using namespace MobileGL::MG_Backend::DirectGLES;
    ScopedBackendTwinMocks mocks;

    GLuint id = 0;
    {
        auto backendSampler = MobileGL::MakeShared<SamplerImpl::BackendSamplerObject>();
        id = backendSampler->GetBackendSamplerId();
        ASSERT_NE(id, 0u);
        backendSampler->Bind(3);
        ASSERT_EQ(SamplerImpl::g_boundSamplersCache[3], backendSampler.get());
    }
    ASSERT_EQ(mocks.sinks.samplers.size(), 1u);
    EXPECT_EQ(mocks.sinks.samplers[0], id);
    // glDeleteSamplers unbinds from every unit, and the next twin can land on this heap
    // address - a stale row would false-skip its Bind.
    EXPECT_EQ(SamplerImpl::g_boundSamplersCache[3], nullptr);

    {
        auto backendSampler = MobileGL::MakeShared<SamplerImpl::BackendSamplerObject>();
        ++g_backendContextGeneration;
        backendSampler.reset();
        --g_backendContextGeneration;
        EXPECT_EQ(mocks.sinks.samplers.size(), 1u);
    }
}

TEST(DirectGLESStateGuards, DefaultFramebufferBindGoesThroughShadow) {
    using namespace MobileGL::MG_Backend::DirectGLES;
    ScopedStateGuardMocks mocks;

    // The regression this guards against: binding framebuffer 0 raw while the
    // shadow keeps a user-FBO id makes the next re-bind of that FBO false-skip.
    FramebufferImpl::BindFramebufferId(GL_DRAW_FRAMEBUFFER, 7);
    FramebufferImpl::BindFramebufferId(GL_DRAW_FRAMEBUFFER, 0); // default-FBO path must use this API
    FramebufferImpl::BindFramebufferId(GL_DRAW_FRAMEBUFFER, 7); // must reach the driver again
    EXPECT_EQ(mocks.log.Count("BindFramebuffer:"), 3u);
}

// UnorderedMap::erase(iterator) contract coverage. Erase-while-iterating sweeps
// (pipeline/program cache eviction) depend on `it = map.erase(it)` naming the next
// live element exactly once: a sweep that skips entries leaks them, and one that
// runs off the end feeds garbage handles to vkDestroyPipeline (device crash on the
// first mass eviction during world load - the failure FastSTL's double-advancing
// erase actually produced before it was fixed).
//
// These pin the behavior the call sites rely on, not one map's implementation, so
// they are written against MobileGL::UnorderedMap and survive changing what it
// names. Under ska::flat_hash_map the mechanism is different - erase backward-shifts
// the rest of the probe cluster into the hole and hands back the same slot, which
// now holds the shifted-in successor - but the observable contract is the same.
TEST(UnorderedMapSanity, EraseWhileIteratingVisitsEveryElementExactlyOnce) {
    MobileGL::UnorderedMap<MobileGL::Uint64, MobileGL::Uint64> map;
    constexpr MobileGL::Uint64 kCount = 1000;
    for (MobileGL::Uint64 key = 0; key < kCount; ++key) {
        map.emplace(key * 0x9e3779b97f4a7c15ull, key);
    }
    ASSERT_EQ(map.size(), kCount);

    // Record WHICH keys the sweep hands back, not just how many. A count alone cannot
    // tell a correct sweep from one that visits some element twice and misses another,
    // which is exactly the shape a backward-shift bug takes: the shift rewrites the
    // probe cluster, so a defect duplicates or strands elements rather than changing
    // the tally.
    std::set<MobileGL::Uint64> visitedKeys;
    MobileGL::SizeT visited = 0;
    for (auto it = map.begin(); it != map.end();) {
        const MobileGL::Uint64 key = it->first;
        EXPECT_TRUE(visitedKeys.insert(key).second) << "key " << key << " was visited twice";
        it = map.erase(it);
        ++visited;
        ASSERT_LE(visited, kCount); // runaway past end / skipped entries
    }
    EXPECT_EQ(visited, kCount);
    EXPECT_EQ(visitedKeys.size(), kCount);
    for (MobileGL::Uint64 key = 0; key < kCount; ++key) {
        EXPECT_TRUE(visitedKeys.count(key * 0x9e3779b97f4a7c15ull) != 0)
            << "key " << key << " was never visited by the sweep";
    }
    EXPECT_EQ(map.size(), 0u);
}

TEST(UnorderedMapSanity, EraseReturnsTheSuccessorElement) {
    MobileGL::UnorderedMap<MobileGL::Uint32, MobileGL::Uint32> map;
    for (MobileGL::Uint32 key = 1; key <= 64; ++key) {
        map.emplace(key, key);
    }

    // Erasing every other visited element must still visit all 64 exactly once:
    // the iterator returned by erase names the very next element, not one past it.
    MobileGL::SizeT visited = 0;
    std::set<MobileGL::Uint32> erasedKeys;
    std::set<MobileGL::Uint32> keptKeys;
    for (auto it = map.begin(); it != map.end();) {
        ++visited;
        const MobileGL::Uint32 key = it->first;
        if ((visited & 1) != 0) {
            erasedKeys.insert(key);
            it = map.erase(it);
        } else {
            keptKeys.insert(key);
            ++it;
        }
        ASSERT_LE(visited, 64u);
    }
    EXPECT_EQ(visited, 64u);
    EXPECT_EQ(erasedKeys.size() + keptKeys.size(), 64u);
    EXPECT_EQ(map.size(), keptKeys.size());

    // The interleaved erases rewrite probe clusters underneath the cursor, so the real
    // question is not how many elements the loop counted but whether the table still
    // resolves every key correctly afterwards. A stranded element stays in size() but
    // stops being findable; a duplicated one answers for a key it does not own.
    for (const MobileGL::Uint32 key : keptKeys) {
        const auto found = map.find(key);
        ASSERT_NE(found, map.end()) << "surviving key " << key << " is no longer findable";
        EXPECT_EQ(found->second, key) << "key " << key << " resolves to the wrong value";
    }
    for (const MobileGL::Uint32 key : erasedKeys) {
        EXPECT_EQ(map.find(key), map.end()) << "erased key " << key << " is still findable";
    }
}

TEST(UnorderedMapSanity, ErasingTheOnlyElementReturnsEnd) {
    using Map = MobileGL::UnorderedMap<MobileGL::Uint32, MobileGL::Uint32>;
    Map map;
    map.emplace(42u, 1u);

    // Spell the type: erase(iterator) hands back a proxy that is convertible to an
    // iterator but is not one, because finding the next element is not free and the
    // callers that discard the result should not pay for it. `auto next = ...` binds
    // the proxy instead, and then nothing it is compared against compiles.
    Map::iterator next = map.erase(map.begin());
    EXPECT_EQ(next, map.end());
    EXPECT_TRUE(map.empty());
}

namespace {
    // Records what the per-unit texture sync actually pushed at the driver: which backend
    // texture id was current when each glTexImage2D landed, and the shape it was given.
    struct TexSpecCall {
        GLuint texture;
        GLsizei width;
        GLsizei height;
    };
    MobileGL::Vector<TexSpecCall>* g_texSpecCalls = nullptr;
    GLuint g_texSpecBoundTexture = 0;

    void TS_BindTexture(GLenum, GLuint texture) {
        g_texSpecBoundTexture = texture;
    }
    void TS_ActiveTexture(GLenum) {}
    void TS_TexParameteri(GLenum, GLenum, GLint) {}
    void TS_TexParameterf(GLenum, GLenum, GLfloat) {}
    void TS_TexParameterfv(GLenum, GLenum, const GLfloat*) {}
    void TS_PixelStorei(GLenum, GLint) {}
    void TS_BindBuffer(GLenum, GLuint) {}
    void TS_TexImage2D(GLenum, GLint level, GLint, GLsizei width, GLsizei height, GLint, GLenum, GLenum, const void*) {
        if (g_texSpecCalls && level == 0) {
            g_texSpecCalls->push_back({g_texSpecBoundTexture, width, height});
        }
    }

    // Clears the recording hook even when a gtest assertion unwinds the test body.
    struct ScopedTexSpecRecording {
        explicit ScopedTexSpecRecording(MobileGL::Vector<TexSpecCall>& sink) {
            g_texSpecCalls = &sink;
            g_texSpecBoundTexture = 0;
        }
        ~ScopedTexSpecRecording() { g_texSpecCalls = nullptr; }
        ScopedTexSpecRecording(const ScopedTexSpecRecording&) = delete;
        ScopedTexSpecRecording& operator=(const ScopedTexSpecRecording&) = delete;
    };

    // Gives `name` a complete single-level 2D image of the requested size without going through
    // the frontend upload path (the mock table below wires only the state-pushing entry points).
    MobileGL::SharedPtr<MobileGL::MG_State::GLState::ITextureObject> MakeComplete2DTexture(GLuint name,
                                                                                           MobileGL::Int size) {
        using namespace MobileGL;
        MG_Impl::GLImpl::BindTexture(GL_TEXTURE_2D, name);
        auto object =
            MG_State::pGLContext->GetTextureUnitObject(0).GetBindingSlot(TextureTarget::Texture2D).GetBoundObject();
        object->SetInternalFormat(TextureInternalFormat::RGBA8);
        MG_State::GLState::AsMipmapTexture(object.get())
            ->AllocateStorage(TextureUploadTarget::Texture2D, 0, {{size, size, 1}, 4});
        return object;
    }
} // namespace

// P5e (tx2), CONTRACT-P5E §4.3: THE HANDLE ARM'S SIBLING OF UnitMemoRefusesToDriveATwinFromAnotherTexture,
// WITH ABA AS THE HAZARD INSTEAD OF A SILENT SLOT SWAP. (P13 W3b retired that case: it ran only at
// the P2 mask, whose legacy unit arm is gone now that subsystem bits 0-13 are fixed on.)
//
// That case pinned what the BORROWED-SLOT work list needs: a pointer compare per entry,
// because its key is derived state and a slot swap that never reached the key would drive
// texture A's twin from texture B. The by-handle work list carries no such pointer and no
// PairingsIntact, and this is the argument for why it does not have to:
//
//   a handle is {slot, gen}. A slot recycled to a NEW object arrives as {s, g+1}, and
//   GetOrCreateByHandle RESETS the entry on a forward generation (SlotTables.h) - so the
//   successor gets a fresh twin with a fresh driver texture, and the predecessor's handle
//   stops resolving. There is no window in which one handle names two objects, which is
//   exactly the window the pointer compare above exists to close.
//
// THE RED: drop the forward-Gen reset (make GetOrCreate return the live entry for any
// generation) and `reMinted` below is the SAME twin as `first` - the successor inherits its
// predecessor's driver texture and its predecessor's synced serials, so the first draw that
// samples it reads the dead object's pixels and the clean gate says there is nothing to do.
TEST(DirectGLESTextureSync, ARecycledTextureSlotReMintsTheTwinOnTheHandleArm) {
    using namespace MobileGL;
    using namespace MobileGL::MG_Backend::DirectGLES;
    ScopedDirectGLESTextureBindings scoped; // fresh GLContext + registry + binding caches
    // The {slot, gen} table is what this case is about; the FAMILY bit is not.
    if (!EsprytSlotTablesEnabled()) {
        GTEST_SKIP() << "the {slot, gen} twin table arm is not selected in this configuration";
    }

    // ON THE REAL TEXTURE REGISTRY, not a fake one: id's DirectGLESSlotTable cases pin the
    // TABLE's rule in isolation, and this pins that the table tx2's work list indexes is the one
    // that keeps it. Two lifetime ids stand in for two frontend textures, so the client
    // allocator hands the SAME SLOT back at a higher generation for the second - the hazard.
    //
    // No applier record and no SyncTextureToBackendByHandle here: MGPipeApplyResourceCreate
    // declines for a texture on a process with no P4a consumer (NoP4aConsumer), which is every
    // unit-lane process, and the ABA answer is the twin TABLE's rather than the record's.
    auto firstOwner = MakeShared<MG_State::GLState::SamplerObject>(0u);
    const MG_Pipe::MGPipeHandle first =
        MG_Pipe::MGPipeSlots().Acquire(MG_Pipe::MGPipeKind::Texture, firstOwner->GetLifetimeId());
    ASSERT_FALSE(MG_Pipe::MGPipeHandleIsNull(first));

    auto& registry = TextureImpl::g_backendTextureObjects;
    auto* firstSlot = registry.GetOrCreateByHandle(first);
    ASSERT_NE(firstSlot, nullptr);
    if (!*firstSlot) *firstSlot = MakeShared<TextureImpl::BackendTextureObject>();
    (*firstSlot)->NotePushedSyncHandle(first);
    ASSERT_EQ((*firstSlot)->PushedSyncHandle().Slot, first.Slot);

    // The recycle: the client frees the slot and hands it straight back out at {s, g+1}.
    MG_Pipe::MGPipeSlots().Free(MG_Pipe::MGPipeKind::Texture, first);
    auto secondOwner = MakeShared<MG_State::GLState::SamplerObject>(0u);
    const MG_Pipe::MGPipeHandle second =
        MG_Pipe::MGPipeSlots().Acquire(MG_Pipe::MGPipeKind::Texture, secondOwner->GetLifetimeId());
    ASSERT_FALSE(MG_Pipe::MGPipeHandleIsNull(second));
    ASSERT_EQ(second.Slot, first.Slot) << "the allocator did not recycle the slot, so this case "
                                          "is not exercising ABA at all";
    ASSERT_GT(second.Gen, first.Gen);

    auto* secondSlot = registry.GetOrCreateByHandle(second);
    ASSERT_NE(secondSlot, nullptr);
    EXPECT_EQ(*secondSlot, nullptr)
        << "the successor at a recycled texture slot inherited its predecessor's twin: it would "
           "sample the dead object's driver texture, and the twin's synced serials and noted "
           "handle would tell the clean gate there is nothing to do";
    // DELIBERATELY NOT A POINTER COMPARE against the predecessor's twin: the reset released it,
    // so the allocator is free to hand the successor's twin the very same heap address - which
    // it does, and which is exactly why a raw address is never an identity in this tree
    // (section 4.2.1). "The slot came back empty" is the assertion; "it came back at a different
    // address" is a coincidence that would make this case pass for the wrong reason.
    if (!*secondSlot) *secondSlot = MakeShared<TextureImpl::BackendTextureObject>();
    EXPECT_TRUE(MG_Pipe::MGPipeHandleIsNull((*secondSlot)->PushedSyncHandle()))
        << "the re-minted twin kept the dead handle, so its sync prologues would resolve the "
           "predecessor's record";

    // ...and the predecessor's handle stops resolving, which is what makes a stale entry left in
    // a by-handle work list harmless: the lookup answers null and the entry is skipped, where a
    // borrowed slot would have been replayed against the wrong object.
    EXPECT_EQ(registry.FindByHandle(first), nullptr) << "the predecessor's handle still resolves at a recycled slot";

    MG_Pipe::MGPipeSlots().Free(MG_Pipe::MGPipeKind::Texture, second);
}



TEST(GetterSanity, CombinedUniformComponentsSaturateInsteadOfOverflowing) {
    using namespace MobileGL;

    MG_State::pGLContext = MakeUnique<MG_State::GLState::GLContext>();

    // GL_MAX_COMBINED_COMPUTE_UNIFORM_COMPONENTS (0x8266), NOT the per-stage
    // GL_MAX_COMPUTE_UNIFORM_COMPONENTS (0x8263) this list used to name. The per-stage token is
    // answered by a frontend constant and never reaches GetMaxCombinedUniformComponents at all, so
    // both assertions on it were vacuous - and it displaced the ONE reader whose block count comes
    // from the backend (ClampUniformBlockCount(dynamicParameters.MaxComputeUniformBlocks)) rather
    // than from a frontend constant, i.e. the only call site where the saturation actually depends
    // on data a driver supplies.
    static constexpr GLenum kCombinedPnames[] = {
        GL_MAX_COMBINED_VERTEX_UNIFORM_COMPONENTS,          GL_MAX_COMBINED_FRAGMENT_UNIFORM_COMPONENTS,
        GL_MAX_COMBINED_GEOMETRY_UNIFORM_COMPONENTS,        GL_MAX_COMBINED_TESS_CONTROL_UNIFORM_COMPONENTS,
        GL_MAX_COMBINED_TESS_EVALUATION_UNIFORM_COMPONENTS, GL_MAX_COMBINED_COMPUTE_UNIFORM_COMPONENTS,
    };
    // The GL 4.6 core table 23.64 floor, which all six combined pnames carry.
    static constexpr GLint kCombinedFloor = 58368;

    {
        MG_Backend::DynamicBackendParameters params;
        params.MaxUniformBlockSize = std::numeric_limits<GLint>::max();
        MG_Backend::pActiveBackendObject = MakeUnique<DynamicParameterBackend>(params);

        for (const GLenum pname : kCombinedPnames) {
            GLint reported = 0;
            MG_Impl::GLImpl::GetIntegerv(pname, &reported);
            EXPECT_GT(reported, 0) << "pname 0x" << pname << " wrapped to a negative combined component count";
            EXPECT_GE(reported, kCombinedFloor) << "pname 0x" << pname << " fell under the GL 4.6 floor";
        }
        MG_Backend::pActiveBackendObject.reset();
    }

    // An ordinary 64 KiB block size still produces the plain arithmetic, not a saturated value:
    // saturation must be the ceiling, never the answer.
    {
        MG_Backend::DynamicBackendParameters params;
        params.MaxUniformBlockSize = 65536;
        MG_Backend::pActiveBackendObject = MakeUnique<DynamicParameterBackend>(params);

        GLint reported = 0;
        MG_Impl::GLImpl::GetIntegerv(GL_MAX_COMBINED_VERTEX_UNIFORM_COMPONENTS, &reported);
        // 4096 default-block components + 14 blocks x (65536 / 4) components each.
        EXPECT_EQ(reported, 4096 + 14 * (65536 / 4));
        EXPECT_LT(reported, std::numeric_limits<GLint>::max());
        MG_Backend::pActiveBackendObject.reset();
    }

    MG_State::pGLContext.reset();
}

namespace {
    // A stand-in frontend object for the twin table. It carries the one thing the table asks of a
    // state object - GetLifetimeId() - so these cases can pin the identity contract without a
    // GLContext, a driver or a backend twin that would want ES entry points.
    struct FakeStateObject {
        explicit FakeStateObject(MobileGL::Uint64 lifetimeId) : m_lifetimeId(lifetimeId) {}
        MobileGL::Uint64 GetLifetimeId() const { return m_lifetimeId; }

    private:
        MobileGL::Uint64 m_lifetimeId;
    };

    struct FakeBackendObject {
        int marker = 0;
    };

    // Kinds Query and Fence are unused by every shipping path, so these cases cannot disturb
    // the slot space any real twin table allocates out of.
    //
    // TWO of them, because MGPipeSlots() is a process-global singleton and three of the cases
    // below read its per-kind LiveCount / HighWater. The two-holder case is the one that can
    // perturb another, so it gets a kind of its own rather than a promise about gtest's
    // registration order: --gtest_shuffle, --gtest_filter and a future case are all free to
    // reorder them, and a shared kind would make that a flake.
    using FakeSlotTable = MobileGL::MG_Backend::DirectGLES::BackendSlotTable<FakeStateObject, FakeBackendObject,
                                                                             MobileGL::MG_Pipe::MGPipeKind::Query>;
    using FakeSharedKindSlotTable =
        MobileGL::MG_Backend::DirectGLES::BackendSlotTable<FakeStateObject, FakeBackendObject,
                                                           MobileGL::MG_Pipe::MGPipeKind::Fence>;
    // P5e (id): ShaderCso is the ONE kind with a composite band, so the band case needs a table
    // of that kind. It never touches MGPipeSlots() - the whole case runs through the by-handle
    // overloads - and the holder list is per TABLE TYPE, so this instantiation shares nothing
    // with the real g_backendProgramObjects.
    using FakeShaderCsoSlotTable =
        MobileGL::MG_Backend::DirectGLES::BackendSlotTable<FakeStateObject, FakeBackendObject,
                                                           MobileGL::MG_Pipe::MGPipeKind::ShaderCso>;


    // A log file path no other process and no other case can be writing to: the pid keeps two
    // SanityTest processes on one host apart, the counter keeps two cases in one process apart.
    std::filesystem::path UniqueScratchLogPath(const char* stem) {
        static int counter = 0;
#if defined(_WIN32)
        const long pid = static_cast<long>(_getpid());
#else
        const long pid = static_cast<long>(::getpid());
#endif
        const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
        return std::filesystem::temp_directory_path() /
               (std::string(stem) + "-" + std::to_string(pid) + "-" + std::to_string(++counter) + "-" +
                std::to_string(ticks) + ".log");
    }

    // Points MobileGL's file log at `path` for the life of the guard and puts back whatever the
    // operator had - the previous MOBILEGL_LOG_FILE_PATH, or none - on EVERY exit path,
    // including a failed ASSERT. The log is closed on both sides of the switch, because Log.cpp
    // reads the variable only when it opens the file.
    struct ScopedLogFileRedirect {
        explicit ScopedLogFileRedirect(const std::filesystem::path& path) : m_path(path) {
            if (const char* previous = std::getenv("MOBILEGL_LOG_FILE_PATH")) {
                m_hadPrevious = true;
                m_previous = previous;
            }
            std::filesystem::remove(m_path);
            MobileGL::MG_Util::Debug::Close();
            SetEnvVar("MOBILEGL_LOG_FILE_PATH", m_path.string().c_str());
        }
        ~ScopedLogFileRedirect() {
            MobileGL::MG_Util::Debug::Close();
            if (m_hadPrevious) {
                SetEnvVar("MOBILEGL_LOG_FILE_PATH", m_previous.c_str());
            } else {
                UnsetEnvVar("MOBILEGL_LOG_FILE_PATH");
            }
            std::error_code ignored;
            std::filesystem::remove(m_path, ignored);
        }
        ScopedLogFileRedirect(const ScopedLogFileRedirect&) = delete;
        ScopedLogFileRedirect& operator=(const ScopedLogFileRedirect&) = delete;

        // Everything written so far. Closes the log first so the last line is on disk.
        //
        // P6: BOTH ROLES, because "everything written" now spans two files - the sink writes one
        // per role - and a caller of a general "give me the log" helper cannot know which role
        // wrote the line it wants. In a pull build there is no split and m_path is the file.
        std::string Contents() const {
            MobileGL::MG_Util::Debug::Close();
            std::ifstream logFile(m_path);
            if (!logFile.good()) return {};
            return std::string(std::istreambuf_iterator<char>(logFile), std::istreambuf_iterator<char>());
        }

    private:
        std::filesystem::path m_path;
        bool m_hadPrevious = false;
        std::string m_previous;
    };

} // namespace

namespace {
    // The CLIENT's half of every case below, played by the case itself: the handle a record would
    // carry, minted in the client's allocator. Since P13 the table never mints (it has no entry that
    // could); it only receives handles, exactly as here.
    MobileGL::MG_Pipe::MGPipeHandle MintFor(MobileGL::MG_Pipe::MGPipeKind kind, MobileGL::Uint64 lifetimeId) {
        return MobileGL::MG_Pipe::MGPipeSlots().Acquire(kind, lifetimeId);
    }
} // namespace

// The property the whole slice exists for. The pre-P2 registry keyed twins on the frontend heap
// ADDRESS and defended the recycle with a weak_ptr; here the key is {slot, gen}, so a successor
// landing on a slot its predecessor owned is a DIFFERENT handle, it is handed an EMPTY twin, and
// the predecessor's handle resolves to nothing rather than to the successor's twin.
TEST(DirectGLESSlotTable, ARecycledSlotIsANewHandleAndTheStaleOneResolvesToNothing) {
    using namespace MobileGL;
    constexpr MG_Pipe::MGPipeKind kKind = MG_Pipe::MGPipeKind::Query;

    FakeSlotTable table;
    const MG_Pipe::MGPipeHandle firstHandle = MintFor(kKind, 0xA1u);
    ASSERT_FALSE(MG_Pipe::MGPipeHandleIsNull(firstHandle));
    table.GetOrCreate(firstHandle) = MakeShared<FakeBackendObject>();
    (*table.FindByHandle(firstHandle))->marker = 1;
    EXPECT_EQ(table.LiveCount(), 1u);

    // The object dies: the twin is released by its handle (the death notice's release), then the
    // client returns the slot - which is the only moment Gen can move, on the next handout.
    EXPECT_TRUE(FakeSlotTable::ReleaseTwinByHandle(firstHandle));
    MG_Pipe::MGPipeSlots().Free(kKind, firstHandle);
    EXPECT_EQ(table.LiveCount(), 0u);
    EXPECT_EQ(table.FindByHandle(firstHandle), nullptr) << "a handle whose object is gone still resolved to a twin";

    const MG_Pipe::MGPipeHandle secondHandle = MintFor(kKind, 0xA2u);
    EXPECT_EQ(secondHandle.Slot, firstHandle.Slot) << "the free list did not hand the slot back";
    EXPECT_NE(secondHandle.Gen, firstHandle.Gen) << "the generation did not move on slot reuse";
    EXPECT_EQ(table.GetOrCreate(secondHandle), nullptr)
        << "the successor at a recycled slot inherited its predecessor's twin";
    table.GetOrCreate(secondHandle) = MakeShared<FakeBackendObject>();
    (*table.FindByHandle(secondHandle))->marker = 2;

    // The stale handle must not resolve to its successor's twin. This is the ABA the address key
    // could only paper over.
    EXPECT_EQ(table.FindByHandle(firstHandle), nullptr);
    ASSERT_NE(table.FindByHandle(secondHandle), nullptr);
    EXPECT_EQ((*table.FindByHandle(secondHandle))->marker, 2);

    EXPECT_TRUE(FakeSlotTable::ReleaseTwinByHandle(secondHandle));
    MG_Pipe::MGPipeSlots().Free(kKind, secondHandle);
}

// Gen moves on reuse and ONLY on reuse: a live entry that is resolved again - by GetOrCreate or by
// FindByHandle, any number of times - keeps the one twin it was built with (MGPipeHandles.h).
TEST(DirectGLESSlotTable, RepeatedLookupsOfALiveObjectKeepOneHandle) {
    using namespace MobileGL;
    constexpr MG_Pipe::MGPipeKind kKind = MG_Pipe::MGPipeKind::Query;

    FakeSlotTable table;
    const MG_Pipe::MGPipeHandle handle = MintFor(kKind, 0xB1u);
    // A handle no record has resolved yet has no twin; asking is a miss, not a mint.
    EXPECT_EQ(table.FindByHandle(handle), nullptr);
    EXPECT_EQ(table.LiveCount(), 0u);
    table.GetOrCreate(handle) = MakeShared<FakeBackendObject>();
    const FakeBackendObject* const twin = table.FindByHandle(handle)->get();

    for (int i = 0; i < 8; ++i) {
        EXPECT_EQ(table.GetOrCreate(handle).get(), twin) << "the twin was re-made on lookup " << i;
        ASSERT_NE(table.FindByHandle(handle), nullptr);
        EXPECT_EQ(table.FindByHandle(handle)->get(), twin);
    }
    EXPECT_EQ(table.LiveCount(), 1u);

    EXPECT_TRUE(FakeSlotTable::ReleaseTwinByHandle(handle));
    MG_Pipe::MGPipeSlots().Free(kKind, handle);
}

// The lookup does not mutate the table: a returned pointer is an array element, so it survives any
// later lookup - including one for a handle whose twin is gone - and only a release takes an entry.
TEST(DirectGLESSlotTable, FindNeverMutatesTheTable) {
    using namespace MobileGL;
    constexpr MG_Pipe::MGPipeKind kKind = MG_Pipe::MGPipeKind::Query;

    FakeSlotTable table;
    const MG_Pipe::MGPipeHandle kept = MintFor(kKind, 0xC1u);
    const MG_Pipe::MGPipeHandle doomed = MintFor(kKind, 0xC2u);
    table.GetOrCreate(kept) = MakeShared<FakeBackendObject>();
    table.GetOrCreate(doomed) = MakeShared<FakeBackendObject>();

    auto* keptSlot = table.FindByHandle(kept);
    ASSERT_NE(keptSlot, nullptr);
    const FakeBackendObject* keptTwin = keptSlot->get();

    // Lookups of the other entry, of a stale generation of it and of the null handle change
    // nothing.
    (void)table.FindByHandle(doomed);
    (void)table.FindByHandle(MG_Pipe::MGPipeHandle{doomed.Slot, doomed.Gen + 1u});
    (void)table.FindByHandle(MG_Pipe::kMGPipeNullHandle);
    EXPECT_EQ(table.FindByHandle(kept), keptSlot);
    EXPECT_EQ(table.LiveCount(), 2u) << "a lookup reclaimed a slot; only a release may do that";
    EXPECT_EQ(keptSlot->get(), keptTwin);

    EXPECT_TRUE(FakeSlotTable::ReleaseTwinByHandle(doomed));
    MG_Pipe::MGPipeSlots().Free(kKind, doomed);
    EXPECT_EQ(table.LiveCount(), 1u);
    EXPECT_EQ(table.FindByHandle(kept)->get(), keptTwin);

    EXPECT_TRUE(FakeSlotTable::ReleaseTwinByHandle(kept));
    MG_Pipe::MGPipeSlots().Free(kKind, kept);
}

// ScopedDirectGLESTextureBindings saves a whole twin table by value, resets it with `= {}` and
// restores it. The slot table has to keep that shape or the fixture stops isolating anything -
// and the saved copy is a HOLDER for as long as it exists, so a release while it is held reaches
// it too (the round-4 review's minor 2, in the fixture's own shape).
TEST(DirectGLESSlotTable, AWholeTableSavesResetsAndRestores) {
    using namespace MobileGL;
    constexpr MG_Pipe::MGPipeKind kKind = MG_Pipe::MGPipeKind::Query;

    const Uint32 holdersBefore = FakeSlotTable::HolderCount();
    FakeSlotTable table;
    const MG_Pipe::MGPipeHandle handle = MintFor(kKind, 0xD1u);
    table.GetOrCreate(handle) = MakeShared<FakeBackendObject>();
    (*table.FindByHandle(handle))->marker = 7;

    const FakeSlotTable saved = table;
    EXPECT_EQ(FakeSlotTable::HolderCount(), holdersBefore + 2u) << "the by-value copy did not register as a holder";
    table = {};
    EXPECT_EQ(FakeSlotTable::HolderCount(), holdersBefore + 2u)
        << "the reset changed the holder count - a temporary's registration leaked or the "
           "table's own was lost";
    EXPECT_EQ(table.FindByHandle(handle), nullptr) << "the reset left the twin reachable";

    table = saved;
    ASSERT_NE(table.FindByHandle(handle), nullptr);
    EXPECT_EQ((*table.FindByHandle(handle))->marker, 7);

    // The object dies while BOTH the working table and the saved copy hold its twin. One
    // release, and neither may keep a live entry.
    EXPECT_TRUE(FakeSlotTable::ReleaseTwinByHandle(handle));
    MG_Pipe::MGPipeSlots().Free(kKind, handle);
    EXPECT_EQ(table.FindByHandle(handle), nullptr);
    EXPECT_EQ(table.LiveCount(), 0u);
    EXPECT_EQ(saved.LiveCount(), 0u)
        << "the saved copy kept the dead object's twin - the release reached one holder only";
}

// One handle, two holders of the kind: the shared handle addresses each table's OWN twin, and
// neither table's twin is the other's.
TEST(DirectGLESSlotTable, TwoTablesOfTheSameKindShareOneSlotAndKeepTheirOwnTwin) {
    using namespace MobileGL;
    constexpr MG_Pipe::MGPipeKind kKind = MG_Pipe::MGPipeKind::Fence;
    auto& slots = MG_Pipe::MGPipeSlots();
    const Uint32 liveBefore = slots.LiveCount(kKind);

    FakeSharedKindSlotTable a;
    FakeSharedKindSlotTable b;
    const MG_Pipe::MGPipeHandle handle = MintFor(kKind, 0xE1u);
    ASSERT_FALSE(MG_Pipe::MGPipeHandleIsNull(handle));
    a.GetOrCreate(handle) = MakeShared<FakeBackendObject>();
    (*a.FindByHandle(handle))->marker = 1;
    b.GetOrCreate(handle) = MakeShared<FakeBackendObject>();
    (*b.FindByHandle(handle))->marker = 2;

    EXPECT_EQ(slots.LiveCount(kKind), liveBefore + 1u)
        << "twinning one handle in two tables consumed more than the client's one slot";
    ASSERT_NE(a.FindByHandle(handle), nullptr);
    ASSERT_NE(b.FindByHandle(handle), nullptr);
    EXPECT_EQ((*a.FindByHandle(handle))->marker, 1);
    EXPECT_EQ((*b.FindByHandle(handle))->marker, 2);

    // TWO HOLDERS OF ONE SLOT is a real configuration (the ScopedDirectGLESTextureBindings fixture
    // holds a second live table of kind Texture for the length of a test);
    // OneDeathNoticeDropsTheTwinInEveryHolderOfTheKind below is the case for its death.
    EXPECT_TRUE(FakeSharedKindSlotTable::ReleaseTwinByHandle(handle));
    slots.Free(kKind, handle);
    EXPECT_EQ(slots.LiveCount(kKind), liveBefore) << "the shared slot outlived both holders";
}

// The round-4 review's minor 2, closed: one release, EVERY holder. Three holders here - two
// independent tables and a by-value copy, which is exactly what the fixture makes - and a fourth
// that never twinned the handle and must be untouched.
TEST(DirectGLESSlotTable, OneDeathNoticeDropsTheTwinInEveryHolderOfTheKind) {
    using namespace MobileGL;
    constexpr MG_Pipe::MGPipeKind kKind = MG_Pipe::MGPipeKind::Fence;
    auto& slots = MG_Pipe::MGPipeSlots();
    const Uint32 liveBefore = slots.LiveCount(kKind);
    const Uint32 holdersBefore = FakeSharedKindSlotTable::HolderCount();

    FakeSharedKindSlotTable a;
    FakeSharedKindSlotTable b;
    FakeSharedKindSlotTable bystander;
    const MG_Pipe::MGPipeHandle handle = MintFor(kKind, 0xE2u);
    const MG_Pipe::MGPipeHandle uninvolved = MintFor(kKind, 0xE3u);

    a.GetOrCreate(handle) = MakeShared<FakeBackendObject>();
    b.GetOrCreate(handle) = MakeShared<FakeBackendObject>();
    bystander.GetOrCreate(uninvolved) = MakeShared<FakeBackendObject>();
    const FakeSharedKindSlotTable copyOfA = a; // the fixture's saved registry
    EXPECT_EQ(FakeSharedKindSlotTable::HolderCount(), holdersBefore + 4u);

    // Observers on the twins, so "dropped" means destroyed and not merely unreachable.
    const std::weak_ptr<FakeBackendObject> twinA = *a.FindByHandle(handle);
    const std::weak_ptr<FakeBackendObject> twinB = *b.FindByHandle(handle);

    // ONE release.
    EXPECT_TRUE(FakeSharedKindSlotTable::ReleaseTwinByHandle(handle));

    EXPECT_EQ(a.FindByHandle(handle), nullptr) << "holder a kept the twin";
    EXPECT_EQ(b.FindByHandle(handle), nullptr) << "holder b kept the twin";
    EXPECT_EQ(copyOfA.LiveCount(), 0u) << "the by-value copy kept the twin";
    EXPECT_EQ(a.LiveCount(), 0u);
    EXPECT_EQ(b.LiveCount(), 0u);
    EXPECT_TRUE(twinA.expired()) << "a's twin is unreachable but still allocated";
    EXPECT_TRUE(twinB.expired()) << "b's twin is unreachable but still allocated";
    EXPECT_FALSE(FakeSharedKindSlotTable::ReleaseTwinByHandle(handle))
        << "a second release for the same handle found a twin to drop";

    // The holder that never twinned the handle is exactly as it was.
    EXPECT_EQ(bystander.LiveCount(), 1u);
    ASSERT_NE(bystander.FindByHandle(uninvolved), nullptr);

    slots.Free(kKind, handle);
    EXPECT_TRUE(FakeSharedKindSlotTable::ReleaseTwinByHandle(uninvolved));
    slots.Free(kKind, uninvolved);
    EXPECT_EQ(bystander.LiveCount(), 0u);
    EXPECT_EQ(slots.LiveCount(kKind), liveBefore);
}

// The sweep and both of its drivers are RETIRED, and this is
// the property that replaces them: an announced death releases the twin before the next creation
// asks for a slot, so NOTHING accumulates under object churn.
TEST(DirectGLESSlotTable, AnnouncedDeathKeepsObjectChurnFromAccumulatingWithoutASweep) {
    using namespace MobileGL;
    constexpr MG_Pipe::MGPipeKind kKind = MG_Pipe::MGPipeKind::Query;

    auto& slots = MG_Pipe::MGPipeSlots();
    constexpr Uint32 kChurn = 256u;
    const Uint32 highWaterBefore = slots.HighWater(kKind);
    const Uint32 liveBefore = slots.LiveCount(kKind);

    FakeSlotTable table;
    Uint32 peakLive = 0;
    for (Uint32 i = 0; i < kChurn; ++i) {
        const MG_Pipe::MGPipeHandle handle = MintFor(kKind, 0xF0000000ull + i);
        table.GetOrCreate(handle) = MakeShared<FakeBackendObject>();
        peakLive = std::max(peakLive, table.LiveCount());
        // What a real object's death delivers (Espryt's notice consumer releases by the handle
        // the notice carries; the client frees after it). That the six real classes do raise it
        // is EveryReKeyedObjectClassAnnouncesItsOwnDeath below.
        EXPECT_TRUE(FakeSlotTable::ReleaseTwinByHandle(handle));
        slots.Free(kKind, handle);
    }

    EXPECT_EQ(peakLive, 1u) << peakLive << " twins were live at once with " << kChurn
                            << " objects churned and every death announced - the release stopped dropping the twin";
    EXPECT_EQ(table.LiveCount(), 0u);
    EXPECT_EQ(slots.LiveCount(kKind), liveBefore) << "the churn leaked slots";
    // 2 and not 1: on a cold allocator the high-water mark counts the RESERVED slot 0
    // (kMGPipeFirstAllocatableSlot is 1) as well as the one slot this loop recycles.
    EXPECT_LE(slots.HighWater(kKind) - highWaterBefore, 2u)
        << "the slot space grew with the churn instead of being recycled";
}

// P2 step e2, the backend half. A sweep is a stand-in for a death notice; this is the release the
// notice drives. It is idempotent, and it is GENERATION-EXACT: a late release for a dead handle
// must not drop the twin of the slot's next owner.
TEST(DirectGLESSlotTable, AnAnnouncedDeathReturnsTheSlotWithoutASweep) {
    using namespace MobileGL;
    constexpr MG_Pipe::MGPipeKind kKind = MG_Pipe::MGPipeKind::Query;

    auto& slots = MG_Pipe::MGPipeSlots();
    const Uint32 liveBefore = slots.LiveCount(kKind);

    FakeSlotTable table;
    const MG_Pipe::MGPipeHandle handle = MintFor(kKind, 0x1E2A0001ull);
    table.GetOrCreate(handle) = MakeShared<FakeBackendObject>();
    EXPECT_EQ(slots.LiveCount(kKind), liveBefore + 1u);

    EXPECT_TRUE(FakeSlotTable::ReleaseTwinByHandle(handle));
    EXPECT_EQ(table.LiveCount(), 0u) << "the twin survived its own release";
    EXPECT_EQ(table.FindByHandle(handle), nullptr);
    // Idempotent: a repeated release finds nothing and says so.
    EXPECT_FALSE(FakeSlotTable::ReleaseTwinByHandle(handle));
    slots.Free(kKind, handle);
    EXPECT_EQ(slots.LiveCount(kKind), liveBefore) << "the slot was not returned to the allocator";

    // The successor at the recycled slot, and then a LATE release naming the dead generation.
    const MG_Pipe::MGPipeHandle successor = MintFor(kKind, 0x1E2A0002ull);
    ASSERT_EQ(successor.Slot, handle.Slot);
    table.GetOrCreate(successor) = MakeShared<FakeBackendObject>();
    EXPECT_FALSE(FakeSlotTable::ReleaseTwinByHandle(handle))
        << "a release for a dead generation dropped the slot's next owner's twin";
    EXPECT_NE(table.FindByHandle(successor), nullptr);
    EXPECT_TRUE(FakeSlotTable::ReleaseTwinByHandle(successor));
    slots.Free(kKind, successor);
}

// The firing side of e2, on ALL SIX re-keyed object classes - the round-3 review's MAJOR 3.
// Until this round only ProgramObject and RenderbufferObject raised the notice and the other
// four discovered their death in a sweep; the sweep is now retired, so a class that stopped
// announcing would leak its twin and the driver storage that twin owns for the life of the
// process. The notice has to arrive when the LAST SharedPtr drops - not when glDelete* marks
// the name, because a still-bound object goes on living - so the objects are simply dropped.
TEST(DirectGLESSlotTable, EveryReKeyedObjectClassAnnouncesItsOwnDeath) {
    using namespace MobileGL;

    static Vector<std::pair<MG_Pipe::MGPipeKind, Uint64>> notices;
    notices.clear();
    const MG_State::GLState::StateObjectDeathOps recording = {
        .OnDestroyed = [](MG_Pipe::MGPipeKind kind, Uint64 lifetimeId,
                          MG_Pipe::MGPipeHandle) { notices.emplace_back(kind, lifetimeId); },
    };
    const MG_State::GLState::StateObjectDeathOps* previous = MG_State::GLState::GetStateObjectDeathOps();
    MG_State::GLState::SetStateObjectDeathOps(&recording);

    Vector<std::pair<MG_Pipe::MGPipeKind, Uint64>> expected;
    Uint64 bufferLifetimeId = 0;
    {
        auto program = MakeShared<MG_State::GLState::ProgramObject>(0u);
        auto renderbuffer = MakeShared<MG_State::GLState::RenderbufferObject>(0u);
        auto texture = MakeShared<MG_State::GLState::TextureObject2D>(0u);
        auto framebuffer = MakeShared<MG_State::GLState::FramebufferObject>(1u);
        auto sampler = MakeShared<MG_State::GLState::SamplerObject>(0u);
        auto vertexArray = MakeShared<MG_State::GLState::VertexArrayObject>(0u);

        expected.emplace_back(MG_Pipe::MGPipeKind::ShaderCso, program->GetLifetimeId());
        expected.emplace_back(MG_Pipe::MGPipeKind::Renderbuffer, renderbuffer->GetLifetimeId());
        expected.emplace_back(MG_Pipe::MGPipeKind::Texture, texture->GetLifetimeId());
        expected.emplace_back(MG_Pipe::MGPipeKind::Framebuffer, framebuffer->GetLifetimeId());
        expected.emplace_back(MG_Pipe::MGPipeKind::SamplerCso, sampler->GetLifetimeId());
        expected.emplace_back(MG_Pipe::MGPipeKind::VertexElementsCso, vertexArray->GetLifetimeId());

        // P3a, and it is DELIBERATELY NOT in `expected`: the buffer is the seventh re-keyed
        // class and the only one whose death does not travel on this notice. The catalog
        // has a call for it - resource_destroy - so no seventh NotifyStateObjectDestroyed
        // raiser was added (D-L). StateObjectDeathNotice.h exists for kinds that have NO
        // such call, and a buffer raising one too would be two death signals for one object,
        // i.e. a slot freed twice and a successor's twin dropped under it.
        auto bufferObject = MakeShared<MG_State::GLState::BufferObject>(0u);
        bufferLifetimeId = bufferObject->GetLifetimeId();

        EXPECT_TRUE(notices.empty()) << "a live object announced its own death";
    }

    MG_State::GLState::SetStateObjectDeathOps(previous);

    EXPECT_EQ(std::find(notices.begin(), notices.end(), std::make_pair(MG_Pipe::MGPipeKind::Buffer, bufferLifetimeId)),
              notices.end())
        << "a BufferObject raised a state-object death notice; P3a routes buffer death through "
           "resource_destroy instead (D-L), and both firing would free the slot twice";

    // Membership rather than a count or an order: every TextureObjectBase owns a private
    // SamplerObject (TextureObject.cpp), so tearing a texture down legitimately raises a
    // SamplerCso notice as well. What must hold is that each of the six classes announced its
    // OWN id under its OWN kind.
    for (const auto& want : expected) {
        EXPECT_NE(std::find(notices.begin(), notices.end(), want), notices.end())
            << "kind " << static_cast<Uint32>(want.first) << " lifetime id " << want.second
            << " was destroyed without announcing it, so its twin would wait for a sweep that "
               "this arm no longer runs";
    }
}

// ... and that the backend actually installs a consumer for it, rather than the two halves
// each being fine on their own. Registered from ResolveEsprytSlotTablesArm(), i.e. exactly
// when the arm that can answer a notice is the arm that runs.
TEST(DirectGLESSlotTable, TheHandleArmInstallsTheDeathNoticeConsumer) {
    using namespace MobileGL;

    if (!MG_Backend::DirectGLES::EsprytSlotTablesEnabled()) {
        GTEST_SKIP() << "the legacy arm keys on the frontend address and cannot answer a notice";
    }
    ASSERT_NE(MG_State::GLState::GetStateObjectDeathOps(), nullptr)
        << "the handle arm runs but nothing consumes a death notice, so every twin still waits "
           "for a garbage sweep";
    EXPECT_NE(MG_State::GLState::GetStateObjectDeathOps()->OnDestroyed, nullptr);
}

// The gate on MAJOR 1 of the round-2 review: this binary's OTHER 82 cases - among them every
// D13 "must not break" item - are only evidence about this package if they run on the arm this
// package wrote. Before EsprytSlotArmEnvironment existed they did not, in any build directory
// the P2 brief defines, and nothing said so; a gdb breakpoint on MGPipeSlotAllocator::Acquire
// was the only way to find out. This case is that breakpoint, made falsifiable: delete the
// environment and it goes red, and it goes red naming the arm rather than the symptom.
TEST(DirectGLESSlotTable, TheTwinRegistryCasesInThisBinaryRunOnTheHandleArm) {
    const char* knob = std::getenv("MOBILEGL_PIPE_PUSH");
    if (knob != nullptr && *knob != '\0') {
        GTEST_SKIP() << "the operator pinned the arm with MOBILEGL_PIPE_PUSH=" << knob;
    }
    EXPECT_TRUE(MobileGL::MG_Backend::DirectGLES::EsprytSlotTablesEnabled())
        << "a push build of SanityTest resolved the LEGACY twin registry, so every case in this "
           "binary that builds a twin - the scratch-FBO scrub, the three context-generation "
           "guards, the sampled-set staleness walk, ScopedDirectGLESTextureBindings - is "
           "exercising code this package did not change";
    EXPECT_NE(MobileGL::MG_Config::Features.PipePush & MobileGL::MG_Pipe::kMGPipeSubsystemEsprytSlots, 0ull);
}

namespace {
    // One kind's worth of the walk the re-key exists for - acquire, look up by object, look up
    // by handle, delete, re-acquire - driven through the REAL registry global that every
    // shipping path uses, and therefore through StateBackendObjectRegistry's arm dispatch.
    //
    // That "through the real registry" is the whole point of this helper. The eleven
    // DirectGLESSlotTable cases above drive BackendSlotTable directly on the throwaway kinds
    // Query and Fence, so they would pass unchanged had the six registries never been re-keyed;
    // and of the D13 "must not break" cases only the sampled-set staleness walk makes a twin at
    // all, all four of them of kind Texture. Five of the six re-keyed kinds therefore had no
    // case that could go red for the switch-over. This is that case.
    //
    // No backend twin is constructed: every one of the six twin classes generates a driver id
    // in its constructor, and none of that is what was re-keyed. What is asserted instead is
    // that GetOrCreate, Find(object) and FindByHandle(handle) all name the SAME twin storage,
    // that the handle is a real {slot, gen} rather than the null handle the legacy arm answers,
    // and that a successor object landing on the freed slot gets a different Gen while the
    // predecessor's handle resolves to nothing.
    template <typename Registry, typename MakeObject>
    void ExpectTheHandleArmDrivesThisKind(const char* kindName, MobileGL::MG_Pipe::MGPipeKind kind, Registry& registry,
                                          MakeObject make) {
        using namespace MobileGL;

        auto first = make();
        ASSERT_NE(first, nullptr) << kindName;
        // The client's mint (the record would carry this handle), then the backend's adoption.
        const Uint64 firstLifetimeId = first->GetLifetimeId();
        const MG_Pipe::MGPipeHandle firstHandle = MG_Pipe::MGPipeSlots().Acquire(kind, firstLifetimeId);
        ASSERT_FALSE(MG_Pipe::MGPipeHandleIsNull(firstHandle)) << kindName;
        auto* const firstTwin = registry.GetOrCreateByHandle(firstHandle);
        ASSERT_NE(firstTwin, nullptr) << kindName
                                      << ": the real registry refused a handle the client minted, so this kind is "
                                         "not running on the {slot, gen} arm at all";
        ASSERT_NE(MG_State::GLState::GetStateObjectDeathOps(), nullptr)
            << kindName << ": no death-notice consumer is installed";
        EXPECT_EQ(registry.FindByHandle(firstHandle), firstTwin)
            << kindName << ": the handle does not address the twin GetOrCreateByHandle handed back";

        // The frontend object dies. NOTHING below sweeps - the destructor's own notice (which
        // carries the handle) releases the twin and the client frees the slot after it, which is
        // what makes this the e2/e3 pair end to end.
        first.reset();
        EXPECT_EQ(registry.FindByHandle(firstHandle), nullptr)
            << kindName << ": the twin outlived the announced death of its object";
        EXPECT_TRUE(MG_Pipe::MGPipeHandleIsNull(MG_Pipe::MGPipeSlots().FindByLifetimeId(kind, firstLifetimeId)))
            << kindName << ": the slot was still held after its object announced its death";

        auto second = make();
        ASSERT_NE(second, nullptr) << kindName;
        const MG_Pipe::MGPipeHandle secondHandle = MG_Pipe::MGPipeSlots().Acquire(kind, second->GetLifetimeId());
        ASSERT_FALSE(MG_Pipe::MGPipeHandleIsNull(secondHandle)) << kindName;
        EXPECT_EQ(secondHandle.Slot, firstHandle.Slot)
            << kindName
            << ": the freed slot was not handed back, so this walk did not exercise "
               "the recycle it exists to test";
        EXPECT_NE(secondHandle.Gen, firstHandle.Gen)
            << kindName
            << ": Gen did not move on slot reuse - the predecessor's handle would "
               "resolve to the successor's twin";
        auto* const secondTwin = registry.GetOrCreateByHandle(secondHandle);
        ASSERT_NE(secondTwin, nullptr) << kindName;
        EXPECT_EQ(registry.FindByHandle(firstHandle), nullptr) << kindName << ": the STALE handle resolved to a twin";
        EXPECT_EQ(registry.FindByHandle(secondHandle), secondTwin) << kindName;

        second.reset();
        EXPECT_EQ(registry.FindByHandle(secondHandle), nullptr) << kindName;
    }
} // namespace

// The gate on MAJOR 2 of the round-3 review: every kind this package re-keyed, exercised
// through the registry the shipping code calls, on the arm this package wrote.
TEST(DirectGLESSlotTable, EverySwitchedOverKindResolvesItsTwinThroughTheHandleArm) {
    using namespace MobileGL;
    using namespace MobileGL::MG_Backend::DirectGLES;
    using namespace MobileGL::MG_State::GLState;

    if (!EsprytSlotTablesEnabled()) {
        GTEST_SKIP() << "the legacy arm keys twins on the frontend heap address and answers the "
                        "null handle, so there is no {slot, gen} walk to drive";
    }

    ExpectTheHandleArmDrivesThisKind("Texture", MG_Pipe::MGPipeKind::Texture, TextureImpl::g_backendTextureObjects,
                                     [] { return SharedPtr<ITextureObject>(MakeShared<TextureObject2D>(0u)); });
    ExpectTheHandleArmDrivesThisKind("Framebuffer", MG_Pipe::MGPipeKind::Framebuffer,
                                     FramebufferImpl::g_backendFramebufferObjects,
                                     [] { return MakeShared<FramebufferObject>(1u); });
    ExpectTheHandleArmDrivesThisKind("Renderbuffer", MG_Pipe::MGPipeKind::Renderbuffer,
                                     RenderbufferImpl::g_backendRenderbufferObjects,
                                     [] { return MakeShared<RenderbufferObject>(0u); });
    ExpectTheHandleArmDrivesThisKind("SamplerCso", MG_Pipe::MGPipeKind::SamplerCso,
                                     SamplerImpl::g_backendSamplerObjects,
                                     [] { return MakeShared<SamplerObject>(0u); });
    ExpectTheHandleArmDrivesThisKind("ShaderCso", MG_Pipe::MGPipeKind::ShaderCso, PrgramImpl::g_backendProgramObjects,
                                     [] { return MakeShared<ProgramObject>(0u); });
    ExpectTheHandleArmDrivesThisKind("VertexElementsCso", MG_Pipe::MGPipeKind::VertexElementsCso,
                                     VertexArrayImpl::g_backendVertexArrayObjects,
                                     [] { return MakeShared<VertexArrayObject>(0u); });

    // P3a: the SEVENTH table, and the only one the helper above cannot drive - which is the
    // point of it. Every other kind is a TwinRegistry whose GetOrCreate MINTS the handle off a
    // frontend object's lifetime id from inside MG_Backend; this one is a bare BackendSlotTable
    // that only ever receives a handle the CALL carried, so there is no HandleOf, no
    // Find(object), no stateRef and no death notice. Its walk is the family's own:
    // client mints -> backend twins by handle -> resource_destroy retires the twin -> the
    // CLIENT frees the slot, in that order (D-L), and a successor at the recycled slot gets a
    // Gen that leaves the predecessor's handle resolving to nothing.
    {
        using MobileGL::MG_Backend::DirectGLES::BufferImpl::g_backendBufferResources;
        using MobileGL::MG_Backend::DirectGLES::BufferImpl::GLESBufferResource;
        auto& table = g_backendBufferResources;

        auto owner = MakeShared<BufferObject>(0u);
        const MG_Pipe::MGPipeHandle first =
            MG_Pipe::MGPipeSlots().Acquire(MG_Pipe::MGPipeKind::Buffer, owner->GetLifetimeId());
        ASSERT_FALSE(MG_Pipe::MGPipeHandleIsNull(first))
            << "Buffer: the client allocator minted no handle for a live buffer";
        auto& firstTwin = table.GetOrCreate(first);
        firstTwin = MakeShared<GLESBufferResource>();
        const GLESBufferResource* const firstRaw = firstTwin.get();
        EXPECT_EQ(table.FindByHandle(first), &firstTwin)
            << "Buffer: the handle does not address the twin GetOrCreate handed back";

        // resource_destroy: the twin comes OUT first (so the pool / delete / deferred-release
        // decision is reached with the entry already retired), and only then does the client
        // free the slot - the allocator forgets the lifetime id on Free.
        const SharedPtr<GLESBufferResource> released = table.ReleaseByHandle(first);
        EXPECT_NE(released, nullptr) << "Buffer: resource_destroy found no twin to retire";
        EXPECT_EQ(table.FindByHandle(first), nullptr) << "Buffer: the twin outlived its resource_destroy";
        MG_Pipe::MGPipeSlots().Free(MG_Pipe::MGPipeKind::Buffer, first);

        auto successor = MakeShared<BufferObject>(0u);
        const MG_Pipe::MGPipeHandle second =
            MG_Pipe::MGPipeSlots().Acquire(MG_Pipe::MGPipeKind::Buffer, successor->GetLifetimeId());
        ASSERT_FALSE(MG_Pipe::MGPipeHandleIsNull(second)) << "Buffer";
        EXPECT_EQ(second.Slot, first.Slot)
            << "Buffer: the freed slot was not handed back, so this walk did not exercise the "
               "recycle it exists to test";
        EXPECT_NE(second.Gen, first.Gen)
            << "Buffer: Gen did not move on slot reuse - the predecessor's handle would resolve "
               "to the successor's storage, which is the ABA the {slot, gen} key exists to stop";
        EXPECT_EQ(table.FindByHandle(first), nullptr) << "Buffer: the STALE handle resolved to a twin";

        auto& secondTwin = table.GetOrCreate(second);
        EXPECT_EQ(secondTwin, nullptr)
            << "Buffer: a resource at a recycled slot inherited its predecessor's backend storage";
        secondTwin = MakeShared<GLESBufferResource>();
        EXPECT_EQ(table.FindByHandle(second), &secondTwin) << "Buffer";
        EXPECT_NE(table.FindByHandle(second)->get(), firstRaw) << "Buffer";

        table.ReleaseByHandle(second);
        MG_Pipe::MGPipeSlots().Free(MG_Pipe::MGPipeKind::Buffer, second);
    }

    // P4a: the EIGHTH table and the SIXTH kind - the sampler view, which is the only kind in
    // the phase with no frontend object at all. MobileGL has no sampler-view class: GL binds a
    // texture to a unit and the sampler uniform's type plus the two completeness predicates
    // decide what the shader sees, a one-view-per-slot model IS that resolved form, and the
    // resolution moves to the CLIENT (D-F3). So this table is handle-keyed only, like the
    // buffer resource table above, and its twin owns no driver id whatsoever - what it holds is
    // the server's memo of one resolved view plus the raw-depth-fetch substitution decision,
    // which is one of the two backend post-processings ARCHITECTURE.md §5.5 keeps on the server.
    //
    // The handle is minted off the TEXTURE's lifetime id (D-F2: one view per ITextureObject),
    // which is what makes HandleOf resolve at all - and it is legal precisely because the two
    // kinds have separate slot spaces, so the same lifetime id names a Texture slot and a
    // SamplerViewCso slot without either shadowing the other.
    {
        using MobileGL::MG_Backend::DirectGLES::SamplerViewImpl::BackendSamplerViewObject;
        using MobileGL::MG_Backend::DirectGLES::SamplerViewImpl::g_backendSamplerViews;
        auto& table = g_backendSamplerViews;

        SharedPtr<ITextureObject> owner = MakeShared<TextureObject2D>(0u);
        const MG_Pipe::MGPipeHandle first =
            MG_Pipe::MGPipeSlots().Acquire(MG_Pipe::MGPipeKind::SamplerViewCso, owner->GetLifetimeId());
        ASSERT_FALSE(MG_Pipe::MGPipeHandleIsNull(first))
            << "SamplerViewCso: the client allocator minted no handle for a live texture's view";

        // The same lifetime id, two kinds, two independent slot spaces.
        const MG_Pipe::MGPipeHandle textureHandle =
            MG_Pipe::MGPipeSlots().FindByLifetimeId(MG_Pipe::MGPipeKind::Texture, owner->GetLifetimeId());
        EXPECT_FALSE(first == textureHandle)
            << "SamplerViewCso: the view handle and the texture handle are the same {slot, gen}, so "
               "one kind's slot space is aliasing the other's";

        auto& firstTwin = table.GetOrCreate(first);
        firstTwin = MakeShared<BackendSamplerViewObject>();
        firstTwin->SyncedSerial = 0xABCDEFull;
        const BackendSamplerViewObject* const firstRaw = firstTwin.get();
        EXPECT_EQ(table.FindByHandle(first), &firstTwin)
            << "SamplerViewCso: the handle does not address the twin GetOrCreate handed back";

        const SharedPtr<BackendSamplerViewObject> released = table.ReleaseByHandle(first);
        EXPECT_NE(released, nullptr) << "SamplerViewCso: delete_sampler_view found no twin to retire";
        EXPECT_EQ(table.FindByHandle(first), nullptr) << "SamplerViewCso: the twin outlived its delete_sampler_view";
        MG_Pipe::MGPipeSlots().Free(MG_Pipe::MGPipeKind::SamplerViewCso, first);

        auto successorOwner = MakeShared<TextureObject2D>(0u);
        const MG_Pipe::MGPipeHandle second =
            MG_Pipe::MGPipeSlots().Acquire(MG_Pipe::MGPipeKind::SamplerViewCso, successorOwner->GetLifetimeId());
        ASSERT_FALSE(MG_Pipe::MGPipeHandleIsNull(second)) << "SamplerViewCso";
        EXPECT_EQ(second.Slot, first.Slot)
            << "SamplerViewCso: the freed slot was not handed back, so this walk did not exercise "
               "the recycle it exists to test";
        EXPECT_NE(second.Gen, first.Gen)
            << "SamplerViewCso: Gen did not move on slot reuse - the predecessor's handle would "
               "resolve to the successor's view, which is the ABA the {slot, gen} key exists to stop";
        EXPECT_EQ(table.FindByHandle(first), nullptr) << "SamplerViewCso: the STALE handle resolved";

        auto& secondTwin = table.GetOrCreate(second);
        EXPECT_EQ(secondTwin, nullptr)
            << "SamplerViewCso: a view at a recycled slot inherited its predecessor's memo, so the "
               "raw-depth-fetch decision of a dead texture would be replayed for a live one";
        secondTwin = MakeShared<BackendSamplerViewObject>();
        EXPECT_NE(table.FindByHandle(second)->get(), firstRaw) << "SamplerViewCso";

        // BACKWARD generations are REFUSED rather than adopted, exactly as they are on every
        // other handle-keyed table (SlotTables.h:301-321). Forward is a recycle; adopting a
        // backward one would retire the incumbent LIVE twin and then stamp the slot back to the
        // dead view's generation.
        //
        // m-8: THE FIRST ASSERTION BELOW CANNOT DISTINGUISH THE TWO OUTCOMES and its message
        // must not claim it does. GetOrCreate(handle) calls entry.backend.reset() before it
        // stamps, so an ADOPTED backward generation yields a null BackendPtr& just as a refused
        // one does. What separates refusal from adoption is the SECOND assertion: after an
        // adoption the live twin at `second` is gone. The first is kept because a non-null there
        // would mean the table handed back the incumbent's own twin under the dead handle, which
        // is a third outcome and a worse one.
        auto& stale = table.GetOrCreate(first);
        EXPECT_EQ(stale, nullptr) << "SamplerViewCso: a stale handle was answered with the LIVE twin at its slot (this "
                                     "assertion cannot tell a refusal from an adoption - the next one does)";
        EXPECT_NE(table.FindByHandle(second), nullptr)
            << "SamplerViewCso: the live twin was destroyed by a handle from its slot's past - "
               "the backward generation was ADOPTED rather than refused";

        table.ReleaseByHandle(second);
        MG_Pipe::MGPipeSlots().Free(MG_Pipe::MGPipeKind::SamplerViewCso, second);
    }
}

// P4a (ID-8): the backend death notice is the REDUNDANT SECOND PATH for every kind the client
// mints, and it must be IDEMPOTENT - the client's own helper emits the wire delete, raises this
// notice and frees the slot, in that order, so whichever of the two frees first wins and the
// other must find nothing and do nothing.
//
// Driven through the REAL consumer the backend installed rather than through a recording stub:
// what is under test is Espryt's OnFrontendStateObjectDestroyed arm, including the SamplerViewCso
// arm P4a adds, and a stub would prove only that the test can call itself.
TEST(DirectGLESSlotTable, ADeathNoticeForEveryP4aKindIsIdempotent) {
    using namespace MobileGL;
    using namespace MobileGL::MG_Backend::DirectGLES;
    using namespace MobileGL::MG_State::GLState;

    if (!EsprytSlotTablesEnabled()) {
        GTEST_SKIP() << "the legacy arm keys twins on the frontend heap address and cannot answer "
                        "a death notice at all";
    }

    const MG_State::GLState::StateObjectDeathOps* ops = MG_State::GLState::GetStateObjectDeathOps();
    ASSERT_NE(ops, nullptr) << "the backend installed no death-notice consumer";
    ASSERT_NE(ops->OnDestroyed, nullptr);

    // The sampler view first, because it is the arm P4a adds and the only kind whose notice
    // names a lifetime id belonging to ANOTHER object (the texture the view was minted off).
    {
        using SamplerViewImpl::BackendSamplerViewObject;
        using SamplerViewImpl::g_backendSamplerViews;

        auto owner = MakeShared<TextureObject2D>(0u);
        const Uint64 lifetimeId = owner->GetLifetimeId();
        const MG_Pipe::MGPipeHandle view =
            MG_Pipe::MGPipeSlots().Acquire(MG_Pipe::MGPipeKind::SamplerViewCso, lifetimeId);
        ASSERT_FALSE(MG_Pipe::MGPipeHandleIsNull(view));
        g_backendSamplerViews.GetOrCreate(view) = MakeShared<BackendSamplerViewObject>();
        ASSERT_NE(g_backendSamplerViews.FindByHandle(view), nullptr);

        ops->OnDestroyed(MG_Pipe::MGPipeKind::SamplerViewCso, lifetimeId, view);
        EXPECT_EQ(g_backendSamplerViews.FindByHandle(view), nullptr)
            << "the sampler-view notice left the twin behind, so the slot's next owner would "
               "inherit a dead texture's resolved view";

        // The second path, in the order the client's helper runs it: the notice, then the Free
        // (since P13 the notice releases by handle and never frees - the slot is the client's).
        // A redundant notice before and after the Free finds nothing to release.
        ops->OnDestroyed(MG_Pipe::MGPipeKind::SamplerViewCso, lifetimeId, view);
        MG_Pipe::MGPipeSlots().Free(MG_Pipe::MGPipeKind::SamplerViewCso, view);
        ops->OnDestroyed(MG_Pipe::MGPipeKind::SamplerViewCso, lifetimeId, view);
        EXPECT_EQ(g_backendSamplerViews.FindByHandle(view), nullptr);
        EXPECT_TRUE(MG_Pipe::MGPipeHandleIsNull(
            MG_Pipe::MGPipeSlots().FindByLifetimeId(MG_Pipe::MGPipeKind::SamplerViewCso, lifetimeId)))
            << "the Free did not return the slot";

        // And the slot really is back: a successor gets it with a moved generation, which is
        // the property a double free would break by skipping one.
        auto successor = MakeShared<TextureObject2D>(0u);
        const MG_Pipe::MGPipeHandle reused =
            MG_Pipe::MGPipeSlots().Acquire(MG_Pipe::MGPipeKind::SamplerViewCso, successor->GetLifetimeId());
        EXPECT_EQ(reused.Slot, view.Slot);
        EXPECT_NE(reused.Gen, view.Gen);
        MG_Pipe::MGPipeSlots().Free(MG_Pipe::MGPipeKind::SamplerViewCso, reused);
    }

    // The five kinds that DO have a frontend object: their notice is raised by the object's own
    // destructor today and by the client's helper after P4a's client packages land, so it is
    // delivered twice for one death. A second delivery must be a no-op rather than a second
    // free - which is what would drop a successor's twin under it.
    struct KindCase {
        const char* name;
        MG_Pipe::MGPipeKind kind;
        Uint64 lifetimeId;
        // m-9: the handle the object held before it died, so the ABA leg below can prove the
        // slot came back AT A MOVED GENERATION. ID-8's third case ("a notice for a slot
        // re-minted at a new generation") was covered for SamplerViewCso only; a double free
        // skips a generation, and nothing here would have caught that for the other five.
        MG_Pipe::MGPipeHandle handle;
    };
    Vector<KindCase> cases;
    {
        auto texture = MakeShared<TextureObject2D>(0u);
        auto renderbuffer = MakeShared<RenderbufferObject>(0u);
        auto framebuffer = MakeShared<FramebufferObject>(1u);
        auto sampler = MakeShared<SamplerObject>(0u);
        auto program = MakeShared<ProgramObject>(0u);

        // The client's mint, then the backend's adoption by that handle.
        const auto handleFor = [](MG_Pipe::MGPipeKind kind, Uint64 lifetimeId) {
            return MG_Pipe::MGPipeSlots().Acquire(kind, lifetimeId);
        };
        (void)TextureImpl::g_backendTextureObjects.GetOrCreateByHandle(
            handleFor(MG_Pipe::MGPipeKind::Texture, texture->GetLifetimeId()));
        (void)RenderbufferImpl::g_backendRenderbufferObjects.GetOrCreateByHandle(
            handleFor(MG_Pipe::MGPipeKind::Renderbuffer, renderbuffer->GetLifetimeId()));
        (void)FramebufferImpl::g_backendFramebufferObjects.GetOrCreateByHandle(
            handleFor(MG_Pipe::MGPipeKind::Framebuffer, framebuffer->GetLifetimeId()));
        (void)SamplerImpl::g_backendSamplerObjects.GetOrCreateByHandle(
            handleFor(MG_Pipe::MGPipeKind::SamplerCso, sampler->GetLifetimeId()));
        (void)PrgramImpl::g_backendProgramObjects.GetOrCreateByHandle(
            handleFor(MG_Pipe::MGPipeKind::ShaderCso, program->GetLifetimeId()));
        cases.push_back({"Texture", MG_Pipe::MGPipeKind::Texture, texture->GetLifetimeId(),
                         handleFor(MG_Pipe::MGPipeKind::Texture, texture->GetLifetimeId())});
        cases.push_back({"Renderbuffer", MG_Pipe::MGPipeKind::Renderbuffer, renderbuffer->GetLifetimeId(),
                         handleFor(MG_Pipe::MGPipeKind::Renderbuffer, renderbuffer->GetLifetimeId())});
        cases.push_back({"Framebuffer", MG_Pipe::MGPipeKind::Framebuffer, framebuffer->GetLifetimeId(),
                         handleFor(MG_Pipe::MGPipeKind::Framebuffer, framebuffer->GetLifetimeId())});
        cases.push_back({"SamplerCso", MG_Pipe::MGPipeKind::SamplerCso, sampler->GetLifetimeId(),
                         handleFor(MG_Pipe::MGPipeKind::SamplerCso, sampler->GetLifetimeId())});
        cases.push_back({"ShaderCso", MG_Pipe::MGPipeKind::ShaderCso, program->GetLifetimeId(),
                         handleFor(MG_Pipe::MGPipeKind::ShaderCso, program->GetLifetimeId())});

        for (const auto& one : cases) {
            EXPECT_FALSE(MG_Pipe::MGPipeHandleIsNull(MG_Pipe::MGPipeSlots().FindByLifetimeId(one.kind, one.lifetimeId)))
                << one.name << ": nothing was twinned, so this walk proves nothing";
        }
        // The real destructors run here and raise the first notice.
    }

    for (const auto& one : cases) {
        EXPECT_TRUE(MG_Pipe::MGPipeHandleIsNull(MG_Pipe::MGPipeSlots().FindByLifetimeId(one.kind, one.lifetimeId)))
            << one.name << ": the object's own death did not return its slot";
        // Second and third deliveries of the dead handle: nothing to release, no abort.
        ops->OnDestroyed(one.kind, one.lifetimeId, one.handle);
        ops->OnDestroyed(one.kind, one.lifetimeId, one.handle);
        EXPECT_TRUE(MG_Pipe::MGPipeHandleIsNull(MG_Pipe::MGPipeSlots().FindByLifetimeId(one.kind, one.lifetimeId)))
            << one.name << ": a redundant notice resurrected a mapping";

        // m-9, THE ABA LEG: the slot really came back, and its generation MOVED. Two redundant
        // notices plus the object's own death are three chances to free one slot twice, and a
        // double free is invisible in every assertion above - it shows up here, as a successor
        // handed the same {slot, gen} the dead object held, which is precisely the handle a
        // surviving memo would still be naming.
        auto successor = MakeShared<TextureObject2D>(0u);
        const MG_Pipe::MGPipeHandle reused = MG_Pipe::MGPipeSlots().Acquire(one.kind, successor->GetLifetimeId());
        ASSERT_FALSE(MG_Pipe::MGPipeHandleIsNull(reused)) << one.name;
        if (reused.Slot == one.handle.Slot) {
            EXPECT_NE(reused.Gen, one.handle.Gen) << one.name
                                                  << ": the slot came back at the SAME generation, so a memo holding "
                                                     "the dead object's handle would resolve to its successor's twin";
        }
        MG_Pipe::MGPipeSlots().Free(one.kind, reused);
    }
}

// The two-holder fix, end to end through the REAL Texture registry and the REAL destructor:
// a by-value copy of TextureImpl::g_backendTextureObjects - which is precisely what
// ScopedDirectGLESTextureBindings keeps in `previousRegistry` for the length of a test - must
// drop the twin on the same notice the registry global does, with no sweep and no second call.
TEST(DirectGLESSlotTable, ASavedCopyOfARealRegistryDropsTheTwinOnTheSameNotice) {
    using namespace MobileGL;
    using namespace MobileGL::MG_Backend::DirectGLES;
    using namespace MobileGL::MG_State::GLState;

    if (!EsprytSlotTablesEnabled()) {
        GTEST_SKIP() << "the legacy arm keys twins on the frontend heap address and cannot "
                        "answer a death notice";
    }

    auto& registry = TextureImpl::g_backendTextureObjects;
    SharedPtr<ITextureObject> texture = MakeShared<TextureObject2D>(0u);
    const MG_Pipe::MGPipeHandle handle =
        MG_Pipe::MGPipeSlots().Acquire(MG_Pipe::MGPipeKind::Texture, texture->GetLifetimeId());
    ASSERT_FALSE(MG_Pipe::MGPipeHandleIsNull(handle));
    ASSERT_NE(registry.GetOrCreateByHandle(handle), nullptr);

    // The fixture's shape: copy the registry while the twin is live.
    auto saved = registry;
    ASSERT_NE(saved.FindByHandle(handle), nullptr) << "the copy did not carry the live entry";

    // The real destructor raises the real notice; nothing else runs.
    texture.reset();
    EXPECT_EQ(registry.FindByHandle(handle), nullptr) << "the registry global kept the twin";
    EXPECT_EQ(saved.FindByHandle(handle), nullptr)
        << "the saved copy kept the dead texture's twin - the dispatcher told one holder only";
}

TEST(DirectGLESBufferDrawProbe, CpuReadsRejectStaleMappedBacking) {
    using namespace MobileGL;
    using namespace MobileGL::MG_Backend::DirectGLES::BufferImpl;
    Uint8 mapByte = 1, shadowByte = 2;
    GLESBufferResource resource;
    resource.persistentMapped = true;
    resource.persistentPtr = &mapByte;
    resource.contextGeneration = CurrentBufferContextGeneration();
    EXPECT_EQ(SplitHostBytesForCpuRead(resource, {}, "test"), &mapByte);
    --resource.contextGeneration;
    EXPECT_EQ(SplitHostBytes(resource), nullptr);
    EXPECT_EQ(SplitHostBytesForCpuRead(resource, {}, "test"), nullptr);
    resource.hostBytes = &shadowByte;
    EXPECT_EQ(SplitHostBytesForCpuRead(resource, {}, "test"), &shadowByte);
}



// R-8's NEGATIVE CONTROL, at the level of the probe above rather than at the level of the
// accessor. `CapsMirrorTest.AMaskWithoutAFamilyRefusesItAndNamesIt` already pins that
// `ServerConsumes` counts and names a refusal; what it cannot pin is that the LIVENESS GATE
// the probe above depends on actually asks it. This case is the pair: the op table is
// registered - so the pre-R-8 read (`MGPipeGetResourceOps() != nullptr`) would answer
// "enabled" - and the caps mask is EMPTY, so the only honest answer is "no consumer".
//
// AND THE REFUSAL IS COUNTED, NOT INFERRED. "No record appeared" is satisfied by a client that
// never ran at all: a typo in the fixture, a subsystem bit left clear, a BufferObject that
// threw. Asking `ConsumerRefusals()` for a DELTA and `LastRefusedSubsystem()` for the family's
// own bit is a statement that the gate was reached, asked the mirror, and was told no - which
// is the fact R-8 exists to establish. Put `MGPipeGetResourceOps() != nullptr` back into
// MGPipeResourceSubsystemEnabled() and this goes red on the record, not on the counter.


// P3a REWORK M-1's gate (contract-review M2). The minting overload's symmetric `!=` is safe
// because its handle comes out of the allocator and can never be behind the entry; the HANDLE
// overload's input ARRIVES in a payload, so a generation BEHIND the live entry's is reachable -
// and adopting it destroyed the incumbent's twin (a driver id, a persistent map, a pooled
// store, dropped by a defaulted destructor that deletes nothing) and stamped the slot back to
// the dead generation, after which the incumbent's own FindByHandle refused it.
TEST(DirectGLESSlotTable, AGenerationBehindTheLiveTwinIsRefusedRatherThanAdopted) {
    using namespace MobileGL;
    using namespace MobileGL::MG_Backend::DirectGLES;

    FakeSlotTable table;
    const MG_Pipe::MGPipeHandle current{7u, 2u};
    const MG_Pipe::MGPipeHandle stale{7u, 1u};

    auto& incumbent = table.GetOrCreate(current);
    incumbent = MakeShared<FakeBackendObject>();
    incumbent->marker = 0xC0FFEE;
    const FakeBackendObject* const raw = incumbent.get();

    auto& answer = table.GetOrCreate(stale);
    EXPECT_EQ(answer, nullptr) << "a backwards generation was handed a twin rather than refused; FindByHandle refuses "
                                  "the same input, so the two entry points disagreed";

    auto* const still = table.FindByHandle(current);
    ASSERT_NE(still, nullptr) << "the live twin's entry was retired by a handle from its past";
    EXPECT_EQ(still->get(), raw)
        << "the incumbent's twin was destroyed by a stale handle - the driver storage it owned "
           "went with it, and the incumbent would silently be handed a fresh empty twin";
    EXPECT_EQ((*still)->marker, 0xC0FFEE);

    // Forward is still a recycle, which is the direction the comment always covered.
    const MG_Pipe::MGPipeHandle successor{7u, 3u};
    auto& next = table.GetOrCreate(successor);
    EXPECT_EQ(next, nullptr) << "a successor at a recycled slot inherited its predecessor's twin";
    EXPECT_EQ(table.FindByHandle(current), nullptr) << "the predecessor's handle still resolves";

    // And a slot past the table's bound is refused rather than resized to.
    auto& absurd = table.GetOrCreate(MG_Pipe::MGPipeHandle{FakeSlotTable::kMaxHandleSlot, 1u});
    EXPECT_EQ(absurd, nullptr) << "an unbounded client slot decided a vector resize";
    EXPECT_EQ(table.FindByHandle(MG_Pipe::MGPipeHandle{FakeSlotTable::kMaxHandleSlot, 1u}), nullptr);
}

// P5e (id), CONTRACT-P5E §4.3's last paragraph: THE COMPOSITE BAND, and why it is a P5e
// prerequisite rather than a follow-up.
//
// A program-pipeline composite's ShaderCso slot comes out of the reserved top 1/16 of the slot
// space (kMGPipeShaderCsoCompositeSlotBase = 983040). EntryAt indexes BY SLOT and resizes to
// it, so before the band a single composite grew g_backendProgramObjects to ~983k entries of
// ~40 B - ~40 MB for one glBindProgramPipeline. That was reachable only through
// GetOrCreate(StatePtr) for a composite program; after id's rekey the by-handle resolution IS
// the ordinary path (ResolveProgramTwin), so every composite bind would pay it.
//
// THE RED: make EntryAt index m_slots unconditionally again (drop the SlotIsBanded branch) and
// the first assertion below goes from 0 to 983044. LiveCount alone could not see that - the
// table would hold exactly one live entry either way - which is why the case asserts on the
// two spaces' CAPACITIES and not on liveness.
TEST(DirectGLESSlotTable, ACompositeHandleDoesNotGrowTheOrdinaryTable) {
    using namespace MobileGL;
    using namespace MobileGL::MG_Backend::DirectGLES;

    FakeShaderCsoSlotTable table;
    const MG_Pipe::MGPipeHandle composite{MG_Pipe::kMGPipeShaderCsoCompositeSlotBase + 3u, 1u};
    ASSERT_TRUE(MG_Pipe::MGPipeIsCompositeShaderSlot(composite.Slot));

    auto& twin = table.GetOrCreate(composite);
    twin = MakeShared<FakeBackendObject>();
    twin->marker = 0x5A;

    EXPECT_EQ(table.OrdinaryCapacityForTest(), 0u)
        << "a composite slot grew the ORDINARY table - one program pipeline is ~40 MB of twin "
           "entries for a single live program";
    EXPECT_EQ(table.CompositeCapacityForTest(), 4u)
        << "the band is indexed by (slot - base), so slot base+3 needs exactly four entries";
    EXPECT_EQ(table.LiveCount(), 1u);
    EXPECT_EQ(table.CompositeLiveCount(), 1u) << "the live composite was counted in the wrong space";

    auto* const found = table.FindByHandle(composite);
    ASSERT_NE(found, nullptr) << "the band entry is invisible to the lookup that has to find it";
    EXPECT_EQ((*found)->marker, 0x5A);

    // An ordinary ShaderCso lands in the ordinary space and disturbs neither the band's
    // contents nor its size: the two are dense against their OWN high-water marks.
    auto& ordinary = table.GetOrCreate(MG_Pipe::MGPipeHandle{5u, 1u});
    ordinary = MakeShared<FakeBackendObject>();
    EXPECT_EQ(table.OrdinaryCapacityForTest(), 6u);
    EXPECT_EQ(table.CompositeCapacityForTest(), 4u);
    EXPECT_EQ(table.CompositeLiveCount(), 1u);

    // ForEachLive reports the composite at THE SLOT THE CLIENT MINTED, never the band index -
    // the handle it hands over is the one a caller turns straight back into a record lookup.
    Vector<Uint32> walked;
    table.ForEachLive(
        [&](MG_Pipe::MGPipeHandle handle, const SharedPtr<FakeBackendObject>&) { walked.push_back(handle.Slot); });
    ASSERT_EQ(walked.size(), 2u);
    EXPECT_EQ(walked[0], 5u) << "the ordinary space is walked first, at its own slot";
    EXPECT_EQ(walked[1], composite.Slot)
        << "the band was reported at its INDEX rather than at the client's slot, so a caller "
           "resolving the record for it would read another program's";

    // §4.3's recycle answer holds inside the band exactly as it does outside it.
    auto& recycled = table.GetOrCreate(MG_Pipe::MGPipeHandle{composite.Slot, 2u});
    EXPECT_EQ(recycled, nullptr) << "a successor at a recycled composite slot inherited its "
                                    "predecessor's driver program";
    EXPECT_EQ(table.FindByHandle(composite), nullptr) << "the predecessor's handle still resolves";
    EXPECT_EQ(table.CompositeCapacityForTest(), 4u) << "the recycle re-grew the band";
}

// ==========================================================================================
// P5e (vi), CONTRACT-P5E §5.1: THE DRAW'S BUFFERS COME FROM THE RECORD, NOT FROM THE VAO.
// ==========================================================================================
//
// The two cases below are BRIEF-P5E's red-onces (2) and (3) for this package, and they are
// built the way ID-102 says a red-once has to be: the thing under test is THE PRODUCTION
// DECISION ITSELF (BufferImpl::ResolveDrawVertexBuffersFromRecord and
// ResolveDrawIndexBufferFromRecord, which are the only enumeration
// SyncNeccessaryBuffers' record arm has), not a copy of it written here. Both take the applier
// state and NOTHING ELSE, so the only way to revert §5.1's substitution is to put a frontend
// read back inside one of them - and then these go red naming the field.
//
// THE SETUP IS THE DIVERGENCE ITSELF: the frontend VAO is pointed at a buffer the RECORD does
// not name. That state is unreachable in one process today (the client re-emits at every
// validate point, so the two always agree); under run-ahead it is the ordinary state of the
// world, because the client has moved on by the time the record is applied. Producing it here
// by hand is the only way to ask "which one did you read" at all.
//
// WHAT IS NOT HERE, and deliberately: the ensure, the memo and the clean probe. They need an ES
// context and a driver, and DirectGLES.Split.* is where they are exercised
// (ClientVertexArrayScenario, TriangleScenario, IndexedDrawFamilyScenario and the rest of the
// lane draw through exactly this arm).


// Red-once (3), the index half. The claim has TWO parts and the second is what this package
// added: the handle comes from st.IndexBuffer.Res, and IndexBufferSerial comes with it - the
// legacy and push-monolith arms re-read the VAO's element slot on every indexed draw and so see
// a rebind for free, while this arm reads nothing and needs the serial in the key
// (ResolvedDrawBuffers::iboSerial). A rebind of the SAME buffer still moves the serial, which is
// exactly the case an identity-only compare would call a hit.


// P12 (on-screen server window): A SERVER SESSION ENDS IN A PROCESS THAT OUTLIVES IT.
//
// The in-process display server (the display Activity's process) runs its sessions one after
// another in ONE process, and each new client mints its handles from the same {slot, gen} space
// again. The twin tables are process globals, so the twins the previous session built - naming ids
// of the context its backend destroyed - answered for the next session's objects: on the device
// the second on-screen OpenRA replay linked no program (ssim 0.00004) and the third crashed inside
// Adreno's glDrawElements; on llvmpipe the second replay failed the same way. The server backend's
// destruction under a transport - the end of a session - now drops every twin (without a driver
// call), and monolith keeps its twins. Red once: remove the DropEveryTwinForEndedServerSession
// call from ~BackendObject_DirectGLES and the first half of this case fails at every kind.
