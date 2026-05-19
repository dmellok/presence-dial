#pragma once

#include <Arduino_GFX_Library.h>

// Display platform layer: GC9A01 over HSPI via Arduino_GFX. Apps draw into a
// PSRAM-backed Arduino_Canvas and call push() once per frame; the canvas
// streams the whole 240×240 RGB565 buffer to the panel in one SPI burst at
// 80 MHz. Direct-to-panel drawing tears on this part because the GC9A01
// scans continuously.

namespace display {

  void begin();

  // Drive the backlight enable line high. Call once the first frame has been
  // pushed so the user never sees stale framebuffer noise on cold boot.
  void backlight_on();

  // Set backlight brightness 0..100 (PWM duty on PIN_TFT_BLK via LEDC).
  // 0 = off, 100 = full. Persists until next call.
  void set_brightness(uint8_t pct);

  // Off-screen drawing surface backed by PSRAM. Inherits all Arduino_GFX
  // methods (fillScreen, drawBitmap, setCursor/print, etc.).
  Arduino_Canvas* canvas();

  // Direct read of the underlying RGB565 framebuffer (W×H pixels, 2 bytes
  // each). Live pointer — the canvas keeps being mutated by dial::tick on
  // every dirty frame, so callers running from another task may see a
  // partially-rendered frame. Used by the web UI's screenshot endpoint;
  // tearing is acceptable for a debug capture.
  const uint16_t* framebuffer();
  int             framebuffer_w();
  int             framebuffer_h();

  // Push the canvas buffer to the panel. Blocking SPI transfer (~12 ms at
  // 80 MHz for a full 240×240 frame).
  void push();

  // Underlying Arduino_GFX panel handle for direct drawing (boot status
  // text, etc.) before the canvas-based app is online.
  Arduino_GFX* gfx();

}  // namespace display
