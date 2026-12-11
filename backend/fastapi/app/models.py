import os
import sqlite3

from app.config import DB_PATH


def get_db():
    directory = os.path.dirname(os.path.abspath(DB_PATH))
    os.makedirs(directory, exist_ok=True)
    conn = sqlite3.connect(DB_PATH)
    conn.row_factory = sqlite3.Row
    return conn


def init_db():
    conn = get_db()
    cursor = conn.cursor()

    cursor.execute(
        """
        CREATE TABLE IF NOT EXISTS vehicles (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            plate TEXT NOT NULL UNIQUE,
            vehicle_class TEXT NOT NULL,
            severity_code INTEGER DEFAULT 0,
            eta REAL,
            current_junction_id INTEGER,
            created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP,
            updated_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP
        )
        """
    )

    cursor.execute(
        """
        CREATE TABLE IF NOT EXISTS junctions (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            junction_id TEXT NOT NULL UNIQUE,
            name TEXT,
            latitude REAL,
            longitude REAL,
            current_state TEXT DEFAULT 'normal',
            created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP
        )
        """
    )

    cursor.execute(
        """
        CREATE TABLE IF NOT EXISTS routes (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            vehicle_id INTEGER NOT NULL,
            start_junction_id INTEGER NOT NULL,
            end_junction_id INTEGER NOT NULL,
            geojson_line TEXT,
            status TEXT DEFAULT 'planned',
            created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP,
            FOREIGN KEY (vehicle_id) REFERENCES vehicles(id)
        )
        """
    )

    cursor.execute(
        """
        CREATE TABLE IF NOT EXISTS events (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            vehicle_id INTEGER,
            junction_id INTEGER,
            event_type TEXT NOT NULL,
            event_data TEXT,
            created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP,
            FOREIGN KEY (vehicle_id) REFERENCES vehicles(id),
            FOREIGN KEY (junction_id) REFERENCES junctions(id)
        )
        """
    )

    cursor.execute(
        """
        CREATE TABLE IF NOT EXISTS audit_log (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            event_type TEXT NOT NULL,
            actor TEXT,
            details TEXT,
            created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP
        )
        """
    )

    conn.commit()
    conn.close()


def record_event(
    event_type: str,
    event_data: str,
    vehicle_id: int | None = None,
    junction_id: int | None = None,
):
    conn = get_db()
    try:
        cursor = conn.cursor()
        cursor.execute(
            "INSERT INTO events (vehicle_id, junction_id, event_type, event_data) VALUES (?, ?, ?, ?)",
            (vehicle_id, junction_id, event_type, event_data),
        )
        conn.commit()
        event_id = cursor.lastrowid
        cursor.execute("SELECT * FROM events WHERE id = ?", (event_id,))
        return dict(cursor.fetchone())
    finally:
        conn.close()


def record_audit(event_type: str, actor: str, details: str):
    conn = get_db()
    try:
        cursor = conn.cursor()
        cursor.execute(
            "INSERT INTO audit_log (event_type, actor, details) VALUES (?, ?, ?)",
            (event_type, actor, details),
        )
        conn.commit()
        audit_id = cursor.lastrowid
        cursor.execute("SELECT * FROM audit_log WHERE id = ?", (audit_id,))
        return dict(cursor.fetchone())
    finally:
        conn.close()
