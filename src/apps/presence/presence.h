#pragma once

#include <Arduino.h>

// Presence-dial app — state, render, gestures, MQTT.
//
// The screen is a window into the partner more than a window into me:
//   outer arc  → partner's freshness (radius 113, thickness 12)
//   inner arc  → mine                 (radius  90, thickness 12)
//   centre     → partner's last-broadcast activity glyph
//   status dot → wifi + mqtt health (mine)
//
// Freshness = max(0, 100 - (now - touch_ts) * 100 / DECAY_SECONDS), linearly
// decaying over the user-tunable `decay_hours` (default 6 h). A tap snaps the
// inner arc to 100 and publishes `touch/<DID>` retained so the partner sees
// the freshness immediately on reconnect. Both arcs use the same colour ramp
// so a glance comparison is intuitive.
//
// When both arcs simultaneously cross above `mutual_threshold` the screens
// fire a synced celebration in the partner's activity colour. Hysteresis
// re-arms only when at least one side drops below threshold - 5.

namespace presence {

  // Initialise state. Loads stored my_touch_ts / my_activity from NVS;
  // partner state stays empty until their first retained MQTT message
  // arrives via the subscription on connect.
  void begin();

  // Repaint when state is dirty. Cheap when nothing has changed.
  void tick();

  // Routed from mqtt_bus's message handler. We filter for the four pair
  // topics: touch/<DID>, activity/<DID>, heartbeat/<DID>, presence/<DID>.
  // Own-DID echoes are dropped.
  void on_mqtt(const String& topic, const String& payload);

  // Fired by mqtt_bus on every successful broker CONNECT (initial +
  // reconnects). (Re-)subscribes to the four topics and republishes my
  // retained touch + activity so a fresh broker tracks the device.
  void on_mqtt_connect();

  // ---- Web UI hooks ------------------------------------------------------
  // Slots = the 9-entry radial-picker palette. Shared across the pair via
  // the retained `slots` topic; last writer wins.
  String slots_json();
  bool   apply_slots_json(const String& body);

  // My outgoing activity {set, name, fg}. Updating publishes to partner.
  String activity_json();
  bool   apply_activity_json(const String& body);

  // Local settings: bar low/high colour, mutual threshold, brightness.
  // Colours and mutual sync over MQTT; brightness stays per-device.
  String settings_json();
  bool   apply_settings_json(const String& body);

  // Short message + effect, sent via the hidden /msg web page. Triggers
  // a full-screen text overlay on partner's dial (and locally as
  // confirmation). Validates length + effect name; returns false on bad
  // input. Body: {"text": "...", "effect": "pulse|sparkle|ripple"}.
  bool   send_message_json(const String& body);

  // Diagnostic snapshot — uptime, heap, wifi, mqtt, freshness, partner-seen.
  String heartbeat_json();

  // Push a line into the verbose-mode log ring buffer. Wifi/MQTT modules
  // call this to surface diagnostics on the 5×tap verbose view without
  // depending on app state.
  void   log(const char* msg);

  // Render-loop borrow lock. The OTA UI and the web debug-screenshot
  // handler flip this while they paint the live canvas so tick() doesn't
  // clobber them. Safe from any task.
  void   set_paused(bool paused);
  bool   is_paused();

}  // namespace presence
