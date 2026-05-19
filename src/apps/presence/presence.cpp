#include "presence.h"

#include "platform/display.h"
#include "platform/touch.h"
#include "net/mqtt_bus.h"
#include "net/ota.h"
#include "net/web.h"
#include "net/wifi_mgr.h"
#include "store/prefs.h"
#include "data/glyphs.h"
#include "data/noto.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <WiFi.h>
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

namespace presence {

// ---- geometry ----
static constexpr int   CX             = 120;
static constexpr int   CY             = 120;
static constexpr int   R_OUTER        = 113;
static constexpr int   R_INNER        =  90;
static constexpr int   ARC_THICKNESS  =  12;

static constexpr float TAU             = 6.28318530718f;
static constexpr float ARC_FRACTION    = 0.70f;
static constexpr float ARC_FULL_SWEEP  = TAU * ARC_FRACTION;
static constexpr float ARC_START_ANGLE = 1.57079633f + TAU * (1.0f - ARC_FRACTION) * 0.5f;

static constexpr uint16_t TRACK_COLOR = 0x18C4;  // dim plum
// Track ticks at 25/50/75 % along the arc — render on the track ring as
// reference posts so the eye reads "the arc has crossed below the middle".
static constexpr uint16_t TICK_COLOR  = 0x29A8;  // muted plum, a touch brighter than the track

// ---- gesture / decay thresholds ----
static constexpr uint32_t LONG_PRESS_MS         = 700;
static constexpr uint32_t TAP_CHAIN_WINDOW_MS   = 300;
static constexpr int      DRAG_ENGAGE_PX        = 12;
static constexpr int      PICKER_DEAD_ZONE_PX   = 15;
static constexpr uint32_t TIME_SANITY_FLOOR     = 1700000000u;
static constexpr float    ANIM_TAU_SEC          = 0.20f;

// Tap-pulse animation — a single ring grows + fades from the tap point.
static constexpr uint32_t TAP_PULSE_DUR_MS      = 500;
static constexpr int      TAP_PULSE_MAX_R       = 60;

// Status dot
static constexpr int      STATUS_DOT_CX         = CX;
static constexpr int      STATUS_DOT_CY         = CY + (R_INNER + R_OUTER) / 2;
static constexpr int      STATUS_DOT_R          = ARC_THICKNESS / 2;
static constexpr uint32_t STATUS_FULL_MS        = 3000;
static constexpr uint32_t STATUS_FADE_MS        = 1000;

// Mutual-high celebration
static constexpr uint32_t CELEBRATION_DUR_MS    = 1500;
static constexpr int      CELEBRATION_MAX_R     = 145;
static constexpr int      CELEBRATION_RIPPLES   = 3;

// Idle threshold — after this long with no input, the cube screensaver
// takes over. The intermediate "idle clock" tier from sync-dial is gone;
// the streak counter above the centre icon is now the persistent ambient
// signal so a static dial face is informative enough on its own.
static constexpr uint32_t IDLE_SCREENSAVER_MS = 5u * 60u * 1000u; // 5 min

// While the dial isn't idle, mark dirty every 5 s so the slow decay shows
// as visible motion rather than a sudden jump after looking away.
static constexpr uint32_t DECAY_REDRAW_MS = 5u * 1000u;

// Heartbeat publish cadence (matches sync-dial's interval).
static constexpr uint32_t HEARTBEAT_INTERVAL_MS = 60u * 1000u;

// Nine activity slots — picker palette.
static constexpr int ACTIVITY_COUNT = 9;

// ---- runtime-tunable settings (local NVS only — not synced) ----
// Declared up top so heat_color() below can read them.
static uint16_t s_bars_low_color   = 0x29F2;   // deep indigo
static uint16_t s_bars_high_color  = 0xFA0A;   // hot coral
static uint8_t  s_mutual_threshold = 80;
static uint8_t  s_brightness       = 100;
static uint32_t s_decay_hours      = 6;        // 1..24
static uint32_t s_decay_seconds    = 6u * 3600u;

// ---- colour helpers ----
static constexpr uint16_t pack565(uint8_t r, uint8_t g, uint8_t b) {
  return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

static inline uint16_t fade_565(uint16_t c, float alpha) {
  if (alpha <= 0.0f) return 0x0000;
  if (alpha >= 1.0f) return c;
  const uint8_t r = (uint8_t)(((c >> 11) & 0x1F) * alpha);
  const uint8_t g = (uint8_t)(((c >>  5) & 0x3F) * alpha);
  const uint8_t b = (uint8_t)(( c        & 0x1F) * alpha);
  return (uint16_t)((r << 11) | (g << 5) | b);
}

// Hue slides down the heat ramp as freshness fades — at 0 the arc colour
// sits at the dim low-stop, at 100 it's the saturated high-stop. With the
// arc length shrinking *and* the colour cooling, the user sees decay as a
// deliberate continuous signal rather than a hard-to-spot length-only change.
static uint16_t heat_color(uint8_t value) {
  if (value == 0)   return s_bars_low_color;
  if (value >= 100) return s_bars_high_color;
  const int lo_r = (s_bars_low_color  >> 11) & 0x1F;
  const int lo_g = (s_bars_low_color  >>  5) & 0x3F;
  const int lo_b =  s_bars_low_color         & 0x1F;
  const int hi_r = (s_bars_high_color >> 11) & 0x1F;
  const int hi_g = (s_bars_high_color >>  5) & 0x3F;
  const int hi_b =  s_bars_high_color        & 0x1F;
  const int v = value;
  const int r = lo_r + ((hi_r - lo_r) * v) / 100;
  const int g = lo_g + ((hi_g - lo_g) * v) / 100;
  const int b = lo_b + ((hi_b - lo_b) * v) / 100;
  return (uint16_t)((r << 11) | (g << 5) | b);
}

// ---- slot/activity types ----
enum IconSet : uint8_t { ICON_SET_PHOS = 0, ICON_SET_NOTO = 1 };

struct Activity {
  uint8_t  set;        // IconSet
  char     name[32];   // phosphor name OR noto codepoint hex
  uint16_t fg;
};

struct SlotDefault {
  uint8_t     set;
  const char* name;
  uint16_t    fg;
};
static const SlotDefault DEFAULTS[ACTIVITY_COUNT] = {
  { ICON_SET_PHOS, "coffee",             pack565(180, 110,  60) },
  { ICON_SET_PHOS, "bowl-steam",         pack565(245, 145,  70) },
  { ICON_SET_PHOS, "popcorn",            pack565(245, 220, 100) },
  { ICON_SET_PHOS, "person-simple-walk", pack565(100, 195, 100) },
  { ICON_SET_PHOS, "game-controller",    pack565(165, 100, 215) },
  { ICON_SET_PHOS, "moon",               pack565(110, 170, 235) },
  { ICON_SET_PHOS, "music-notes",        pack565(220, 100, 180) },
  { ICON_SET_PHOS, "book-open",          pack565(200, 170, 120) },
  { ICON_SET_PHOS, "campfire",           pack565(230, 110,  50) },
};

static Activity s_slots[ACTIVITY_COUNT];
static int      s_slot_glyph_idx[ACTIVITY_COUNT] = { -1, -1, -1, -1, -1, -1, -1, -1, -1 };

// Unified lookup helpers. set==NOTO → codepoint hex; otherwise phosphor name.
static inline int icon_find(uint8_t set, const char* name) {
  if (!name) return -1;
  return (set == ICON_SET_NOTO) ? noto::find(name) : glyphs::find(name);
}
static inline const uint8_t* icon_data(uint8_t set, int idx) {
  if (idx < 0) return nullptr;
  return (set == ICON_SET_NOTO) ? noto::data_for(idx) : glyphs::data_for(idx);
}
static inline uint8_t parse_set_field(const char* s) {
  return (s && strcmp(s, "noto") == 0) ? ICON_SET_NOTO : ICON_SET_PHOS;
}
static inline const char* set_field_name(uint8_t s) {
  return s == ICON_SET_NOTO ? "noto" : "phos";
}

// ---- state ----
// Mine
static uint32_t s_my_touch_ts        = 0;     // unix epoch seconds, 0 = never (post-sync)
static uint32_t s_pre_sync_touch_ms  = 0;     // millis() of a tap before NTP synced; 0 = none pending
static Activity s_my_activity        = {};
static int      s_my_glyph_idx       = -1;
static uint8_t  s_my_displayed       = 0;
static float    s_my_animated        = 0.0f;

// Partner — comes back from retained `touch/<DID>` + `activity/<DID>` on connect.
// Not persisted to NVS.
static uint32_t s_partner_touch_ts   = 0;
static bool     s_partner_seen       = false;  // any retained payload received yet
static bool     s_partner_act_seen   = false;
static Activity s_partner_activity   = {};
static int      s_partner_glyph_idx  = -1;
static uint8_t  s_partner_displayed  = 0;
static float    s_partner_animated   = 0.0f;

// Render bookkeeping
static uint32_t s_anim_last_ms       = 0;
static uint8_t  s_rendered_mine      = 255;
static uint8_t  s_rendered_partner   = 255;
static uint32_t s_last_decay_redraw  = 0;
static bool     s_dirty              = true;

// Gesture FSM. Simpler than sync's: no vertical/horizontal drag and no
// double-tap. A press either becomes a tap (commit on release) or a
// long-press (opens the picker; release commits the hovered wedge).
static bool     s_was_pressed            = false;
static int      s_press_start_x          = 0;
static int      s_press_start_y          = 0;
static int      s_press_last_x           = 0;
static int      s_press_last_y           = 0;
static uint32_t s_press_start_ms         = 0;
static uint32_t s_last_tap_release_ms    = 0;
static int      s_tap_chain              = 0;
// Idle ms at the moment the most recent press started. If the release path
// decides the press was a CST816S phantom edge, we roll s_last_touch_ms
// back to (now - s_idle_at_press_start) so the screensaver still triggers.
static uint32_t s_idle_at_press_start    = 0;

// Idle timer (drives clock + screensaver). Bumped on every press-start
// AND on inbound `touch/<DID>` from the partner (a remote touch wakes us).
static uint32_t s_last_touch_ms          = 0;

// Long-press → radial picker.
static bool s_picker_mode  = false;
static int  s_picker_hover = -1;

// Tap pulse — small ring fading outward from the tap point.
static uint32_t s_tap_pulse_start_ms = 0;
static int      s_tap_pulse_x        = CX;
static int      s_tap_pulse_y        = CY;
static uint16_t s_tap_pulse_color    = 0xFFFF;

// Partner-activity "you have a new thing to look at" indicator. Set true
// when an inbound activity actually changes the triple; cleared on the
// next local tap. Drawn as a slow breathing halo around the centre icon.
static bool s_partner_pulse_active = false;

// Streak — number of contiguous 24-hour periods during which BOTH bars
// have stayed non-zero (strict: either bar hitting 0 resets). Anchored
// to the epoch second when the current run began; 0 = no current streak.
// Persisted to NVS so power loss / OTA / wifi blips don't reset it.
static uint32_t s_streak_start_ts = 0;

// Acknowledgement state for the mini self-activity icon below the centre.
// false = I've published an activity since partner's last touch (so they
// haven't acknowledged the current icon yet); true = they have touched
// since I last changed my activity. Drives the icon's colour: vibrant
// when unacknowledged, faded grey once they've seen it.
static bool s_mini_acknowledged = false;

// Status dot
enum StatusState : uint8_t { STATUS_RED = 0, STATUS_ORANGE = 1, STATUS_GREEN = 2 };
static StatusState s_status_last         = STATUS_RED;
static uint32_t    s_status_appeared_ms  = 0;

// Mutual-high celebration
static bool     s_celebrating           = false;
static bool     s_celebration_armed     = true;
static uint32_t s_celebrate_start_ms    = 0;
static uint16_t s_celebrate_color       = 0;

// Heartbeat
static uint32_t s_last_heartbeat_ms     = 0;

// Verbose mode (5×tap to enter, any tap to exit).
static constexpr int LOG_RING_SIZE = 24;
static constexpr int LOG_LINE_LEN  = 48;
static char     s_log_lines[LOG_RING_SIZE][LOG_LINE_LEN];
static uint32_t s_log_ms[LOG_RING_SIZE];
static int      s_log_head             = 0;
static int      s_log_count            = 0;
static bool     s_verbose_mode         = false;
static uint32_t s_verbose_last_refresh = 0;

// Render-borrow lock (OTA UI + debug screenshot endpoint).
static volatile bool s_paused = false;

// ---- log ----
static void plog(const char* fmt, ...) {
  char* dst = s_log_lines[s_log_head];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(dst, LOG_LINE_LEN, fmt, ap);
  va_end(ap);
  Serial.println(dst);
  s_log_ms[s_log_head] = millis();
  s_log_head = (s_log_head + 1) % LOG_RING_SIZE;
  if (s_log_count < LOG_RING_SIZE) s_log_count++;
  if (s_verbose_mode) s_dirty = true;
}

// ---- clock / freshness helpers ----
static inline uint32_t epoch_now()    { return (uint32_t)time(nullptr); }
static inline bool     clock_synced() { return epoch_now() > TIME_SANITY_FLOOR; }

// Linear decay from 100 % at touch_ts down to 0 over `s_decay_seconds`.
// Returns 0 when the clock isn't yet synced (caller should use the pre-sync
// fallback path instead).
static uint8_t compute_freshness(uint32_t ts) {
  if (ts == 0 || !clock_synced()) return 0;
  const uint32_t now = epoch_now();
  if (now <= ts) return 100;
  const uint32_t elapsed = now - ts;
  if (elapsed >= s_decay_seconds) return 0;
  const uint32_t left = s_decay_seconds - elapsed;
  return (uint8_t)((uint64_t)left * 100u / (uint64_t)s_decay_seconds);
}

// Pre-sync version, using millis() as the local monotonic clock. Used only
// while NTP hasn't caught up yet — once it does, the tap is promoted to a
// real epoch timestamp by promote_pre_sync_touch().
static uint8_t compute_freshness_pre_sync(uint32_t pulse_ms_anchor) {
  if (pulse_ms_anchor == 0) return 0;
  const uint32_t now = millis();
  if (now <= pulse_ms_anchor) return 100;
  const uint32_t elapsed_s = (now - pulse_ms_anchor) / 1000u;
  if (elapsed_s >= s_decay_seconds) return 0;
  const uint32_t left = s_decay_seconds - elapsed_s;
  return (uint8_t)((uint64_t)left * 100u / (uint64_t)s_decay_seconds);
}

static uint8_t compute_my_displayed() {
  if (s_my_touch_ts != 0) return compute_freshness(s_my_touch_ts);
  if (s_pre_sync_touch_ms != 0) return compute_freshness_pre_sync(s_pre_sync_touch_ms);
  return 0;
}

// Whole days elapsed since the current streak's start anchor. 0 when no
// active streak, or the anchor is from the future (clock skew on boot).
static uint32_t streak_days() {
  if (s_streak_start_ts == 0 || !clock_synced()) return 0;
  const uint32_t now = epoch_now();
  if (now <= s_streak_start_ts) return 0;
  return (now - s_streak_start_ts) / 86400u;
}

// ---- publish helpers ----
static String build_my_activity_json() {
  JsonDocument doc;
  doc["set"]  = set_field_name(s_my_activity.set);
  doc["name"] = (const char*)s_my_activity.name;
  doc["fg"]   = s_my_activity.fg;
  String out;
  serializeJson(doc, out);
  return out;
}

static void publish_touch(uint32_t ts) {
  if (!mqtt_bus::is_connected()) return;
  char buf[40];
  snprintf(buf, sizeof(buf), "{\"ts\":%lu}", (unsigned long)ts);
  const String t = mqtt_bus::topic((String("touch/") + mqtt_bus::device_id()).c_str());
  const bool ok = mqtt_bus::publish(t.c_str(), buf, /*retain=*/true);
  plog("pub touch ts=%lu %s", (unsigned long)ts, ok ? "ok" : "FAIL");
}

static void publish_my_activity() {
  if (!mqtt_bus::is_connected()) return;
  const String body = build_my_activity_json();
  const String t = mqtt_bus::topic((String("activity/") + mqtt_bus::device_id()).c_str());
  const bool ok = mqtt_bus::publish(t.c_str(), body.c_str(), /*retain=*/true);
  plog("pub activity %s:%s %s", set_field_name(s_my_activity.set),
       s_my_activity.name, ok ? "ok" : "FAIL");
}

// Forward decl — defined below, used by apply_slots_array() when a local
// edit needs to propagate to the partner.
static void publish_slots();

// ---- pre-sync tap promotion ----
// Called from tick() once the clock crosses the sanity floor. Anchors the
// pending pre-sync tap to a real epoch and republishes it so the partner
// gets a meaningful ts (not 0).
static void promote_pre_sync_touch() {
  if (s_pre_sync_touch_ms == 0) return;
  if (!clock_synced()) return;
  const uint32_t elapsed_s = (millis() - s_pre_sync_touch_ms) / 1000u;
  s_my_touch_ts       = epoch_now() - elapsed_s;
  s_pre_sync_touch_ms = 0;
  prefs::my_touch_ts_set(s_my_touch_ts);
  plog("clock synced; anchor my ts=%lu", (unsigned long)s_my_touch_ts);
  publish_touch(s_my_touch_ts);
}

// ---- activity (mine) ----
// Apply an Activity triple to my outgoing state. `republish` controls whether
// the change propagates over MQTT (true for local commits / web edits;
// false for retained-self-echo on reconnect, which we never see anyway since
// we filter own-DID). Persists to NVS on any real change.
static bool apply_my_activity(uint8_t set, const char* name, uint16_t fg, bool republish) {
  if (!name || !*name || strlen(name) >= sizeof(s_my_activity.name)) return false;
  const int idx = icon_find(set, name);
  if (idx < 0) return false;
  const bool changed = (set != s_my_activity.set)
                    || (s_my_activity.fg != fg)
                    || (strcmp(s_my_activity.name, name) != 0);
  s_my_activity.set = set;
  strncpy(s_my_activity.name, name, sizeof(s_my_activity.name) - 1);
  s_my_activity.name[sizeof(s_my_activity.name) - 1] = '\0';
  s_my_activity.fg  = fg;
  s_my_glyph_idx    = idx;
  if (changed) {
    prefs::my_activity_set(build_my_activity_json());
    // New icon → partner hasn't acknowledged this one yet. Resets even
    // on apply-from-MQTT-echo (which shouldn't fire here, but the
    // semantics are right either way: any change starts an unacked run).
    s_mini_acknowledged = false;
    s_dirty = true;
    if (republish) publish_my_activity();
  }
  return true;
}

static void load_my_activity() {
  // Default = first slot. Loaded later (after load_slots()), but DEFAULTS[0]
  // is always available so we can resolve it cheaply.
  uint8_t  set = DEFAULTS[0].set;
  const char* nm = DEFAULTS[0].name;
  uint16_t fg = DEFAULTS[0].fg;

  String blob = prefs::my_activity_get();
  if (blob.length() > 0) {
    JsonDocument doc;
    if (!deserializeJson(doc, blob) && doc.is<JsonObject>()) {
      const char* n2 = doc["name"] | (const char*)nullptr;
      const int   f2 = doc["fg"]   | -1;
      const char* sv = doc["set"]  | (const char*)nullptr;
      if (n2 && *n2 && strlen(n2) < sizeof(s_my_activity.name)
          && f2 >= 0 && f2 <= 0xFFFF) {
        set = parse_set_field(sv);
        nm  = n2;
        fg  = (uint16_t)f2;
      }
    }
  }

  s_my_activity.set = set;
  strncpy(s_my_activity.name, nm, sizeof(s_my_activity.name) - 1);
  s_my_activity.name[sizeof(s_my_activity.name) - 1] = '\0';
  s_my_activity.fg  = fg;
  s_my_glyph_idx    = icon_find(set, s_my_activity.name);
  if (s_my_glyph_idx < 0) {
    Serial.printf("[presence] WARN: my activity %s:'%s' not in baked set\n",
                  set_field_name(set), s_my_activity.name);
  }
}

// ---- slots (palette) ----
static String build_slots_json() {
  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  for (int i = 0; i < ACTIVITY_COUNT; i++) {
    JsonObject o = arr.add<JsonObject>();
    o["set"]  = set_field_name(s_slots[i].set);
    o["name"] = (const char*)s_slots[i].name;
    o["fg"]   = s_slots[i].fg;
  }
  String out;
  serializeJson(doc, out);
  return out;
}

// `republish` controls whether a local edit propagates over MQTT. True for
// web-UI commits (so the partner sees the new palette); false for inbound
// retained-MQTT applies (to avoid an echo loop).
static bool apply_slots_array(JsonArray arr, bool republish) {
  if (arr.size() != (size_t)ACTIVITY_COUNT) return false;
  for (int i = 0; i < ACTIVITY_COUNT; i++) {
    JsonObject o = arr[i];
    if (o.isNull()) return false;
    const char* nm  = o["name"] | (const char*)nullptr;
    const int   fg  = o["fg"]   | -1;
    const char* sv  = o["set"]  | (const char*)nullptr;
    if (!nm || !*nm || strlen(nm) >= sizeof(s_slots[0].name)) return false;
    if (fg < 0 || fg > 0xFFFF) return false;
    const uint8_t set = parse_set_field(sv);
    if (icon_find(set, nm) < 0) return false;
  }
  bool any = false;
  for (int i = 0; i < ACTIVITY_COUNT; i++) {
    JsonObject o = arr[i];
    const char*    nm  = o["name"];
    const uint16_t fg  = (uint16_t)(o["fg"].as<int>());
    const uint8_t  set = parse_set_field(o["set"] | (const char*)nullptr);
    if (set != s_slots[i].set || strcmp(s_slots[i].name, nm) != 0 || s_slots[i].fg != fg) {
      s_slots[i].set = set;
      strncpy(s_slots[i].name, nm, sizeof(s_slots[i].name) - 1);
      s_slots[i].name[sizeof(s_slots[i].name) - 1] = '\0';
      s_slots[i].fg = fg;
      s_slot_glyph_idx[i] = icon_find(set, s_slots[i].name);
      any = true;
    }
  }
  if (any) {
    prefs::slots_blob_set(build_slots_json());
    s_dirty = true;
    if (republish) publish_slots();
  }
  return true;
}

static void publish_slots() {
  if (!mqtt_bus::is_connected()) return;
  const String body = build_slots_json();
  // Shared topic — no DID suffix; broker's retained value is the source of
  // truth across the pair. Last writer wins.
  const String t = mqtt_bus::topic("slots");
  const bool ok = mqtt_bus::publish(t.c_str(), body.c_str(), /*retain=*/true);
  plog("pub slots %ub %s", (unsigned)body.length(), ok ? "ok" : "FAIL");
}

static void load_slots() {
  String blob = prefs::slots_blob_get();
  JsonDocument doc;
  bool have = false;
  if (blob.length() > 0 && !deserializeJson(doc, blob) && doc.is<JsonArray>()) {
    have = (doc.size() == (size_t)ACTIVITY_COUNT);
  }
  for (int i = 0; i < ACTIVITY_COUNT; i++) {
    const char* nm  = DEFAULTS[i].name;
    uint16_t    fg  = DEFAULTS[i].fg;
    uint8_t     set = DEFAULTS[i].set;
    if (have) {
      JsonObject o = doc[i];
      if (!o.isNull()) {
        const char* n2 = o["name"] | (const char*)nullptr;
        const int   f2 = o["fg"]   | -1;
        const char* sv = o["set"]  | (const char*)nullptr;
        if (n2 && *n2 && strlen(n2) < sizeof(s_slots[0].name)) nm = n2;
        if (f2 >= 0 && f2 <= 0xFFFF) fg = (uint16_t)f2;
        if (sv) set = parse_set_field(sv);
      }
    }
    s_slots[i].set = set;
    strncpy(s_slots[i].name, nm, sizeof(s_slots[i].name) - 1);
    s_slots[i].name[sizeof(s_slots[i].name) - 1] = '\0';
    s_slots[i].fg = fg;
    s_slot_glyph_idx[i] = icon_find(set, s_slots[i].name);
    if (s_slot_glyph_idx[i] < 0) {
      Serial.printf("[presence] WARN: slot %d %s:'%s' not in baked set\n",
                    i, set_field_name(set), s_slots[i].name);
    }
  }
}

// ---- settings ----
static String build_settings_json() {
  JsonDocument doc;
  doc["bars_low"]    = s_bars_low_color;
  doc["bars_high"]   = s_bars_high_color;
  doc["mutual"]      = s_mutual_threshold;
  doc["decay_hours"] = s_decay_hours;
  doc["brightness"]  = s_brightness;
  String out;
  serializeJson(doc, out);
  return out;
}

static bool apply_settings_object(JsonObject o) {
  if (o.isNull()) return false;
  const int lo = o["bars_low"]    | -1;
  const int hi = o["bars_high"]   | -1;
  const int mt = o["mutual"]      | -1;
  const int dh = o["decay_hours"] | -1;
  const int br = o["brightness"]  | -1;
  if (lo < 0 || lo > 0xFFFF) return false;
  if (hi < 0 || hi > 0xFFFF) return false;
  if (mt < 0 || mt > 100)    return false;
  if (dh != -1 && (dh < 1 || dh > 24))    return false;
  if (br != -1 && (br < 0 || br > 100))   return false;
  bool any = false;
  if ((uint16_t)lo != s_bars_low_color)   { s_bars_low_color  = (uint16_t)lo; any = true; }
  if ((uint16_t)hi != s_bars_high_color)  { s_bars_high_color = (uint16_t)hi; any = true; }
  if ((uint8_t)mt  != s_mutual_threshold) { s_mutual_threshold = (uint8_t)mt; any = true; }
  if (dh >= 1 && (uint32_t)dh != s_decay_hours) {
    s_decay_hours   = (uint32_t)dh;
    s_decay_seconds = s_decay_hours * 3600u;
    any = true;
  }
  if (br >= 0 && (uint8_t)br != s_brightness) {
    s_brightness = (uint8_t)br;
    display::set_brightness(s_brightness);
    any = true;
  }
  if (any) {
    prefs::settings_blob_set(build_settings_json());
    s_dirty = true;
  }
  return true;
}

static void load_settings() {
  String blob = prefs::settings_blob_get();
  if (blob.length() == 0) return;
  JsonDocument doc;
  if (deserializeJson(doc, blob)) return;
  if (!doc.is<JsonObject>()) return;
  apply_settings_object(doc.as<JsonObject>());
}

// ---- arc drawing ----
static void draw_arc(int radius, int thickness, float frac, uint16_t color) {
  if (frac <= 0.0f || thickness <= 0) return;
  if (frac > 1.0f) frac = 1.0f;

  Arduino_Canvas* c = display::canvas();
  const int steps = (int)(ARC_FULL_SWEEP * (float)radius * frac);
  if (steps <= 0) return;

  const int r_lo = radius - (thickness / 2);
  const int r_hi = r_lo + thickness - 1;

  for (int i = 0; i <= steps; i++) {
    const float t  = (float)i / (float)steps;
    const float a  = ARC_START_ANGLE + t * ARC_FULL_SWEEP * frac;
    const float ca = cosf(a);
    const float sa = sinf(a);
    for (int r = r_lo; r <= r_hi; r++) {
      const int px = CX + (int)lroundf(ca * (float)r);
      const int py = CY + (int)lroundf(sa * (float)r);
      c->drawPixel(px, py, color);
    }
  }

  const int cap_r       = thickness / 2;
  const float a_start   = ARC_START_ANGLE;
  const float a_end     = ARC_START_ANGLE + ARC_FULL_SWEEP * frac;
  const int sx = CX + (int)lroundf(cosf(a_start) * (float)radius);
  const int sy = CY + (int)lroundf(sinf(a_start) * (float)radius);
  const int ex = CX + (int)lroundf(cosf(a_end)   * (float)radius);
  const int ey = CY + (int)lroundf(sinf(a_end)   * (float)radius);
  c->fillCircle(sx, sy, cap_r, color);
  c->fillCircle(ex, ey, cap_r, color);
}

static void draw_track(int radius, int thickness, uint16_t color) {
  draw_arc(radius, thickness, 1.0f, color);
}

// Three reference dots on the arc track at 25/50/75 % positions. They give
// the eye fixed posts so a glance reads "the arc is below the middle tick"
// rather than having to compare relative arc lengths from memory.
static void draw_track_ticks(int radius) {
  Arduino_Canvas* c = display::canvas();
  const float fracs[3] = { 0.25f, 0.50f, 0.75f };
  for (int i = 0; i < 3; i++) {
    const float a = ARC_START_ANGLE + ARC_FULL_SWEEP * fracs[i];
    const int   x = CX + (int)lroundf(cosf(a) * (float)radius);
    const int   y = CY + (int)lroundf(sinf(a) * (float)radius);
    c->fillCircle(x, y, 2, TICK_COLOR);
  }
}

// ---- glyph blit ----
static void blit_glyph_1bit(int dst_x, int dst_y, const uint8_t* data, uint16_t fg) {
  if (!data) return;
  Arduino_Canvas* c = display::canvas();
  const int row_bytes = glyphs::W / 8;
  for (int j = 0; j < glyphs::H; j++) {
    for (int x_byte = 0; x_byte < row_bytes; x_byte++) {
      const uint8_t b = data[j * row_bytes + x_byte];
      if (b == 0) continue;
      const int base_x = dst_x + x_byte * 8;
      for (int i = 0; i < 8; i++) {
        if (b & (0x80 >> i)) {
          c->drawPixel(base_x + i, dst_y + j, fg);
        }
      }
    }
  }
}

static void blit_glyph_half(int dst_x, int dst_y, const uint8_t* data, uint16_t fg) {
  if (!data) return;
  Arduino_Canvas* c = display::canvas();
  const int row_bytes = glyphs::W / 8;
  for (int j = 0; j < 40; j++) {
    for (int i = 0; i < 40; i++) {
      int count = 0;
      for (int dj = 0; dj < 2; dj++) {
        for (int di = 0; di < 2; di++) {
          const int sx = 2 * i + di;
          const int sy = 2 * j + dj;
          if (data[sy * row_bytes + sx / 8] & (0x80 >> (sx % 8))) count++;
        }
      }
      if (count >= 2) {
        c->drawPixel(dst_x + i, dst_y + j, fg);
      }
    }
  }
}

// ---- radial picker ----
// 9 wedges spaced 40° each (TAU/9). Wedge 0 sits at 12 o'clock, indices
// increase clockwise. Returns -1 if inside the centre dead zone.
static int compute_wedge(int px, int py) {
  const int dx = px - CX;
  const int dy = py - CY;
  if (dx * dx + dy * dy < PICKER_DEAD_ZONE_PX * PICKER_DEAD_ZONE_PX) return -1;
  float ang = atan2f((float)dy, (float)dx) + 1.5707963f;
  if (ang < 0) ang += TAU;
  const float wedge_span = TAU / (float)ACTIVITY_COUNT;
  ang += wedge_span * 0.5f;
  if (ang >= TAU) ang -= TAU;
  return ((int)(ang / wedge_span)) % ACTIVITY_COUNT;
}

static void render_radial_picker() {
  Arduino_Canvas* c = display::canvas();
  c->fillScreen(0x0000);

  constexpr int   WEDGE_R       = 85;
  constexpr int   HALF_GLYPH_SZ = 40;
  constexpr int   HALO_R        = HALF_GLYPH_SZ / 2 + 4;
  constexpr float WEDGE_SPAN    = TAU / (float)ACTIVITY_COUNT;

  // Compare against my current activity by triple (set+name+fg) — slots
  // are local palette entries that don't bind 1:1 to my activity.
  auto is_current_slot = [](int i) {
    return s_slots[i].set == s_my_activity.set
        && s_slots[i].fg  == s_my_activity.fg
        && strcmp(s_slots[i].name, s_my_activity.name) == 0;
  };

  for (int i = 0; i < ACTIVITY_COUNT; i++) {
    const float ang = (float)i * WEDGE_SPAN;
    const int wx = CX + (int)lroundf((float)WEDGE_R * sinf(ang));
    const int wy = CY - (int)lroundf((float)WEDGE_R * cosf(ang));

    const bool is_hover   = (s_picker_hover == i);
    const bool is_current = is_current_slot(i);
    if (is_hover) {
      c->fillCircle(wx, wy, HALO_R, fade_565(s_slots[i].fg, 0.35f));
    } else if (is_current) {
      c->drawCircle(wx, wy, HALO_R,     fade_565(s_slots[i].fg, 0.55f));
      c->drawCircle(wx, wy, HALO_R - 1, fade_565(s_slots[i].fg, 0.55f));
    }

    const int gi = s_slot_glyph_idx[i];
    if (gi >= 0) {
      blit_glyph_half(wx - HALF_GLYPH_SZ / 2, wy - HALF_GLYPH_SZ / 2,
                      icon_data(s_slots[i].set, gi), s_slots[i].fg);
    }
  }

  c->fillCircle(CX, CY, 4, pack565(60, 60, 80));
}

// ---- screensaver (3D wireframe cube with chromatic-aberration jitter) ----
static void render_screensaver(uint32_t now_ms) {
  Arduino_Canvas* c = display::canvas();
  c->fillScreen(0x0000);

  constexpr int   BLOCK_PX  = 6;
  constexpr float CUBE_HALF = 42.0f;
  constexpr float PROJ_D    = 180.0f;

  static const float V[8][3] = {
    {-CUBE_HALF, -CUBE_HALF, -CUBE_HALF},
    { CUBE_HALF, -CUBE_HALF, -CUBE_HALF},
    { CUBE_HALF,  CUBE_HALF, -CUBE_HALF},
    {-CUBE_HALF,  CUBE_HALF, -CUBE_HALF},
    {-CUBE_HALF, -CUBE_HALF,  CUBE_HALF},
    { CUBE_HALF, -CUBE_HALF,  CUBE_HALF},
    { CUBE_HALF,  CUBE_HALF,  CUBE_HALF},
    {-CUBE_HALF,  CUBE_HALF,  CUBE_HALF},
  };
  static const uint8_t E[12][2] = {
    {0,1},{1,2},{2,3},{3,0},
    {4,5},{5,6},{6,7},{7,4},
    {0,4},{1,5},{2,6},{3,7},
  };

  const float t = (float)now_ms * 0.001f;
  const float ax = t * 0.41f;
  const float ay = t * 0.59f;
  const float az = t * 0.31f;
  const float sax = sinf(ax), cax = cosf(ax);
  const float say = sinf(ay), cay = cosf(ay);
  const float saz = sinf(az), caz = cosf(az);

  float sx[8], sy[8];
  for (int i = 0; i < 8; i++) {
    float x = V[i][0], y = V[i][1], z = V[i][2];
    float y2 = y * cax - z * sax;
    float z2 = y * sax + z * cax;
    y = y2; z = z2;
    float x2 = x * cay + z * say;
    z2      = -x * say + z * cay;
    x = x2; z = z2;
    x2 = x * caz - y * saz;
    y2 = x * saz + y * caz;
    x = x2; y = y2;
    const float pd = PROJ_D / (PROJ_D + z);
    const float qx = (float)CX + x * pd;
    const float qy = (float)CY + y * pd;
    sx[i] = (float)(((int)qx / BLOCK_PX) * BLOCK_PX);
    sy[i] = (float)(((int)qy / BLOCK_PX) * BLOCK_PX);
  }

  const float gt = (float)now_ms * 0.00065f;
  const float env = sinf(gt) * sinf(gt * 2.7f);
  const float burst = (env > 0.78f) ? (env - 0.78f) * 8.0f : 0.0f;
  const int base = 5;
  const int jR = (int)random(-2, 3) + (int)(burst * (int)random(-3, 4));
  const int jB = (int)random(-2, 3) + (int)(burst * (int)random(-3, 4));
  const int jyR = (int)random(-1, 2) + (int)(burst * (int)random(-3, 4));
  const int jyB = (int)random(-1, 2) + (int)(burst * (int)random(-3, 4));
  const int dxR = -base + jR - (int)(burst * 5.0f);
  const int dxB =  base + jB + (int)(burst * 5.0f);
  const int dyR = jyR + (int)(sinf((float)now_ms * 0.0031f) * burst * 4.0f);
  const int dyB = jyB - (int)(sinf((float)now_ms * 0.0037f) * burst * 4.0f);

  auto draw_segment = [&](float x0, float y0, float x1, float y1,
                          int ox, int oy, uint16_t col) {
    const float ddx = x1 - x0, ddy = y1 - y0;
    const float len = sqrtf(ddx * ddx + ddy * ddy);
    const int n = ((int)(len / (float)BLOCK_PX)) > 0
                    ? (int)(len / (float)BLOCK_PX) : 1;
    for (int i = 0; i <= n; i++) {
      const float u = (float)i / (float)n;
      const int px = (((int)(x0 + ddx * u)) / BLOCK_PX) * BLOCK_PX + ox;
      const int py = (((int)(y0 + ddy * u)) / BLOCK_PX) * BLOCK_PX + oy;
      c->fillRect(px, py, BLOCK_PX, BLOCK_PX, col);
    }
  };

  auto draw_cube = [&](int ox, int oy, uint16_t col) {
    for (int e = 0; e < 12; e++) {
      const int a = E[e][0], b = E[e][1];
      draw_segment(sx[a], sy[a], sx[b], sy[b], ox, oy, col);
    }
  };

  draw_cube(dxR, dyR, 0xF800);
  draw_cube(dxB, dyB, 0x001F);
  draw_cube(0,    0,   0xFFFF);
}

// ---- celebration ----
static void render_celebration(uint32_t elapsed) {
  Arduino_Canvas* c = display::canvas();
  const float t = (float)elapsed / (float)CELEBRATION_DUR_MS;

  float flash_a = 0.0f;
  if (t < 0.07f)       flash_a = 1.0f;
  else if (t < 0.25f)  flash_a = 1.0f - (t - 0.07f) / (0.25f - 0.07f);
  c->fillScreen(fade_565(s_celebrate_color, flash_a));

  for (int i = 0; i < CELEBRATION_RIPPLES; i++) {
    const float t0 = i * 0.20f;
    const float t1 = t0 + 0.65f;
    if (t < t0 || t > t1) continue;
    const float lt = (t - t0) / (t1 - t0);
    const int   r  = (int)(lt * (float)CELEBRATION_MAX_R);
    if (r < 1) continue;
    const uint16_t col = fade_565(s_celebrate_color, 1.0f - lt);
    c->drawCircle(CX, CY, r,     col);
    c->drawCircle(CX, CY, r + 1, col);
  }
}

// ---- verbose ----
static void render_verbose() {
  Arduino_Canvas* c = display::canvas();
  c->fillScreen(0x0000);
  c->setFont(NULL);
  c->setTextSize(1);

  char buf[48];

  snprintf(buf, sizeof(buf), "wifi:%s  mqtt:%s",
           wifi_mgr::is_connected() ? "up" : "DOWN",
           mqtt_bus::is_connected() ? "up" : "DOWN");
  c->setTextColor(0xFFFF);
  c->setCursor(60, 32); c->print(buf);

  snprintf(buf, sizeof(buf), "heap:%luk  up:%lus",
           (unsigned long)(ESP.getFreeHeap() / 1024),
           (unsigned long)(millis() / 1000));
  c->setCursor(60, 44); c->print(buf);

  snprintf(buf, sizeof(buf), "me:%u  they:%u  seen:%s",
           s_my_displayed, s_partner_displayed,
           s_partner_seen ? "y" : "n");
  c->setCursor(40, 56); c->print(buf);

  c->drawFastHLine(20, 66, 200, 0x39E7);

  const int max_show = 14;
  const int n = (s_log_count < max_show) ? s_log_count : max_show;
  const uint32_t now = millis();
  for (int i = 0; i < n; i++) {
    const int idx = (s_log_head - n + i + LOG_RING_SIZE) % LOG_RING_SIZE;
    const int y   = 76 + i * 10;
    if (y > 210) break;
    const uint32_t age_ms = (now > s_log_ms[idx]) ? (now - s_log_ms[idx]) : 0;
    char prefix[8];
    snprintf(prefix, sizeof(prefix), "-%3lus", (unsigned long)(age_ms / 1000));
    c->setTextColor(0x8C71);
    c->setCursor(14, y); c->print(prefix);
    c->setTextColor(0xFFFF);
    c->setCursor(14 + 5 * 6, y); c->print(s_log_lines[idx]);
  }

  c->setTextColor(0x4208);
  c->setCursor(78, 220); c->print("tap to exit");
}

// ---- normal dial ----
static void render_dial() {
  Arduino_Canvas* c = display::canvas();
  c->fillScreen(0x0000);

  // Tracks first, then ticks (so ticks read on top of the dim track).
  draw_track(R_OUTER, ARC_THICKNESS, TRACK_COLOR);
  draw_track(R_INNER, ARC_THICKNESS, TRACK_COLOR);
  draw_track_ticks(R_OUTER);
  draw_track_ticks(R_INNER);

  const uint8_t round_mine    = (uint8_t)lroundf(s_my_animated);
  const uint8_t round_partner = (uint8_t)lroundf(s_partner_animated);
  draw_arc(R_OUTER, ARC_THICKNESS, s_partner_animated / 100.0f, heat_color(round_partner));
  draw_arc(R_INNER, ARC_THICKNESS, s_my_animated      / 100.0f, heat_color(round_mine));
  s_rendered_mine    = round_mine;
  s_rendered_partner = round_partner;

  // Streak counter — small "Nd" above the centre icon, visible when the
  // current streak has crossed at least one full 24-hour boundary. Sits
  // in the space between the inner arc (which curves to y≈30 at top) and
  // the glyph (which starts at y≈80). The idle clock that used to live
  // at the bottom is gone — the streak replaces it as the ambient
  // "we're doing this together" indicator.
  const uint32_t streak = streak_days();
  if (streak > 0) {
    char buf[12];
    snprintf(buf, sizeof(buf), "%lud", (unsigned long)streak);
    c->setFont(NULL);
    c->setTextSize(1);
    c->setTextColor(pack565(190, 190, 210));
    const int text_w = (int)strlen(buf) * 6;
    c->setCursor(CX - text_w / 2, 68);
    c->print(buf);
  }

  // Centre glyph = partner's activity. Only drawn once we've actually
  // received their retained activity payload — until then the centre stays
  // dark so a fresh pair doesn't look like the partner is showing "coffee"
  // by default.
  if (s_partner_act_seen && s_partner_glyph_idx >= 0) {
    // "New activity from partner" halo — slow breathing ring just outside
    // the glyph bounds, in their activity colour. Drawn UNDER the glyph
    // so the icon stays the focal point. Cleared on the next local tap.
    if (s_partner_pulse_active) {
      const float phase = (float)(millis() % 1500) / 1500.0f * TAU;
      const float alpha = 0.45f + 0.30f * sinf(phase);
      const uint16_t col = fade_565(s_partner_activity.fg, alpha);
      c->drawCircle(CX, CY, 50, col);
      c->drawCircle(CX, CY, 51, col);
    }
    const int gx = CX - glyphs::W / 2;  // baked glyphs are 80×80 from both sets
    const int gy = CY - glyphs::H / 2;
    blit_glyph_1bit(gx, gy,
                    icon_data(s_partner_activity.set, s_partner_glyph_idx),
                    s_partner_activity.fg);
  }

  // Mini self-activity below the centre — at 40×40 (half size). Lets me
  // see what I'm currently broadcasting without going to the picker or
  // web UI. Sits in the bottom-arc gap (6 o'clock cutout) with a small
  // gap above the status dot at y=221.
  //
  // Colour:
  //   - Unacknowledged (default after any change to my activity) →
  //     vibrant, in my activity's fg colour
  //   - Acknowledged (partner has touched since I last changed activity) →
  //     muted grey, so "they saw it" reads as a calm visual stand-down
  if (s_my_glyph_idx >= 0) {
    constexpr int MINI_SZ = 40;
    constexpr int MINI_Y  = 174;  // top edge — glyph spans y=174..214
    const uint16_t mini_fg = s_mini_acknowledged
        ? pack565(95, 95, 110)   // soft slate grey
        : s_my_activity.fg;
    blit_glyph_half(CX - MINI_SZ / 2, MINI_Y,
                    icon_data(s_my_activity.set, s_my_glyph_idx),
                    mini_fg);
  }

  // Status dot (mine).
  const uint32_t status_elapsed = millis() - s_status_appeared_ms;
  float status_alpha = 0.0f;
  if (s_status_last != STATUS_GREEN) {
    status_alpha = 1.0f;
  } else if (status_elapsed < STATUS_FULL_MS) {
    status_alpha = 1.0f;
  } else if (status_elapsed < STATUS_FULL_MS + STATUS_FADE_MS) {
    status_alpha = 1.0f - (float)(status_elapsed - STATUS_FULL_MS) / (float)STATUS_FADE_MS;
  }
  if (status_alpha > 0.0f) {
    uint16_t base;
    switch (s_status_last) {
      case STATUS_GREEN:  base = pack565( 80, 200, 100); break;
      case STATUS_ORANGE: base = pack565(245, 150,  40); break;
      default:            base = pack565(230,  60,  50); break;
    }
    c->fillCircle(STATUS_DOT_CX, STATUS_DOT_CY, STATUS_DOT_R,
                  fade_565(base, status_alpha));
  }

  // Tap pulse — single ring expanding from the tap point, fading out.
  if (s_tap_pulse_start_ms != 0) {
    const uint32_t pe = millis() - s_tap_pulse_start_ms;
    if (pe < TAP_PULSE_DUR_MS) {
      const float t  = (float)pe / (float)TAP_PULSE_DUR_MS;
      const int   pr = 10 + (int)(t * (float)(TAP_PULSE_MAX_R - 10));
      const uint16_t pc = fade_565(s_tap_pulse_color, 1.0f - t);
      c->drawCircle(s_tap_pulse_x, s_tap_pulse_y, pr,     pc);
      c->drawCircle(s_tap_pulse_x, s_tap_pulse_y, pr + 1, pc);
    }
  }
}

// ---- render dispatch ----
static void render() {
  if (s_verbose_mode) {
    render_verbose();
    display::push();
    return;
  }
  if (s_celebrating) {
    render_celebration(millis() - s_celebrate_start_ms);
    display::push();
    return;
  }
  if (s_picker_mode) {
    render_radial_picker();
    display::push();
    return;
  }
  const uint32_t idle_ms = millis() - s_last_touch_ms;
  if (idle_ms >= IDLE_SCREENSAVER_MS) {
    render_screensaver(millis());
    display::push();
    return;
  }
  render_dial();
  display::push();
}

// ---- heartbeat ----
static String build_heartbeat_json() {
  JsonDocument doc;
  doc["uptime_s"]   = (uint32_t)(millis() / 1000);
  doc["free_heap"]  = (uint32_t)ESP.getFreeHeap();
  doc["free_psram"] = (uint32_t)ESP.getFreePsram();
  doc["wifi"]       = wifi_mgr::is_connected();
  doc["rssi"]       = wifi_mgr::is_connected() ? (int)WiFi.RSSI() : 0;
  doc["mqtt"]       = mqtt_bus::is_connected();
  doc["me_fresh"]      = s_my_displayed;
  doc["partner_fresh"] = s_partner_displayed;
  doc["partner_seen"]  = s_partner_seen;
  doc["my_touch_ts"]      = s_my_touch_ts;
  doc["partner_touch_ts"] = s_partner_touch_ts;
  doc["streak_days"]      = streak_days();
  doc["idle_s"]     = (uint32_t)((millis() - s_last_touch_ms) / 1000);
  doc["did"]        = mqtt_bus::device_id();
  String out;
  serializeJson(doc, out);
  return out;
}

static void heartbeat_tick() {
  const uint32_t now = millis();
  if (s_last_heartbeat_ms != 0 && (now - s_last_heartbeat_ms) < HEARTBEAT_INTERVAL_MS) return;
  s_last_heartbeat_ms = now;

  const int rssi_now = wifi_mgr::is_connected() ? (int)WiFi.RSSI() : 0;
  plog("hb up=%lus heap=%luk rssi=%ddBm",
       (unsigned long)(now / 1000),
       (unsigned long)(ESP.getFreeHeap() / 1024),
       rssi_now);

  if (mqtt_bus::is_connected()) {
    const String body = build_heartbeat_json();
    const String t = mqtt_bus::topic((String("heartbeat/") + mqtt_bus::device_id()).c_str());
    mqtt_bus::publish(t.c_str(), body.c_str(), /*retain=*/true);
  }
}

// ---- public API ----
void begin() {
  s_my_touch_ts  = prefs::my_touch_ts_get();
  s_my_displayed = compute_freshness(s_my_touch_ts);
  s_my_animated  = (float)s_my_displayed;

  s_partner_touch_ts  = 0;
  s_partner_seen      = false;
  s_partner_act_seen  = false;
  s_partner_displayed = 0;
  s_partner_animated  = 0.0f;

  s_anim_last_ms       = millis();
  s_rendered_mine      = 255;
  s_rendered_partner   = 255;
  s_last_decay_redraw  = millis();
  s_status_last        = STATUS_RED;
  s_status_appeared_ms = millis();
  s_last_touch_ms      = millis();

  load_settings();
  display::set_brightness(s_brightness);
  load_slots();
  load_my_activity();
  s_streak_start_ts = prefs::streak_start_ts_get();

  s_dirty = true;

  Serial.printf("[presence] begin: my_ts=%lu fresh=%u activity=%s:%s streak_anchor=%lu\n",
                (unsigned long)s_my_touch_ts, s_my_displayed,
                set_field_name(s_my_activity.set), s_my_activity.name,
                (unsigned long)s_streak_start_ts);
}

void set_paused(bool paused) { s_paused = paused; }
bool is_paused()             { return s_paused; }

// Record a fresh local touch. Sets my freshness anchor to "now", snaps the
// animated inner arc to 100, persists, and publishes retained over MQTT so
// the partner sees the right freshness on next connect.
static void commit_tap(int tap_x, int tap_y) {
  if (clock_synced()) {
    s_my_touch_ts = epoch_now();
    prefs::my_touch_ts_set(s_my_touch_ts);
    publish_touch(s_my_touch_ts);
  } else {
    // Pre-sync: keep a millis-based anchor; promote to real ts + republish
    // once NTP catches up. See promote_pre_sync_touch().
    s_pre_sync_touch_ms = millis();
    plog("tap (pre-sync) — deferred publish");
  }
  s_my_displayed = 100;
  s_my_animated  = 100.0f;
  s_tap_pulse_start_ms = millis();
  s_tap_pulse_x        = tap_x;
  s_tap_pulse_y        = tap_y;
  s_tap_pulse_color    = s_my_activity.fg ? s_my_activity.fg : 0xFFFF;
  // Any local tap counts as acknowledging the partner-activity pulse —
  // the user looked at the dial and acted.
  s_partner_pulse_active = false;
  s_dirty = true;
}

void tick() {
  // OTA upload + debug screenshot endpoint borrow the canvas; bail before
  // touching it. The 80 ms release latch in touch.cpp keeps continuous
  // drags working without us needing to poll here.
  if (ota::is_active() || s_paused) return;

  // ---- touch / gesture edge tracking ----
  bool pressed;
  int  tx = 0, ty = 0;
  touch::poll(pressed, tx, ty);
  const uint32_t now_ms = millis();

  if (pressed) { s_press_last_x = tx; s_press_last_y = ty; }

  // Press start: provisionally bump idle (so screen wakes); remember the
  // pre-press idle so the release path can undo it if this was phantom.
  if (pressed && !s_was_pressed) {
    s_idle_at_press_start = now_ms - s_last_touch_ms;
    s_last_touch_ms = now_ms;
    s_press_start_x  = tx;
    s_press_start_y  = ty;
    s_press_start_ms = now_ms;
    s_press_last_x   = tx;
    s_press_last_y   = ty;
    s_dirty = true;
  } else if (pressed && s_was_pressed) {
    const int dx  = tx - s_press_start_x;
    const int dy  = ty - s_press_start_y;
    const int adx = abs(dx);
    const int ady = abs(dy);

    // Long-press while still near the press point → open radial picker.
    if (!s_picker_mode && !s_celebrating
        && adx < DRAG_ENGAGE_PX && ady < DRAG_ENGAGE_PX
        && (now_ms - s_press_start_ms) >= LONG_PRESS_MS) {
      s_picker_mode  = true;
      s_picker_hover = compute_wedge(tx, ty);
      s_dirty        = true;
      plog("picker open");
    }
    if (s_picker_mode) {
      const int new_hover = compute_wedge(tx, ty);
      if (new_hover != s_picker_hover) {
        s_picker_hover = new_hover;
        s_dirty = true;
      }
    }
  } else if (!pressed && s_was_pressed) {
    // ---- release ----
    // Phantom-touch filter: a very brief, motionless press is almost
    // certainly a CST816S spurious edge. Roll the idle counter back so
    // the screensaver still has a chance to trigger on noisier units.
    const uint32_t hold_ms = now_ms - s_press_start_ms;
    const int adx = abs(s_press_last_x - s_press_start_x);
    const int ady = abs(s_press_last_y - s_press_start_y);
    const bool meaningful = (hold_ms >= 30) || (adx > 5) || (ady > 5);
    if (!meaningful && !s_picker_mode) {
      s_last_touch_ms = now_ms - s_idle_at_press_start;
      plog("ignore phantom touch %lums (%dx%dpx)",
           (unsigned long)hold_ms, adx, ady);
    } else if (s_picker_mode) {
      // Commit hovered wedge if any; otherwise the release cancels.
      if (s_picker_hover >= 0 && s_picker_hover < ACTIVITY_COUNT) {
        const Activity& sl = s_slots[s_picker_hover];
        const bool same =
            sl.set == s_my_activity.set
            && sl.fg == s_my_activity.fg
            && strcmp(sl.name, s_my_activity.name) == 0;
        if (!same) {
          apply_my_activity(sl.set, sl.name, sl.fg, /*republish=*/true);
          plog("picker → %s:%s", set_field_name(sl.set), sl.name);
        } else {
          plog("picker → (no change)");
        }
      } else {
        plog("picker cancel");
      }
      s_picker_mode  = false;
      s_picker_hover = -1;
      s_dirty        = true;
    } else {
      // Tap. In verbose mode any tap exits without recording. Otherwise we
      // commit the touch immediately (instant feel) AND tally a chain — a
      // 5-tap chain inside TAP_CHAIN_WINDOW_MS each toggles verbose.
      if (s_verbose_mode) {
        s_verbose_mode = false;
        s_tap_chain = 0;
        s_last_tap_release_ms = 0;
        s_dirty = true;
      } else {
        commit_tap(s_press_last_x, s_press_last_y);
        if (s_last_tap_release_ms != 0
            && (now_ms - s_last_tap_release_ms) < TAP_CHAIN_WINDOW_MS) {
          s_tap_chain++;
        } else {
          s_tap_chain = 1;
        }
        s_last_tap_release_ms = now_ms;
        if (s_tap_chain >= 5) {
          plog("verbose mode on (5x tap)");
          s_verbose_mode = true;
          s_tap_chain = 0;
          s_last_tap_release_ms = 0;
          s_dirty = true;
        }
      }
    }
  }
  s_was_pressed = pressed;

  // ---- pre-sync tap promotion once NTP catches up ----
  if (s_pre_sync_touch_ms != 0 && clock_synced()) {
    promote_pre_sync_touch();
  }

  // ---- recompute decayed targets ----
  s_my_displayed      = compute_my_displayed();
  s_partner_displayed = compute_freshness(s_partner_touch_ts);

  // ---- streak bookkeeping (strict: either bar at 0 resets) ----
  // Only evaluate once we have a real epoch clock AND both sides have at
  // least one anchor (mine from NVS or this session, partner's via the
  // retained `touch/<DID>` replay on connect). Without the guard, every
  // boot would briefly see partner_touch_ts==0 → reset the streak before
  // the retained payload arrives.
  if (clock_synced() && s_my_touch_ts != 0 && s_partner_touch_ts != 0) {
    const bool both_nonzero = (s_my_displayed > 0) && (s_partner_displayed > 0);
    if (both_nonzero && s_streak_start_ts == 0) {
      s_streak_start_ts = epoch_now();
      prefs::streak_start_ts_set(s_streak_start_ts);
      plog("streak started");
    } else if (!both_nonzero && s_streak_start_ts != 0) {
      const uint32_t had = (epoch_now() - s_streak_start_ts) / 86400u;
      plog("streak broke at %lud", (unsigned long)had);
      s_streak_start_ts = 0;
      prefs::streak_start_ts_set(0);
      s_dirty = true;  // streak counter on dial disappears
    }
  }

  // ---- ease animated values toward targets ----
  const uint32_t now_anim_ms = millis();
  const float dt = (float)(now_anim_ms - s_anim_last_ms) / 1000.0f;
  s_anim_last_ms = now_anim_ms;
  const float k = (dt <= 0.0f) ? 0.0f : (1.0f - expf(-dt / ANIM_TAU_SEC));
  s_my_animated      += ((float)s_my_displayed      - s_my_animated)      * k;
  s_partner_animated += ((float)s_partner_displayed - s_partner_animated) * k;
  if (fabsf((float)s_my_displayed      - s_my_animated)      < 0.5f) s_my_animated      = (float)s_my_displayed;
  if (fabsf((float)s_partner_displayed - s_partner_animated) < 0.5f) s_partner_animated = (float)s_partner_displayed;

  const uint8_t round_mine    = (uint8_t)lroundf(s_my_animated);
  const uint8_t round_partner = (uint8_t)lroundf(s_partner_animated);
  if (round_mine != s_rendered_mine || round_partner != s_rendered_partner) {
    s_dirty = true;
  }

  // ---- status dot transition + fade dirty ----
  const bool wifi = wifi_mgr::is_connected();
  const bool mqtt = mqtt_bus::is_connected();
  const StatusState obs = wifi ? (mqtt ? STATUS_GREEN : STATUS_ORANGE) : STATUS_RED;
  if (obs != s_status_last) {
    const char* names[3] = { "RED", "ORANGE", "GREEN" };
    plog("status: %s -> %s", names[s_status_last], names[obs]);
    s_status_last = obs;
    s_status_appeared_ms = now_anim_ms;
    s_dirty = true;
  }
  const uint32_t status_elapsed = now_anim_ms - s_status_appeared_ms;
  if (s_status_last == STATUS_GREEN
      && status_elapsed >= STATUS_FULL_MS
      && status_elapsed < STATUS_FULL_MS + STATUS_FADE_MS) {
    s_dirty = true;
  }

  // ---- mutual-high celebration ----
  // Hysteresis: armed only when at least one side has dipped MUTUAL_THR-5
  // below the trigger, so a single tap near the line doesn't fire twice.
  const uint8_t rearm_below = s_mutual_threshold > 5 ? s_mutual_threshold - 5 : 0;
  if (s_my_displayed < rearm_below || s_partner_displayed < rearm_below) {
    s_celebration_armed = true;
  }
  if (s_celebration_armed && !s_celebrating
      && s_my_displayed      >= s_mutual_threshold
      && s_partner_displayed >= s_mutual_threshold) {
    s_celebration_armed  = false;
    s_celebrating        = true;
    s_celebrate_start_ms = now_anim_ms;
    s_celebrate_color    =
        (s_partner_act_seen && s_partner_activity.fg)
            ? s_partner_activity.fg
            : (s_my_activity.fg ? s_my_activity.fg : 0xFFFF);
    s_dirty = true;
    plog("mutual high mine=%u they=%u", s_my_displayed, s_partner_displayed);
  }
  if (s_celebrating) {
    s_dirty = true;
    if ((now_anim_ms - s_celebrate_start_ms) >= CELEBRATION_DUR_MS) {
      s_celebrating = false;
      Serial.println("[presence] celebration done");
    }
  }

  // Tap pulse alive → keep dirty so it animates out.
  if (s_tap_pulse_start_ms != 0) {
    if ((now_anim_ms - s_tap_pulse_start_ms) < TAP_PULSE_DUR_MS) {
      s_dirty = true;
    } else {
      s_tap_pulse_start_ms = 0;
    }
  }

  // Partner-activity pulse breathes until tap dismisses it — mark dirty
  // every tick while active so the sin envelope animates smoothly.
  if (s_partner_pulse_active) {
    s_dirty = true;
  }

  // Idle states animate themselves; keep dirty so they update.
  const uint32_t idle_now = now_anim_ms - s_last_touch_ms;
  if (idle_now >= IDLE_SCREENSAVER_MS) {
    s_dirty = true;  // cube spins
  } else {
    // Active dial face. Periodic dirty so the slow decay reads as visible
    // motion (§3.3) and the streak counter rolls over at day boundaries
    // without waiting for the next external event.
    if (now_anim_ms - s_last_decay_redraw >= DECAY_REDRAW_MS) {
      s_last_decay_redraw = now_anim_ms;
      s_dirty = true;
    }
  }

  // Periodic verbose refresh so the "Xs ago" stamps tick.
  if (s_verbose_mode) {
    if (now_anim_ms - s_verbose_last_refresh > 500) {
      s_verbose_last_refresh = now_anim_ms;
      s_dirty = true;
    }
  }

  heartbeat_tick();

  if (s_dirty) {
    render();
    s_dirty = false;
  }

  // Live preview push (~10 Hz throttle in web.cpp).
  if (web::should_push_state()) {
    JsonDocument st;
    st["me_freshness"]      = s_my_displayed;
    st["partner_freshness"] = s_partner_displayed;
    {
      JsonObject m = st["my_activity"].to<JsonObject>();
      m["set"]  = set_field_name(s_my_activity.set);
      m["name"] = (const char*)s_my_activity.name;
      m["fg"]   = s_my_activity.fg;
    }
    {
      JsonObject p = st["partner_activity"].to<JsonObject>();
      p["set"]  = set_field_name(s_partner_activity.set);
      p["name"] = (const char*)s_partner_activity.name;
      p["fg"]   = s_partner_activity.fg;
    }
    st["partner_seen"] = s_partner_seen;
    st["streak_days"]  = streak_days();
    st["status"]       = (s_status_last == STATUS_GREEN ? "green" :
                         (s_status_last == STATUS_ORANGE ? "orange" : "red"));
    String j;
    serializeJson(st, j);
    web::push_state(j);
  }
}

// ---- MQTT plumbing ----

void on_mqtt(const String& topic, const String& payload) {
  const String touch_pref = mqtt_bus::topic("touch/");
  const String act_pref   = mqtt_bus::topic("activity/");
  const String hb_pref    = mqtt_bus::topic("heartbeat/");
  const String pres_pref  = mqtt_bus::topic("presence/");
  const String slots_topic = mqtt_bus::topic("slots");

  const bool is_touch = topic.startsWith(touch_pref);
  const bool is_act   = topic.startsWith(act_pref);
  const bool is_hb    = topic.startsWith(hb_pref);
  const bool is_pres  = topic.startsWith(pres_pref);
  const bool is_slots = (topic == slots_topic);
  if (!is_touch && !is_act && !is_hb && !is_pres && !is_slots) return;

  if (is_hb) {
    const String from = topic.substring(hb_pref.length());
    if (from == mqtt_bus::device_id()) return;
    JsonDocument doc;
    if (deserializeJson(doc, payload)) return;
    const long heap_kb = (long)((doc["free_heap"] | 0u) / 1024u);
    const int  rssi    = doc["rssi"]     | 0;
    const uint32_t up  = doc["uptime_s"] | 0u;
    plog("rx hb %s up=%lus heap=%ldk rssi=%d",
         from.c_str(), (unsigned long)up, heap_kb, rssi);
    return;
  }

  if (is_pres) {
    // online / offline transitions are informational only — useful in the
    // verbose log to spot a partner who keeps dropping out.
    const String from = topic.substring(pres_pref.length());
    if (from == mqtt_bus::device_id()) return;
    plog("rx presence %s = %s", from.c_str(), payload.c_str());
    return;
  }

  if (is_touch) {
    const String from = topic.substring(touch_pref.length());
    if (from == mqtt_bus::device_id()) return;
    JsonDocument doc;
    if (deserializeJson(doc, payload)) return;
    const uint32_t ts_in = doc["ts"] | 0u;
    s_partner_touch_ts = ts_in;
    s_partner_seen     = true;
    s_partner_displayed = compute_freshness(s_partner_touch_ts);
    // Partner touch = acknowledgement of whatever activity I'm currently
    // broadcasting. The mini self-icon fades to grey until I next change
    // my activity (which resets it to "unacknowledged" again).
    s_mini_acknowledged = true;
    // Partner touch also wakes our idle ladder — them reaching out is
    // also a signal we should be looking at the dial.
    s_last_touch_ms = millis();
    s_dirty = true;
    plog("rx touch %s ts=%lu", from.c_str(), (unsigned long)ts_in);
    return;
  }

  if (is_slots) {
    JsonDocument doc;
    if (deserializeJson(doc, payload)) return;
    if (!doc.is<JsonArray>()) return;
    if (apply_slots_array(doc.as<JsonArray>(), /*republish=*/false)) {
      plog("rx slots applied");
    } else {
      plog("rx slots REJECTED");
    }
    return;
  }

  if (is_act) {
    const String from = topic.substring(act_pref.length());
    if (from == mqtt_bus::device_id()) return;
    JsonDocument doc;
    if (deserializeJson(doc, payload)) return;
    if (!doc.is<JsonObject>()) return;
    const char* nm  = doc["name"] | (const char*)nullptr;
    const int   fg  = doc["fg"]   | -1;
    const char* sv  = doc["set"]  | (const char*)nullptr;
    if (!nm || !*nm || strlen(nm) >= sizeof(s_partner_activity.name)) return;
    if (fg < 0 || fg > 0xFFFF) return;
    const uint8_t set = parse_set_field(sv);
    const int idx = icon_find(set, nm);
    if (idx < 0) {
      plog("rx activity %s:%s unknown glyph", set_field_name(set), nm);
      return;
    }
    // Only treat as "new for the user's eyes" if the triple actually
    // differs (or this is the first time we've seen partner's activity at
    // all). On reconnect the broker replays the retained value unchanged —
    // we don't want to pulse for that.
    const bool is_change = !s_partner_act_seen
                        || s_partner_activity.set != set
                        || s_partner_activity.fg  != (uint16_t)fg
                        || strcmp(s_partner_activity.name, nm) != 0;
    s_partner_activity.set = set;
    strncpy(s_partner_activity.name, nm, sizeof(s_partner_activity.name) - 1);
    s_partner_activity.name[sizeof(s_partner_activity.name) - 1] = '\0';
    s_partner_activity.fg = (uint16_t)fg;
    s_partner_glyph_idx   = idx;
    s_partner_act_seen    = true;
    s_partner_seen        = true;
    if (is_change) {
      s_partner_pulse_active = true;
      // Wake the screen — the point of the pulse is to draw attention,
      // which only works if the screen is on the dial face (not the
      // screensaver or clock).
      s_last_touch_ms = millis();
    }
    s_dirty = true;
    plog("rx activity %s %s:%s%s", from.c_str(), set_field_name(set), nm,
         is_change ? " [pulse]" : "");
  }
}

void on_mqtt_connect() {
  mqtt_bus::subscribe(mqtt_bus::topic("touch/+").c_str());
  mqtt_bus::subscribe(mqtt_bus::topic("activity/+").c_str());
  mqtt_bus::subscribe(mqtt_bus::topic("heartbeat/+").c_str());
  mqtt_bus::subscribe(mqtt_bus::topic("presence/+").c_str());
  mqtt_bus::subscribe(mqtt_bus::topic("slots").c_str());
  plog("mqtt connected; subs sent");
  // Republish our retained per-device state so a fresh broker picks us up.
  // Slots are deliberately NOT republished — the broker's retained value
  // (from whoever wrote last across the pair) is the source of truth.
  if (s_my_touch_ts != 0) publish_touch(s_my_touch_ts);
  publish_my_activity();
}

// ---- Public web-UI API ----

String slots_json() { return build_slots_json(); }
bool   apply_slots_json(const String& body) {
  JsonDocument doc;
  if (deserializeJson(doc, body)) return false;
  if (!doc.is<JsonArray>()) return false;
  return apply_slots_array(doc.as<JsonArray>(), /*republish=*/true);
}

String activity_json() { return build_my_activity_json(); }
bool   apply_activity_json(const String& body) {
  JsonDocument doc;
  if (deserializeJson(doc, body)) return false;
  if (!doc.is<JsonObject>()) return false;
  const char* nm = doc["name"] | (const char*)nullptr;
  const int   fg = doc["fg"]   | -1;
  const char* sv = doc["set"]  | (const char*)nullptr;
  if (!nm || fg < 0 || fg > 0xFFFF) return false;
  return apply_my_activity(parse_set_field(sv), nm, (uint16_t)fg, /*republish=*/true);
}

String settings_json() { return build_settings_json(); }
bool   apply_settings_json(const String& body) {
  JsonDocument doc;
  if (deserializeJson(doc, body)) return false;
  if (!doc.is<JsonObject>()) return false;
  return apply_settings_object(doc.as<JsonObject>());
}

String heartbeat_json() { return build_heartbeat_json(); }

void log(const char* msg) {
  if (!msg) return;
  char* dst = s_log_lines[s_log_head];
  strncpy(dst, msg, LOG_LINE_LEN - 1);
  dst[LOG_LINE_LEN - 1] = '\0';
  s_log_ms[s_log_head] = millis();
  s_log_head = (s_log_head + 1) % LOG_RING_SIZE;
  if (s_log_count < LOG_RING_SIZE) s_log_count++;
  if (s_verbose_mode) s_dirty = true;
}

}  // namespace presence
