#include "display.h"
#include "config/pins.h"

#include <Arduino.h>
#include <Arduino_GFX_Library.h>

namespace display {

static constexpr int W = 240;
static constexpr int H = 240;

static Arduino_DataBus* s_bus    = nullptr;
static Arduino_GFX*     s_gfx    = nullptr;
static Arduino_Canvas*  s_canvas = nullptr;

void begin() {
  pinMode(PIN_TFT_BLK, OUTPUT);
  digitalWrite(PIN_TFT_BLK, LOW);

  s_bus = new Arduino_HWSPI(PIN_TFT_DC, PIN_TFT_CS, PIN_TFT_SCLK, PIN_TFT_MOSI, PIN_TFT_MISO);
  s_gfx = new Arduino_GC9A01(s_bus, PIN_TFT_RST, 0 /*rotation*/, true /*IPS*/);
  // 80 MHz SPI cuts a full-frame push from ~23 ms (40 MHz default) to ~12 ms.
  // GC9A01 datasheet rates SCK up to 100 MHz; plenty of margin.
  s_gfx->begin(80000000);
  s_gfx->fillScreen(BLACK);

  // PSRAM-backed off-screen buffer. begin() allocates ~115 KB from SPIRAM.
  s_canvas = new Arduino_Canvas(W, H, s_gfx);
  if (!s_canvas->begin()) {
    Serial.println("[display] canvas alloc failed");
  }
}

// LEDC PWM channel for the backlight. 8-bit resolution → 0..255 duty.
// 20 kHz frequency keeps the switching above audible.
static constexpr int BL_LEDC_CHANNEL  = 0;
static constexpr int BL_LEDC_FREQ     = 20000;
static constexpr int BL_LEDC_RES_BITS = 8;
static bool s_bl_pwm_inited = false;

static void ensure_bl_pwm() {
  if (s_bl_pwm_inited) return;
  ledcSetup(BL_LEDC_CHANNEL, BL_LEDC_FREQ, BL_LEDC_RES_BITS);
  ledcAttachPin(PIN_TFT_BLK, BL_LEDC_CHANNEL);
  s_bl_pwm_inited = true;
}

void set_brightness(uint8_t pct) {
  if (pct > 100) pct = 100;
  ensure_bl_pwm();
  ledcWrite(BL_LEDC_CHANNEL, ((uint32_t)pct * 255) / 100);
}

void backlight_on() {
  set_brightness(100);
}

Arduino_Canvas* canvas() { return s_canvas; }
Arduino_GFX*    gfx()    { return s_gfx; }

const uint16_t* framebuffer() {
  return s_canvas ? s_canvas->getFramebuffer() : nullptr;
}
int framebuffer_w() { return W; }
int framebuffer_h() { return H; }

void push() {
  if (s_canvas) s_canvas->flush();
}

}  // namespace display
