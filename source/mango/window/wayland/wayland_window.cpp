/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/core/configure.hpp>
#include <mango/core/exception.hpp>
#include <mango/core/print.hpp>
#include <mango/core/string.hpp>
#include <mango/core/timer.hpp>

#include <cerrno>
#include <unistd.h>
#include <poll.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <cstring>
#include <cstdint>
#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "wayland_window.hpp"
#include "../window_peers.hpp"
#include <mango/window/event_loop.hpp>
#include <cstdlib>
#include <wayland-cursor.h>
#include <wayland-client-protocol.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include "xdg-shell-client-protocol.h"
#include "pointer-constraints-client-protocol.h"
#include "relative-pointer-client-protocol.h"
#include "xdg-decoration-client-protocol.h"

#if defined(MANGO_HAS_LIBDECOR)
#include <libdecor.h>
#endif

namespace
{
    using namespace mango;

#define TR(a, b) case a: code = b; break

    Keycode translateKeysym(xkb_keysym_t symbol)
    {
        Keycode code;

        switch (symbol)
        {
            TR(XKB_KEY_Escape,         KEYCODE_ESC);
            TR(XKB_KEY_0,              KEYCODE_0);
            TR(XKB_KEY_1,              KEYCODE_1);
            TR(XKB_KEY_2,              KEYCODE_2);
            TR(XKB_KEY_3,              KEYCODE_3);
            TR(XKB_KEY_4,              KEYCODE_4);
            TR(XKB_KEY_5,              KEYCODE_5);
            TR(XKB_KEY_6,              KEYCODE_6);
            TR(XKB_KEY_7,              KEYCODE_7);
            TR(XKB_KEY_8,              KEYCODE_8);
            TR(XKB_KEY_9,              KEYCODE_9);
            TR(XKB_KEY_a,              KEYCODE_A);
            TR(XKB_KEY_b,              KEYCODE_B);
            TR(XKB_KEY_c,              KEYCODE_C);
            TR(XKB_KEY_d,              KEYCODE_D);
            TR(XKB_KEY_e,              KEYCODE_E);
            TR(XKB_KEY_f,              KEYCODE_F);
            TR(XKB_KEY_g,              KEYCODE_G);
            TR(XKB_KEY_h,              KEYCODE_H);
            TR(XKB_KEY_i,              KEYCODE_I);
            TR(XKB_KEY_j,              KEYCODE_J);
            TR(XKB_KEY_k,              KEYCODE_K);
            TR(XKB_KEY_l,              KEYCODE_L);
            TR(XKB_KEY_m,              KEYCODE_M);
            TR(XKB_KEY_n,              KEYCODE_N);
            TR(XKB_KEY_o,              KEYCODE_O);
            TR(XKB_KEY_p,              KEYCODE_P);
            TR(XKB_KEY_q,              KEYCODE_Q);
            TR(XKB_KEY_r,              KEYCODE_R);
            TR(XKB_KEY_s,              KEYCODE_S);
            TR(XKB_KEY_t,              KEYCODE_T);
            TR(XKB_KEY_u,              KEYCODE_U);
            TR(XKB_KEY_v,              KEYCODE_V);
            TR(XKB_KEY_w,              KEYCODE_W);
            TR(XKB_KEY_x,              KEYCODE_X);
            TR(XKB_KEY_y,              KEYCODE_Y);
            TR(XKB_KEY_z,              KEYCODE_Z);
            // Shifted Latin letters (fallback if a caller still passes level>0 syms)
            TR(XKB_KEY_A,              KEYCODE_A);
            TR(XKB_KEY_B,              KEYCODE_B);
            TR(XKB_KEY_C,              KEYCODE_C);
            TR(XKB_KEY_D,              KEYCODE_D);
            TR(XKB_KEY_E,              KEYCODE_E);
            TR(XKB_KEY_F,              KEYCODE_F);
            TR(XKB_KEY_G,              KEYCODE_G);
            TR(XKB_KEY_H,              KEYCODE_H);
            TR(XKB_KEY_I,              KEYCODE_I);
            TR(XKB_KEY_J,              KEYCODE_J);
            TR(XKB_KEY_K,              KEYCODE_K);
            TR(XKB_KEY_L,              KEYCODE_L);
            TR(XKB_KEY_M,              KEYCODE_M);
            TR(XKB_KEY_N,              KEYCODE_N);
            TR(XKB_KEY_O,              KEYCODE_O);
            TR(XKB_KEY_P,              KEYCODE_P);
            TR(XKB_KEY_Q,              KEYCODE_Q);
            TR(XKB_KEY_R,              KEYCODE_R);
            TR(XKB_KEY_S,              KEYCODE_S);
            TR(XKB_KEY_T,              KEYCODE_T);
            TR(XKB_KEY_U,              KEYCODE_U);
            TR(XKB_KEY_V,              KEYCODE_V);
            TR(XKB_KEY_W,              KEYCODE_W);
            TR(XKB_KEY_X,              KEYCODE_X);
            TR(XKB_KEY_Y,              KEYCODE_Y);
            TR(XKB_KEY_Z,              KEYCODE_Z);
            TR(XKB_KEY_F1,             KEYCODE_F1);
            TR(XKB_KEY_F2,             KEYCODE_F2);
            TR(XKB_KEY_F3,             KEYCODE_F3);
            TR(XKB_KEY_F4,             KEYCODE_F4);
            TR(XKB_KEY_F5,             KEYCODE_F5);
            TR(XKB_KEY_F6,             KEYCODE_F6);
            TR(XKB_KEY_F7,             KEYCODE_F7);
            TR(XKB_KEY_F8,             KEYCODE_F8);
            TR(XKB_KEY_F9,             KEYCODE_F9);
            TR(XKB_KEY_F10,            KEYCODE_F10);
            TR(XKB_KEY_F11,            KEYCODE_F11);
            TR(XKB_KEY_F12,            KEYCODE_F12);
            TR(XKB_KEY_BackSpace,      KEYCODE_BACKSPACE);
            TR(XKB_KEY_Tab,            KEYCODE_TAB);
            TR(XKB_KEY_Return,         KEYCODE_RETURN);
            TR(XKB_KEY_Alt_L,          KEYCODE_LEFT_ALT);
            TR(XKB_KEY_Alt_R,          KEYCODE_RIGHT_ALT);
            TR(XKB_KEY_space,          KEYCODE_SPACE);
            TR(XKB_KEY_slash,          KEYCODE_SLASH);
            TR(XKB_KEY_Caps_Lock,      KEYCODE_CAPS_LOCK);
            TR(XKB_KEY_Page_Up,        KEYCODE_PAGE_UP);
            TR(XKB_KEY_Page_Down,      KEYCODE_PAGE_DOWN);
            TR(XKB_KEY_Insert,         KEYCODE_INSERT);
            TR(XKB_KEY_Delete,         KEYCODE_DELETE);
            TR(XKB_KEY_Home,           KEYCODE_HOME);
            TR(XKB_KEY_End,            KEYCODE_END);
            TR(XKB_KEY_Left,           KEYCODE_LEFT);
            TR(XKB_KEY_Right,          KEYCODE_RIGHT);
            TR(XKB_KEY_Up,             KEYCODE_UP);
            TR(XKB_KEY_Down,           KEYCODE_DOWN);
            TR(XKB_KEY_Print,          KEYCODE_PRINT_SCREEN);
            TR(XKB_KEY_Scroll_Lock,    KEYCODE_SCROLL_LOCK);
            TR(XKB_KEY_KP_0,           KEYCODE_NUMPAD0);
            TR(XKB_KEY_KP_1,           KEYCODE_NUMPAD1);
            TR(XKB_KEY_KP_2,           KEYCODE_NUMPAD2);
            TR(XKB_KEY_KP_3,           KEYCODE_NUMPAD3);
            TR(XKB_KEY_KP_4,           KEYCODE_NUMPAD4);
            TR(XKB_KEY_KP_5,           KEYCODE_NUMPAD5);
            TR(XKB_KEY_KP_6,           KEYCODE_NUMPAD6);
            TR(XKB_KEY_KP_7,           KEYCODE_NUMPAD7);
            TR(XKB_KEY_KP_8,           KEYCODE_NUMPAD8);
            TR(XKB_KEY_KP_9,           KEYCODE_NUMPAD9);
            TR(XKB_KEY_Num_Lock,       KEYCODE_NUMLOCK);
            TR(XKB_KEY_KP_Divide,      KEYCODE_DIVIDE);
            TR(XKB_KEY_KP_Multiply,    KEYCODE_MULTIPLY);
            TR(XKB_KEY_KP_Subtract,    KEYCODE_SUBTRACT);
            TR(XKB_KEY_KP_Add,         KEYCODE_ADDITION);
            TR(XKB_KEY_KP_Enter,       KEYCODE_ENTER);
            TR(XKB_KEY_KP_Decimal,     KEYCODE_DECIMAL);
            TR(XKB_KEY_Shift_L,        KEYCODE_LEFT_SHIFT);
            TR(XKB_KEY_Shift_R,        KEYCODE_RIGHT_SHIFT);
            TR(XKB_KEY_Control_L,      KEYCODE_LEFT_CONTROL);
            TR(XKB_KEY_Control_R,      KEYCODE_RIGHT_CONTROL);

            default:
                code = KEYCODE_NONE;
                break;
        }

        return code;
    }

#undef TR

    MouseButton translatePointerButton(uint32_t button)
    {
        switch (button)
        {
            case 0x110: return MOUSEBUTTON_LEFT;
            case 0x111: return MOUSEBUTTON_RIGHT;
            case 0x112: return MOUSEBUTTON_MIDDLE;
            case 0x113: return MOUSEBUTTON_X1;
            case 0x114: return MOUSEBUTTON_X2;
            default:    return MOUSEBUTTON_MIDDLE;
        }
    }

    u32 getKeyMask(struct xkb_state* state)
    {
        u32 mask = 0;

        if (!state)
        {
            return mask;
        }

        if (xkb_state_mod_name_is_active(state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE))
        {
            mask |= KEYMASK_CONTROL;
        }

        if (xkb_state_mod_name_is_active(state, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE))
        {
            mask |= KEYMASK_SHIFT;
        }

        if (xkb_state_mod_name_is_active(state, XKB_MOD_NAME_LOGO, XKB_STATE_MODS_EFFECTIVE))
        {
            mask |= KEYMASK_SUPER;
        }

        return mask;
    }

    void setKeyPressed(WaylandBackend* window, Keycode code, bool pressed)
    {
        if (!window || code == KEYCODE_NONE)
        {
            return;
        }

        const int idx = int(code);
        if (idx > 0 && idx < 256)
        {
            window->key_pressed[idx] = pressed;
        }
    }

    // Physical / layout-base keysym (level 0). Using the shifted "one sym" for
    // Keycode identity breaks isKeyPressed(W) when Shift is already held.
    xkb_keysym_t physicalKeysym(WaylandBackend* window, xkb_keycode_t keycode)
    {
        struct xkb_keymap* keymap = xkb_state_get_keymap(window->xkb_state);
        const xkb_layout_index_t layout = xkb_state_key_get_layout(window->xkb_state, keycode);
        const xkb_keysym_t* syms = nullptr;
        const int count = xkb_keymap_key_get_syms_by_level(keymap, keycode, layout, 0, &syms);
        if (count > 0 && syms)
        {
            return syms[0];
        }

        return xkb_state_key_get_one_sym(window->xkb_state, keycode);
    }

    void clearKeyState(WaylandBackend* window)
    {
        if (!window)
        {
            return;
        }

        window->keyboard_focused = false;
        std::memset(window->key_pressed, 0, sizeof(window->key_pressed));

        if (window->xkb_state && window->xkb_keymap)
        {
            xkb_state_unref(window->xkb_state);
            window->xkb_state = xkb_state_new(window->xkb_keymap);
        }
    }

    void applyToplevelStates(WaylandBackend* window, struct wl_array* states)
    {
        if (!window || !window->owner)
        {
            return;
        }

        const bool was_maximized = window->maximized;
        const bool was_activated = window->activated;

        window->maximized = false;
        window->tiled = false;
        window->activated = false;
        window->fullscreen = false;

        if (states)
        {
            const uint32_t* state_data = static_cast<const uint32_t*>(states->data);
            const size_t count = states->size / sizeof(uint32_t);

            for (size_t i = 0; i < count; ++i)
            {
                switch (state_data[i])
                {
                    case XDG_TOPLEVEL_STATE_MAXIMIZED:
                        window->maximized = true;
                        break;

                    case XDG_TOPLEVEL_STATE_TILED_LEFT:
                    case XDG_TOPLEVEL_STATE_TILED_RIGHT:
                    case XDG_TOPLEVEL_STATE_TILED_TOP:
                    case XDG_TOPLEVEL_STATE_TILED_BOTTOM:
                        window->tiled = true;
                        break;

                    case XDG_TOPLEVEL_STATE_FULLSCREEN:
                        window->fullscreen = true;
                        break;

                    case XDG_TOPLEVEL_STATE_ACTIVATED:
                        window->activated = true;
                        break;

                    default:
                        break;
                }
            }
        }

        if (was_maximized != window->maximized)
        {
            window->owner->onMaximize();
        }

        if (!was_activated && window->activated)
        {
            window->owner->onShow();
        }
        else if (was_activated && !window->activated)
        {
            window->owner->onHide();
        }
    }

    void xdg_wm_base_ping(void* data, struct xdg_wm_base* xdg_wm_base, uint32_t serial)
    {
        WaylandBackend* window = static_cast<WaylandBackend*>(data);
        xdg_wm_base_pong(xdg_wm_base, serial);
        if (window->display)
        {
            wl_display_flush(window->display);
        }
    }

    static const struct xdg_wm_base_listener xdg_wm_base_listener =
    {
        .ping = xdg_wm_base_ping,
    };

    void xdg_surface_configure(void* data, struct xdg_surface* xdg_surface, uint32_t serial)
    {
        WaylandBackend* window = static_cast<WaylandBackend*>(data);
        window->syncSurfaceScale();
        window->syncGraphicsSurfaceFromResize();
        window->syncOpaqueRegion();
        xdg_surface_ack_configure(xdg_surface, serial);
        window->configured = true;
    }

    static const struct xdg_surface_listener s_xdg_surface_listener =
    {
        .configure = xdg_surface_configure,
    };

    void xdg_toplevel_configure(void* data, struct xdg_toplevel* xdg_toplevel,
                                int32_t width, int32_t height, struct wl_array* states)
    {
        MANGO_UNREFERENCED(xdg_toplevel);

        WaylandBackend* window = static_cast<WaylandBackend*>(data);
        applyToplevelStates(window, states);

        window->configureSize(width, height);
    }

    void xdg_toplevel_close(void* data, struct xdg_toplevel* xdg_toplevel)
    {
        MANGO_UNREFERENCED(xdg_toplevel);
        WaylandBackend* window = static_cast<WaylandBackend*>(data);
        if (window->owner)
        {
            window->owner->handleCloseRequest();
        }
    }

#if defined(XDG_TOPLEVEL_CONFIGURE_BOUNDS_SINCE_VERSION)
    void xdg_toplevel_configure_bounds(void* data, struct xdg_toplevel* xdg_toplevel,
                                       int32_t width, int32_t height)
    {
        MANGO_UNREFERENCED(data);
        MANGO_UNREFERENCED(xdg_toplevel);
        MANGO_UNREFERENCED(width);
        MANGO_UNREFERENCED(height);
    }
#endif

#if defined(XDG_TOPLEVEL_WM_CAPABILITIES_SINCE_VERSION)
    void xdg_toplevel_wm_capabilities(void* data, struct xdg_toplevel* xdg_toplevel,
                                      struct wl_array* capabilities)
    {
        MANGO_UNREFERENCED(data);
        MANGO_UNREFERENCED(xdg_toplevel);
        MANGO_UNREFERENCED(capabilities);
    }
#endif

    static const struct xdg_toplevel_listener s_xdg_toplevel_listener =
    {
        .configure = xdg_toplevel_configure,
        .close = xdg_toplevel_close,
#if defined(XDG_TOPLEVEL_CONFIGURE_BOUNDS_SINCE_VERSION)
        .configure_bounds = xdg_toplevel_configure_bounds,
#endif
#if defined(XDG_TOPLEVEL_WM_CAPABILITIES_SINCE_VERSION)
        .wm_capabilities = xdg_toplevel_wm_capabilities,
#endif
    };

    void xdg_decoration_configure(void* data, struct zxdg_toplevel_decoration_v1* decoration, uint32_t mode)
    {
        MANGO_UNREFERENCED(decoration);
        WaylandBackend* window = static_cast<WaylandBackend*>(data);
        window->server_decorations = (mode == ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    }

    static const struct zxdg_toplevel_decoration_v1_listener s_xdg_decoration_listener =
    {
        .configure = xdg_decoration_configure,
    };

#if defined(MANGO_HAS_LIBDECOR)

    void libdecorError(struct libdecor* context, enum libdecor_error error, const char* message)
    {
        MANGO_UNREFERENCED(context);
        MANGO_UNREFERENCED(error);
        printLine(Print::Error, "[Wayland] libdecor: {}", message ? message : "unknown error");
    }

    static struct libdecor_interface s_libdecor_interface =
    {
        .error = libdecorError,
    };

    void libdecorFrameConfigure(struct libdecor_frame* frame,
                                struct libdecor_configuration* configuration,
                                void* user_data)
    {
        WaylandBackend* window = static_cast<WaylandBackend*>(user_data);

        int width = 0;
        int height = 0;
        libdecor_configuration_get_content_size(configuration, frame, &width, &height);
        libdecor_window_state window_state = LIBDECOR_WINDOW_STATE_NONE;
        if (libdecor_configuration_get_window_state(configuration, &window_state))
        {
            window->fullscreen = (window_state & LIBDECOR_WINDOW_STATE_FULLSCREEN) != 0;
            window->maximized = (window_state & LIBDECOR_WINDOW_STATE_MAXIMIZED) != 0;
            window->tiled = (window_state & (LIBDECOR_WINDOW_STATE_TILED_LEFT | LIBDECOR_WINDOW_STATE_TILED_RIGHT |
                                             LIBDECOR_WINDOW_STATE_TILED_TOP | LIBDECOR_WINDOW_STATE_TILED_BOTTOM)) != 0;
        }
        window->configureSize(width, height);

        const int commit_width = window->size[0] > 0 ? window->size[0] : std::max(width, 1);
        const int commit_height = window->size[1] > 0 ? window->size[1] : std::max(height, 1);

        struct libdecor_state* state = libdecor_state_new(commit_width, commit_height);
        libdecor_frame_commit(frame, state, configuration);
        libdecor_state_free(state);

        window->configured = true;
    }

    void libdecorFrameClose(struct libdecor_frame* frame, void* user_data)
    {
        MANGO_UNREFERENCED(frame);
        WaylandBackend* window = static_cast<WaylandBackend*>(user_data);
        if (window->owner)
        {
            window->owner->handleCloseRequest();
        }
    }

    void libdecorFrameCommit(struct libdecor_frame* frame, void* user_data)
    {
        MANGO_UNREFERENCED(frame);
        MANGO_UNREFERENCED(user_data);
    }

    void libdecorFrameDismissPopup(struct libdecor_frame* frame, const char* seat_name, void* user_data)
    {
        MANGO_UNREFERENCED(frame);
        MANGO_UNREFERENCED(seat_name);
        MANGO_UNREFERENCED(user_data);
    }

    static struct libdecor_frame_interface s_libdecor_frame_interface =
    {
        .configure = libdecorFrameConfigure,
        .close = libdecorFrameClose,
        .commit = libdecorFrameCommit,
        .dismiss_popup = libdecorFrameDismissPopup,
    };

#endif

    bool tryInteractiveToplevel(WaylandBackend* window, uint32_t serial, uint32_t button, uint32_t state)
    {
        if (state != WL_POINTER_BUTTON_STATE_PRESSED || button != 0x110)
        {
            return false;
        }

        if (!window->xdg_toplevel || !window->seat || window->fullscreen || window->server_decorations)
        {
            return false;
        }

#if defined(MANGO_HAS_LIBDECOR)
        if (window->libdecor_frame)
        {
            return false;
        }
#endif

        const int w = window->size[0];
        const int h = window->size[1];
        if (w <= 0 || h <= 0)
        {
            return false;
        }

        const int x = window->cursor[0];
        const int y = window->cursor[1];
        const int border = 8;

        uint32_t edges = XDG_TOPLEVEL_RESIZE_EDGE_NONE;
        if (x < border) edges |= XDG_TOPLEVEL_RESIZE_EDGE_LEFT;
        if (x >= w - border) edges |= XDG_TOPLEVEL_RESIZE_EDGE_RIGHT;
        if (y < border) edges |= XDG_TOPLEVEL_RESIZE_EDGE_TOP;
        if (y >= h - border) edges |= XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM;

        if (edges != XDG_TOPLEVEL_RESIZE_EDGE_NONE)
        {
            xdg_toplevel_resize(window->xdg_toplevel, window->seat, serial, edges);
            return true;
        }

        const bool alt = window->key_pressed[KEYCODE_LEFT_ALT] || window->key_pressed[KEYCODE_RIGHT_ALT];
        if (alt)
        {
            xdg_toplevel_move(window->xdg_toplevel, window->seat, serial);
            return true;
        }

        return false;
    }

    void pointer_enter(void* data, struct wl_pointer* pointer, uint32_t serial,
                       struct wl_surface* surface, wl_fixed_t surface_x, wl_fixed_t surface_y)
    {
        MANGO_UNREFERENCED(pointer);
        WaylandBackend* window = static_cast<WaylandBackend*>(data);
        if (surface != window->surface)
        {
            return;
        }

        window->pointer_focused = true;
        window->pointer_enter_serial = serial;
        window->updateCursor();
        window->cursor[0] = wl_fixed_to_int(surface_x);
        window->cursor[1] = wl_fixed_to_int(surface_y);
    }

    void pointer_leave(void* data, struct wl_pointer* pointer, uint32_t serial, struct wl_surface* surface)
    {
        MANGO_UNREFERENCED(pointer);
        MANGO_UNREFERENCED(serial);
        MANGO_UNREFERENCED(surface);

        static_cast<WaylandBackend*>(data)->pointer_focused = false;
    }

    void pointer_motion(void* data, struct wl_pointer* pointer, uint32_t time,
                        wl_fixed_t surface_x, wl_fixed_t surface_y)
    {
        MANGO_UNREFERENCED(pointer);
        MANGO_UNREFERENCED(time);

        WaylandBackend* window = static_cast<WaylandBackend*>(data);
        if (!window->owner)
        {
            return;
        }

        window->cursor[0] = wl_fixed_to_int(surface_x);
        window->cursor[1] = wl_fixed_to_int(surface_y);
        window->owner->onMouseMove(window->cursor[0], window->cursor[1]);
    }

    void pointer_button(void* data, struct wl_pointer* pointer, uint32_t serial,
                        uint32_t time, uint32_t button, uint32_t state)
    {
        MANGO_UNREFERENCED(pointer);
        MANGO_UNREFERENCED(time);

        WaylandBackend* window = static_cast<WaylandBackend*>(data);
        if (!window->owner)
        {
            return;
        }

        if (tryInteractiveToplevel(window, serial, button, state))
        {
            return;
        }

        const MouseButton mouse_button = translatePointerButton(button);

        if (state == WL_POINTER_BUTTON_STATE_PRESSED)
        {
            int count = 1;

            if (mouse_button <= MOUSEBUTTON_MIDDLE)
            {
                const u32 now = Time::ms();
                const int idx = int(mouse_button);

                if (idx >= 0 && idx < 6 && now - window->mouse_time[idx] < 300)
                {
                    count = 2;
                }

                if (idx >= 0 && idx < 6)
                {
                    window->mouse_time[idx] = now;
                }
            }

            ++window->buttons_down;
            window->owner->onMouseClick(window->cursor[0], window->cursor[1], mouse_button, count);
        }
        else if (state == WL_POINTER_BUTTON_STATE_RELEASED)
        {
            if (window->buttons_down && !--window->buttons_down)
                window->captureLost();
            window->owner->onMouseClick(window->cursor[0], window->cursor[1], mouse_button, 0);
        }
    }

    void pointer_axis(void* data, struct wl_pointer* pointer, uint32_t time,
                      uint32_t axis, wl_fixed_t value)
    {
        MANGO_UNREFERENCED(pointer);
        MANGO_UNREFERENCED(time);

        if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL)
        {
            return;
        }

        WaylandBackend* window = static_cast<WaylandBackend*>(data);
        if (!window->owner)
        {
            return;
        }

        const int delta = wl_fixed_to_int(value);
        if (delta == 0)
        {
            return;
        }

        const int count = delta > 0 ? -120 : 120;
        window->owner->onMouseClick(window->cursor[0], window->cursor[1], MOUSEBUTTON_WHEEL, count);
    }

    void pointer_frame(void* data, struct wl_pointer* pointer)
    {
        MANGO_UNREFERENCED(data);
        MANGO_UNREFERENCED(pointer);
    }

    void pointer_axis_source(void* data, struct wl_pointer* pointer, uint32_t axis_source)
    {
        MANGO_UNREFERENCED(data);
        MANGO_UNREFERENCED(pointer);
        MANGO_UNREFERENCED(axis_source);
    }

    void pointer_axis_stop(void* data, struct wl_pointer* pointer, uint32_t time, uint32_t axis)
    {
        MANGO_UNREFERENCED(data);
        MANGO_UNREFERENCED(pointer);
        MANGO_UNREFERENCED(time);
        MANGO_UNREFERENCED(axis);
    }

    void pointer_axis_discrete(void* data, struct wl_pointer* pointer, uint32_t axis, int32_t discrete)
    {
        MANGO_UNREFERENCED(data);
        MANGO_UNREFERENCED(pointer);
        MANGO_UNREFERENCED(axis);
        MANGO_UNREFERENCED(discrete);
    }

    void pointer_axis_value120(void* data, struct wl_pointer* pointer, uint32_t axis, int32_t value120)
    {
        MANGO_UNREFERENCED(data);
        MANGO_UNREFERENCED(pointer);
        MANGO_UNREFERENCED(axis);
        MANGO_UNREFERENCED(value120);
    }

    void pointer_axis_relative_direction(void* data, struct wl_pointer* pointer, uint32_t axis, uint32_t direction)
    {
        MANGO_UNREFERENCED(data);
        MANGO_UNREFERENCED(pointer);
        MANGO_UNREFERENCED(axis);
        MANGO_UNREFERENCED(direction);
    }

    static const struct wl_pointer_listener pointer_listener =
    {
        .enter = pointer_enter,
        .leave = pointer_leave,
        .motion = pointer_motion,
        .button = pointer_button,
        .axis = pointer_axis,
        .frame = pointer_frame,
        .axis_source = pointer_axis_source,
        .axis_stop = pointer_axis_stop,
        .axis_discrete = pointer_axis_discrete,
        .axis_value120 = pointer_axis_value120,
        .axis_relative_direction = pointer_axis_relative_direction,
    };

    void keyboard_keymap(void* data, struct wl_keyboard* keyboard, uint32_t format, int32_t fd, uint32_t size)
    {
        MANGO_UNREFERENCED(keyboard);

        WaylandBackend* window = static_cast<WaylandBackend*>(data);
        if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1)
        {
            close(fd);
            return;
        }

        char* map_str = static_cast<char*>(mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0));
        if (map_str == MAP_FAILED)
        {
            close(fd);
            return;
        }

        if (!window->xkb_context)
        {
            window->xkb_context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
        }

        if (window->xkb_keymap)
        {
            xkb_keymap_unref(window->xkb_keymap);
        }

        if (window->xkb_state)
        {
            xkb_state_unref(window->xkb_state);
        }

        window->xkb_keymap = xkb_keymap_new_from_string(
            window->xkb_context, map_str, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
        window->xkb_state = window->xkb_keymap ? xkb_state_new(window->xkb_keymap) : nullptr;

        munmap(map_str, size);
        close(fd);
    }

    void keyboard_enter(void* data, struct wl_keyboard* keyboard, uint32_t serial,
                        struct wl_surface* surface, struct wl_array* keys)
    {
        MANGO_UNREFERENCED(keyboard);
        MANGO_UNREFERENCED(serial);
        MANGO_UNREFERENCED(surface);

        WaylandBackend* window = static_cast<WaylandBackend*>(data);
        window->keyboard_focused = true;
        window->pointerFocus(true);

        if (!window->xkb_state || !keys)
        {
            return;
        }

        const uint32_t* key_array = static_cast<const uint32_t*>(keys->data);
        const size_t count = keys->size / sizeof(uint32_t);

        for (size_t i = 0; i < count; ++i)
        {
            const uint32_t keycode = key_array[i] + 8;
            xkb_state_update_key(window->xkb_state, keycode, XKB_KEY_DOWN);

            const Keycode code = translateKeysym(physicalKeysym(window, keycode));
            setKeyPressed(window, code, true);
        }
    }

    void keyboard_leave(void* data, struct wl_keyboard* keyboard, uint32_t serial, struct wl_surface* surface)
    {
        MANGO_UNREFERENCED(keyboard);
        MANGO_UNREFERENCED(serial);
        MANGO_UNREFERENCED(surface);

        auto* window = static_cast<WaylandBackend*>(data);
        clearKeyState(window);
        window->buttons_down = 0;
        window->pointerFocus(false);
    }

    void keyboard_key(void* data, struct wl_keyboard* keyboard, uint32_t serial,
                      uint32_t time, uint32_t key, uint32_t state)
    {
        MANGO_UNREFERENCED(keyboard);
        MANGO_UNREFERENCED(serial);
        MANGO_UNREFERENCED(time);

        WaylandBackend* window = static_cast<WaylandBackend*>(data);
        if (!window->xkb_state || !window->owner)
        {
            return;
        }

        const uint32_t keycode = key + 8;
        xkb_state_update_key(window->xkb_state, keycode,
            state == WL_KEYBOARD_KEY_STATE_PRESSED ? XKB_KEY_DOWN : XKB_KEY_UP);

        const Keycode code = translateKeysym(physicalKeysym(window, keycode));

        if (state == WL_KEYBOARD_KEY_STATE_PRESSED)
        {
            setKeyPressed(window, code, true);
            window->keyPress(code, getKeyMask(window->xkb_state));
        }
        else if (state == WL_KEYBOARD_KEY_STATE_RELEASED)
        {
            setKeyPressed(window, code, false);
            window->owner->onKeyRelease(code);
        }
    }

    void keyboard_modifiers(void* data, struct wl_keyboard* keyboard, uint32_t serial,
                            uint32_t mods_depressed, uint32_t mods_latched,
                            uint32_t mods_locked, uint32_t group)
    {
        MANGO_UNREFERENCED(keyboard);
        MANGO_UNREFERENCED(serial);

        WaylandBackend* window = static_cast<WaylandBackend*>(data);
        if (window->xkb_state)
        {
            xkb_state_update_mask(window->xkb_state, mods_depressed, mods_latched, mods_locked, 0, 0, group);
        }
    }

    void keyboard_repeat_info(void* data, struct wl_keyboard* keyboard, int32_t rate, int32_t delay)
    {
        MANGO_UNREFERENCED(data);
        MANGO_UNREFERENCED(keyboard);
        MANGO_UNREFERENCED(rate);
        MANGO_UNREFERENCED(delay);
    }

    static const struct wl_keyboard_listener keyboard_listener =
    {
        .keymap = keyboard_keymap,
        .enter = keyboard_enter,
        .leave = keyboard_leave,
        .key = keyboard_key,
        .modifiers = keyboard_modifiers,
        .repeat_info = keyboard_repeat_info,
    };

    void seat_capabilities(void* data, struct wl_seat* seat, uint32_t caps)
    {
        WaylandBackend* window = static_cast<WaylandBackend*>(data);

        if ((caps & WL_SEAT_CAPABILITY_POINTER) && !window->pointer)
        {
            window->pointer = wl_seat_get_pointer(seat);
            wl_pointer_add_listener(window->pointer, &pointer_listener, window);
        }
        else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && window->pointer)
        {
            window->unlockPointer(PointerLockReason::Lost);
            window->captureLost();
            window->buttons_down = 0;
            wl_pointer_destroy(window->pointer);
            window->pointer = nullptr;
            window->pointer_focused = false;
        }

        if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !window->keyboard)
        {
            window->keyboard = wl_seat_get_keyboard(seat);
            wl_keyboard_add_listener(window->keyboard, &keyboard_listener, window);
        }
        else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && window->keyboard)
        {
            clearKeyState(window);
            window->pointerFocus(false);
            wl_keyboard_destroy(window->keyboard);
            window->keyboard = nullptr;
        }
    }

    void seat_name(void* data, struct wl_seat* seat, const char* name)
    {
        MANGO_UNREFERENCED(data);
        MANGO_UNREFERENCED(seat);
        MANGO_UNREFERENCED(name);
    }

    static const struct wl_seat_listener seat_listener =
    {
        .capabilities = seat_capabilities,
        .name = seat_name,
    };

    // -----------------------------------------------------------------------
    // Drag and drop (wl_data_device)
    // -----------------------------------------------------------------------

    using namespace mango::filesystem;

    void clearDndOffer(WaylandBackend* window)
    {
        if (window->dnd_offer)
        {
            wl_data_offer_destroy(window->dnd_offer);
            window->dnd_offer = nullptr;
        }

        window->dnd_mime.clear();
        window->dnd_has_uri_list = false;
        window->dnd_serial = 0;
    }

    void clearDndPending(WaylandBackend* window)
    {
        window->dnd_pending_mime.clear();
        window->dnd_pending_uri_list = false;
    }

    void emplaceLocalPath(FileIndex& dropped, const std::string& filename)
    {
        int fd = ::open(filename.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0)
        {
            return;
        }

        struct stat s;
        if (::fstat(fd, &s) == 0)
        {
            if ((s.st_mode & S_IFDIR) == 0)
            {
                dropped.emplace(filename, u64(s.st_size), 0);
            }
            else
            {
                dropped.emplace(filename + "/", 0, FileInfo::Directory);
            }
        }

        ::close(fd);
    }

    std::string uriDecode(const std::string& uri)
    {
        std::string result;
        result.reserve(uri.size());

        for (size_t i = 0; i < uri.size(); ++i)
        {
            if (uri[i] == '%' && i + 2 < uri.size())
            {
                auto hex = [](char c) -> int
                {
                    if (c >= '0' && c <= '9') return c - '0';
                    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                    return -1;
                };

                const int hi = hex(uri[i + 1]);
                const int lo = hex(uri[i + 2]);
                if (hi >= 0 && lo >= 0)
                {
                    result.push_back(char((hi << 4) | lo));
                    i += 2;
                    continue;
                }
            }

            result.push_back(uri[i]);
        }

        return result;
    }

    bool uriToLocalPath(const std::string& uri, std::string& out_path)
    {
        const char* p = uri.c_str();

        if (std::strncmp(p, "file:", 5) != 0)
        {
            return false;
        }

        p += 5;
        if (p[0] == '/' && p[1] == '/')
        {
            // file://[host]/path
            p += 2;
            const char* slash = std::strchr(p, '/');
            if (!slash)
            {
                return false;
            }

            if (slash != p)
            {
                char hostname[256];
                if (::gethostname(hostname, sizeof(hostname)) != 0)
                {
                    return false;
                }
                hostname[sizeof(hostname) - 1] = '\0';

                const size_t host_len = size_t(slash - p);
                if (std::strlen(hostname) != host_len || std::strncmp(p, hostname, host_len) != 0)
                {
                    if (!(host_len == 9 && std::strncmp(p, "localhost", 9) == 0))
                    {
                        return false;
                    }
                }
            }

            p = slash;
        }

        out_path = uriDecode(p);
        return !out_path.empty();
    }

    void dispatchUriList(Window* window, const std::string& data)
    {
        FileIndex dropped;

        size_t begin = 0;
        while (begin < data.size())
        {
            size_t end = data.find_first_of("\r\n", begin);
            if (end == std::string::npos)
            {
                end = data.size();
            }

            std::string line = data.substr(begin, end - begin);
            begin = data.find_first_not_of("\r\n", end);
            if (begin == std::string::npos)
            {
                begin = data.size();
            }

            if (line.empty() || line[0] == '#')
            {
                continue;
            }

            // GNOME copied-files: first line is "copy" / "cut"
            if (line == "copy" || line == "cut" || line == "link")
            {
                continue;
            }

            std::string path;
            if (uriToLocalPath(line, path))
            {
                emplaceLocalPath(dropped, path);
            }
        }

        if (!dropped.empty())
        {
            window->onDropFiles(dropped);
        }
    }

    std::string receiveOfferData(WaylandBackend* window, wl_data_offer* offer, const char* mime)
    {
        int fds[2];
        if (::pipe2(fds, O_CLOEXEC) != 0)
        {
            return {};
        }

        wl_data_offer_receive(offer, mime, fds[1]);
        ::close(fds[1]);
        wl_display_flush(window->display);

        std::string result;
        char buffer[4096];
        for (;;)
        {
            const ssize_t n = ::read(fds[0], buffer, sizeof(buffer));
            if (n < 0)
            {
                if (errno == EINTR)
                {
                    continue;
                }
                break;
            }
            if (n == 0)
            {
                break;
            }
            result.append(buffer, size_t(n));
        }

        ::close(fds[0]);
        return result;
    }

    void data_offer_offer(void* data, struct wl_data_offer* offer, const char* mime_type)
    {
        MANGO_UNREFERENCED(offer);

        WaylandBackend* window = static_cast<WaylandBackend*>(data);
        if (!mime_type)
        {
            return;
        }

        // Prefer text/uri-list; accept GNOME's variant as fallback.
        if (std::strcmp(mime_type, "text/uri-list") == 0)
        {
            window->dnd_pending_uri_list = true;
            window->dnd_pending_mime = mime_type;
        }
        else if (window->dnd_pending_mime.empty() &&
                 (std::strcmp(mime_type, "x-special/gnome-copied-files") == 0 ||
                  std::strcmp(mime_type, "text/x-moz-url") == 0))
        {
            window->dnd_pending_uri_list = true;
            window->dnd_pending_mime = mime_type;
        }
    }

    void data_offer_source_actions(void* data, struct wl_data_offer* offer, uint32_t source_actions)
    {
        MANGO_UNREFERENCED(data);
        MANGO_UNREFERENCED(offer);
        MANGO_UNREFERENCED(source_actions);
    }

    void data_offer_action(void* data, struct wl_data_offer* offer, uint32_t dnd_action)
    {
        MANGO_UNREFERENCED(data);
        MANGO_UNREFERENCED(offer);
        MANGO_UNREFERENCED(dnd_action);
    }

    static const struct wl_data_offer_listener data_offer_listener =
    {
        .offer = data_offer_offer,
        .source_actions = data_offer_source_actions,
        .action = data_offer_action,
    };

    void data_device_data_offer(void* data, struct wl_data_device* device, struct wl_data_offer* offer)
    {
        MANGO_UNREFERENCED(device);

        WaylandBackend* window = static_cast<WaylandBackend*>(data);
        clearDndPending(window);
        wl_data_offer_add_listener(offer, &data_offer_listener, window);
    }

    void data_device_enter(void* data, struct wl_data_device* device, uint32_t serial,
                           struct wl_surface* surface, wl_fixed_t x, wl_fixed_t y,
                           struct wl_data_offer* offer)
    {
        MANGO_UNREFERENCED(device);
        MANGO_UNREFERENCED(x);
        MANGO_UNREFERENCED(y);

        WaylandBackend* window = static_cast<WaylandBackend*>(data);

        if (window->dnd_offer && window->dnd_offer != offer)
        {
            wl_data_offer_destroy(window->dnd_offer);
        }

        window->dnd_offer = offer;
        window->dnd_serial = serial;
        window->dnd_mime = window->dnd_pending_mime;
        window->dnd_has_uri_list = window->dnd_pending_uri_list;
        clearDndPending(window);

        if (!offer || surface != window->surface || !window->dnd_has_uri_list || window->dnd_mime.empty())
        {
            if (offer)
            {
                wl_data_offer_accept(offer, serial, nullptr);
            }
            return;
        }

        wl_data_offer_accept(offer, serial, window->dnd_mime.c_str());

        if (wl_proxy_get_version((struct wl_proxy*)offer) >= WL_DATA_OFFER_SET_ACTIONS_SINCE_VERSION)
        {
            wl_data_offer_set_actions(offer,
                WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY,
                WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
        }
    }

    void data_device_leave(void* data, struct wl_data_device* device)
    {
        MANGO_UNREFERENCED(device);
        clearDndOffer(static_cast<WaylandBackend*>(data));
    }

    void data_device_motion(void* data, struct wl_data_device* device,
                            uint32_t time, wl_fixed_t x, wl_fixed_t y)
    {
        MANGO_UNREFERENCED(data);
        MANGO_UNREFERENCED(device);
        MANGO_UNREFERENCED(time);
        MANGO_UNREFERENCED(x);
        MANGO_UNREFERENCED(y);
    }

    void data_device_drop(void* data, struct wl_data_device* device)
    {
        MANGO_UNREFERENCED(device);

        WaylandBackend* window = static_cast<WaylandBackend*>(data);
        if (!window->owner || !window->dnd_offer || window->dnd_mime.empty())
        {
            clearDndOffer(window);
            return;
        }

        wl_data_offer* offer = window->dnd_offer;
        const std::string mime = window->dnd_mime;

        const std::string payload = receiveOfferData(window, offer, mime.c_str());

        if (wl_proxy_get_version((struct wl_proxy*)offer) >= WL_DATA_OFFER_FINISH_SINCE_VERSION)
        {
            wl_data_offer_finish(offer);
        }

        window->dnd_offer = nullptr;
        clearDndOffer(window);
        wl_data_offer_destroy(offer);

        if (!payload.empty())
        {
            dispatchUriList(window->owner, payload);
        }
    }

    void data_device_selection(void* data, struct wl_data_device* device, struct wl_data_offer* offer)
    {
        MANGO_UNREFERENCED(data);
        MANGO_UNREFERENCED(device);

        // Clipboard offers are unused; destroy so they do not leak.
        if (offer)
        {
            wl_data_offer_destroy(offer);
        }
    }

    static const struct wl_data_device_listener data_device_listener =
    {
        .data_offer = data_device_data_offer,
        .enter = data_device_enter,
        .leave = data_device_leave,
        .motion = data_device_motion,
        .drop = data_device_drop,
        .selection = data_device_selection,
    };

    void ensureDataDevice(WaylandBackend* window)
    {
        if (window->data_device || !window->data_device_manager || !window->seat)
        {
            return;
        }

        window->data_device = wl_data_device_manager_get_data_device(window->data_device_manager, window->seat);
        if (window->data_device)
        {
            wl_data_device_add_listener(window->data_device, &data_device_listener, window);
        }
    }

    struct WaylandOutput
    {
        struct wl_output* output = nullptr;
        uint32_t registry_name = 0;
        int32_t width = 0;
        int32_t height = 0;
        int32_t refresh_mhz = 0;
        int32_t scale = 1;
    };

    std::vector<std::unique_ptr<WaylandOutput>> g_outputs;

    double queryWaylandRefreshRate()
    {
        double refresh = 0.0;

        for (const auto& output : g_outputs)
        {
            if (output->refresh_mhz > 0)
            {
                const double hz = double(output->refresh_mhz) / 1000.0;
                refresh = std::max(refresh, hz);
            }
        }

        return refresh;
    }

    int32_t getPrimaryBufferScale()
    {
        int32_t scale = 1;

        for (const auto& output : g_outputs)
        {
            scale = std::max(scale, output->scale);
        }

        return scale;
    }

    void output_geometry(void* data, struct wl_output* output, int32_t x, int32_t y,
                         int32_t physical_width, int32_t physical_height, int32_t subpixel,
                         const char* make, const char* model, int32_t transform)
    {
        MANGO_UNREFERENCED(data);
        MANGO_UNREFERENCED(output);
        MANGO_UNREFERENCED(x);
        MANGO_UNREFERENCED(y);
        MANGO_UNREFERENCED(physical_width);
        MANGO_UNREFERENCED(physical_height);
        MANGO_UNREFERENCED(subpixel);
        MANGO_UNREFERENCED(make);
        MANGO_UNREFERENCED(model);
        MANGO_UNREFERENCED(transform);
    }

    void output_mode(void* data, struct wl_output* output, uint32_t flags,
                     int32_t width, int32_t height, int32_t refresh)
    {
        MANGO_UNREFERENCED(output);

        WaylandOutput* info = static_cast<WaylandOutput*>(data);
        if (flags & WL_OUTPUT_MODE_CURRENT)
        {
            info->width = width;
            info->height = height;
            info->refresh_mhz = refresh;
        }
    }

    void output_done(void* data, struct wl_output* output)
    {
        MANGO_UNREFERENCED(data);
        MANGO_UNREFERENCED(output);
    }

    void output_scale(void* data, struct wl_output* output, int32_t factor)
    {
        MANGO_UNREFERENCED(output);

        WaylandOutput* info = static_cast<WaylandOutput*>(data);
        info->scale = factor;
    }

    void output_name(void* data, struct wl_output* output, const char* name)
    {
        MANGO_UNREFERENCED(data);
        MANGO_UNREFERENCED(output);
        MANGO_UNREFERENCED(name);
    }

    void output_description(void* data, struct wl_output* output, const char* description)
    {
        MANGO_UNREFERENCED(data);
        MANGO_UNREFERENCED(output);
        MANGO_UNREFERENCED(description);
    }

    static const struct wl_output_listener output_listener =
    {
        .geometry = output_geometry,
        .mode = output_mode,
        .done = output_done,
        .scale = output_scale,
        .name = output_name,
        .description = output_description,
    };

    void registry_global(void* data, struct wl_registry* registry,
                         uint32_t name, const char* interface, uint32_t version)
    {
        WaylandBackend* window = static_cast<WaylandBackend*>(data);

        if (std::strcmp(interface, "zwp_pointer_constraints_v1") == 0)
        {
            window->constraints = static_cast<zwp_pointer_constraints_v1*>(
                wl_registry_bind(registry, name, &zwp_pointer_constraints_v1_interface, 1));
        }
        else if (std::strcmp(interface, "zwp_relative_pointer_manager_v1") == 0)
        {
            window->relative_manager = static_cast<zwp_relative_pointer_manager_v1*>(
                wl_registry_bind(registry, name, &zwp_relative_pointer_manager_v1_interface, 1));
        }
        else if (std::strcmp(interface, "wl_compositor") == 0)
        {
            window->compositor = static_cast<struct wl_compositor*>(
                wl_registry_bind(registry, name, &wl_compositor_interface, 4));
        }
        else if (std::strcmp(interface, "wl_shm") == 0)
        {
            window->shm = static_cast<struct wl_shm*>(
                wl_registry_bind(registry, name, &wl_shm_interface, 1));
        }
        else if (std::strcmp(interface, "xdg_wm_base") == 0)
        {
            const uint32_t bind_version = version < 4 ? version : 4;
            window->xdg_wm_base = static_cast<struct xdg_wm_base*>(
                wl_registry_bind(registry, name, &xdg_wm_base_interface, bind_version));
            xdg_wm_base_add_listener(window->xdg_wm_base, &xdg_wm_base_listener, window);
        }
        else if (std::strcmp(interface, zxdg_decoration_manager_v1_interface.name) == 0)
        {
            window->decoration_manager = static_cast<struct zxdg_decoration_manager_v1*>(
                wl_registry_bind(registry, name, &zxdg_decoration_manager_v1_interface, 1));
        }
        else if (std::strcmp(interface, "wl_seat") == 0)
        {
            window->seat = static_cast<struct wl_seat*>(
                wl_registry_bind(registry, name, &wl_seat_interface, 5));
            wl_seat_add_listener(window->seat, &seat_listener, window);
            ensureDataDevice(window);
        }
        else if (std::strcmp(interface, "wl_data_device_manager") == 0)
        {
            const uint32_t bind_version = version < 3 ? version : 3;
            window->data_device_manager = static_cast<struct wl_data_device_manager*>(
                wl_registry_bind(registry, name, &wl_data_device_manager_interface, bind_version));
            ensureDataDevice(window);
        }
        else if (std::strcmp(interface, "wl_output") == 0)
        {
            const uint32_t bind_version = version < 4 ? version : 4;
            auto output = std::make_unique<WaylandOutput>();
            output->registry_name = name;
            output->output = static_cast<struct wl_output*>(
                wl_registry_bind(registry, name, &wl_output_interface, bind_version));
            wl_output_add_listener(output->output, &output_listener, output.get());
            g_outputs.push_back(std::move(output));
        }
    }

    void registry_global_remove(void* data, struct wl_registry* registry, uint32_t name)
    {
        MANGO_UNREFERENCED(data);
        MANGO_UNREFERENCED(registry);

        for (auto it = g_outputs.begin(); it != g_outputs.end(); ++it)
        {
            if ((*it)->registry_name == name)
            {
                if ((*it)->output)
                {
                    wl_output_destroy((*it)->output);
                }

                g_outputs.erase(it);
                break;
            }
        }
    }

    static const struct wl_registry_listener registry_listener =
    {
        .global = registry_global,
        .global_remove = registry_global_remove,
    };

    // Ephemeral wl_output enumeration for screen queries before any Window exists.
    // Must not touch g_outputs — that list is owned by live WaylandBackend connections.

    struct ScreenProbe
    {
        std::vector<std::unique_ptr<WaylandOutput>> outputs;
    };

    void probe_registry_global(void* data, struct wl_registry* registry,
                               uint32_t name, const char* interface, uint32_t version)
    {
        ScreenProbe* probe = static_cast<ScreenProbe*>(data);

        if (std::strcmp(interface, "wl_output") == 0)
        {
            const uint32_t bind_version = version < 4 ? version : 4;
            auto output = std::make_unique<WaylandOutput>();
            output->registry_name = name;
            output->output = static_cast<struct wl_output*>(
                wl_registry_bind(registry, name, &wl_output_interface, bind_version));
            wl_output_add_listener(output->output, &output_listener, output.get());
            probe->outputs.push_back(std::move(output));
        }
    }

    void probe_registry_global_remove(void* data, struct wl_registry* registry, uint32_t name)
    {
        MANGO_UNREFERENCED(data);
        MANGO_UNREFERENCED(registry);
        MANGO_UNREFERENCED(name);
    }

    static const struct wl_registry_listener probe_registry_listener =
    {
        .global = probe_registry_global,
        .global_remove = probe_registry_global_remove,
    };

    std::vector<mango::math::int32x2> collectWaylandScreenSizes()
    {
        std::vector<mango::math::int32x2> sizes;

        if (!g_outputs.empty())
        {
            for (const auto& output : g_outputs)
            {
                sizes.emplace_back(output->width, output->height);
            }

            return sizes;
        }

        struct wl_display* display = wl_display_connect(nullptr);
        if (!display)
        {
            return sizes;
        }

        ScreenProbe probe;
        struct wl_registry* registry = wl_display_get_registry(display);
        wl_registry_add_listener(registry, &probe_registry_listener, &probe);

        // First roundtrip: globals (bind outputs). Second: mode/geometry events.
        wl_display_roundtrip(display);
        wl_display_roundtrip(display);

        for (const auto& output : probe.outputs)
        {
            sizes.emplace_back(output->width, output->height);
            if (output->output)
            {
                wl_output_destroy(output->output);
                output->output = nullptr;
            }
        }

        wl_registry_destroy(registry);
        wl_display_disconnect(display);

        return sizes;
    }

} // namespace

namespace mango
{
    using namespace mango::math;

    // -----------------------------------------------------------------------
    // WaylandBackend
    // -----------------------------------------------------------------------

    WaylandBackend::WaylandBackend(int width, int height, u32 flags)
    {
        MANGO_UNREFERENCED(flags);

        event_wake.create();

        size[0] = width;
        size[1] = height;

        display = wl_display_connect(nullptr);
        if (!display)
        {
            MANGO_EXCEPTION("[Window] Failed to connect to Wayland display.");
        }

        registry = wl_display_get_registry(display);
        if (!registry)
        {
            MANGO_EXCEPTION("[Window] Failed to get Wayland registry.");
        }

        wl_registry_add_listener(registry, &registry_listener, this);
        wl_display_roundtrip(display);
        wl_display_roundtrip(display);
        ensureDataDevice(this);

        if (width <= 0 || height <= 0)
        {
            // wl_output modes are in physical pixels, xdg sizes in surface units.
            const auto* output = g_outputs.empty() ? nullptr : g_outputs.front().get();
            const int divisor = output ? 2 * std::max(1, output->scale) : 2;
            width = output && output->width > 0 ? output->width / divisor : 800;
            height = output && output->height > 0 ? output->height / divisor : 600;
        }
        windowed_size = int32x2(width, height);
        if (!createWaylandWindow(width, height, "Mango Window"))
        {
            MANGO_EXCEPTION("[Window] Failed to create Wayland window.");
        }

        for (int i = 0; i < 6; ++i)
        {
            mouse_time[i] = 0;
        }
    }

    WaylandBackend::~WaylandBackend()
    {
#if defined(MANGO_HAS_LIBDECOR)
        if (libdecor_frame)
        {
            libdecor_frame_unref(libdecor_frame);
            libdecor_frame = nullptr;
        }
        if (libdecor_context)
        {
            libdecor_unref(libdecor_context);
            libdecor_context = nullptr;
        }
#endif
        if (toplevel_decoration) zxdg_toplevel_decoration_v1_destroy(toplevel_decoration);
        if (decoration_manager) zxdg_decoration_manager_v1_destroy(decoration_manager);
        if (xdg_toplevel) xdg_toplevel_destroy(xdg_toplevel);
        if (xdg_surface) xdg_surface_destroy(xdg_surface);
        if (surface) wl_surface_destroy(surface);
        if (xdg_wm_base) xdg_wm_base_destroy(xdg_wm_base);
        clearDndOffer(this);
        if (data_device)
        {
            if (wl_proxy_get_version((struct wl_proxy*)data_device) >= WL_DATA_DEVICE_RELEASE_SINCE_VERSION)
            {
                wl_data_device_release(data_device);
            }
            else
            {
                wl_data_device_destroy(data_device);
            }
            data_device = nullptr;
        }
        if (data_device_manager) wl_data_device_manager_destroy(data_device_manager);
        if (cursor_surface) wl_surface_destroy(cursor_surface);
        if (cursor_theme) wl_cursor_theme_destroy(cursor_theme);
        if (shm) wl_shm_destroy(shm);
        if (constraints) zwp_pointer_constraints_v1_destroy(constraints);
        if (relative_manager) zwp_relative_pointer_manager_v1_destroy(relative_manager);
        if (pointer) wl_pointer_destroy(pointer);
        if (keyboard) wl_keyboard_destroy(keyboard);
        if (seat) wl_seat_destroy(seat);
        if (compositor) wl_compositor_destroy(compositor);
        if (registry) wl_registry_destroy(registry);
        if (display)
        {
            wl_display_flush(display);
            wl_display_disconnect(display);
        }
        if (xkb_state) xkb_state_unref(xkb_state);
        if (xkb_keymap) xkb_keymap_unref(xkb_keymap);
        if (xkb_context) xkb_context_unref(xkb_context);

        event_wake.destroy();
    }

    void WaylandBackend::configureSize(int width, int height)
    {
        const bool constrained = maximized || tiled;
        // An unset size lets the client choose. A compositor may also suggest
        // an older size when leaving fullscreen after a client-side resize.
        if (configured_fullscreen && !fullscreen && !constrained)
        {
            width = windowed_size.x;
            height = windowed_size.y;
        }
        configured_fullscreen = fullscreen;
        if (width <= 0 || height <= 0)
        {
            return;
        }
        if (!fullscreen && !constrained)
        {
            windowed_size = int32x2(width, height);
        }
        if (width != size[0] || height != size[1])
        {
            size[0] = width;
            size[1] = height;
            pending_resize = true;
            requestRefresh();
        }
    }

    void WaylandBackend::toggleFullscreen()
    {
#if defined(MANGO_HAS_LIBDECOR)
        if (libdecor_frame)
        {
            if (fullscreen)
            {
                libdecor_frame_unset_fullscreen(libdecor_frame);
                fullscreen = false;
            }
            else
            {
                libdecor_frame_set_fullscreen(libdecor_frame, nullptr);
                fullscreen = true;
            }

            requestRefresh();
            return;
        }
#endif

        if (!xdg_toplevel)
        {
            return;
        }

        if (fullscreen)
        {
            xdg_toplevel_unset_fullscreen(xdg_toplevel);
            fullscreen = false;
        }
        else
        {
            xdg_toplevel_set_fullscreen(xdg_toplevel, nullptr);
            fullscreen = true;
        }

        requestRefresh();
    }

    bool WaylandBackend::isFullscreen() const
    {
        return fullscreen;
    }

    void WaylandBackend::requestRefresh()
    {
        needs_redraw = true;
    }

    int32x2 WaylandBackend::getWindowSize() const
    {
        if (size[0] > 0 && size[1] > 0)
        {
            return int32x2(size[0], size[1]);
        }

        return int32x2(size[0], size[1]);
    }

    int32x2 WaylandBackend::getClientSize() const
    {
        return getWindowSize();
    }

    float WaylandBackend::getContentScale() const
    {
        const int32_t scale = buffer_scale > 0 ? buffer_scale : getPrimaryBufferScale();
        return float(std::max(scale, 1));
    }

    bool WaylandBackend::createWaylandWindow(int width, int height, const char* title)
    {
        if (!compositor)
        {
            return false;
        }

        surface = wl_compositor_create_surface(compositor);
        if (!surface)
        {
            return false;
        }

        if (width > 0 && height > 0)
        {
            size[0] = width;
            size[1] = height;
        }

        bool used_libdecor = false;

#if defined(MANGO_HAS_LIBDECOR)
        // CSD only when the compositor does not offer server-side decorations.
        // Loading libdecor pulls in GTK on typical distros; skip that on Hyprland/KWin/Sway.
        if (!decoration_manager)
        {
            libdecor_context = libdecor_new(display, &s_libdecor_interface);
            if (libdecor_context)
            {
                libdecor_frame = libdecor_decorate(libdecor_context, surface, &s_libdecor_frame_interface, this);
                if (libdecor_frame)
                {
                    libdecor_frame_set_app_id(libdecor_frame, "mango");
                    libdecor_frame_set_title(libdecor_frame, title);
                    libdecor_frame_map(libdecor_frame);
                    used_libdecor = true;
                }
                else
                {
                    libdecor_unref(libdecor_context);
                    libdecor_context = nullptr;
                }
            }
        }
#endif

        if (!used_libdecor)
        {
            if (!xdg_wm_base)
            {
                return false;
            }

            xdg_surface = xdg_wm_base_get_xdg_surface(xdg_wm_base, surface);
            if (!xdg_surface)
            {
                return false;
            }

            xdg_surface_add_listener(xdg_surface, &s_xdg_surface_listener, this);

            xdg_toplevel = xdg_surface_get_toplevel(xdg_surface);
            if (!xdg_toplevel)
            {
                return false;
            }

            xdg_toplevel_add_listener(xdg_toplevel, &s_xdg_toplevel_listener, this);
            xdg_toplevel_set_title(xdg_toplevel, title);
            xdg_toplevel_set_app_id(xdg_toplevel, "mango");

            if (decoration_manager)
            {
                toplevel_decoration = zxdg_decoration_manager_v1_get_toplevel_decoration(
                    decoration_manager, xdg_toplevel);
                if (toplevel_decoration)
                {
                    zxdg_toplevel_decoration_v1_add_listener(
                        toplevel_decoration, &s_xdg_decoration_listener, this);
                    zxdg_toplevel_decoration_v1_set_mode(
                        toplevel_decoration, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
                }
            }

            wl_surface_commit(surface);
        }

        configured = false;
        while (!configured)
        {
            if (wl_display_dispatch(display) < 0)
            {
                return false;
            }
        }

        syncSurfaceScale();
        syncOpaqueRegion();
        return true;
    }

    void WaylandBackend::syncSurfaceScale()
    {
        const int32_t scale = getPrimaryBufferScale();
        if (!surface || scale <= 0 || buffer_scale == scale)
        {
            return;
        }

        buffer_scale = scale;
        wl_surface_set_buffer_scale(surface, buffer_scale);
        updateCursor();
    }

    void WaylandBackend::syncOpaqueRegion()
    {
        // Wayland compositors blend using buffer alpha.
        // Mark the full surface opaque so non-0xff alpha
        // does not show the desktop through the window.
        if (!surface || !compositor || size[0] <= 0 || size[1] <= 0)
        {
            return;
        }

        struct wl_region* region = wl_compositor_create_region(compositor);
        if (!region)
        {
            return;
        }

        wl_region_add(region, 0, 0, size[0], size[1]);
        wl_surface_set_opaque_region(surface, region);
        wl_region_destroy(region);

        if (display)
        {
            wl_display_flush(display);
        }
    }

    void WaylandBackend::syncGraphicsSurfaceFromResize()
    {
        syncGraphicsSurface();
    }

    void WaylandBackend::dispatchPendingResize()
    {
        if (!owner || busy || !pending_resize)
        {
            return;
        }

        pending_resize = false;

        if (size[0] <= 0 || size[1] <= 0)
        {
            return;
        }

        syncSurfaceScale();
        syncGraphicsSurfaceFromResize();
        syncOpaqueRegion();
        owner->onResize(size[0], size[1]);
        owner->invalidate();
    }

    void WaylandBackend::processEvents()
    {
        while (wl_display_prepare_read(display) != 0)
        {
            wl_display_dispatch_pending(display);
        }

        if (wl_display_read_events(display) < 0)
        {
            if (EventLoop* loop = window_peers::activeEventLoop())
            {
                loop->quit();
            }
            return;
        }

        wl_display_dispatch_pending(display);
        wl_display_flush(display);
    }

    // -----------------------------------------------------------------------
    // WaylandBackend factory
    // -----------------------------------------------------------------------

    std::unique_ptr<WindowBackend> createWaylandBackend(Window* window, int width, int height, u32 flags, const char* title)
    {
        MANGO_UNREFERENCED(title);
        auto backend = std::make_unique<WaylandBackend>(width, height, flags);
        backend->owner = window;
        window_peers::registerBackend(backend.get());
        return backend;
    }

    // -----------------------------------------------------------------------
    // Wayland screen queries (dispatched from Window::getScreen*)
    // -----------------------------------------------------------------------

    int queryWaylandScreenCount()
    {
        return int(collectWaylandScreenSizes().size());
    }

    int32x2 queryWaylandScreenSize(int index)
    {
        const std::vector<math::int32x2> sizes = collectWaylandScreenSizes();
        if (sizes.empty())
        {
            return int32x2(0, 0);
        }

        index = std::max(index, 0);
        index = std::min(index, int(sizes.size()) - 1);
        return sizes[index];
    }

    // -----------------------------------------------------------------------
    // WaylandBackend (window operations + event loop)
    // -----------------------------------------------------------------------

    void WaylandBackend::setWindowPosition(int x, int y)
    {
        MANGO_UNREFERENCED(x);
        MANGO_UNREFERENCED(y);
    }

    void WaylandBackend::setWindowSize(int width, int height)
    {
        if (width <= 0 || height <= 0)
        {
            return;
        }

        windowed_size = int32x2(width, height);
        if (fullscreen || configured_fullscreen)
        {
            return;
        }
        size[0] = width;
        size[1] = height;
        pending_resize = true;
#if defined(MANGO_HAS_LIBDECOR)
        // Keep the frame geometry in sync with client-initiated resizes too.
        if (libdecor_frame)
        {
            auto* state = libdecor_state_new(width, height);
            libdecor_frame_commit(libdecor_frame, state, nullptr);
            libdecor_state_free(state);
        }
#endif
        syncGraphicsSurfaceFromResize();
        requestRefresh();
    }

    void WaylandBackend::setTitle(const std::string& title)
    {
#if defined(MANGO_HAS_LIBDECOR)
        if (libdecor_frame && display)
        {
            libdecor_frame_set_title(libdecor_frame, title.c_str());
            wl_display_flush(display);
            return;
        }
#endif

        if (xdg_toplevel && display)
        {
            xdg_toplevel_set_title(xdg_toplevel, title.c_str());
            wl_display_flush(display);
        }
    }

    bool WaylandBackend::captureMouse(bool enable)
    {
        // wl_pointer keeps an implicit grab until the last button is released.
        return !enable || buttons_down != 0;
    }

    bool WaylandBackend::supportsPointerLock() const
    {
        return constraints && relative_manager && pointer;
    }

    void WaylandBackend::beginPointerLock()
    {
        static const zwp_locked_pointer_v1_listener locked_listener {
            [](void* data, zwp_locked_pointer_v1*) {
                auto* backend = static_cast<WaylandBackend*>(data);
                backend->pointerLocked();
                backend->updateCursor();
            },
            [](void* data, zwp_locked_pointer_v1*) {
                static_cast<WaylandBackend*>(data)->unlockPointer(PointerLockReason::Lost);
            }
        };
        static const zwp_relative_pointer_v1_listener motion_listener {
            [](void* data, zwp_relative_pointer_v1*, uint32_t, uint32_t,
               wl_fixed_t, wl_fixed_t, wl_fixed_t dx, wl_fixed_t dy) {
                auto* backend = static_cast<WaylandBackend*>(data);
                if (backend->owner->isPointerLocked())
                    backend->owner->onMouseRelative(wl_fixed_to_double(dx), wl_fixed_to_double(dy));
            }
        };
        if (!keyboard_focused)
        {
            unlockPointer(PointerLockReason::Denied);
            return;
        }
        lock = zwp_pointer_constraints_v1_lock_pointer(constraints, surface, pointer, nullptr,
            ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_ONESHOT);
        relative = zwp_relative_pointer_manager_v1_get_relative_pointer(relative_manager, pointer);
        zwp_locked_pointer_v1_add_listener(lock, &locked_listener, this);
        zwp_relative_pointer_v1_add_listener(relative, &motion_listener, this);
    }

    void WaylandBackend::endPointerLock()
    {
        if (lock) zwp_locked_pointer_v1_destroy(lock);
        if (relative) zwp_relative_pointer_v1_destroy(relative);
        lock = nullptr;
        relative = nullptr;
    }

    void WaylandBackend::updateCursor()
    {
        if (!pointer || !pointer_focused)
        {
            return;
        }

        // Only the most recent pointer-enter serial is valid for this surface.
        if (!showCursor())
        {
            wl_pointer_set_cursor(pointer, pointer_enter_serial, nullptr, 0, 0);
            wl_display_flush(display);
            return;
        }
        if (!shm)
        {
            return;
        }

        const int scale = std::max(1, buffer_scale);
        if (!cursor_theme || cursor_scale != scale)
        {
            if (cursor_theme) wl_cursor_theme_destroy(cursor_theme);
            const char* size = std::getenv("XCURSOR_SIZE");
            const long pixels = size ? std::strtol(size, nullptr, 10) : 0;
            const int logical = pixels > 0 && pixels <= 512 ? int(pixels) : 24;
            cursor_theme = wl_cursor_theme_load(std::getenv("XCURSOR_THEME"), logical * scale, shm);
            cursor_scale = scale;
        }
        if (!cursor_theme)
        {
            return;
        }

        wl_cursor* arrow = wl_cursor_theme_get_cursor(cursor_theme, "left_ptr");
        if (!arrow) arrow = wl_cursor_theme_get_cursor(cursor_theme, "default");
        if (!arrow || !arrow->image_count)
        {
            return;
        }

        wl_cursor_image* image = arrow->images[0];
        wl_buffer* buffer = wl_cursor_image_get_buffer(image);
        if (!cursor_surface) cursor_surface = wl_compositor_create_surface(compositor);
        if (buffer && cursor_surface)
        {
            // Themes can return a fixed size that is not divisible by the output scale.
            const int factor = image->width % scale || image->height % scale ? 1 : scale;
            wl_pointer_set_cursor(pointer, pointer_enter_serial, cursor_surface,
                                  image->hotspot_x / factor, image->hotspot_y / factor);
            wl_surface_set_buffer_scale(cursor_surface, factor);
            wl_surface_attach(cursor_surface, buffer, 0, 0);
            wl_surface_damage(cursor_surface, 0, 0, image->width, image->height);
            wl_surface_commit(cursor_surface);
            wl_display_flush(display);
        }
    }

    void WaylandBackend::setVisible(bool enable)
    {
        if (!surface || !display)
        {
            return;
        }

        if (enable)
        {
            wl_surface_commit(surface);
            wl_display_flush(display);
        }
    }

    int32x2 WaylandBackend::getCursorPosition() const
    {
        return int32x2(cursor[0], cursor[1]);
    }

    bool WaylandBackend::isKeyPressed(Keycode code) const
    {
        switch (code)
        {
            case KEYCODE_SHIFT:
                return isKeyPressed(KEYCODE_LEFT_SHIFT) || isKeyPressed(KEYCODE_RIGHT_SHIFT);

            case KEYCODE_CONTROL:
                return isKeyPressed(KEYCODE_LEFT_CONTROL) || isKeyPressed(KEYCODE_RIGHT_CONTROL);

            default:
                break;
        }

        if (!keyboard_focused)
        {
            return false;
        }

        const int idx = int(code);
        if (idx <= 0 || idx >= 256)
        {
            return false;
        }

        return key_pressed[idx];
    }

    double WaylandBackend::getDisplayRefreshRate() const
    {
        return queryWaylandRefreshRate();
    }

    void WaylandBackend::wakeEventLoop()
    {
        event_wake.signal();
    }

    int WaylandBackend::eventFileDescriptor() const
    {
        return display ? wl_display_get_fd(display) : -1;
    }

    int WaylandBackend::wakeFileDescriptor() const
    {
        return event_wake.readFd();
    }

    void WaylandBackend::drainPendingEvents()
    {
        event_wake.drain();

        if (!display)
        {
            return;
        }

        wl_display_dispatch_pending(display);

        if (pending_resize && !busy)
        {
            dispatchPendingResize();
        }
    }

    void WaylandBackend::beforePresent()
    {
        // wl_surface opaque region is double-buffered and must be set before each
        // attach/commit (EGL swap / Vulkan present), not only on configure/resize.
        syncOpaqueRegion();
    }

    void WaylandBackend::runEventLoop()
    {
        EventLoop* loop = window_peers::activeEventLoop();
        if (!loop)
        {
            return;
        }

        processEvents();
        syncSurfaceScale();
        syncGraphicsSurfaceFromResize();

        if (!busy)
        {
            dispatchPendingResize();
            loop->dispatchFrames();
        }

        while (loop->isRunning())
        {
            // Snapshot live Wayland backends so prepare_read/poll/read covers every
            // wl_display while secondary windows share this loop.
            std::vector<WaylandBackend*> backends;
            window_peers::forEach([](WindowBackend* backend, void* user)
            {
                auto* wl = dynamic_cast<WaylandBackend*>(backend);
                if (wl && wl->display)
                {
                    static_cast<std::vector<WaylandBackend*>*>(user)->push_back(wl);
                }
            }, &backends);

            if (backends.empty())
            {
                backends.push_back(this);
            }

            // Canonical Wayland pattern across all displays: prepare_read, flush, poll,
            // then read_events or cancel_read.
            for (WaylandBackend* wl : backends)
            {
                while (wl_display_prepare_read(wl->display) != 0)
                {
                    wl_display_dispatch_pending(wl->display);
                }
                wl_display_flush(wl->display);
            }

            const u32 timeout = loop->computeWaitTimeoutMs(Time::us());
            const int wait_ms = (timeout == EventLoopState::WAIT_INFINITE) ? 100 : int(timeout);

            std::vector<pollfd> pfds;
            std::vector<int> display_pfd_index(backends.size(), -1);
            pfds.reserve(backends.size() * 2);
            for (size_t i = 0; i < backends.size(); ++i)
            {
                display_pfd_index[i] = int(pfds.size());
                pfds.push_back({ wl_display_get_fd(backends[i]->display), POLLIN, 0 });
                const int wake = backends[i]->event_wake.readFd();
                if (wake >= 0)
                {
                    pfds.push_back({ wake, POLLIN, 0 });
                }
            }

            const int poll_result = ::poll(pfds.data(), pfds.size(), wait_ms);

            for (size_t i = 0; i < backends.size(); ++i)
            {
                const bool readable = poll_result > 0 &&
                    display_pfd_index[i] >= 0 &&
                    (pfds[size_t(display_pfd_index[i])].revents & POLLIN);

                if (readable)
                {
                    if (wl_display_read_events(backends[i]->display) < 0)
                    {
                        if (backends[i] == this)
                        {
                            loop->quit();
                        }
                    }
                }
                else
                {
                    // timeout (frame due), wake-only, or error: abandon the read we announced
                    wl_display_cancel_read(backends[i]->display);
                }

                backends[i]->event_wake.drain();
            }

            if (!loop->isRunning())
            {
                break;
            }

            for (WaylandBackend* wl : backends)
            {
                wl_display_dispatch_pending(wl->display);
                if (wl->pending_resize && !wl->busy)
                {
                    wl->dispatchPendingResize();
                }
            }

            owner->syncDisplayRefreshRate();

            if (!busy)
            {
                loop->dispatchFrames();
            }
        }
    }

} // namespace mango

#include "../window_registry.hpp"
MANGO_REGISTER_WINDOW_BACKEND(Wayland, createWaylandBackend);
