/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include "cocoa_input.hpp"

#if defined(MANGO_ENABLE_COCOA)

#import <Cocoa/Cocoa.h>
#include <mango/filesystem/filesystem.hpp>

namespace mango::cocoa
{

    Keycode translateKeyCode(u32 code)
    {
        static const Keycode table [] =
        {
            KEYCODE_A,               // 0x00
            KEYCODE_S,               // 0x01
            KEYCODE_D,               // 0x02
            KEYCODE_F,               // 0x03
            KEYCODE_H,               // 0x04
            KEYCODE_G,               // 0x05
            KEYCODE_Z,               // 0x06
            KEYCODE_X,               // 0x07
            KEYCODE_C,               // 0x08
            KEYCODE_V,               // 0x09
            KEYCODE_NONE,            // 0x0a
            KEYCODE_B,               // 0x0b
            KEYCODE_Q,               // 0x0c
            KEYCODE_W,               // 0x0d
            KEYCODE_E,               // 0x0e
            KEYCODE_R,               // 0x0f
            KEYCODE_Y,               // 0x10
            KEYCODE_T,               // 0x11
            KEYCODE_1,               // 0x12
            KEYCODE_2,               // 0x13
            KEYCODE_3,               // 0x14
            KEYCODE_4,               // 0x15
            KEYCODE_6,               // 0x16
            KEYCODE_5,               // 0x17
            KEYCODE_NONE,            // 0x18
            KEYCODE_9,               // 0x19
            KEYCODE_7,               // 0x1a
            KEYCODE_NONE,            // 0x1b
            KEYCODE_8,               // 0x1c
            KEYCODE_0,               // 0x1d
            KEYCODE_NONE,            // 0x1e
            KEYCODE_O,               // 0x1f
            KEYCODE_U,               // 0x20
            KEYCODE_NONE,            // 0x21
            KEYCODE_I,               // 0x22
            KEYCODE_P,               // 0x23
            KEYCODE_RETURN,          // 0x24
            KEYCODE_L,               // 0x25
            KEYCODE_J,               // 0x26
            KEYCODE_NONE,            // 0x27
            KEYCODE_K,               // 0x28
            KEYCODE_NONE,            // 0x29
            KEYCODE_NONE,            // 0x2a
            KEYCODE_NONE,            // 0x2b
            KEYCODE_SLASH,           // 0x2c
            KEYCODE_N,               // 0x2d
            KEYCODE_M,               // 0x2e
            KEYCODE_NONE,            // 0x2f
            KEYCODE_TAB,             // 0x30
            KEYCODE_SPACE,           // 0x31
            KEYCODE_NONE,            // 0x32
            KEYCODE_BACKSPACE,       // 0x33
            KEYCODE_NONE,            // 0x34
            KEYCODE_ESC,             // 0x35
            KEYCODE_NONE,            // 0x36
            KEYCODE_NONE,            // 0x37
            KEYCODE_LEFT_SHIFT,      // 0x38
            KEYCODE_CAPS_LOCK,       // 0x39
            KEYCODE_LEFT_ALT,        // 0x3a
            KEYCODE_LEFT_CONTROL,    // 0x3b
            KEYCODE_RIGHT_SHIFT,     // 0x3c
            KEYCODE_RIGHT_ALT,       // 0x3d
            KEYCODE_RIGHT_CONTROL,   // 0x3e
            KEYCODE_NONE,            // 0x3f
            KEYCODE_NONE,            // 0x40
            KEYCODE_DECIMAL,         // 0x41
            KEYCODE_NONE,            // 0x42
            KEYCODE_MULTIPLY,        // 0x43
            KEYCODE_NONE,            // 0x44
            KEYCODE_ADDITION,        // 0x45
            KEYCODE_NONE,            // 0x46
            KEYCODE_NUMLOCK,         // 0x47
            KEYCODE_NONE,            // 0x48
            KEYCODE_NONE,            // 0x49
            KEYCODE_NONE,            // 0x4a
            KEYCODE_DIVIDE,          // 0x4b
            KEYCODE_ENTER,           // 0x4c
            KEYCODE_NONE,            // 0x4d
            KEYCODE_SUBTRACT,        // 0x4e
            KEYCODE_NONE,            // 0x4f
            KEYCODE_NONE,            // 0x50
            KEYCODE_NONE,            // 0x51
            KEYCODE_NUMPAD0,         // 0x52
            KEYCODE_NUMPAD1,         // 0x53
            KEYCODE_NUMPAD2,         // 0x54
            KEYCODE_NUMPAD3,         // 0x55
            KEYCODE_NUMPAD4,         // 0x56
            KEYCODE_NUMPAD5,         // 0x57
            KEYCODE_NUMPAD6,         // 0x58
            KEYCODE_NUMPAD7,         // 0x59
            KEYCODE_NONE,            // 0x5a
            KEYCODE_NUMPAD8,         // 0x5b
            KEYCODE_NUMPAD9,         // 0x5c
            KEYCODE_NONE,            // 0x5d
            KEYCODE_NONE,            // 0x5e
            KEYCODE_NONE,            // 0x5f
            KEYCODE_F5,              // 0x60
            KEYCODE_F6,              // 0x61
            KEYCODE_F7,              // 0x62
            KEYCODE_F3,              // 0x63
            KEYCODE_F8,              // 0x64
            KEYCODE_F9,              // 0x65
            KEYCODE_NONE,            // 0x66
            KEYCODE_F11,             // 0x67
            KEYCODE_NONE,            // 0x68
            KEYCODE_NONE,            // 0x69
            KEYCODE_NONE,            // 0x6a
            KEYCODE_NONE,            // 0x6b
            KEYCODE_NONE,            // 0x6c
            KEYCODE_F10,             // 0x6d
            KEYCODE_NONE,            // 0x6e
            KEYCODE_F12,             // 0x6f
            KEYCODE_NONE,            // 0x70
            KEYCODE_NONE,            // 0x71
            KEYCODE_INSERT,          // 0x72
            KEYCODE_HOME,            // 0x73
            KEYCODE_PAGE_UP,         // 0x74
            KEYCODE_DELETE,          // 0x75
            KEYCODE_F4,              // 0x76
            KEYCODE_END,             // 0x77
            KEYCODE_F2,              // 0x78
            KEYCODE_PAGE_DOWN,       // 0x79
            KEYCODE_F1,              // 0x7a
            KEYCODE_LEFT,            // 0x7b
            KEYCODE_RIGHT,           // 0x7c
            KEYCODE_DOWN,            // 0x7d
            KEYCODE_UP,              // 0x7e
            KEYCODE_NONE,            // 0x7f
        };

        if (code >= 128)
        {
            return KEYCODE_NONE;
        }

        return table[code];
    }

    u32 translateKeyMask(unsigned long flags)
    {
        u32 mask = 0;
        if (flags & NSEventModifierFlagControl) mask |= KEYMASK_CONTROL;
        if (flags & NSEventModifierFlagShift)   mask |= KEYMASK_SHIFT;
        if (flags & NSEventModifierFlagCommand) mask |= KEYMASK_SUPER;
        return mask;
    }

    void setKeyState(WindowContext* context, Keycode code, bool press)
    {
        const int keyIndex = int(code) >> 5;
        const int keyMask = 1 << (int(code) & 31);

        if (press)
        {
            context->keystate[keyIndex] |= keyMask;
        }
        else
        {
            context->keystate[keyIndex] &= ~keyMask;
        }
    }

    void dispatchResize(Window* window, WindowContext* context, NSView* view, const NSRect& frame)
    {
        NSRect backing = [view convertRectToBacking:frame];

        // Do NOT set the CAMetalLayer drawableSize during resize. MoltenVK derives the
        // surface's currentExtent (and the swapchain it creates) from the layer's own
        // bounds, and sets drawableSize to match. Setting drawableSize ourselves from
        // the constraint-driven subview bounds (which can lag the layer bounds mid
        // resize) made the two diverge, so MoltenVK returned a drawable of a different
        // size than the swapchain was created with: VK_SUBOPTIMAL_KHR, and the cube was
        // clipped out leaving only the clear (the resize flicker). Letting MoltenVK own
        // drawableSize keeps it in lockstep with the swapchain extent.
        window->onResize(int(backing.size.width), int(backing.size.height));

        // Live window resize runs inside a modal event-tracking run loop, so the
        // normal runEventLoop() frame pump is suspended until the drag ends. Drive
        // a frame here (as win32/x11/wayland do) so the content re-renders at the
        // new extent instead of the compositor stretching the last drawable.
        window->invalidate();
        window->dispatchFrame();
    }

    void trackContentView(NSView* view, NSWindow* window)
    {
        view.translatesAutoresizingMaskIntoConstraints = NO;

        NSArray* verticalConstraints = [NSLayoutConstraint constraintsWithVisualFormat:@"V:|[subView]|"
                                                                               options:0
                                                                               metrics:nil
                                                                               views:@{ @"subView" : view }];

        NSArray* horizontalConstraints = [NSLayoutConstraint constraintsWithVisualFormat:@"H:|[subView]|"
                                                                                 options:0
                                                                                 metrics:nil
                                                                                 views:@{ @"subView" : view }];

        [[window contentView] addConstraints:verticalConstraints];
        [[window contentView] addConstraints:horizontalConstraints];
    }

    void viewKeyDown(Window* window, WindowContext* context, NSEvent* event)
    {
        if (event.isARepeat != YES)
        {
            u32 mask = translateKeyMask(event.modifierFlags);
            Keycode code = translateKeyCode(u32(event.keyCode));
            context->keyPress(code, mask);
            setKeyState(context, code, true);
        }
    }

    void viewKeyUp(Window* window, WindowContext* context, NSEvent* event)
    {
        Keycode code = translateKeyCode(u32(event.keyCode));
        window->onKeyRelease(code);
        setKeyState(context, code, false);
    }

    void viewFlagsChanged(Window* window, WindowContext* context, NSEvent* event)
    {
        const Keycode code = translateKeyCode(u32(event.keyCode));
        if (code == KEYCODE_NONE)
        {
            return;
        }

        const NSEventModifierFlags flags = event.modifierFlags;

        auto isDown = [&](Keycode kc) -> bool
        {
            const int keyIndex = int(kc);
            return (context->keystate[keyIndex >> 5] & (1u << (keyIndex & 31))) != 0;
        };

        auto applyModifier = [&](Keycode left, Keycode right, NSEventModifierFlags flag)
        {
            if (code != left && code != right)
            {
                return false;
            }

            const bool flagDown = (flags & flag) != 0;
            if (flagDown)
            {
                // This key changed while the modifier bit is still set: either it was
                // just pressed, or it was released while the other side is still held.
                const bool pressed = !isDown(code);
                setKeyState(context, code, pressed);
                if (pressed)
                {
                    window->onKeyPress(code, translateKeyMask(flags));
                }
                else
                {
                    window->onKeyRelease(code);
                }
            }
            else
            {
                // Modifier fully released — clear both sides.
                if (isDown(left))
                {
                    setKeyState(context, left, false);
                    window->onKeyRelease(left);
                }
                if (isDown(right))
                {
                    setKeyState(context, right, false);
                    window->onKeyRelease(right);
                }
            }
            return true;
        };

        if (applyModifier(KEYCODE_LEFT_SHIFT, KEYCODE_RIGHT_SHIFT, NSEventModifierFlagShift))
            return;
        if (applyModifier(KEYCODE_LEFT_CONTROL, KEYCODE_RIGHT_CONTROL, NSEventModifierFlagControl))
            return;
        if (applyModifier(KEYCODE_LEFT_ALT, KEYCODE_RIGHT_ALT, NSEventModifierFlagOption))
            return;
    }

    // Event location and view frame both converted to backing pixels so
    // Y flip uses the same space as onResize / swapchain extent (Retina).
    static
    void mousePositionInBacking(NSView* view, NSEvent* event, int& x, int& y)
    {
        NSPoint pos = [view convertPoint:[event locationInWindow] fromView:nil];
        NSRect frame = [view convertRectToBacking:[view frame]];
        pos = [view convertPointToBacking:pos];

        x = int(pos.x);
        y = int(frame.size.height - pos.y);
    }

    static
    void dispatchMouseMoveInternal(Window* window, NSView* view, NSEvent* event)
    {
        int x = 0;
        int y = 0;
        mousePositionInBacking(view, event, x, y);
        if (window->isPointerLocked())
            window->onMouseRelative([event deltaX], [event deltaY]);
        else
            window->onMouseMove(x, y);
    }

    void viewMouseMove(Window* window, NSView* view, NSEvent* event)
    {
        dispatchMouseMoveInternal(window, view, event);
    }

    void viewMouseClick(Window* window, NSView* view, NSEvent* event, MouseButton button, int clickCount)
    {
        int x = 0;
        int y = 0;
        mousePositionInBacking(view, event, x, y);
        window->onMouseClick(x, y, button, clickCount);
    }

    void viewScrollWheel(Window* window, NSView* view, NSEvent* event)
    {
        viewMouseClick(window, view, event, MOUSEBUTTON_WHEEL, int(event.deltaY * 10.0));
    }

    void viewDropFiles(Window* window, void* draggingInfo)
    {
        id<NSDraggingInfo> sender = (__bridge id<NSDraggingInfo>)draggingInfo;
        NSPasteboard* pasteboard = [sender draggingPasteboard];

        NSArray* classes = [NSArray arrayWithObject:[NSURL class]];
        NSDictionary* options = [NSDictionary dictionaryWithObject:[NSNumber numberWithBool:YES]
                                                            forKey:NSPasteboardURLReadingFileURLsOnlyKey];
        NSArray* fileURLs = [pasteboard readObjectsForClasses:classes options:options];

        int numberOfFiles = int([fileURLs count]);
        if (numberOfFiles <= 0)
        {
            return;
        }

        filesystem::FileIndex dropped;

        for (int i = 0; i < numberOfFiles; ++i)
        {
            NSString* path = [[fileURLs objectAtIndex:i] path];

            BOOL isDirectory;
            [[NSFileManager defaultManager] fileExistsAtPath:path isDirectory:&isDirectory];

            std::string s = [path UTF8String];
            if (isDirectory)
            {
                dropped.emplace(s + "/", 0, filesystem::FileInfo::Directory);
            }
            else
            {
                u64 size = [[[NSFileManager defaultManager] attributesOfItemAtPath:path error:nil] fileSize];
                dropped.emplace(s, size, 0);
            }
        }

        window->onDropFiles(dropped);
    }

    void toggleViewFullscreen(Window* window, WindowContext* context, NSWindow* nsWindow, NSView* view)
    {
        (void) window;
        (void) context;
        (void) view;

        // AppKit native (window-level) fullscreen. The old view-level
        // enterFullScreenMode: reparented the NSView into a temporary window, which
        // left the CAMetalLayer backing the Vulkan surface orphaned (frames rendered
        // but never composited -> gray window). toggleFullScreen: keeps the same
        // window, content view and layer intact; the resulting size change arrives
        // through the normal windowDidResize -> dispatchResize path and the swapchain
        // recreates exactly as it does for an ordinary resize.
        [nsWindow toggleFullScreen:nil];
    }

} // namespace mango::cocoa

#endif // defined(MANGO_ENABLE_COCOA)
