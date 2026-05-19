#include <Arduino.h>

#include "platform/display.h"
#include "platform/touch.h"
#include "platform/factory_reset.h"
#include "net/wifi_mgr.h"
#include "net/mqtt_bus.h"
#include "net/ntp.h"
#include "net/ca_cert.h"
#include "net/ota.h"
#include "net/web.h"
#include "store/prefs.h"
#include "provisioning/portal.h"
#include "apps/presence/presence.h"

// Optional compile-time pre-seed: if src/config/secrets.h exists (gitignored),
// its values seed NVS on first boot, skipping the portal flow for this device.
#if __has_include("config/secrets.h")
  #include "config/secrets.h"
  #define HAS_SECRETS_H 1
#else
  #define HAS_SECRETS_H 0
#endif

static bool try_preseed_from_secrets(prefs::Config& cfg) {
#if HAS_SECRETS_H
  const String ssid = WIFI_SSID;
  if (ssid.length() == 0 || ssid == "REPLACE_ME") return false;
  cfg.wifi_ssid = WIFI_SSID;
  cfg.wifi_pass = WIFI_PASS;
  cfg.mqtt_host = MQTT_HOST;
  cfg.mqtt_port = MQTT_PORT;
  cfg.mqtt_user = MQTT_USER;
  cfg.mqtt_pass = MQTT_PASS;
  cfg.pair_id   = PAIR_ID;
  cfg.device_id = DEVICE_ID;
  return true;
#else
  (void)cfg;
  return false;
#endif
}

// ---------------------------------------------------------------------------
// Verbose boot UI: scrolling step list + progress arc around the panel edge.
// Kept identical in structure to sync's boot_ui — the OTA progress UI mirrors
// this layout, so any rework here needs to be matched in ota::ui too.
namespace boot_ui {

  static constexpr int MAX_STEPS = 16;
  static constexpr int VISIBLE_STEPS = 7;

  struct Step {
    char    label[28];
    uint8_t state;     // 0=pending, 1=running, 2=done, 3=fail
  };
  static Step  s_steps[MAX_STEPS];
  static int   s_step_count = 0;
  static float s_progress   = 0.0f;
  static bool  s_ready      = false;

  static void redraw() {
    if (!s_ready) return;
    Arduino_Canvas* c = display::canvas();
    c->fillScreen(0x0000);

    c->setFont(NULL);
    c->setTextSize(2);
    c->setTextColor(0xFFFF);
    c->setCursor(48, 28);
    c->print("presence");

    c->setTextSize(1);
    c->setTextColor(0x8C71);
    c->setCursor(100, 50);
    c->print("booting");

    const int start = (s_step_count > VISIBLE_STEPS) ? (s_step_count - VISIBLE_STEPS) : 0;
    int y = 78;
    for (int i = start; i < s_step_count; i++) {
      const Step& s = s_steps[i];
      uint16_t col;
      const char* glyph;
      switch (s.state) {
        case 1: col = 0xFFFF; glyph = ">"; break;
        case 2: col = 0x6EBF; glyph = "v"; break;
        case 3: col = 0xF800; glyph = "x"; break;
        default: col = 0x4208; glyph = "."; break;
      }
      c->setTextColor(col);
      c->setCursor(46, y);
      c->print(glyph);
      c->setCursor(60, y);
      c->print(s.label);
      y += 12;
    }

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
        c->fillCircle(px, py, 2, 0x4A9F);
      }
    }
    display::push();
  }

  static void ready() {
    s_ready = true;
    redraw();
  }

  static void step(const char* label) {
    for (int i = 0; i < s_step_count; i++) if (s_steps[i].state == 1) s_steps[i].state = 2;
    if (s_step_count < MAX_STEPS) {
      strncpy(s_steps[s_step_count].label, label, sizeof(s_steps[s_step_count].label) - 1);
      s_steps[s_step_count].label[sizeof(s_steps[s_step_count].label) - 1] = '\0';
      s_steps[s_step_count].state = 1;
      s_step_count++;
    }
    Serial.printf("[boot] %s\n", label);
    redraw();
  }

  static void set_progress(float f) {
    if (f < 0.0f) f = 0.0f;
    if (f > 1.0f) f = 1.0f;
    s_progress = f;
    redraw();
  }

  static void finish() {
    for (int i = 0; i < s_step_count; i++) if (s_steps[i].state == 1) s_steps[i].state = 2;
    s_progress = 1.0f;
    redraw();
  }

}  // namespace boot_ui

static void show_boot_message(const char* line1, const char* line2 = nullptr) {
  // Legacy fallback used by the provisioning path before the captive portal
  // takes over the screen with its own instructions.
  Arduino_GFX* g = display::gfx();
  g->fillScreen(BLACK);
  g->setTextColor(WHITE);
  g->setTextSize(2);
  g->setCursor(40, line2 ? 90 : 110);
  g->print(line1);
  if (line2) {
    g->setTextSize(1);
    g->setCursor(20, 130);
    g->print(line2);
  }
}

void setup() {
  Serial.begin(115200);
  delay(500);  // USB-CDC enumeration
  Serial.println("[boot] presence-dial: starting");

  display::begin();
  display::backlight_on();
  boot_ui::ready();

  boot_ui::step("display + touch");
  touch::begin();
  factory_reset::begin();
  boot_ui::set_progress(0.10f);

  boot_ui::step("preferences");
  prefs::begin();
  boot_ui::set_progress(0.20f);

  // ---- Provisioning gate ---------------------------------------------------
  prefs::Config cfg;
  if (!prefs::load(cfg)) {
    if (try_preseed_from_secrets(cfg)) {
      Serial.println("[boot] NVS empty; pre-seeding from secrets.h");
      prefs::save(cfg);
    } else {
      Serial.println("[boot] not provisioned; entering portal");
      show_boot_message("provisioning",
                        "join Wi-Fi DialSetup-xxxx, open 192.168.4.1");
      portal::run();  // never returns
    }
  }
  Serial.printf("[boot] config: device=%s pair=%s broker=%s:%u\n",
                cfg.device_id.c_str(), cfg.pair_id.c_str(),
                cfg.mqtt_host.c_str(), cfg.mqtt_port);

  boot_ui::step("wifi");
  // Route wifi events into presence's on-screen log so verbose mode can show
  // them without depending on app state being initialised.
  wifi_mgr::set_event_logger(presence::log);
  wifi_mgr::begin(cfg.wifi_ssid.c_str(), cfg.wifi_pass.c_str(), cfg.device_id.c_str());
  boot_ui::set_progress(0.55f);

  boot_ui::step("ntp");
  ntp::begin();
  boot_ui::set_progress(0.70f);

  boot_ui::step("ota listener");
  ota::begin(cfg.device_id.c_str());
  boot_ui::set_progress(0.80f);

  boot_ui::step("mqtt");
  mqtt_bus::Config mqtt_cfg{};
  mqtt_cfg.host        = cfg.mqtt_host.c_str();
  mqtt_cfg.port        = cfg.mqtt_port;
  mqtt_cfg.user        = cfg.mqtt_user.c_str();
  mqtt_cfg.pass        = cfg.mqtt_pass.c_str();
  mqtt_cfg.ca_cert_pem = ca_cert::MQTT_BROKER_ROOT;
  mqtt_cfg.pair_id     = cfg.pair_id.c_str();
  mqtt_cfg.device_id   = cfg.device_id.c_str();
  mqtt_bus::begin(mqtt_cfg);
  mqtt_bus::set_message_handler(presence::on_mqtt);
  mqtt_bus::set_on_connect_handler(presence::on_mqtt_connect);
  boot_ui::set_progress(0.92f);

  boot_ui::step("web ui");
  web::begin(cfg.device_id.c_str());
  boot_ui::set_progress(0.97f);

  boot_ui::step("presence app");
  presence::begin();
  boot_ui::set_progress(1.00f);

  boot_ui::finish();
  Serial.println("[boot] presence-dial: ready");
}

void loop() {
  // Flash-button (GPIO0) long-press path: factory-reset NVS + reboot.
  // The 3-second hold is the deliberate gesture; no on-screen confirmation.
  factory_reset::poll();
  if (factory_reset::long_press_pending()) {
    Serial.println("[main] factory reset triggered (long-press)");
    prefs::wipe();
    delay(200);
    ESP.restart();
  }

  ota::loop();
  mqtt_bus::loop();
  presence::tick();
  wifi_mgr::watchdog_tick();
}
