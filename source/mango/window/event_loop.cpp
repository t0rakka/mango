/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <mango/window/event_loop.hpp>
#include <mango/core/exception.hpp>
#include "window_peers.hpp"
#include "window_backend.hpp"

namespace mango
{

    EventLoop::EventLoop() = default;

    EventLoop::~EventLoop()
    {
        if (m_running)
        {
            quit();
        }
        clear();
    }

    Window* EventLoop::findWindow(u64 id) const
    {
        for (const Registration& entry : m_windows)
        {
            if (entry.id == id)
            {
                return entry.window;
            }
        }
        return nullptr;
    }

    void EventLoop::attach(Window& window, const EventLoopConfig& config)
    {
        for (const Registration& entry : m_windows)
        {
            if (entry.window == &window)
            {
                return;
            }
        }

        if (window.m_event_loop_runner && window.m_event_loop_runner != this)
        {
            window.m_event_loop_runner->detach(window);
        }

        window.m_event_loop.config = config;
        window.syncDisplayRefreshRate();

        m_windows.push_back({ &window, m_next_id++ });
        window.m_event_loop_runner = this;

        if (!m_pump)
        {
            m_pump = &window;
        }

        // Windows attached after run() started still need a live EventLoopState and
        // the same onEventLoopStarting hook the initial set got (device ready / show).
        if (m_running)
        {
            window.m_event_loop.reset();
            window.onEventLoopStarting();
            window.backend()->wakeEventLoop();
        }
    }

    void EventLoop::clear()
    {
        while (!m_windows.empty())
        {
            detach(*m_windows.back().window);
        }

        m_pump = nullptr;
    }

    void EventLoop::run()
    {
        if (m_running)
        {
            return;
        }

        if (!m_pump)
        {
            MANGO_EXCEPTION("[EventLoop] No windows registered.");
        }

        m_running = true;

        for (const Registration& entry : m_windows)
        {
            entry.window->syncDisplayRefreshRate();
            entry.window->m_event_loop.reset();
            entry.window->onEventLoopStarting();
        }

        window_peers::setActiveEventLoop(this);
        m_pump->backend()->runEventLoop();
        window_peers::setActiveEventLoop(nullptr);

        m_running = false;

        for (const Registration& entry : m_windows)
        {
            entry.window->m_event_loop.running = false;
        }
    }

    void EventLoop::quit()
    {
        if (!m_running)
        {
            return;
        }

        m_running = false;

        for (const Registration& entry : m_windows)
        {
            entry.window->m_event_loop.running = false;
            entry.window->backend()->wakeEventLoop();
        }
    }

    bool EventLoop::isRunning() const
    {
        return m_running;
    }

    void EventLoop::pumpOnce()
    {
        if (m_running)
        {
            return;
        }

        if (m_windows.empty())
        {
            return;
        }

        m_running = true;
        for (const Registration& entry : m_windows)
        {
            entry.window->m_event_loop.running = true;
        }

        dispatchFrames();

        for (const Registration& entry : m_windows)
        {
            entry.window->m_event_loop.running = false;
        }
        m_running = false;
    }

    void EventLoop::dispatchFrames()
    {
        if (!m_running)
        {
            return;
        }

        // Snapshot registration ids, not pointers. A callback may detach and
        // destroy another window (or allocate a new one that reuses the freed
        // address). Resolve each id against the live table before dispatching;
        // destroyed windows vanish, and windows attached mid-cycle wait until
        // the next dispatchFrames().
        std::vector<u64> snapshot;
        snapshot.reserve(m_windows.size());
        for (const Registration& entry : m_windows)
        {
            snapshot.push_back(entry.id);
        }

        for (u64 id : snapshot)
        {
            Window* window = findWindow(id);
            if (window && window->m_event_loop_runner == this)
            {
                window->dispatchFrame();
            }
        }
    }

    u32 EventLoop::computeWaitTimeoutMs(u64 now_us) const
    {
        if (m_windows.empty())
        {
            return EventLoopState::WAIT_INFINITE;
        }

        u32 timeout = EventLoopState::WAIT_INFINITE;

        for (const Registration& entry : m_windows)
        {
            const u32 window_timeout = entry.window->eventLoop().computeWaitTimeoutMs(now_us);

            if (window_timeout == 0)
            {
                return 0;
            }

            if (timeout == EventLoopState::WAIT_INFINITE)
            {
                timeout = window_timeout;
            }
            else if (window_timeout != EventLoopState::WAIT_INFINITE)
            {
                timeout = std::min(timeout, window_timeout);
            }
        }

        return timeout;
    }

    void EventLoop::detach(Window& window)
    {
        if (window.m_event_loop_runner == this)
        {
            window.m_event_loop_runner = nullptr;
        }

        m_windows.erase(std::remove_if(m_windows.begin(), m_windows.end(),
            [&] (const Registration& entry) { return entry.window == &window; }),
            m_windows.end());

        if (m_pump == &window)
        {
            m_pump = m_windows.empty() ? nullptr : m_windows.front().window;
        }
    }

} // namespace mango

namespace mango::window_peers
{

    bool isEventLoopPump(const Window* window)
    {
        EventLoop* loop = activeEventLoop();
        if (!loop || !window)
        {
            return false;
        }

        return loop->m_pump == window;
    }

} // namespace mango::window_peers
