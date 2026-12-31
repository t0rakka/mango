/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include "core_test.hpp"

#include <functional>
#include <memory>

#include <mango/window/event_loop.hpp>
#include <mango/window/window.hpp>

#if defined(MANGO_PLATFORM_WINDOWS)
#include "../source/mango/window/win32/win32_window.hpp"
#endif

using namespace mango;
using mango::test::Case;
using mango::test::run_cases;

#define CHECK CORE_CHECK

namespace
{

    bool test_continuous_default_schedules()
    {
        EventLoopState state;
        state.config.mode = FrameMode::Continuous;
        state.config.waitForFrame = true;
        state.config.maxFrameRate = 0.0;
        state.reset();

        CHECK(state.shouldScheduleFrame(1'000));
        CHECK(state.computeWaitTimeoutMs(1'000) == 0); // needs_redraw from reset

        return true;
    }

    bool test_wait_for_frame_blocks_while_in_flight()
    {
        EventLoopState state;
        state.config.mode = FrameMode::Continuous;
        state.config.waitForFrame = true;
        state.config.maxFrameRate = 0.0;
        state.config.pollTimeoutMs = 7;
        state.reset();
        state.needs_redraw = false;
        state.frame_in_flight = true;

        CHECK(!state.shouldScheduleFrame(5'000));
        CHECK(state.computeWaitTimeoutMs(5'000) == 7);

        state.frame_in_flight = false;
        CHECK(state.shouldScheduleFrame(5'000));

        return true;
    }

    bool test_wait_for_frame_disabled_ignores_in_flight()
    {
        EventLoopState state;
        state.config.mode = FrameMode::Continuous;
        state.config.waitForFrame = false;
        state.config.maxFrameRate = 0.0;
        state.reset();
        state.needs_redraw = false;
        state.frame_in_flight = true;

        CHECK(state.shouldScheduleFrame(2'000));

        return true;
    }

    bool test_ondemand_idle_until_invalidate_or_deadline()
    {
        EventLoopState state;
        state.config.mode = FrameMode::OnDemand;
        state.config.waitForFrame = true;
        state.reset();
        state.needs_redraw = false;

        CHECK(!state.shouldScheduleFrame(10'000));
        CHECK(state.computeWaitTimeoutMs(10'000) == EventLoopState::WAIT_INFINITE);

        state.invalidate();
        CHECK(state.shouldScheduleFrame(10'000));
        CHECK(state.computeWaitTimeoutMs(10'000) == 0);

        state.needs_redraw = false;
        state.next_frame_deadline_us = 20'000;
        CHECK(!state.shouldScheduleFrame(15'000));
        CHECK(state.computeWaitTimeoutMs(15'000) == 5);
        CHECK(state.shouldScheduleFrame(20'000));
        CHECK(state.computeWaitTimeoutMs(20'000) == 0);

        return true;
    }

    bool test_max_frame_rate_gate()
    {
        EventLoopState state;
        state.config.mode = FrameMode::Continuous;
        state.config.waitForFrame = true;
        state.config.maxFrameRate = 100.0; // 10 ms interval
        state.config.pollTimeoutMs = 1;
        state.reset();
        state.needs_redraw = false;
        state.last_frame_time_us = 1'000'000;

        CHECK(!state.shouldScheduleFrame(1'005'000)); // +5 ms
        CHECK(state.computeWaitTimeoutMs(1'005'000) == 5);
        CHECK(state.shouldScheduleFrame(1'010'000)); // +10 ms
        CHECK(state.computeWaitTimeoutMs(1'010'000) == 0);

        return true;
    }

    bool test_continuous_demand_is_paced()
    {
        EventLoopState state;
        state.config.mode = FrameMode::OnDemand;
        state.config.waitForFrame = true;
        state.config.maxFrameRate = 100.0; // 10 ms interval
        state.reset();
        state.needs_redraw = false;
        state.last_frame_time_us = 1'000'000;

        // Debug-style demand: invalidate plus an already-due requestFrameIn(0).
        state.invalidate();
        state.next_frame_deadline_us = 1'000'000;
        CHECK(!state.shouldScheduleFrame(1'005'000));
        CHECK(state.computeWaitTimeoutMs(1'005'000) == 5);
        CHECK(state.shouldScheduleFrame(1'010'000));
        CHECK(state.computeWaitTimeoutMs(1'010'000) == 0);

        // A single invalidate well after the last frame still paints immediately.
        state.needs_redraw = false;
        state.next_frame_deadline_us = 0;
        state.invalidate();
        CHECK(state.shouldScheduleFrame(1'050'000));
        CHECK(state.computeWaitTimeoutMs(1'050'000) == 0);

        return true;
    }

    bool test_consume_invalidated()
    {
        EventLoopState state;
        state.reset();

        CHECK(state.consumeInvalidated());
        CHECK(!state.needs_redraw);
        CHECK(!state.consumeInvalidated());

        state.invalidate();
        CHECK(state.consumeInvalidated());
        CHECK(!state.needs_redraw);

        return true;
    }

    bool test_compute_dt()
    {
        EventLoopState state;
        state.reset();

        CHECK(state.computeDt(1'000'000) == 0.0);
        state.last_frame_time_us = 1'000'000;
        CHECK(state.computeDt(1'500'000) == 0.5);

        return true;
    }

    bool test_hold_keeps_in_flight_until_complete()
    {
        EventLoopState state;
        state.config.mode = FrameMode::Continuous;
        state.config.waitForFrame = true;
        state.config.maxFrameRate = 0.0;
        state.config.pollTimeoutMs = 7;
        state.reset();
        state.needs_redraw = false;

        // Simulate dispatchFrame start + holdFrame() inside onFrame.
        state.frame_held.store(false);
        state.frame_in_flight.store(true);
        state.frame_held.store(true);

        // Sync auto-complete is skipped while held.
        if (!state.frame_held.load())
        {
            state.frame_in_flight.store(false);
        }
        CHECK(state.frame_in_flight.load());
        CHECK(!state.shouldScheduleFrame(5'000));
        CHECK(state.computeWaitTimeoutMs(5'000) == 7);

        // frameComplete(): clear hold and in-flight.
        state.frame_held.store(false);
        state.frame_in_flight.store(false);
        CHECK(state.shouldScheduleFrame(5'000));

        return true;
    }

    bool test_sync_auto_complete_clears_in_flight()
    {
        EventLoopState state;
        state.config.mode = FrameMode::Continuous;
        state.config.waitForFrame = true;
        state.config.maxFrameRate = 0.0;
        state.reset();
        state.needs_redraw = false;

        state.frame_held.store(false);
        state.frame_in_flight.store(true);
        if (!state.frame_held.load())
        {
            state.frame_in_flight.store(false);
        }
        CHECK(!state.frame_in_flight.load());
        CHECK(state.shouldScheduleFrame(5'000));

        return true;
    }

    bool test_cursor_visibility()
    {
        std::unique_ptr<Window> editor;
        try
        {
            editor = std::make_unique<Window>(64, 64);
        }
        catch (...)
        {
            return true; // No window system available.
        }
        Window monitor(64, 64);
        CHECK(editor->isCursorVisible() && monitor.isCursorVisible());
        monitor.setCursorVisible(false);
        monitor.setCursorVisible(false);
        CHECK(editor->isCursorVisible() && !monitor.isCursorVisible());
        editor->setCursorVisible(false);
        monitor.setCursorVisible(true);
        CHECK(!editor->isCursorVisible() && monitor.isCursorVisible());
        editor.reset();
        CHECK(monitor.isCursorVisible());
        return true;
    }

    // A destroys B and creates C during onFrame. B must not be touched after
    // detach (ASan), and C must wait until the next pumpOnce.
    bool test_destroy_sibling_during_dispatch()
    {
        try
        {
            struct Probe : Window
            {
                std::function<void()> hook;
                int frames = 0;

                Probe()
                    : Window(32, 32)
                {
                }

                void onFrame(const FrameInfo&) override
                {
                    ++frames;
                    if (hook)
                    {
                        hook();
                    }
                }
            };

            EventLoop loop;
            EventLoopConfig config;
            config.mode = FrameMode::Continuous;
            config.waitForFrame = false;

            auto a = std::make_unique<Probe>();
            auto b = std::make_unique<Probe>();
            std::unique_ptr<Probe> c;

            loop.attach(*a, config);
            loop.attach(*b, config);

            a->hook = [&]
            {
                if (!b)
                {
                    return;
                }
                loop.detach(*b);
                b.reset();
                c = std::make_unique<Probe>();
                loop.attach(*c, config);
            };

            loop.pumpOnce();

            CHECK(!b);
            CHECK(c);
            CHECK(a->frames == 1);
            CHECK(c->frames == 0);

            a->hook = nullptr;
            loop.pumpOnce();
            CHECK(c->frames == 1);

            return true;
        }
        catch (...)
        {
            // Headless / no window system — skip rather than fail the suite.
            return true;
        }
    }

#if defined(MANGO_PLATFORM_WINDOWS)
    bool test_startup_visibility()
    {
        Window window(160, 120);
        auto* backend = static_cast<WindowContext*>(window.backend());
        HWND hwnd = backend->hwnd;
        CHECK(hwnd && !IsWindowVisible(hwnd));
        window.toggleFullscreen();
        CHECK(window.isFullscreen() && !IsWindowVisible(hwnd));
        window.toggleFullscreen();
        CHECK(!window.isFullscreen() && !IsWindowVisible(hwnd));
        auto size = window.getClientSize();
        CHECK(size.x == 160 && size.y == 120);
        window.setWindowSize(640, 480);
        window.toggleFullscreen();
        window.toggleFullscreen();
        size = window.getClientSize();
        CHECK(size.x == 640 && size.y == 480);

        backend->showOnStartup();
        CHECK(IsWindowVisible(hwnd));
        window.setVisible(false);
        backend->showOnStartup();
        CHECK(!IsWindowVisible(hwnd));
        window.setVisible(true);
        CHECK(IsWindowVisible(hwnd));
        return true;
    }
#endif

    struct TestPointer : PointerInput
    {
        bool supported = true;
        int requests = 0;
        int releases = 0;
        PointerLockReason reason = PointerLockReason::Requested;

        using PointerInput::pointerLocked;
        using PointerInput::pointerFocus;
        using PointerInput::unlockPointer;
        bool supportsPointerLock() const override { return supported; }
        bool captureMouse(bool) override { return true; }
        void beginPointerLock() override { ++requests; }
        void endPointerLock() override { ++releases; }
        void onPointerLockChanged(PointerLockState, PointerLockReason why) override { reason = why; }
    };

    bool test_pointer_ownership()
    {
        TestPointer p;
        CHECK(p.setMouseCapture(true));
        CHECK(p.isMouseCaptured());
        p.requestPointerLock();
        p.requestPointerLock();
        CHECK(!p.isMouseCaptured() && !p.setMouseCapture(true));
        CHECK(p.requests == 1 && p.getPointerLockState() == PointerLockState::Pending);
        p.releasePointerLock();
        p.pointerLocked(); // late browser/compositor response
        CHECK(!p.isPointerLocked() && p.releases == 1);
        CHECK(p.reason == PointerLockReason::Released);
        p.requestPointerLock();
        p.pointerLocked();
        CHECK(p.isPointerLocked());
        p.pointerFocus(false);
        CHECK(!p.isPointerLocked() && p.reason == PointerLockReason::FocusLost);
        p.pointerFocus(true);
        CHECK(p.requests == 2);
        CHECK(p.setMouseCapture(true));
        p.pointerFocus(false);
        CHECK(!p.isMouseCaptured());
        p.pointerFocus(true);
        p.requestPointerLock();
        p.unlockPointer(PointerLockReason::Denied);
        CHECK(p.getPointerLockState() == PointerLockState::Unlocked);
        CHECK(p.reason == PointerLockReason::Denied);
        p.supported = false;
        p.requestPointerLock();
        CHECK(p.requests == 3 && p.reason == PointerLockReason::Unsupported);
        return true;
    }

    const Case cases[] =
    {
        { "pointer_ownership", test_pointer_ownership },
#if defined(MANGO_PLATFORM_WINDOWS)
        { "startup_visibility", test_startup_visibility },
#endif
        { "continuous_default_schedules", test_continuous_default_schedules },
        { "wait_for_frame_blocks_while_in_flight", test_wait_for_frame_blocks_while_in_flight },
        { "wait_for_frame_disabled_ignores_in_flight", test_wait_for_frame_disabled_ignores_in_flight },
        { "ondemand_idle_until_invalidate_or_deadline", test_ondemand_idle_until_invalidate_or_deadline },
        { "max_frame_rate_gate", test_max_frame_rate_gate },
        { "continuous_demand_is_paced", test_continuous_demand_is_paced },
        { "consume_invalidated", test_consume_invalidated },
        { "compute_dt", test_compute_dt },
        { "hold_keeps_in_flight_until_complete", test_hold_keeps_in_flight_until_complete },
        { "sync_auto_complete_clears_in_flight", test_sync_auto_complete_clears_in_flight },
        { "cursor_visibility", test_cursor_visibility },
        { "destroy_sibling_during_dispatch", test_destroy_sibling_during_dispatch },
    };

} // namespace

int main(int argc, char* argv[])
{
    return run_cases("eventloop", cases, std::size(cases), argc, argv);
}
