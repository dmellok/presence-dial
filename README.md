# presence-dial

Two paired ESP32-S3 round-display dials for ambient presence between two
people. Each dial shows the other person's "rating" of the moment plus
their current activity icon; mutual high-points trigger a synced
celebration. A hidden web page lets either side send a short message that
takes over the partner's screen until dismissed.

Not a productivity tool. The whole point is to leave one on your desk and
the other on theirs, glance over occasionally, and have a small dedicated
surface for the relationship that doesn't live inside the phone.

---

## Hardware

- **Makerfabs MaTouch ESP32-S3 Round SPI TFT 1.28"** (one per person)
  - ESP32-S3, 8 MB OPI PSRAM, 16 MB flash (`qio_opi`)
  - 240×240 round IPS GC9A01 panel over SPI at 80 MHz
  - CST816S capacitive touch over I²C
  - Native USB-CDC

Pin map lives in [src/config/pins.h](src/config/pins.h). Don't change it
unless your board has different wiring.

You also need an MQTT broker with TLS. Any cloud broker works (HiveMQ
Cloud, EMQX Cloud, your own); cert defaults to ISRG Root X1
([src/net/ca_cert.h](src/net/ca_cert.h)) which covers Let's Encrypt brokers.

---

## UX

Each dial shows:

- **Outer arc** — partner's value (their rating of right now)
- **Inner arc** — mine
- **Centre icon** — partner's current activity (book, coffee, moon, …)
- **Mini icon below** — my own activity, fades to grey once partner has
  rated since I last changed it
- **Status dot** — wifi + MQTT health (red / orange / green)

The bars *do not* decay over time. They sit where you put them until you
change them, or until partner publishes a new activity (which resets your
bar to 0 so you re-rate against the new context).

### Gestures

| Gesture                        | Effect                                           |
| ------------------------------ | ------------------------------------------------ |
| **Vertical drag**              | Set my value, ~2 px per percent                  |
| **Long-press** (≥ 700 ms)      | Open the 9-wedge radial activity picker          |
| **Double-tap**                 | Send a poke / wave (ring flash on both dials)    |
| **5× tap** (within 1.2 s)      | Toggle verbose diagnostic view                   |

Mutual high (both bars ≥ threshold simultaneously) fires a synced
celebration in partner's activity colour. Hysteresis prevents repeat
fires — either side must dip below `threshold - 5` to re-arm.

### Hidden message page

Open `http://you.local/msg` in any browser on the same network. Short
text (≤ 24 chars) + effect (pulse / sparkle / ripple) → appears
full-screen on partner's dial, persists until they tap to dismiss. The
sender's local echo auto-fades after 6 s.

---

## Setup

### One-time prereqs

```bash
# Python venv for the bake scripts
python3 -m venv tools/.venv
tools/.venv/bin/pip install Pillow fonttools requests

# Bake Phosphor icons (macOS only — uses qlmanage to rasterise SVG → PNG)
git clone --depth 1 https://github.com/phosphor-icons/core.git tools/.cache/phosphor
tools/.venv/bin/python tools/bake_phosphor.py

# Bake Noto Emoji
tools/.venv/bin/python tools/bake_glyphs.py
```

Both scripts write to [src/data/](src/data/) (gitignored, ~2 MB
combined). On Linux you'll need to swap `qlmanage` for `cairosvg` or
`rsvg-convert` in `bake_phosphor.py`.

### Provisioning a device

Two paths — pick whichever fits.

**Captive portal** (no code changes):
1. First boot with empty NVS → device brings up a `Sync-Setup-<DID>` AP.
2. Join the AP, browse to `http://192.168.4.1`, enter wifi creds + MQTT
   creds + pair ID + device ID.
3. Device reboots into the main firmware.

**`secrets.h` pre-seed** (skip the portal for dev convenience):
```bash
cp src/config/secrets.example.h src/config/secrets.h
# Edit secrets.h — fill in WIFI_*, MQTT_*, PAIR_ID, DEVICE_ID
```

`secrets.h` is gitignored. **Both devices in a pair must share the same
`PAIR_ID`**; the `DEVICE_ID` differs per device (e.g. `you` and
`partner`).

### Flashing

```bash
# First flash — USB only (writes partition table + OTA listener)
pio run -e dial -t upload --upload-port /dev/cu.usbmodem<…>

# Subsequent flashes — OTA via mDNS
pio run -e ota -t upload --upload-port you.local
pio run -e ota -t upload --upload-port partner.local
```

### Factory reset

Hold the **Flash** button (GPIO0) for 3 s → wipes NVS and reboots into
the captive portal.

---

## Web UI

Each device serves a single-page admin UI on port 80:

- Live SVG mirror of the on-device dial (via Server-Sent Events)
- My-activity card (edit + publish)
- Slot palette editor (9 entries; shared across pair)
- Settings: gradient endpoints, mutual-high threshold, brightness
- System diagnostics (uptime, heap, RSSI, MQTT state)
- Live screenshot capture
- OTA firmware upload (multipart, mirrors the device-side progress UI)

Hidden at `/msg` — the short-message sender.

`http://<DEVICE_ID>.local/` from any phone on the same network.

---

## Architecture

| Module                              | Role                                          |
| ----------------------------------- | --------------------------------------------- |
| [src/apps/presence/](src/apps/presence/) | Value state, gesture FSM, render, MQTT routing |
| [src/platform/](src/platform/)      | Display (PSRAM canvas + GC9A01) + touch (CST816S) |
| [src/net/wifi_mgr.cpp](src/net/wifi_mgr.cpp) | Wifi STA + watchdog + diagnostics       |
| [src/net/mqtt_bus.cpp](src/net/mqtt_bus.cpp) | TLS MQTT on a pinned FreeRTOS task      |
| [src/net/ntp.cpp](src/net/ntp.cpp)  | Time sync (only used for logging now)         |
| [src/net/ota.cpp](src/net/ota.cpp)  | ArduinoOTA + on-device progress UI            |
| [src/net/web.cpp](src/net/web.cpp)  | AsyncWebServer + the single-page UI HTML      |
| [src/provisioning/portal.cpp](src/provisioning/portal.cpp) | First-boot captive portal       |
| [src/store/prefs.cpp](src/store/prefs.cpp) | NVS-backed config (creds + my_value + my_activity + slots + settings) |

### MQTT topics

All topics are scoped under `pair/<PID>/`. TLS to port 8883 via
PubSubClient over WiFiClientSecure.

| Topic                    | Direction | Retain | Payload                            |
| ------------------------ | --------- | ------ | ---------------------------------- |
| `presence/<DID>`         | LWT + pub | yes    | `online` / `offline`               |
| `value/<DID>`            | pub on drag commit | yes | `{"value":0..100}`            |
| `activity/<DID>`         | pub on picker commit | yes | `{"set","name","fg"}`        |
| `heartbeat/<DID>`        | every 60 s | yes  | full diag snapshot                 |
| `poke/<DID>`             | pub on double-tap | **no** | `{"fg":<rgb565>}`            |
| `msg/<DID>`              | pub from /msg | **no** | `{"text","effect","fg"}`       |
| `slots`                  | pub on edit, shared | yes | `[{set,name,fg}, …]` (9)      |
| `colors`                 | pub on edit, shared | yes | `{"low","high"}`              |
| `mutual`                 | pub on edit, shared | yes | `{"threshold":0..100}`         |

Per-device topics (`<DID>` suffix) belong to that device. Shared topics
(no suffix) use last-writer-wins — broker's retained value is the source
of truth, so a fresh-NVS device adopts the pair's state.

### NVS schema

Single namespace `dial`. Keys: `wifi_ssid`, `wifi_pass`, `mqtt_host`,
`mqtt_port`, `mqtt_user`, `mqtt_pass`, `pair_id`, `device_id`,
`provisioned`, `my_value`, `my_activity`, `slots`, `settings`.

---

## Build

```bash
pio run -e dial          # build
pio run -e dial -t upload --upload-port <usb-port>   # first flash
pio run -e ota  -t upload --upload-port <DID>.local  # OTA
```

Firmware lands at ~3.6 MB of the 4 MB OTA slot (~85% full) with both
baked icon sets embedded.

---

## Credits

This project is a derivative rewrite of an earlier "sync-dial" build
(eagerness matching via shared slots and retained values). The platform
layer — display, touch, wifi, MQTT, OTA, captive portal, bake pipelines
— is preserved verbatim; the app layer is new (per-person values,
activity reset on context change, poke + message channels). Both were
built in collaboration with Claude Code.
