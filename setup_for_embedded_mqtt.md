# EmPasse Embedded MQTT — Handoff Specification

Audience: the next agent (or teammate) implementing the ESP32 side of EmPasse. Read this top to bottom before touching `firmware/`. It describes the intended structure, the broker contract, payload schemas, and the migration path from the current prototypes.

---

## ⚠️ STATUS UPDATE (2026-12-12) — BACKEND MQTT PLAN SCRAPPED

**The backend/MQTT link is a failed feature. Do not build firmware against it right now.**

- All ESP-to-backend connectivity paths were attempted/considered (direct LAN, laptop Tailscale gateway with `socat`, laptop hotspot + NAT forwarding, Tailscale Funnel) and abandoned for this demo. The gateway-laptop hotspot path in particular failed in practice (NetworkManager/dnsmasq `CAP_CHOWN` failure, clients could not reliably join/get DHCP).
- **Pivot:** sacrifice one ESP32 to act as the standalone hub/controller for the whole demo ("one ESP does everything") — local RF reception, traffic phase control, and serving the local web/console UI. No homeserver, Mosquitto, FastAPI, Caddy, or CoreDNS in the demo path.
- Everything below this banner is retained **only as an archived reference** in case the backend link is revived later. Its topics/payloads are no longer the active contract.
- The backend service itself still works standalone (verified from a laptop: `mqtt_connected: true`, event publish/persist verified) — only the ESP-to-backend network path is scrapped.

---

## 0. TL;DR

- **ACTIVE PLAN:** standalone single-ESP hub, local RF + local HTTP console. No backend MQTT. See status banner above.
- `firmware/` is currently stubs. The working prototypes live in `Files/Firmware/OBU_TOKENMAX.cpp` and `Files/Firmware/OMG_DUDE_RSU.cpp`. They use **nRF24 RF + Serial/HTTP**, not MQTT.
- ~~The backend already speaks MQTT. Your job is to give the ESP32s a real MQTT client and map the prototype state into the backend's topic/payload contract.~~ **Superseded by the pivot above.**
- **ESP32s do not run Tailscale.** (Archived note: they would have connected to Mosquitto on port `1883` over a network path reaching the homeserver.)
- Do **not** use Tailscale Funnel for MQTT. Funnel is HTTP/HTTPS-only and public.
- Put shared code in `firmware/lib/`, not duplicated in each `main.cpp`.
- Use numeric `junction_id` / `vehicle_id` in payloads if the MQTT contract is ever revived. The backend parses them as integers.

---

## 1. System Architecture

```
Ambulance ESP32 (OBU)
    |  nRF24L01+ beacon, 32-byte packet, AES-128-ECB, rolling nonce
    v
Junction ESP32 (RSU)  -- MQTT/TCP :1883 -->  Mosquitto  -->  FastAPI
    ^                                                          |
    |                                                          +--> SQLite (events, audit_log)
    |                                                          +--> WebSocket /ws -> map UI
    |                                                          +--> ntfy.sh -> officer phones
    |                                                          |
    +---------------- command topic <--- POST /v1/commands/<id>-+
```

Responsibilities:

| Component | Responsibility |
| --- | --- |
| OBU (ambulance) | Broadcasts encrypted RF beacons with its current status fields. Optionally publishes `vehicles/<id>/position` if it has network access. |
| RSU (junction) | Receives/decrypts RF, drives the traffic phase, publishes junction state/status and vehicle positions, subscribes to its command topic. |
| Mosquitto | Broker. Auth + ACL. Ports `1883` (MQTT) and `9001` (MQTT/WebSocket). |
| FastAPI | Persists events, fans out over `/ws`, sends ntfy, issues commands. |
| Caddy + CoreDNS | Web/API access only (`empasse.home.arpa`). Irrelevant to MQTT. |

---

## 2. Repository Layout and Where Things Go

```
EmPasse/
├── backend/
│   ├── fastapi/                 FastAPI app (do not put firmware here)
│   │   └── app/mqtt.py          broker bridge + topic subscriptions
│   └── docker/                  Compose, Mosquitto config, .env, README
├── firmware/                    <-- embedded work goes here
│   ├── platformio.ini           define [env:obu] and [env:rsu]
│   ├── lib/
│   │   └── empasse_mqtt/        shared MQTT wrapper (create this)
│   │       ├── empasse_mqtt.h
│   │       └── empasse_mqtt.cpp
│   ├── src/
│   │   ├── OBU/main.cpp         ambulance firmware entry
│   │   └── RSU/main.cpp         junction firmware entry
│   ├── include/                 shared headers
│   └── test/                    host/unit tests (optional)
├── Files/Firmware/              prototype sources (reference only, do not build)
├── docs/                        long-form docs
├── frontend/                    map UI
├── sim/                         simulator (optional)
└── setup_for_embedded_mqtt.md   this file
```

Rules:

- Never add secrets to tracked files. Wi-Fi/MQTT credentials are provisioned at runtime and stored in NVS.
- Keep one MQTT implementation in `lib/empasse_mqtt`; both `OBU` and `RSU` depend on it.
- The `Files/Firmware/*.cpp` prototypes must not be included in a PlatformIO build (they have two `setup()` definitions per file, hardcoded creds, and no MQTT).

---

## 3. Current State / What Must Be Migrated

`firmware/src/{main,OBU/main,RSU/main}.cpp` are placeholder stubs (`int main(void)`). `firmware/platformio.ini` is empty of envs.

The prototypes implement:

- **OBU**: Wi-Fi STA + HTTP client + web config portal + nRF24 beacon of AES-encrypted 32-byte packets. Fields are chunked (10 bytes x 5) with `field_id` 1..9.
- **RSU**: Wi-Fi STA + web console + nRF24 receive/decrypt + traffic phase state machine (`NORMAL_RED`, `NORMAL_YELLOW`, `NORMAL_GREEN`, `PREEMPT_YELLOW_CLEAR`, `PREEMPT_GREEN`, `STUCK_HOLD_RED`, `BACKEND_FORCED_GREEN`). It currently emits JSON on `Serial` (`buildStateJson`) and exposes HTTP `/api/state`, `/api/wifi/*`.
- **RF contract**: 32-byte `EncryptedPerimeterPacket { uint32_t rolling_nonce; uint8_t cipher_block[16]; uint8_t field_id; uint8_t chunk_idx; char text_chunk[10]; }`, AES-128-ECB with shared municipal key, salt `CA FE BA BE`, magic `GCOR1`. Nonce must increase.

Migration mapping:

| Prototype behavior | New behavior |
| --- | --- |
| `Serial.println(buildStateJson())` | `mqtt.publishState(doc)` |
| HTTP post to RSU host / backend | removed; all telemetry over MQTT |
| `emitTelemetryJson()` on change | same, but publish state JSON over MQTT |
| Manual phase switches / web console | still useful for bench testing; production control is MQTT commands |
| Wi-Fi creds hardcoded in source | NVS + config portal / serial CLI |
| No LWT | retained LWT on `junctions/<id>/status` |

Keep the RF layer as-is initially. MQTT is the uplink; RF is the local sensor link.

---

## 4. How the ESP32 Reaches the Broker

The ESP32 must open a plain TCP connection to `mqtt://<host>:1883`. Pick exactly one topology per deployment and provision `<host>` accordingly.

### Option A — ESP32 on the homeserver LAN (default, simplest)

```c
mqtt_host = "<homeserver-lan-ip>";   // e.g. 192.168.1.10
mqtt_port = 1883;
```

Requirements: the ESP32 is on the same subnet, or a routed subnet, as the homeserver. No TLS, no public exposure. This is the recommended hackathon setup.

### Option B — ESP32 remote from the homeserver (gateway laptop)

Use a Linux laptop (or Raspberry Pi) next to the ESP32s as a Tailscale gateway:

```bash
# on the gateway
sudo tailscale up
tailscale ip -4                                  # e.g. 100.x.y.z
socat TCP-LISTEN:1883,fork,reuseaddr TCP:<homeserver-tailscale-ip>:1883

# optional: make the gateway a Wi-Fi hotspot for the ESP32s
nmcli device wifi hotspot ifname wlan0 ssid EmPasse password '<long-password>'
```

```c
mqtt_host = "<gateway-lan-ip>";   // hotspot IP, e.g. 10.42.0.1
mqtt_port = 1883;
```

Traffic path: `ESP32 -> gateway LAN -> Tailscale/WireGuard -> homeserver:1883`. The gateway must stay powered and online.

### Option C — Public exposure (avoid)

- **Tailscale Funnel cannot carry MQTT.** Funnel only publishes HTTP/HTTPS on ports 80/443/10000. `mqtt://name.ts.net:1883` is not possible.
- MQTT-over-WebSocket on `wss://:443` via Funnel is technically possible with `esp-mqtt`, but it is fragile and exposes the broker publicly.
- If public access is ever required, use a real TLS listener on `8883`, a firewall, strong credentials, and rate limiting. Do not expose `1883` or use Funnel.

**Decision for v1: Option A; Option B for off-site demos. Do not implement Option C.**

---

## 5. Broker Connection Parameters

| Setting | Value |
| --- | --- |
| Host | provisioned (LAN IP or gateway IP) |
| Port | `1883` |
| Transport | plain TCP (no TLS on LAN/tailnet) |
| MQTT version | 3.1.1 |
| Username (nodes) | `node` |
| Password | from `backend/docker/.env` → `MQTT_NODE_PASSWORD` |
| Topic prefix | `foBSPq1BcVpgvFhcED08` |
| Keepalive | 30 s |
| Clean session | false (persist subscriptions); true is acceptable for v1 if you re-subscribe on connect |
| QoS (publish) | 1 for state/events, 0 acceptable for high-rate position |
| Retain | true for `status` and `backend/status`; false for state/events/position |

Credentials are provisioned on the homeserver:

```bash
grep MQTT_ /home/aryan/Empasse_Backend/docker/.env
```

ACLs (from `backend/docker/mosquitto/config/acl`): the `node` user may **write** `events`, `junctions/+/status`, `junctions/+/state`, `vehicles/+/position`, and **read** `junctions/+/command`. A node cannot read other topics.

Do not hardcode the password in source. Store it in NVS under `mqtt_pass` during provisioning.

---

## 6. Topic Contract

All topics are prefixed with `foBSPq1BcVpgvFhcED08`.

| Topic | Direction | QoS | Retain | Purpose |
| --- | --- | --- | --- | --- |
| `<prefix>/junctions/<id>/state` | node → backend | 1 | no | Full junction state snapshot |
| `<prefix>/junctions/<id>/status` | node → backend | 1 | yes | Online/offline + LWT |
| `<prefix>/junctions/<id>/command` | backend → node | 1 | no | Operator command |
| `<prefix>/vehicles/<id>/position` | node → backend | 0/1 | no | Vehicle position update |
| `<prefix>/events` | node → backend | 1 | no | Discrete events (approach, SOS, stuck) |
| `<prefix>/backend/status` | backend | 1 | yes | Backend online/offline (already implemented) |
| `<prefix>/health` | healthcheck | 1 | no | Mosquitto healthcheck |

Topic `<id>` rules:

- `junctions/<id>` must use the same numeric `junction_id` as the backend database row.
- `vehicles/<id>` must use the numeric `vehicle_id`.
- Put human identifiers (`rsu_id`, `plate`) **inside the payload**, not in the topic.
- If the team insists on string IDs, the backend must first resolve them to numeric DB IDs; see §10.

Client IDs (must be unique across all devices):

```
empasse-rsu-<junction_id>-<last4-of-MAC>
empasse-obu-<vehicle_id>-<last4-of-MAC>
```

Last-will (RSU):

- topic: `<prefix>/junctions/<id>/status`
- payload: `{"status":"offline","reason":"lwt","ts":<epoch>}`
- QoS 1, retain true

On successful connect, publish retained `{"status":"online","ip":"<ip>","ts":<epoch>}`.

---

## 7. Payload Schemas

All payloads are UTF-8 JSON objects. Include `schema_version: 1` and `ts` (Unix epoch seconds) in every message. Keep payloads under ~900 bytes so a single MQTT publish fits typical buffers.

### 7.1 Junction state — `<prefix>/junctions/<id>/state`

```json
{
  "schema_version": 1,
  "event_type": "junction_state",
  "junction_id": 1,
  "rsu_id": "RSU-HAL-01",
  "phase": "PREEMPT_GREEN",
  "inside_perimeter": true,
  "rpd_high": true,
  "is_stuck": false,
  "ambulance_id": "KA-01-ALS-01",
  "location": "HAL Old Airport Rd",
  "destination": "Manipal Hospital",
  "origin_coords": "12.9562,77.7011",
  "dest_coords": "12.9582,77.6485",
  "scale": "Level 4",
  "criticality": "Critical",
  "status": "IN_TRANSIT",
  "sos": "STANDBY",
  "nonce": 12345,
  "seq": 42,
  "ts": 1797000000
}
```

- Publish on phase/perimeter/ambulance-field change and at least every 15–30 s as a heartbeat.
- `junction_id` is an integer. `rsu_id` is free-form.
- This is the primary state feed for dashboards.

### 7.2 Junction status — `<prefix>/junctions/<id>/status`

```json
{
  "schema_version": 1,
  "event_type": "junction_status",
  "junction_id": 1,
  "status": "online",
  "ip": "192.168.1.50",
  "rssi": -58,
  "uptime_s": 3600,
  "ts": 1797000000
}
```

Retained. Also used for LWT (`status: offline`).

### 7.3 Vehicle position — `<prefix>/vehicles/<id>/position`

```json
{
  "schema_version": 1,
  "event_type": "vehicle_position",
  "vehicle_id": 1,
  "plate": "KA-01-ALS-01",
  "junction_id": 1,
  "lat": 12.9562,
  "lon": 77.7011,
  "speed_mps": 8.5,
  "heading_deg": 270,
  "ts": 1797000000
}
```

- `vehicle_id` integer. If the OBU has no network, the RSU publishes this on its behalf using the latest decrypted RF fields. That is acceptable for v1.
- Rate limit to ~1–5 Hz.

### 7.4 Events — `<prefix>/events`

```json
{
  "schema_version": 1,
  "event_type": "emv_approaching",
  "junction_id": 1,
  "vehicle_id": 1,
  "eta": 35,
  "notify": true,
  "title": "Ambulance approaching J1",
  "message": "KA-01-ALS-01 is 35 seconds away",
  "priority": "high",
  "tags": ["ambulance", "urgent"],
  "ts": 1797000000
}
```

Event types to emit: `emv_approaching`, `emv_passed`, `preempt_started`, `preempt_ended`, `stuck_alert`, `sos`, `command_ack`, `node_boot`.

- `notify: true` makes the backend send an ntfy push and write an `audit_log` row.
- `event_type` is also used as the DB `event_type`; keep it stable.
- `priority` maps to ntfy priority (`min`, `low`, `default`, `high`, `urgent`).
- `tags` must be a JSON array of strings.

### 7.5 Command — `<prefix>/junctions/<id>/command`

Published by the backend when `POST /v1/commands/<id>` is called:

```json
{
  "action": "pre_clear",
  "vehicle_id": 1,
  "reason": "KA-01-ALS-01 ETA 30s"
}
```

The RSU must handle:

| `action` | Behavior |
| --- | --- |
| `normal` | Release any preemption/override; resume the normal signal cycle. |
| `pre_clear` | Enter `PREEMPT_YELLOW_CLEAR`, then `PREEMPT_GREEN` for the approaching vehicle. |
| `emergency_green` | Force `BACKEND_FORCED_GREEN` / `PREEMPT_GREEN`. |
| `hold` | Enter `STUCK_HOLD_RED` until released by `normal`. |

After applying, publish a junction state update and an `events` message with `event_type: "command_ack"` echoing the action. Ignore unknown actions and log them.

### 7.6 Backend status — `<prefix>/backend/status`

Already implemented by FastAPI:

```json
{"status": "online", "ts": 1797000000}
```

Nodes may subscribe if they want to show backend reachability, but `node` ACL does not permit reading it by default. Do not rely on it in firmware.

---

## 8. Message Flows

### 8.1 Approach / preemption

```
OBU --RF beacon--> RSU
RSU decrypts, updates ambLocation/ambDestination/... and phase
RSU --> junctions/<id>/state   (phase, fields)
RSU --> junctions/<id>/status  (retained online)
RSU --> events                 (emv_approaching, notify:true)
FastAPI --> SQLite + /ws + ntfy
```

### 8.2 Operator command

```
UI/curl --> POST /v1/commands/<id> {"action":"pre_clear","vehicle_id":1}
FastAPI --> junctions/<id>/command
RSU applies phase
RSU --> junctions/<id>/state + events(command_ack)
FastAPI persists + broadcasts
```

---

## 9. Firmware Implementation Spec

### 9.1 PlatformIO environments

Populate `firmware/platformio.ini`:

```ini
[env]
platform = espressif32
board = esp32dev
framework = arduino
monitor_speed = 115200
lib_deps =
  bblanchon/ArduinoJson@^7.0.0
  256dpi/MQTT@^2.5.0
  nrf24/RF24@^1.5.0

[env:rsu]
build_flags = -DEMPASSE_ROLE_RSU

[env:obu]
build_flags = -DEMPASSE_ROLE_OBU
# add Adafruit SSD1306/GFX here if the OBU keeps its display
```

Do **not** use PubSubClient if you need QoS 1 publish — it only publishes at QoS 0. `256dpi/MQTT` (the `MQTTClient` class) supports QoS 1 publish, retained messages, LWT, and payloads above 256 bytes.

### 9.2 Shared library: `firmware/lib/empasse_mqtt`

Suggested header:

```cpp
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>
#include <MQTT.h>
#include <functional>

struct EmpasseMqttConfig {
  const char* host;
  uint16_t port;
  const char* user;
  const char* pass;
  const char* prefix;
  const char* clientId;
  const char* junctionId;
  uint32_t keepAliveSec;
};

class EmpasseMqtt {
 public:
  using CommandHandler = std::function<void(JsonDocument&)>;

  bool begin(const EmpasseMqttConfig& cfg);
  void loop();
  bool connected() const;

  bool publishState(JsonDocument& doc);
  bool publishStatus(JsonDocument& doc, bool retained);
  bool publishEvent(JsonDocument& doc);
  bool publishPosition(uint32_t vehicleId, JsonDocument& doc);

  void onCommand(CommandHandler handler);

 private:
  bool ensureConnected();
  String topic(const char* suffix) const;
  MQTTClient client_;
  WiFiClient net_;
  EmpasseMqttConfig cfg_{};
  CommandHandler commandHandler_;
  uint32_t lastReconnectMs_ = 0;
  uint32_t backoffMs_ = 1000;
};
```

Behavior:

- `begin()` stores config and calls `client_.begin(net_)`; sets `onMessage`; sets LWT.
- `loop()` calls `client_.loop()`, reconnects with exponential backoff (1 s → 2 s → 4 s, cap 30 s), and re-subscribes to the command topic on every connect.
- Publish helpers set `schema_version`, `ts` if missing, then `publish(topic, payload, retained, qos)`.
- On connect: publish retained `status: online`; log the assigned IP.
- Keep the loop non-blocking. No `delay()` longer than a few ms in the main loop.

### 9.3 NVS configuration keys

Namespace `empasse`:

| Key | Type | Meaning |
| --- | --- | --- |
| `wifi_ssid` | string | Wi-Fi SSID |
| `wifi_pass` | string | Wi-Fi password |
| `mqtt_host` | string | Broker/gateway IP |
| `mqtt_port` | ushort | default 1883 |
| `mqtt_user` | string | `node` |
| `mqtt_pass` | string | node password |
| `prefix` | string | `foBSPq1BcVpgvFhcED08` |
| `junction_id` | uint | numeric DB junction id (RSU) |
| `vehicle_id` | uint | numeric DB vehicle id (OBU) |
| `heartbeat_ms` | uint | default 15000 |

Provision via the existing serial CLI pattern (`set ssid ...`, `set pass ...`, `save`) plus new MQTT keys, or a first-boot config portal. Never compile credentials into the binary.

### 9.4 RSU integration

- Keep the RF receive + decrypt + phase machine.
- Replace `emitTelemetryJson()` with `publishState()` on fingerprint change, plus a heartbeat timer.
- Publish `status` online after connect; rely on LWT for offline.
- Publish `events` on: first valid packet after idle (`emv_approaching`), perimeter exit (`emv_passed`), phase transitions (`preempt_started` / `preempt_ended`), stuck (`stuck_alert` with `notify:true`), SOS (`sos` with `priority: urgent`).
- Publish `vehicles/<vehicle_id>/position` from decrypted coordinates when the OBU has no uplink.
- Subscribe `junctions/<junction_id>/command` and map actions to the phase machine (§7.5).
- Publish `command_ack` events.

### 9.5 OBU integration

- Keep the RF beacon as the local sensor payload.
- If the OBU has Wi-Fi and MQTT provisioning, publish its own `vehicles/<vehicle_id>/position` and heartbeat `status`.
- If it does not, leave uplink to the RSU; do not block beaconing on network availability.
- Never let MQTT reconnect logic stall `broadcastRfBeacon()`.

### 9.6 Reconnect and failure behavior

- Wi-Fi down: keep beaconing (OBU) / keep the RF phase machine running (RSU); retry Wi-Fi every 10 s.
- Broker down: buffer the latest state in RAM; publish it when reconnected. Do not buffer an unbounded event log on flash.
- Use a monotonic `seq` counter and `ts`; the backend does not deduplicate v1, so avoid publishing the same event repeatedly.
- Publish status `offline` explicitly on graceful shutdown if possible; LWT covers crashes.

---

## 10. Backend Changes Required

Strictly optional if the firmware follows the numeric-ID contract. Otherwise:

1. `backend/fastapi/app/mqtt.py`
   - `_as_int()` returns `None` for non-numeric `junction_id`/`vehicle_id`. If firmware uses strings, resolve them to DB IDs before `record_event()`.
   - Optionally update `junctions.current_state` on state messages and `vehicles.current_junction_id` / `eta` on position messages.
2. `backend/fastapi/app/routes.py`
   - Commands are already published to `junctions/<junction_id>/command`; the topic id is whatever string the caller passes. Keep firmware `junction_id` and API path id consistent.
3. Add `schema_version` handling if you want forward compatibility.

Do **not** change the topic prefix or ACLs without updating `backend/docker/mosquitto/config/acl`, the README, and this file.

---

## 11. Testing and Acceptance

Bench setup:

```bash
# watch everything (viewer is read-only)
mosquitto_sub -h <broker> -p 1883 -u viewer -P '<MQTT_VIEWER_PASSWORD>' \
  -t 'foBSPq1BcVpgvFhcED08/#' -v

# simulate a node event
mosquitto_pub -h <broker> -p 1883 -u node -P '<MQTT_NODE_PASSWORD>' -q 1 \
  -t 'foBSPq1BcVpgvFhcED08/events' \
  -m '{"schema_version":1,"event_type":"emv_approaching","junction_id":1,"vehicle_id":1,"notify":false}'

# send a command and watch the node receive it
mosquitto_sub -h <broker> -p 1883 -u node -P '<MQTT_NODE_PASSWORD>' \
  -t 'foBSPq1BcVpgvFhcED08/junctions/1/command' -v
curl -X POST http://<homeserver>:8000/v1/commands/1 \
  -H 'Content-Type: application/json' \
  -d '{"action":"pre_clear","vehicle_id":1,"reason":"bench test"}'
```

Acceptance checklist:

- [ ] RSU connects with `node` creds and publishes retained `status: online`.
- [ ] Killing the RSU produces a retained `status: offline` LWT.
- [ ] `GET /v1/events` shows the node's `junction_state` / `events` after publish.
- [ ] WebSocket `/ws` receives `{"type":"mqtt_event",...}`.
- [ ] `POST /v1/commands/1` reaches the RSU and changes its phase.
- [ ] `notify:true` produces an ntfy notification and an `audit_log` row.
- [ ] No secrets are present in the firmware binary or git.
- [ ] Reconnect after Wi-Fi/broker loss without reboot.

---

## 12. Security Notes

- MQTT traffic is plaintext on `1883`. That is acceptable only on a trusted LAN or inside Tailscale. Never port-forward `1883`.
- Do not use Funnel for MQTT (HTTP-only, public).
- Per-role users: `node` (write telemetry, read own commands), `viewer` (read-only), `dispatcher` (backend/operators). Keep ACLs tight.
- Rotate passwords with `mosquitto_passwd`, update `.env`, and re-provision nodes.
- The RF layer uses a shared AES-128 key and a rolling nonce. Treat the key as a shared secret; do not publish it in the repo.
- **The existing prototype files contain hardcoded Wi-Fi credentials and the AES key** (`Files/Firmware/OBU_TOKENMAX.cpp`, `Files/Firmware/OMG_DUDE_RSU.cpp`). They are in git history. Rotate that Wi-Fi password and move credentials out of source in the new firmware.
- The MQTT topic prefix doubles as the ntfy topic; anyone who knows it can read notifications. Do not send personal data through ntfy.

---

## 13. Open Decisions for the Next Agent

1. **Position publisher**: RSU-only (recommended for v1) vs OBU-direct when online.
2. **ID strategy**: numeric DB IDs (recommended) vs string IDs plus backend resolution.
3. **Command acknowledgement**: `command_ack` event (recommended) vs a dedicated ack topic.
4. **Schema versioning**: keep `schema_version` and bump only on breaking changes.
5. **Config UX**: serial CLI (reuse prototype) vs first-boot captive portal.

---

## 14. Quick Reference

- Broker: `<broker>:1883`, user `node`, prefix `foBSPq1BcVpgvFhcED08`.
- Backend: `http://<homeserver>:8000`, docs `/docs`, WS `/ws`.
- Commands: `POST /v1/commands/<junction_id>` with `{"action":"normal|pre_clear|emergency_green|hold"}`.
- Events: `GET /v1/events`, audit: `GET /v1/audit-log`, status: `GET /v1/mqtt/status`.
- Android/desktop: subscribe ntfy topic `foBSPq1BcVpgvFhcED08`.
- Deploy docs: `backend/docker/README.md`.
