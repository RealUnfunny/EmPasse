import json
from typing import List

from fastapi import APIRouter, HTTPException

from app.config import MQTT_ENABLED, MQTT_TOPIC_PREFIX
from app.models import get_db, record_audit, record_event
from app.mqtt import bridge
from app.ntfy import send_notification
from app.schemas import (
    AuditLog,
    AuditLogCreate,
    Event,
    EventCreate,
    Junction,
    JunctionCommand,
    JunctionCreate,
    JunctionUpdate,
    NotificationRequest,
    Route,
    RouteCreate,
    Vehicle,
    VehicleCreate,
    VehicleUpdate,
)

router = APIRouter(tags=["v1"])


@router.post("/vehicles", response_model=Vehicle, status_code=201)
async def create_vehicle(payload: VehicleCreate):
    conn = get_db()
    try:
        cursor = conn.cursor()
        cursor.execute(
            "INSERT INTO vehicles (plate, vehicle_class, severity_code) VALUES (?, ?, ?)",
            (payload.plate, payload.vehicle_class, payload.severity_code),
        )
        conn.commit()
        vehicle_id = cursor.lastrowid
        cursor.execute("SELECT * FROM vehicles WHERE id = ?", (vehicle_id,))
        return dict(cursor.fetchone())
    finally:
        conn.close()


@router.get("/vehicles", response_model=List[Vehicle])
async def list_vehicles():
    conn = get_db()
    try:
        cursor = conn.cursor()
        cursor.execute("SELECT * FROM vehicles ORDER BY id")
        return [dict(row) for row in cursor.fetchall()]
    finally:
        conn.close()


@router.get("/vehicles/{vehicle_id}", response_model=Vehicle)
async def get_vehicle(vehicle_id: int):
    conn = get_db()
    try:
        cursor = conn.cursor()
        cursor.execute("SELECT * FROM vehicles WHERE id = ?", (vehicle_id,))
        row = cursor.fetchone()
        if not row:
            raise HTTPException(status_code=404, detail="Vehicle not found")
        return dict(row)
    finally:
        conn.close()


@router.patch("/vehicles/{vehicle_id}", response_model=Vehicle)
async def update_vehicle(vehicle_id: int, payload: VehicleUpdate):
    fields = payload.model_dump(exclude_none=True)
    if not fields:
        raise HTTPException(status_code=400, detail="No fields to update")
    assignments = ", ".join(f"{name} = ?" for name in fields)
    values = list(fields.values())
    conn = get_db()
    try:
        cursor = conn.cursor()
        cursor.execute(
            f"UPDATE vehicles SET {assignments}, updated_at = CURRENT_TIMESTAMP WHERE id = ?",
            (*values, vehicle_id),
        )
        conn.commit()
        if cursor.rowcount == 0:
            raise HTTPException(status_code=404, detail="Vehicle not found")
        cursor.execute("SELECT * FROM vehicles WHERE id = ?", (vehicle_id,))
        return dict(cursor.fetchone())
    finally:
        conn.close()


@router.post("/junctions", response_model=Junction, status_code=201)
async def create_junction(payload: JunctionCreate):
    conn = get_db()
    try:
        cursor = conn.cursor()
        cursor.execute(
            "INSERT INTO junctions (junction_id, name, latitude, longitude) VALUES (?, ?, ?, ?)",
            (payload.junction_id, payload.name, payload.latitude, payload.longitude),
        )
        conn.commit()
        junction_pk = cursor.lastrowid
        cursor.execute("SELECT * FROM junctions WHERE id = ?", (junction_pk,))
        return dict(cursor.fetchone())
    finally:
        conn.close()


@router.get("/junctions", response_model=List[Junction])
async def list_junctions():
    conn = get_db()
    try:
        cursor = conn.cursor()
        cursor.execute("SELECT * FROM junctions ORDER BY id")
        return [dict(row) for row in cursor.fetchall()]
    finally:
        conn.close()


@router.get("/junctions/{junction_id}", response_model=Junction)
async def get_junction(junction_id: str):
    conn = get_db()
    try:
        cursor = conn.cursor()
        cursor.execute(
            "SELECT * FROM junctions WHERE junction_id = ? OR id = ?",
            (junction_id, junction_id if junction_id.isdigit() else -1),
        )
        row = cursor.fetchone()
        if not row:
            raise HTTPException(status_code=404, detail="Junction not found")
        return dict(row)
    finally:
        conn.close()


@router.patch("/junctions/{junction_id}", response_model=Junction)
async def update_junction(junction_id: str, payload: JunctionUpdate):
    if payload.current_state is None:
        raise HTTPException(status_code=400, detail="No fields to update")
    conn = get_db()
    try:
        cursor = conn.cursor()
        cursor.execute(
            "UPDATE junctions SET current_state = ? WHERE junction_id = ?",
            (payload.current_state, junction_id),
        )
        conn.commit()
        if cursor.rowcount == 0:
            raise HTTPException(status_code=404, detail="Junction not found")
        cursor.execute(
            "SELECT * FROM junctions WHERE junction_id = ?", (junction_id,)
        )
        return dict(cursor.fetchone())
    finally:
        conn.close()


@router.post("/commands/{junction_id}", status_code=202)
async def send_junction_command(junction_id: str, payload: JunctionCommand):
    if not MQTT_ENABLED:
        raise HTTPException(status_code=503, detail="MQTT bridge is disabled")
    command = payload.model_dump(exclude_none=True)
    queued = bridge.publish_command(junction_id, command)
    if not queued:
        record_audit(
            "command_failed",
            "api",
            json.dumps({"junction_id": junction_id, "command": command}),
        )
        raise HTTPException(status_code=503, detail="MQTT client is not available")
    record_event(
        event_type="command_queued",
        event_data=json.dumps({"junction_id": junction_id, "command": command}),
    )
    record_audit(
        "command_queued",
        "api",
        json.dumps({"junction_id": junction_id, "command": command}),
    )
    return {
        "queued": True,
        "junction_id": junction_id,
        "command": command,
        "topic": f"{MQTT_TOPIC_PREFIX}/junctions/{junction_id}/command",
    }


@router.get("/mqtt/status")
async def mqtt_status():
    return {
        "enabled": MQTT_ENABLED,
        "connected": bridge.connected,
        "topic_prefix": MQTT_TOPIC_PREFIX,
    }


@router.post("/notifications/test", status_code=202)
async def test_notification(payload: NotificationRequest):
    sent = send_notification(
        payload.title,
        payload.message,
        priority=payload.priority,
        tags=payload.tags,
    )
    record_audit(
        "ntfy_sent" if sent else "ntfy_failed",
        "api",
        json.dumps({"title": payload.title}),
    )
    if not sent:
        raise HTTPException(status_code=502, detail="Notification could not be delivered")
    return {"sent": True, "title": payload.title}


@router.post("/routes", response_model=Route, status_code=201)
async def create_route(payload: RouteCreate):
    conn = get_db()
    try:
        cursor = conn.cursor()
        cursor.execute(
            "INSERT INTO routes (vehicle_id, start_junction_id, end_junction_id, geojson_line, status) VALUES (?, ?, ?, ?, ?)",
            (
                payload.vehicle_id,
                payload.start_junction_id,
                payload.end_junction_id,
                payload.geojson_line,
                "planned",
            ),
        )
        conn.commit()
        route_id = cursor.lastrowid
        cursor.execute("SELECT * FROM routes WHERE id = ?", (route_id,))
        return dict(cursor.fetchone())
    finally:
        conn.close()


@router.get("/routes", response_model=List[Route])
async def list_routes():
    conn = get_db()
    try:
        cursor = conn.cursor()
        cursor.execute("SELECT * FROM routes ORDER BY id")
        return [dict(row) for row in cursor.fetchall()]
    finally:
        conn.close()


@router.get("/routes/{route_id}", response_model=Route)
async def get_route(route_id: int):
    conn = get_db()
    try:
        cursor = conn.cursor()
        cursor.execute("SELECT * FROM routes WHERE id = ?", (route_id,))
        row = cursor.fetchone()
        if not row:
            raise HTTPException(status_code=404, detail="Route not found")
        return dict(row)
    finally:
        conn.close()


@router.post("/events", response_model=Event, status_code=201)
async def create_event(payload: EventCreate):
    event = record_event(
        event_type=payload.event_type,
        event_data=payload.event_data or "{}",
        vehicle_id=payload.vehicle_id,
        junction_id=payload.junction_id,
    )
    if MQTT_ENABLED:
        bridge.publish_event(payload.model_dump(exclude_none=True))
    return event


@router.get("/events", response_model=List[Event])
async def list_events():
    conn = get_db()
    try:
        cursor = conn.cursor()
        cursor.execute("SELECT * FROM events ORDER BY id DESC")
        return [dict(row) for row in cursor.fetchall()]
    finally:
        conn.close()


@router.post("/audit-log", response_model=AuditLog, status_code=201)
async def log_audit(payload: AuditLogCreate):
    return record_audit(
        payload.event_type,
        payload.actor or "api",
        payload.details or "{}",
    )


@router.get("/audit-log", response_model=List[AuditLog])
async def list_audit_log():
    conn = get_db()
    try:
        cursor = conn.cursor()
        cursor.execute("SELECT * FROM audit_log ORDER BY id DESC")
        return [dict(row) for row in cursor.fetchall()]
    finally:
        conn.close()
