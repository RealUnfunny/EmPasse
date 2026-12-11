import logging

import httpx

from app.config import NTFY_ENABLED, NTFY_TOPIC, NTFY_URL

log = logging.getLogger("empasse.ntfy")


def send_notification(
    title: str,
    message: str,
    priority: str = "default",
    tags: list[str] | None = None,
) -> bool:
    if not NTFY_ENABLED or not NTFY_TOPIC:
        return False
    headers = {"Title": title, "Priority": priority}
    if tags:
        headers["Tags"] = ",".join(tags)
    try:
        response = httpx.post(
            f"{NTFY_URL}/{NTFY_TOPIC}",
            content=message.encode("utf-8"),
            headers=headers,
            timeout=5.0,
        )
        response.raise_for_status()
        return True
    except Exception:
        log.exception("ntfy notification failed")
        return False
