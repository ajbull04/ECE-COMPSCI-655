"""Latest PIR report from the single paired robot; no occupancy inference."""
import logging
import time
from typing import Literal

from pydantic import BaseModel, ConfigDict, Field, StrictBool, StrictInt, model_validator

logger = logging.getLogger("uvicorn.error")


class MotionReport(BaseModel):
    model_config = ConfigDict(extra="forbid", frozen=True)
    state: Literal["disabled", "warming_up", "ready", "error"]
    motion: StrictBool | None = None
    last_motion_age_ms: StrictInt | None = Field(default=None, ge=0, le=2**63 - 1)

    @model_validator(mode="after")
    def consistent(self):
        if self.state == "ready" and self.motion is None:
            raise ValueError("Ready sensor requires a motion reading")
        if self.state != "ready" and (self.motion is not None or self.last_motion_age_ms is not None):
            raise ValueError("Unavailable sensor must not claim a motion reading")
        if self.motion is True and self.last_motion_age_ms is None:
            raise ValueError("Motion requires a last-motion age")
        return self


class MotionStatus:
    def __init__(self, *, clock=time.monotonic):
        self.clock = clock
        self.latest = None

    def update(self, report: MotionReport | None):
        previous = self.latest[0] if self.latest else None
        # One immutable tuple makes the report and receipt time a single snapshot
        # even when an MCP tool reads it from another thread.
        self.latest = (report, self.clock()) if report is not None else None
        if report is not None and (previous is None or (previous.state, previous.motion) != (report.state, report.motion)):
            logger.info("PIR TELEMETRY: state=%s motion=%s", report.state, report.motion)

    def status(self):
        latest = self.latest
        report, received = latest if latest is not None else (None, None)
        age = max(0, self.clock() - received) if received is not None else None
        state = "unavailable" if report is None else "stale" if age > 10 else report.state
        ready = state == "ready"
        since_motion = (report.last_motion_age_ms / 1000 + age
                        if ready and report.last_motion_age_ms is not None else None)
        return {
            "ok": ready,
            "state": state,
            "sensor_state": report.state if report else None,
            "motion_detected": report.motion if ready else None,
            "last_motion_seconds_ago": round(since_motion, 1) if since_motion is not None else None,
            "recent_motion_detected": (since_motion is not None and since_motion <= 60) if ready else None,
            "recent_window_seconds": 60,
            "report_age_seconds": round(age, 1) if age is not None else None,
            "occupancy": "unknown",
            "note": ("PIR reports motion, not identity or occupancy. Last-motion history starts at sensor boot; "
                     "For ready data, a null last-motion age means none has been recorded since startup. "
                     "Unavailable or stale data cannot confirm current motion or absence."),
        }
