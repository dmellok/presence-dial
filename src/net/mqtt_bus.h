#pragma once

#include <Arduino.h>
#include <stdint.h>

// MQTT bus over TLS. Wraps PubSubClient + WiFiClientSecure so the rest of the
// firmware never sees the lower-level libraries. Upper layers (ui_root, apps)
// hook in via the message/on-connect handlers below to keep this module from
// pulling in any UI dependencies.

namespace mqtt_bus {

  struct Config {
    const char* host;
    uint16_t    port;
    const char* user;
    const char* pass;
    const char* ca_cert_pem;
    const char* pair_id;
    const char* device_id;
  };

  using MessageHandler   = void(*)(const String& topic, const String& payload);
  using OnConnectHandler = void(*)();

  // Configure the client. Does NOT connect — connection happens lazily in
  // loop() once Wi-Fi is up, so begin() can run before Wi-Fi associates.
  void begin(const Config& cfg);

  // Drive the network state machine. Call every iteration of the main loop.
  void loop();

  bool is_connected();

  // Publish/subscribe wrappers. PubSubClient is QoS-0 only at the protocol
  // level; QoS-1 semantics in SPEC §6 will need a different library or a
  // higher-level retry layer. Acceptable for v1; revisit before M6.
  bool publish(const char* topic, const char* payload, bool retain);
  bool subscribe(const char* topic);

  // Inbound message dispatch. Caller (ui_root via main.cpp) registers a
  // handler that fans out to apps. Called from the main task during loop().
  void set_message_handler(MessageHandler h);

  // Fired every time the broker accepts our CONNECT (including reconnects),
  // after presence=online has been published. Used to (re-)subscribe to app
  // topics so a broker restart doesn't leave us subscription-less.
  void set_on_connect_handler(OnConnectHandler h);

  // ----- Topic + identity helpers ----------------------------------------
  // Build a pair-scoped topic: topic("mood/kayden") → "pair/<PID>/mood/kayden".
  String topic(const char* suffix);
  const String& pair_id();
  const String& device_id();

}  // namespace mqtt_bus
