/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2027 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

namespace mango
{
    enum class PointerLockState { Unlocked, Pending, Locked };
    enum class PointerLockReason { Requested, Released, Escaped, FocusLost, Denied, Unsupported, Lost };

    // Window-thread API shared by native windows and browser canvases.
    // Capture tracks a drag. Lock hides the cursor and provides relative motion.
    class PointerInput
    {
        friend struct WindowBackend;
        PointerLockState m_state = PointerLockState::Unlocked;
        bool m_capture = false;

    protected:
        PointerInput() = default;
        PointerInput(const PointerInput&) = delete;
        PointerInput& operator=(const PointerInput&) = delete;
        virtual ~PointerInput() = default;
        virtual bool captureMouse(bool enable) = 0;
        virtual void beginPointerLock() = 0;
        virtual void endPointerLock() = 0;

        void pointerLocked()
        {
            if (m_state == PointerLockState::Pending)
            {
                m_state = PointerLockState::Locked;
                onPointerLockChanged(m_state, PointerLockReason::Requested);
            }
        }

        void unlockPointer(PointerLockReason reason)
        {
            if (m_state == PointerLockState::Unlocked)
                return;
            m_state = PointerLockState::Unlocked;
            endPointerLock();
            onPointerLockChanged(m_state, reason);
        }

        void captureLost() { m_capture = false; }

        void pointerFocus(bool focused)
        {
            if (!focused)
            {
                setMouseCapture(false);
                unlockPointer(PointerLockReason::FocusLost);
            }
            onFocus(focused);
        }

    public:
        // Call on button down and release on button up. Some systems only
        // support capture during a drag. Query the actual result if required.
        bool setMouseCapture(bool enable)
        {
            if (m_capture == enable)
                return true;
            if (enable && m_state != PointerLockState::Unlocked)
                return false;
            if (!captureMouse(enable))
                return false;
            m_capture = enable;
            return true;
        }

        bool isMouseCaptured() const { return m_capture; }
        virtual bool supportsPointerLock() const = 0;
        PointerLockState getPointerLockState() const { return m_state; }
        bool isPointerLocked() const { return m_state == PointerLockState::Locked; }

        // Completion can be synchronous. A pending browser request may wait
        // for the next input gesture. Release cancels a pending request too.
        void requestPointerLock()
        {
            if (m_state != PointerLockState::Unlocked)
                return;
            if (!supportsPointerLock())
            {
                onPointerLockChanged(m_state, PointerLockReason::Unsupported);
                return;
            }
            setMouseCapture(false);
            m_state = PointerLockState::Pending;
            onPointerLockChanged(m_state, PointerLockReason::Requested);
            if (m_state == PointerLockState::Pending)
                beginPointerLock();
        }

        void releasePointerLock() { unlockPointer(PointerLockReason::Released); }

        virtual void onPointerLockChanged(PointerLockState, PointerLockReason) {}
        // Relative device motion, independent of absolute backing-pixel coordinates.
        virtual void onMouseRelative(double, double) {}
        virtual void onFocus(bool) {}
    };
}
