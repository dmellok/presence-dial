#pragma once

// WiFiManager captive portal — first-boot provisioning flow.
// Brings up a SoftAP named "DialSetup-<chip>", serves the portal page,
// collects Wi-Fi + MQTT + pair/device fields, persists to NVS, reboots.

namespace portal {

  // Run the portal until the user submits and the form saves (blocking).
  // Calls prefs::save() and ESP.restart() on success. On portal timeout the
  // device reboots so we re-enter provisioning on next boot.
  void run();

}  // namespace portal
