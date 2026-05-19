#include "touch.h"
#include "config/pins.h"

#include <Arduino.h>
#include <CST816S.h>

namespace touch {

static CST816S* dev = nullptr;

static int16_t  s_last_x        = 0;
static int16_t  s_last_y        = 0;
static bool     s_pressed       = false;
static uint32_t s_last_event_ms = 0;

// The fbiego CST816S driver is IRQ-driven: available() only returns true
// when a new event has fired. Between events (chip emits ~100Hz during
// continuous touch but with jitter), we latch the press state so the app
// sees one clean press span per finger contact.
//
// Release detection is two-pronged:
//   * Explicit chip "up" event (data.event == 1) — preferred
//   * 80ms failsafe — declares release if no event in that window
static constexpr uint32_t RELEASE_TIMEOUT_MS = 80;

void begin() {
  dev = new CST816S(PIN_TOUCH_SDA, PIN_TOUCH_SCL, PIN_TOUCH_RST, PIN_TOUCH_INT);
  dev->begin();
}

void poll(bool& pressed, int& x, int& y) {
  if (dev->available()) {
    const int16_t tx = dev->data.x;
    const int16_t ty = dev->data.y;
    const uint8_t e  = dev->data.event;   // 0=down, 1=up, 2=contact

    if (e == 1) {
      s_pressed = false;
    } else if (!(tx == 0 && ty == 0)) {
      // (0,0) is the CST816S's spurious boot event; ignore.
      s_last_x        = tx;
      s_last_y        = ty;
      s_pressed       = true;
      s_last_event_ms = millis();
    }
  }

  if (s_pressed && (millis() - s_last_event_ms) > RELEASE_TIMEOUT_MS) {
    s_pressed = false;
  }

  pressed = s_pressed;
  x       = s_last_x;
  y       = s_last_y;
}

}  // namespace touch
