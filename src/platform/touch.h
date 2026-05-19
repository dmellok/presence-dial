#pragma once

// Touch platform layer: CST816S capacitive controller over I2C. No LVGL —
// the app polls touch state once per frame and tracks press/release edges
// itself.

namespace touch {

  void begin();

  // Refresh internal state from the controller. Call once per frame.
  // On return:
  //   `pressed` is true iff a finger is currently down (latched across
  //              IRQ gaps with an 80ms release timeout as failsafe).
  //   `x`, `y`  are the last known coordinates (valid even briefly after
  //              release, ignore unless `pressed` is true).
  void poll(bool& pressed, int& x, int& y);

}
