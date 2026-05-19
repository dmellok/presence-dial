#include "factory_reset.h"
#include "config/pins.h"

#include <Arduino.h>

namespace factory_reset {

static constexpr uint32_t HOLD_MS = 5000;
static uint32_t press_start_ms = 0;
static bool     is_held        = false;
static bool     fired          = false;  // prevents repeat firing while still held
static bool     pending        = false;  // consumed by main via long_press_pending()

void begin() {
  pinMode(PIN_USER_BTN, INPUT_PULLUP);
}

void poll() {
  const bool pressed = (digitalRead(PIN_USER_BTN) == LOW);
  const uint32_t now = millis();

  if (pressed && !is_held) {
    is_held = true;
    fired = false;
    press_start_ms = now;
  } else if (!pressed && is_held) {
    is_held = false;
  }

  if (is_held && !fired && (now - press_start_ms) >= HOLD_MS) {
    fired = true;
    pending = true;
    Serial.println("[factory_reset] 5s hold detected; dialog pending");
  }
}

bool long_press_pending() {
  const bool p = pending;
  pending = false;
  return p;
}

}  // namespace factory_reset
