#pragma once

#include <Arduino.h>
#include <stdint.h>

// ArduinoOTA wrapper + on-screen flash progress UI. Two upload paths are
// supported:
//   1. PlatformIO espota over mDNS (`<hostname>.local`, UDP 3232 → TCP).
//      Trigger from a workstation with:
//          pio run -e ota -t upload --upload-port <DID>.local
//      No password — trusted home-Wi-Fi assumption, same as the web UI.
//   2. POST /api/ota multipart upload from the web UI (Settings tab →
//      "Firmware update" card). The HTTP handler in web.cpp drives the
//      device-side UI via the web_upload_* hooks below.
//
// Init is lazy: begin() stashes the hostname; the actual ArduinoOTA.begin()
// fires from loop() on the first iteration where Wi-Fi has an IP.
//
// While an upload is in progress, is_active() returns true; the dial app
// early-returns from its tick() so the canvas belongs entirely to the OTA
// progress UI until the device reboots into the new image.

namespace ota {

  void begin(const char* hostname);
  void loop();

  // True from the moment an upload starts until reboot. dial::tick checks
  // this and skips its render so the canvas is fully owned by the OTA UI.
  bool is_active();

  // Hooks for the web-UI /api/ota upload handler. These run on the
  // AsyncWebServer task; they just store into volatile fields and let
  // ota::loop() on the main task drain them into the actual UI state.
  // (Multi-task safety: we never touch the canvas from the async task.)
  void web_upload_started(const char* filename);
  void web_upload_progress(uint32_t done, uint32_t total);
  void web_upload_finished(bool ok, const char* msg);

}  // namespace ota
