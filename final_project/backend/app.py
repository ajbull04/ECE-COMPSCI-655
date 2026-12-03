"""First milestone: authenticated device events and acknowledged face commands."""

import asyncio
import json
import logging
import os
import secrets
from pathlib import Path
from contextlib import asynccontextmanager
from dataclasses import dataclass, field
from typing import Literal
from uuid import uuid4

from fastapi import Depends, FastAPI, Header, HTTPException, WebSocket, WebSocketDisconnect
from pydantic import BaseModel, ConfigDict, Field, ValidationError
from backend.audio import audio_router
from backend.camera import Camera, camera_router
from backend.actuators import Actuators, actuator_router
from backend.timers import TimerStore, timer_router
from backend.companion import Companion, companion_router
from backend.voice import openai_reply
from backend.tasks import TaskStore, task_router
from backend.routines import Routines

logger = logging.getLogger("uvicorn.error")


class Message(BaseModel):
    model_config = ConfigDict(extra="forbid")


class Hello(Message):
    type: Literal["hello"]
    protocol: Literal[1]
    device_id: str = Field(pattern=r"^[a-zA-Z0-9_-]{1,64}$")


class Event(Message):
    type: Literal["event"]
    name: Literal["ptt_pressed", "ptt_released", "heartbeat"]


class Ack(Message):
    type: Literal["ack"]
    command_id: str
    status: Literal["ok", "error"]
    detail: str = Field(default="", max_length=256)


class FaceArgs(Message):
    state: Literal["idle", "listening", "thinking", "speaking", "error"]


class FaceRequest(Message):
    name: Literal["set_face"]
    args: FaceArgs


@dataclass
class Device:
    socket: WebSocket
    reported_face: str | None = None
    last_event: str | None = None
    last_result: dict | None = None
    pending: dict = field(default_factory=dict)
    send_lock: asyncio.Lock = field(default_factory=asyncio.Lock)


def create_app(token: str | None = None, *, voice_provider=None, timer_store=None, actuators=None, camera=None,
               companion=None, initiative_provider=None) -> FastAPI:
    devices: dict[str, Device] = {}
    timers = timer_store or TimerStore(os.environ.get("DESK_TIMER_DB",
        str(Path(__file__).resolve().parents[1] / ".state/timers.sqlite3")))
    actuator_service = actuators or Actuators()
    camera_service = camera or Camera(actuator_service)
    task_store=TaskStore(timers.path.parent / "tasks.sqlite3")
    async def generate_line(context):
        if context.get("kind") in ("arrival","phone"):
            return await openai_reply(b"",text_prompt="Say exactly this sentence in English, without adding anything: "+json.dumps(context["text"]))
        return await openai_reply(b"", text_prompt=(
            "Offer one optional warm desk-companion comment, at most 12 words. "
            "Do not claim to see, hear, know the user's mood, or have done any action. "
            "No question requiring a reply, no personal advice, no joke unless playfulness exceeds 0.6. "
            "Validated context: " + json.dumps(context)))
    companion_service = companion or Companion(timers, path=timers.path.parent / "companion.json",
        line_provider=initiative_provider or generate_line)
    async def orient_to_person(*, initiative=False, valid=lambda: True, budget=None, force=False, target="face"):
        if not force and not companion_service.settings.face_before_speech:
            return {"ok":True,"centered":False,"disabled":True}
        if not initiative and camera_service.clock()-camera_service.last_centered_at<=5:
            return {"ok":True,"centered":True,"recent":True}
        if camera_service.attention_lock.locked():
            return {"ok":False,"centered":False,"error":"Attention is busy"}
        async with camera_service.attention_lock:
            companion_service.orienting=True
            logger.info("ATTENTION START: %s", "initiative" if initiative else "direct reply")
            try:
                result=await camera_service.find_and_center(str(uuid4()),wide=True,
                    yaw_sign=companion_service.settings.camera_yaw_sign,
                    pitch_sign=companion_service.settings.camera_pitch_sign,
                    valid=valid,budget=budget or (70 if initiative else 40),target=target)
                logger.info("ATTENTION RESULT: centered=%s frames=%s",result.get("centered",False),result.get("frames",0))
                return result
            finally:
                companion_service.orienting=False
    companion_service.camera_busy=lambda:camera_service.busy.locked()
    companion_service.attention_provider=orient_to_person
    companion_service.routines=Routines(companion_service,actuator_service,camera_service,task_store)
    actuator_service.companion = companion_service
    configured_token = token

    @asynccontextmanager
    async def lifespan(app):
        nonlocal configured_token
        configured_token = configured_token or os.environ.get("DESK_DEVICE_TOKEN")
        if not configured_token or len(configured_token) < 24:
            raise RuntimeError("Set DESK_DEVICE_TOKEN to a random value of at least 24 characters.")
        try:
            yield
        finally:
            await companion_service.close()
        devices.clear()

    app = FastAPI(title="Desk Assistant", version="0.1.0", lifespan=lifespan)

    def authorized(value):
        expected = f"Bearer {configured_token}"
        return bool(configured_token) and secrets.compare_digest((value or "").encode(), expected.encode())

    async def require_token(authorization: str | None = Header(default=None)):
        if not authorized(authorization):
            raise HTTPException(401, "Invalid device token")

    app.include_router(audio_router(require_token, voice_provider, timers, actuator_service, camera_service, companion_service, task_store))
    app.include_router(task_router(require_token,task_store))
    app.include_router(timer_router(require_token, timers, companion_service))
    app.include_router(actuator_router(require_token, actuator_service))
    app.include_router(camera_router(require_token, camera_service))
    app.include_router(companion_router(require_token, companion_service))

    async def send_face(device, state):
        # Only one write at a time, including commands sent by HTTP requests.
        async with device.send_lock:
            if len(device.pending) >= 32:
                raise HTTPException(409, "Too many commands awaiting acknowledgment; reconnect device")
            command = {
                "type": "command", "command_id": str(uuid4()),
                "name": "set_face", "args": {"state": state},
            }
            device.pending[command["command_id"]] = command
            try:
                await device.socket.send_json(command)
            except Exception:
                device.pending.pop(command["command_id"], None)
                raise
            return command

    @app.get("/health")
    async def health():
        return {"status": "ok", "protocol": 1}

    @app.get("/devices", dependencies=[Depends(require_token)])
    async def list_devices():
        return {key: {
            "connected": True,
            "reported_face": value.reported_face,
            "last_event": value.last_event,
            "pending_commands": len(value.pending),
            "last_result": value.last_result,
        } for key, value in devices.items()}

    @app.post("/devices/{device_id}/commands", status_code=202,
              dependencies=[Depends(require_token)])
    async def command(device_id: str, request: FaceRequest):
        device = devices.get(device_id)
        if device is None:
            raise HTTPException(404, "Device not connected")
        try:
            sent = await send_face(device, request.args.state)
        except (WebSocketDisconnect, RuntimeError, OSError):
            raise HTTPException(503, "Device disconnected")
        return {"status": "sent", "command_id": sent["command_id"]}

    @app.websocket("/device")
    async def device_socket(socket: WebSocket):
        if not authorized(socket.headers.get("authorization")):
            await socket.close(code=1008)
            return
        await socket.accept()
        device = None
        device_id = None
        try:
            hello = Hello.model_validate(await asyncio.wait_for(socket.receive_json(), timeout=10))
            device_id = hello.device_id
            # Reject duplicate sessions rather than letting two sockets control one identity.
            if device_id in devices:
                await socket.close(code=1008, reason="Device ID already connected")
                return
            device = Device(socket=socket)
            devices[device_id] = device
            await socket.send_json({"type": "hello_ack", "protocol": 1, "device_id": device_id})
            logger.info("Device registered: %s", device_id)
            while True:
                raw = await asyncio.wait_for(socket.receive_json(), timeout=60)
                if not isinstance(raw, dict):
                    raise ValueError("Messages must be JSON objects")
                if raw.get("type") == "event":
                    event = Event.model_validate(raw)
                    device.last_event = event.name
                    if event.name == "heartbeat":
                        async with device.send_lock:
                            await socket.send_json({"type": "heartbeat_ack"})
                    else:
                        logger.info("Device %s event: %s", device_id, event.name)
                        await send_face(device, "listening" if event.name == "ptt_pressed" else "idle")
                elif raw.get("type") == "ack":
                    ack = Ack.model_validate(raw)
                    original = device.pending.pop(ack.command_id, None)
                    if original is None:
                        raise ValueError("Unknown command acknowledgment")
                    device.last_result = ack.model_dump()
                    logger.info("Device %s command %s acknowledged: %s", device_id, ack.command_id, ack.status)
                    if ack.status == "ok":
                        device.reported_face = original["args"]["state"]
                else:
                    raise ValueError("Unknown message type")
        except WebSocketDisconnect:
            pass
        except (ValidationError, ValueError, json.JSONDecodeError):
            await socket.close(code=1008, reason="Invalid protocol message")
        except asyncio.TimeoutError:
            await socket.close(code=1008, reason="Device timed out")
        except HTTPException:
            await socket.close(code=1008, reason="Command queue full")
        finally:
            if device is not None and devices.get(device_id) is device:
                del devices[device_id]
                logger.info("Device disconnected: %s", device_id)

    return app


app = create_app()
