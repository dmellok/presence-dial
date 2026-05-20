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

  // ---- My current dial value, 0..100. Persisted directly (no decay).
  // Inner arc displays this; vertical drag updates it; receiving a new
  // partner activity resets it to 0 so we re-rate against the new context.
  uint8_t  my_value_get();
  void     my_value_set(uint8_t v);

  // ---- My outgoing activity blob (JSON: {set, name, fg}). Empty string =
  // not yet set; renderer + MQTT publisher fall back to defaults.
  String   my_activity_get();
  void     my_activity_set(const String& json);

  // ---- 9-entry radial-picker palette (JSON array of {set, name, fg}).
  // Empty string means "not yet configured; use hardcoded defaults".
  // Local-only — not synced across the pair.
  String   slots_blob_get();
  void     slots_blob_set(const String& json);

  // ---- Settings blob (JSON: bars_low, bars_high, mutual, brightness).
  // bars_* and mutual ride along on shared MQTT topics; brightness is
  // per-device.
  String   settings_blob_get();
  void     settings_blob_set(const String& json);

}  // namespace prefs
