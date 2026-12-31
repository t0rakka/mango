/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <string>
#include <string_view>
#include <vector>
#include <memory>
#include <atomic>
#include <mango/window/pointer.hpp>
#include <mango/math/math.hpp>
#include <mango/filesystem/filesystem.hpp>

namespace mango
{

    // -----------------------------------------------------------------------
    // WindowSystem
    // -----------------------------------------------------------------------

    // The window system is chosen at runtime. On Windows and macOS there is
    // exactly one valid backend, so the value is coerced to it. On Linux the
    // Xlib, Xcb and Wayland backends all coexist in the binary and the value
    // selects which one is instantiated.
    enum class WindowSystem
    {
        Default,   // resolve to the platform's native/default backend
        Win32,
        Cocoa,
        Xlib,
        Xcb,
        Wayland,
    };

    std::string_view getString(WindowSystem ws);

    // The per-window-system implementation (OS window + event loop + native
    // surface creation). Opaque to the public API: native types (HWND, xcb,
    // wl_display, Display, CAMetalLayer) never leak into this header. Defined
    // internally per backend; see source/mango/window/window_backend.hpp.
    struct WindowBackend;

    // Current output for this window. Unknown leaves the presentation policy
    // to the graphics API. Headroom is relative to SDR white, zero if unknown.
    enum class DisplayRange { Unknown, SDR, HDR };

    struct DisplayInfo
    {
        DisplayRange range = DisplayRange::Unknown;
        float currentHeadroom = 0;
        float maximumHeadroom = 0;
    };

    enum Keycode
    {
        KEYCODE_NONE,
        KEYCODE_ESC,
        KEYCODE_0,
        KEYCODE_1,
        KEYCODE_2,
        KEYCODE_3,
        KEYCODE_4,
        KEYCODE_5,
        KEYCODE_6,
        KEYCODE_7,
        KEYCODE_8,
        KEYCODE_9,
        KEYCODE_A,
        KEYCODE_B,
        KEYCODE_C,
        KEYCODE_D,
        KEYCODE_E,
        KEYCODE_F,
        KEYCODE_G,
        KEYCODE_H,
        KEYCODE_I,
        KEYCODE_J,
        KEYCODE_K,
        KEYCODE_L,
        KEYCODE_M,
        KEYCODE_N,
        KEYCODE_O,
        KEYCODE_P,
        KEYCODE_Q,
        KEYCODE_R,
        KEYCODE_S,
        KEYCODE_T,
        KEYCODE_U,
        KEYCODE_V,
        KEYCODE_W,
        KEYCODE_X,
        KEYCODE_Y,
        KEYCODE_Z,
        KEYCODE_F1,
        KEYCODE_F2,
        KEYCODE_F3,
        KEYCODE_F4,
        KEYCODE_F5,
        KEYCODE_F6,
        KEYCODE_F7,
        KEYCODE_F8,
        KEYCODE_F9,
        KEYCODE_F10,
        KEYCODE_F11,
        KEYCODE_F12,
        KEYCODE_BACKSPACE,
        KEYCODE_TAB,
        KEYCODE_RETURN,
        KEYCODE_LEFT_ALT,
        KEYCODE_RIGHT_ALT,
        KEYCODE_SPACE,
        KEYCODE_CAPS_LOCK,
        KEYCODE_PAGE_UP,
        KEYCODE_PAGE_DOWN,
        KEYCODE_INSERT,
        KEYCODE_DELETE,
        KEYCODE_HOME,
        KEYCODE_END,
        KEYCODE_LEFT,
        KEYCODE_RIGHT,
        KEYCODE_UP,
        KEYCODE_DOWN,
        KEYCODE_PRINT_SCREEN,
        KEYCODE_SCROLL_LOCK,
        KEYCODE_NUMPAD0,
        KEYCODE_NUMPAD1,
        KEYCODE_NUMPAD2,
        KEYCODE_NUMPAD3,
        KEYCODE_NUMPAD4,
        KEYCODE_NUMPAD5,
        KEYCODE_NUMPAD6,
        KEYCODE_NUMPAD7,
        KEYCODE_NUMPAD8,
        KEYCODE_NUMPAD9,
        KEYCODE_NUMLOCK,
        KEYCODE_DIVIDE,
        KEYCODE_MULTIPLY,
        KEYCODE_SUBTRACT,
        KEYCODE_ADDITION,
        KEYCODE_ENTER,
        KEYCODE_DECIMAL,
        KEYCODE_SHIFT,
        KEYCODE_LEFT_SHIFT,
        KEYCODE_RIGHT_SHIFT,
        KEYCODE_CONTROL,
        KEYCODE_LEFT_CONTROL,
        KEYCODE_RIGHT_CONTROL,
        KEYCODE_SLASH,
    };

    enum
    {
        KEYMASK_CONTROL = 0x0001,
        KEYMASK_SHIFT   = 0x0002,
        KEYMASK_SUPER   = 0x0004,
        KEYMASK_MENU    = 0x0008
    };

    enum MouseButton
    {
        MOUSEBUTTON_LEFT,
        MOUSEBUTTON_RIGHT,
        MOUSEBUTTON_MIDDLE,
        MOUSEBUTTON_X1,
        MOUSEBUTTON_X2,
        MOUSEBUTTON_WHEEL
    };

    // -----------------------------------------------------------------------
    // Event loop
    // -----------------------------------------------------------------------

    enum class FrameMode
    {
        OnDemand,   // onFrame only after invalidate()
        Continuous, // paced repeat for animations
    };

    enum class FrameTrigger
    {
        Invalidate,  // a redraw was requested via invalidate() (resize / expose / first frame)
        Timed,       // a requestFrameAt() / requestFrameIn() deadline elapsed
        Continuous,  // a paced repeat in FrameMode::Continuous
    };

    struct FrameInfo
    {
        // Seconds since the previous onFrame (0 on the first frame after EventLoop::run()).
        double dt = 0.0;

        // Seconds since EventLoop::run() started (monotonic, for animation phase).
        double time = 0.0;

        // Monotonic timestamp when this frame was scheduled (microseconds).
        u64 time_us = 0;

        // Why this frame was dispatched. Time-driven work (advancing an animation)
        // should key off FrameTrigger::Timed; FrameTrigger::Invalidate means "repaint
        // the current content" and must not advance the clock.
        FrameTrigger trigger = FrameTrigger::Invalidate;
    };

    struct EventLoopConfig
    {
        FrameMode mode = FrameMode::Continuous;

        // Maximum onFrame invocations per second (0 = no CPU-side cap).
        double maxFrameRate = 0.0;

        // Do not schedule another onFrame until the current frame is complete.
        // Sync rendering: completion is automatic when onFrame() returns (unless
        // holdFrame() was called during onFrame).
        // Async rendering: call holdFrame() from onFrame, then frameComplete()
        // when present/GPU finishes (idempotent; wakes the event loop).
        // Sync rendering clears in-flight on the loop thread without a wake.
        bool waitForFrame = true;

        // Event poll sleep when idle (milliseconds).
        u32 pollTimeoutMs = 1;

        // Keep maxFrameRate matched to the window display refresh rate.
        bool trackDisplayRefreshRate = true;

        // CPU cap = getDisplayRefreshRate() * headroom when tracking is enabled.
        // Keep near 1.0: on X11/GLX under a compositor, swapInterval often does not
        // block, so headroom > 1 schedules faster than the display and judders.
        // Wayland's compositor paces presents regardless.
        double displayRefreshHeadroom = 1.0;

        // Native close (X button): quit the event loop after onClose(). When false,
        // the window is hidden and the loop keeps running (tool / secondary windows).
        bool quitOnClose = true;
    };

    struct EventLoopState
    {
        EventLoopConfig config;

        bool running = false;
        bool needs_redraw = false;
        std::atomic<bool> frame_in_flight { false };
        // When true, dispatchFrame() will not auto-clear frame_in_flight after onFrame();
        // the client must call Window::frameComplete() (async GPU/present).
        std::atomic<bool> frame_held { false };

        u64 last_frame_time_us = 0;
        u64 loop_start_time_us = 0;
        double last_dt = 0.0;

        // One-shot timed wake (0 = none). When set, a frame is scheduled once the
        // monotonic clock reaches this deadline, in either FrameMode. Consumed on
        // dispatch; the client re-arms it (e.g. from onFrame) to keep an animation going.
        u64 next_frame_deadline_us = 0;

        // Sentinel for computeWaitTimeoutMs(): nothing is pending, so the platform
        // loop may block until an OS event arrives (subject to a platform safety cap).
        static constexpr u32 WAIT_INFINITE = 0xffffffffu;

        // Resets runtime state for a new EventLoop::run() session. Preserves config.
        void reset();
        void invalidate();
        bool shouldScheduleFrame(u64 now_us) const;
        bool consumeInvalidated();
        double computeDt(u64 now_us);

        // Maximum time (ms) the platform loop may block before the next
        // dispatchFrame() opportunity. 0 = a frame is already due (don't block);
        // WAIT_INFINITE = idle, block until an event. Lets the loop sleep on the OS
        // event queue instead of busy-polling, so an idle window costs ~0% CPU.
        u32 computeWaitTimeoutMs(u64 now_us) const;
    };

    class EventLoop;

    // -----------------------------------------------------------------------
    // Window
    // -----------------------------------------------------------------------

    class Window : public NonCopyable, public PointerInput
    {
        friend class EventLoop;
        bool captureMouse(bool enable) override;
        void beginPointerLock() override;
        void endPointerLock() override;

    protected:
        std::unique_ptr<WindowBackend> m_backend;
        EventLoopState m_event_loop;
        EventLoop* m_event_loop_runner = nullptr;

        // Construct the backend for the active window system (see getWindowSystem).
        // Concrete window types (OpenGLWindow, VulkanWindow) call this from their
        // constructors.
        void createBackend(int width, int height, u32 flags, const char* title);

    public:
        enum : u32
        {
            DISABLE_RESIZE  = 0x00000001,
            API_OPENGL      = 0x00010000,
            API_EGL         = 0x00020000,
            API_VULKAN      = 0x00040000,
        };

        // Desktop client size in layout units. Pass 0, 0 to use half the display
        // width and height. Fullscreen restores the last windowed size on exit.
        Window(int width, int height, u32 flags = 0);
        virtual ~Window();

        // Window system selection is process-global: a single backend is active
        // for the lifetime of the process (Xlib / Xcb / Wayland on Linux; the sole
        // platform backend on Windows / macOS). setWindowSystem() is the override
        // hook; it must be called before the system is first queried (i.e. before
        // creating any Window or calling vulkan::requiredSurfaceExtensions()), and
        // warns and is ignored if called too late. getWindowSystem() resolves the
        // value lazily on first use (honoring the MANGO_WINDOW_SYSTEM environment
        // variable and auto-detecting the running session) and logs the choice.
        // Both are thread-safe; the value is resolved exactly once.
        static void setWindowSystem(WindowSystem ws = WindowSystem::Default);
        static WindowSystem getWindowSystem();

        static int getScreenCount();
        static math::int32x2 getScreenSize(int screen = 0);

        // Internal: the active backend. Used by the graphics layers (OpenGL/Vulkan)
        // and the platform event loop; not part of the stable public surface.
        WindowBackend* backend() const { return m_backend.get(); }
        EventLoopState& eventLoop() { return m_event_loop; }

        void setWindowPosition(int x, int y);
        void setWindowSize(int width, int height);
        void setTitle(const std::string& title);
        // OpenGL and Vulkan windows show automatically at event-loop startup
        // unless the application explicitly sets visibility first.
        void setVisible(bool enable);

        // Drawable size in backing pixels (swapchain / GL viewport extent).
        // On macOS Retina this is 2x getClientSize(); elsewhere usually the same.
        virtual math::int32x2 getWindowSize() const;

        // Layout size in window coordinates (points on macOS; client pixels elsewhere).
        // Author UI margins and control sizes in this space, then multiply by getContentScale()
        // when passing positions or pixel heights to the GPU.
        virtual math::int32x2 getClientSize() const;

        // Ratio of drawable pixels to layout units (1.0 = "100%" UI scale, 2.0 = typical Retina).
        // Not physical monitor DPI — this is the OS content scale for matching visual size across displays.
        virtual float getContentScale() const;

        // Per-window client area only. Visible by default. Hiding the pointer
        // does not capture it or change mouse input. A lock temporarily
        // overrides the preference, and the getter reports effective visibility.
        void setCursorVisible(bool visible);
        bool isCursorVisible() const;
        bool supportsPointerLock() const override;

        virtual math::int32x2 getCursorPosition() const;

        virtual double getDisplayRefreshRate() const;
        DisplayInfo getDisplayInfo() const;

        virtual void toggleFullscreen();
        virtual bool isFullscreen() const;

        bool isKeyPressed(Keycode code) const;

        // Request exit from the active EventLoop::run(). No-op when no loop is running.
        void requestQuit();

        // Native close button / protocol. Calls onClose(); quits the event loop when
        // EventLoopConfig::quitOnClose is set. Otherwise the window is hidden so the
        // app can destroy it from onClose without quitting the process.
        void handleCloseRequest();

        bool isRunning() const;
        void invalidate();
        void requestFrameAt(u64 time_us);  // schedule one frame at an absolute monotonic time (microseconds)
        void requestFrameIn(double seconds); // schedule one frame after a delay from now
        void dispatchFrame();
        // Opt into async completion from inside onFrame(): keep frame_in_flight set
        // until frameComplete() (e.g. after GPU present). No-op when waitForFrame is false.
        void holdFrame();
        void frameComplete();

        void syncDisplayRefreshRate();

        const EventLoopConfig& getEventLoopConfig() const;
        void setEventLoopConfig(const EventLoopConfig& config);
        void setFrameMode(FrameMode mode);
        void setMaxFrameRate(double frameRate);

        virtual void onFrame(const FrameInfo& info);
        virtual void onEventLoopStarting();
        virtual void onResize(int width, int height);
        virtual void onMinimize();
        virtual void onMaximize();
        virtual void onKeyPress(Keycode code, u32 mask);
        virtual void onKeyRelease(Keycode code);
        virtual void onMouseMove(int x, int y);
        virtual void onMouseClick(int x, int y, MouseButton button, int count);
        virtual void onDropFiles(const filesystem::FileIndex& index);
        virtual void onClose();
        virtual void onShow();
        virtual void onHide();
    };

} // namespace mango
