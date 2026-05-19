#pragma once

// MaTouch ESP32-S3 Round 1.28" TFT — verified pin assignments. See docs/SPEC.md §2.

// TFT (GC9A01) — HSPI bus, active-high backlight
#define PIN_TFT_BLK    45
#define PIN_TFT_RST    11
#define PIN_TFT_CS     15
#define PIN_TFT_DC     21
#define PIN_TFT_MOSI   13
#define PIN_TFT_MISO   12
#define PIN_TFT_SCLK   14

// Touch (CST816S) — I2C
#define PIN_TOUCH_SDA  38
#define PIN_TOUCH_SCL  39
#define PIN_TOUCH_RST  16
#define PIN_TOUCH_INT  40

// MicroSD card — FSPI bus, separate from the TFT's HSPI. Per the Makerfabs
// MaTouch ESP32-S3 Round 1.28" reference example.
#define PIN_SD_SCK     42
#define PIN_SD_MISO    41
#define PIN_SD_MOSI     2
#define PIN_SD_CS       1

// User button: silkscreen "Flash" button, wired to GPIO0. Held LOW while
// pressed. Used for the 5-second factory-reset gesture (see SPEC §5).
#define PIN_USER_BTN    0
