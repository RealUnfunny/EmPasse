import json
import logging
import time
from typing import Any, Optional

import paho.mqtt.client as mqtt

from app.config import (
    MQTT_ENABLED,
    MQTT_HOST,
    MQTT_PASSWORD,
    MQTT_PORT,
    MQTT_TOPIC_PREFIX,
    MQTT_USERNAME,
)
from app.models import record_audit, record_event
from app.ntfy import send_notification
from app.ws import manager

log = logging.getLogger("empasse.mqtt")


def _as_int(value: Any) -> Optional[int]:
    if isinstance(value, bool):
        return None
    if isinstance(value, int):
        return value
    if isinstance(value, str) and value.isdigit():
        return int(value)
    return None


class MqttBridge:
    def __init__(self) -> None:
        self.connected = False
        self._client: Optional[mqtt.Client] = None

    def start(self) -> None:
        if not MQTT_ENABLED:
            log.info("MQTT bridge disabled")
            return

        client = mqtt.Client(
            callback_api_version=mqtt.CallbackAPIVersion.VERSION2,
            client_id="empasse-backend",
            clean_session=True,
        )
        if MQTT_USERNAME:
            client.username_pw_set(MQTT_USERNAME, MQTT_PASSWORD)

        client.reconnect_delay_set(min_delay=1, max_delay=30)
        client.on_connect = self._on_connect
        client.on_disconnect = self._on_disconnect
        client.on_message = self._on_message
        client.will_set(
            f"{MQTT_TOPIC_PREFIX}/backend/status",
            json.dumps({"status": "offline"}),
            qos=1,
            retain=True,
        )

        self._client = client
        client.connect_async(MQTT_HOST, MQTT_PORT, keepalive=30)
        client.loop_start()
        log.info("MQTT bridge connecting to %s:%s", MQTT_HOST, MQTT_PORT)

    def stop(self) -> None:
        if self._client is None:
            return
        try:
            self._client.publish(
                f"{MQTT_TOPIC_PREFIX}/backend/status",
                json.dumps({"status": "offline"}),
                qos=1,
                retain=True,
            )
            self._client.disconnect()
            self._client.loop_stop()
        except Exception:
            log.exception("failed to stop MQTT bridge")
        self.connected = False

    def _on_connect(
        self,
        client: mqtt.Client,
        userdata: Any,
        flags: mqtt.ConnectFlags,
        reason_code: mqtt.ReasonCode,
        properties: mqtt.Properties | None,
    ) -> None:
        if reason_code.is_failure:
            log.error("MQTT connection rejected: %s", reason_code)
            self.connected = False
            return

        self.connected = True
        subscriptions = [
            (f"{MQTT_TOPIC_PREFIX}/events", 1),
            (f"{MQTT_TOPIC_PREFIX}/junctions/+/status", 1),
            (f"{MQTT_TOPIC_PREFIX}/junctions/+/state", 1),
            (f"{MQTT_TOPIC_PREFIX}/vehicles/+/position", 1),
        ]
        client.subscribe(subscriptions)
        client.publish(
            f"{MQTT_TOPIC_PREFIX}/backend/status",
            json.dumps({"status": "online", "ts": int(time.time())}),
            qos=1,
            retain=True,
        )
        log.info("MQTT bridge connected and subscribed")

    def _on_disconnect(
        self,
        client: mqtt.Client,
        userdata: Any,
        disconnect_flags: mqtt.DisconnectFlags,
        reason_code: mqtt.ReasonCode,
        properties: mqtt.Properties | None,
    ) -> None:
        self.connected = False
        if reason_code.is_failure:
            log.warning("MQTT disconnected: %s", reason_code)

    def _on_message(
        self,
        client: mqtt.Client,
        userdata: Any,
        message: mqtt.MQTTMessage,
    ) -> None:
        raw = message.payload.decode("utf-8", errors="replace")
        try:
            payload = json.loads(raw)
        except json.JSONDecodeError:
            payload = {"raw": raw}
        if not isinstance(payload, dict):
            payload = {"value": payload}

        event_type = (
            payload.get("event_type")
            or payload.get("type")
            or message.topic.rsplit("/", 1)[-1]
        )
        vehicle_id = _as_int(payload.get("vehicle_id"))
        junction_id = _as_int(payload.get("junction_id"))

        try:
            record_event(
                event_type=str(event_type),
                event_data=json.dumps(
                    {"topic": message.topic, "payload": payload}
                ),
                vehicle_id=vehicle_id,
                junction_id=junction_id,
            )
        except Exception:
            log.exception("failed to persist MQTT event")

        manager.broadcast_threadsafe(
            {
                "type": "mqtt_event",
                "topic": message.topic,
                "event_type": str(event_type),
                "data": payload,
                "ts": int(time.time()),
            }
        )

        if payload.get("notify"):
            title = str(payload.get("title") or "EmPasse alert")
            body = str(payload.get("message") or json.dumps(payload))
            priority = str(payload.get("priority") or "default")
            tags = payload.get("tags")
            if not isinstance(tags, list):
                tags = None
            sent = send_notification(title, body, priority=priority, tags=tags)
            try:
                record_audit(
                    "ntfy_sent" if sent else "ntfy_failed",
                    "mqtt_bridge",
                    json.dumps({"topic": message.topic, "title": title}),
                )
            except Exception:
                log.exception("failed to audit ntfy delivery")

    def publish_command(self, junction_id: str, command: dict[str, Any]) -> bool:
        if self._client is None:
            return False
        topic = f"{MQTT_TOPIC_PREFIX}/junctions/{junction_id}/command"
        info = self._client.publish(topic, json.dumps(command), qos=1, retain=False)
        return info.rc == mqtt.MQTT_ERR_SUCCESS

    def publish_event(self, payload: dict[str, Any]) -> bool:
        if self._client is None:
            return False
        topic = f"{MQTT_TOPIC_PREFIX}/events"
        info = self._client.publish(topic, json.dumps(payload), qos=1, retain=False)
        return info.rc == mqtt.MQTT_ERR_SUCCESS


bridge = MqttBridge()
