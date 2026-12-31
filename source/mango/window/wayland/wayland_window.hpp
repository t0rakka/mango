/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <mango/window/window.hpp>
#include "../window_backend.hpp"
#include "../window_peers.hpp"
#include "../linux_event_wake.hpp"

#include <mango/math/math.hpp>

#include <string>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

struct wl_cursor_theme;
struct zwp_pointer_constraints_v1;
struct zwp_locked_pointer_v1;
struct zwp_relative_pointer_manager_v1;
struct zwp_relative_pointer_v1;
struct xdg_wm_base;
struct xdg_surface;
struct xdg_toplevel;
struct zxdg_decoration_manager_v1;
struct zxdg_toplevel_decoration_v1;
struct libdecor;
struct libdecor_frame;

namespace mango
{

    struct WaylandBackend : WindowBackend
    {
        struct wl_display* display = nullptr;
        struct wl_surface* surface = nullptr;

        struct wl_registry* registry = nullptr;
        struct wl_compositor* compositor = nullptr;
        struct xdg_wm_base* xdg_wm_base = nullptr;
        struct xdg_surface* xdg_surface = nullptr;
        struct xdg_toplevel* xdg_toplevel = nullptr;
        struct zxdg_decoration_manager_v1* decoration_manager = nullptr;
        struct zxdg_toplevel_decoration_v1* toplevel_decoration = nullptr;

        // Always present so WaylandBackend layout matches across TUs. mango-opengl
        // includes this header and reads size[] after these fields; gating them on
        // MANGO_HAS_LIBDECOR caused EGL to see garbage window dimensions (0x300c).
        struct libdecor* libdecor_context = nullptr;
        struct libdecor_frame* libdecor_frame = nullptr;

        struct wl_seat* seat = nullptr;
        struct wl_shm* shm = nullptr;
        struct wl_surface* cursor_surface = nullptr;
        struct wl_cursor_theme* cursor_theme = nullptr;
        int cursor_scale = 0;
        uint32_t pointer_enter_serial = 0;
        struct wl_pointer* pointer = nullptr;
        struct wl_keyboard* keyboard = nullptr;
        struct wl_data_device_manager* data_device_manager = nullptr;
        struct wl_data_device* data_device = nullptr;
        struct wl_data_offer* dnd_offer = nullptr;

        struct xkb_context* xkb_context = nullptr;
        struct xkb_keymap* xkb_keymap = nullptr;
        struct xkb_state* xkb_state = nullptr;

        bool keyboard_focused = false;
        bool key_pressed[256] = {};

        zwp_pointer_constraints_v1* constraints = nullptr;
        zwp_locked_pointer_v1* lock = nullptr;
        zwp_relative_pointer_manager_v1* relative_manager = nullptr;
        zwp_relative_pointer_v1* relative = nullptr;
        unsigned buttons_down = 0;
        bool pointer_focused = false;
        bool dnd_pending_uri_list = false;
        bool dnd_has_uri_list = false;
        uint32_t dnd_serial = 0;
        std::string dnd_pending_mime;
        std::string dnd_mime;

        bool is_looping = false;
        bool configured = false;
        bool needs_redraw = false;
        bool pending_resize = false;
        bool maximized = false;
        bool tiled = false;
        bool activated = false;
        int32_t size[2] = { 0, 0 };
        int32_t cursor[2] = { 0, 0 };
        uint32_t mouse_time[6] = {};
        bool fullscreen = false;
        // The requested state can change before the compositor acknowledges it.
        bool configured_fullscreen = false;
        math::int32x2 windowed_size { 0, 0 };
        void configureSize(int width, int height);
        bool server_decorations = false;
        int32_t buffer_scale = 1;
        LinuxEventWake event_wake;

        WaylandBackend(int width, int height, u32 flags);
        ~WaylandBackend() override;

        void setWindowPosition(int x, int y) override;
        void setWindowSize(int width, int height) override;
        void setTitle(const std::string& title) override;
        void updateCursor() override;
        bool captureMouse(bool enable) override;
        bool supportsPointerLock() const override;
        void beginPointerLock() override;
        void endPointerLock() override;
        void setVisible(bool enable) override;
        math::int32x2 getWindowSize() const override;
        math::int32x2 getClientSize() const override;
        float getContentScale() const override;
        math::int32x2 getCursorPosition() const override;
        double getDisplayRefreshRate() const override;
        void toggleFullscreen() override;
        bool isFullscreen() const override;
        bool isKeyPressed(Keycode code) const override;
        void runEventLoop() override;
        void wakeEventLoop() override;
        void drainPendingEvents() override;
        int eventFileDescriptor() const override;
        int wakeFileDescriptor() const override;
        void beforePresent() override;

        void* nativeDisplay() override { return display; }
        void* nativeSurface() override { return surface; }

        bool createWaylandWindow(int width, int height, const char* title);
        void syncSurfaceScale();
        void syncOpaqueRegion();
        void syncGraphicsSurfaceFromResize();
        void requestRefresh();
        void processEvents();
        void dispatchPendingResize();
    };

} // namespace mango
