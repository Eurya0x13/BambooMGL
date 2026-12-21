// BambooMGL - MobileGL/MG_Test/Backend/DirectGLES/FramebufferInvalidateTest.cpp
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include <gtest/gtest.h>
#include <Config.h>
#include <Init.h>
#include <MG_Backend/BackendFunctions.h>
#include <MG_Backend/DirectGLES/DirectGLESInternal.h>
#include <MG_Backend/DirectGLES/LocalCommands.h>
#include <MG_Impl/GLImpl/Framebuffer/GL_Framebuffer.h>
#include <MG_State/GLState/Core.h>

namespace {
    using namespace MobileGL;
    using namespace MobileGL::MG_Backend::DirectGLES;
    using MobileGL::MG_State::GLState::GLContext;

    struct InvalidateCall {
        GLenum target = 0;
        Bool isSub = false;
        Vector<GLenum> attachments;
        GLint x = 0;
        GLint y = 0;
        GLsizei width = 0;
        GLsizei height = 0;
    };

    struct BindFboCall {
        GLenum target = 0;
        GLuint framebuffer = 0;
    };

    struct MockFboDriver {
        GLuint nextFboId = 10;
        Vector<InvalidateCall> invalidates;
        Vector<BindFboCall> binds;
    };

    MockFboDriver* g_mock = nullptr;

    void GL_APIENTRY MockGenFramebuffers(GLsizei n, GLuint* ids) {
        for (GLsizei i = 0; i < n; ++i) {
            ids[i] = g_mock ? g_mock->nextFboId++ : 1u;
        }
    }

    void GL_APIENTRY MockDeleteFramebuffers(GLsizei, const GLuint*) {}

    void GL_APIENTRY MockBindFramebuffer(GLenum target, GLuint framebuffer) {
        if (g_mock) g_mock->binds.push_back({target, framebuffer});
    }

    void GL_APIENTRY MockInvalidateFramebuffer(GLenum target, GLsizei numAttachments, const GLenum* attachments) {
        if (!g_mock) return;
        InvalidateCall call;
        call.target = target;
        call.isSub = false;
        call.attachments.assign(attachments, attachments + numAttachments);
        g_mock->invalidates.push_back(Move(call));
    }

    void GL_APIENTRY MockInvalidateSubFramebuffer(GLenum target, GLsizei numAttachments, const GLenum* attachments,
                                                  GLint x, GLint y, GLsizei width, GLsizei height) {
        if (!g_mock) return;
        InvalidateCall call;
        call.target = target;
        call.isSub = true;
        call.attachments.assign(attachments, attachments + numAttachments);
        call.x = x;
        call.y = y;
        call.width = width;
        call.height = height;
        g_mock->invalidates.push_back(Move(call));
    }

    GLenum GL_APIENTRY MockGetError() {
        return GL_NO_ERROR;
    }

    void GL_APIENTRY MockGetIntegerv(GLenum pname, GLint* data) {
        if (!data) return;
        if (pname == GL_DRAW_FRAMEBUFFER_BINDING || pname == GL_READ_FRAMEBUFFER_BINDING) {
            *data = 0;
            return;
        }
        *data = 0;
    }

    struct ScopedMockInvalidateEnv {
        ScopedMockInvalidateEnv()
            : previousFunctions(g_GLESFuncs), previousCaps(g_GLESCapabilities),
              previousBackendFn(MG_Backend::gBackendFunctionsTable.GL.InvalidateFramebuffer) {
            MobileGL::Initialize();
            const auto defaultFbo = MG_State::pGLContext->GetFramebufferObject(0);
            MG_State::pGLContext->GetFramebufferBindingSlot(FramebufferTarget::Draw).Bind(defaultFbo);
            MG_State::pGLContext->GetFramebufferBindingSlot(FramebufferTarget::Read).Bind(defaultFbo);
            FramebufferImpl::InvalidateFramebufferBindingCache();
            g_GLESCapabilities.MaxColorAttachments = 4;

            MG_External::GLESFunctionsTable functions{};
            functions.glGenFramebuffers = MockGenFramebuffers;
            functions.glDeleteFramebuffers = MockDeleteFramebuffers;
            functions.glBindFramebuffer = MockBindFramebuffer;
            functions.glInvalidateFramebuffer = MockInvalidateFramebuffer;
            functions.glInvalidateSubFramebuffer = MockInvalidateSubFramebuffer;
            functions.glGetIntegerv = MockGetIntegerv;
            functions.glGetError = MockGetError;
            functions.glFramebufferRenderbuffer = [](GLenum, GLenum, GLenum, GLuint) {};
            functions.glFramebufferParameteri = [](GLenum, GLenum, GLint) {};
            functions.glDrawBuffers = [](GLsizei, const GLenum*) {};
            SetGLESFuncsTable(functions);
            MG_Backend::gBackendFunctionsTable.GL.InvalidateFramebuffer =
                BambooMGL_Backend::DirectGLES::InvalidateFramebuffer;
            g_mock = &mock;
        }

        ~ScopedMockInvalidateEnv() {
            g_mock = nullptr;
            MG_Backend::gBackendFunctionsTable.GL.InvalidateFramebuffer = previousBackendFn;
            FramebufferImpl::InvalidateFramebufferBindingCache();
            SetGLESFuncsTable(previousFunctions);
            g_GLESCapabilities = previousCaps;
        }

        ScopedMockInvalidateEnv(const ScopedMockInvalidateEnv&) = delete;
        ScopedMockInvalidateEnv& operator=(const ScopedMockInvalidateEnv&) = delete;

        MockFboDriver mock;

    private:
        MG_External::GLESFunctionsTable previousFunctions;
        MG_External::GLESCapabilities previousCaps;
        decltype(MG_Backend::gBackendFunctionsTable.GL.InvalidateFramebuffer) previousBackendFn;
    };

    TEST(FramebufferInvalidateTest, TranslatesDefaultFramebufferAttachmentsAndDeduplicates) {
        ScopedMockInvalidateEnv env;

        // Default framebuffer is initially bound at 0 on both draw and read targets.
        const GLenum attachments[] = {GL_FRONT_LEFT, GL_BACK_LEFT, GL_FRONT_RIGHT, GL_BACK_RIGHT, GL_DEPTH, GL_STENCIL};
        MG_Impl::GLImpl::InvalidateFramebuffer(GL_FRAMEBUFFER, 6, attachments);

        ASSERT_EQ(env.mock.invalidates.size(), 1u);
        EXPECT_TRUE(env.mock.binds.empty());
        const auto& call = env.mock.invalidates[0];
        EXPECT_EQ(call.target, static_cast<GLenum>(GL_DRAW_FRAMEBUFFER));
        EXPECT_FALSE(call.isSub);
        ASSERT_EQ(call.attachments.size(), 3u);
        EXPECT_EQ(call.attachments[0], static_cast<GLenum>(GL_COLOR));
        EXPECT_EQ(call.attachments[1], static_cast<GLenum>(GL_DEPTH));
        EXPECT_EQ(call.attachments[2], static_cast<GLenum>(GL_STENCIL));

        // Stereo-only right buffers translate to nothing and must not issue an empty ES call.
        env.mock.invalidates.clear();
        const GLenum stereoOnly[] = {GL_FRONT_RIGHT, GL_BACK_RIGHT};
        MG_Impl::GLImpl::InvalidateFramebuffer(GL_FRAMEBUFFER, 2, stereoOnly);
        EXPECT_TRUE(env.mock.invalidates.empty());
    }

    TEST(FramebufferInvalidateTest, NamedFramebufferSkipsUnsyncedAndRestoresBinding) {
        ScopedMockInvalidateEnv env;
        auto& ctx = *MG_State::pGLContext;

        GLuint fboName = 0;
        MG_Impl::GLImpl::CreateFramebuffers(1, &fboName);
        ASSERT_NE(fboName, 0u);
        auto fbo = ctx.GetFramebufferObject(fboName);
        ASSERT_NE(fbo, nullptr);
        const GLenum attachments[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT5, GL_DEPTH_ATTACHMENT};

        // No backend twin yet: invalidation is a safe no-op without allocating a driver FBO.
        MG_Impl::GLImpl::InvalidateNamedFramebufferData(fboName, 3, attachments);
        EXPECT_TRUE(env.mock.invalidates.empty());
        EXPECT_TRUE(env.mock.binds.empty());

        // Create the backend twin while draw FBO stays bound to 0.
        auto& twin = FramebufferImpl::EnsureFramebufferTwin(*fbo);
        const GLuint twinId = twin.GetBackendFramebufferId();
        ASSERT_NE(twinId, 0u);
        MG_Impl::GLImpl::InvalidateNamedFramebufferData(fboName, 3, attachments);
        EXPECT_TRUE(env.mock.invalidates.empty());
        twin.SyncToBackend(FramebufferTarget::Draw);
        constexpr GLuint previousRead = 73;
        FramebufferImpl::BindFramebufferId(GL_DRAW_FRAMEBUFFER, 0);
        FramebufferImpl::BindFramebufferId(GL_READ_FRAMEBUFFER, previousRead);
        env.mock.binds.clear();

        // DSA invalidate binds twinId temporarily, filters out COLOR_ATTACHMENT5 (>= MaxColorAttachments=4),
        // and restores the previous read binding without disturbing the draw target.
        MG_Impl::GLImpl::InvalidateNamedFramebufferSubData(fboName, 3, attachments, 4, 8, 32, 64);
        ASSERT_EQ(env.mock.invalidates.size(), 1u);
        const auto& call = env.mock.invalidates[0];
        EXPECT_EQ(call.target, static_cast<GLenum>(GL_READ_FRAMEBUFFER));
        EXPECT_TRUE(call.isSub);
        EXPECT_EQ(call.x, 4);
        EXPECT_EQ(call.y, 8);
        EXPECT_EQ(call.width, 32);
        EXPECT_EQ(call.height, 64);
        ASSERT_EQ(call.attachments.size(), 2u);
        EXPECT_EQ(call.attachments[0], static_cast<GLenum>(GL_COLOR_ATTACHMENT0));
        EXPECT_EQ(call.attachments[1], static_cast<GLenum>(GL_DEPTH_ATTACHMENT));

        ASSERT_EQ(env.mock.binds.size(), 2u);
        EXPECT_EQ(env.mock.binds[0].target, static_cast<GLenum>(GL_READ_FRAMEBUFFER));
        EXPECT_EQ(env.mock.binds[1].target, static_cast<GLenum>(GL_READ_FRAMEBUFFER));
        EXPECT_EQ(env.mock.binds[0].framebuffer, twinId);
        EXPECT_EQ(env.mock.binds[1].framebuffer, previousRead);
        EXPECT_EQ(FramebufferImpl::CurrentFramebufferBinding(FramebufferTarget::Read), previousRead);
        EXPECT_EQ(FramebufferImpl::CurrentFramebufferBinding(FramebufferTarget::Draw), 0u);

        // When already bound on GL_READ_FRAMEBUFFER, reuse that target with zero glBindFramebuffer calls.
        FramebufferImpl::BindFramebufferId(GL_READ_FRAMEBUFFER, twinId);
        env.mock.binds.clear();
        env.mock.invalidates.clear();
        const GLenum depthOnly[] = {GL_DEPTH_STENCIL_ATTACHMENT};
        MG_Impl::GLImpl::InvalidateNamedFramebufferData(fboName, 1, depthOnly);
        EXPECT_TRUE(env.mock.binds.empty());
        ASSERT_EQ(env.mock.invalidates.size(), 1u);
        EXPECT_EQ(env.mock.invalidates[0].target, static_cast<GLenum>(GL_READ_FRAMEBUFFER));
        ASSERT_EQ(env.mock.invalidates[0].attachments.size(), 1u);
        EXPECT_EQ(env.mock.invalidates[0].attachments[0], static_cast<GLenum>(GL_DEPTH_STENCIL_ATTACHMENT));
    }

    TEST(FramebufferInvalidateTest, UsesPhysicalSlotsAndSkipsStaleAttachments) {
        ScopedMockInvalidateEnv env;
        GLuint id = 0;
        MG_Impl::GLImpl::CreateFramebuffers(1, &id);
        auto fbo = MG_State::pGLContext->GetFramebufferObject(id);
        ASSERT_TRUE(fbo);
        auto& twin = FramebufferImpl::EnsureFramebufferTwin(*fbo);
        fbo->SetDrawBuffer(0, FramebufferAttachmentType::Color1);
        twin.SyncToBackend(FramebufferTarget::Draw);
        const GLenum colors[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
        MG_Impl::GLImpl::InvalidateNamedFramebufferData(id, 2, colors);
        ASSERT_EQ(env.mock.invalidates.size(), 1u);
        EXPECT_EQ(env.mock.invalidates.front().attachments,
                  (Vector<GLenum>{GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT0}));

        env.mock.invalidates.clear();
        env.mock.binds.clear();
        fbo->AttachRenderbuffer(FramebufferAttachmentType::Color0,
                                MakeShared<MG_State::GLState::RenderbufferObject>(123));
        MG_Impl::GLImpl::InvalidateNamedFramebufferSubData(id, 1, colors, 0, 0, 1, 1);
        EXPECT_TRUE(env.mock.invalidates.empty());
        EXPECT_TRUE(env.mock.binds.empty());

        fbo->Detach(FramebufferAttachmentType::Color0);
        fbo->SetDrawBuffer(0, FramebufferAttachmentType::Color0);
        twin.SyncToBackend(FramebufferTarget::Draw);
        ++FramebufferImpl::g_attachmentBackendIdGeneration;
        MG_Impl::GLImpl::InvalidateNamedFramebufferData(id, 1, colors);
        EXPECT_TRUE(env.mock.invalidates.empty());
        twin.SyncToBackend(FramebufferTarget::Draw);
        MG_Impl::GLImpl::InvalidateNamedFramebufferData(id, 1, colors);
        ASSERT_EQ(env.mock.invalidates.size(), 1u);
        EXPECT_EQ(env.mock.invalidates.front().attachments.front(), GL_COLOR_ATTACHMENT0);
    }

    TEST(FramebufferInvalidateTest, ForceOffSuppressesFullAndPartialInvalidation) {
        ScopedMockInvalidateEnv env;
        const auto previous = MG_Config::Features.EsprytFboInvalidate;
        MG_Config::Features.EsprytFboInvalidate = MG_Config::QuirkOverride::ForceOff;
        const GLenum attachment = GL_DEPTH;
        MG_Impl::GLImpl::InvalidateFramebuffer(GL_FRAMEBUFFER, 1, &attachment);
        MG_Impl::GLImpl::InvalidateNamedFramebufferSubData(0, 1, &attachment, 0, 0, 8, 8);
        MG_Config::Features.EsprytFboInvalidate = previous;
        EXPECT_TRUE(env.mock.binds.empty());
        EXPECT_TRUE(env.mock.invalidates.empty());
    }

    TEST(FramebufferInvalidateTest, RejectsInvalidFrontendArgumentsWithoutCallingDriver) {
        ScopedMockInvalidateEnv env;

        const GLenum invalidForDefault[] = {GL_COLOR_ATTACHMENT0};
        MG_Impl::GLImpl::InvalidateFramebuffer(GL_FRAMEBUFFER, 1, invalidForDefault);
        EXPECT_TRUE(env.mock.invalidates.empty());

        const GLenum validDefault[] = {GL_DEPTH};
        MG_Impl::GLImpl::InvalidateSubFramebuffer(GL_FRAMEBUFFER, 1, validDefault, 0, 0, -1, 10);
        EXPECT_TRUE(env.mock.invalidates.empty());

        // Zero-sized sub-rectangle is valid GL with no work to forward.
        MG_Impl::GLImpl::InvalidateSubFramebuffer(GL_FRAMEBUFFER, 1, validDefault, 0, 0, 0, 10);
        EXPECT_TRUE(env.mock.invalidates.empty());
    }
} // namespace
