#include "ota.h"
#include "wifi_mgr.h"
#include "web.h"
#include "platform/display.h"

#include <Arduino.h>
#include <ArduinoOTA.h>
#include <ESPmDNS.h>
#include <WiFi.h>
#include <math.h>
#include <string.h>

namespace ota {

static String        s_hostname;
static bool          s_inited = false;
static volatile bool s_mdns_refresh_pending = false;

// ---------------------------------------------------------------------------
// On-screen flash progress UI.
//
// Same visual language as the boot UI in main.cpp: title + subtitle + a
// scrolling list of step lines (`>` running, `v` done, `x` failed) + a
// progress arc that fills clockwise around the panel bezel. The UI is
// owned by ota::loop() on the main task — all rendering happens there, no
// other module touches the canvas while is_active() is true.
//
// Step lines are appended every 10 % of progress plus on lifecycle events
// (start, done, error) so the user can see byte-count milestones rather
// than a single line that flickers each chunk.
namespace ui {

constexpr int MAX_STEPS = 14;
constexpr int LABEL_LEN = 40;
constexpr int VISIBLE   = 9;

struct Step {
  char    label[LABEL_LEN];
  uint8_t state;  // 0 pending, 1 running, 2 done, 3 fail
};

static Step  s_steps[MAX_STEPS];
static int   s_count    = 0;
static float s_progress = 0.0f;
static bool  s_dirty    = false;
static bool  s_active   = false;
static int   s_last_pct = -1;  // last 10%-bucket that emitted a step

static void mark_running(uint8_t final_state) {
  for (int i = 0; i < s_count; i++) {
    if (s_steps[i].state == 1) s_steps[i].state = final_state;
  }
}

static void add_step(const char* label, uint8_t state) {
  mark_running(2);
  int slot;
  if (s_count < MAX_STEPS) {
    slot = s_count++;
  } else {
    // Buffer full — shift the oldest off so the newest line stays visible.
    for (int i = 1; i < MAX_STEPS; i++) s_steps[i - 1] = s_steps[i];
    slot = MAX_STEPS - 1;
  }
  strncpy(s_steps[slot].label, label, LABEL_LEN - 1);
  s_steps[slot].label[LABEL_LEN - 1] = '\0';
  s_steps[slot].state = state;
  s_dirty = true;
}

static void redraw() {
  Arduino_Canvas* c = display::canvas();
  c->fillScreen(0x0000);

  // Title block — mirrors the boot UI offsets so the two screens feel
  // continuous if a boot happens to interrupt mid-OTA.
  c->setFont(NULL);
  c->setTextSize(2);
  c->setTextColor(0xFFFF);
  c->setCursor(102, 30);
  c->print("ota");

  c->setTextSize(1);
  c->setTextColor(0x8C71);  // muted plum
  c->setCursor(94, 50);
  c->print("flashing");

  // Step list — show last VISIBLE entries, glyph + label in row colour.
  const int start = (s_count > VISIBLE) ? (s_count - VISIBLE) : 0;
  int y = 70;
  for (int i = start; i < s_count; i++) {
    const Step& s = s_steps[i];
    uint16_t col;
    const char* glyph;
    switch (s.state) {
      case 1: col = 0xFFFF; glyph = ">"; break;        // running, white
      case 2: col = 0x6EBF; glyph = "v"; break;        // done, soft cyan-blue
      case 3: col = 0xF800; glyph = "x"; break;        // fail, red
      default: col = 0x4208; glyph = "."; break;       // pending, dim
    }
    c->setTextColor(col);
    c->setCursor(30, y);
    c->print(glyph);
    c->setCursor(44, y);
    c->print(s.label);
    y += 12;
  }

  // Progress arc — fills clockwise from 12 o'clock around the panel edge.
  if (s_progress > 0.001f) {
    const int cx = 120, cy = 120;
    const float r = 117.0f;
    const float two_pi = 6.28318530718f;
    const float start_angle = -1.5707963f;
    const int steps_count = (int)(two_pi * r * s_progress);
    const int n = steps_count > 0 ? steps_count : 1;
    for (int i = 0; i <= n; i++) {
      const float t = (float)i / (float)n;
      const float a = start_angle + t * two_pi * s_progress;
      const int px = cx + (int)(cosf(a) * r);
      const int py = cy + (int)(sinf(a) * r);
      c->fillCircle(px, py, 2, 0x4A9F);  // soft blue, same as boot
    }
  }
  display::push();
}

static void start(const char* kind) {
  s_active = true;
  s_count = 0;
  s_progress = 0.0f;
  s_last_pct = -1;
  // Backlight may have been dimmed by the user (or zeroed if they pushed
  // the brightness slider all the way down) — make sure the screen is
  // visible before we draw to it.
  display::backlight_on();
  display::set_brightness(100);
  char buf[LABEL_LEN];
  snprintf(buf, sizeof(buf), "start %s", kind ? kind : "");
  add_step(buf, 1);
  Serial.printf("[ota-ui] start: %s\n", kind ? kind : "");
  redraw();  // paint immediately so the user sees something the same frame
}

// ArduinoOTA.handle() is a *blocking* call once a transfer starts — its
// inner `_runUpdate()` loop reads bytes from the TCP client and fires our
// onProgress callback per chunk, but main `loop()` doesn't get a chance to
// drain `s_dirty` between chunks. So we redraw directly here, rate-limited
// to ~4 fps to keep panel SPI pushes from starving the network transfer.
static void progress(uint32_t done, uint32_t total) {
  if (total == 0) return;
  const int pct = (int)(((uint64_t)done * 100ull) / (uint64_t)total);
  s_progress = (float)done / (float)total;
  const bool crossed_decile = (pct / 10) != (s_last_pct / 10);
  if (crossed_decile) {
    s_last_pct = pct;
    char buf[LABEL_LEN];
    snprintf(buf, sizeof(buf), "%d%%  %lu/%luk",
             pct,
             (unsigned long)(done  / 1024),
             (unsigned long)(total / 1024));
    add_step(buf, 1);
    Serial.printf("[ota-ui] %s\n", buf);
  }
  static uint32_t last_redraw_ms = 0;
  const uint32_t now = millis();
  if (crossed_decile || (now - last_redraw_ms) >= 250) {
    last_redraw_ms = now;
    s_dirty = false;
    redraw();
  } else {
    s_dirty = true;  // picked up by ota::loop() if it ever runs again
  }
}

static void finish(bool ok, const char* msg) {
  s_progress = 1.0f;
  mark_running(ok ? 2 : 3);
  add_step(ok ? "done; rebooting" : (msg ? msg : "error"), ok ? 2 : 3);
  Serial.printf("[ota-ui] finish %s%s%s\n",
                ok ? "OK" : "FAIL",
                (msg && *msg) ? ": " : "",
                (msg && *msg) ? msg : "");
  redraw();
}

}  // namespace ui

bool is_active() { return ui::s_active; }

// ---------------------------------------------------------------------------
// Async cross-task handoff for web-OTA.
//
// The web upload chunk callback fires on the AsyncTCP task (typically
// core 0), but Arduino_GFX canvas writes are only safe from the main task
// (core 1). So the chunk callback only mutates these volatile fields, and
// ota::loop() on the main task drains them each iteration into the real
// ui:: state.
static volatile bool     s_web_started  = false;
static volatile bool     s_web_finished = false;
static volatile bool     s_web_ok       = false;
static volatile uint32_t s_web_done     = 0;
static volatile uint32_t s_web_total    = 0;
static char              s_web_filename[40] = {0};
static char              s_web_err_msg[40]  = {0};

void web_upload_started(const char* filename) {
  strncpy(s_web_filename, filename ? filename : "web", sizeof(s_web_filename) - 1);
  s_web_filename[sizeof(s_web_filename) - 1] = '\0';
  s_web_done    = 0;
  s_web_total   = 0;
  s_web_started = true;
}
void web_upload_progress(uint32_t done, uint32_t total) {
  s_web_done  = done;
  s_web_total = total;
}
void web_upload_finished(bool ok, const char* msg) {
  if (msg) {
    strncpy(s_web_err_msg, msg, sizeof(s_web_err_msg) - 1);
    s_web_err_msg[sizeof(s_web_err_msg) - 1] = '\0';
  } else {
    s_web_err_msg[0] = '\0';
  }
  s_web_ok       = ok;
  s_web_finished = true;
}

static void drain_web_state() {
  if (s_web_started) {
    s_web_started = false;
    char kind[40];
    snprintf(kind, sizeof(kind), "web: %s", s_web_filename);
    ui::start(kind);
  }
  if (ui::s_active) {
    const uint32_t done  = s_web_done;
    const uint32_t total = s_web_total;
    if (total > 0) ui::progress(done, total);
  }
  if (s_web_finished) {
    s_web_finished = false;
    ui::finish(s_web_ok, s_web_ok ? nullptr : s_web_err_msg);
  }
}

// ---------------------------------------------------------------------------

static void on_wifi_event(WiFiEvent_t event, WiFiEventInfo_t /*info*/) {
  // After a wifi blip + reconnect, ArduinoOTA's mDNS registration goes stale
  // and `<host>.local` stops resolving even though the device is back on
  // the network. Defer a refresh to the main loop — touching MDNS from the
  // wifi-event task can deadlock.
  if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP && s_inited) {
    s_mdns_refresh_pending = true;
  }
}

static void refresh_mdns() {
  if (s_hostname.length() == 0) return;
  Serial.println("[ota] refreshing mDNS after wifi reconnect");
  MDNS.end();
  if (!MDNS.begin(s_hostname.c_str())) {
    Serial.println("[ota] MDNS.begin failed");
    return;
  }
  MDNS.addService("arduino", "tcp", 3232);  // re-register OTA discovery
  web::register_mdns_services();            // and the HTTP service
}

void begin(const char* hostname) {
  s_hostname = hostname ? hostname : "";
  WiFi.onEvent(on_wifi_event);
}

void loop() {
  if (!s_inited) {
    if (s_hostname.length() == 0 || !wifi_mgr::is_connected()) return;

    ArduinoOTA.setHostname(s_hostname.c_str());

    ArduinoOTA.onStart([]() {
      const char* kind = (ArduinoOTA.getCommand() == U_FLASH) ? "espota flash" : "espota fs";
      Serial.printf("[ota] start (%s)\n", kind);
      ui::start(kind);
    });
    ArduinoOTA.onEnd([]() {
      Serial.println("[ota] done; rebooting");
      ui::finish(true, nullptr);
    });
    ArduinoOTA.onError([](ota_error_t e) {
      // ArduinoOTA error codes: 0 auth, 1 begin, 2 connect, 3 receive, 4 end.
      static const char* MSGS[] = {
        "auth fail", "begin fail", "connect fail", "receive fail", "end fail"
      };
      const char* msg = ((unsigned)e <= 4) ? MSGS[(unsigned)e] : "error";
      Serial.printf("[ota] error %u (%s)\n", (unsigned)e, msg);
      ui::finish(false, msg);
    });
    ArduinoOTA.onProgress([](unsigned int progress, unsigned int total) {
      ui::progress(progress, total);
    });

    ArduinoOTA.begin();
    Serial.printf("[ota] listening as %s.local\n", s_hostname.c_str());
    s_inited = true;
  }

  if (s_mdns_refresh_pending) {
    s_mdns_refresh_pending = false;
    refresh_mdns();
  }

  ArduinoOTA.handle();
  drain_web_state();

  // Render any pending changes from ArduinoOTA callbacks (already in main
  // task) or from drained web state.
  if (ui::s_active && ui::s_dirty) {
    ui::s_dirty = false;
    ui::redraw();
  }
}

}  // namespace ota
