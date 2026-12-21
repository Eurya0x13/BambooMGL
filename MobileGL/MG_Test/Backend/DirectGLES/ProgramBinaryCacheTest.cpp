// BambooMGL - MobileGL/MG_Test/Backend/DirectGLES/ProgramBinaryCacheTest.cpp
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include <gtest/gtest.h>
#include <Config.h>
#include <MG_Backend/DirectGLES/DirectGLESInternal.h>
#include <MG_Backend/DirectGLES/ProgramBinaryCache.h>
#include <MG_State/GLState/Core.h>
#include <MG_State/GLState/ProgramState/ProgramObject.h>
#include <MG_State/GLState/ProgramState/ShaderObject.h>

#include <chrono>
#include <filesystem>
#include <fstream>

namespace {
    using namespace MobileGL;
    using namespace MobileGL::MG_Backend::DirectGLES;
    using namespace MobileGL::MG_Backend::DirectGLES::PrgramImpl;
    using MobileGL::MG_State::GLState::GLContext;
    using MobileGL::MG_State::GLState::ProgramObject;
    using MobileGL::MG_State::GLState::ShaderObject;

    struct ScopedTempDir {
        std::filesystem::path path;

        explicit ScopedTempDir(const char* tag) {
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            path =
                std::filesystem::temp_directory_path() / ("mgl_pb_test_" + String(tag) + "_" + std::to_string(stamp));
            std::filesystem::create_directories(path);
        }

        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    };

    struct MockProgramDriver {
        GLuint nextProgramId = 100;
        GLuint nextShaderId = 1000;
        GLenum binaryFormat = 0x8741; // MALI_PROGRAM_BINARY_ARM
        Vector<Uint8> exportedBinary = {0x4d, 0x47, 0x42, 0x49, 0x4e, 0x01, 0x02, 0x03};
        Bool rejectProgramBinary = false;
        Bool failShaderCreation = false;
        Int createShaderCalls = 0;
        Int compileShaderCalls = 0;
        Int linkProgramCalls = 0;
        Int programBinaryCalls = 0;
        Int getProgramBinaryCalls = 0;
        Int retrievableHintCalls = 0;
        UnorderedMap<GLuint, GLint> linkStatusByProgram;
    };

    MockProgramDriver* g_mock = nullptr;

    GLuint GL_APIENTRY MockCreateProgram() {
        return g_mock ? g_mock->nextProgramId++ : 1u;
    }

    void GL_APIENTRY MockDeleteProgram(GLuint) {}

    GLuint GL_APIENTRY MockCreateShader(GLenum) {
        if (!g_mock) return 1u;
        ++g_mock->createShaderCalls;
        if (g_mock->failShaderCreation && g_mock->createShaderCalls == 1) return 0;
        return g_mock->nextShaderId++;
    }

    void GL_APIENTRY MockShaderSource(GLuint, GLsizei, const GLchar* const*, const GLint*) {}

    void GL_APIENTRY MockCompileShader(GLuint) {
        if (g_mock) ++g_mock->compileShaderCalls;
    }

    void GL_APIENTRY MockGetShaderiv(GLuint, GLenum pname, GLint* params) {
        if (!params) return;
        *params = (pname == GL_COMPILE_STATUS) ? GL_TRUE : 0;
    }

    void GL_APIENTRY MockGetShaderInfoLog(GLuint, GLsizei, GLsizei*, GLchar*) {}
    void GL_APIENTRY MockAttachShader(GLuint, GLuint) {}
    void GL_APIENTRY MockDetachShader(GLuint, GLuint) {}
    void GL_APIENTRY MockDeleteShader(GLuint) {}

    void GL_APIENTRY MockGetAttachedShaders(GLuint, GLsizei, GLsizei* count, GLuint*) {
        if (count) *count = 0;
    }

    void GL_APIENTRY MockProgramParameteri(GLuint, GLenum pname, GLint value) {
        if (g_mock && pname == GL_PROGRAM_BINARY_RETRIEVABLE_HINT && value == GL_TRUE) {
            ++g_mock->retrievableHintCalls;
        }
    }

    void GL_APIENTRY MockLinkProgram(GLuint program) {
        if (!g_mock) return;
        ++g_mock->linkProgramCalls;
        g_mock->linkStatusByProgram[program] = GL_TRUE;
    }

    void GL_APIENTRY MockProgramBinary(GLuint program, GLenum binaryFormat, const void* binary, GLsizei length) {
        if (!g_mock) return;
        ++g_mock->programBinaryCalls;
        const Bool ok = !g_mock->rejectProgramBinary && binaryFormat == g_mock->binaryFormat && binary != nullptr &&
                        static_cast<SizeT>(length) == g_mock->exportedBinary.size() &&
                        std::memcmp(binary, g_mock->exportedBinary.data(), g_mock->exportedBinary.size()) == 0;
        g_mock->linkStatusByProgram[program] = ok ? GL_TRUE : GL_FALSE;
    }

    void GL_APIENTRY MockGetProgramBinary(GLuint, GLsizei bufSize, GLsizei* length, GLenum* binaryFormat,
                                          void* binary) {
        if (!g_mock) return;
        ++g_mock->getProgramBinaryCalls;
        const GLsizei copySize = std::min<GLsizei>(bufSize, static_cast<GLsizei>(g_mock->exportedBinary.size()));
        if (binary && copySize > 0) {
            std::memcpy(binary, g_mock->exportedBinary.data(), static_cast<SizeT>(copySize));
        }
        if (length) *length = copySize;
        if (binaryFormat) *binaryFormat = g_mock->binaryFormat;
    }

    void GL_APIENTRY MockGetProgramiv(GLuint program, GLenum pname, GLint* params) {
        if (!params) return;
        if (pname == GL_LINK_STATUS) {
            if (!g_mock) {
                *params = GL_FALSE;
                return;
            }
            const auto it = g_mock->linkStatusByProgram.find(program);
            *params = (it != g_mock->linkStatusByProgram.end()) ? it->second : GL_FALSE;
            return;
        }
        if (pname == GL_PROGRAM_BINARY_LENGTH) {
            *params = g_mock ? static_cast<GLint>(g_mock->exportedBinary.size()) : 0;
            return;
        }
        *params = 0;
    }

    void GL_APIENTRY MockGetProgramInfoLog(GLuint, GLsizei, GLsizei*, GLchar*) {}
    GLint GL_APIENTRY MockGetUniformLocation(GLuint, const GLchar*) {
        return -1;
    }
    GLuint GL_APIENTRY MockGetUniformBlockIndex(GLuint, const GLchar*) {
        return GL_INVALID_INDEX;
    }
    void GL_APIENTRY MockUniformBlockBinding(GLuint, GLuint, GLuint) {}
    void GL_APIENTRY MockGetActiveUniformBlockiv(GLuint, GLuint, GLenum, GLint* params) {
        if (params) *params = 0;
    }
    GLuint GL_APIENTRY MockGetProgramResourceIndex(GLuint, GLenum, const GLchar*) {
        return GL_INVALID_INDEX;
    }
    void GL_APIENTRY MockGenBuffers(GLsizei n, GLuint* buffers) {
        for (GLsizei i = 0; i < n; ++i)
            buffers[i] = 1u;
    }
    void GL_APIENTRY MockDeleteBuffers(GLsizei, const GLuint*) {}
    void GL_APIENTRY MockBindBuffer(GLenum, GLuint) {}
    void GL_APIENTRY MockBufferData(GLenum, GLsizeiptr, const void*, GLenum) {}
    GLenum GL_APIENTRY MockGetError() {
        return GL_NO_ERROR;
    }

    struct ScopedMockProgramEnv {
        ScopedMockProgramEnv(const String& cacheDir)
            : previousContext(MG_State::pGLContext.Take()), previousFunctions(g_GLESFuncs),
              previousCaps(g_GLESCapabilities), previousShaderCache(MG_Config::Features.ShaderTranslationCache),
              previousBinaryCache(MG_Config::Features.EsprytProgramBinaryCache),
              previousCacheDir(ProgramBinaryCache::Instance().GetDiskDirectory()) {
            MG_State::pGLContext = MakeUnique<GLContext>();
            MG_Config::Features.ShaderTranslationCache = MG_Config::QuirkOverride::Auto;
            MG_Config::Features.EsprytProgramBinaryCache = MG_Config::QuirkOverride::Auto;
            ProgramBinaryCache::Instance().ClearMemory();
            ProgramBinaryCache::Instance().SetDiskDirectory(cacheDir);

            g_GLESCapabilities.GLESVendorString = "ARM";
            g_GLESCapabilities.GLESRendererString = "Mali-G925-Immortalis MC12";
            g_GLESCapabilities.GLESVersionString = "OpenGL ES 3.2 v1.r51p0";
            g_GLESCapabilities.GLESShadingLanguageVersionString = "OpenGL ES GLSL ES 3.20";
            g_GLESCapabilities.GLESVersion = {3, 2};
            g_GLESCapabilities.NumProgramBinaryFormats = 1;
            g_GLESCapabilities.ProgramBinaryFormats = {mock.binaryFormat};

            MG_External::GLESFunctionsTable functions{};
            functions.glCreateProgram = MockCreateProgram;
            functions.glDeleteProgram = MockDeleteProgram;
            functions.glCreateShader = MockCreateShader;
            functions.glShaderSource = MockShaderSource;
            functions.glCompileShader = MockCompileShader;
            functions.glGetShaderiv = MockGetShaderiv;
            functions.glGetShaderInfoLog = MockGetShaderInfoLog;
            functions.glAttachShader = MockAttachShader;
            functions.glDetachShader = MockDetachShader;
            functions.glDeleteShader = MockDeleteShader;
            functions.glGetAttachedShaders = MockGetAttachedShaders;
            functions.glProgramParameteri = MockProgramParameteri;
            functions.glLinkProgram = MockLinkProgram;
            functions.glProgramBinary = MockProgramBinary;
            functions.glGetProgramBinary = MockGetProgramBinary;
            functions.glGetProgramiv = MockGetProgramiv;
            functions.glGetProgramInfoLog = MockGetProgramInfoLog;
            functions.glGetUniformLocation = MockGetUniformLocation;
            functions.glGetUniformBlockIndex = MockGetUniformBlockIndex;
            functions.glUniformBlockBinding = MockUniformBlockBinding;
            functions.glGetActiveUniformBlockiv = MockGetActiveUniformBlockiv;
            functions.glGetProgramResourceIndex = MockGetProgramResourceIndex;
            functions.glGenBuffers = MockGenBuffers;
            functions.glDeleteBuffers = MockDeleteBuffers;
            functions.glBindBuffer = MockBindBuffer;
            functions.glBufferData = MockBufferData;
            functions.glGetError = MockGetError;
            SetGLESFuncsTable(functions);
            g_mock = &mock;
        }

        ~ScopedMockProgramEnv() {
            g_mock = nullptr;
            ProgramBinaryCache::Instance().ClearMemory();
            ProgramBinaryCache::Instance().SetDiskDirectory(previousCacheDir);
            MG_Config::Features.ShaderTranslationCache = previousShaderCache;
            MG_Config::Features.EsprytProgramBinaryCache = previousBinaryCache;
            SetGLESFuncsTable(previousFunctions);
            g_GLESCapabilities = previousCaps;
            MG_State::pGLContext = Move(previousContext);
        }

        MockProgramDriver mock;

    private:
        SharedPtr<GLContext> previousContext;
        MG_External::GLESFunctionsTable previousFunctions;
        MG_External::GLESCapabilities previousCaps;
        MG_Config::QuirkOverride previousShaderCache;
        MG_Config::QuirkOverride previousBinaryCache;
        String previousCacheDir;
    };

    SharedPtr<ProgramObject> LinkFrontendProgram(Uint name) {
        constexpr const char* kVs = R"(#version 450 core
void main() {
    gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
}
)";
        constexpr const char* kFs = R"(#version 450 core
out vec4 fragColor;
void main() {
    fragColor = vec4(1.0, 0.5, 0.25, 1.0);
}
)";
        auto vs = MakeShared<ShaderObject>(ShaderStage::Vertex, name * 2 + 1);
        vs->SetShaderSource(kVs);
        vs->Compile();
        EXPECT_TRUE(vs->GetCompileStatus());

        auto fs = MakeShared<ShaderObject>(ShaderStage::Fragment, name * 2 + 2);
        fs->SetShaderSource(kFs);
        fs->Compile();
        EXPECT_TRUE(fs->GetCompileStatus());

        auto program = MakeShared<ProgramObject>(name);
        program->AttachShader(vs);
        program->AttachShader(fs);
        program->Link();
        EXPECT_TRUE(program->GetLinkStatus());
        return program;
    }

    TEST(ProgramBinaryCacheTest, KeyDistinguishesDriverIdentityFormatsAndShaderText) {
        const GLenum fmt1[] = {0x8741};
        const GLenum fmt2[] = {0x8742};
        const ProgramBinaryStage stagesA[] = {
            {GL_VERTEX_SHADER, "void main() { gl_Position = vec4(0.0); }"},
            {GL_FRAGMENT_SHADER, "out vec4 c; void main() { c = vec4(1.0); }"},
        };
        const ProgramBinaryStage stagesB[] = {
            {GL_VERTEX_SHADER, "void main() { gl_Position = vec4(0.0); }"},
            {GL_FRAGMENT_SHADER, "out vec4 c; void main() { c = vec4(0.5); }"},
        };

        const auto base = ComputeProgramBinaryKey("ARM", "Mali-G925-Immortalis", "ES 3.2 r51", "320", fmt1, stagesA);
        EXPECT_EQ(base, ComputeProgramBinaryKey("ARM", "Mali-G925-Immortalis", "ES 3.2 r51", "320", fmt1, stagesA));
        EXPECT_NE(base,
                  ComputeProgramBinaryKey("Qualcomm", "Mali-G925-Immortalis", "ES 3.2 r51", "320", fmt1, stagesA));
        EXPECT_NE(base, ComputeProgramBinaryKey("ARM", "Adreno 830", "ES 3.2 r51", "320", fmt1, stagesA));
        EXPECT_NE(base, ComputeProgramBinaryKey("ARM", "Mali-G925-Immortalis", "ES 3.2 r52", "320", fmt1, stagesA));
        EXPECT_NE(base, ComputeProgramBinaryKey("ARM", "Mali-G925-Immortalis", "ES 3.2 r51", "320", fmt2, stagesA));
        EXPECT_NE(base, ComputeProgramBinaryKey("ARM", "Mali-G925-Immortalis", "ES 3.2 r51", "320", fmt1, stagesB));
    }

    TEST(ProgramBinaryCacheTest, PersistsToDiskDetectsCorruptionAndPrunesOldFiles) {
        ScopedTempDir dir("disk");
        const ProgramBinaryKey key{0x1122334455667788ull, 0x99aabbccddeeff00ull};
        const Vector<Uint8> payload = {1, 2, 3, 4, 5, 6, 7, 8};

        {
            ProgramBinaryCache writer(dir.path.string(), 1024, 1024 * 1024, 2);
            writer.Store(key, 0x8741, payload);
        }

        // A fresh cache instance simulates a cold restart and reads back from disk.
        {
            ProgramBinaryCache reader(dir.path.string(), 1024, 1024 * 1024, 2);
            GLenum format = 0;
            Vector<Uint8> loaded;
            ASSERT_TRUE(reader.Lookup(key, format, loaded));
            EXPECT_EQ(format, 0x8741u);
            EXPECT_EQ(loaded, payload);
        }

        // Flipping one byte on disk must fail payload hash validation and evict the corrupt file.
        std::filesystem::path entryPath;
        for (const auto& entry : std::filesystem::directory_iterator(dir.path)) {
            if (entry.path().extension() == ".mgpb") entryPath = entry.path();
        }
        ASSERT_FALSE(entryPath.empty());
        {
            std::fstream file(entryPath, std::ios::binary | std::ios::in | std::ios::out);
            ASSERT_TRUE(file.is_open());
            file.seekg(-1, std::ios::end);
            char lastByte = 0;
            file.read(&lastByte, 1);
            file.seekp(-1, std::ios::end);
            lastByte ^= 0x55;
            file.write(&lastByte, 1);
        }
        {
            ProgramBinaryCache reader(dir.path.string(), 1024, 1024 * 1024, 2);
            GLenum format = 0;
            Vector<Uint8> loaded;
            EXPECT_FALSE(reader.Lookup(key, format, loaded));
            EXPECT_FALSE(std::filesystem::exists(entryPath));
        }

        // Disk file limit pruning keeps at most maxDiskFiles entries.
        ProgramBinaryCache bounded(dir.path.string(), 1024, 1024 * 1024, 2);
        bounded.Store({1, 1}, 0x8741, payload);
        bounded.Store({2, 2}, 0x8741, payload);
        bounded.Store({3, 3}, 0x8741, payload);
        bounded.Flush();
        SizeT fileCount = 0;
        for (const auto& entry : std::filesystem::directory_iterator(dir.path)) {
            if (entry.path().extension() == ".mgpb") ++fileCount;
        }
        EXPECT_LE(fileCount, 2u);
    }

    TEST(ProgramBinaryCacheTest, PendingWritesRespectEvictionAndDirectoryChanges) {
        ScopedTempDir a("first"), b("second");
        const Vector<Uint8> bytes(1024, 42);
        ProgramBinaryCache cache(a.path.string(), 0);
        GLenum format = 0;
        Vector<Uint8> loaded;
        for (Uint64 i = 0; i < 16; ++i)
            cache.Store({i, 0}, 1, bytes);
        ASSERT_TRUE(cache.Lookup({15, 0}, format, loaded));
        EXPECT_EQ(loaded, bytes);
        cache.Evict({15, 0});
        cache.SetDiskDirectory(b.path.string());
        EXPECT_FALSE(cache.Lookup({0, 0}, format, loaded));
        ProgramBinaryCache reader(a.path.string());
        EXPECT_TRUE(reader.Lookup({0, 0}, format, loaded));
        EXPECT_FALSE(reader.Lookup({15, 0}, format, loaded));
    }

    TEST(ProgramBinaryCacheTest, DiskBudgetPreservesUnrelatedFilesAndMemoryHits) {
        ScopedTempDir dir("budget");
        const auto unrelated = dir.path / "other.mgpb";
        std::ofstream(unrelated) << "not a program";
        ProgramBinaryCache cache(dir.path.string(), 1024, 320, 0);
        const Vector<Uint8> bytes(100, 42);
        for (Uint64 i = 0; i < 6; ++i)
            cache.Store({i, 0}, 1, bytes);
        cache.Flush();
        SizeT size = 0;
        for (const auto& file : std::filesystem::directory_iterator(dir.path)) {
            if (file.path() != unrelated) size += file.file_size();
        }
        EXPECT_TRUE(std::filesystem::exists(unrelated));
        EXPECT_LE(size, 320u);
        EXPECT_GT(size, 0u);
        GLenum format = 0;
        Vector<Uint8> loaded;
        ASSERT_TRUE(cache.Lookup({0, 0}, format, loaded));
        EXPECT_EQ(bytes, loaded);
        cache.SetDiskDirectory({});
        EXPECT_FALSE(cache.Lookup({0, 0}, format, loaded));
        cache.Store({1, 2}, 1, bytes);
        EXPECT_TRUE(cache.Lookup({1, 2}, format, loaded));
    }

    TEST(ProgramBinaryCacheTest, ShaderCacheAndBinaryOverridesBothDisableDriverCaching) {
        ScopedTempDir dir("disabled");
        ScopedMockProgramEnv env(dir.path.string());
        EXPECT_TRUE(IsProgramBinaryCacheEnabled());
        MG_Config::Features.ShaderTranslationCache = MG_Config::QuirkOverride::ForceOff;
        EXPECT_FALSE(IsProgramBinaryCacheEnabled());
        MG_Config::Features.ShaderTranslationCache = MG_Config::QuirkOverride::Auto;
        MG_Config::Features.EsprytProgramBinaryCache = MG_Config::QuirkOverride::ForceOff;
        EXPECT_FALSE(IsProgramBinaryCacheEnabled());
    }

    TEST(ProgramBinaryCacheTest, AutoRequiresWritableStorageBeforeRequestingBinaries) {
        ScopedTempDir dir("probe");
        ScopedMockProgramEnv env("");
        EXPECT_FALSE(IsProgramBinaryCacheEnabled());
        const auto file = dir.path / "file";
        std::ofstream(file) << "keep";
        auto& cache = ProgramBinaryCache::Instance();
        cache.SetDiskDirectory((file / "cache").string());
        EXPECT_FALSE(IsProgramBinaryCacheEnabled());
        auto prog = LinkFrontendProgram(1);
        BackendProgramObjectImpl backend;
        backend.Sync(*prog);
        EXPECT_TRUE(backend.IsBackendProgramUsable());
        EXPECT_EQ(env.mock.retrievableHintCalls, 0);
        EXPECT_EQ(env.mock.getProgramBinaryCalls, 0);
        MG_Config::Features.EsprytProgramBinaryCache = MG_Config::QuirkOverride::ForceOn;
        EXPECT_TRUE(IsProgramBinaryCacheEnabled());
        MG_Config::Features.EsprytProgramBinaryCache = MG_Config::QuirkOverride::Auto;
        cache.SetDiskDirectory((dir.path / "valid").string());
        EXPECT_TRUE(IsProgramBinaryCacheEnabled());
        EXPECT_TRUE(std::filesystem::is_empty(dir.path / "valid"));
    }

    TEST(ProgramBinaryCacheTest, LargeBinaryBypassesMemoryButStillPersists) {
        ScopedTempDir dir("large");
        ProgramBinaryCache cache(dir.path.string());
        const ProgramBinaryKey key{1, 2};
        Vector<Uint8> bytes((2u << 20) + 1, 42);
        cache.Store(key, 1, bytes);
        cache.Flush();
        GLenum format = 0;
        Vector<Uint8> result;
        ASSERT_TRUE(cache.Lookup(key, format, result));
        EXPECT_EQ(result, bytes);
        std::filesystem::remove_all(dir.path);
        EXPECT_FALSE(cache.Lookup(key, format, result));
    }

    TEST(ProgramBinaryCacheTest, StartupBurstExceedingMemoryBudgetStillPersistsToDisk) {
        ScopedTempDir dir("burst");
        ProgramBinaryCache cache(dir.path.string());
        const Vector<Uint8> payload(512u << 10, 7);
        constexpr Uint64 kBurstCount = 8; // 4 MiB total, exceeding the 2 MiB resident LRU cap
        for (Uint64 i = 0; i < kBurstCount; ++i) {
            cache.Store({100 + i, i}, 1, payload);
        }
        cache.Flush();

        ProgramBinaryCache reader(dir.path.string());
        for (Uint64 i = 0; i < kBurstCount; ++i) {
            GLenum format = 0;
            Vector<Uint8> result;
            ASSERT_TRUE(reader.Lookup({100 + i, i}, format, result));
            EXPECT_EQ(format, 1u);
            EXPECT_EQ(result.size(), payload.size());
        }
    }

    TEST(ProgramBinaryCacheTest, MissingStageNeverPopulatesTheCache) {
        ScopedTempDir dir("missing");
        ScopedMockProgramEnv env(dir.path.string());
        env.mock.failShaderCreation = true;
        auto incomplete = LinkFrontendProgram(1);
        BackendProgramObjectImpl first;
        first.Sync(*incomplete);
        EXPECT_FALSE(first.IsBackendProgramUsable());
        EXPECT_EQ(env.mock.getProgramBinaryCalls, 0);

        env.mock.failShaderCreation = false;
        auto complete = LinkFrontendProgram(2);
        BackendProgramObjectImpl second;
        second.Sync(*complete);
        EXPECT_TRUE(second.IsBackendProgramUsable());
        EXPECT_EQ(env.mock.programBinaryCalls, 0);
        EXPECT_EQ(env.mock.getProgramBinaryCalls, 1);
    }

    TEST(ProgramBinaryCacheTest, SyncSavesAndReloadsBinarySkippingCompileAndHandlesRejection) {
        ScopedTempDir dir("sync");
        ScopedMockProgramEnv env(dir.path.string());

        // First program build: misses cache, compiles + links, and stores the binary to disk.
        auto prog1 = LinkFrontendProgram(1);
        BackendProgramObjectImpl backend1;
        backend1.Sync(*prog1);
        EXPECT_TRUE(backend1.IsBackendProgramUsable());
        EXPECT_EQ(env.mock.createShaderCalls, 2);
        EXPECT_EQ(env.mock.compileShaderCalls, 2);
        EXPECT_EQ(env.mock.linkProgramCalls, 1);
        EXPECT_EQ(env.mock.retrievableHintCalls, 1);
        EXPECT_EQ(env.mock.getProgramBinaryCalls, 1);
        EXPECT_EQ(env.mock.programBinaryCalls, 0);

        // Clear memory tier to force a disk-tier hit on a second program with identical ESSL.
        ProgramBinaryCache::Instance().ClearMemory();
        auto prog2 = LinkFrontendProgram(2);
        BackendProgramObjectImpl backend2;
        backend2.Sync(*prog2);
        EXPECT_TRUE(backend2.IsBackendProgramUsable());
        EXPECT_EQ(env.mock.programBinaryCalls, 1);
        EXPECT_EQ(env.mock.createShaderCalls, 2);
        EXPECT_EQ(env.mock.compileShaderCalls, 2);
        EXPECT_EQ(env.mock.linkProgramCalls, 1);

        // If the driver rejects a cached binary, Sync evicts it and falls back cleanly to compile + link.
        env.mock.rejectProgramBinary = true;
        auto prog3 = LinkFrontendProgram(3);
        BackendProgramObjectImpl backend3;
        backend3.Sync(*prog3);
        EXPECT_TRUE(backend3.IsBackendProgramUsable());
        EXPECT_EQ(env.mock.programBinaryCalls, 2);
        EXPECT_EQ(env.mock.createShaderCalls, 4);
        EXPECT_EQ(env.mock.compileShaderCalls, 4);
        EXPECT_EQ(env.mock.linkProgramCalls, 2);
        EXPECT_EQ(env.mock.getProgramBinaryCalls, 2);
    }
} // namespace
