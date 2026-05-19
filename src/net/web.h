#pragma once

#include <Arduino.h>

// Web UI for the presence-dial. AsyncWebServer on port 80; mDNS registers a
// matching http._tcp service so phones can browse to http://<DID>.local/.
// No auth — same trusted-home-Wi-Fi assumption as the OTA listener.
//
// Single page (no tab nav): live preview · my activity · slots palette ·
// settings · system · screenshot · firmware update. See spec §9 for the
// full API surface and SSE payload shape.

namespace web {

  // hostname is used for the mDNS http service announcement. The actual
  // <hostname>.local A record is already registered by ArduinoOTA so the page
  // is reachable as soon as Wi-Fi associates.
  void begin(const char* hostname);

  // (Re-)register the HTTP service on mDNS. Called from begin() once; also
  // called by ota.cpp after it rebuilds mDNS following a wifi reconnect, so
  // the http._tcp announcement comes back along with the A record.
  void register_mdns_services();

  // Live-preview plumbing. The phone opens an EventSource on /api/events
  // and receives `state` events as JSON. presence::tick calls
  // should_push_state() each tick — true once per ~100 ms — and then calls
  // push_state with a fresh JSON snapshot.
  bool should_push_state();
  void push_state(const String& json);

}  // namespace web
