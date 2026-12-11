from typing import Optional, List
from datetime import datetime
from pydantic import BaseModel, Field

class VehicleCreate(BaseModel):
    plate: str = Field(..., description="Vehicle license plate")
    vehicle_class: str = Field(..., description="Class of vehicle (e.g., ambulance, firetruck)")
    severity_code: int = Field(0, ge=0, le=5, description="Severity code for priority")

class VehicleUpdate(BaseModel):
    plate: Optional[str] = None
    vehicle_class: Optional[str] = None
    severity_code: Optional[int] = Field(None, ge=0, le=5)
    eta: Optional[float] = None

class Vehicle(BaseModel):
    id: int
    plate: str
    vehicle_class: str
    severity_code: int
    eta: Optional[float] = None
    current_junction_id: Optional[int] = None
    created_at: datetime
    updated_at: datetime

    model_config = {"from_attributes": True}

class JunctionCreate(BaseModel):
    junction_id: str = Field(..., description="Unique junction identifier")
    name: Optional[str] = None
    latitude: Optional[float] = None
    longitude: Optional[float] = None

class JunctionUpdate(BaseModel):
    current_state: Optional[str] = None

class Junction(BaseModel):
    id: int
    junction_id: str
    name: Optional[str] = None
    latitude: Optional[float] = None
    longitude: Optional[float] = None
    current_state: str = "normal"
    created_at: datetime

    model_config = {"from_attributes": True}

class RouteCreate(BaseModel):
    vehicle_id: int = Field(..., description="ID of the vehicle")
    start_junction_id: int = Field(..., description="Starting junction ID")
    end_junction_id: int = Field(..., description="Ending junction ID")
    geojson_line: Optional[str] = None

class Route(BaseModel):
    id: int
    vehicle_id: int
    start_junction_id: int
    end_junction_id: int
    geojson_line: Optional[str] = None
    status: str = "planned"
    created_at: datetime

    model_config = {"from_attributes": True}

class EventCreate(BaseModel):
    vehicle_id: int = Field(None, description="ID of the vehicle")
    junction_id: int = Field(None, description="ID of the junction")
    event_type: str = Field(..., description="Type of event")
    event_data: Optional[str] = None

class Event(BaseModel):
    id: int
    vehicle_id: Optional[int] = None
    junction_id: Optional[int] = None
    event_type: str
    event_data: Optional[str] = None
    created_at: datetime

    model_config = {"from_attributes": True}

class AuditLogCreate(BaseModel):
    event_type: str = Field(..., description="Type of logged event")
    actor: Optional[str] = None
    details: Optional[str] = None

class AuditLog(BaseModel):
    id: int
    event_type: str
    actor: Optional[str] = None
    details: Optional[str] = None
    created_at: datetime

    model_config = {"from_attributes": True}


class JunctionCommand(BaseModel):
    action: str = Field(..., description="normal, pre_clear, emergency_green, hold")
    vehicle_id: Optional[int] = None
    reason: Optional[str] = None


class NotificationRequest(BaseModel):
    title: str = "EmPasse alert"
    message: str
    priority: str = "default"
    tags: Optional[List[str]] = None