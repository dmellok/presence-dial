#pragma once

// Wi-Fi station-mode connection. arduino-esp32 handles the reconnect loop for
// us when setAutoReconnect is on, so this module only owns the initial connect
// kick-off and a status query. M3 will replace the (ssid, pass) inputs with
// values pulled from NVS by the captive-portal flow.

namespace wifi_mgr {

  // External logger hook. wifi_mgr calls this with each event message it
  // would otherwise just print to Serial — main.cpp wires dial::log into
  // it so wifi events surface in the verbose-mode diagnostic view.
  using EventLogger = void(*)(const char* msg);
  void set_event_logger(EventLogger logger);

  // `hostname` is set as the DHCP option-12 hostname so the router lists the
  // device by name and (on most consumer routers) serves <hostname>.lan via
  // its built-in DNS — a more reliable fallback than mDNS multicast.
  void begin(const char* ssid, const char* pass, const char* hostname);
  bool is_connected();

  // Watchdog: if we've successfully connected at least once and then stay
  // disconnected for more than WATCHDOG_REBOOT_MS, ESP.restart() is called.
  // arduino-esp32's auto-reconnect handles short blips fine; this catches the
  // long stalls where the network task has wedged. Call from the main loop.
  void watchdog_tick();

}
