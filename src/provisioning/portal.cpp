#include "portal.h"
#include "store/prefs.h"

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiManager.h>

namespace portal {

// Portal SSID = "DialSetup-XXXX" where XXXX is the last 4 hex digits of
// the WiFi MAC. Deterministic per device, helps the user pick the right one
// from a list if both devices are in setup mode at once.
static String build_softap_ssid() {
  uint8_t mac[6];
  WiFi.macAddress(mac);
  char ssid[24];
  snprintf(ssid, sizeof(ssid), "DialSetup-%02X%02X", mac[4], mac[5]);
  return String(ssid);
}

void run() {
  WiFiManager wm;

  // Custom parameter fields appended to WiFiManager's WiFi-selection form.
  // The leading id, label, default, and maxlen are positional in this lib.
  WiFiManagerParameter p_mqtt_host("mqtt_host", "MQTT broker host", "", 64);
  WiFiManagerParameter p_mqtt_port("mqtt_port", "MQTT port (default 8883)", "8883", 6);
  WiFiManagerParameter p_mqtt_user("mqtt_user", "MQTT username", "", 32);
  WiFiManagerParameter p_mqtt_pass("mqtt_pass", "MQTT password", "", 64);
  WiFiManagerParameter p_pair_id  ("pair_id",   "PAIR_ID (identical on both devices)", "", 32);
  WiFiManagerParameter p_device_id("device_id", "DEVICE_ID (unique per device)", "", 32);

  wm.addParameter(&p_mqtt_host);
  wm.addParameter(&p_mqtt_port);
  wm.addParameter(&p_mqtt_user);
  wm.addParameter(&p_mqtt_pass);
  wm.addParameter(&p_pair_id);
  wm.addParameter(&p_device_id);

  wm.setTitle("Sync-dial");
  // Five-minute window for the user to walk over with their phone and fill
  // the form. On timeout we reboot — re-enters portal since NVS is still
  // unprovisioned.
  wm.setConfigPortalTimeout(300);

  const String ap_ssid = build_softap_ssid();
  Serial.printf("[portal] starting AP \"%s\"; connect and open http://192.168.4.1\n",
                ap_ssid.c_str());

  // Blocks until the user submits valid Wi-Fi creds AND custom params, or
  // until timeout. Returns true on successful Wi-Fi association.
  const bool ok = wm.startConfigPortal(ap_ssid.c_str());

  if (!ok) {
    Serial.println("[portal] timed out without provisioning; rebooting");
    delay(1000);
    ESP.restart();
  }

  // Wi-Fi creds are now stored by the WiFi stack; pull them from there so we
  // don't have to expose a separate WiFiManager getter.
  prefs::Config cfg;
  cfg.wifi_ssid = WiFi.SSID();
  cfg.wifi_pass = WiFi.psk();
  cfg.mqtt_host = p_mqtt_host.getValue();
  cfg.mqtt_port = (uint16_t)atoi(p_mqtt_port.getValue());
  cfg.mqtt_user = p_mqtt_user.getValue();
  cfg.mqtt_pass = p_mqtt_pass.getValue();
  cfg.pair_id   = p_pair_id.getValue();
  cfg.device_id = p_device_id.getValue();

  if (cfg.mqtt_port == 0) cfg.mqtt_port = 8883;

  prefs::save(cfg);
  Serial.println("[portal] provisioned; rebooting into normal mode");
  delay(500);
  ESP.restart();
}

}  // namespace portal
