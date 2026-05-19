#include "wifi_mgr.h"

#include <Arduino.h>
#include <WiFi.h>
#include <stdarg.h>

namespace wifi_mgr {

static EventLogger s_logger = nullptr;
void set_event_logger(EventLogger logger) { s_logger = logger; }

// Dual-target log helper: writes to Serial AND (if registered) to the
// app-side log callback. Kept short — the verbose-mode line budget is 47
// chars + NUL.
static void log_line(const char* fmt, ...) {
  char buf[64];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  Serial.println(buf);
  if (s_logger) s_logger(buf);
}

// Map the most common wifi disconnect reasons to short human-readable
// names. The full list is in esp_wifi_types.h; these are the ones we hit.
static const char* reason_str(uint8_t r) {
  switch (r) {
    case 1:   return "UNSPEC";
    case 2:   return "AUTH_EXPIRE";
    case 3:   return "AUTH_LEAVE";
    case 4:   return "ASSOC_EXPIRE";
    case 6:   return "NOT_AUTHED";
    case 8:   return "ASSOC_LEAVE";
    case 15:  return "HANDSHAKE_TO";
    case 200: return "BEACON_TO";
    case 201: return "NO_AP_FOUND";
    case 202: return "AUTH_FAIL";
    case 203: return "ASSOC_FAIL";
    case 204: return "HANDSHAKE_TO";
    case 205: return "CONNECTION_FAIL";
    default:  return "?";
  }
}

static void on_event(WiFiEvent_t event, WiFiEventInfo_t info) {
  switch (event) {
    case ARDUINO_EVENT_WIFI_STA_START:
      log_line("wifi sta_start");
      break;
    case ARDUINO_EVENT_WIFI_STA_CONNECTED:
      log_line("wifi assoc ok ch=%u", info.wifi_sta_connected.channel);
      break;
    case ARDUINO_EVENT_WIFI_STA_GOT_IP:
      log_line("wifi up %s rssi=%d", WiFi.localIP().toString().c_str(), (int)WiFi.RSSI());
      break;
    case ARDUINO_EVENT_WIFI_STA_LOST_IP:
      log_line("wifi lost ip");
      break;
    case ARDUINO_EVENT_WIFI_STA_DISCONNECTED: {
      const uint8_t r = info.wifi_sta_disconnected.reason;
      log_line("wifi down r=%u %s", r, reason_str(r));
      break;
    }
    default:
      break;
  }
}

void begin(const char* ssid, const char* pass, const char* hostname) {
  WiFi.onEvent(on_event);
  WiFi.mode(WIFI_STA);
  // Clear any Wi-Fi config left in the chip's internal NVS (`nvs.net80211`)
  // from previous firmware — a device that ran a different image can be
  // stuck auth-looping with reason=2 because esp_wifi still uses the saved
  // creds rather than the ones we pass to WiFi.begin(). Safe on fresh chips
  // (no-op). Second flag erases the saved AP entry.
  WiFi.disconnect(true, true);
  delay(200);
  WiFi.mode(WIFI_STA);
  // Set the DHCP hostname (option 12). Must be called after WIFI_STA mode
  // is selected but before WiFi.begin() — otherwise the chip falls back to
  // a generic "espressif-xxxxxx" name.
  if (hostname && *hostname) {
    WiFi.setHostname(hostname);
  }
  WiFi.setAutoReconnect(true);
  // Disable modem sleep — keeps the MQTT keepalive path stable and avoids
  // multi-second wake latencies that can drop TCP under TLS.
  WiFi.setSleep(false);
  // Don't write the SSID/PSK back to nvs.net80211 on every WiFi.begin —
  // the trap-fix disconnect+erase above is already the source of truth.
  // Also avoids unnecessary NVS wear.
  WiFi.persistent(false);
  // Pin TX power to max. Default is platform-dependent on some boards and
  // can land below 19.5 dBm, hurting marginal links.
  WiFi.setTxPower(WIFI_POWER_19_5dBm);

  log_line("wifi: begin \"%s\"", ssid);
  WiFi.begin(ssid, pass);
}

bool is_connected() {
  return WiFi.status() == WL_CONNECTED;
}

void watchdog_tick() {
  static constexpr uint32_t WATCHDOG_REBOOT_MS = 10UL * 60UL * 1000UL;
  static uint32_t disconnected_since_ms = 0;
  static bool     ever_connected        = false;

  const bool now_connected = is_connected();
  if (now_connected) {
    if (disconnected_since_ms != 0) {
      log_line("wifi reconnected after %lums", (unsigned long)(millis() - disconnected_since_ms));
    }
    disconnected_since_ms = 0;
    ever_connected = true;
    return;
  }
  if (!ever_connected) return;  // boot-time delay; nothing to watch yet

  if (disconnected_since_ms == 0) {
    disconnected_since_ms = millis();
    log_line("wifi armed reboot watchdog (10m)");
    return;
  }

  // Halfway through the watchdog window, try a forced reconnect: tear
  // down + re-issue WiFi.begin in case the auto-reconnect state machine
  // is wedged on a stale config.
  static bool kicked_once = false;
  const uint32_t down_ms = millis() - disconnected_since_ms;
  if (!kicked_once && down_ms > (WATCHDOG_REBOOT_MS / 2)) {
    kicked_once = true;
    log_line("wifi kick: WiFi.reconnect()");
    WiFi.reconnect();
  }

  if (down_ms > WATCHDOG_REBOOT_MS) {
    log_line("wifi still down %lums; rebooting", (unsigned long)down_ms);
    Serial.flush();
    delay(100);
    ESP.restart();
  }
}

}  // namespace wifi_mgr
