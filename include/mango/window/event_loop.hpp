/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <vector>
#include <mango/core/configure.hpp>
#include <mango/window/window.hpp>

namespace mango
{

    namespace window_peers
    {
        bool isEventLoopPump(const Window* window);
    }

    // -----------------------------------------------------------------------
    // EventLoop
    // -----------------------------------------------------------------------

    // Multi-window frame pump. attach/detach are safe from onFrame:
    // destroying another registered window during a callback must not
    // use-after-free, and a window attached mid-dispatch waits until the
    // next cycle (registration ids, not raw pointers, are snapshotted).
    class EventLoop : private NonCopyable
    {
    public:
        EventLoop();
        ~EventLoop();

        void attach(Window& window, const EventLoopConfig& config = {});
        void detach(Window& window);
        void clear();

        // Blocks until quit() is called. The first attached window drives the native pump.
        void run();

        void quit();
        bool isRunning() const;

        // Used by platform backends while run() is active.
        void dispatchFrames();
        u32 computeWaitTimeoutMs(u64 now_us) const;

        // One dispatchFrames() without the native pump. For tests and tools that
        // drive the loop themselves; no-op while run() is already active.
        void pumpOnce();

    private:
        friend class Window;
        friend bool window_peers::isEventLoopPump(const Window* window);

        struct Registration
        {
            Window* window = nullptr;
            u64 id = 0;
        };

        Window* findWindow(u64 id) const;

        std::vector<Registration> m_windows;
        u64 m_next_id = 1;
        Window* m_pump = nullptr;
        bool m_running = false;
    };

} // namespace mango
