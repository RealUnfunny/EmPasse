# EmPasse Docker Deployment

This directory is the complete deployment unit for the EmPasse backend: FastAPI, Mosquitto, SQLite persistence, and ntfy alerts. It is designed to be copied to the homeserver and started with one command.

## Layout

```
backend/
├── .dockerignore            keeps .env and the local DB out of the image
├── fastapi/                 application source and local-run assets
│   ├── app/
│   │   ├── config.py        environment configuration
│   │   ├── models.py        SQLite schema and helpers
│   │   ├── mqtt.py          Mosquitto bridge
│   │   ├── ntfy.py          ntfy notifier
│   │   ├── routes.py        REST API
│   │   ├── schemas.py       Pydantic models
│   │   └── ws.py            WebSocket fan-out
│   ├── data/                local SQLite directory
│   ├── main.py              FastAPI entrypoint
│   ├── requirements.txt
│   ├── .env                 local-run values
│   └── .env.example
└── docker/                  everything Docker-related
    ├── docker-compose.yml
    ├── Dockerfile
    ├── Dockerfile.dockerignore
    ├── .env                 compose values
    ├── .env.example
    ├── README.md
    └── mosquitto/
        └── config/
            ├── acl
            ├── mosquitto.conf
            └── passwd
```

The compose build context is `backend/`, so sync the whole `backend/` directory, not only `docker/`.

## What Runs

| Service | Container | Ports | Persistence |
| --- | --- | --- | --- |
| FastAPI | `empasse-backend` | `8000` HTTP and WebSocket | `empasse_data` volume at `/app/data` |
| Mosquitto | `empasse-mosquitto` | `1883` MQTT, `9001` MQTT-over-WebSocket | `empasse_mosquitto_data` volume at `/mosquitto/data` |

Both services restart automatically and have healthchecks. The backend waits for Mosquitto to become healthy before starting.

Docker uses the named volume `empasse_data`, so the container starts with a fresh SQLite database. The file at `fastapi/data/empasse.db` is only used when running the app directly, without Docker.

## Deploy

From your development machine:

```bash
rsync -avz /home/aryan/aryans_stuf/projects/EmPasse/backend/ \
  aryan@<homeserver>:/home/aryan/Empasse_Backend/
```

On the homeserver:

```bash
cd /home/aryan/Empasse_Backend/docker
docker compose up -d --build
docker compose ps
```

Do not run `docker compose` from `/home/aryan/Empasse_Backend/` itself. The compose file lives in `docker/`.

## Verify

```bash
curl http://127.0.0.1:8000/health
curl http://127.0.0.1:8000/v1/mqtt/status
```

Expected health response:

```json
{
  "status": "healthy",
  "mqtt_enabled": true,
  "mqtt_connected": true,
  "mqtt_topic_prefix": "foBSPq1BcVpgvFhcED08"
}
```

Open `http://<homeserver>:8000/docs` directly, or `http://empasse.home.arpa/docs` once CoreDNS and Caddy are configured.

## Reverse Proxy (Caddy + CoreDNS)

This setup uses a local domain such as `home.arpa`, resolved by CoreDNS on the homeserver and advertised to clients through Tailscale DNS. This guide uses `empasse.home.arpa`.

### CoreDNS

Add an `A` record to the same CoreDNS zone that serves your other services, for example `music.home.arpa`. Use the same kind of address those records already use, typically the homeserver's LAN IP. Tailscale subnet routing makes that LAN address reachable from other tailnet devices.

With the `hosts` plugin:

```text
hosts {
    192.168.1.10  empasse.home.arpa
    fallthrough
}
```

With a zone file:

```text
empasse.home.arpa. 300 IN A 192.168.1.10
```

Replace `192.168.1.10` with the homeserver's LAN IP (the same address your other `home.arpa` records use), then restart CoreDNS.

### Caddy

The compose file attaches the backend to the external `proxy` network. If Caddy runs as a container on that network, proxy to the container name:

```caddy
empasse.home.arpa {
    tls internal
    reverse_proxy empasse-backend:8000
}
```

If Caddy runs directly on the host, proxy to the published port:

```caddy
empasse.home.arpa {
    tls internal
    reverse_proxy 127.0.0.1:8000
}
```

Keep `tls internal` only if your existing Navidrome block uses Caddy's local CA; if `tls internal` is already a global option, omit it per site. Reload Caddy after editing:

```bash
sudo caddy reload --config /etc/caddy/Caddyfile
```

The `proxy` network must already exist (Navidrome uses it). If it does not:

```bash
docker network create proxy
```

WebSocket upgrades need no extra Caddy configuration; `reverse_proxy` handles `Upgrade` automatically.

If you use `caddy-docker-proxy` instead of a Caddyfile, add labels to the `backend` service:

```yaml
    labels:
      caddy: empasse.home.arpa
      caddy.reverse_proxy: "{{upstreams 8000}}"
```

The backend already joins the `proxy` network, so no extra network configuration is needed.


## Mosquitto Credentials

Three MQTT users are provisioned in `docker/mosquitto/config/passwd`:

| User | Purpose | Permissions |
| --- | --- | --- |
| `dispatcher` | FastAPI backend and operators | read/write all EmPasse topics |
| `node` | ESP32 ambulance and junction nodes | publish events, status, position; subscribe to own junction commands |
| `viewer` | dashboards | read-only |

The plaintext passwords are in `docker/.env` and `fastapi/.env`. Read them with:

```bash
grep MQTT_ /home/aryan/Empasse_Backend/docker/.env
```

The ESP32 nodes use `MQTT_NODE_PASSWORD`; dashboards use `MQTT_VIEWER_PASSWORD`.

To rotate a password:

```bash
cd /home/aryan/Empasse_Backend/docker
mosquitto_passwd -b mosquitto/config/passwd dispatcher '<new-password>'
chmod 644 mosquitto/config/passwd
```

Then update `MQTT_PASSWORD` in `.env` and restart:

```bash
docker compose up -d --force-recreate
```

## Topic Contract

All topics are prefixed with `foBSPq1BcVpgvFhcED08`.

| Topic | Direction | Publisher | Subscriber |
| --- | --- | --- | --- |
| `<prefix>/events` | node to backend | ESP32 nodes | FastAPI |
| `<prefix>/junctions/<id>/status` | node to backend | junction ESP32 | FastAPI |
| `<prefix>/junctions/<id>/state` | node to backend | junction ESP32 | FastAPI |
| `<prefix>/vehicles/<id>/position` | node to backend | ambulance ESP32 | FastAPI |
| `<prefix>/junctions/<id>/command` | backend to node | FastAPI / dispatcher | junction ESP32 |
| `<prefix>/backend/status` | backend | FastAPI | operators |
| `<prefix>/health` | backend | healthcheck | Mosquitto healthcheck |

Event payload example, published by a node:

```json
{
  "event_type": "emv_approaching",
  "junction_id": 1,
  "vehicle_id": 1,
  "eta": 35,
  "notify": true,
  "title": "Ambulance approaching J1",
  "message": "AMB123 is 35 seconds away",
  "priority": "high",
  "tags": ["ambulance", "urgent"]
}
```

When `notify` is true, the backend forwards the title and message to ntfy and records the delivery in `audit_log`.

Command payload example, sent by the backend:

```json
{
  "action": "pre_clear",
  "vehicle_id": 1,
  "reason": "AMB123 ETA 30s"
}
```

Supported actions are `normal`, `pre_clear`, `emergency_green`, and `hold`.

## Runtime Flow

```
Ambulance ESP32
      |
      | nRF24L01+ beacon (AES-128-CCM)
      v
Junction ESP32  ---- MQTT over Tailscale ---->  Mosquitto  ---->  FastAPI
      ^                                                             |
      |                                                             +--> SQLite events and audit_log
      |                                                             +--> WebSocket /ws to the map UI
      |                                                             +--> ntfy.sh to officer phones
      |                                                             |
      +---------------- command topic <---- /v1/commands/<id> <------+
```

The ESP32s connect directly to Mosquitto on port `1883`. They do not go through Caddy and do not use the public internet.

ESP32s cannot run Tailscale natively, so the address depends on where the node is:

- Same LAN as the homeserver: use the homeserver's LAN IP, for example `mqtt://192.168.1.10:1883`.
- Remote from the homeserver: put a small Tailscale-capable Linux gateway (Raspberry Pi, laptop, or phone hotspot) next to the nodes and forward TCP `1883` to the homeserver's Tailscale IP, for example `socat TCP-LISTEN:1883,fork TCP:100.x.y.z:1883`. The ESP32 then connects to the gateway on its local network.
- Do not expose port `1883` directly on your router.

## ESP32 Connection

Use MQTT 3.1.1 and the `node` credentials. `mqtt_host` is the LAN IP of the homeserver, or the LAN IP of the Tailscale gateway in front of it:

```c
const char *mqtt_host = "<homeserver-lan-ip-or-gateway-lan-ip>";
const uint16_t mqtt_port = 1883;
const char *mqtt_user = "node";
const char *mqtt_pass = "<node-password-from-.env>";
```

Junction node subscriptions:

```text
foBSPq1BcVpgvFhcED08/junctions/<junction-id>/command
```

Junction node publications:

```text
foBSPq1BcVpgvFhcED08/junctions/<junction-id>/status
foBSPq1BcVpgvFhcED08/junctions/<junction-id>/state
```

Ambulance node publication:

```text
foBSPq1BcVpgvFhcED08/vehicles/<vehicle-id>/position
```

Nodes should use QoS 1 and a last-will on `<prefix>/junctions/<id>/status` with `{"status":"offline"}`.

## API Quick Reference

```bash
curl http://127.0.0.1:8000/health
curl http://127.0.0.1:8000/v1/mqtt/status
curl http://127.0.0.1:8000/v1/junctions
curl http://127.0.0.1:8000/v1/events
curl http://127.0.0.1:8000/v1/audit-log

curl -X POST http://127.0.0.1:8000/v1/vehicles \
  -H 'Content-Type: application/json' \
  -d '{"plate":"AMB123","vehicle_class":"ambulance","severity_code":3}'

curl -X POST http://127.0.0.1:8000/v1/commands/J1 \
  -H 'Content-Type: application/json' \
  -d '{"action":"pre_clear","vehicle_id":1,"reason":"AMB123 ETA 30s"}'

curl -X POST http://127.0.0.1:8000/v1/notifications/test \
  -H 'Content-Type: application/json' \
  -d '{"title":"Test alert","message":"EmPasse notify path works","priority":"default","tags":["test"]}'
```

Subscribe to every message with the dispatcher account:

```bash
cd /home/aryan/Empasse_Backend/docker
set -a; . ./.env; set +a
docker compose exec mosquitto mosquitto_sub \
  -h 127.0.0.1 -u "$MQTT_USERNAME" -P "$MQTT_PASSWORD" \
  -t "$MQTT_TOPIC_PREFIX/#" -v
```

Publish a synthetic node event:

```bash
docker compose exec mosquitto mosquitto_pub \
  -h 127.0.0.1 -u "$MQTT_USERNAME" -P "$MQTT_PASSWORD" \
  -t "$MQTT_TOPIC_PREFIX/events" \
  -m '{"event_type":"emv_approaching","junction_id":1,"vehicle_id":1,"notify":true,"title":"Ambulance approaching J1","message":"AMB123 is 35 seconds away","priority":"high","tags":["ambulance"]}'
```

## Operations

Logs:

```bash
cd /home/aryan/Empasse_Backend/docker
docker compose logs -f backend
docker compose logs -f mosquitto
```

Restart or update:

```bash
docker compose restart
docker compose up -d --build
```

Stop everything without deleting data:

```bash
docker compose down
```

Delete everything, including the SQLite database and broker state:

```bash
docker compose down -v
```

Back up the SQLite volume:

```bash
docker run --rm \
  -v empasse_data:/data:ro \
  -v "$PWD":/backup \
  alpine tar czf /backup/empasse-data.tgz -C /data .
```

## Troubleshooting

`backend` is unhealthy: check `docker compose logs backend`. The most common cause is a missing or changed `MQTT_PASSWORD` in `.env` that no longer matches `mosquitto/config/passwd`.

`mosquitto` restarts immediately: verify that `mosquitto/config/passwd` is readable by the container. It is a hashed file and should be mode `644`.

MQTT connects but no ESP32 traffic arrives: confirm the device is on the tailnet, uses port `1883`, and publishes under the exact prefix `foBSPq1BcVpgvFhcED08`.

The map UI does not update: connect to `ws://empasse.home.arpa/ws` (or `ws://<homeserver>:8000/ws`) and confirm the health endpoint reports `mqtt_connected: true`.

ntfy does not reach a phone: install the ntfy app and subscribe to topic `foBSPq1BcVpgvFhcED08`. Anyone who knows the topic can read it, so no personal data is sent.
