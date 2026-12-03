"""Acknowledged, short-lived commands for the single paired robot.

Commands are never redelivered after dispatch or replayed after server restart.
A lost acknowledgment reports an unknown result rather than repeating motion.
"""
import asyncio
from collections import OrderedDict
import logging
import time
from typing import Literal
from uuid import uuid4

from fastapi import APIRouter, Depends, HTTPException, Request, Response
from pydantic import BaseModel, ConfigDict, Field, StrictInt
from backend.motion import MotionReport, MotionStatus
from backend.companion import CompanionReport

logger = logging.getLogger("uvicorn.error")


class Command:
    def __init__(self, action, arguments, deadline):
        self.id = str(uuid4())
        self.action, self.arguments, self.deadline = action, arguments, deadline
        self.delivered = False
        self.done = asyncio.Event()
        self.result = None


class Actuators:
    def __init__(self, *, clock=time.monotonic, timeout=15):
        self.clock, self.timeout = clock, timeout
        self.last_seen = None
        self.enabled = self.calibrated = False
        self.camera_enabled = self.head_enabled = False
        self.current = None
        self.history = OrderedDict()
        self.queued = asyncio.Event()
        self.motion = MotionStatus(clock=clock)
        self.companion = None

    def poll(self, enabled, calibrated, camera_enabled=False, head_enabled=False, presence=None, companion=None):
        self.last_seen = self.clock()
        self.enabled, self.calibrated = enabled, calibrated
        self.camera_enabled, self.head_enabled = camera_enabled, head_enabled
        self.motion.update(presence)
        context = self.companion.poll(companion) if self.companion is not None and companion is not None else None
        def response(body):
            return {**body, "companion": context} if context is not None else body
        command = self.current
        if not command or command.result or command.delivered or self.clock() > command.deadline:
            return response({"command_id": None})
        command.delivered = True
        logger.info("ACTUATOR DISPATCH: %s id=%s", command.action, command.id)
        return response({"command_id": command.id, "action": command.action, **command.arguments})

    async def execute(self, action, arguments, call_id):
        if action == "set_desk_light":
            if set(arguments) != {"state"} or arguments["state"] not in ("on", "off"):
                return {"ok": False, "error": "Light state must be on or off"}
        elif action == "servo_test":
            if set(arguments) != {"angle"} or type(arguments["angle"]) is not int or not 0 <= arguments["angle"] <= 180:
                return {"ok": False, "error": "Test angle must be a whole number from 0 to 180"}
        elif action == "camera_capture":
            if arguments:
                return {"ok": False, "error": "Snapshot takes no arguments"}
        elif action == "head_move":
            if set(arguments) != {"yaw", "pitch"} or any(type(v) is not int for v in arguments.values()) or not (
                -75 <= arguments["yaw"] <= 75 and 5 <= arguments["pitch"] <= 35):
                return {"ok": False, "error": "Head bounds: yaw -75..75, pitch 5..35 whole degrees"}
        else:
            return {"ok": False, "error": "Unknown actuator action"}
        previous = self.history.get(call_id)
        if previous:
            if previous.action != action or previous.arguments != arguments:
                return {"ok": False, "error": "Call ID was already used for another action"}
            await previous.done.wait()
            return previous.result
        if self.last_seen is None or self.clock() - self.last_seen > 10:
            return {"ok": False, "error": "Robot actuator link is offline; no command sent"}
        if action in ("set_desk_light", "servo_test") and not self.enabled:
            return {"ok": False, "error": "Servo is disabled; configure servo test mode and flash first"}
        if action == "camera_capture" and not self.camera_enabled:
            return {"ok": False, "error": "Camera is disabled or unavailable"}
        if action == "head_move" and not self.head_enabled:
            return {"ok": False, "error": "Head motion is disabled or servo feedback is unavailable"}
        if action == "set_desk_light" and not self.calibrated:
            return {"ok": False, "error": "Light servo is not calibrated; test its positions first"}
        if self.current and not self.current.done.is_set():
            return {"ok": False, "error": "Another servo command is in progress"}
        timeout = max(self.timeout, 25) if action == "head_move" else self.timeout
        command = Command(action, arguments, self.clock() + timeout)
        self.current = command
        self.history[call_id] = command
        while len(self.history) > 256:
            self.history.popitem(last=False)
        self.queued.set()
        logger.info("ACTUATOR QUEUED: %s id=%s", action, command.id)
        try:
            await asyncio.wait_for(command.done.wait(), timeout)
        except (TimeoutError, asyncio.CancelledError) as exc:
            if command.result is None:
                command.result = {"ok": False, "error": (
                    "Servo acknowledgment missing; motion result is unknown. No automatic retry."
                    if command.delivered else "Robot did not collect the command; no motion confirmed"
                )}
                command.done.set()
            if isinstance(exc, asyncio.CancelledError):
                raise
        finally:
            if self.current is command:
                self.current = None
                self.queued.clear()
        return command.result

    def acknowledge(self, command_id, status, error):
        command = next((item for item in self.history.values() if item.id == command_id), None)
        if not command or not command.delivered:
            return False
        if command.result is None:
            command.result = {"ok": status == "ok", "command_id": command.id,
                              "action": command.action, **command.arguments}
            if status == "ok":
                command.result["verification"] = ("servo_motion_only; lamp power is not measured"
                    if command.action in ("set_desk_light", "servo_test") else "device operation acknowledged")
            else:
                command.result["error"] = error
            command.done.set()
            logger.info("ACTUATOR ACK: id=%s status=%s", command.id, status)
        return True  # ACK retries never cause a second motion.


class Message(BaseModel):
    model_config = ConfigDict(extra="forbid")


class Capabilities(Message):
    servo_enabled: bool
    calibrated: bool
    camera_enabled: bool = False
    head_enabled: bool = False
    presence: MotionReport | None = None
    companion: CompanionReport | None = None


class LightRequest(Message):
    state: Literal["on", "off"]


class ServoTest(Message):
    angle: StrictInt = Field(ge=0, le=180)


class MotionAck(Message):
    status: Literal["ok", "error"]
    error: Literal["none", "servo_disabled", "not_calibrated", "bad_angle", "motion_failed", "bad_command", "camera_failed", "head_failed"] = "none"


def actuator_router(require_token, service):
    router = APIRouter(dependencies=[Depends(require_token)])

    def secure(request):
        if request.url.scheme != "https":
            raise HTTPException(426, "Actuator commands require HTTPS")

    @router.post("/actuators/poll")
    async def poll(request: Request, body: Capabilities):
        secure(request)
        return service.poll(body.servo_enabled, body.calibrated, body.camera_enabled, body.head_enabled, body.presence, body.companion)

    @router.get("/sensors/motion")
    async def motion_status(request: Request, response: Response):
        secure(request)
        response.headers["Cache-Control"] = "no-store"
        return service.motion.status()

    @router.post("/actuators/{command_id}/ack")
    async def acknowledge(command_id: str, request: Request, body: MotionAck):
        secure(request)
        if not service.acknowledge(command_id, body.status, body.error):
            raise HTTPException(409, "Command is unknown or was not dispatched; do not replay")
        return {"ok": True}

    @router.post("/actuators/light")
    async def light(request: Request, body: LightRequest):
        secure(request)
        return await service.execute("set_desk_light", {"state": body.state}, str(uuid4()))

    @router.post("/actuators/servo-test")
    async def test(request: Request, body: ServoTest):
        secure(request)
        return await service.execute("servo_test", {"angle": body.angle}, str(uuid4()))

    return router
