/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2025 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/core/configure.hpp>
#include <mango/core/exception.hpp>
#include <mango/core/string.hpp>
#include <mango/core/system.hpp>
#include <mango/core/timer.hpp>

#include "xlib_window.hpp"
#include "../window_peers.hpp"
#include <mango/window/event_loop.hpp>

#include <cstdint>
#include <cstring>
#include <vector>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <poll.h>
#include <X11/extensions/Xrandr.h>
#ifdef MANGO_HAS_XI2
#include <X11/extensions/XInput2.h>
#endif

namespace
{
    using namespace mango;
    using namespace mango::filesystem;

    double queryXlibRefreshRate(Display* dpy, ::Window win)
    {
        int event_base, error_base;
        if (!XRRQueryExtension(dpy, &event_base, &error_base))
        {
            return 0.0;
        }

        XRRScreenResources* resources = XRRGetScreenResourcesCurrent(dpy, win);
        if (!resources)
        {
            return 0.0;
        }

        double refresh = 0.0;

        ::Window root;
        int x, y;
        unsigned width, height, border, depth;
        if (XGetGeometry(dpy, win, &root, &x, &y, &width, &height, &border, &depth))
        {
            int root_x, root_y;
            ::Window child;
            if (XTranslateCoordinates(dpy, win, root, int(width / 2), int(height / 2), &root_x, &root_y, &child))
            {
                RROutput chosen = None;

                for (int i = 0; i < resources->noutput; ++i)
                {
                    XRROutputInfo* output = XRRGetOutputInfo(dpy, resources, resources->outputs[i]);
                    if (!output || output->connection != RR_Connected)
                    {
                        XRRFreeOutputInfo(output);
                        continue;
                    }

                    bool matched = false;

                    for (int j = 0; j < output->ncrtc; ++j)
                    {
                        XRRCrtcInfo* crtc = XRRGetCrtcInfo(dpy, resources, output->crtcs[j]);
                        if (!crtc || crtc->mode == None)
                        {
                            XRRFreeCrtcInfo(crtc);
                            continue;
                        }

                        if (root_x >= crtc->x && root_x < int(crtc->x + crtc->width) &&
                            root_y >= crtc->y && root_y < int(crtc->y + crtc->height))
                        {
                            chosen = resources->outputs[i];
                            matched = true;
                        }

                        XRRFreeCrtcInfo(crtc);
                        if (matched)
                        {
                            break;
                        }
                    }

                    XRRFreeOutputInfo(output);
                    if (matched)
                    {
                        break;
                    }
                }

                if (chosen == None)
                {
                    chosen = XRRGetOutputPrimary(dpy, root);
                }

                if (chosen != None)
                {
                    XRROutputInfo* output = XRRGetOutputInfo(dpy, resources, chosen);
                    if (output && output->crtc != None)
                    {
                        XRRCrtcInfo* crtc = XRRGetCrtcInfo(dpy, resources, output->crtc);
                        if (crtc && crtc->mode != None)
                        {
                            for (int i = 0; i < resources->nmode; ++i)
                            {
                                const XRRModeInfo& mode = resources->modes[i];
                                if (mode.id == crtc->mode)
                                {
                                    if (mode.hTotal > 0 && mode.vTotal > 0)
                                    {
                                        refresh = double(mode.dotClock) / double(mode.hTotal * mode.vTotal);
                                    }
                                    break;
                                }
                            }
                        }
                        XRRFreeCrtcInfo(crtc);
                    }
                    XRRFreeOutputInfo(output);
                }
            }
        }

        XRRFreeScreenResources(resources);
        return refresh;
    }

#define TR(a, b) case a: code = b; break

    Keycode translateKeySym(KeySym symbol)
    {
        Keycode code;

        switch (symbol)
        {
            TR(XK_Escape,         KEYCODE_ESC);
            TR(XK_0,              KEYCODE_0);
            TR(XK_1,              KEYCODE_1);
            TR(XK_2,              KEYCODE_2);
            TR(XK_3,              KEYCODE_3);
            TR(XK_4,              KEYCODE_4);
            TR(XK_5,              KEYCODE_5);
            TR(XK_6,              KEYCODE_6);
            TR(XK_7,              KEYCODE_7);
            TR(XK_8,              KEYCODE_8);
            TR(XK_9,              KEYCODE_9);
            TR(XK_a,              KEYCODE_A);
            TR(XK_b,              KEYCODE_B);
            TR(XK_c,              KEYCODE_C);
            TR(XK_d,              KEYCODE_D);
            TR(XK_e,              KEYCODE_E);
            TR(XK_f,              KEYCODE_F);
            TR(XK_g,              KEYCODE_G);
            TR(XK_h,              KEYCODE_H);
            TR(XK_i,              KEYCODE_I);
            TR(XK_j,              KEYCODE_J);
            TR(XK_k,              KEYCODE_K);
            TR(XK_l,              KEYCODE_L);
            TR(XK_m,              KEYCODE_M);
            TR(XK_n,              KEYCODE_N);
            TR(XK_o,              KEYCODE_O);
            TR(XK_p,              KEYCODE_P);
            TR(XK_q,              KEYCODE_Q);
            TR(XK_r,              KEYCODE_R);
            TR(XK_s,              KEYCODE_S);
            TR(XK_t,              KEYCODE_T);
            TR(XK_u,              KEYCODE_U);
            TR(XK_v,              KEYCODE_V);
            TR(XK_w,              KEYCODE_W);
            TR(XK_x,              KEYCODE_X);
            TR(XK_y,              KEYCODE_Y);
            TR(XK_z,              KEYCODE_Z);
            TR(XK_A,              KEYCODE_A);
            TR(XK_B,              KEYCODE_B);
            TR(XK_C,              KEYCODE_C);
            TR(XK_D,              KEYCODE_D);
            TR(XK_E,              KEYCODE_E);
            TR(XK_F,              KEYCODE_F);
            TR(XK_G,              KEYCODE_G);
            TR(XK_H,              KEYCODE_H);
            TR(XK_I,              KEYCODE_I);
            TR(XK_J,              KEYCODE_J);
            TR(XK_K,              KEYCODE_K);
            TR(XK_L,              KEYCODE_L);
            TR(XK_M,              KEYCODE_M);
            TR(XK_N,              KEYCODE_N);
            TR(XK_O,              KEYCODE_O);
            TR(XK_P,              KEYCODE_P);
            TR(XK_Q,              KEYCODE_Q);
            TR(XK_R,              KEYCODE_R);
            TR(XK_S,              KEYCODE_S);
            TR(XK_T,              KEYCODE_T);
            TR(XK_U,              KEYCODE_U);
            TR(XK_V,              KEYCODE_V);
            TR(XK_W,              KEYCODE_W);
            TR(XK_X,              KEYCODE_X);
            TR(XK_Y,              KEYCODE_Y);
            TR(XK_Z,              KEYCODE_Z);
            TR(XK_F1,             KEYCODE_F1);
            TR(XK_F2,             KEYCODE_F2);
            TR(XK_F3,             KEYCODE_F3);
            TR(XK_F4,             KEYCODE_F4);
            TR(XK_F5,             KEYCODE_F5);
            TR(XK_F6,             KEYCODE_F6);
            TR(XK_F7,             KEYCODE_F7);
            TR(XK_F8,             KEYCODE_F8);
            TR(XK_F9,             KEYCODE_F9);
            TR(XK_F10,            KEYCODE_F10);
            TR(XK_F11,            KEYCODE_F11);
            TR(XK_F12,            KEYCODE_F12);
            TR(XK_BackSpace,      KEYCODE_BACKSPACE);
            TR(XK_Tab,            KEYCODE_TAB);
            TR(XK_Return,         KEYCODE_RETURN);
            TR(XK_Alt_L,          KEYCODE_LEFT_ALT);
            TR(XK_Alt_R,          KEYCODE_RIGHT_ALT);
            TR(XK_space,          KEYCODE_SPACE);
            TR(XK_slash,          KEYCODE_SLASH);
            TR(XK_Caps_Lock,      KEYCODE_CAPS_LOCK);
            TR(XK_Page_Up,        KEYCODE_PAGE_UP);
            TR(XK_Page_Down,      KEYCODE_PAGE_DOWN);
            TR(XK_Insert,         KEYCODE_INSERT);
            TR(XK_Delete,         KEYCODE_DELETE);
            TR(XK_Home,           KEYCODE_HOME);
            TR(XK_End,            KEYCODE_END);
            TR(XK_Left,           KEYCODE_LEFT);
            TR(XK_Right,          KEYCODE_RIGHT);
            TR(XK_Up,             KEYCODE_UP);
            TR(XK_Down,           KEYCODE_DOWN);
            TR(XK_Print,          KEYCODE_PRINT_SCREEN);
            TR(XK_Scroll_Lock,    KEYCODE_SCROLL_LOCK);
            TR(XK_KP_0,           KEYCODE_NUMPAD0);
            TR(XK_KP_1,           KEYCODE_NUMPAD1);
            TR(XK_KP_2,           KEYCODE_NUMPAD2);
            TR(XK_KP_3,           KEYCODE_NUMPAD3);
            TR(XK_KP_4,           KEYCODE_NUMPAD4);
            TR(XK_KP_5,           KEYCODE_NUMPAD5);
            TR(XK_KP_6,           KEYCODE_NUMPAD6);
            TR(XK_KP_7,           KEYCODE_NUMPAD7);
            TR(XK_KP_8,           KEYCODE_NUMPAD8);
            TR(XK_KP_9,           KEYCODE_NUMPAD9);
            TR(XK_Num_Lock,       KEYCODE_NUMLOCK);
            TR(XK_KP_Divide,      KEYCODE_DIVIDE);
            TR(XK_KP_Multiply,    KEYCODE_MULTIPLY);
            TR(XK_KP_Subtract,    KEYCODE_SUBTRACT);
            TR(XK_KP_Add,         KEYCODE_ADDITION);
            TR(XK_KP_Enter,       KEYCODE_ENTER);
            TR(XK_KP_Decimal,     KEYCODE_DECIMAL);
            TR(XK_Shift_L,        KEYCODE_LEFT_SHIFT);
            TR(XK_Shift_R,        KEYCODE_RIGHT_SHIFT);
            TR(XK_Control_L,      KEYCODE_LEFT_CONTROL);
            TR(XK_Control_R,      KEYCODE_RIGHT_CONTROL);

            default:
                code = KEYCODE_NONE;
                break;
        }

        return code;
    }

    Keycode translateEventToKeycode(XEvent* xe)
    {
        // Index 0 = unshifted keysym — Keycode identity must not depend on modifiers.
        return translateKeySym(XLookupKeysym(reinterpret_cast<XKeyEvent*>(xe), 0));
    }

#undef TR

    u32 translateKeyMask(int state)
    {
        u32 mask = 0;
        if (state & ControlMask) mask |= KEYMASK_CONTROL;
        if (state & ShiftMask  ) mask |= KEYMASK_SHIFT;
        if (state & Mod4Mask   ) mask |= KEYMASK_SUPER;
        //if (state & xxxxxxxxxxx) mask |= KEYMASK_MENU;
        return mask;
    }

    void setKeyPressed(XlibBackend* window, Keycode code, bool pressed)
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

    void clearKeyState(XlibBackend* window)
    {
        if (!window)
        {
            return;
        }

        window->keyboard_focused = false;
        std::memset(window->key_pressed, 0, sizeof(window->key_pressed));
    }

    // One-shot server query on focus-in (keys may already be held). Not used per-frame.
    void syncKeyStateFromServer(XlibBackend* window)
    {
        if (!window || !window->display)
        {
            return;
        }

        std::memset(window->key_pressed, 0, sizeof(window->key_pressed));

        char keys[32];
        XQueryKeymap(window->x11Display(), keys);

        const int min_keycode = 8;
        const int max_keycode = 255;
        for (int kc = min_keycode; kc <= max_keycode; ++kc)
        {
            if ((keys[kc / 8] & (1 << (kc % 8))) == 0)
            {
                continue;
            }

            // Group 0, level 0 — physical identity, independent of modifiers.
            const KeySym sym = XkbKeycodeToKeysym(window->x11Display(), KeyCode(kc), 0, 0);
            if (sym != NoSymbol)
            {
                setKeyPressed(window, translateKeySym(sym), true);
            }
        }
    }

    MouseButton translateButton(int value)
    {
        MouseButton button = MOUSEBUTTON_MIDDLE;
        switch (value)
        {
            case 1: button = MOUSEBUTTON_LEFT; break;
            case 2: button = MOUSEBUTTON_MIDDLE; break;
            case 3: button = MOUSEBUTTON_RIGHT; break;
            case 4: button = MOUSEBUTTON_WHEEL; break; // wheel up
            case 5: button = MOUSEBUTTON_WHEEL; break; // wheel down
        }
        return button;
    }

    // -----------------------------------------------------------------------
    // Xdnd
    // -----------------------------------------------------------------------

    struct x11Prop
    {
        unsigned char* data;
        int format, count;
        Atom type;
    };

    void ReadProperty(x11Prop* p, Display* disp, ::Window w, Atom prop)
    {
        unsigned char* ret = NULL;
        Atom type;
        int fmt;
        unsigned long count;
        unsigned long bytes_left;
        int bytes_fetch = 0;

        do {
            if (ret != 0)
                XFree(ret);
            XGetWindowProperty(disp, w, prop, 0, bytes_fetch, False, AnyPropertyType, &type, &fmt, &count, &bytes_left, &ret);
            bytes_fetch += bytes_left;
        } while (bytes_left != 0);

        p->data = ret;
        p->format = fmt;
        p->count = count;
        p->type = type;
    }

    Atom PickTarget(::Display* disp, Atom list[], int list_count)
    {
        Atom request = None;
        char *name;
        int i;
        for (i = 0; i < list_count && request == None; i++) {
            name = XGetAtomName(disp, list[i]);
            if (strcmp("text/uri-list", name)==0)
                request = list[i];
            XFree(name);
        }
        return request;
    }

    Atom PickTargetFromAtoms(::Display* disp, Atom a0, Atom a1, Atom a2)
    {
        int count = 0;
        Atom atom[3];
        if (a0 != None) atom[count++] = a0;
        if (a1 != None) atom[count++] = a1;
        if (a2 != None) atom[count++] = a2;
        return PickTarget(disp, atom, count);
    }

    char* uri_to_local(char* uri)
    {
        if (memcmp(uri,"file:/", 6) == 0)
        {
            uri += 6; // local file
        }
        else if (strstr(uri, ":/") != nullptr)
        {
            return nullptr; // wrong scheme
        }

        bool local = uri[0] != '/' || (uri[0] != '\0' && uri[1] == '/');

        // is a hostname?
        if (!local && uri[0] == '/' && uri[2] != '/')
        {
            // transform network filename into local filename
            char* hostname_end = strchr(uri + 1, '/');
            if (hostname_end != nullptr)
            {
                char hostname[257];
                if (::gethostname(hostname, 255) == 0)
                {
                    hostname[256] = '\0';
                    if (memcmp(uri + 1, hostname, hostname_end - (uri + 1)) == 0)
                    {
                        uri = hostname_end + 1;
                        local = true;
                    }
                }
            }
        }

        char* file = nullptr;

        if (local)
        {
            file = uri;
            if (uri[1] == '/')
            {
                file++;
            }
            else
            {
                file--;
            }
        }

        return file;
    }

    inline
    char hex_to_char(char s)
    {
        char c;

        if (s >= '0' && s <= '9') c = s - '0';
        else if (s >= 'A' && s <= 'F') c = s - 'A' + 10;
        else if (s >= 'a' && s <= 'f') c = s - 'a' + 10;
        else c = 0;

        return c;
    }

    std::string uri_decode(const std::string& s)
    {
        const char* p = s.c_str();

        std::string result;

        for (auto length = s.length(); length > 0; )
        {
            const char c = p[0];
            if (c == '%' && length > 2)
            {
                char x = hex_to_char(p[1]) << 4;
                x |= hex_to_char(p[2]);
                if (x)
                {
                    result.push_back(x);
                    length -= 3;
                    p += 3;
                    continue;
                }
            }

            result.push_back(c);
            --length;
            ++p;
        }

        return result;
    }

    void dispatchOnDrop(mango::Window* window, x11Prop& p)
    {
        FileIndex dropped;

        bool expect_lf = false;
        char* start = nullptr;
        char* scan = (char*)p.data;
        int length = 0;

        while (p.count--)
        {
            if (!expect_lf)
            {
                if (*scan == 0x0d)
                {
                    expect_lf = true;
                }

                if (start == nullptr)
                {
                    start = scan;
                    length = 0;
                }

                length++;
            }
            else
            {
                if (*scan == 0x0a && length > 0)
                {
                    std::vector<char> uri(length--);
                    memcpy(uri.data(), start, length);
                    uri[length] = '\0';

                    char* fn = uri_to_local(uri.data());
                    if (fn)
                    {
                        // decode HTML/URI encoded string to text
                        std::string filename = uri_decode(fn);

                        int fd = ::open(filename.c_str(), O_RDONLY);
                        if (fd >= 0)
                        {
                            struct stat s;
                            if (::fstat(fd, &s) == 0)
                            {
                                if ((s.st_mode & S_IFDIR) == 0)
                                {
                                    // file
                                    u64 filesize = u64(s.st_size);
                                    dropped.emplace(filename, filesize, 0);
                                }
                                else
                                {
                                    // folder
                                    dropped.emplace(filename + "/", 0, FileInfo::Directory);
                                }
                            }

                            ::close(fd);
                        }
                    }
                }

                expect_lf = false;
                start = nullptr;
            }

            scan++;
        }

        if (!dropped.empty())
        {
            window->onDropFiles(dropped);
        }
    }

} // namespace

namespace mango
{
    using namespace mango::math;

    // -----------------------------------------------------------------------
    // XlibBackend
    // -----------------------------------------------------------------------

    XlibBackend::XlibBackend()
    {
        event_wake.create();

        display = XOpenDisplay(NULL);
        if (!display)
        {
            MANGO_EXCEPTION("[XlibBackend] XOpenDisplay() failed.");
        }

        // Prefer real KeyRelease events instead of synthetic release/press pairs
        // for auto-repeat (reduces sticky-key bugs in the event filter).
        Bool detectable = False;
        XkbSetDetectableAutoRepeat(x11Display(), True, &detectable);
        detectable_autorepeat = (detectable == True);
    }

    XlibBackend::~XlibBackend()
    {
        Display* dpy = x11Display();
        if (dpy)
        {
            ::Window win = x11Window();
            if (win)
            {
                XDestroyWindow(dpy, win);
                window = 0;
            }

            if (x11_colormap)
            {
                XFreeColormap(dpy, x11_colormap);
                x11_colormap = 0;
            }

            if (x11_icon)
            {
                XDestroyImage(x11_icon);
                x11_icon = NULL;
            }

            if (sync_counter)
            {
                XSyncDestroyCounter(dpy, sync_counter);
                sync_counter = 0;
            }

            XCloseDisplay(dpy);
            display = nullptr;
        }

        event_wake.destroy();
    }

    bool XlibBackend::init(int screen, int depth, Visual* visual, int width, int height, u32 flags, const char* title)
    {
        Display* dpy = x11Display();
        if (!dpy)
            return false;

        if (!visual)
        {
            XVisualInfo vinfo;
            if (!XMatchVisualInfo(dpy, screen, 24, TrueColor, &vinfo))
            {
                return false;
            }

            visual = vinfo.visual;
            depth = vinfo.depth;
        }

        visualid = XVisualIDFromVisual(visual);

        ::Window root = screen ? RootWindow(dpy, screen)
                               : DefaultRootWindow(dpy);

        x11_colormap = XCreateColormap(dpy, root, visual, AllocNone);
        x11_visual = visual;

        XSetWindowAttributes wa;

        wa.colormap          = x11_colormap;
        wa.background_pixmap = None ;
        wa.border_pixel      = 0;
        wa.event_mask        = ExposureMask |
                               FocusChangeMask |
                               KeyPressMask |
                               KeyReleaseMask |
                               ButtonPressMask |
                               ButtonReleaseMask |
                               PointerMotionMask |
                               StructureNotifyMask;

        if (width <= 0 || height <= 0)
        {
            width = DisplayWidth(dpy, screen) / 2;
            height = DisplayHeight(dpy, screen) / 2;
        }

        window = XCreateWindow(dpy, root,
            0, 0, width, height,
            0,
            depth, InputOutput, visual,
            CWBorderPixel | CWColormap | CWEventMask, &wa);

        ::Window win = x11Window();
        if (!win)
        {
            //printLine("[WindowContext] XCreateWindow failed.");
            return false;
        }

        size[0] = width;
        size[1] = height;

        if (flags & Window::DISABLE_RESIZE)
        {
            XSizeHints hints;

            //hints.flags = PPosition | PMinSize | PMaxSize;
            hints.flags = PMinSize | PMaxSize;
            //hints.x = 0;
            //hints.y = 0;
            hints.min_width = width;
            hints.max_width = width;
            hints.min_height = height;
            hints.max_height = height;
            XSetWMNormalHints(dpy, win, &hints);
            XClearWindow(dpy, win);
            XFlush(dpy);
        }

        // window close event atoms
        atom_protocols = XInternAtom(dpy, "WM_PROTOCOLS", False);
        atom_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);

        // Frame synchronization (_NET_WM_SYNC_REQUEST). Only enabled when the X server
        // has the SYNC extension. A 64-bit counter is created and its id published in
        // _NET_WM_SYNC_REQUEST_COUNTER; the compositor then sends a sync request before
        // each resize and waits for us to bump the counter once the matching frame is
        // drawn, so the window border never shows undefined content during a live resize.
        atom_sync_request = XInternAtom(dpy, "_NET_WM_SYNC_REQUEST", False);
        atom_sync_counter = XInternAtom(dpy, "_NET_WM_SYNC_REQUEST_COUNTER", False);

        int sync_event_base, sync_error_base, sync_major = 3, sync_minor = 1;
        if (XSyncQueryExtension(dpy, &sync_event_base, &sync_error_base) &&
            XSyncInitialize(dpy, &sync_major, &sync_minor))
        {
            XSyncIntToValue(&sync_value, 0);
            sync_counter = XSyncCreateCounter(dpy, sync_value);
            long counter_id = long(sync_counter);
            XChangeProperty(dpy, win, atom_sync_counter, XA_CARDINAL, 32,
                            PropModeReplace, (unsigned char*)&counter_id, 1);
            sync_supported = true;
        }

        // Advertise WM_DELETE_WINDOW, plus _NET_WM_SYNC_REQUEST when supported.
        Atom protocols[2] = { atom_delete, atom_sync_request };
        XSetWMProtocols(dpy, win, protocols, sync_supported ? 2 : 1);

        // fullscreen toggle atoms
        atom_state = XInternAtom(dpy, "_NET_WM_STATE", False);
        atom_fullscreen = XInternAtom(dpy, "_NET_WM_STATE_FULLSCREEN", False);

        // primary atom
        atom_primary = XInternAtom(dpy, "PRIMARY", False);

        // EWMH window title
        atom_net_wm_name = XInternAtom(dpy, "_NET_WM_NAME", False);
        atom_utf8_string = XInternAtom(dpy, "UTF8_STRING", False);

        // xdnd atoms
        atom_xdnd_Aware = XInternAtom(dpy, "XdndAware", False);
        atom_xdnd_Enter = XInternAtom(dpy, "XdndEnter", False);
        atom_xdnd_Position = XInternAtom(dpy, "XdndPosition", False);
        atom_xdnd_Status = XInternAtom(dpy, "XdndStatus", False);
        atom_xdnd_TypeList = XInternAtom(dpy, "XdndTypeList", False);
        atom_xdnd_ActionCopy = XInternAtom(dpy, "XdndActionCopy", False);
        atom_xdnd_Drop = XInternAtom(dpy, "XdndDrop", False);
        atom_xdnd_Finished = XInternAtom(dpy, "XdndFinished", False);
        atom_xdnd_Selection = XInternAtom(dpy, "XdndSelection", False);
        atom_xdnd_Leave = XInternAtom(dpy, "XdndLeave", False);

        unsigned char xdnd_version = 5;
        XChangeProperty(dpy, win, atom_xdnd_Aware, XA_ATOM, 32,
                        PropModeReplace, (unsigned char*)&xdnd_version, 1);

        XFlush(dpy);
        window_title = title ? title : "";
        XStoreName(dpy, win, window_title.c_str());
        if (atom_net_wm_name && atom_utf8_string)
        {
            XChangeProperty(dpy, win, atom_net_wm_name, atom_utf8_string, 8,
                PropModeReplace,
                reinterpret_cast<const unsigned char*>(window_title.data()),
                int(window_title.size()));
        }

        // NOTE: the window is created un-mapped (not visible). This is required by Vulkan
        // so that nothing is shown while the application configures itself; the caller
        // makes the window visible with setVisible(true). OpenGLWindow does this
        // automatically after onContextReady() when enterEventLoop() is called.

        int randr_event_base, randr_error_base;
        if (XRRQueryExtension(dpy, &randr_event_base, &randr_error_base))
        {
            XRRSelectInput(dpy, win, RRScreenChangeNotifyMask);
        }

        return true;
    }

    void XlibBackend::toggleFullscreen()
    {
        Display* dpy = x11Display();
        ::Window win = x11Window();

        if (!fullscreen)
        {
            windowed_size = getClientSize();
        }
        // Reparenting WMs can send the restored size, then subtract
        // decorations in a separate ConfigureNotify. Bound the correction
        // to the transition so it cannot undo a later interactive resize.
        restore_until = fullscreen && visibility == Visibility::Visible ? Time::ms() + 500 : 0;

        // Apply the initial state before mapping a withdrawn window.
        if (visibility != Visibility::Visible)
        {
            fullscreen = !fullscreen;
            XChangeProperty(dpy, win, atom_state, XA_ATOM, 32, PropModeReplace,
                reinterpret_cast<const unsigned char*>(&atom_fullscreen), fullscreen ? 1 : 0);
            return;
        }

        XEvent event;
        std::memset(&event, 0, sizeof(event));

        event.type = ClientMessage;
        event.xclient.window = win;
        event.xclient.message_type = atom_state;
        event.xclient.format = 32;
        event.xclient.data.l[0] = 2; // NET_WM_STATE_TOGGLE
        event.xclient.data.l[1] = atom_fullscreen;
        event.xclient.data.l[2] = 0; // no second property to toggle
        event.xclient.data.l[3] = 1; // source indication: application
        event.xclient.data.l[4] = 0; // unused

        // send the event to the root window
        XSendEvent(dpy, DefaultRootWindow(dpy),
            False, SubstructureRedirectMask | SubstructureNotifyMask, &event);

        XFlush(dpy);

        // Get window dimensions
        XWindowAttributes attributes;
        XGetWindowAttributes(dpy, win, &attributes);

        XEvent expose_event;
        std::memset(&expose_event, 0, sizeof(event));

        expose_event.type = Expose;
        expose_event.xexpose.window = win;
        expose_event.xexpose.x = 0;
        expose_event.xexpose.y = 0;
        expose_event.xexpose.width = attributes.width;
        expose_event.xexpose.height = attributes.height;
        expose_event.xexpose.count = 0;

        // Send Expose event (generates Window::onDraw callback)
        XSendEvent(dpy, win, False, NoEventMask, &expose_event);

        fullscreen = !fullscreen;
    }

    bool XlibBackend::isFullscreen() const
    {
        return fullscreen;
    }

    math::int32x2 XlibBackend::getWindowSize() const
    {
        // Use the ConfigureNotify-maintained cache. XGetWindowAttributes is a
        // synchronous roundtrip; OpenGLFramebuffer::present() calls this every
        // frame and that hitch is visible under a compositing WM in windowed mode.
        if (size[0] > 0 && size[1] > 0)
        {
            return int32x2(size[0], size[1]);
        }

        XWindowAttributes attributes;
        XGetWindowAttributes(x11Display(), x11Window(), &attributes);
        return int32x2(attributes.width, attributes.height);
    }

    math::int32x2 XlibBackend::getClientSize() const
    {
        return getWindowSize();
    }

    // -----------------------------------------------------------------------
    // XlibBackend factory
    // -----------------------------------------------------------------------

    std::unique_ptr<WindowBackend> createXlibBackend(Window* window, int width, int height, u32 flags, const char* title)
    {
        auto backend = std::make_unique<XlibBackend>();
        backend->owner = window;

        if (flags & Window::API_OPENGL)
        {
            // GLX and EGL must choose a visual before creating the window;
            // the GL context creation calls init() once the visual is known.
        }
        else
        {
            int screen = DefaultScreen(backend->x11Display());
            int depth = DefaultDepth(backend->x11Display(), screen);
            if (!backend->init(screen, depth, nullptr, width, height, flags, title))
            {
                return nullptr;
            }
        }

        window_peers::registerBackend(backend.get());
        return backend;
    }

    // -----------------------------------------------------------------------
    // Xlib screen queries (dispatched from Window::getScreen*)
    // -----------------------------------------------------------------------

    int queryXlibScreenCount()
    {
        Display* display = XOpenDisplay(NULL);
        if (!display)
        {
            MANGO_EXCEPTION("[Window] XOpenDisplay() failed.");
        }

        int count = ScreenCount(display);

        XCloseDisplay(display);

        return count;
    }

    int32x2 queryXlibScreenSize(int index)
    {
        Display* display = XOpenDisplay(NULL);
        if (!display)
        {
            MANGO_EXCEPTION("[Window] XOpenDisplay() failed.");
        }

        int count = ScreenCount(display);

        index = std::max(index, 0);
        index = std::min(index, count - 1);

        Screen* screen = ScreenOfDisplay(display, index);

        int width = XWidthOfScreen(screen);
        int height = XHeightOfScreen(screen);

        XCloseDisplay(display);

        return int32x2(width, height);
    }

    // -----------------------------------------------------------------------
    // XlibBackend (window operations + event loop)
    // -----------------------------------------------------------------------

    void XlibBackend::setWindowPosition(int x, int y)
    {
        XMoveWindow(x11Display(), x11Window(), x, y);
    }

    void XlibBackend::setWindowSize(int width, int height)
    {
        restore_until = 0;
        size[0] = width;
        size[1] = height;
        XResizeWindow(x11Display(), x11Window(), width, height);
    }

    void XlibBackend::setTitle(const std::string& title)
    {
        // Skip no-ops: compositors often redraw chrome on WM_NAME / _NET_WM_NAME changes.
        if (title == window_title)
        {
            return;
        }

        window_title = title;

        Display* dpy = x11Display();
        ::Window win = x11Window();

        // Legacy ICCCM name (Latin-1). Keep for older WMs.
        XStoreName(dpy, win, title.c_str());

        // EWMH UTF-8 title — what modern compositors actually display.
        if (atom_net_wm_name && atom_utf8_string)
        {
            XChangeProperty(dpy, win, atom_net_wm_name, atom_utf8_string, 8,
                PropModeReplace,
                reinterpret_cast<const unsigned char*>(title.data()),
                int(title.size()));
        }

        // Flush so the title is visible promptly. Historically this was fine with
        // Continuous OpenGLFramebuffer; the stutter came from EventLoop Invalidate
        // preemption, not from title updates themselves.
        XFlush(dpy);
    }

    bool XlibBackend::grabPointer(bool confine)
    {
        return XGrabPointer(x11Display(), x11Window(), False,
            ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
            GrabModeAsync, GrabModeAsync, confine ? x11Window() : None, None, CurrentTime) == GrabSuccess;
    }

    bool XlibBackend::captureMouse(bool enable)
    {
        if (enable)
            return grabPointer(false);
        XUngrabPointer(x11Display(), CurrentTime);
        XFlush(x11Display());
        return true;
    }

    bool XlibBackend::supportsPointerLock() const
    {
#ifdef MANGO_HAS_XI2
        int opcode, event, error, major = 2, minor = 1;
        return XQueryExtension(x11Display(), "XInputExtension", &opcode, &event, &error) &&
            XIQueryVersion(x11Display(), &major, &minor) == Success && (major > 2 || minor >= 1);
#else
        return false;
#endif
    }

    void XlibBackend::beginPointerLock()
    {
#ifdef MANGO_HAS_XI2
        int event, error;
        if (keyboard_focused && XQueryExtension(x11Display(), "XInputExtension", &input_opcode, &event, &error) &&
            grabPointer(true))
        {
            unsigned char mask[XIMaskLen(XI_RawMotion)] {};
            XISetMask(mask, XI_RawMotion);
            XIEventMask events { XIAllMasterDevices, int(sizeof(mask)), mask };
            XISelectEvents(x11Display(), DefaultRootWindow(x11Display()), &events, 1);
            pointerLocked();
            return;
        }
        input_opcode = 0;
#endif
        unlockPointer(PointerLockReason::Denied);
    }

    void XlibBackend::endPointerLock()
    {
#ifdef MANGO_HAS_XI2
        if (input_opcode)
        {
            input_opcode = 0;
            XIEventMask events { XIAllMasterDevices, 0, nullptr };
            XISelectEvents(x11Display(), DefaultRootWindow(x11Display()), &events, 1);
            captureMouse(false);
        }
#endif
    }

    void XlibBackend::updateCursor()
    {
        Display* dpy = x11Display();
        if (showCursor())
        {
            XUndefineCursor(dpy, x11Window());
        }
        else
        {
            const char zero = 0;
            Pixmap mask = XCreateBitmapFromData(dpy, x11Window(), &zero, 1, 1);
            XColor color {};
            Cursor cursor = XCreatePixmapCursor(dpy, mask, mask, &color, &color, 0, 0);
            XDefineCursor(dpy, x11Window(), cursor);
            XFreeCursor(dpy, cursor);
            XFreePixmap(dpy, mask);
        }
        XFlush(dpy);
    }

    void XlibBackend::setVisible(bool enable)
    {
        if (enable)
        {
            XMapRaised(x11Display(), x11Window());
            XFlush(x11Display());
        }
        else
        {
            XUnmapWindow(x11Display(), x11Window());
            XFlush(x11Display());
        }
    }

    int32x2 XlibBackend::getCursorPosition() const
    {
        ::Window root;
        ::Window child;
        int root_x, root_y;
        int child_x, child_y;
        unsigned int mask;

        XQueryPointer(x11Display(), x11Window(), &root, &child,
                      &root_x, &root_y, &child_x, &child_y, &mask);
        return int32x2(child_x, child_y);
    }

    bool XlibBackend::isKeyPressed(Keycode code) const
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

    double XlibBackend::getDisplayRefreshRate() const
    {
        return queryXlibRefreshRate(x11Display(), x11Window());
    }

    void XlibBackend::wakeEventLoop()
    {
        event_wake.signal();
    }

    int XlibBackend::eventFileDescriptor() const
    {
        return display ? ConnectionNumber(x11Display()) : -1;
    }

    int XlibBackend::wakeFileDescriptor() const
    {
        return event_wake.readFd();
    }

    void XlibBackend::drainPendingEvents()
    {
        event_wake.drain();

        if (!display)
        {
            return;
        }

        while (XPending(x11Display()) > 0)
        {
            XEvent e;
            XNextEvent(x11Display(), &e);

            switch (e.type)
            {
#ifdef MANGO_HAS_XI2
                case GenericEvent:
                    if (input_opcode && e.xcookie.extension == input_opcode && e.xcookie.evtype == XI_RawMotion &&
                        XGetEventData(x11Display(), &e.xcookie))
                    {
                        auto* motion = static_cast<XIRawEvent*>(e.xcookie.data);
                        auto* values = motion->raw_values;
                        if (motion->valuators.mask_len)
                        {
                            double dx = XIMaskIsSet(motion->valuators.mask, 0) ? *values++ : 0;
                            double dy = XIMaskIsSet(motion->valuators.mask, 1) ? *values : 0;
                            owner->onMouseRelative(dx, dy);
                        }
                        XFreeEventData(x11Display(), &e.xcookie);
                    }
                    break;
#endif
                case ButtonPress:
                {
                    MouseButton button = translateButton(e.xbutton.button);
                    int count = 1;

                    switch (e.xbutton.button)
                    {
                        case 0:
                        case 1:
                        case 2:
                        case 3:
                        {
                            // Simulate double click
                            u32 time = Time::ms();
                            if (time - mouse_time[button] < 300)
                            {
                                count = 2;
                            }
                            mouse_time[button] = time;
                            break;
                        }

                        case 4:
                            count = 120;
                            break;

                        case 5:
                            count = -120;
                            break;
                    }

                    owner->onMouseClick(e.xbutton.x, e.xbutton.y, button, count);
                    break;
                }

                case ButtonRelease:
                {
                    MouseButton button = translateButton(e.xbutton.button);
                    owner->onMouseClick(e.xbutton.x, e.xbutton.y, button, 0);
                    break;
                }

                case MotionNotify:
                    if (!owner->isPointerLocked()) owner->onMouseMove(e.xmotion.x, e.xmotion.y);
                    break;

                case KeyPress:
                {
                    const Keycode code = translateEventToKeycode(&e);
                    const int idx = int(code);
                    const bool already = (idx > 0 && idx < 256 && key_pressed[idx]);
                    setKeyPressed(this, code, true);
                    // Detectable auto-repeat delivers extra KeyPress while held.
                    // Edge-trigger onKeyPress so apps don't see a 30 Hz press flood.
                    if (!already)
                    {
                        u32 mask = translateKeyMask(e.xkey.state);
                        keyPress(code, mask);
                    }
                    break;
                }

                case KeyRelease:
                {
                    bool is_repeat = false;

                    // Only needed when the server still synthesizes release/press pairs.
                    if (!detectable_autorepeat &&
                        XEventsQueued(x11Display(), QueuedAfterReading))
                    {
                        XEvent next;
                        XPeekEvent(x11Display(), &next);

                        if (next.type == KeyPress &&
                            next.xkey.time == e.xkey.time &&
                            next.xkey.keycode == e.xkey.keycode)
                        {
                            // delete repeated KeyPress event
                            XNextEvent(x11Display(), &e);
                            is_repeat = true;
                        }
                    }

                    if (!is_repeat)
                    {
                        const Keycode code = translateEventToKeycode(&e);
                        setKeyPressed(this, code, false);
                        owner->onKeyRelease(code);
                    }
                    break;
                }

                case FocusIn:
                {
                    keyboard_focused = true;
                    syncKeyStateFromServer(this);
                    pointerFocus(true);
                    break;
                }

                case FocusOut:
                {
                    clearKeyState(this);
                    pointerFocus(false);
                    break;
                }

                case ConfigureNotify:
                {
                    // Coalesce: record the new size and flag a pending resize. The whole
                    // queue is drained in this loop, so the latest size wins; onResize()
                    // and the frame are emitted once, after draining (see below). The frame
                    // is what bumps the _NET_WM_SYNC counter, so the compositor keeps the
                    // previous content until our resized frame lands.
                    //
                    // Do not syncDisplayRefreshRate() here: RandR probing is many sync
                    // roundtrips. EventLoop::run() already syncs once; resize does not
                    // change the display mode. (Wayland's refresh query is a cached read.)
                    int width = e.xconfigure.width;
                    int height = e.xconfigure.height;
                    if (width != size[0] || height != size[1])
                    {
                        size[0] = width;
                        size[1] = height;
                        // An oversized frame can precede decoration. Only correct
                        // a reduced client area, never this provisional frame.
                        if (restore_until && Time::ms() < restore_until &&
                            (size[0] < windowed_size.x || size[1] < windowed_size.y))
                        {
                            setWindowSize(windowed_size.x, windowed_size.y);
                        }
                        resize_pending = true;
                    }

                    break;
                }

                case Expose:
                    // OnDemand needs expose to schedule a redraw. Continuous already
                    // paints every frame — invalidate() would preempt those as
                    // FrameTrigger::Invalidate (zero dt / skipped app work) and is a
                    // major source of X11 windowed stutter under compositors.
                    if (!busy &&
                        owner->getEventLoopConfig().mode == FrameMode::OnDemand)
                    {
                        owner->invalidate();
                    }
                    break;

                case DestroyNotify:
                    break;

                case ClientMessage:
                {
                    unsigned int type = e.xclient.message_type;

#if 0
                    // debugging
                    char* name = XGetAtomName(x11Display(), type);
                    printf("ClientMessage: %s\n", name);
                    XFree(name);
#endif

                    if (type == atom_xdnd_Enter)
                    {
                        bool use_list = e.xclient.data.l[1] & 1;
                        xdnd_source = e.xclient.data.l[0];
                        xdnd_version = (e.xclient.data.l[1] >> 24);
                        if (use_list)
                        {
                            // fetch conversion targets
                            x11Prop p;
                            ReadProperty(&p, x11Display(), xdnd_source, atom_xdnd_TypeList);
                            // pick one
                            atom_xdnd_req = PickTarget(x11Display(), (Atom*)p.data, p.count);
                            XFree(p.data);
                        }
                        else
                        {
                            // pick from list of three
                            atom_xdnd_req = PickTargetFromAtoms(x11Display(),
                                e.xclient.data.l[2], e.xclient.data.l[3], e.xclient.data.l[4]);
                        }
                    }
                    else if (type == atom_xdnd_Position)
                    {
                        XClientMessageEvent m = { 0 };

                        m.type = ClientMessage;
                        m.display = e.xclient.display;
                        m.window = e.xclient.data.l[0];
                        m.message_type = atom_xdnd_Status;
                        m.format=32;
                        m.data.l[0] = x11Window();
                        m.data.l[1] = (atom_xdnd_req != None);
                        m.data.l[2] = 0; // specify an empty rectangle
                        m.data.l[3] = 0;
                        m.data.l[4] = atom_xdnd_ActionCopy; // we only accept copying anyway

                        XSendEvent(x11Display(), e.xclient.data.l[0], False, NoEventMask, (XEvent*)&m);
                        XFlush(x11Display());
                    }
                    else if (type == atom_xdnd_Status)
                    {
                    }
                    else if (type == atom_xdnd_TypeList)
                    {
                    }
                    else if (type == atom_xdnd_ActionCopy)
                    {
                    }
                    else if (type == atom_xdnd_Drop)
                    {
                        if (atom_xdnd_req == None)
                        {
                            // respond to empty request
                            XClientMessageEvent m = { 0 };

                            m.type = ClientMessage;
                            m.display = e.xclient.display;
                            m.window = e.xclient.data.l[0];
                            m.message_type = atom_xdnd_Finished;
                            m.format = 32;
                            m.data.l[0] = x11Window();
                            m.data.l[1] = 0;
                            m.data.l[2] = None; // failed
                            XSendEvent(x11Display(), e.xclient.data.l[0],
                                False, NoEventMask, (XEvent*)&m);
                        }
                        else
                        {
                            // convert
                            if (xdnd_version >= 1)
                            {
                                XConvertSelection(x11Display(), atom_xdnd_Selection, atom_xdnd_req, 
                                                  atom_primary, x11Window(), e.xclient.data.l[2]);
                            }
                            else
                            {
                                XConvertSelection(x11Display(), atom_xdnd_Selection, atom_xdnd_req, 
                                                  atom_primary, x11Window(), CurrentTime);
                            }
                        }
                    }
                    else if (type == atom_xdnd_Finished)
                    {
                    }
                    else if (type == atom_xdnd_Selection)
                    {
                    }
                    else if (type == atom_xdnd_Leave)
                    {
                    }
                    else if (type == atom_protocols)
                    {
                        if ((Atom)e.xclient.data.l[0] == atom_delete)
                        {
                            owner->handleCloseRequest();
                            // NOTE: We should destroy the window here since it doesn't exist anymore.
                        }
                        else if (sync_supported && (Atom)e.xclient.data.l[0] == atom_sync_request)
                        {
                            // Store the value the compositor wants the counter set to once
                            // we have drawn the frame for the upcoming resize. l[2] is the
                            // low word, l[3] the high word.
                            XSyncIntsToValue(&sync_value, e.xclient.data.l[2], int(e.xclient.data.l[3]));
                            sync_pending = true;
                        }
                    }

                    break;
                }

                case SelectionNotify:
                {
                    Atom target = e.xselection.target;
                    if (target == atom_xdnd_req)
                    {
                        // read data
                        x11Prop p;
                        ReadProperty(&p, x11Display(), x11Window(), atom_primary);

                        if (p.format == 8)
                        {
                            dispatchOnDrop(owner, p);
                        }

                        XFree(p.data);

                        // send reply
                        XClientMessageEvent m = { 0 };

                        m.type = ClientMessage;
                        m.display = x11Display();
                        m.window = xdnd_source;
                        m.message_type = atom_xdnd_Finished;
                        m.format = 32;
                        m.data.l[0] = x11Window();
                        m.data.l[1] = 1;
                        m.data.l[2] = atom_xdnd_ActionCopy;
                        XSendEvent(x11Display(), xdnd_source, False, NoEventMask, (XEvent*)&m);
                        XSync(x11Display(), False);
                    }

                    break;
                }

                default:
                    break;
            } // switch
        }

        // Emit a single resize for the coalesced final size before drawing, so the
        // frame dispatched below renders at the new extent.
        if (resize_pending && !busy)
        {
            resize_pending = false;
            owner->onResize(size[0], size[1]);
            owner->invalidate();
        }
    }

    void XlibBackend::runEventLoop()
    {
        EventLoop* loop = window_peers::activeEventLoop();
        if (!loop)
        {
            return;
        }

        for (int i = 0; i < 6; ++i)
        {
            mouse_time[i] = 0;
        }

        while (loop->isRunning())
        {
            drainPendingEvents();
            window_peers::drainOtherBackends(this);

            if (!busy)
            {
                loop->dispatchFrames();

                // The resized frame has now been submitted/presented; tell the compositor
                // it may show the new size. Doing this after dispatchFrame() is what keeps
                // the window border from flashing undefined content during a live resize.
                if (sync_pending && sync_supported)
                {
                    sync_pending = false;
                    XSyncSetCounter(x11Display(), sync_counter, sync_value);
                    XFlush(x11Display());
                }
            }

            // Wait for the next frame slot or an event. Only poll when the X
            // queue is empty — polling a still-readable connection fd busy-spins
            // (X11 often leaves POLLIN set) and destroys Continuous pacing.
            const u32 timeout = loop->computeWaitTimeoutMs(Time::us());
            if (timeout != 0 && XPending(x11Display()) == 0)
            {
                const int wait_ms = (timeout == EventLoopState::WAIT_INFINITE) ? 100 : int(timeout);

                std::vector<pollfd> pfds;
                window_peers::forEach([](WindowBackend* backend, void* user)
                {
                    auto* out = static_cast<std::vector<pollfd>*>(user);
                    int fd = backend->eventFileDescriptor();
                    if (fd >= 0)
                    {
                        out->push_back({ fd, POLLIN, 0 });
                    }
                    int wake = backend->wakeFileDescriptor();
                    if (wake >= 0)
                    {
                        out->push_back({ wake, POLLIN, 0 });
                    }
                }, &pfds);

                if (!pfds.empty())
                {
                    ::poll(pfds.data(), pfds.size(), wait_ms);
                }
            }
        }
    }

    void* XlibBackend::createNativeWindowForGraphics(int width, int height, u32 flags)
    {
        if (!init(0, 0, nullptr, width, height, flags, "OpenGL|ES"))
        {
            return nullptr;
        }

        return reinterpret_cast<void*>(static_cast<std::uintptr_t>(window));
    }

} // namespace mango

#include "../window_registry.hpp"
MANGO_REGISTER_WINDOW_BACKEND(Xlib, createXlibBackend);
