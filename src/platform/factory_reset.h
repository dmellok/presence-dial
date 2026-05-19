#pragma once

// Factory-reset gesture: Flash button (GPIO0) held LOW for 5 seconds raises a
// pending flag; main pulls the flag and pops a confirmation dialog via
// ui_root before wiping NVS. (M3 wiped immediately because no launcher yet;
// M4 wraps the dialog around it.)
//
// Polled from the main loop — no interrupts, since GPIO0 doubles as the boot
// strap and pin-change ISRs on it are fragile during boot.

namespace factory_reset {

  void begin();
  void poll();

  // One-shot: returns true exactly once after a 5s hold completes, then
  // resets internally. Main loop calls this each tick and routes to the UI.
  bool long_press_pending();

}  // namespace factory_reset
