"""Event-driven companion policy. Periodic robot polls never ask AI what to do."""
import asyncio
from datetime import datetime
import json
import logging
import math
import os
from pathlib import Path
import random
import time
from typing import Literal
from uuid import uuid4
from zoneinfo import ZoneInfo, ZoneInfoNotFoundError

from fastapi import APIRouter, Depends, HTTPException, Request, Response
from pydantic import BaseModel, ConfigDict, Field, StrictBool, StrictInt, model_validator

logger = logging.getLogger("uvicorn.error")
Expression = Literal["curious", "focused", "confused", "delighted", "playful"]
PRESETS = {"quiet": (0.35, 0.0), "companion": (0.5, 0.25), "chatty": (0.65, 0.65)}
ActivityLevel = Literal["normal", "lively", "demo"]


class Message(BaseModel):
    model_config = ConfigDict(extra="forbid")


class Settings(Message):
    preset: Literal["quiet", "companion", "chatty"] = "companion"
    playfulness: float = Field(default=0.5, ge=0, le=1, strict=True)
    talkativeness: float = Field(default=0.25, ge=0, le=1, strict=True)
    activity_level: ActivityLevel = "normal"
    quiet_hours: StrictBool = True
    quiet_start: StrictInt = Field(default=22, ge=0, le=23)
    quiet_end: StrictInt = Field(default=8, ge=0, le=23)
    timezone: str = Field(default="America/New_York", max_length=64)
    idle_gestures: StrictBool = True
    movement: StrictBool = False
    face_before_speech: StrictBool = True
    camera_yaw_sign: StrictInt = Field(default=1, ge=-1, le=1)
    camera_pitch_sign: StrictInt = Field(default=1, ge=-1, le=1)
    wide_looks: StrictBool = False
    look_angle: StrictInt = Field(default=45, ge=10, le=75)
    leds: StrictBool = True
    arrival_routine: StrictBool = True
    arrival_cooldown_seconds: StrictInt = Field(default=600,ge=60,le=86400)
    focus_phone_checks: StrictBool = False
    focus_check_seconds: StrictInt = Field(default=120,ge=30,le=900)
    phone_warning_cooldown_seconds: StrictInt = Field(default=300,ge=60,le=3600)
    nfc_action: Literal["curious", "toggle_focus"] = "curious"
    nfc_focus_seconds: StrictInt = Field(default=1500, ge=1, le=14400)

    @model_validator(mode="after")
    def valid_zone(self):
        if self.camera_yaw_sign not in (-1,1) or self.camera_pitch_sign not in (-1,1):
            raise ValueError("Camera axis signs must be -1 or 1")
        try:
            ZoneInfo(self.timezone)
        except (ZoneInfoNotFoundError, ValueError):
            raise ValueError("Unknown time zone") from None
        return self


class LocalEvent(Message):
    seq: StrictInt = Field(ge=1, le=2147483647)
    name: Literal["tap", "talk", "nfc", "arrival", "idle_opportunity", "dismiss", "play", "speech_played", "speech_dropped"]
    age_ms: StrictInt = Field(ge=0, le=60000)


class CompanionReport(Message):
    boot_id: str = Field(pattern=r"^[0-9a-f]{8}$")
    activity: Literal["idle", "focusing", "sleeping", "listening", "thinking", "speaking", "alarm", "error"]
    events: list[LocalEvent] = Field(default_factory=list, max_length=8)
    leds_available: StrictBool = False
    gestures_available: StrictBool = False
    nfc_available: StrictBool = False


class CueRequest(Message):
    expression: Expression


class FocusRequest(Message):
    duration_seconds: StrictInt = Field(ge=1, le=14400)


class Companion:
    def __init__(self, timers, *, path=None, clock=time.time, random_value=random.random, line_provider=None):
        self.timers, self.clock, self.random_value = timers, clock, random_value
        self.path = Path(path) if path else None
        self.line_provider = line_provider
        self.routines=None
        self.last_delivery_kind=None
        self.attention_provider = None
        self.camera_busy = lambda: False
        self.seeking = self.orienting = False
        self.settings = Settings()
        self.focus = None
        self.focus_timer_ids = []
        self.last_interaction = self.last_speech = self.last_attempt = 0.0
        self.suppressed_until = self.awaiting_until = 0.0
        self.demo_until = 0.0
        self.misses = 0
        self.last_seen = 0.0
        self.activity = "idle"
        self.capabilities = {}
        self.revision = 0
        self.pending_cue = self.comment = self.generating = None
        self.seen = set()
        self.seen_order = []
        self._load()

    def _load(self):
        if not self.path or not self.path.exists():
            return
        data = json.loads(self.path.read_text())
        self.settings = Settings.model_validate(data["settings"])
        self.focus = data.get("focus")
        self.focus_timer_ids = data.get("focus_timer_ids", [])[-8:]
        for key in ("last_interaction", "last_speech", "last_attempt", "suppressed_until", "awaiting_until", "misses", "demo_until"):
            value = data.get(key, 0)
            if type(value) not in (int, float) or not math.isfinite(value) or value < 0:
                raise ValueError("Invalid saved companion context")
            setattr(self, key, value)
        if self.focus is not None and (not isinstance(self.focus, dict) or
                set(self.focus) != {"due", "duration", "timer_id"} or
                type(self.focus["due"]) not in (int, float) or not math.isfinite(self.focus["due"]) or
                type(self.focus["duration"]) is not int or not 1 <= self.focus["duration"] <= 14400 or
                not isinstance(self.focus["timer_id"], str)):
            raise ValueError("Invalid saved focus session")

    def save(self):
        if not self.path:
            return
        self.path.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
        data = {"settings": self.settings.model_dump(), "focus": self.focus,
                "focus_timer_ids": self.focus_timer_ids[-8:],
                **{key: getattr(self, key) for key in ("last_interaction", "last_speech", "last_attempt",
                    "suppressed_until", "awaiting_until", "misses", "demo_until")}}
        temporary = self.path.with_suffix(".tmp")
        fd = os.open(temporary, os.O_CREAT | os.O_TRUNC | os.O_WRONLY, 0o600)
        os.chmod(temporary, 0o600)
        with os.fdopen(fd, "w") as stream:
            json.dump(data, stream)
        os.replace(temporary, self.path)

    def quiet(self):
        if not self.settings.quiet_hours or self.settings.quiet_start == self.settings.quiet_end:
            return False
        hour = datetime.fromtimestamp(self.clock(), ZoneInfo(self.settings.timezone)).hour
        start, end = self.settings.quiet_start, self.settings.quiet_end
        return start <= hour < end if start < end else hour >= start or hour < end

    def invalidate(self):
        if self.routines: self.routines.cancel()
        self.seeking=False
        self.revision += 1
        self.comment = None
        if self.generating:
            self.generating.cancel()
            self.generating = None

    def configure(self, settings):
        updated = Settings.model_validate(settings)
        if updated.activity_level != self.settings.activity_level:
            self.demo_until = self.clock()+600 if updated.activity_level == "demo" else 0
            self.misses = 0
        self.settings = updated
        if self.routines: self.routines.next_check=self.clock()+updated.focus_check_seconds
        self.invalidate()
        self.pending_cue = None
        self.save()
        return self.status()

    def set_activity(self, level):
        self.expire()
        if level not in ("normal", "lively", "demo"):
            return {"ok": False, "error": "Activity must be normal, lively, or demo"}
        result = self.configure({**self.settings.model_dump(), "activity_level": level})
        if level == "demo":
            self.demo_until = self.clock()+600
            self.save()
            result = self.status()
        return result

    def preset(self, name):
        if name not in PRESETS:
            return {"ok": False, "error": "Preset must be quiet, companion, or chatty"}
        play, talk = PRESETS[name]
        return self.configure({**self.settings.model_dump(), "preset": name,
                               "playfulness": play, "talkativeness": talk})

    def interact(self):
        self.last_interaction = self.clock()
        self.awaiting_until = 0
        self.misses = 0
        self.invalidate()
        self.save()

    def dismiss(self):
        self.invalidate()
        self.pending_cue = None
        self.misses = min(4, self.misses + 1)
        self.awaiting_until = 0
        self.suppressed_until = self.clock() + 1800 * 2**self.misses
        self.save()
        return {"ok": True, "unsolicited_speech_suppressed_seconds": round(self.suppressed_until - self.clock())}

    def cue(self, expression):
        if expression not in ("curious", "focused", "confused", "delighted", "playful"):
            return {"ok": False, "error": "Unknown expression"}
        self.pending_cue = {"id": str(uuid4()), "expression": expression, "expires": self.clock() + 5}
        return {"ok": True, "expression": expression, "status": "offered briefly; not a hardware acknowledgment"}

    def start_focus(self, seconds, call_id):
        if type(seconds) is not int or not 1 <= seconds <= 14400:
            return {"ok": False, "error": "Focus duration must be 1 to 14400 whole seconds"}
        self.expire()
        if self.focus:
            return {"ok": False, "error": "A focus session is already active", **self.focus_status()}
        alarm = self.timers.set_timer(seconds, "focus:" + str(call_id))
        if not alarm.get("ok") or alarm.get("state") != "scheduled":
            return {"ok": False, "error": "Focus alarm could not be scheduled"}
        self.focus = {"due": self.clock() + seconds, "duration": seconds, "timer_id": alarm["timer_id"]}
        self.focus_timer_ids = (self.focus_timer_ids + [alarm["timer_id"]])[-8:]
        self.interact()
        self.cue("focused")
        self.save()
        return {"ok": True, **self.focus_status(), "alarm": "requested focus-end alarm; independent of personality"}

    def end_focus(self, completed=True):
        if not self.focus:
            return {"ok": False, "error": "No active focus session"}
        self.timers.cancel_timer(self.focus["timer_id"])
        self.focus = None
        self.interact()
        self.pending_cue = None
        if completed:
            self.cue("delighted")
        self.save()
        return {"ok": True, "focus_active": False, "completed": completed}

    def expire(self):
        now = self.clock()
        if self.settings.activity_level == "demo" and now >= self.demo_until:
            self.settings = self.settings.model_copy(update={"activity_level": "normal"})
            self.demo_until = 0
            self.invalidate()
            self.save()
        if self.focus and now >= self.focus["due"]:
            # The requested focus alarm delivers the local delighted cue after
            # playback. Never queue an old celebration on reconnect.
            self.focus = None
            self.pending_cue = None
            self.save()
        if self.awaiting_until and now >= self.awaiting_until:
            self.misses = min(4, self.misses + 1)
            self.awaiting_until = 0
            self.save()
        if self.comment and now > self.comment["expires"]:
            self.comment = None

    def focus_status(self):
        return {"focus_active": self.focus is not None,
                "remaining_seconds": max(0, round(self.focus["due"] - self.clock())) if self.focus else 0}

    def status(self):
        self.expire()
        fresh = self.last_seen > 0 and 0 <= self.clock()-self.last_seen <= 10
        return {"ok": True, "settings": self.settings.model_dump(), **self.focus_status(),
                "routines":self.routines.last_result if self.routines else None,
                "device_connected": fresh, "finding_person": self.seeking or self.orienting or self.camera_busy(), "device_activity": self.activity if fresh else None,
                "device_capabilities": self.capabilities if fresh else None,
                "quiet_now": self.quiet(), "missed_initiatives": self.misses,
                "demo_remaining_seconds": max(0,round(self.demo_until-self.clock())) if self.settings.activity_level=="demo" else 0,
                "speech_suppressed_seconds": max(0, round(self.suppressed_until - self.clock())),
                "initiative_cooldown_seconds": max(0, round(max(self.last_attempt,self.last_speech) +
                    self.speech_cooldown()-self.clock())),
                "last_initiated_speech_seconds_ago": round(self.clock() - self.last_speech) if self.last_speech else None}

    def speech_cooldown(self):
        base = {"lively": 120, "demo": 30}.get(self.settings.activity_level,
                600 if self.settings.preset == "chatty" else 1800)
        return base * 2**self.misses

    def speech_eligible(self, *, reserved=False):
        now = self.clock()
        minimum_engagement_age = {"normal": 60, "lively": 15, "demo": 5}[self.settings.activity_level]
        return (self.settings.preset != "quiet" and self.settings.talkativeness > 0 and
                not self.focus and not self.quiet() and now >= self.suppressed_until and
                self.activity == "idle" and now - self.last_seen <= 10 and
                minimum_engagement_age <= now - self.last_interaction <= 900 and
                (reserved or now - max(self.last_attempt,self.last_speech) >= self.speech_cooldown()) and not self.awaiting_until)

    def consider_speech(self):
        # Called only for a fresh locally scheduled opportunity, never by status
        # polling. Most opportunities do nothing. No provider call precedes this gate.
        if not self.line_provider or self.generating or self.comment or (self.routines and self.routines.busy) or not self.speech_eligible():
            return
        chance_scale = {"normal": 0.2, "lively": 0.6, "demo": 1.0}[self.settings.activity_level]
        if self.random_value() >= self.settings.talkativeness * chance_scale:
            return
        self.last_attempt = self.clock()
        self.save()
        revision, moment = self.revision, self.clock()
        self.generating = asyncio.create_task(self.generate_line(revision, moment))

    async def generate_line(self, revision, moment):
        try:
            context = {"preset": self.settings.preset, "playfulness": self.settings.playfulness,
                       "seconds_since_interaction": round(moment - self.last_interaction)}
            if self.settings.face_before_speech and self.attention_provider:
                if not self.settings.movement:
                    return # Automatic head movement requires the companion motion permission.
                self.seeking=True
                result=await self.attention_provider(initiative=True,
                    valid=lambda: self.revision==revision and self.speech_eligible(reserved=True))
                if not result.get("centered"):
                    logger.info("COMPANION COMMENT DROPPED: person not confirmed centered")
                    return
            if self.revision!=revision or not self.speech_eligible(reserved=True):
                return
            moment=self.clock() # The speech moment begins after finding and centering.
            pcm = await asyncio.wait_for(self.line_provider(context), timeout=8)
            if (self.revision == revision and self.clock() - moment <= 8 and self.speech_eligible(reserved=True)
                    and isinstance(pcm, bytes) and 0 < len(pcm) <= 24000 * 2 * 8 and len(pcm) % 2 == 0):
                self.comment = {"id": str(uuid4()), "pcm": pcm, "expires": moment + 12, "delivered": False}
        except asyncio.CancelledError:
            pass
        except Exception:
            logger.info("COMPANION COMMENT DROPPED: provider failed or moment expired")
        finally:
            if self.revision == revision:
                self.generating = None
                self.seeking=False
                self.last_attempt=self.clock()
                self.save()

    def poll(self, report):
        self.last_seen, self.activity = self.clock(), report.activity
        self.capabilities = {key: getattr(report, key) for key in ("leds_available", "gestures_available", "nfc_available")}
        if self.activity not in ("idle","focusing"):
            self.invalidate() # A busy moment drops optional comments, never queues them for later.
        self.expire()
        for event in report.events:
            key = (report.boot_id, event.seq)
            if key in self.seen:
                continue
            self.seen.add(key)
            self.seen_order.append(key)
            if len(self.seen_order) > 256:
                self.seen.discard(self.seen_order.pop(0))
            if event.age_ms > (30000 if event.name in ("speech_played", "speech_dropped") else 5000):
                continue
            if event.name in ("tap", "talk", "play", "nfc"):
                self.interact()
                if event.name == "nfc" and self.settings.nfc_action == "toggle_focus":
                    self.end_focus() if self.focus else self.start_focus(self.settings.nfc_focus_seconds, f"nfc:{key}")
            elif event.name == "arrival" and self.routines:
                self.routines.arrival(f"{report.boot_id}:{event.seq}")
            elif event.name == "dismiss":
                self.dismiss()
            elif event.name == "speech_played":
                self.last_speech = self.clock()-event.age_ms/1000
                self.awaiting_until = self.last_speech + 30 if self.last_delivery_kind is None and self.last_interaction < self.last_speech else 0
                self.last_delivery_kind=None
                self.comment = None
                self.save()
            elif event.name == "speech_dropped":
                self.comment = None
            elif event.name == "idle_opportunity":
                self.consider_speech()
        result = {"preset": self.settings.preset, "playfulness": round(self.settings.playfulness * 100),
                  "activity_level": self.settings.activity_level,
                  "quiet": self.quiet(), "focusing": self.focus is not None,
                  "idle_gestures": self.settings.idle_gestures, "movement": self.settings.movement,
                  "wide_looks": self.settings.wide_looks, "look_angle": self.settings.look_angle,
                  "attention_busy": self.seeking or self.orienting or self.comment is not None or self.camera_busy() or bool(self.routines and self.routines.busy),
                  "leds": self.settings.leds, "unsolicited_speech": self.settings.preset != "quiet" and not self.quiet() and
                    self.clock()>=self.suppressed_until and ((self.settings.talkativeness>0 and not self.focus)
                    or bool(self.focus and self.settings.focus_phone_checks) or bool(not self.focus and self.settings.arrival_routine)),
                  "recent_interaction_seconds": max(0, round(self.clock()-self.last_interaction)) if self.last_interaction else None,
                  "cue": None, "comment_id": None, "comment_ttl_ms": 0}
        if self.pending_cue:
            cue = self.pending_cue
            if self.clock() > cue["expires"]:
                self.pending_cue = None
            elif self.activity != "alarm":
                result["cue"] = {"id": cue["id"], "expression": cue["expression"],
                                 "ttl_ms": max(0, round((cue["expires"]-self.clock())*1000))}
                self.pending_cue = None
            else:
                self.pending_cue = None # Alarms preempt and drop decorative cues.
        if self.comment and not self.comment["delivered"] and self.comment_eligible():
            result["comment_id"] = self.comment["id"]
            result["comment_ttl_ms"] = max(0,round((self.comment["expires"]-self.clock())*1000))
            self.comment["delivered"] = True
        if self.routines: self.routines.tick()
        return result

    def take_comment(self, comment_id):
        self.expire()
        if not self.comment or self.comment["id"] != comment_id or not self.comment["delivered"] or not self.comment_eligible():
            return None
        pcm = self.comment["pcm"]
        self.last_delivery_kind=self.comment.get("kind")
        self.comment = None  # No replay after a successful fetch or connection loss.
        return pcm

    def comment_eligible(self):
        kind=self.comment.get("kind") if self.comment else None
        return self.routines.allowed(kind) if kind and self.routines else self.speech_eligible(reserved=True)

    async def offer_notice(self,text,kind,valid):
        if not self.line_provider or self.comment or self.generating or not valid(): return False
        moment=self.clock()
        pcm=await asyncio.wait_for(self.line_provider({"kind":kind,"text":text}),8)
        if (not valid() or self.clock()-moment>8 or not isinstance(pcm,bytes) or not 0<len(pcm)<=24000*2*8 or len(pcm)%2):
            return False
        self.comment={"id":str(uuid4()),"pcm":pcm,"expires":self.clock()+8,"delivered":False,"kind":kind}
        return True

    async def close(self):
        if self.routines: await self.routines.close()
        if self.generating:
            task = self.generating
            self.invalidate()
            await task


def companion_router(require_token, service):
    router = APIRouter(dependencies=[Depends(require_token)])

    def secure(request):
        if request.url.scheme != "https":
            raise HTTPException(426, "Companion controls require HTTPS")

    @router.get("/companion/status")
    async def status(request: Request, response: Response):
        secure(request)
        response.headers["Cache-Control"] = "no-store"
        return service.status()

    @router.put("/companion/settings")
    async def settings(request: Request, body: Settings):
        secure(request)
        return service.configure(body.model_dump())

    @router.post("/companion/preset/{name}")
    async def preset(name: str, request: Request):
        secure(request)
        return service.preset(name)

    @router.post("/companion/activity/{level}")
    async def activity(level: ActivityLevel, request: Request):
        secure(request)
        return service.set_activity(level)

    @router.post("/companion/cue")
    async def cue(request: Request, body: CueRequest):
        secure(request)
        service.interact()
        return service.cue(body.expression)

    @router.post("/companion/focus")
    async def focus(request: Request, body: FocusRequest):
        secure(request)
        return service.start_focus(body.duration_seconds, str(uuid4()))

    @router.post("/companion/focus/{action}")
    async def end_focus(action: Literal["finish", "cancel"], request: Request):
        secure(request)
        return service.end_focus(action == "finish")

    @router.post("/companion/check-focus")
    async def check_focus(request:Request):
        secure(request)
        return service.routines.check_now() if service.routines else {"ok":False,"error":"Focus checks unavailable"}

    @router.post("/companion/dismiss")
    async def dismiss(request: Request):
        secure(request)
        return service.dismiss()

    @router.get("/companion/comments/{comment_id}")
    async def comment(comment_id: str, request: Request):
        secure(request)
        pcm = service.take_comment(comment_id)
        if pcm is None:
            raise HTTPException(410, "Comment moment passed; do not retry")
        return Response(pcm, media_type="application/octet-stream", headers={
            "X-Audio-Format": "pcm_s16le_24000_mono", "Cache-Control": "no-store"})

    return router
