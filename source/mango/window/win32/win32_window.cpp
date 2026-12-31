/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2025 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <string>
#include <vector>
#include <sstream>
#include <chrono>
#include <thread>
#include <mango/core/configure.hpp>
#include <mango/core/string.hpp>
#include <mango/core/timer.hpp>
#include <mango/core/exception.hpp>
#include <mango/window/window.hpp>
#include <mango/window/event_loop.hpp>

#include "win32_window.hpp"
#include "../window_peers.hpp"

#include <shellapi.h>
#include <windowsx.h>
#if __has_include(<dxgi1_6.h>)
#include <dxgi1_6.h>
#endif

namespace
{
    using namespace mango;

    // Shared WNDCLASS for all mango Win32 windows. Register once; Unregister only
    // when the last WindowContext that used the class is destroyed.
    int g_wndclass_refcount = 0;

    // -----------------------------------------------------------------------
    // enumToVirtual()
    // -----------------------------------------------------------------------

    int enumToVirtual(Keycode code)
    {
        int v = 0;

        switch (code)
        {
            case KEYCODE_ESC: v = VK_ESCAPE; break;
            case KEYCODE_0: v = '0'; break;
            case KEYCODE_1: v = '1'; break;
            case KEYCODE_2: v = '2'; break;
            case KEYCODE_3: v = '3'; break;
            case KEYCODE_4: v = '4'; break;
            case KEYCODE_5: v = '5'; break;
            case KEYCODE_6: v = '6'; break;
            case KEYCODE_7: v = '7'; break;
            case KEYCODE_8: v = '8'; break;
            case KEYCODE_9: v = '9'; break;
            case KEYCODE_A: v = 'A'; break;
            case KEYCODE_B: v = 'B'; break;
            case KEYCODE_C: v = 'C'; break;
            case KEYCODE_D: v = 'D'; break;
            case KEYCODE_E: v = 'E'; break;
            case KEYCODE_F: v = 'F'; break;
            case KEYCODE_G: v = 'G'; break;
            case KEYCODE_H: v = 'H'; break;
            case KEYCODE_I: v = 'I'; break;
            case KEYCODE_J: v = 'J'; break;
            case KEYCODE_K: v = 'K'; break;
            case KEYCODE_L: v = 'L'; break;
            case KEYCODE_M: v = 'M'; break;
            case KEYCODE_N: v = 'N'; break;
            case KEYCODE_O: v = 'O'; break;
            case KEYCODE_P: v = 'P'; break;
            case KEYCODE_Q: v = 'Q'; break;
            case KEYCODE_R: v = 'R'; break;
            case KEYCODE_S: v = 'S'; break;
            case KEYCODE_T: v = 'T'; break;
            case KEYCODE_U: v = 'U'; break;
            case KEYCODE_V: v = 'V'; break;
            case KEYCODE_W: v = 'W'; break;
            case KEYCODE_X: v = 'X'; break;
            case KEYCODE_Y: v = 'Y'; break;
            case KEYCODE_Z: v = 'Z'; break;
            case KEYCODE_F1: v = VK_F1; break;
            case KEYCODE_F2: v = VK_F2; break;
            case KEYCODE_F3: v = VK_F3; break;
            case KEYCODE_F4: v = VK_F4; break;
            case KEYCODE_F5: v = VK_F5; break;
            case KEYCODE_F6: v = VK_F6; break;
            case KEYCODE_F7: v = VK_F7; break;
            case KEYCODE_F8: v = VK_F8; break;
            case KEYCODE_F9: v = VK_F9; break;
            case KEYCODE_F10: v = VK_F10; break;
            case KEYCODE_F11: v = VK_F11; break;
            case KEYCODE_F12: v = VK_F12; break;
            case KEYCODE_NUMPAD0: v = VK_NUMPAD0; break;
            case KEYCODE_NUMPAD1: v = VK_NUMPAD1; break;
            case KEYCODE_NUMPAD2: v = VK_NUMPAD2; break;
            case KEYCODE_NUMPAD3: v = VK_NUMPAD3; break;
            case KEYCODE_NUMPAD4: v = VK_NUMPAD4; break;
            case KEYCODE_NUMPAD5: v = VK_NUMPAD5; break;
            case KEYCODE_NUMPAD6: v = VK_NUMPAD6; break;
            case KEYCODE_NUMPAD7: v = VK_NUMPAD7; break;
            case KEYCODE_NUMPAD8: v = VK_NUMPAD8; break;
            case KEYCODE_NUMPAD9: v = VK_NUMPAD9; break;
            case KEYCODE_NUMLOCK: v = VK_NUMLOCK; break;
            case KEYCODE_DIVIDE: v = VK_DIVIDE; break;
            case KEYCODE_SLASH: v = VK_OEM_2; break;
            case KEYCODE_MULTIPLY: v = VK_MULTIPLY; break;
            case KEYCODE_SUBTRACT: v = VK_SUBTRACT; break;
            case KEYCODE_ADDITION: v = VK_ADD; break;
            case KEYCODE_DECIMAL: v = VK_DECIMAL; break;
            case KEYCODE_BACKSPACE: v = VK_BACK; break;
            case KEYCODE_TAB: v = VK_TAB; break;
            case KEYCODE_RETURN: v = VK_RETURN; break;
            case KEYCODE_SPACE: v = VK_SPACE; break;
            case KEYCODE_PRINT_SCREEN: v = VK_PRINT; break;
            case KEYCODE_SCROLL_LOCK: v = VK_SCROLL; break;
            case KEYCODE_PAGE_UP: v = VK_PRIOR; break;
            case KEYCODE_PAGE_DOWN: v = VK_NEXT; break;
            case KEYCODE_INSERT: v = VK_INSERT; break;
            case KEYCODE_DELETE: v = VK_DELETE; break;
            case KEYCODE_HOME: v = VK_HOME; break;
            case KEYCODE_END: v = VK_END; break;
            case KEYCODE_LEFT: v = VK_LEFT; break;
            case KEYCODE_RIGHT: v = VK_RIGHT; break;
            case KEYCODE_UP: v = VK_UP; break;
            case KEYCODE_DOWN: v = VK_DOWN; break;
            case KEYCODE_SHIFT: v = VK_SHIFT; break;
            case KEYCODE_LEFT_SHIFT: v = VK_LSHIFT; break;
            case KEYCODE_RIGHT_SHIFT: v = VK_RSHIFT; break;
            case KEYCODE_CONTROL: v = VK_CONTROL; break;
            case KEYCODE_LEFT_CONTROL: v = VK_LCONTROL; break;
            case KEYCODE_RIGHT_CONTROL: v = VK_RCONTROL; break;

            // NOT HANDLED
            case KEYCODE_LEFT_ALT:
            case KEYCODE_RIGHT_ALT:
            case KEYCODE_CAPS_LOCK:
            case KEYCODE_ENTER:
            case KEYCODE_NONE:
                break;
        }

        return v;
    }

    // -----------------------------------------------------------------------
    // virtualToEnum()
    // -----------------------------------------------------------------------

    Keycode virtualToEnum(WPARAM wparam, LPARAM lparam)
    {
        MANGO_UNREFERENCED(lparam);

        Keycode code = KEYCODE_NONE;

        switch (wparam)
        {
            case VK_ESCAPE:    code = KEYCODE_ESC; break;
            case '0':          code = KEYCODE_0; break;
            case '1':          code = KEYCODE_1; break;
            case '2':          code = KEYCODE_2; break;
            case '3':          code = KEYCODE_3; break;
            case '4':          code = KEYCODE_4; break;
            case '5':          code = KEYCODE_5; break;
            case '6':          code = KEYCODE_6; break;
            case '7':          code = KEYCODE_7; break;
            case '8':          code = KEYCODE_8; break;
            case '9':          code = KEYCODE_9; break;
            case 'A':          code = KEYCODE_A; break;
            case 'B':          code = KEYCODE_B; break;
            case 'C':          code = KEYCODE_C; break;
            case 'D':          code = KEYCODE_D; break;
            case 'E':          code = KEYCODE_E; break;
            case 'F':          code = KEYCODE_F; break;
            case 'G':          code = KEYCODE_G; break;
            case 'H':          code = KEYCODE_H; break;
            case 'I':          code = KEYCODE_I; break;
            case 'J':          code = KEYCODE_J; break;
            case 'K':          code = KEYCODE_K; break;
            case 'L':          code = KEYCODE_L; break;
            case 'M':          code = KEYCODE_M; break;
            case 'N':          code = KEYCODE_N; break;
            case 'O':          code = KEYCODE_O; break;
            case 'P':          code = KEYCODE_P; break;
            case 'Q':          code = KEYCODE_Q; break;
            case 'R':          code = KEYCODE_R; break;
            case 'S':          code = KEYCODE_S; break;
            case 'T':          code = KEYCODE_T; break;
            case 'U':          code = KEYCODE_U; break;
            case 'V':          code = KEYCODE_V; break;
            case 'W':          code = KEYCODE_W; break;
            case 'X':          code = KEYCODE_X; break;
            case 'Y':          code = KEYCODE_Y; break;
            case 'Z':          code = KEYCODE_Z; break;
            case VK_F1:        code = KEYCODE_F1; break;
            case VK_F2:        code = KEYCODE_F2; break;
            case VK_F3:        code = KEYCODE_F3; break;
            case VK_F4:        code = KEYCODE_F4; break;
            case VK_F5:        code = KEYCODE_F5; break;
            case VK_F6:        code = KEYCODE_F6; break;
            case VK_F7:        code = KEYCODE_F7; break;
            case VK_F8:        code = KEYCODE_F8; break;
            case VK_F9:        code = KEYCODE_F9; break;
            case VK_F10:       code = KEYCODE_F10; break;
            case VK_F11:       code = KEYCODE_F11; break;
            case VK_F12:       code = KEYCODE_F12; break;
            case VK_BACK:      code = KEYCODE_BACKSPACE; break;
            case VK_TAB:       code = KEYCODE_TAB; break;
            case VK_RETURN:    code = lparam & 0x1000000 ? KEYCODE_ENTER : KEYCODE_RETURN; break;
            //case VK_LMENU:      code = KEYCODE_LEFT_ALT; break; // not supported
            //case VK_RMENU:      code = KEYCODE_RIGHT_ALT; break; // not supported
            case VK_SPACE:     code = KEYCODE_SPACE; break;
            case VK_CAPITAL:   code = KEYCODE_CAPS_LOCK; break;
            case VK_SHIFT:     code = KEYCODE_SHIFT; break;
            case VK_LSHIFT:    code = KEYCODE_LEFT_SHIFT; break;
            case VK_RSHIFT:    code = KEYCODE_RIGHT_SHIFT; break;
            case VK_CONTROL:   code = KEYCODE_CONTROL; break;
            case VK_LCONTROL:  code = KEYCODE_LEFT_CONTROL; break;
            case VK_RCONTROL:  code = KEYCODE_RIGHT_CONTROL; break;
            //case VK_LWIN:      code = KEYCODE_LEFT_SUPER; break; // not supported
            //case VK_RWIN:      code = KEYCODE_RIGHT_SUPER; break; // not supported
            //case VK_MENU:      code = KEYCODE_ALTGR; break; // not supported
            case VK_PRIOR:     code = KEYCODE_PAGE_UP; break;
            case VK_NEXT:      code = KEYCODE_PAGE_DOWN; break;
            case VK_INSERT:    code = KEYCODE_INSERT; break;
            case VK_DELETE:    code = KEYCODE_DELETE; break;
            case VK_HOME:      code = KEYCODE_HOME; break;
            case VK_END:       code = KEYCODE_END; break;
            case VK_LEFT:      code = KEYCODE_LEFT; break;
            case VK_RIGHT:     code = KEYCODE_RIGHT; break;
            case VK_UP:        code = KEYCODE_UP; break;
            case VK_DOWN:      code = KEYCODE_DOWN; break;
            case VK_PRINT:     code = KEYCODE_PRINT_SCREEN; break;
            case VK_SCROLL:    code = KEYCODE_SCROLL_LOCK; break;
            //case VK_PAUSE:     code = KEYCODE_PAUSE_BREAK; break; // not supported
            case VK_NUMPAD0:   code = KEYCODE_NUMPAD0; break;
            case VK_NUMPAD1:   code = KEYCODE_NUMPAD1; break;
            case VK_NUMPAD2:   code = KEYCODE_NUMPAD2; break;
            case VK_NUMPAD3:   code = KEYCODE_NUMPAD3; break;
            case VK_NUMPAD4:   code = KEYCODE_NUMPAD4; break;
            case VK_NUMPAD5:   code = KEYCODE_NUMPAD5; break;
            case VK_NUMPAD6:   code = KEYCODE_NUMPAD6; break;
            case VK_NUMPAD7:   code = KEYCODE_NUMPAD7; break;
            case VK_NUMPAD8:   code = KEYCODE_NUMPAD8; break;
            case VK_NUMPAD9:   code = KEYCODE_NUMPAD9; break;
            case VK_NUMLOCK:   code = KEYCODE_NUMLOCK; break;
            case VK_DIVIDE:    code = KEYCODE_DIVIDE; break;
            case VK_OEM_2:     code = KEYCODE_SLASH; break;
            case VK_MULTIPLY:  code = KEYCODE_MULTIPLY; break;
            case VK_SUBTRACT:  code = KEYCODE_SUBTRACT; break;
            case VK_ADD:       code = KEYCODE_ADDITION; break;
            case VK_DECIMAL:   code = KEYCODE_DECIMAL; break;
        }

        return code;
    }

    u32 computeKeyMask()
    {
        u32 mask = 0;
        if (::GetKeyState(VK_CONTROL) & 0x8000) mask |= KEYMASK_CONTROL;
        if (::GetKeyState(VK_SHIFT)   & 0x8000) mask |= KEYMASK_SHIFT;
        if (::GetKeyState(VK_LWIN)    & 0x8000) mask |= KEYMASK_SUPER;
        if (::GetKeyState(VK_RWIN)    & 0x8000) mask |= KEYMASK_SUPER;
        if (::GetKeyState(VK_LMENU)   & 0x8000) mask |= KEYMASK_MENU;
        if (::GetKeyState(VK_RMENU)   & 0x8000) mask |= KEYMASK_MENU;
        return mask;
    }

    // -----------------------------------------------------------------------
    // utilities
    // -----------------------------------------------------------------------

    BOOL isDirectory(LPCWSTR name)
    {
        DWORD dwAttrib;

        if ((dwAttrib = ::GetFileAttributesW(name)) == 0xFFFFFFFF) return FALSE;
        return dwAttrib & FILE_ATTRIBUTE_DIRECTORY;
    }

    u64 getFileSize(LPCWSTR name)
    {
        LARGE_INTEGER nLargeInteger = { { 0, 0 } };
        HANDLE hFile = ::CreateFileW(name, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_READONLY, NULL);
        if (hFile != INVALID_HANDLE_VALUE)
        {
            BOOL bSuccess = ::GetFileSizeEx(hFile, &nLargeInteger);
            ::CloseHandle(hFile);
            (void)bSuccess;
        }

        return u64(nLargeInteger.QuadPart);
    }

    struct ScreenInfo
    {
        HMONITOR monitor;
        math::int32x2 resolution;
    };

    std::vector<ScreenInfo> getScreenInfo()
    {
        std::vector<ScreenInfo> screens;

        ::EnumDisplayMonitors(NULL, NULL, [] (HMONITOR monitor, HDC hdc, LPRECT rect, LPARAM data) -> BOOL
        {
            MANGO_UNREFERENCED(hdc);
            std::vector<ScreenInfo>& screens = *reinterpret_cast<std::vector<ScreenInfo>*>(data);

            int width = rect->right - rect->left;
            int height = rect->bottom - rect->top;

            ScreenInfo screen;

            screen.monitor = monitor;
            screen.resolution = math::int32x2(width, height);

            MONITORINFO info = { 0 };
            info.cbSize = sizeof(info);
            ::GetMonitorInfo(monitor, &info);

            if (info.dwFlags & MONITORINFOF_PRIMARY)
            {
                // primary monitor is always first
                screens.insert(screens.begin(), screen);
            }
            else
            {
                screens.push_back(screen);
            }

            return TRUE;
        }, reinterpret_cast<LPARAM>(&screens));

        return screens;
    }

    double queryWin32RefreshRate(HWND hwnd)
    {
        HMONITOR monitor = ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        if (!monitor)
        {
            return 0.0;
        }

        MONITORINFOEXW info = {};
        info.cbSize = sizeof(info);
        if (!::GetMonitorInfoW(monitor, &info))
        {
            return 0.0;
        }

        DEVMODEW mode = {};
        mode.dmSize = sizeof(mode);
        if (!::EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode))
        {
            return 0.0;
        }

        if (mode.dmDisplayFrequency == 0)
        {
            return 0.0;
        }

        return double(mode.dmDisplayFrequency);
    }

    // -----------------------------------------------------------------------
    // WindowProc()
    // -----------------------------------------------------------------------

    LRESULT CALLBACK WindowProc(HWND hwnd, UINT imsg, WPARAM wparam, LPARAM lparam)
    {
        LONG_PTR userdata = ::GetWindowLongPtr(hwnd, GWLP_USERDATA);
        Window* window = reinterpret_cast<Window*>(userdata);
        if (!window)
        {
            return ::DefWindowProc(hwnd, imsg, wparam, lparam);
        }

        switch (imsg)
        {
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
            if (auto* backend = window->backend())
                backend->pointerFocus(imsg == WM_SETFOCUS);
            break;

        case WM_CAPTURECHANGED:
            if (auto* backend = window->backend())
                backend->captureLost();
            break;

        case WM_INPUT:
            if (window->isPointerLocked())
            {
                RAWINPUT input {};
                UINT bytes = sizeof(input);
                if (::GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT, &input,
                    &bytes, sizeof(RAWINPUTHEADER)) == sizeof(input) &&
                    input.header.dwType == RIM_TYPEMOUSE && !(input.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE))
                {
                    const auto& mouse = input.data.mouse;
                    if (mouse.lLastX || mouse.lLastY)
                        window->onMouseRelative(mouse.lLastX, mouse.lLastY);
                }
            }
            break;

        case WM_CREATE:
            break;

        case WM_DESTROY:
            return 0;

        case WM_CLOSE:
        {
            window->handleCloseRequest();
            return 0;
        }

        case WM_SHOWWINDOW:
        {
            if (wparam)
                window->onShow();
            else
                window->onHide();
            return 0;
        }

        case WM_MOVE:
        {
            auto* backend = static_cast<WindowContext*>(window->backend());
            if (window->isPointerLocked() && !backend->clipMouse())
                backend->unlockPointer(PointerLockReason::Lost);
            if (backend && backend->displayMonitor &&
                backend->displayMonitor != MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST))
                window->invalidate();
            break;
        }

        case WM_DISPLAYCHANGE:
        {
            if (auto* backend = static_cast<WindowContext*>(window->backend()))
                backend->displayMonitor = nullptr;
            window->syncDisplayRefreshRate();
            ::InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }

        case WM_PAINT:
        {
            if (!::IsIconic(hwnd))
            {
                if (::GetUpdateRect(hwnd, NULL, FALSE))
                {
                    // Continuous already repaints every frame; invalidating here
                    // preempts those frames as FrameTrigger::Invalidate.
                    if (window->getEventLoopConfig().mode == FrameMode::OnDemand)
                    {
                        window->invalidate();
                    }
                }
            }

            ::ValidateRect(hwnd, NULL);
            return 0;
        }

        case WM_SIZE:
        {
            if (window->isPointerLocked())
            {
                auto* backend = static_cast<WindowContext*>(window->backend());
                if (wparam == SIZE_MINIMIZED || !backend->clipMouse())
                    backend->unlockPointer(PointerLockReason::Lost);
            }
            int width = LOWORD(lparam);
            int height = HIWORD(lparam);

            int screenHeight = 0;
            RECT rect;
            ::GetWindowRect(hwnd, &rect);
            HMONITOR monitor = ::MonitorFromRect(&rect, MONITOR_DEFAULTTONEAREST);
            MONITORINFO monitorInfo = { sizeof(MONITORINFO) };
            if (::GetMonitorInfo(monitor, &monitorInfo))
            {
                // Screen height for monitor that window rectangle overlaps the most
                screenHeight = monitorInfo.rcMonitor.bottom - monitorInfo.rcMonitor.top;
            }
            else
            {
                // screen height for the primary monitor
                screenHeight = ::GetSystemMetrics(SM_CYSCREEN);
            }

            // This reports "correct" window dimensions to the client (see WGL context for the reason)
            if (height == screenHeight + 1)
            {
                height = screenHeight;
            }

            window->onResize(width, height);

            if (wparam != SIZE_MINIMIZED && width > 0 && height > 0)
            {
                window->invalidate();
                window->dispatchFrame();
            }

            switch (wparam)
            {
            case SIZE_MINIMIZED:
                window->onMinimize();
                break;

            case SIZE_MAXIMIZED:
                window->onMaximize();
                break;

            case SIZE_RESTORED:
                break;
            }
            return 0;
        }

        case WM_SYSKEYUP:
            break;

        case WM_SYSKEYDOWN:
            break;

        case WM_KEYDOWN:
        {
            if (lparam & 0x40000000)
            {
                // ignore repeat
            }
            else
            {
                Keycode code = virtualToEnum(wparam, lparam);
                u32 mask = computeKeyMask();
                window->backend()->keyPress(code, mask);
            }
            return 0;
        }

        case WM_KEYUP:
        {
            Keycode code = virtualToEnum(wparam, lparam);
            window->onKeyRelease(code);
            return 0;
        }

        case WM_LBUTTONUP:
        case WM_MBUTTONUP:
        case WM_RBUTTONUP:
        case WM_XBUTTONUP:
        case WM_LBUTTONDOWN:
        case WM_MBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_XBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
        case WM_MBUTTONDBLCLK:
        case WM_RBUTTONDBLCLK:
        case WM_XBUTTONDBLCLK:
        case WM_MOUSEWHEEL:
        {
            MouseButton button;
            int count;

            // Identify mouse button
            switch (imsg)
            {
            case WM_LBUTTONUP:
            case WM_LBUTTONDOWN:
            case WM_LBUTTONDBLCLK:
                button = MOUSEBUTTON_LEFT;
                break;

            case WM_RBUTTONUP:
            case WM_RBUTTONDOWN:
            case WM_RBUTTONDBLCLK:
                button = MOUSEBUTTON_RIGHT;
                break;

            case WM_MBUTTONUP:
            case WM_MBUTTONDOWN:
            case WM_MBUTTONDBLCLK:
                button = MOUSEBUTTON_MIDDLE;
                break;

            case WM_XBUTTONUP:
            case WM_XBUTTONDOWN:
            case WM_XBUTTONDBLCLK:
                switch (GET_XBUTTON_WPARAM(wparam))
                {
                case XBUTTON1:
                    button = MOUSEBUTTON_X1;
                    break;

                case XBUTTON2:
                    button = MOUSEBUTTON_X2;
                    break;

                default:
                    return 0;
                }
                break;

            case WM_MOUSEWHEEL:
                button = MOUSEBUTTON_WHEEL;
                break;

            default:
                return 0;
            }

            // Determine click count (0 = button released, 1 = button clicked, 2 = button double-clicked).
            // For the mouse wheel the count is signed and determines the direction (and amount) of the mouse wheel rotation.
            switch (imsg)
            {
            case WM_LBUTTONUP:
            case WM_RBUTTONUP:
            case WM_MBUTTONUP:
            case WM_XBUTTONUP:
                if (!window->isMouseCaptured() && !(wparam & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON | MK_XBUTTON1 | MK_XBUTTON2)))
                    ::ReleaseCapture();
                count = 0;
                break;

            case WM_LBUTTONDOWN:
            case WM_RBUTTONDOWN:
            case WM_MBUTTONDOWN:
            case WM_XBUTTONDOWN:
                ::SetCapture(hwnd);
                count = 1;
                break;

            case WM_LBUTTONDBLCLK:
            case WM_RBUTTONDBLCLK:
            case WM_MBUTTONDBLCLK:
            case WM_XBUTTONDBLCLK:
                count = 2;
                break;

            case WM_MOUSEWHEEL:
                count = GET_WHEEL_DELTA_WPARAM(wparam);
                break;

            default:
                return 0;
            }

            // WM_MOUSEWHEEL reports screen coordinates. Every other button
            // message already uses client coordinates.
            POINT point;
            point.x = GET_X_LPARAM(lparam);
            point.y = GET_Y_LPARAM(lparam);
            if (imsg == WM_MOUSEWHEEL)
                ::ScreenToClient(hwnd, &point);
            window->onMouseClick(int(point.x), int(point.y), button, count);

            return 0;
        }

        case WM_SETCURSOR:
            if (LOWORD(lparam) == HTCLIENT && reinterpret_cast<HWND>(wparam) == hwnd)
            {
                ::SetCursor(window->isCursorVisible() ? ::LoadCursor(NULL, IDC_ARROW) : NULL);
                return TRUE;
            }
            break;

        case WM_MOUSEMOVE:
        {
            short x = LOWORD(lparam);
            short y = HIWORD(lparam);
            if (!window->isPointerLocked()) window->onMouseMove(x, y);
            return 0;
        }

        case WM_DROPFILES:
        {
            const int count = ::DragQueryFileW((HDROP)wparam, 0xffffffff, NULL, 0);

            filesystem::FileIndex dropped;

            for (int index = 0; index < count; ++index)
            {
                wchar_t filename[_MAX_PATH + _MAX_FNAME + 1];

                if (::DragQueryFileW((HDROP)wparam, index, filename, sizeof(filename)) > 0)
                {
                    std::string s = mango::u16_toBytes(filename);
                    if (isDirectory(filename))
                    {
                        dropped.emplace(s + "/", 0, filesystem::FileInfo::Directory);
                    }
                    else
                    {
                        u64 filesize = getFileSize(filename);
                        dropped.emplace(s, filesize, 0);
                    }
                }
            }

            window->onDropFiles(dropped);
            return 0;
        }

        case WM_ACTIVATE:
        {
            break;
        }

        case WM_SYSCOMMAND:
        {
            switch (wparam)
            {
            case SC_SCREENSAVE:
            case SC_MONITORPOWER:
                return 0;
            }
            break;
        }

        default:
            break;
        }

        return ::DefWindowProc(hwnd, imsg, wparam, lparam);
    }

} // namespace

namespace mango
{
    using namespace mango::math;

    // -----------------------------------------------------------------------
    // WindowContext
    // -----------------------------------------------------------------------

    WindowContext::WindowContext(int width, int height, u32 flags)
    {
        HINSTANCE hinstance = ::GetModuleHandle(NULL);

        // Disable Exclusive Fullscreen mode with OpenGL
        is_opengl = (flags & Window::API_OPENGL) != 0;

        // register window class
        wndclass.cbSize = sizeof(wndclass);
        wndclass.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS | CS_OWNDC;
        wndclass.lpfnWndProc = WindowProc;
        wndclass.hInstance = hinstance;
        wndclass.hCursor = ::LoadCursor(NULL, IDC_ARROW);
        wndclass.hbrBackground = NULL;
        wndclass.lpszMenuName = NULL;
        wndclass.lpszClassName = L"class::mango::window";
        wndclass.hIcon = ::LoadIcon(NULL, IDI_APPLICATION);
        wndclass.hIconSm = ::LoadIcon(NULL, IDI_APPLICATION);

        if (g_wndclass_refcount++ == 0)
        {
            ::RegisterClassEx(&wndclass);
        }

        // configuration
        DWORD mask = WS_OVERLAPPEDWINDOW;
        if (flags & Window::DISABLE_RESIZE)
        {
            mask &= ~(WS_THICKFRAME | WS_MAXIMIZEBOX);
        }

        if (width <= 0 || height <= 0)
        {
            width = ::GetSystemMetrics(SM_CXSCREEN) / 2;
            height = ::GetSystemMetrics(SM_CYSCREEN) / 2;
        }

        // adjust window rect
        RECT rect = { 0, 0, width - 1, height - 1 };
        ::AdjustWindowRectEx(&rect, mask, FALSE, 0);
        width = rect.right - rect.left + 1;
        height = rect.bottom - rect.top + 1;

        // create window
        int x = 80;
        int y = 80;
        HWND parent = NULL;
        hwnd = ::CreateWindowExW(0, wndclass.lpszClassName, L"", 
            mask, x, y, width, height, parent, NULL, hinstance, NULL);

        ::BringWindowToTop(hwnd);
        ::SetForegroundWindow(hwnd);
        ::SetFocus(hwnd);
        ::DragAcceptFiles(hwnd, TRUE);
        ::ShowWindow(hwnd, SW_HIDE);
    }

    WindowContext::~WindowContext()
    {
        if (hwnd)
        {
            ::DestroyWindow(hwnd);
            hwnd = nullptr;
        }

        if (--g_wndclass_refcount == 0)
        {
            ::UnregisterClass(wndclass.lpszClassName, wndclass.hInstance);
        }
    }

    void WindowContext::toggleFullscreen()
    {
        const LONG_PTR visible = ::GetWindowLongPtr(hwnd, GWL_STYLE) & WS_VISIBLE;
        if (!fullscreen)
        {
            ::GetWindowRect(hwnd, &rect);
            windowed_style = ::GetWindowLongPtr(hwnd, GWL_STYLE) & ~WS_VISIBLE;

            int x = 0;
            int y = 0;
            int screenWidth = 0;
            int screenHeight = 0;

            // Make the fullscreen window one extra pixel higher to disable exclusive fullscreen mode "optimization"
            // It just causes headaches and problems; for example some time the DWM goes insane and starts stuttering at 5 fps.
            const int ANTI_EXCLUSIVE_MODE_PIXEL = 1;//is_opengl ? 1 : 0; // always enable, seems to be a problem with Vulkan as well

            HMONITOR monitor = ::MonitorFromRect(&rect, MONITOR_DEFAULTTONEAREST);
            MONITORINFO monitorInfo = { sizeof(MONITORINFO) };
            if (::GetMonitorInfo(monitor, &monitorInfo))
            {
                // Screen dimensions for monitor that window rectangle overlaps the most
                x = monitorInfo.rcMonitor.left;
                y = monitorInfo.rcMonitor.top;
                screenWidth = monitorInfo.rcMonitor.right - monitorInfo.rcMonitor.left;
                screenHeight = monitorInfo.rcMonitor.bottom - monitorInfo.rcMonitor.top;
            }
            else
            {
                // Screen dimensions for the primary monitor
                x = 0;
                y = 0;
                screenWidth = ::GetSystemMetrics(SM_CXSCREEN);
                screenHeight = ::GetSystemMetrics(SM_CYSCREEN);
            }

            ::SetWindowLongPtr(hwnd, GWL_STYLE, WS_SYSMENU | WS_POPUP | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | visible);
            ::MoveWindow(hwnd, x, y, screenWidth, screenHeight + ANTI_EXCLUSIVE_MODE_PIXEL, TRUE);
        }
        else
        {
            ::SetWindowLongPtr(hwnd, GWL_STYLE, windowed_style | visible);
            ::SetWindowPos(hwnd, HWND_TOP, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top, SWP_FRAMECHANGED);
        }

        fullscreen = !fullscreen;
    }

    bool WindowContext::isFullscreen() const
    {
        return fullscreen;
    }

    // -----------------------------------------------------------------------
    // Win32Backend factory
    // -----------------------------------------------------------------------

    std::unique_ptr<WindowBackend> createWin32Backend(Window* window, int width, int height, u32 flags, const char* title)
    {
        auto backend = std::make_unique<WindowContext>(width, height, flags);
        backend->owner = window;

        // register listener window
        LONG_PTR userdata = reinterpret_cast<LONG_PTR>(window);
        ::SetWindowLongPtr(backend->hwnd, GWLP_USERDATA, userdata);
        window_peers::registerBackend(backend.get());

        if (title)
        {
            backend->setTitle(title);
        }

        return backend;
    }

    // -----------------------------------------------------------------------
    // Window (static, screen queries)
    // -----------------------------------------------------------------------

    int Window::getScreenCount()
    {
        auto screens = getScreenInfo();
        int count = int(screens.size());

        return count;
    }

    int32x2 Window::getScreenSize(int index)
    {
        auto screens = getScreenInfo();
        int count = int(screens.size());

        index = std::max(index, 0);
        index = std::min(index, count - 1);

        return screens[index].resolution;
    }

    // -----------------------------------------------------------------------
    // WindowContext (Win32Backend)
    // -----------------------------------------------------------------------

    void WindowContext::setWindowPosition(int x, int y)
    {
        ::SetWindowPos(hwnd, HWND_TOP, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    }

    void WindowContext::setWindowSize(int width, int height)
    {
        if (width <= 0 || height <= 0)
        {
            return;
        }
        RECT r { 0, 0, width, height };
        ::AdjustWindowRectEx(&r, DWORD(::GetWindowLongPtr(hwnd, GWL_STYLE)), FALSE,
                             DWORD(::GetWindowLongPtr(hwnd, GWL_EXSTYLE)));
        width = r.right - r.left;
        height = r.bottom - r.top;

        ::SetWindowPos(hwnd, HWND_TOP, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER);
    }

    void WindowContext::setTitle(const std::string& title)
    {
        std::wstring name = mango::u16_fromBytes(title);
        ::SetWindowTextW(hwnd, name.c_str());
    }

    bool WindowContext::captureMouse(bool enable)
    {
        if (enable)
        {
            ::SetCapture(hwnd);
            return ::GetCapture() == hwnd;
        }
        if (::GetCapture() == hwnd) ::ReleaseCapture();
        return true;
    }

    bool WindowContext::supportsPointerLock() const
    {
        return true;
    }

    bool WindowContext::clipMouse()
    {
        RECT client {};
        if (!::GetClientRect(hwnd, &client) || ::IsRectEmpty(&client))
            return false;
        ::MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&client), 2);
        return ::ClipCursor(&client) != FALSE;
    }

    // Raw input registration is process-wide. Leave other consumers alone.
    static bool ownsRawMouse(HWND expected)
    {
        UINT count = 0;
        if (::GetRegisteredRawInputDevices(nullptr, &count, sizeof(RAWINPUTDEVICE)) == UINT(-1))
            return false;
        if (!count)
            return expected == nullptr;
        std::vector<RAWINPUTDEVICE> devices(count);
        UINT n = ::GetRegisteredRawInputDevices(devices.data(), &count, sizeof(RAWINPUTDEVICE));
        if (n == UINT(-1))
            return false;
        for (UINT i = 0; i < n; ++i)
        {
            const auto& device = devices[i];
            if (device.usUsagePage == 1 && device.usUsage == 2)
                return expected && device.hwndTarget == expected && device.dwFlags == 0;
        }
        return expected == nullptr;
    }

    void WindowContext::beginPointerLock()
    {
        RAWINPUTDEVICE mouse { 1, 2, 0, hwnd };
        if (::GetFocus() == hwnd && ownsRawMouse(nullptr) &&
            ::RegisterRawInputDevices(&mouse, 1, sizeof(mouse)))
        {
            raw_mouse = true;
            if (clipMouse())
            {
                pointerLocked();
                return;
            }
        }
        unlockPointer(PointerLockReason::Denied);
    }

    void WindowContext::endPointerLock()
    {
        if (raw_mouse)
        {
            ::ClipCursor(nullptr);
            if (ownsRawMouse(hwnd))
            {
                RAWINPUTDEVICE mouse { 1, 2, RIDEV_REMOVE, nullptr };
                ::RegisterRawInputDevices(&mouse, 1, sizeof(mouse));
            }
            raw_mouse = false;
        }
    }

    void WindowContext::updateCursor()
    {
        // Refresh a stationary pointer without changing other windows or borders.
        POINT position;
        RECT client;
        if (::GetCursorPos(&position) && ::WindowFromPoint(position) == hwnd &&
            ::ScreenToClient(hwnd, &position) && ::GetClientRect(hwnd, &client) &&
            ::PtInRect(&client, position))
        {
            ::SetCursor(showCursor() ? ::LoadCursor(NULL, IDC_ARROW) : NULL);
        }
    }

    void WindowContext::setVisible(bool enable)
    {
        int command = enable ? SW_SHOWNORMAL : SW_HIDE;
        ::ShowWindow(hwnd, command);
    }

    int32x2 WindowContext::getWindowSize() const
    {
        RECT r;
        ::GetClientRect(hwnd, &r);
        return int32x2(r.right - r.left, r.bottom - r.top);
    }

    int32x2 WindowContext::getClientSize() const
    {
        return getWindowSize();
    }

    int32x2 WindowContext::getCursorPosition() const
    {
        POINT p;
        ::GetCursorPos(&p);
        ::ScreenToClient(hwnd, &p);
        return int32x2(int(p.x), int(p.y));
    }

    bool WindowContext::isKeyPressed(Keycode code) const
    {
        bool pressed = false;

        HWND active = ::GetActiveWindow();
        if (hwnd == active)
        {
            int v = enumToVirtual(code);
            pressed = (::GetAsyncKeyState(v) & 0x8000) != 0;
        }

        return pressed;
    }

    // Query the desktop color space, not just the panel capability. DXGI
    // reports SDR when HDR has been switched off in Windows settings.
    static DisplayInfo queryDisplayInfo(HMONITOR monitor)
    {
#if defined(__IDXGIOutput6_INTERFACE_DEFINED__)
        static HMODULE dxgi = LoadLibraryW(L"dxgi.dll");
        static auto create = dxgi ? reinterpret_cast<decltype(&CreateDXGIFactory1)>(
            GetProcAddress(dxgi, "CreateDXGIFactory1")) : nullptr;
        IDXGIFactory1* factory = nullptr;
        if (!create || FAILED(create(IID_PPV_ARGS(&factory))))
            return {};

        DisplayInfo info;
        IDXGIAdapter1* adapter = nullptr;
        for (UINT a = 0; SUCCEEDED(factory->EnumAdapters1(a, &adapter)); ++a)
        {
            IDXGIOutput* output = nullptr;
            for (UINT i = 0; SUCCEEDED(adapter->EnumOutputs(i, &output)); ++i)
            {
                IDXGIOutput6* advanced = nullptr;
                if (SUCCEEDED(output->QueryInterface(IID_PPV_ARGS(&advanced))))
                {
                    DXGI_OUTPUT_DESC1 desc {};
                    if (SUCCEEDED(advanced->GetDesc1(&desc)) && desc.Monitor == monitor)
                        info.range = desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                            ? DisplayRange::HDR : DisplayRange::SDR;
                    advanced->Release();
                }
                output->Release();
            }
            adapter->Release();
        }
        factory->Release();
        return info;
#else
        return {};
#endif
    }

    DisplayInfo WindowContext::getDisplayInfo() const
    {
        HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        if (monitor != displayMonitor)
        {
            displayMonitor = monitor;
            displayInfo = queryDisplayInfo(monitor);
        }
        return displayInfo;
    }

    double WindowContext::getDisplayRefreshRate() const
    {
        return queryWin32RefreshRate(hwnd);
    }

    void WindowContext::wakeEventLoop()
    {
        // Post a no-op message so a loop blocked in MsgWaitForMultipleObjectsEx
        // returns at once. PostMessage is thread-safe, so a cross-thread invalidate /
        // requestFrame / breakEventLoop is observed immediately.
        ::PostMessage(hwnd, WM_NULL, 0, 0);
    }

    void WindowContext::runEventLoop()
    {
        EventLoop* loop = window_peers::activeEventLoop();
        if (!loop)
        {
            return;
        }

        MSG msg;
        ::ZeroMemory(&msg, sizeof(msg));

        HANDLE timer = ::CreateWaitableTimerExW(nullptr, nullptr,
            CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!timer)
        {
            timer = ::CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
        }

        while (loop->isRunning())
        {
            while (::PeekMessage(&msg, NULL, 0, 0, PM_REMOVE))
            {
                if (msg.message == WM_QUIT)
                {
                    loop->quit();
                    break;
                }

                ::TranslateMessage(&msg);
                ::DispatchMessage(&msg);
            }

            if (!loop->isRunning())
            {
                break;
            }

            loop->dispatchFrames();

            if (!loop->isRunning())
            {
                break;
            }

            const u32 timeout = loop->computeWaitTimeoutMs(Time::us());
            if (timeout == 0)
            {
                continue;
            }

            if (timeout == EventLoopState::WAIT_INFINITE)
            {
                ::MsgWaitForMultipleObjectsEx(0, nullptr, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            }
            else if (timer)
            {
                // Negative due time is relative, in 100 ns units. Wait on the timer
                // (high-resolution) or any input, whichever comes first.
                LARGE_INTEGER due;
                due.QuadPart = -(LONGLONG(timeout) * 10000);
                ::SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);

                HANDLE handles[1] = { timer };
                ::MsgWaitForMultipleObjectsEx(1, handles, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            }
            else
            {
                // No timer object available: fall back to the coarse timeout.
                ::MsgWaitForMultipleObjectsEx(0, nullptr, DWORD(timeout), QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            }
        }

        if (timer)
        {
            ::CloseHandle(timer);
        }
    }

} // namespace mango

#include "../window_registry.hpp"
MANGO_REGISTER_WINDOW_BACKEND(Win32, createWin32Backend);
