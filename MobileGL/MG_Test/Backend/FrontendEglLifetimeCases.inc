// MobileGL - MobileGL/MG_Test/Backend/FrontendEglLifetimeCases.inc
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

namespace {
    class FrontendEGLThreadLifetime : public ::testing::Test {
    protected:
        void SetUp() override {
            m_oldState = Move(MG_State::pEGLContext);
            m_oldBackend = Move(MG_Backend::pActiveBackendObject);
            MG_State::pEGLContext = MakeUnique<MG_State::EGLState::EGLContext>();
            MG_Backend::pActiveBackendObject = MakeUnique<EglDouble>();
            Backend = static_cast<EglDouble*>(MG_Backend::pActiveBackendObject.get());
            Display = MG_State::pEGLContext->GetDisplay(EGL_DEFAULT_DISPLAY);
            ASSERT_TRUE(MG_State::pEGLContext->InitializeDisplay(Display, nullptr, nullptr));
            ASSERT_TRUE(Backend->InitializeEGLDisplay(Display, nullptr, nullptr));
            EGLint configs = 0;
            ASSERT_TRUE(MG_Impl::EGLImpl::ChooseConfig(Display, nullptr, &Config, 1, &configs));
            ASSERT_GT(configs, 0);
            const EGLint dimensions[] = {EGL_WIDTH, 4, EGL_HEIGHT, 4, EGL_NONE};
            Surface = MG_Impl::EGLImpl::CreatePbufferSurface(Display, Config, dimensions);
            ASSERT_NE(Surface, EGL_NO_SURFACE);
        }

        void TearDown() override {
            MG_Impl::EGLImpl::ReleaseThread();
            MG_State::pEGLContext = Move(m_oldState);
            MG_Backend::pActiveBackendObject = Move(m_oldBackend);
        }

        EglDouble* Backend = nullptr;
        EGLDisplay Display = EGL_NO_DISPLAY;
        EGLConfig Config = nullptr;
        EGLSurface Surface = EGL_NO_SURFACE;

    private:
        UniquePtr<MG_State::EGLState::EGLContext> m_oldState;
        UniquePtr<MG_Backend::BackendObject> m_oldBackend;
    };
} // namespace

TEST(FrontendEGLDisplayLifetime, LastTerminationAllowsReinitializingTheSameDisplay) {
    using namespace MG_Impl::EGLImpl;
    const EGLDisplay display = GetDisplay(EGL_DEFAULT_DISPLAY);
    if (display == EGL_NO_DISPLAY || !Initialize(display, nullptr, nullptr)) GTEST_SKIP() << "No EGL backend";
    EGLConfig config{};
    EGLint count = 0;
    ASSERT_TRUE(ChooseConfig(display, nullptr, &config, 1, &count));
    ASSERT_GT(count, 0);
    const EGLContext old = CreateContext(display, config, EGL_NO_CONTEXT, nullptr);
    ASSERT_NE(old, EGL_NO_CONTEXT);
    ASSERT_TRUE(Terminate(display));
    ASSERT_TRUE(Initialize(display, nullptr, nullptr));
    EGLint version = 0;
    EXPECT_FALSE(QueryContext(display, old, EGL_CONTEXT_CLIENT_VERSION, &version));
    EXPECT_EQ(GetError(), EGL_BAD_CONTEXT);
    EXPECT_EQ(GetDisplay(EGL_DEFAULT_DISPLAY), display);
    EXPECT_TRUE(Terminate(display));
}

TEST(FrontendEGLDisplayLifetime, FailedInitializationLeavesTheDisplayAndVersionOutputsUntouched) {
    using namespace MG_Impl::EGLImpl;
    const EGLDisplay display = GetDisplay(EGL_DEFAULT_DISPLAY);
    if (display == EGL_NO_DISPLAY) GTEST_SKIP() << "No EGL display";
    auto backend = Move(MG_Backend::pActiveBackendObject);
    EGLint major = -1, minor = -1;
    const EGLBoolean initialized = Initialize(display, &major, &minor);
    MG_Backend::pActiveBackendObject = Move(backend);
    EXPECT_FALSE(initialized);
    EXPECT_EQ(GetError(), EGL_NOT_INITIALIZED);
    EXPECT_FALSE(MG_State::pEGLContext->IsDisplayInitialized(display));
    EXPECT_EQ(major, -1);
    EXPECT_EQ(minor, -1);
    EXPECT_TRUE(Terminate(display));
}

TEST_F(FrontendEGLThreadLifetime, UnboundThreadsStartWithFreshApiAndErrorState) {
    using namespace MG_Impl::EGLImpl;
    std::thread first([] {
        EXPECT_TRUE(BindAPI(EGL_OPENGL_API));
        EXPECT_FALSE(BindAPI(EGL_NONE));
    });
    first.join();
    std::thread next([] {
        EXPECT_EQ(GetError(), EGL_SUCCESS);
        EXPECT_EQ(QueryAPI(), EGL_OPENGL_ES_API);
        EXPECT_TRUE(BindAPI(EGL_OPENGL_API));
        EXPECT_FALSE(BindAPI(EGL_NONE));
        EXPECT_TRUE(ReleaseThread());
        EXPECT_EQ(GetError(), EGL_SUCCESS);
        EXPECT_EQ(QueryAPI(), EGL_OPENGL_ES_API);
    });
    next.join();
}

TEST_F(FrontendEGLThreadLifetime, FailedCreationReleasesBackendRegistration) {
    using namespace MG_Impl::EGLImpl;
    Backend->pbufferInit = EglDouble::PbufferInit::Fail;
    const EGLint dimensions[] = {EGL_WIDTH, 8, EGL_HEIGHT, 8, EGL_NONE};
    EXPECT_EQ(CreatePbufferSurface(Display, Config, dimensions), EGL_NO_SURFACE);
    EXPECT_EQ(GetError(), EGL_BAD_ALLOC);
    EXPECT_FALSE(Backend->IsRegistered(Backend->ActivatingSurface()));
    EXPECT_EQ(Backend->ActiveSurface(), Surface);
    EXPECT_TRUE(Backend->IsRegistered(Surface));
}

TEST_F(FrontendEGLThreadLifetime, FailedWindowActivationRestoresThePreviousWindow) {
    ASSERT_TRUE(Backend->CreateEGLWindowSurfaceOnDisplay(Display, kS1, kWin1));
    Backend->failWindow = true;
    EXPECT_FALSE(Backend->CreateEGLWindowSurfaceOnDisplay(Display, kS2, kWin2));
    EXPECT_FALSE(Backend->IsRegistered(kS2));
    EXPECT_EQ(Backend->ActiveSurface(), kS1);
    EXPECT_TRUE(WindowIs(Backend->WindowHandleNow(), kWin1));
}

TEST_F(FrontendEGLThreadLifetime, InvalidClientQuerySetsThreadErrorBeforeInitialization) {
    using namespace MG_Impl::EGLImpl;
    auto state = Move(MG_State::pEGLContext);
    EXPECT_EQ(QueryString(EGL_NO_DISPLAY, EGL_NONE), nullptr);
    EXPECT_EQ(GetError(), EGL_BAD_PARAMETER);
    EXPECT_EQ(GetError(), EGL_SUCCESS);
    EXPECT_FALSE(MG_State::pEGLContext);
    MG_State::pEGLContext = Move(state);
}

TEST_F(FrontendEGLThreadLifetime, FailedResizePreservesLastCommittedDimensions) {
    using namespace MG_Impl::EGLImpl;
    ASSERT_TRUE(ResizePlatformWindowSurface(Display, Surface, 17, 23));
    Backend->ReleaseEGLSurface(Surface);
    EXPECT_FALSE(ResizePlatformWindowSurface(Display, Surface, 51, 71));
    EXPECT_EQ(GetError(), EGL_BAD_NATIVE_WINDOW);
    EGLint width = 0, height = 0;
    ASSERT_TRUE(QuerySurface(Display, Surface, EGL_WIDTH, &width));
    ASSERT_TRUE(QuerySurface(Display, Surface, EGL_HEIGHT, &height));
    EXPECT_EQ(width, 17);
    EXPECT_EQ(height, 23);
}

TEST_F(FrontendEGLThreadLifetime, ThreadExitReleasesCurrentContextForAnotherThread) {
    using namespace MG_Impl::EGLImpl;
    const EGLContext context = CreateContext(Display, Config, EGL_NO_CONTEXT, nullptr);
    ASSERT_NE(context, EGL_NO_CONTEXT);
    std::thread worker([&] { EXPECT_TRUE(MakeCurrent(Display, Surface, Surface, context)); });
    worker.join();

    EXPECT_TRUE(MakeCurrent(Display, Surface, Surface, context));
}

TEST_F(FrontendEGLThreadLifetime, PreBindQueriesDoNotRegisterTheExitGuardEarly) {
    using namespace MG_Impl::EGLImpl;
    const EGLContext context = CreateContext(Display, Config, EGL_NO_CONTEXT, nullptr);
    ASSERT_NE(context, EGL_NO_CONTEXT);
    bool released = false;
    std::thread worker([&] {
        EXPECT_FALSE(HasLocalCurrentContext());
        EXPECT_TRUE(ReleaseThread());
        // Destructors registered before the first bind must observe a released EGL binding.
        struct Observer {
            bool& released;
            ~Observer() { released = MG_Impl::EGLImpl::GetCurrentContext() == EGL_NO_CONTEXT; }
        };
        thread_local Observer observer{released};
        EXPECT_TRUE(MakeCurrent(Display, Surface, Surface, context));
        EXPECT_TRUE(HasLocalCurrentContext());
    });
    worker.join();
    EXPECT_TRUE(released);
    EXPECT_TRUE(MakeCurrent(Display, Surface, Surface, context));
}

TEST_F(FrontendEGLThreadLifetime, RecreatedContextPublishesItsBindingOnTheSameThread) {
    using namespace MG_Impl::EGLImpl;
    for (int i = 0; i < 2; ++i) {
        const EGLContext context = CreateContext(Display, Config, EGL_NO_CONTEXT, nullptr);
        ASSERT_NE(context, EGL_NO_CONTEXT);
        ASSERT_TRUE(MakeCurrent(Display, Surface, Surface, context));
        EXPECT_EQ(MG_State::PublishedGLThreadState(), &MG_State::g_glThreadState);
        EXPECT_TRUE(DestroyContext(Display, context));
        EXPECT_TRUE(MakeCurrent(Display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT));
        EXPECT_EQ(MG_State::PublishedGLThreadState(), nullptr);
    }
}

TEST_F(FrontendEGLThreadLifetime, ConcurrentBindingsWithdrawAndRepublishTheSurvivor) {
    using namespace MG_Impl::EGLImpl;
    const EGLContext first = CreateContext(Display, Config, EGL_NO_CONTEXT, nullptr);
    const EGLContext second = CreateContext(Display, Config, EGL_NO_CONTEXT, nullptr);
    ASSERT_NE(first, EGL_NO_CONTEXT);
    ASSERT_NE(second, EGL_NO_CONTEXT);
    const EGLint dimensions[] = {EGL_WIDTH, 4, EGL_HEIGHT, 4, EGL_NONE};
    const EGLSurface secondSurface = CreatePbufferSurface(Display, Config, dimensions);
    ASSERT_NE(secondSurface, EGL_NO_SURFACE);
    ASSERT_TRUE(MakeCurrent(Display, Surface, Surface, first));
    ASSERT_EQ(MG_State::PublishedGLThreadState(), &MG_State::g_glThreadState);

    std::promise<void> attached, leave;
    auto attachedFuture = attached.get_future();
    auto leaveFuture = leave.get_future();
    std::thread worker([&] {
        EXPECT_TRUE(MakeCurrent(Display, secondSurface, secondSurface, second));
        EXPECT_EQ(MG_State::PublishedGLThreadState(), nullptr);
        attached.set_value();
        leaveFuture.wait();
    });
    attachedFuture.wait();
    EXPECT_EQ(MG_State::PublishedGLThreadState(), nullptr);
    leave.set_value();
    worker.join();

    EXPECT_EQ(MG_State::PublishedGLThreadState(), &MG_State::g_glThreadState);
    EXPECT_TRUE(ReleaseThread());
    EXPECT_EQ(MG_State::PublishedGLThreadState(), nullptr);
    EXPECT_TRUE(DestroyContext(Display, first));
    EXPECT_TRUE(DestroyContext(Display, second));
    EXPECT_TRUE(DestroySurface(Display, secondSurface));
}

TEST_F(FrontendEGLThreadLifetime, SurfacesCannotBeBorrowedFromAnotherCurrentContext) {
    using namespace MG_Impl::EGLImpl;
    const EGLContext first = CreateContext(Display, Config, EGL_NO_CONTEXT, nullptr);
    const EGLContext second = CreateContext(Display, Config, EGL_NO_CONTEXT, nullptr);
    ASSERT_NE(first, EGL_NO_CONTEXT);
    ASSERT_NE(second, EGL_NO_CONTEXT);
    Worker owner;
    ASSERT_TRUE(owner.Run([&] { return MakeCurrent(Display, Surface, Surface, first); }));
    EXPECT_FALSE(MakeCurrent(Display, Surface, Surface, second));
    EXPECT_EQ(GetError(), EGL_BAD_ACCESS);
    EXPECT_EQ(GetCurrentContext(), EGL_NO_CONTEXT);
    EXPECT_EQ(owner.Run([] { return GetCurrentContext(); }), first);
    EXPECT_TRUE(owner.Run([] { return ReleaseThread(); }));
    EXPECT_TRUE(MakeCurrent(Display, Surface, Surface, second));
}

namespace {
    struct FenceWaitProbe {
        FenceWaitProbe() {
            active = this;
            auto& gl = MG_Backend::gBackendFunctionsTable.GL;
            gl.FenceSync = []() -> void* { return active; };
            gl.ClientWaitSync = [](void* handle, GLbitfield, GLuint64 timeout) -> GLenum {
                auto& probe = *static_cast<FenceWaitProbe*>(handle);
                probe.entered.Set();
                return probe.flushed.WaitFor(std::chrono::nanoseconds(timeout)) ? GL_CONDITION_SATISFIED
                                                                                : GL_TIMEOUT_EXPIRED;
            };
            gl.DeleteSync = [](void* handle) {
                if (handle == active && active) ++active->deletes;
            };
        }
        ~FenceWaitProbe() {
            MG_Backend::gBackendFunctionsTable.GL = saved;
            active = nullptr;
        }
        decltype(MG_Backend::gBackendFunctionsTable.GL) saved = MG_Backend::gBackendFunctionsTable.GL;
        inline static FenceWaitProbe* active = nullptr;
        Latch entered, flushed;
        std::atomic<int> deletes{0};
    };
} // namespace

TEST_F(FrontendEGLThreadLifetime, SharingContextCanFlushAndDeleteWhileAnotherWaits) {
    using namespace MG_Impl::EGLImpl;
    const EGLContext first = CreateContext(Display, Config, EGL_NO_CONTEXT, nullptr);
    const EGLContext second = CreateContext(Display, Config, first, nullptr);
    const EGLint attributes[] = {EGL_WIDTH, 4, EGL_HEIGHT, 4, EGL_NONE};
    const EGLSurface other = CreatePbufferSurface(Display, Config, attributes);
    ASSERT_TRUE(MakeCurrent(Display, Surface, Surface, first));
    FenceWaitProbe probe;
    const GLsync fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    ASSERT_NE(fence, nullptr);
    Worker waiter;
    ASSERT_TRUE(waiter.Run([&] { return MakeCurrent(Display, other, other, second); }));
    auto result = waiter.Post([&] { return glClientWaitSync(fence, GL_SYNC_FLUSH_COMMANDS_BIT, 500000000); });
    ASSERT_TRUE(probe.entered.WaitFor(std::chrono::seconds(2)));
    glFlush();
    glDeleteSync(fence);
    EXPECT_FALSE(glIsSync(fence));
    EXPECT_EQ(probe.deletes.load(), 0);
    probe.flushed.Set();
    EXPECT_EQ(result.get(), static_cast<GLenum>(GL_CONDITION_SATISFIED));
    EXPECT_EQ(probe.deletes.load(), 1);
    EXPECT_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));
}

TEST_F(FrontendEGLThreadLifetime, ExplicitFlushAndFinishReachTheNativeContext) {
    using namespace MG_Impl::EGLImpl;
    static int flushes, finishes;
    flushes = finishes = 0;
    Backend->submission = {[] { ++flushes; }, [] { ++finishes; }};
    EXPECT_TRUE(WaitClient());
    EXPECT_TRUE(WaitGL());
    EXPECT_EQ(finishes, 0);
    const EGLContext context = CreateContext(Display, Config, EGL_NO_CONTEXT, nullptr);
    ASSERT_TRUE(MakeCurrent(Display, Surface, Surface, context));
    glFlush();
    EXPECT_EQ(flushes, 1);
    EXPECT_EQ(finishes, 0);
    glFinish();
    EXPECT_EQ(finishes, 1);
    EXPECT_TRUE(WaitGL());
    EXPECT_TRUE(WaitClient());
    EXPECT_EQ(finishes, 3);
}

TEST_F(FrontendEGLThreadLifetime, EglFenceWaitRetainsTheDriverObjectWithoutHoldingTheCommandLock) {
    using namespace MG_Impl::EGLImpl;
    struct Probe final : MG_State::EGLState::Fence {
        mutable Latch entered, complete;
        EGLint ClientWait(EGLint flags, EGLTime timeout) const override {
            if (!timeout) return EGL_TIMEOUT_EXPIRED;
            EXPECT_EQ(flags, EGL_SYNC_FLUSH_COMMANDS_BIT);
            entered.Set();
            return complete.WaitFor(2s) ? EGL_CONDITION_SATISFIED : EGL_TIMEOUT_EXPIRED;
        }
        Bool ServerWait() const override { return true; }
    };
    EXPECT_EQ(eglCreateSync(Display, EGL_SYNC_FENCE, nullptr), EGL_NO_SYNC);
    EXPECT_EQ(eglGetError(), EGL_BAD_MATCH);
    const EGLContext context = CreateContext(Display, Config, EGL_NO_CONTEXT, nullptr);
    ASSERT_TRUE(MakeCurrent(Display, Surface, Surface, context));
    EXPECT_EQ(eglCreateSync(Display, EGL_SYNC_FENCE, nullptr), EGL_NO_SYNC);
    EXPECT_EQ(eglGetError(), EGL_BAD_ALLOC);
    auto probe = MakeShared<Probe>();
    WeakPtr<Probe> lifetime = probe;
    Backend->eglFence = probe;
    const auto fence = eglCreateSync(Display, EGL_SYNC_FENCE, nullptr);
    ASSERT_NE(fence, EGL_NO_SYNC);
    EGLAttrib status = EGL_SIGNALED;
    ASSERT_TRUE(eglGetSyncAttrib(Display, fence, EGL_SYNC_STATUS, &status));
    EXPECT_EQ(status, EGL_UNSIGNALED);
    EXPECT_EQ(eglClientWaitSync(Display, fence, 0, 0), EGL_TIMEOUT_EXPIRED);
    EXPECT_TRUE(eglWaitSync(Display, fence, 0));
    Worker waiter;
    auto result = waiter.Post([&] { return eglClientWaitSync(Display, fence, EGL_SYNC_FLUSH_COMMANDS_BIT, EGL_FOREVER); });
    ASSERT_TRUE(probe->entered.WaitFor(2s));
    EXPECT_TRUE(eglDestroySync(Display, fence));
    probe.reset();
    if (const auto held = lifetime.lock()) held->complete.Set();
    EXPECT_EQ(result.get(), EGL_CONDITION_SATISFIED);
    EXPECT_TRUE(lifetime.expired());
}

TEST_F(FrontendEGLThreadLifetime, ExportedEglWaitLetsAnotherThreadFlush) {
    using namespace MG_Impl::EGLImpl;
    static Latch* entered;
    static Latch* flushed;
    Latch started, submitted;
    entered = &started;
    flushed = &submitted;
    Backend->submission = {[] { flushed->Set(); }, [] {
        entered->Set();
        EXPECT_TRUE(flushed->WaitFor(2s));
    }};
    const EGLContext context = CreateContext(Display, Config, EGL_NO_CONTEXT, nullptr);
    ASSERT_TRUE(MakeCurrent(Display, Surface, Surface, context));
    Worker worker;
    auto result = worker.Post([&] {
        if (!started.WaitFor(2s)) return false;
        glFlush();
        return true;
    });
    EXPECT_TRUE(eglWaitGL());
    EXPECT_TRUE(result.get());
    Backend->submission = {};
}

TEST_F(FrontendEGLThreadLifetime, ShortNativeWaitReleasesTheCommandLockButZeroTimeoutOnlyPolls) {
    using namespace MG_Impl::EGLImpl;
    const EGLContext first = CreateContext(Display, Config, EGL_NO_CONTEXT, nullptr);
    const EGLContext second = CreateContext(Display, Config, first, nullptr);
    const EGLint attributes[] = {EGL_WIDTH, 4, EGL_HEIGHT, 4, EGL_NONE};
    const EGLSurface other = CreatePbufferSurface(Display, Config, attributes);
    ASSERT_TRUE(MakeCurrent(Display, Surface, Surface, first));
    FenceWaitProbe probe;
    Backend->nativeFence.Handle = reinterpret_cast<GLsync>(&probe);
    Backend->nativeFence.Wait = [](GLsync handle, GLbitfield, GLuint64 timeout) -> GLenum {
        auto& probe = *reinterpret_cast<FenceWaitProbe*>(handle);
        EXPECT_EQ(timeout, 500000u);
        probe.entered.Set();
        return probe.flushed.WaitFor(std::chrono::seconds(2)) ? GL_CONDITION_SATISFIED : GL_WAIT_FAILED;
    };
    const GLsync fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    ASSERT_NE(fence, nullptr);
    Worker waiter;
    ASSERT_TRUE(waiter.Run([&] { return MakeCurrent(Display, other, other, second); }));
    auto result = waiter.Post([&] { return glClientWaitSync(fence, 0, 500000); });
    ASSERT_TRUE(probe.entered.WaitFor(std::chrono::seconds(2)));
    glFlush();
    probe.flushed.Set();
    EXPECT_EQ(result.get(), static_cast<GLenum>(GL_CONDITION_SATISFIED));
    EXPECT_EQ(glClientWaitSync(fence, 0, 0), static_cast<GLenum>(GL_CONDITION_SATISFIED));
    glDeleteSync(fence);
    EXPECT_EQ(probe.deletes.load(), 1);
}

TEST_F(FrontendEGLThreadLifetime, FenceDiesWithItsLastSharingContext) {
    using namespace MG_Impl::EGLImpl;
    FenceWaitProbe probe;
    const EGLContext owner = CreateContext(Display, Config, EGL_NO_CONTEXT, nullptr);
    const EGLContext sibling = CreateContext(Display, Config, owner, nullptr);
    const EGLContext independent = CreateContext(Display, Config, EGL_NO_CONTEXT, nullptr);
    ASSERT_TRUE(MakeCurrent(Display, Surface, Surface, owner));
    const GLsync fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    ASSERT_NE(fence, nullptr);
    ASSERT_TRUE(MakeCurrent(Display, Surface, Surface, independent));
    EXPECT_FALSE(glIsSync(fence));
    glDeleteSync(fence);
    EXPECT_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_VALUE));
    ASSERT_TRUE(DestroyContext(Display, owner));
    EXPECT_EQ(probe.deletes.load(), 0);
    ASSERT_TRUE(MakeCurrent(Display, Surface, Surface, sibling));
    EXPECT_TRUE(glIsSync(fence));
    ASSERT_TRUE(DestroyContext(Display, sibling));
    EXPECT_EQ(probe.deletes.load(), 0);
    ASSERT_TRUE(ReleaseThread());
    EXPECT_EQ(probe.deletes.load(), 1);
}

TEST_F(FrontendEGLThreadLifetime, ThreadExitReapsPendingContextAndSurface) {
    using namespace MG_Impl::EGLImpl;
    const EGLContext context = CreateContext(Display, Config, EGL_NO_CONTEXT, nullptr);
    ASSERT_NE(context, EGL_NO_CONTEXT);
    const Uint64 token = MG_State::pEGLContext->GetContextClientToken(context);
    {
        Worker worker;
        ASSERT_TRUE(worker.Run([&] { return MakeCurrent(Display, Surface, Surface, context); }));
        ASSERT_TRUE(DestroyContext(Display, context));
        ASSERT_TRUE(DestroySurface(Display, Surface));
        EXPECT_EQ(Backend->ReleasedContextToken, 0u);
        EGLint width = 0;
        EXPECT_FALSE(QuerySurface(Display, Surface, EGL_WIDTH, &width));
        EXPECT_EQ(GetError(), EGL_BAD_SURFACE);
        EXPECT_FALSE(DestroySurface(Display, Surface));
        EXPECT_EQ(GetError(), EGL_BAD_SURFACE);
        EXPECT_EQ(worker.Run([] { return GetCurrentSurface(EGL_DRAW); }), Surface);
        EXPECT_TRUE(Backend->Record(Surface));
    }
    EXPECT_EQ(Backend->ReleasedContextToken, token);
    EXPECT_FALSE(Backend->Record(Surface));
}
