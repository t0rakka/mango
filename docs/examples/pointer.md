# Drag capture and pointer lock

Build `vkpointer` on desktop or open `/wgpupointer/` on the WebGPU example
server. Both use [the same example](../../examples/pointer.cpp). Drag with
the left button and move outside the window. Release the button, then press
**L** to move the crosshair using relative motion. **Escape** releases the lock.

Native windows and WebGPU canvases share [PointerInput](../../include/mango/window/pointer.hpp).
Call its methods on the window thread.

* For a slider or selection, call `setMouseCapture(true)` on button down and
  `setMouseCapture(false)` on button up. Check `isMouseCaptured()` for the
  current state. Some systems only support capture during a drag.
* For gameplay, call `requestPointerLock()` from a click or key press. This
  ends drag capture. Wait for `PointerLockState::Locked` before using
  `onMouseRelative(double dx, double dy)`. The lock hides the cursor.
* Call `releasePointerLock()` when opening a menu. This also cancels a
  pending request. Focus loss releases both capture and lock before
  `onFocus(false)`. Clear held buttons there and let the player resume explicitly.

Watch `onPointerLockChanged(PointerLockState state, PointerLockReason reason)`
for transitions. A request can complete before the call returns or stay
`Pending` until a browser gesture or compositor response. Treat an unexpected
return to `Unlocked` as a chance to pause or switch to absolute input.
Browsers may report a lost lock without identifying the key that released it.

`supportsPointerLock()` reports capability. Permission can still be denied.
For Xlib and XCB, build with libXi and xcb-xinput respectively and use an
X server supporting XInput 2.1. Wayland requires the pointer constraints
and relative pointer protocols.
