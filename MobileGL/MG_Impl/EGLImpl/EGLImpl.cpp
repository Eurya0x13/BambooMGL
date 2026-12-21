// MobileGL - MobileGL/MG_Impl/EGLImpl/EGLImpl.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "EGLImpl.h"
#include "EGLPlatformExtensions.h"
#include "SharedImageFlushPolicy.h"
#include "WaylandWindow.h"
#include "../GetProcAddress.h"
#include "../GLImpl/Sync/GL_Sync.h"
#include <Init.h>
#include <MG_Backend/BackendObjects.h>
#include <MG_Backend/IndexedDrawBatch.h>
#include <MG_State/EGLState/Core.h>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sstream>
#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif
#if defined(__linux__) && !defined(__ANDROID__)
#include <dlfcn.h>
#endif
#include <algorithm>
#include <chrono>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#if defined(__ANDROID__)
#include <sys/system_properties.h>
#include <MG_Backend/AndroidWindowSwap.h>
#endif
#if defined(__unix__) || defined(__linux__) || defined(__ANDROID__)
#include <time.h>
#endif

namespace MobileGL::MG_Impl::EGLImpl {
    namespace {
        // MOBILEGL_FPS_LOG=1 (on Android also the property debug.mobilegl.fps_log=1): one INFO line
        // about every two seconds with the frames this process presented, their mean frame time and
        // the presenting thread's CPU per frame. A frame rate for an app-hosted game that shows none
        // of its own (a launcher's Minecraft with the debug overlay closed, which is itself a cost).
        // Off, a swap pays one load and branch.
        Bool FrameRateLogEnabled() {
            static const Bool enabled = [] {
                const char* value = std::getenv("MOBILEGL_FPS_LOG");
#if defined(__ANDROID__)
                char property[PROP_VALUE_MAX] = {};
                if (value == nullptr && __system_property_get("debug.mobilegl.fps_log", property) > 0) value = property;
#endif
                return value != nullptr && value[0] == '1';
            }();
            return enabled;
        }

        void NoteSwapForFrameRateLog() {
            if (!FrameRateLogEnabled()) return;
            using Clock = std::chrono::steady_clock;
            static Clock::time_point windowStart = Clock::now();
            static Uint32 frames = 0;
            static Double cpuStartMs = -1.0;
            const auto threadCpuMs = []() -> Double {
#if defined(__unix__) || defined(__linux__) || defined(__ANDROID__)
                struct timespec now{};
                if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now) == 0)
                    return static_cast<Double>(now.tv_sec) * 1000.0 + static_cast<Double>(now.tv_nsec) / 1e6;
#endif
                return -1.0;
            };
            if (cpuStartMs < 0.0) cpuStartMs = threadCpuMs();
            ++frames;
            const auto now = Clock::now();
            const Double elapsedMs = std::chrono::duration<Double, std::milli>(now - windowStart).count();
            if (elapsedMs < 2000.0) return;
            const Double cpuNow = threadCpuMs();
            MGLOG_I("MobileGL fps: %.1f over %u frames (%.2f ms/frame, presenting thread CPU %.2f ms/frame)",
                    1000.0 * frames / elapsedMs, frames, elapsedMs / frames,
                    cpuNow >= 0.0 && cpuStartMs >= 0.0 ? (cpuNow - cpuStartMs) / frames : -1.0);
            windowStart = now;
            frames = 0;
            cpuStartMs = cpuNow;
        }

        // SetDispatcherCurrentApiHook.
        std::atomic<EGLenum (*)()> g_dispatcherCurrentApi{nullptr};
        using EGLStateContext = MG_State::EGLState::EGLContext;

        EGLStateContext* GetState() {
            if (!MG_State::pEGLContext) {
                // Not an error by itself: a dispatcher calls every vendor's per-thread and error
                // entry points, including a vendor that never served this process.
                MGLOG_D("pEGLContext is null. MG_State may not be initialized.");
            }
            return MG_State::pEGLContext.get();
        }

        // Entry points that can legitimately be an application's FIRST EGL
        // call (display/proc-address/string queries) lazily bring MobileGL
        // up here, so the library needs no static constructor and can
        // re-initialize after the last eglTerminate tore everything down.
        // Teardown-ish entry points keep using GetState() and fail benignly
        // when MobileGL is not initialized.
        //
        EGLStateContext* GetStateEnsureInitialized() {
            MobileGL::EnsureInitialized();
            return GetState();
        }

        MG_Backend::BackendObject* GetBackendObject(EGLStateContext* state) {
            auto* backendObject = MG_Backend::pActiveBackendObject.get();
            if (!backendObject && state) {
                state->SetError(EGL_NOT_INITIALIZED);
            }
            return backendObject;
        }


        std::recursive_mutex& EGLOperationMutex() {
            static auto* mutex = new std::recursive_mutex();
            return *mutex;
        }

        constinit thread_local Bool t_eglBound = false;

        void MarkThreadBound() {
            // Register only after MakeCurrent initializes the GL context owner.
            // A query or release on an unbound thread must not reverse their destruction order.
            struct BindingGuard {
                ~BindingGuard() {
                    if (t_eglBound) (void)ReleaseThread();
                }
            };
            thread_local BindingGuard guard;
            t_eglBound = true;
        }

        class ScopedEGLObjectShareGroup {
        public:
            ScopedEGLObjectShareGroup(MG_Backend::BackendObject* backend, Uint64 group)
                : m_backend(backend), m_previous(backend ? backend->SetEGLObjectShareGroup(group) : 0) {}
            ~ScopedEGLObjectShareGroup() {
                if (m_backend) (void)m_backend->SetEGLObjectShareGroup(m_previous);
            }

        private:
            MG_Backend::BackendObject* m_backend;
            Uint64 m_previous;
        };

        void ReleaseContextStandIn(EGLContext context);

        void FinishLocalContextDestroy(EGLContext context, Uint64 token, Uint64 group,
                                       SharedPtr<MG_State::GLState::GLContext> glState) {
            auto* backend = MG_Backend::pActiveBackendObject.get();
            {
                const ScopedEGLObjectShareGroup scope(backend, group);
                glState.reset();
            }
            if (backend) backend->ReleaseEGLContext(token);
            ReleaseContextStandIn(context);
        }
    } // namespace

    Bool HasLocalCurrentContext() {
        if (MG_State::SingleGLThreadState()) return true;
        return t_eglBound;
    }

    std::recursive_mutex* LockGLCommands(Bool bindStream, Bool keepIndexedDrawBatch) {
        auto& mutex = EGLOperationMutex();
        mutex.lock();
        namespace batch = BambooMGL_Backend::IndexedDrawBatch;
        auto& indexedDraw = batch::Current();
        if (!keepIndexedDrawBatch || batch::commandOwner != &indexedDraw) batch::Invalidate(indexedDraw);
        (void)bindStream;
        if (auto* backend = MG_Backend::pActiveBackendObject.get()) backend->BeginEGLCommands();
        indexedDraw.commandMutex = &mutex;
        batch::commandOwner = &indexedDraw;
        return &mutex;
    }

    namespace {
        // A monolith has no stream to bind: a context whose deferred destroy completed simply ends.
        void FinishReapedContexts(MG_State::EGLState::EGLContext* state) {
            if (state == nullptr) return;
            for (auto& reaped : state->TakeReapedContexts()) {
                FinishLocalContextDestroy(reaped.Handle, reaped.ClientContextToken, reaped.ShareGroupToken,
                                          Move(reaped.GLStateObject));
            }
        }
        void TearDownIdleEGL(EGLStateContext* state);

        String CurrentThreadIdString() {
            std::ostringstream stream;
            stream << std::this_thread::get_id();
            return stream.str();
        }

        MG_Backend::WindowBackend DetectWindowBackend() {
#if defined(ANDROID) || defined(__ANDROID__)
            return MG_Backend::WindowBackend::Android;
#elif defined(__APPLE__)
            return MG_Backend::WindowBackend::MetalLayer;
#elif defined(_WIN32)
            return MG_Backend::WindowBackend::Win32;
#elif defined(__linux__)
            return MG_Backend::WindowBackend::X11;
#else
            return MG_Backend::WindowBackend::Unknown;
#endif
        }

        EGLint GetAttribValue(const EGLint* attribList, EGLint attrib, EGLint defaultValue) {
            if (!attribList) {
                return defaultValue;
            }
            for (SizeT i = 0; attribList[i] != EGL_NONE; i += 2) {
                if (attribList[i] == attrib) {
                    return attribList[i + 1];
                }
            }
            return defaultValue;
        }

        EGLint GetAttribValueAttrib(const EGLAttrib* attribList, EGLint attrib, EGLint defaultValue) {
            if (!attribList) {
                return defaultValue;
            }
            for (SizeT i = 0; attribList[i] != EGL_NONE; i += 2) {
                if (attribList[i] == attrib) {
                    return static_cast<EGLint>(attribList[i + 1]);
                }
            }
            return defaultValue;
        }

        template <typename NativeType>
        Bool IsNullNativeHandle(NativeType nativeHandle) {
            if constexpr (std::is_pointer_v<NativeType>) {
                return nativeHandle == nullptr;
            } else {
                return nativeHandle == 0;
            }
        }

        template <typename NativeType>
        void* ToVoidHandle(NativeType nativeHandle) {
            if constexpr (std::is_pointer_v<NativeType>) {
                return reinterpret_cast<void*>(nativeHandle);
            } else {
                return reinterpret_cast<void*>(static_cast<SizeT>(nativeHandle));
            }
        }

        // EGL_KHR_partial_update: the surfaces whose application has declared a damage region. Their
        // buffer-age query tells the server the region follows (a driver whose age is only
        // partial_update's is then asked). Guarded by EGLOperationMutex; a destroyed surface leaves.
        std::unordered_set<EGLSurface>& DamageRegionSurfaces() {
            static auto* surfaces = new std::unordered_set<EGLSurface>();
            return *surfaces;
        }

        // A private pbuffer backs a surfaceless context. Native contexts that can be
        // current concurrently need distinct pbuffers; split clients serialize on one.
        // eglCreatePbufferSurface for the stand-in, except that a split client creates it on the
        // server as a stand-in, which takes no surface mode there (a server-owned window may follow).
        EGLSurface CreateSurfacelessStandInPbuffer(EGLStateContext* state, EGLDisplay dpy, EGLConfig config,
                                                   const EGLint* attribs);

        using StandInKey = std::pair<EGLDisplay, EGLContext>;
        std::map<StandInKey, EGLSurface>& ContextStandIns() {
            static auto* standIns = new std::map<StandInKey, EGLSurface>();
            return *standIns;
        }

        void ReleaseContextStandIn(EGLContext context) {
            auto& standIns = ContextStandIns();
            const auto it = std::find_if(standIns.begin(), standIns.end(),
                                         [context](const auto& entry) { return entry.first.second == context; });
            if (it == standIns.end()) return;
            const auto [display, surface] = std::pair(it->first.first, it->second);
            standIns.erase(it);
            if (auto* state = GetState(); state && state->ValidateSurfaceOnDisplay(display, surface)) {
                (void)DestroySurface(display, surface);
            }
        }

        EGLSurface SurfacelessStandIn(EGLStateContext* state, EGLDisplay dpy, EGLContext ctx) {
            auto& standIns = ContextStandIns();
            const StandInKey key{dpy, ctx};
            if (const auto it = standIns.find(key); it != standIns.end()) {
                if (state->ValidateSurfaceOnDisplay(dpy, it->second)) return it->second;
                standIns.erase(it);
            }
            // Any of the display's configs will do: a stand-in is never read back or presented.
            EGLConfig config = nullptr;
            EGLint count = 0;
            if (!state->GetConfigs(dpy, &config, 1, &count) || count < 1 || config == nullptr) {
                state->SetError(EGL_BAD_ALLOC);
                return EGL_NO_SURFACE;
            }
            const EGLint attribs[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
            const EGLSurface standIn = CreateSurfacelessStandInPbuffer(state, dpy, config, attribs);
            if (standIn != EGL_NO_SURFACE) standIns[key] = standIn;
            return standIn;
        }

#if MOBILEGL_WAYLAND_WINDOWS
        // Every Wayland window surface's presentation, by surface.  Guarded by EGLOperationMutex,
        // which every entry point that reaches it holds.
        UnorderedMap<EGLSurface, UniquePtr<Wayland::WindowSurface>>& WaylandSurfaces() {
            static auto* surfaces = new UnorderedMap<EGLSurface, UniquePtr<Wayland::WindowSurface>>();
            return *surfaces;
        }

        // A WINDOW ON A WAYLAND DISPLAY.  Whatever MOBILEGL_IPC_SURFACE says, the window is this
        // application's own wl_surface, so neither the server's window nor the display host's frame
        // is what it shows: the backend draws into a pbuffer of the window's size, and each swap
        // reads the frame back and attaches it to the wl_surface (WaylandWindow.h).  Answers false
        // when the display is not a Wayland one; otherwise *out is the surface, or EGL_NO_SURFACE
        // with the error set.
        // A gbm_surface is scanout memory of a device this library does not draw with; a window
        // on a GBM display is refused rather than taken for some other kind of window.
        template <typename State>
        Bool RefuseGbmWindow(State* state, EGLDisplay dpy) {
            constexpr EGLenum kPlatformGbm = 0x31D7; // EGL_PLATFORM_GBM_KHR == EGL_PLATFORM_GBM_MESA
            Uint64 nativeDisplay = 0;
            EGLenum platform = EGL_NONE;
            if (!state->GetDisplayNative(dpy, &nativeDisplay, &platform) || platform != kPlatformGbm) return false;
            MGLOG_W_ONCE("EGL: window surfaces on a GBM display are not supported (offscreen display only)");
            state->SetError(EGL_BAD_NATIVE_WINDOW);
            return true;
        }

        template <typename State>
        Bool CreateWaylandWindowSurface(State* state, EGLDisplay dpy, EGLConfig config, void* window,
                                        Bool platformWindow, EGLSurface* out) {
            Uint64 nativeDisplay = 0;
            EGLenum platform = EGL_NONE;
            if (!state->GetDisplayNative(dpy, &nativeDisplay, &platform) ||
                !Wayland::IsWaylandDisplay(nativeDisplay, platform)) {
                return false;
            }
            *out = EGL_NO_SURFACE;
            if (!state->IsDisplayInitialized(dpy)) {
                state->SetError(EGL_NOT_INITIALIZED);
                return true;
            }
            if (!state->ValidateConfigOnDisplay(dpy, config)) {
                state->SetError(EGL_BAD_CONFIG);
                return true;
            }
            EGLint width = 0;
            EGLint height = 0;
            if (!Wayland::WindowSize(window, &width, &height)) {
                state->SetError(EGL_BAD_NATIVE_WINDOW);
                return true;
            }
            EGLint alpha = 0;
            (void)state->GetConfigAttrib(dpy, config, EGL_ALPHA_SIZE, &alpha);
            auto presentation = Wayland::WindowSurface::Create(
                reinterpret_cast<void*>(static_cast<uintptr_t>(nativeDisplay)), window, width, height, alpha > 0);
            if (!presentation) {
                state->SetError(EGL_BAD_NATIVE_WINDOW);
                return true;
            }
            const EGLSurface surface =
                platformWindow ? state->CreatePlatformWindowSurface(dpy, config, window, nullptr)
                               : state->CreateWindowSurface(
                                     dpy, config, (NativeWindowType)(reinterpret_cast<uintptr_t>(window)), nullptr);
            if (surface == EGL_NO_SURFACE) return true;
            (void)state->ResizeSurface(dpy, surface, width, height);
            auto* backendObject = GetBackendObject(state);
            if (!backendObject || !backendObject->CreateEGLPbufferSurfaceOnDisplay(dpy, surface, width, height)) {
                MGLOG_E("eglCreateWindowSurface: the backend refused the %dx%d drawable behind a Wayland window", width,
                        height);
                state->DestroySurface(dpy, surface);
                state->SetError(EGL_BAD_ALLOC);
                return true;
            }
            WaylandSurfaces()[surface] = std::move(presentation);
            *out = surface;
            return true;
        }

        // A WAYLAND WINDOW THE APPLICATION RESIZED (wl_egl_window_resize). As with a driver's own
        // window surface, the new size takes effect at the next make-current or swap: the EGL
        // surface reports it, the wl_shm presentation adopts it, and the drawable behind it is
        // resized so the frame rendered at the new size is the frame read back. Qt resizes the
        // window and then makes the context current, so the make-current arm is the one it hits.
        void ApplyWaylandResize(EGLStateContext* state, EGLDisplay dpy, EGLSurface surface) {
            const auto it = WaylandSurfaces().find(surface);
            if (it == WaylandSurfaces().end()) return;
            EGLint width = 0;
            EGLint height = 0;
            if (!it->second->GetPendingResize(&width, &height)) return;
            auto* backendObject = MG_Backend::pActiveBackendObject.get();
            if (backendObject == nullptr || !backendObject->ResizeEGLWindowSurface(surface, static_cast<Uint32>(width),
                                                                                   static_cast<Uint32>(height))) {
                MGLOG_E("Wayland: the drawable behind a %dx%d window could not be resized", width, height);
                return;
            }
            (void)state->ResizeSurface(dpy, surface, width, height);
            it->second->CommitResize(width, height);
        }
#endif


        EGLSurface CreateSurfacelessStandInPbuffer(EGLStateContext* state, EGLDisplay dpy, EGLConfig config,
                                                   const EGLint* attribs) {
            return CreatePbufferSurface(dpy, config, attribs);
        }
    } // namespace

    EGLSurface CreateWindowSurface(EGLDisplay dpy, EGLConfig config, NativeWindowType window,
                                   const EGLint* attrib_list) {
        const std::lock_guard<std::recursive_mutex> operationLock(EGLOperationMutex());
        auto* state = GetState();
        if (!state) {
            return EGL_NO_SURFACE;
        }
#if MOBILEGL_WAYLAND_WINDOWS
        if (RefuseGbmWindow(state, dpy)) return EGL_NO_SURFACE;
        {
            EGLSurface waylandSurface = EGL_NO_SURFACE;
            if (CreateWaylandWindowSurface(state, dpy, config, ToVoidHandle(window), /*platformWindow=*/false,
                                           &waylandSurface)) {
                return waylandSurface;
            }
        }
#endif
        if (!state->IsDisplayInitialized(dpy)) {
            state->SetError(EGL_NOT_INITIALIZED);
            return EGL_NO_SURFACE;
        }
        if (!state->ValidateConfigOnDisplay(dpy, config)) {
            state->SetError(EGL_BAD_CONFIG);
            return EGL_NO_SURFACE;
        }
        if (IsNullNativeHandle(window)) {
            state->SetError(EGL_BAD_NATIVE_WINDOW);
            return EGL_NO_SURFACE;
        }

        Uint32 requestedWidth = static_cast<Uint32>(std::max<EGLint>(GetAttribValue(attrib_list, EGL_WIDTH, 0), 0));
        Uint32 requestedHeight = static_cast<Uint32>(std::max<EGLint>(GetAttribValue(attrib_list, EGL_HEIGHT, 0), 0));
        const MG_Backend::WindowHandle windowHandle = {
            .Backend = DetectWindowBackend(),
            .Handle = ToVoidHandle(window),
            .Width = requestedWidth,
            .Height = requestedHeight,
        };

        EGLSurface surface = state->CreateWindowSurface(dpy, config, window, attrib_list);
        if (surface == EGL_NO_SURFACE) {
            return EGL_NO_SURFACE;
        }

        auto* backendObject = GetBackendObject(state);
        if (!backendObject) {
            MGLOG_E_ONCE("activeBackendObject not initialized!");
            state->DestroySurface(dpy, surface);
            return EGL_NO_SURFACE;
        }
        if (!backendObject->CreateEGLWindowSurfaceOnDisplay(dpy, surface, windowHandle)) {
            state->DestroySurface(dpy, surface);
            state->SetError(EGL_BAD_NATIVE_WINDOW);
            return EGL_NO_SURFACE;
        }

        return surface;
    }

    EGLBoolean SwapBuffers(EGLDisplay dpy, EGLSurface draw) {
        return SwapBuffersWithDamage(dpy, draw, nullptr, 0);
    }

    // EGL_KHR/EXT_swap_buffers_with_damage. The rectangles (GL window coordinates, origin
    // bottom-left; none = the whole surface) are clipped to the surface and fitted into a record.
    // A Wayland window copies only what its shared image missed and damages only the frame's
    // rectangles; a server-owned window hands them to the native present. Either way they are a
    // hint about what changed, never a limit on what is shown.
    EGLBoolean SwapBuffersWithDamage(EGLDisplay dpy, EGLSurface draw, const EGLint* rects, EGLint n_rects) {
        const std::lock_guard<std::recursive_mutex> operationLock(EGLOperationMutex());
        BambooMGL_Backend::IndexedDrawBatch::Invalidate();
        auto* state = GetState();
        if (!state) {
            return EGL_FALSE;
        }
        if (!state->ValidateSurfaceOnDisplay(dpy, draw)) {
            state->SetError(EGL_BAD_SURFACE);
            return EGL_FALSE;
        }

        auto* backendObject = GetBackendObject(state);
        if (!backendObject) {
            MGLOG_E_ONCE("activeBackendObject not initialized!");
            return EGL_FALSE;
        }
        if (n_rects < 0 || (n_rects > 0 && rects == nullptr)) {
            state->SetError(EGL_BAD_PARAMETER);
            return EGL_FALSE;
        }
        MG_Util::Damage::Region damage = MG_Util::Damage::Region::FromEglRects(rects, n_rects);
        if (!damage.IsFull()) {
            EGLint width = 0;
            EGLint height = 0;
            if (state->QuerySurface(dpy, draw, EGL_WIDTH, &width) &&
                state->QuerySurface(dpy, draw, EGL_HEIGHT, &height)) {
                damage.Normalize(width, height);
            } else {
                damage.SetFull();
            }
        }
#if MOBILEGL_WAYLAND_WINDOWS
        // A Wayland window shows what is attached to it: the frame is read back and attached
        // BEFORE the swap, while it is still the drawable's content.
        if (auto it = WaylandSurfaces().find(draw); it != WaylandSurfaces().end()) {
            Bool (*const sessionLost)() = nullptr;
            switch (it->second->Present(damage, state->GetSwapInterval(dpy), sessionLost)) {
            case Wayland::WindowSurface::PresentResult::kPresented:
                break;
            case Wayland::WindowSurface::PresentResult::kLost:
                it->second->CommitPendingState();
                state->SetError(EGL_CONTEXT_LOST);
                return EGL_FALSE;
            case Wayland::WindowSurface::PresentResult::kNotShown:
                state->SetError(EGL_BAD_SURFACE);
                return EGL_FALSE;
            }
        }
#endif
        const auto submit = [&] {
            return damage.IsFull() ? backendObject->SwapEGLBuffers(dpy, draw)
                                   : backendObject->SwapEGLBuffersWithDamage(dpy, draw, damage);
        };
#if defined(__ANDROID__)
        const Bool swapped = BambooMGL_Backend::AndroidWindowSwap::Submit(submit, *state);
#else
        const Bool swapped = submit();
        if (!swapped) state->SetError(EGL_BAD_SURFACE);
#endif
        if (!swapped) {
            MGLOG_E_ONCE("eglSwapBuffers failed on thread=%s dpy=%p draw=%p", CurrentThreadIdString().c_str(), dpy,
                         draw);
            return EGL_FALSE;
        }
#if MOBILEGL_WAYLAND_WINDOWS
        // A resize made between frames takes effect for the next one.
        ApplyWaylandResize(state, dpy, draw);
#endif
        NoteSwapForFrameRateLog();
        return EGL_TRUE;
    }

    EGLBoolean ChooseConfig(EGLDisplay dpy, const EGLint* attrib_list, EGLConfig* configs, EGLint config_size,
                            EGLint* num_config) {
        auto* state = GetState();
        if (!state) {
            return EGL_FALSE;
        }
        return state->ChooseConfig(dpy, attrib_list, configs, config_size, num_config) ? EGL_TRUE : EGL_FALSE;
    }

    EGLContext CreateContext(EGLDisplay dpy, EGLConfig config, EGLContext shareCtx, const EGLint* attrib_list) {
        const std::lock_guard<std::recursive_mutex> operationLock(EGLOperationMutex());
        auto* state = GetState();
        if (!state) {
            return EGL_NO_CONTEXT;
        }
        // The API the context is for, as the dispatcher reports it (SetDispatcherCurrentApiHook):
        // an ES context made without an eglBindAPI - or with one of the default - is an ES context.
        if (const auto currentApi = g_dispatcherCurrentApi.load()) {
            const EGLenum api = currentApi();
            if (api == EGL_OPENGL_API || api == EGL_OPENGL_ES_API) state->SetBoundAPI(api);
        }
        EGLContext context =
            state->CreateContext(dpy, config, shareCtx, attrib_list, true, ResetNotificationAvailable());
        if (context == EGL_NO_CONTEXT) {
            return EGL_NO_CONTEXT;
        }
        auto* backend = MG_Backend::pActiveBackendObject.get();
        const Uint64 group = state->GetContextShareGroupToken(context);
        if (backend) backend->RegisterEGLContext(context, state->GetContextClientToken(context), group);
        const ScopedEGLObjectShareGroup scope(backend, group);
        (void)state->BuildContextGLState(context);
        return context;
    }

    EGLBoolean Initialize(EGLDisplay dpy, EGLint* major, EGLint* minor) {
        // Serialize backend initialization and frontend publication with Terminate.
        const std::lock_guard<std::recursive_mutex> operationLock(EGLOperationMutex());
        auto* state = GetStateEnsureInitialized();
        if (!state) {
            return EGL_FALSE;
        }
        if (!state->ValidateDisplay(dpy)) {
            state->SetError(EGL_BAD_DISPLAY);
            return EGL_FALSE;
        }
        auto* backend = GetBackendObject(state);
        if (!backend) return EGL_FALSE;
        EGLint backendMajor = 0, backendMinor = 0;
        if (!backend->InitializeEGLDisplay(dpy, &backendMajor, &backendMinor)) {
            state->SetError(EGL_NOT_INITIALIZED);
            return EGL_FALSE;
        }
        if (!state->InitializeDisplay(dpy, nullptr, nullptr)) return EGL_FALSE;
        if (major) *major = backendMajor;
        if (minor) *minor = backendMinor;
        return EGL_TRUE;
    }

    EGLDisplay GetDisplay(NativeDisplayType display) {
        auto* state = GetStateEnsureInitialized();
        if (!state) {
            return EGL_NO_DISPLAY;
        }
        return state->GetDisplay(display);
    }

    EGLint GetError() {
        return EGLStateContext::ConsumeError();
    }

    EGLBoolean MakeCurrent(EGLDisplay dpy, EGLSurface draw, EGLSurface read, EGLContext ctx) {
        const std::lock_guard<std::recursive_mutex> operationLock(EGLOperationMutex());
        BambooMGL_Backend::IndexedDrawBatch::Invalidate();
        auto* state = GetState();
        if (!state) {
            return EGL_FALSE;
        }

        const auto oldDisplay = state->GetCurrentDisplay();
        const auto oldDraw = state->GetCurrentSurface(EGL_DRAW);
        const auto oldRead = state->GetCurrentSurface(EGL_READ);
        const auto oldContext = state->GetCurrentContext();
        const String threadId = CurrentThreadIdString();

        MGLOG_D(
            "eglMakeCurrent begin thread=%s dpy=%p draw=%p read=%p ctx=%p oldDpy=%p oldDraw=%p oldRead=%p oldCtx=%p",
            threadId.c_str(), dpy, draw, read, ctx, oldDisplay, oldDraw, oldRead, oldContext);

        if (!state->MakeCurrent(dpy, draw, read, ctx, true)) {
            const EGLint error = state->ConsumeError();
            MGLOG_D("eglMakeCurrent rejected by EGLState thread=%s error=0x%04x", threadId.c_str(), error);
            state->SetError(error);
            return EGL_FALSE;
        }
#if MOBILEGL_WAYLAND_WINDOWS
        if (draw != EGL_NO_SURFACE) ApplyWaylandResize(state, dpy, draw);
#endif

        const Bool releaseCurrentRequest = draw == EGL_NO_SURFACE && read == EGL_NO_SURFACE && ctx == EGL_NO_CONTEXT;
        if (releaseCurrentRequest) {
            if (auto* backendObject = MG_Backend::pActiveBackendObject.get()) {
                if (!backendObject->MakeEGLCurrent(dpy, draw, read, ctx)) {
                    MGLOG_E_ONCE("eglMakeCurrent release failed in backend thread=%s", threadId.c_str());
                    state->SetError(EGL_BAD_ACCESS);
                    return EGL_FALSE;
                }
            }
            (void)state->MakeCurrent(dpy, draw, read, ctx);
            t_eglBound = false;
            MG_State::ReleaseSingleGLThread();
            MGLOG_D("eglMakeCurrent release succeeded thread=%s", threadId.c_str());
            FinishReapedContexts(state);
            if (oldDisplay != EGL_NO_DISPLAY && !state->IsDisplayInitialized(oldDisplay)) TearDownIdleEGL(state);
            return EGL_TRUE;
        }

        auto* backendObject = GetBackendObject(state);
        if (!backendObject) {
            MGLOG_E_ONCE("activeBackendObject not initialized!");
            return EGL_FALSE;
        }
        // The frontend records a surfaceless binding. The backend renders into a private pbuffer.
        EGLSurface backendDraw = draw;
        EGLSurface backendRead = read;
        if (draw == EGL_NO_SURFACE && read == EGL_NO_SURFACE) {
            backendDraw = backendRead = SurfacelessStandIn(state, dpy, ctx);
            if (backendDraw == EGL_NO_SURFACE) {
                const EGLint error = state->ConsumeError();
                MGLOG_E_ONCE("eglMakeCurrent: no stand-in pbuffer for a surfaceless binding thread=%s (error=0x%04x)",
                             threadId.c_str(), error);
                state->SetError(error != EGL_SUCCESS ? error : EGL_BAD_ALLOC);
                return EGL_FALSE;
            }
        }
        if (!backendObject->MakeEGLCurrent(dpy, backendDraw, backendRead, ctx)) {
            MGLOG_E_ONCE("eglMakeCurrent backend attach failed thread=%s dpy=%p draw=%p read=%p ctx=%p",
                         threadId.c_str(), dpy, draw, read, ctx);
            state->SetError(EGL_BAD_ACCESS);
            return EGL_FALSE;
        }
        (void)state->MakeCurrent(dpy, draw, read, ctx);
        MarkThreadBound();
        MG_State::CacheSingleGLThread();
        MGLOG_D("eglMakeCurrent attach succeeded thread=%s dpy=%p draw=%p read=%p ctx=%p", threadId.c_str(), dpy, draw,
                read, ctx);
        FinishReapedContexts(state);
        return EGL_TRUE;
    }

    EGLBoolean DestroyContext(EGLDisplay dpy, EGLContext ctx) {
        const std::lock_guard<std::recursive_mutex> operationLock(EGLOperationMutex());
        auto* state = GetState();
        if (!state) {
            return EGL_FALSE;
        }
        BambooMGL_Backend::IndexedDrawBatch::Invalidate();
        // Retain the identity and state until backend cleanup, even if the
        // frontend immediately retires the context handle.
        const Uint64 contextToken = state->GetContextClientToken(ctx);
        const Uint64 shareGroupToken = state->GetContextShareGroupToken(ctx);
        SharedPtr<MG_State::GLState::GLContext> glState = state->GetContextGLState(ctx);
        Bool deferred = false;
        if (!state->DestroyContext(dpy, ctx, &deferred)) {
            return EGL_FALSE;
        }
        // A current context keeps drawing until its owner releases it.
        if (deferred) return EGL_TRUE;
        FinishLocalContextDestroy(ctx, contextToken, shareGroupToken, Move(glState));
        return EGL_TRUE;
    }

    EGLBoolean DestroySurface(EGLDisplay dpy, EGLSurface surface) {
        const std::lock_guard<std::recursive_mutex> operationLock(EGLOperationMutex());
        BambooMGL_Backend::IndexedDrawBatch::Invalidate();
        auto* state = GetState();
        if (!state) {
            return EGL_FALSE;
        }
        if (!state->DestroySurface(dpy, surface)) {
            return EGL_FALSE;
        }
        DamageRegionSurfaces().erase(surface);
#if MOBILEGL_WAYLAND_WINDOWS
        WaylandSurfaces().erase(surface);
#endif
        if (auto* backendObject = MG_Backend::pActiveBackendObject.get()) {
            backendObject->ReleaseEGLSurface(surface);
        }
        return EGL_TRUE;
    }

    namespace {
        void TearDownIdleEGL(EGLStateContext* state) {
            if (state->HasAnyInitializedDisplay() || state->HasAnyCurrentContext()) return;
            if (auto* backend = MG_Backend::pActiveBackendObject.get()) backend->ReleaseEGLResources();
            MG_State::ReleaseProcessDefaultGLContext();
            MobileGL::ReleaseIdleEGLRuntime();
        }
    } // namespace

    EGLBoolean Terminate(EGLDisplay dpy) {
        const std::lock_guard<std::recursive_mutex> operationLock(EGLOperationMutex());
        BambooMGL_Backend::IndexedDrawBatch::Invalidate();
        auto* state = GetState();
        if (!state) {
            return EGL_FALSE;
        }
        if (!state->TerminateDisplay(dpy)) {
            return EGL_FALSE;
        }
        std::erase_if(ContextStandIns(), [dpy](const auto& entry) { return entry.first.first == dpy; });
        std::erase_if(DamageRegionSurfaces(), [state](EGLSurface surface) { return !state->ValidateSurface(surface); });
#if MOBILEGL_WAYLAND_WINDOWS
        auto& presentations = WaylandSurfaces();
        for (auto it = presentations.begin(); it != presentations.end();) {
            if (state->ValidateSurface(it->first))
                ++it;
            else
                it = presentations.erase(it);
        }
#endif
        FinishReapedContexts(state);
        if (auto* backendObject = MG_Backend::pActiveBackendObject.get()) {
            // The display's dma-buf EGLImages went with it; so do their shared-image references.
            MG_Backend::ClientHooks* client = backendObject->AsClient();
            for (const Uint64 sharedImageId : state->TakeOrphanedSharedImages()) {
                if (client != nullptr) (void)client->ReleaseSharedImage(sharedImageId);
            }
            backendObject->ReleaseEGLDisplay(dpy);
        }
        TearDownIdleEGL(state);
        return EGL_TRUE;
    }

    EGLBoolean ReleaseThread() {
        // EGL thread release also runs when an application thread exits.
        const std::lock_guard<std::recursive_mutex> operationLock(EGLOperationMutex());
        BambooMGL_Backend::IndexedDrawBatch::Invalidate();
        MG_State::ReleaseSingleGLThread();
        t_eglBound = false;
        if (!MG_State::pEGLContext) {
            EGLStateContext::ResetThreadAPI();
            return EGL_TRUE;
        }
        auto* state = GetState();
        const EGLDisplay oldDisplay = state->GetCurrentDisplay();
        if (oldDisplay == EGL_NO_DISPLAY) {
            EGLStateContext::ResetThreadAPI();
            return EGL_TRUE;
        }
        if (auto* backendObject = MG_Backend::pActiveBackendObject.get()) {
            (void)backendObject->MakeEGLCurrent(EGL_NO_DISPLAY, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        }
        state->ReleaseThread();
        FinishReapedContexts(state);
        if (oldDisplay != EGL_NO_DISPLAY && !state->IsDisplayInitialized(oldDisplay)) TearDownIdleEGL(state);
        return EGL_TRUE;
    }

    EGLContext GetCurrentContext() {
        auto* state = GetState();
        if (!state) {
            return EGL_NO_CONTEXT;
        }
        return state->GetCurrentContext();
    }

    EGLBoolean GetConfigAttrib(EGLDisplay dpy, EGLConfig config, EGLint attribute, EGLint* value) {
        auto* state = GetState();
        if (!state) {
            return EGL_FALSE;
        }
        return state->GetConfigAttrib(dpy, config, attribute, value) ? EGL_TRUE : EGL_FALSE;
    }

    EGLBoolean BindAPI(EGLenum api) {
        if (api != EGL_OPENGL_API && api != EGL_OPENGL_ES_API) {
            EGLStateContext::SetError(EGL_BAD_PARAMETER);
            return EGL_FALSE;
        }
        EGLStateContext::SetBoundAPI(api);
        return EGL_TRUE;
    }

    EGLSurface GetCurrentSurface(EGLint readdraw) {
        auto* state = GetState();
        if (!state) {
            return EGL_NO_SURFACE;
        }
        return state->GetCurrentSurface(readdraw);
    }

    EGLBoolean QuerySurface(EGLDisplay display, EGLSurface surface, EGLint attribute, EGLint* value) {
        auto* state = GetState();
        if (!state) {
            return EGL_FALSE;
        }
        // EGL_EXT_buffer_age. The buffers are the server's, so the server answers - in the stream,
        // behind the records already written, for the buffer the next frame draws into. Only for the
        // calling thread's draw surface: that is the buffer the question is about (and the stream is
        // bound to its context).
        if (attribute == EGL_BUFFER_AGE_EXT) {
            const std::lock_guard<std::recursive_mutex> operationLock(EGLOperationMutex());
            if (!SharedImagesAvailable()) {
                state->SetError(EGL_BAD_ATTRIBUTE);
                return EGL_FALSE;
            }
            if (!state->ValidateSurfaceOnDisplay(display, surface)) {
                state->SetError(EGL_BAD_SURFACE);
                return EGL_FALSE;
            }
            if (value == nullptr) {
                state->SetError(EGL_BAD_PARAMETER);
                return EGL_FALSE;
            }
            if (state->GetCurrentSurface(EGL_DRAW) != surface) {
                state->SetError(EGL_BAD_SURFACE);
                return EGL_FALSE;
            }
            EGLint age = 0;
            MG_Backend::ClientHooks* client = MG_Backend::ClientHooksOf(MG_Backend::pActiveBackendObject.get());
            const Bool regionFollows = DamageRegionSurfaces().count(surface) != 0;
            if (client == nullptr || !client->QueryBufferAge(regionFollows, &age)) age = 0;
            *value = age;
            return EGL_TRUE;
        }
        // A size that changes under the application (a server-owned window resized) arrives from the
        // backend: let it bring the surface's record up to date first, so a caller that polls the size
        // while it draws nothing still sees the change.
        if (attribute == EGL_WIDTH || attribute == EGL_HEIGHT) {
            if (auto* client = MG_Backend::ClientHooksOf(MG_Backend::pActiveBackendObject.get()))
                client->RefreshSurfaceExtent(surface);
        }
        return state->QuerySurface(display, surface, attribute, value) ? EGL_TRUE : EGL_FALSE;
    }

    // EGL_KHR_partial_update: the region this frame draws, before it draws (GL window coordinates;
    // none = the whole surface). Forwarded in the stream to the server's native surface. More than
    // kMaxRects rectangles are merged, so an application declaring that many draws their bounds.
    EGLBoolean SetDamageRegion(EGLDisplay dpy, EGLSurface surface, const EGLint* rects, EGLint n_rects) {
        const std::lock_guard<std::recursive_mutex> operationLock(EGLOperationMutex());
        auto* state = GetState();
        if (!state) return EGL_FALSE;
        if (!SharedImagesAvailable()) {
            state->SetError(EGL_BAD_DISPLAY);
            return EGL_FALSE;
        }
        if (!state->ValidateSurfaceOnDisplay(dpy, surface)) {
            state->SetError(EGL_BAD_SURFACE);
            return EGL_FALSE;
        }
        if (state->GetCurrentSurface(EGL_DRAW) != surface) {
            state->SetError(EGL_BAD_MATCH);
            return EGL_FALSE;
        }
        if (n_rects < 0 || (n_rects > 0 && rects == nullptr)) {
            state->SetError(EGL_BAD_PARAMETER);
            return EGL_FALSE;
        }
        MG_Util::Damage::Region region = MG_Util::Damage::Region::FromEglRects(rects, n_rects);
        if (!region.IsFull()) {
            EGLint width = 0;
            EGLint height = 0;
            if (state->QuerySurface(dpy, surface, EGL_WIDTH, &width) &&
                state->QuerySurface(dpy, surface, EGL_HEIGHT, &height))
                region.Normalize(width, height);
            else
                region.SetFull();
        }
        DamageRegionSurfaces().insert(surface);
        if (auto* client = MG_Backend::ClientHooksOf(MG_Backend::pActiveBackendObject.get()))
            (void)client->SetDamageRegion(region);
        return EGL_TRUE;
    }

    char const* QueryString(EGLDisplay display, EGLint name) {
        // THE CLIENT QUERIES BRING NOTHING UP. A dispatcher with several vendors asks every one of
        // them for its client extensions before it picks one, so answering this must not cost a
        // session - nor wait for a server that is not there.
        if (display == EGL_NO_DISPLAY) {
            switch (name) {
            case EGL_VENDOR:
                return "MobileGL";
            case EGL_VERSION:
                return "1.5 MobileGL";
            case EGL_CLIENT_APIS:
                return "OpenGL OpenGL_ES";
            case EGL_EXTENSIONS:
                return kClientExtensionString;
            default:
                EGLStateContext::SetError(EGL_BAD_PARAMETER);
                return nullptr;
            }
        }
        auto* state = GetStateEnsureInitialized();
        if (!state) {
            return nullptr;
        }

        if (display != EGL_NO_DISPLAY && !state->ValidateDisplay(display)) {
            state->SetError(EGL_BAD_DISPLAY);
            return nullptr;
        }

        switch (name) {
        case EGL_VENDOR:
            return "MobileGL";
        case EGL_VERSION:
            return "1.5 MobileGL";
        case EGL_CLIENT_APIS:
            return "OpenGL OpenGL_ES";
        case EGL_EXTENSIONS:
            // One list, in EGLPlatformExtensions.h, because the vendor string glvnd reads and
            // this query an application reads have to agree: an application that does not see the
            // platform extension here never asks for a platform display at all.
            if (display == EGL_NO_DISPLAY) return kClientExtensionString;
            if (SharedImagesAvailable()) return kDisplayExtensionStringWithSharedImages;
            return ResetNotificationAvailable() ? kDisplayExtensionStringWithResetNotification
                                                : kDisplayExtensionString;
        default:
            state->SetError(EGL_BAD_PARAMETER);
            return nullptr;
        }
    }

    EGLBoolean SwapInterval(EGLDisplay dpy, EGLint interval) {
        auto* state = GetState();
        if (!state) {
            return EGL_FALSE;
        }
        if (!state->SwapInterval(dpy, interval)) {
            return EGL_FALSE;
        }
        // Forward the request to the backend's native presentation path; without this
        // the app's vsync setting only ever reaches MobileGL's shadow state and the
        // native surface stays at the driver default (interval 1 = always vsynced).
        auto* backendObject = GetBackendObject(state);
        if (backendObject) {
            backendObject->SetEGLSwapInterval(static_cast<Int>(interval));
        }
        return EGL_TRUE;
    }

    EGLSurface CreatePbufferSurface(EGLDisplay dpy, EGLConfig config, const EGLint* attrib_list) {
        const std::lock_guard<std::recursive_mutex> operationLock(EGLOperationMutex());
        auto* state = GetState();
        if (!state) {
            return EGL_NO_SURFACE;
        }
        const EGLint width = GetAttribValue(attrib_list, EGL_WIDTH, 1);
        const EGLint height = GetAttribValue(attrib_list, EGL_HEIGHT, 1);
        EGLSurface surface = state->CreatePbufferSurface(dpy, config, attrib_list);
        if (surface == EGL_NO_SURFACE) {
            return EGL_NO_SURFACE;
        }

        auto* backendObject = GetBackendObject(state);
        if (!backendObject) {
            state->DestroySurface(dpy, surface);
            return EGL_NO_SURFACE;
        }
        if (!backendObject->CreateEGLPbufferSurfaceOnDisplay(dpy, surface, width, height)) {
            state->DestroySurface(dpy, surface);
            state->SetError(EGL_BAD_ALLOC);
            return EGL_NO_SURFACE;
        }

        return surface;
    }

    EGLBoolean BindTexImage(EGLDisplay dpy, EGLSurface surface, EGLint buffer) {
        auto* state = GetState();
        if (!state) {
            return EGL_FALSE;
        }
        if (!state->ValidateSurfaceOnDisplay(dpy, surface)) {
            state->SetError(EGL_BAD_SURFACE);
            return EGL_FALSE;
        }
        if (buffer != EGL_BACK_BUFFER) {
            state->SetError(EGL_BAD_PARAMETER);
            return EGL_FALSE;
        }
        return EGL_TRUE;
    }

    EGLBoolean ReleaseTexImage(EGLDisplay dpy, EGLSurface surface, EGLint buffer) {
        auto* state = GetState();
        if (!state) {
            return EGL_FALSE;
        }
        if (!state->ValidateSurfaceOnDisplay(dpy, surface)) {
            state->SetError(EGL_BAD_SURFACE);
            return EGL_FALSE;
        }
        if (buffer != EGL_BACK_BUFFER) {
            state->SetError(EGL_BAD_PARAMETER);
            return EGL_FALSE;
        }
        return EGL_TRUE;
    }

    EGLBoolean CopyBuffers(EGLDisplay dpy, EGLSurface surface, EGLNativePixmapType target) {
        auto* state = GetState();
        if (!state) {
            return EGL_FALSE;
        }
        if (!state->ValidateSurfaceOnDisplay(dpy, surface)) {
            state->SetError(EGL_BAD_SURFACE);
            return EGL_FALSE;
        }
        if (IsNullNativeHandle(target)) {
            state->SetError(EGL_BAD_NATIVE_PIXMAP);
            return EGL_FALSE;
        }
        return EGL_TRUE;
    }

    EGLSurface CreatePbufferFromClientBuffer(EGLDisplay dpy, EGLenum buftype, EGLClientBuffer buffer, EGLConfig config,
                                             const EGLint* attrib_list) {
        auto* state = GetState();
        if (!state) {
            return EGL_NO_SURFACE;
        }
        return state->CreatePbufferFromClientBuffer(dpy, buftype, buffer, config, attrib_list);
    }

    EGLSurface CreatePixmapSurface(EGLDisplay dpy, EGLConfig config, EGLNativePixmapType pixmap,
                                   const EGLint* attrib_list) {
        auto* state = GetState();
        if (!state) {
            return EGL_NO_SURFACE;
        }
        return state->CreatePixmapSurface(dpy, config, pixmap, attrib_list);
    }

    EGLBoolean GetConfigs(EGLDisplay dpy, EGLConfig* configs, EGLint config_size, EGLint* num_config) {
        auto* state = GetState();
        if (!state) {
            return EGL_FALSE;
        }
        return state->GetConfigs(dpy, configs, config_size, num_config) ? EGL_TRUE : EGL_FALSE;
    }

    EGLDisplay GetCurrentDisplay() {
        auto* state = GetState();
        if (!state) {
            return EGL_NO_DISPLAY;
        }
        return state->GetCurrentDisplay();
    }

    EGLenum QueryAPI() {
        return EGLStateContext::GetBoundAPI();
    }

    EGLBoolean QueryContext(EGLDisplay dpy, EGLContext ctx, EGLint attribute, EGLint* value) {
        auto* state = GetState();
        if (!state) {
            return EGL_FALSE;
        }
        return state->QueryContext(dpy, ctx, attribute, value) ? EGL_TRUE : EGL_FALSE;
    }

    EGLBoolean SurfaceAttrib(EGLDisplay dpy, EGLSurface surface, EGLint attribute, EGLint value) {
        (void)value;

        auto* state = GetState();
        if (!state) {
            return EGL_FALSE;
        }
        if (!state->ValidateSurfaceOnDisplay(dpy, surface)) {
            state->SetError(EGL_BAD_SURFACE);
            return EGL_FALSE;
        }

        switch (attribute) {
        case EGL_MIPMAP_LEVEL:
        case EGL_SWAP_BEHAVIOR:
        case EGL_TEXTURE_FORMAT:
        case EGL_TEXTURE_TARGET:
        case EGL_MIPMAP_TEXTURE:
            return EGL_TRUE;
        default:
            state->SetError(EGL_BAD_ATTRIBUTE);
            return EGL_FALSE;
        }
    }

    EGLBoolean WaitClient() {
        {
            const std::lock_guard lock(EGLOperationMutex());
            if (GetCurrentContext() == EGL_NO_CONTEXT) return EGL_TRUE;
        }
        GLImpl::Finish();
        return EGL_TRUE;
    }

    EGLBoolean WaitGL() {
        return WaitClient();
    }

    EGLBoolean WaitNative(EGLint engine) {
        (void)engine;
        return EGL_TRUE;
    }

    EGLSync CreateSync(EGLDisplay dpy, EGLenum type, const EGLAttrib* attrib_list) {
        auto* state = GetState();
        if (!state) {
            return EGL_NO_SYNC;
        }
        if (type != EGL_SYNC_FENCE || !state->IsDisplayInitialized(dpy) || (attrib_list && *attrib_list != EGL_NONE))
            return state->CreateSync(dpy, type, attrib_list);
        if (state->GetCurrentDisplay() != dpy || state->GetCurrentContext() == EGL_NO_CONTEXT) {
            state->SetError(EGL_BAD_MATCH);
            return EGL_NO_SYNC;
        }
        auto* backend = GetBackendObject(state);
        if (!backend) return EGL_NO_SYNC;
        auto fence = backend->CreateEGLFence();
        if (!fence) {
            state->SetError(EGL_BAD_ALLOC);
            return EGL_NO_SYNC;
        }
        return state->CreateSync(dpy, type, attrib_list, Move(fence));
    }

    EGLint DupNativeFenceFD(EGLDisplay dpy, EGLSync sync) {
        auto* state = GetState();
        if (!state) {
            return EGL_NO_NATIVE_FENCE_FD_ANDROID;
        }
        return state->DupNativeFenceFD(dpy, sync);
    }

    EGLBoolean DestroySync(EGLDisplay dpy, EGLSync sync) {
        auto* state = GetState();
        if (!state) {
            return EGL_FALSE;
        }
        return state->DestroySync(dpy, sync) ? EGL_TRUE : EGL_FALSE;
    }

    EGLint ClientWaitSync(EGLDisplay dpy, EGLSync sync, EGLint flags, EGLTime timeout) {
        SharedPtr<MG_State::EGLState::Fence> fence;
        {
            const std::lock_guard lock(EGLOperationMutex());
            auto* state = GetState();
            if (!state) return EGL_FALSE;
            fence = state->AcquireFence(dpy, sync);
        }
        return EGLStateContext::ClientWaitFence(fence, flags, timeout);
    }

    EGLBoolean GetSyncAttrib(EGLDisplay dpy, EGLSync sync, EGLint attribute, EGLAttrib* value) {
        auto* state = GetState();
        if (!state) {
            return EGL_FALSE;
        }
        return state->GetSyncAttrib(dpy, sync, attribute, value) ? EGL_TRUE : EGL_FALSE;
    }

    void SetDispatcherCurrentApiHook(EGLenum (*hook)()) {
        g_dispatcherCurrentApi.store(hook);
    }

    Bool ResetNotificationAvailable() {
        return false;
    }

    Bool SharedImagesAvailable() {
        return false;
    }

    // Whether the server can hold YUV images (its platform allocates the formats): asked once, by
    // allocating and dropping a small NV12 image, and only when a YUV question first comes up.
    Bool SharedImageYuvAvailable() {
        if (!SharedImagesAvailable()) return false;
        static std::atomic<Int> answer{-1};
        const Int known = answer.load(std::memory_order_acquire);
        if (known >= 0) return known != 0;
        auto* backendObject = MG_Backend::pActiveBackendObject.get();
        if (backendObject == nullptr) return false;
        MG_Backend::ClientHooks* client = backendObject->AsClient();
        MG_Backend::SharedImageExport probe{};
        const Bool allocated = client != nullptr && client->AllocateSharedImage(
                                                        16, 16, MG_State::EGLState::EGLContext::kDrmFourccNv12, &probe);
#if !defined(_WIN32)
        if (probe.Fd >= 0) ::close(probe.Fd);
#endif
        if (allocated && probe.Id != 0) (void)client->ReleaseSharedImage(probe.Id);
        answer.store(allocated ? 1 : 0, std::memory_order_release);
        MGLOG_I("Shared images: the server %s YUV (NV12) images", allocated ? "holds" : "has no");
        return allocated;
    }

    // Whether two descriptors name one dma-buf (a YUV import's planes must be in one buffer).
    Bool SameDmaBuf(int a, int b) {
        if (a == b) return true;
#if defined(_WIN32)
        return false;
#else
        struct stat sa{}, sb{};
        return ::fstat(a, &sa) == 0 && ::fstat(b, &sb) == 0 && sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
#endif
    }

    Bool LookupSharedImage(EGLImage image, Uint64* id, EGLint* width, EGLint* height) {
        auto* state = GetState();
        MG_State::EGLState::EGLContext::SharedImageInfo info;
        if (!state || !state->GetSharedImage(image, &info)) return false;
        *id = info.Id;
        *width = info.Width;
        *height = info.Height;
        return true;
    }

    namespace {
        std::atomic<Bool>& SharedImageBoundToTexture() {
            static std::atomic<Bool> bound{false};
            return bound;
        }
    } // namespace

    void NoteSharedImageBoundToTexture() {
        SharedImageBoundToTexture().store(true, std::memory_order_relaxed);
    }

    void FlushSharedImageAccesses() {
        if (!SharedImageBoundToTexture().load(std::memory_order_relaxed) &&
            std::getenv("MOBILEGL_SHARED_IMAGE_FLUSH_SYNC") == nullptr)
            return;
        constexpr Bool ownsServerWindow = false;
        if (!FlushPublishesSharedImageAccesses(SharedImagesAvailable(), SharedImageBoundToTexture().load(),
                                               ownsServerWindow, std::getenv("MOBILEGL_SHARED_IMAGE_FLUSH_SYNC")))
            return;
        auto* backendObject = MG_Backend::pActiveBackendObject.get();
        MG_Backend::ClientHooks* client = MG_Backend::ClientHooksOf(backendObject);
        if (backendObject != nullptr && (client == nullptr || !client->FlushSharedImageAccesses())) {
            MGLOG_E_ONCE("glFlush: this session's shared-image accesses could not be published; another session may "
                         "read them early");
        }
    }

    EGLImage CreateImage(EGLDisplay dpy, EGLContext ctx, EGLenum target, EGLClientBuffer buffer,
                         const EGLAttrib* attrib_list) {
        auto* state = GetState();
        if (!state) {
            return EGL_NO_IMAGE;
        }
        if (target != EGL_LINUX_DMA_BUF_EXT) {
            return state->CreateImage(dpy, ctx, target, buffer, attrib_list);
        }

        // EGL_EXT_image_dma_buf_import. The only dma-bufs this library can bind are the server's
        // own shared images (a client's linux-dmabuf wl_buffer): the descriptor goes to the
        // server, which names the image it was exported from, or refuses it.
        if (!SharedImagesAvailable()) {
            state->SetError(EGL_BAD_PARAMETER);
            return EGL_NO_IMAGE;
        }
        MG_State::EGLState::EGLContext::DmaBufImportAttribs request;
        if (!state->PrepareDmaBufImport(dpy, ctx, buffer, attrib_list, &request)) {
            return EGL_NO_IMAGE;
        }
        // GetBackendObject reports the missing backend; a backend that is no remote server's client
        // imports nothing.
        MG_Backend::ClientHooks* client = MG_Backend::ClientHooksOf(GetBackendObject(state));
        Uint64 sharedImageId = 0;
        Bool imported = false;
        if (MG_State::EGLState::EGLContext::IsDmaBufFourccYuv(request.Fourcc)) {
            // YUV: both planes in one buffer (what video decoders and this server's allocator hand
            // out), sampled through GL_OES_EGL_image_external. Planes in two buffers are refused.
            if (!SharedImageYuvAvailable() || !SameDmaBuf(request.Fd, request.Plane1Fd)) {
                MGLOG_I_ONCE("eglCreateImage: a %dx%d YUV dma-buf cannot be imported (%s); refused (EGL_BAD_MATCH)",
                             request.Width, request.Height,
                             SharedImageYuvAvailable() ? "its planes are in two buffers"
                                                       : "the server has no YUV images");
                state->SetError(EGL_BAD_MATCH);
                return EGL_NO_IMAGE;
            }
            MG_Backend::SharedImageImportLayout layout;
            layout.PlaneCount = 2;
            layout.Offset[0] = static_cast<Uint32>(request.Offset);
            layout.Offset[1] = static_cast<Uint32>(request.Plane1Offset);
            layout.Pitch[0] = static_cast<Uint32>(request.Pitch);
            layout.Pitch[1] = static_cast<Uint32>(request.Plane1Pitch);
            layout.ColorSpace = request.ColorSpace;
            layout.Range = request.Range;
            layout.SitingX = request.SitingX;
            layout.SitingY = request.SitingY;
            layout.HasModifier = request.HasModifier;
            layout.Modifier = request.Modifier;
            imported =
                client != nullptr && client->ImportSharedImagePlanes(request.Fd, static_cast<Uint32>(request.Width),
                                                                     static_cast<Uint32>(request.Height),
                                                                     request.Fourcc, layout, &sharedImageId);
        } else {
            imported = client != nullptr &&
                       client->ImportSharedImage(request.Fd, static_cast<Uint32>(request.Width),
                                                 static_cast<Uint32>(request.Height), request.Fourcc, &sharedImageId);
        }
        if (!imported || sharedImageId == 0) {
            MGLOG_I_ONCE("eglCreateImage: a %dx%d dma-buf is not one of the server's shared images; refused "
                         "(EGL_BAD_MATCH)",
                         request.Width, request.Height);
            state->SetError(EGL_BAD_MATCH);
            return EGL_NO_IMAGE;
        }
        const Uint64 wireEpoch = 0;
        const EGLImage image = state->CreateSharedImage(dpy, {.Id = sharedImageId,
                                                              .Width = request.Width,
                                                              .Height = request.Height,
                                                              .Fourcc = request.Fourcc,
                                                              .WireEpoch = wireEpoch});
        if (image == EGL_NO_IMAGE) (void)client->ReleaseSharedImage(sharedImageId);
        return image;
    }

    EGLBoolean DestroyImage(EGLDisplay dpy, EGLImage image) {
        auto* state = GetState();
        if (!state) {
            return EGL_FALSE;
        }
        // The session the image's reference was taken on: a reference of a session that has ended
        // died with it, and the same image imported again on the fresh session has the same id - a
        // release of the old one sent there would drop the new one's reference.
        MG_State::EGLState::EGLContext::SharedImageInfo shared;
        const Bool sharedImage = state->GetSharedImage(image, &shared);
        Uint64 sharedImageId = 0;
        if (!state->DestroyImage(dpy, image, &sharedImageId)) {
            return EGL_FALSE;
        }
        (void)sharedImage;
        // A texture the image was bound to keeps its own reference on the server (EGLImage
        // siblings outlive the image), so only this handle's goes.
        if (sharedImageId != 0) {
            if (auto* client = MG_Backend::ClientHooksOf(MG_Backend::pActiveBackendObject.get())) {
                (void)client->ReleaseSharedImage(sharedImageId);
            }
        }
        return EGL_TRUE;
    }

    EGLBoolean QueryDmaBufFormats(EGLDisplay dpy, EGLint max_formats, EGLint* formats, EGLint* num_formats) {
        auto* state = GetState();
        if (!state) {
            return EGL_FALSE;
        }
        return state->QueryDmaBufFormats(dpy, SharedImagesAvailable(), SharedImageYuvAvailable(), max_formats, formats,
                                         num_formats)
                   ? EGL_TRUE
                   : EGL_FALSE;
    }

    EGLBoolean QueryDmaBufModifiers(EGLDisplay dpy, EGLint format, EGLint max_modifiers, EGLuint64KHR* modifiers,
                                    EGLBoolean* external_only, EGLint* num_modifiers) {
        static_assert(sizeof(EGLuint64KHR) == sizeof(Uint64));
        auto* state = GetState();
        if (!state) {
            return EGL_FALSE;
        }
        return state->QueryDmaBufModifiers(dpy, SharedImagesAvailable(), SharedImageYuvAvailable(), format,
                                           max_modifiers, reinterpret_cast<Uint64*>(modifiers), external_only,
                                           num_modifiers)
                   ? EGL_TRUE
                   : EGL_FALSE;
    }

    EGLDisplay GetPlatformDisplay(EGLenum platform, void* native_display, const EGLAttrib* attrib_list) {
        (void)attrib_list;

        // As GetDisplay.
        constexpr EGLenum kPlatformGbm = 0x31D7;
#if MOBILEGL_WAYLAND_WINDOWS
        // A "GBM" display whose native display is a wl_display is a Wayland one: Chromium's
        // Wayland GL layer names the GBM platform for every display it asks for, including the
        // one on its own Wayland connection whose windows are wl_egl_windows.
        if (platform == kPlatformGbm && native_display != nullptr &&
            Wayland::IsWaylandDisplay(reinterpret_cast<Uint64>(native_display), EGL_NONE)) {
            platform = Wayland::kPlatformWayland;
        }
#endif
#if defined(__linux__) && !defined(__ANDROID__)
        // A GBM device some other backend created (the system's own driver's) is not one this
        // implementation can draw for: its buffers come from that driver, never from the server.
        // Declined before anything is brought up, so a loader with more than one EGL vendor hands
        // the device to the one it belongs to. Only a device whose backend names itself is asked
        // about; one from a loader too old to say is served as before.
        if (platform == kPlatformGbm && native_display != nullptr) {
            using BackendNameFn = const char* (*)(void*);
            static const auto backendName =
                reinterpret_cast<BackendNameFn>(dlsym(RTLD_DEFAULT, "gbm_device_get_backend_name"));
            const char* name = backendName != nullptr ? backendName(native_display) : nullptr;
            if (name != nullptr && std::strcmp(name, "mobilegl") != 0) {
                return EGL_NO_DISPLAY;
            }
        }
#endif
        if (!MobileGL::ImplementationAvailable()) {
            return EGL_NO_DISPLAY;
        }
        auto* state = GetStateEnsureInitialized();
        if (!state) {
            return EGL_NO_DISPLAY;
        }
        return state->GetPlatformDisplay(platform, native_display);
    }

    EGLSurface CreatePlatformWindowSurface(EGLDisplay dpy, EGLConfig config, void* native_window,
                                           const EGLAttrib* attrib_list) {
        const std::lock_guard<std::recursive_mutex> operationLock(EGLOperationMutex());
        auto* state = GetState();
        if (!state) {
            return EGL_NO_SURFACE;
        }
#if MOBILEGL_WAYLAND_WINDOWS
        if (RefuseGbmWindow(state, dpy)) return EGL_NO_SURFACE;
        {
            EGLSurface waylandSurface = EGL_NO_SURFACE;
            if (CreateWaylandWindowSurface(state, dpy, config, native_window, /*platformWindow=*/true,
                                           &waylandSurface)) {
                return waylandSurface;
            }
        }
#endif
        if (native_window == nullptr) {
            state->SetError(EGL_BAD_NATIVE_WINDOW);
            return EGL_NO_SURFACE;
        }
        if (!state->IsDisplayInitialized(dpy)) {
            state->SetError(EGL_NOT_INITIALIZED);
            return EGL_NO_SURFACE;
        }
        if (!state->ValidateConfigOnDisplay(dpy, config)) {
            state->SetError(EGL_BAD_CONFIG);
            return EGL_NO_SURFACE;
        }

        const MG_Backend::WindowHandle windowHandle = {
            .Backend = DetectWindowBackend(),
            .Handle = native_window,
            .Width = static_cast<Uint32>(std::max<EGLint>(GetAttribValueAttrib(attrib_list, EGL_WIDTH, 0), 0)),
            .Height = static_cast<Uint32>(std::max<EGLint>(GetAttribValueAttrib(attrib_list, EGL_HEIGHT, 0), 0)),
        };

        EGLSurface surface = state->CreatePlatformWindowSurface(dpy, config, native_window, attrib_list);
        if (surface == EGL_NO_SURFACE) {
            return EGL_NO_SURFACE;
        }

        auto* backendObject = GetBackendObject(state);
        if (!backendObject) {
            MGLOG_E_ONCE("activeBackendObject not initialized!");
            state->DestroySurface(dpy, surface);
            return EGL_NO_SURFACE;
        }
        if (!backendObject->CreateEGLWindowSurfaceOnDisplay(dpy, surface, windowHandle)) {
            state->DestroySurface(dpy, surface);
            state->SetError(EGL_BAD_NATIVE_WINDOW);
            return EGL_NO_SURFACE;
        }

        return surface;
    }

    EGLBoolean ResizePlatformWindowSurface(EGLDisplay dpy, EGLSurface surface, EGLint width, EGLint height) {
        const std::lock_guard<std::recursive_mutex> operationLock(EGLOperationMutex());
        auto* state = GetState();
        if (!state) {
            return EGL_FALSE;
        }
        if (!state->ValidateSurfaceOnDisplay(dpy, surface)) {
            state->SetError(state->ValidateSurface(surface) ? EGL_BAD_MATCH : EGL_BAD_SURFACE);
            return EGL_FALSE;
        }
        auto* backendObject = GetBackendObject(state);
        if (!backendObject) {
            MGLOG_E_ONCE("activeBackendObject not initialized!");
            return EGL_FALSE;
        }
        width = std::max<EGLint>(width, 1);
        height = std::max<EGLint>(height, 1);
        if (!backendObject->ResizeEGLWindowSurface(surface, static_cast<Uint32>(width), static_cast<Uint32>(height))) {
            state->SetError(EGL_BAD_NATIVE_WINDOW);
            return EGL_FALSE;
        }
        // A replacement drawable may be rejected while another thread owns it.
        // Report the new extent only after the backend accepts it.
        return state->ResizeSurface(dpy, surface, width, height) ? EGL_TRUE : EGL_FALSE;
    }

    EGLSurface CreatePlatformPixmapSurface(EGLDisplay dpy, EGLConfig config, void* native_pixmap,
                                           const EGLAttrib* attrib_list) {
        auto* state = GetState();
        if (!state) {
            return EGL_NO_SURFACE;
        }
        return state->CreatePlatformPixmapSurface(dpy, config, native_pixmap, attrib_list);
    }

    EGLBoolean WaitSync(EGLDisplay dpy, EGLSync sync, EGLint flags) {
        SharedPtr<MG_State::EGLState::Fence> fence;
        {
            const std::lock_guard lock(EGLOperationMutex());
            auto* state = GetState();
            if (!state) return EGL_FALSE;
            if (state->GetCurrentDisplay() != dpy || state->GetCurrentContext() == EGL_NO_CONTEXT) {
                state->SetError(EGL_BAD_MATCH);
                return EGL_FALSE;
            }
            fence = state->AcquireFence(dpy, sync);
        }
        return EGLStateContext::ServerWaitFence(fence, flags) ? EGL_TRUE : EGL_FALSE;
    }

    __eglMustCastToProperFunctionPointerType GetProcAddress(const char* name) {
        if (!name) {
            return nullptr;
        }
        // The answer is a static table; the bring-up is only the lazy-initialization contract, and
        // it is skipped when there is no server to bring up against (see GetStateEnsureInitialized).
        if (MobileGL::ImplementationAvailable()) {
            MobileGL::EnsureInitialized();
        }

        MGLOG_D("eglGetProcAddress(%s)", name);
        void* proc = MG_Impl::GetProcAddress(name);
        if (!proc) {
            MGLOG_D("Failed to get function: %s", name);
            return nullptr;
        }
        return (__eglMustCastToProperFunctionPointerType)proc;
    }
} // namespace MobileGL::MG_Impl::EGLImpl
