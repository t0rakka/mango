/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <mango/window/window.hpp>

namespace mango
{

    // -----------------------------------------------------------------------
    // GraphicsSurfaceHooks
    // -----------------------------------------------------------------------

    // Optional hooks installed by OpenGL (EGL) while a graphics context is active.
    // Window backends call syncGraphicsSurface() on resize without depending on EGL.
    struct GraphicsSurfaceHooks
    {
        void* cookie = nullptr;
        void (*destroy)(void* cookie) = nullptr;
        void (*sync)(void* cookie) = nullptr;
        void (*present)(void* cookie) = nullptr;
    };

    // -----------------------------------------------------------------------
    // WindowBackend
    // -----------------------------------------------------------------------

    struct WindowBackend
    {
        Window* owner = nullptr;
        bool cursor_visible = true;
        bool showCursor() const { return cursor_visible && !owner->isPointerLocked(); }
        virtual bool captureMouse(bool) { return false; }
        virtual bool supportsPointerLock() const { return false; }
        virtual void beginPointerLock() { unlockPointer(PointerLockReason::Unsupported); }
        virtual void endPointerLock() {}
        void pointerLocked() { owner->pointerLocked(); }
        void unlockPointer(PointerLockReason reason) { owner->unlockPointer(reason); }
        void pointerFocus(bool focused) { owner->pointerFocus(focused); }
        void captureLost() { owner->captureLost(); }
        void keyPress(Keycode key, u32 mask)
        {
            if (key == KEYCODE_ESC && owner->isPointerLocked())
                unlockPointer(PointerLockReason::Escaped);
            else
                owner->onKeyPress(key, mask);
        }

        bool busy = false;

        enum class Visibility { Automatic, Hidden, Visible };
        Visibility visibility = Visibility::Automatic;

        // Only graphics windows opt into automatic display at loop startup.
        void showOnStartup()
        {
            if (visibility == Visibility::Automatic)
            {
                owner->setVisible(true);
            }
        }

        GraphicsSurfaceHooks graphics_hooks;

        WindowBackend() = default;
        virtual ~WindowBackend();

        virtual void setWindowPosition(int x, int y) = 0;
        virtual void setWindowSize(int width, int height) = 0;
        virtual void setTitle(const std::string& title) = 0;
        virtual void updateCursor() = 0;
        virtual void setVisible(bool enable) = 0;

        virtual math::int32x2 getWindowSize() const = 0;
        // Client area in layout units (see getContentScale()).
        virtual math::int32x2 getClientSize() const = 0;
        // Drawable pixels per layout unit (1.0 = standard, 2.0 = Retina). Override per backend.
        virtual float getContentScale() const;
        virtual math::int32x2 getCursorPosition() const = 0;
        virtual double getDisplayRefreshRate() const = 0;
        virtual DisplayInfo getDisplayInfo() const { return {}; }

        virtual void toggleFullscreen() = 0;
        virtual bool isFullscreen() const = 0;

        virtual bool isKeyPressed(Keycode code) const = 0;

        virtual void runEventLoop() = 0;
        virtual void wakeEventLoop() = 0;

        // Non-blocking: drain this backend's native connection into owner callbacks.
        // The event-loop owner calls this on peer backends each iteration so secondary
        // windows (separate Display / wl_display / etc.) still receive input and close.
        virtual void drainPendingEvents() {}

        // Native fd to include in the loop owner's poll set (-1 if none / N/A).
        virtual int eventFileDescriptor() const { return -1; }

        // Optional self-pipe / eventfd for cross-thread wake (-1 if none).
        virtual int wakeFileDescriptor() const { return -1; }

        void syncGraphicsSurface();
        void presentGraphicsSurface();
        void clearGraphicsHooks();

        // Called immediately before the graphics API presents a frame (EGL swap,
        // Vulkan vkQueuePresentKHR). Wayland uses this to refresh wl_surface state.
        virtual void beforePresent() {}

        // Graphics-neutral native handles for EGL bridge code in mango-opengl.
        virtual void* nativeDisplay() { return nullptr; }
        virtual void* nativeSurface() { return nullptr; }
        virtual void* createNativeWindowForGraphics(int width, int height, u32 flags);
    };

    WindowSystem resolveWindowSystem(WindowSystem ws);
    std::unique_ptr<WindowBackend> createWindowBackend(WindowSystem ws, Window* window,
        int width, int height, u32 flags, const char* title);

    // Backend-specific screen queries. Window::getScreen*() dispatches to these
    // based on the active WindowSystem so callers never open the wrong display
    // server (e.g. Xlib while running on Wayland).
#if defined(MANGO_HAS_XLIB_WINDOW)
    int queryXlibScreenCount();
    math::int32x2 queryXlibScreenSize(int index);
#endif
#if defined(MANGO_HAS_XCB_WINDOW)
    int queryXcbScreenCount();
    math::int32x2 queryXcbScreenSize(int index);
#endif
#if defined(MANGO_HAS_WAYLAND_WINDOW)
    int queryWaylandScreenCount();
    math::int32x2 queryWaylandScreenSize(int index);
#endif

} // namespace mango
