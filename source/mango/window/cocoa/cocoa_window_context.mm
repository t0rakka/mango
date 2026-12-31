/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/core/exception.hpp>
#include "cocoa_input.hpp"
#include "cocoa_window.h"
#include "../window_peers.hpp"
#include <mango/window/event_loop.hpp>

#if defined(MANGO_ENABLE_COCOA)

#import <QuartzCore/QuartzCore.h>

// AppKit tracks cursor rectangles across window boundaries and full screen.
@interface MangoContentView : NSView
@property(nonatomic) BOOL cursorHidden;
@end

@implementation MangoContentView
- (void)resetCursorRects
{
    [super resetCursorRects];
    if (self.cursorHidden)
    {
        static NSCursor* blank = [] {
            NSImage* image = [[NSImage alloc] initWithSize:NSMakeSize(1, 1)];
            NSCursor* cursor = [[NSCursor alloc] initWithImage:image hotSpot:NSZeroPoint];
            [image release];
            return cursor;
        }();
        [self addCursorRect:[self visibleRect] cursor:blank];
    }
}
@end

namespace mango
{

    void WindowContext::updateMetalDrawableSize()
    {
        if (!layer || !content_view)
        {
            return;
        }

        NSView* view = (__bridge NSView*)content_view;
        CAMetalLayer* metalLayer = (__bridge CAMetalLayer*)layer;
        NSRect frame = [view convertRectToBacking:[view bounds]];
        metalLayer.drawableSize = CGSizeMake(frame.size.width, frame.size.height);
    }

    bool WindowContext::init(Window* owner, int width, int height, u32 flags, const char* title)
    {
        is_opengl = (flags & Window::API_OPENGL) != 0;
        is_vulkan = (flags & Window::API_VULKAN) != 0;

        cocoa::initApplication();

        unsigned int styleMask = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
            NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;

        if (flags & Window::DISABLE_RESIZE)
        {
            styleMask &= ~NSWindowStyleMaskResizable;
        }

        // AppKit restores this content size in points after native fullscreen.
        if (width <= 0 || height <= 0)
        {
            NSRect screen = [[NSScreen mainScreen] frame];
            width = int(screen.size.width / 2);
            height = int(screen.size.height / 2);
        }
        NSRect frame = NSMakeRect(0, 0, width, height);

        CustomNSWindow* win = [[CustomNSWindow alloc]
            initWithContentRect:frame
            styleMask:styleMask
            backing:NSBackingStoreBuffered
            defer:NO];

        if (!win)
        {
            return false;
        }

        MangoContentView* root = [[MangoContentView alloc] initWithFrame:frame];
        [win setContentView:root];
        [root release];

        win->mangoWindow = owner;
        ns_window = (__bridge void*)win;

        [win center];
        [win setAcceptsMouseMovedEvents:YES];
        [win setTitle:[NSString stringWithUTF8String:title]];
        [win setReleasedWhenClosed:NO];
        [win setMinSize:NSMakeSize(32, 32)];
        [win createMenu];

        if ([win respondsToSelector:@selector(setRestorable:)])
        {
            [win setRestorable:NO];
        }

        // Enable AppKit native (window-level) fullscreen. This keeps the same window,
        // content view and CAMetalLayer when toggling fullscreen, so the Vulkan surface
        // stays valid and the swapchain recreates via the normal windowDidResize path.
        if (!(flags & Window::DISABLE_RESIZE))
        {
            [win setCollectionBehavior:NSWindowCollectionBehaviorFullScreenPrimary];
        }

        if (content_view)
        {
            ns_delegate = cocoa::createWindowDelegate(owner, content_view);
            [win setDelegate:(__bridge id)ns_delegate];
        }

        return true;
    }

    bool WindowContext::captureMouse(bool enable)
    {
        // AppKit sends dragged and mouse-up events to the originating view.
        return !enable || [NSEvent pressedMouseButtons] != 0;
    }

    bool WindowContext::supportsPointerLock() const
    {
        return true;
    }

    void WindowContext::beginPointerLock()
    {
        NSWindow* win = (__bridge NSWindow*)ns_window;
        if ([win isKeyWindow] && CGAssociateMouseAndMouseCursorPosition(false) == kCGErrorSuccess)
        {
            disassociated = true;
            pointerLocked();
        }
        else
            unlockPointer(PointerLockReason::Denied);
    }

    void WindowContext::endPointerLock()
    {
        if (disassociated)
        {
            CGAssociateMouseAndMouseCursorPosition(true);
            disassociated = false;
        }
    }

    void WindowContext::updateCursor()
    {
        NSWindow* win = (__bridge NSWindow*)ns_window;
        MangoContentView* root = (MangoContentView*)[win contentView];
        root.cursorHidden = !showCursor();
        [win invalidateCursorRectsForView:root];
    }

    void WindowContext::attachContentView(Window* owner, void* view)
    {
        if (!view || content_view)
        {
            return;
        }

        NSView* nsView = (__bridge NSView*)view;
        CustomNSWindow* win = (__bridge CustomNSWindow*)ns_window;

        content_view = (__bridge void*)[nsView retain];
        [[win contentView] addSubview:nsView];
        cocoa::trackContentView(nsView, win);

        ns_delegate = cocoa::createWindowDelegate(owner, content_view);
        [win setDelegate:(__bridge id)ns_delegate];
    }

    void WindowContext::shutdown()
    {
        if (!ns_window)
        {
            return;
        }

        CustomNSWindow* win = (__bridge CustomNSWindow*)ns_window;

        [win setDelegate:nil];
        if (ns_delegate)
        {
            [(id)(__bridge id)ns_delegate release];
            ns_delegate = nullptr;
        }

        if (content_view)
        {
            [(NSView*)(__bridge id)content_view release];
            content_view = nullptr;
        }

        layer = nullptr;
        [win close];
        [win release];
        ns_window = nullptr;

        // Destroying a non-pump window must not stop the shared NSApp run loop.
        if (window_peers::isEventLoopPump(owner))
        {
            [NSApp stop:nil];
        }
    }

    WindowContext::~WindowContext()
    {
        shutdown();
    }

    void WindowContext::toggleFullscreen()
    {
        if (!content_view || !ns_window)
        {
            return;
        }

        CustomNSWindow* win = (__bridge CustomNSWindow*)ns_window;
        cocoa::toggleViewFullscreen(win->mangoWindow, this, win, (__bridge NSView*)content_view);
    }

    bool WindowContext::isFullscreen() const
    {
        if (ns_window)
        {
            NSWindow* win = (__bridge NSWindow*)ns_window;
            return ([win styleMask] & NSWindowStyleMaskFullScreen) != 0;
        }

        return false;
    }

    math::int32x2 WindowContext::getContentSize() const
    {
        if (!content_view)
        {
            return math::int32x2(0, 0);
        }

        // Use the view's own bounds (the coordinate space convertRectToBacking
        // expects) so the reported size matches the Metal drawable / swapchain
        // extent exactly. [view frame] is in the superview's coordinate space and
        // could diverge across reparenting (e.g. fullscreen enter/exit).
        NSView* view = (__bridge NSView*)content_view;
        NSRect rect = [view convertRectToBacking:[view bounds]];
        return math::int32x2(int(rect.size.width), int(rect.size.height));
    }

} // namespace mango

#endif // defined(MANGO_ENABLE_COCOA)
