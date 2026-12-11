import asyncio
import logging
from contextlib import asynccontextmanager

from fastapi import FastAPI, WebSocket, WebSocketDisconnect
from fastapi.middleware.cors import CORSMiddleware

from app.config import MQTT_ENABLED, MQTT_TOPIC_PREFIX
from app.models import init_db
from app.mqtt import bridge
from app.routes import router as api_router
from app.ws import manager

logging.basicConfig(
    level=logging.INFO,
    format="%(asctime)s %(levelname)s %(name)s %(message)s",
)


@asynccontextmanager
async def lifespan(app: FastAPI):
    init_db()
    manager.set_loop(asyncio.get_running_loop())
    bridge.start()
    try:
        yield
    finally:
        bridge.stop()


app = FastAPI(title="EmPasse Backend", version="0.2.0", lifespan=lifespan)

app.add_middleware(
    CORSMiddleware,
    allow_origins=["*"],
    allow_credentials=True,
    allow_methods=["*"],
    allow_headers=["*"],
)


@app.get("/", tags=["health"])
async def root():
    return {
        "service": "empasse-backend",
        "docs": "/docs",
        "health": "/health",
        "api": "/v1",
        "websocket": "/ws",
    }


@app.get("/health", tags=["health"])
async def health_check():
    return {
        "status": "healthy",
        "mqtt_enabled": MQTT_ENABLED,
        "mqtt_connected": bridge.connected,
        "mqtt_topic_prefix": MQTT_TOPIC_PREFIX,
    }


@app.websocket("/ws")
async def websocket_endpoint(websocket: WebSocket):
    await manager.connect(websocket)
    try:
        while True:
            await websocket.receive_text()
    except WebSocketDisconnect:
        manager.disconnect(websocket)
    except Exception:
        manager.disconnect(websocket)


app.include_router(api_router, prefix="/v1")
