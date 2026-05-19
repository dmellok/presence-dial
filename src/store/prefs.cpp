#include "prefs.h"

#include <Preferences.h>

namespace prefs {

// NVS namespace for this firmware. Kept short (≤15 chars) and distinct from
// sibling projects' namespaces so a board reflashed across projects starts
// unprovisioned in this one (old namespaces' keys remain inert until wipe).
// "presence" was tempting but we keep "dial" so the captive-portal AP name
// and on-device labels stay consistent with the hardware family.
static constexpr const char* NS = "dial";

static Preferences nvs;

// NVS key names. ≤15 chars each. K_MY_TOUCH_TS / K_MY_ACTIVITY replace the
// sync-dial K_DIAL_VALUE + K_DIAL_TS + K_ACTIVITY trio.
static constexpr const char* K_PROVISIONED = "provisioned";
static constexpr const char* K_WIFI_SSID   = "wifi_ssid";
static constexpr const char* K_WIFI_PASS   = "wifi_pass";
static constexpr const char* K_MQTT_HOST   = "mqtt_host";
static constexpr const char* K_MQTT_PORT   = "mqtt_port";
static constexpr const char* K_MQTT_USER   = "mqtt_user";
static constexpr const char* K_MQTT_PASS   = "mqtt_pass";
static constexpr const char* K_PAIR_ID     = "pair_id";
static constexpr const char* K_DEVICE_ID   = "device_id";
static constexpr const char* K_MY_TOUCH_TS = "my_touch_ts";
static constexpr const char* K_MY_ACTIVITY = "my_activity";
static constexpr const char* K_SLOTS       = "slots";
static constexpr const char* K_SETTINGS    = "settings";
static constexpr const char* K_STREAK_TS   = "streak_ts";

void begin() {
  if (!nvs.begin(NS, /*readOnly=*/false)) {
    Serial.println("[prefs] NVS open failed");
  }
}

bool is_provisioned() {
  return nvs.getBool(K_PROVISIONED, false);
}

bool load(Config& out) {
  if (!is_provisioned()) return false;
  out.wifi_ssid = nvs.getString(K_WIFI_SSID, "");
  out.wifi_pass = nvs.getString(K_WIFI_PASS, "");
  out.mqtt_host = nvs.getString(K_MQTT_HOST, "");
  out.mqtt_port = nvs.getUShort(K_MQTT_PORT, 8883);
  out.mqtt_user = nvs.getString(K_MQTT_USER, "");
  out.mqtt_pass = nvs.getString(K_MQTT_PASS, "");
  out.pair_id   = nvs.getString(K_PAIR_ID,   "");
  out.device_id = nvs.getString(K_DEVICE_ID, "");
  return true;
}

void save(const Config& cfg) {
  nvs.putString(K_WIFI_SSID, cfg.wifi_ssid);
  nvs.putString(K_WIFI_PASS, cfg.wifi_pass);
  nvs.putString(K_MQTT_HOST, cfg.mqtt_host);
  nvs.putUShort(K_MQTT_PORT, cfg.mqtt_port);
  nvs.putString(K_MQTT_USER, cfg.mqtt_user);
  nvs.putString(K_MQTT_PASS, cfg.mqtt_pass);
  nvs.putString(K_PAIR_ID,   cfg.pair_id);
  nvs.putString(K_DEVICE_ID, cfg.device_id);
  // provisioned flag is written last so a power loss mid-save leaves the
  // device in unprovisioned state rather than partially-configured.
  nvs.putBool(K_PROVISIONED, true);
  Serial.println("[prefs] saved & provisioned");
}

void wipe() {
  nvs.clear();
  Serial.println("[prefs] NVS cleared");
}

uint32_t my_touch_ts_get()                 { return nvs.getULong(K_MY_TOUCH_TS, 0); }
void     my_touch_ts_set(uint32_t ts)      { nvs.putULong(K_MY_TOUCH_TS, ts); }

String   my_activity_get()                 { return nvs.getString(K_MY_ACTIVITY, ""); }
void     my_activity_set(const String& s)  { nvs.putString(K_MY_ACTIVITY, s); }

String   slots_blob_get()                  { return nvs.getString(K_SLOTS, ""); }
void     slots_blob_set(const String& s)   { nvs.putString(K_SLOTS, s); }
String   settings_blob_get()               { return nvs.getString(K_SETTINGS, ""); }
void     settings_blob_set(const String& s){ nvs.putString(K_SETTINGS, s); }

uint32_t streak_start_ts_get()             { return nvs.getULong(K_STREAK_TS, 0); }
void     streak_start_ts_set(uint32_t ts)  { nvs.putULong(K_STREAK_TS, ts); }

}  // namespace prefs
