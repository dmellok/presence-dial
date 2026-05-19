#include "mqtt_bus.h"
#include "net/wifi_mgr.h"

#include <Arduino.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>

// MQTT runs on a dedicated FreeRTOS task pinned to core 0 so its blocking
// operations (TLS handshake, reconnect attempts, occasional publish over
// TLS) don't freeze the touch/render loop on core 1. Public API stays the
// same shape — `publish` and `subscribe` enqueue requests for the task to
// dispatch; `loop()` is now a main-side drain of inbound messages and the
// on-connect signal.

namespace mqtt_bus {

// ---- config (set once in begin(), then read by the task) ----
static String      s_host, s_user, s_pass, s_pair_id, s_device_id;
static uint16_t    s_port = 8883;
static const char* s_ca_cert_pem = nullptr;

// ---- PubSubClient — only touched from the MQTT task ----
static WiFiClientSecure secure_client;
static PubSubClient     client(secure_client);
static String           presence_topic;
static String           client_id;

// Faster reconnect: noticing a drop within 2 s + reconnecting on the next
// task iteration. Trade-off: a flaky link will issue more reconnect attempts.
static constexpr uint32_t RECONNECT_INTERVAL_MS = 2000;
static constexpr uint16_t MQTT_BUFFER_SIZE      = 1024;
// Shorter keepalive means we detect a dead TCP within ~20 s instead of 60 s.
// PubSubClient pings every keepalive/2.
static constexpr uint16_t MQTT_KEEPALIVE_S      = 20;
static constexpr uint16_t MQTT_SOCKET_TIMEOUT_S = 10;

// ---- public state (cross-task, read with volatile reads) ----
static volatile bool s_connected_now              = false;
static volatile bool s_connected_event_pending    = false;

// ---- queues ----
struct InboundMsg  { char* topic; char* payload; };
struct PublishReq  { char* topic; char* payload; bool retain; };
struct SubscribeReq{ char* topic; };

static QueueHandle_t s_inbox_q     = nullptr;
static QueueHandle_t s_publish_q   = nullptr;
static QueueHandle_t s_subscribe_q = nullptr;
static TaskHandle_t  s_task        = nullptr;

// ---- handlers (set by ui_root / app wiring) ----
static MessageHandler   s_msg_handler = nullptr;
static OnConnectHandler s_on_connect  = nullptr;

// ---- helpers ----
static char* dup_str(const char* s, size_t max_len) {
  if (!s) return nullptr;
  size_t n = strnlen(s, max_len);
  char* d = (char*)malloc(n + 1);
  if (!d) return nullptr;
  memcpy(d, s, n);
  d[n] = '\0';
  return d;
}

static char* dup_buf(const uint8_t* p, size_t len) {
  char* d = (char*)malloc(len + 1);
  if (!d) return nullptr;
  memcpy(d, p, len);
  d[len] = '\0';
  return d;
}

// Called by PubSubClient on the MQTT task. Enqueue + return — the main
// task drains the queue in mqtt_bus::loop() and invokes s_msg_handler
// there, so the rest of the app sees inbound MQTT on its own thread.
static void on_message(char* topic, byte* payload, unsigned int len) {
  if (!s_inbox_q) return;
  InboundMsg* m = (InboundMsg*)malloc(sizeof(InboundMsg));
  if (!m) return;
  m->topic   = dup_str(topic, 128);
  m->payload = dup_buf(payload, len);
  if (!m->topic || !m->payload) {
    free(m->topic); free(m->payload); free(m);
    return;
  }
  if (xQueueSend(s_inbox_q, &m, 0) != pdTRUE) {
    free(m->topic); free(m->payload); free(m);
  }
}

// On the MQTT task only.
static void try_connect() {
  if (!wifi_mgr::is_connected()) return;

  Serial.printf("[mqtt] connecting %s:%u id=%s\n",
                s_host.c_str(), s_port, client_id.c_str());

  const bool ok = client.connect(
      client_id.c_str(),
      s_user.c_str(), s_pass.c_str(),
      presence_topic.c_str(),  // LWT topic
      1,                        // LWT QoS
      true,                     // LWT retain
      "offline"
  );

  if (!ok) {
    Serial.printf("[mqtt] connect failed state=%d\n", client.state());
    return;
  }

  Serial.println("[mqtt] connected; presence=online");
  client.publish(presence_topic.c_str(), "online", true);
  s_connected_now           = true;
  s_connected_event_pending = true;  // main task picks this up and fires s_on_connect
}

// MQTT task loop. Drains pending publish + subscribe requests when
// connected, otherwise tries to reconnect on the RECONNECT_INTERVAL_MS
// cadence. The blocking parts (client.connect, client.loop network I/O)
// only stall this task — core 1 keeps running touch + render.
static void mqtt_task(void* arg) {
  uint32_t next_reconnect_ms = 0;
  for (;;) {
    if (client.connected()) {
      // Drain publish queue.
      PublishReq* pr = nullptr;
      while (s_publish_q && xQueueReceive(s_publish_q, &pr, 0) == pdTRUE) {
        client.publish(pr->topic, pr->payload, pr->retain);
        free(pr->topic); free(pr->payload); free(pr);
      }
      // Drain subscribe queue.
      SubscribeReq* sr = nullptr;
      while (s_subscribe_q && xQueueReceive(s_subscribe_q, &sr, 0) == pdTRUE) {
        client.subscribe(sr->topic);
        free(sr->topic); free(sr);
      }
      client.loop();
      s_connected_now = true;
      vTaskDelay(pdMS_TO_TICKS(15));
    } else {
      if (s_connected_now) {
        // We just lost the connection — log it so we can see the cadence
        // in verbose mode / serial.
        Serial.printf("[mqtt] disconnected state=%d\n", client.state());
      }
      s_connected_now = false;
      const uint32_t now = millis();
      if (wifi_mgr::is_connected() && now >= next_reconnect_ms) {
        next_reconnect_ms = now + RECONNECT_INTERVAL_MS;
        try_connect();  // may take 1-2 s over TLS — only blocks this task
      } else {
        vTaskDelay(pdMS_TO_TICKS(200));
      }
    }
  }
}

// ---- public API ----

void begin(const Config& c) {
  s_host        = c.host        ? c.host        : "";
  s_user        = c.user        ? c.user        : "";
  s_pass        = c.pass        ? c.pass        : "";
  s_pair_id     = c.pair_id     ? c.pair_id     : "";
  s_device_id   = c.device_id   ? c.device_id   : "";
  s_port        = c.port;
  s_ca_cert_pem = c.ca_cert_pem;

  presence_topic = String("pair/") + s_pair_id + "/presence/" + s_device_id;
  client_id      = String("emote-") + s_device_id;

  secure_client.setCACert(s_ca_cert_pem);
  secure_client.setTimeout(MQTT_SOCKET_TIMEOUT_S);  // TLS handshake bound
  client.setServer(s_host.c_str(), s_port);
  client.setBufferSize(MQTT_BUFFER_SIZE);
  client.setKeepAlive(MQTT_KEEPALIVE_S);
  client.setSocketTimeout(MQTT_SOCKET_TIMEOUT_S);
  client.setCallback(on_message);

  s_inbox_q     = xQueueCreate(8,  sizeof(InboundMsg*));
  s_publish_q   = xQueueCreate(16, sizeof(PublishReq*));
  s_subscribe_q = xQueueCreate(8,  sizeof(SubscribeReq*));

  if (!s_task) {
    // 16 KB stack is generous for TLS; core 0 so main loop (core 1)
    // never waits on the network.
    xTaskCreatePinnedToCore(mqtt_task, "mqtt_bus", 16384,
                            nullptr, 1, &s_task, 0);
  }
}

// Main-task drain of inbox + connect-event handler. Called from main loop.
void loop() {
  if (s_inbox_q) {
    InboundMsg* m = nullptr;
    while (xQueueReceive(s_inbox_q, &m, 0) == pdTRUE) {
      if (s_msg_handler) {
        s_msg_handler(String(m->topic), String(m->payload));
      }
      free(m->topic); free(m->payload); free(m);
    }
  }
  if (s_connected_event_pending) {
    s_connected_event_pending = false;
    if (s_on_connect) s_on_connect();
  }
}

bool is_connected() {
  return s_connected_now;
}

// Publish / subscribe are now enqueue-and-return. The MQTT task delivers
// them on its next iteration. Returns false only if allocation or queue
// push fails (queue full); the actual broker delivery isn't confirmed.
bool publish(const char* topic, const char* payload, bool retain) {
  if (!s_publish_q || !topic || !payload) return false;
  PublishReq* pr = (PublishReq*)malloc(sizeof(PublishReq));
  if (!pr) return false;
  pr->topic   = dup_str(topic, 128);
  pr->payload = dup_str(payload, 2048);
  pr->retain  = retain;
  if (!pr->topic || !pr->payload) {
    free(pr->topic); free(pr->payload); free(pr);
    return false;
  }
  if (xQueueSend(s_publish_q, &pr, pdMS_TO_TICKS(50)) != pdTRUE) {
    free(pr->topic); free(pr->payload); free(pr);
    return false;
  }
  return true;
}

bool subscribe(const char* topic) {
  if (!s_subscribe_q || !topic) return false;
  SubscribeReq* sr = (SubscribeReq*)malloc(sizeof(SubscribeReq));
  if (!sr) return false;
  sr->topic = dup_str(topic, 128);
  if (!sr->topic) { free(sr); return false; }
  if (xQueueSend(s_subscribe_q, &sr, pdMS_TO_TICKS(50)) != pdTRUE) {
    free(sr->topic); free(sr);
    return false;
  }
  return true;
}

void set_message_handler(MessageHandler h)      { s_msg_handler = h; }
void set_on_connect_handler(OnConnectHandler h) { s_on_connect  = h; }

String topic(const char* suffix) {
  String out;
  out.reserve(6 + s_pair_id.length() + 1 + strlen(suffix));
  out = "pair/";
  out += s_pair_id;
  out += '/';
  out += suffix;
  return out;
}

const String& pair_id()   { return s_pair_id; }
const String& device_id() { return s_device_id; }

}  // namespace mqtt_bus
