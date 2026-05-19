#pragma once

#include <Arduino.h>
#include <stdint.h>

// NVS-backed configuration store for the presence-dial.
// Holds the provisioning bundle (Wi-Fi / MQTT / pair+device identity), plus
// the local "I last touched" timestamp and my outgoing activity, so a reboot
// or OTA flash keeps the user's freshness state coherent across power loss.
// Partner state is not persisted — it comes back from retained MQTT.

namespace prefs {

  struct Config {
    String   wifi_ssid;
    String   wifi_pass;
    String   mqtt_host;
    uint16_t mqtt_port = 8883;
    String   mqtt_user;
    String   mqtt_pass;
    String   pair_id;
    String   device_id;
  };

  void begin();
  bool is_provisioned();

  // Populate `out` from NVS. Returns false if the device hasn't been
  // provisioned yet (provisioned flag false or missing).
  bool load(Config& out);

  // Persist `cfg` and set provisioned=true. Caller typically reboots after.
  void save(const Config& cfg);

  // Wipe all keys in the namespace (factory reset).
  void wipe();

  // ---- My freshness anchor — unix epoch seconds of my last tap. 0 = never.
  // Freshness for the inner arc is derived live as
  //   max(0, 100 - (now - ts) * 100 / decay_seconds).
  uint32_t my_touch_ts_get();
  void     my_touch_ts_set(uint32_t ts);

  // ---- My outgoing activity blob (JSON: {set, name, fg}). Empty string =
  // not yet set; renderer + MQTT publisher fall back to defaults.
  String   my_activity_get();
  void     my_activity_set(const String& json);

  // ---- 9-entry radial-picker palette (JSON array of {set, name, fg}).
  // Empty string means "not yet configured; use hardcoded defaults".
  // Local-only — not synced across the pair.
  String   slots_blob_get();
  void     slots_blob_set(const String& json);

  // ---- Settings blob (JSON: bars_low, bars_high, mutual, decay_hours,
  // brightness). Local-only — not synced.
  String   settings_blob_get();
  void     settings_blob_set(const String& json);

  // ---- Streak anchor — unix epoch second when the current "both bars
  // continuously non-zero" run began. 0 = no current streak (either bar
  // has hit zero, or the device has never seen both nonzero). Persisted
  // so the streak survives power loss + OTA.
  uint32_t streak_start_ts_get();
  void     streak_start_ts_set(uint32_t ts);

}  // namespace prefs
