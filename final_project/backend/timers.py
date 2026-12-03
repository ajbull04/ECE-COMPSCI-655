"""Persistent timers for the single paired desk robot; no cloud scheduler."""
import logging
from contextlib import contextmanager
import os
from pathlib import Path
import sqlite3
import time
from uuid import uuid4

from fastapi import APIRouter, Depends, HTTPException, Request

logger = logging.getLogger("uvicorn.error")


class TimerStore:
    def __init__(self, path, *, clock=time.time):
        self.path = Path(path)
        self.clock = clock

    @contextmanager
    def connect(self):
        self.path.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
        # Timer data lives in a dedicated directory, separate from source files.
        with self.path.open("ab"):
            pass
        os.chmod(self.path, 0o600)
        db = sqlite3.connect(self.path, timeout=3)
        db.row_factory = sqlite3.Row
        db.execute("""CREATE TABLE IF NOT EXISTS timers (
            id TEXT PRIMARY KEY, call_id TEXT UNIQUE NOT NULL,
            due REAL NOT NULL, state TEXT NOT NULL)""")
        try:
            with db:
                yield db
        finally:
            db.close()

    def expire(self, db):
        # Don't sound days-old alarms when a disconnected robot returns.
        db.execute("UPDATE timers SET state='missed' WHERE state IN ('scheduled','ringing') AND due < ?",
                   (self.clock() - 300,))

    def set_timer(self, duration_seconds, call_id):
        if type(duration_seconds) is not int or not 1 <= duration_seconds <= 86400:
            return {"ok": False, "error": "duration_seconds must be an integer from 1 to 86400"}
        with self.connect() as db:
            db.execute("BEGIN IMMEDIATE")
            self.expire(db)
            previous = db.execute("SELECT * FROM timers WHERE call_id=?", (call_id,)).fetchone()
            if previous:
                return {"ok": True, "timer_id": previous["id"], "state": previous["state"],
                        "remaining_seconds": max(0, round(previous["due"] - self.clock()))}
            count = db.execute("SELECT COUNT(*) FROM timers WHERE state IN ('scheduled','ringing')").fetchone()[0]
            if count >= 8:
                return {"ok": False, "error": "Eight timers are already active; cancel timers first"}
            timer_id = str(uuid4())
            db.execute("INSERT INTO timers VALUES (?, ?, ?, 'scheduled')",
                       (timer_id, call_id, self.clock() + duration_seconds))
            # Retain a bounded history for duplicate-call detection across restarts.
            db.execute("""DELETE FROM timers WHERE state NOT IN ('scheduled','ringing') AND id NOT IN
                       (SELECT id FROM timers ORDER BY due DESC LIMIT 1000)""")
        logger.info("TIMER SET: id=%s duration=%d seconds", timer_id, duration_seconds)
        return {"ok": True, "timer_id": timer_id, "duration_seconds": duration_seconds,
                "state": "scheduled"}

    def list_timers(self):
        with self.connect() as db:
            self.expire(db)
            rows = db.execute("SELECT * FROM timers WHERE state IN ('scheduled','ringing') ORDER BY due").fetchall()
        return {"ok": True, "timers": [{"timer_id": row["id"], "state": row["state"],
                "remaining_seconds": max(0, round(row["due"] - self.clock()))} for row in rows]}

    def cancel_timers(self):
        with self.connect() as db:
            count = db.execute("UPDATE timers SET state='cancelled' WHERE state IN ('scheduled','ringing')").rowcount
        logger.info("TIMERS CANCELLED: %d", count)
        return {"ok": True, "cancelled": count}

    def cancel_timer(self, timer_id):
        with self.connect() as db:
            count = db.execute("UPDATE timers SET state='cancelled' WHERE id=? AND state IN ('scheduled','ringing')",
                               (timer_id,)).rowcount
        return {"ok": True, "cancelled": count}

    def next_alarm(self):
        with self.connect() as db:
            db.execute("BEGIN IMMEDIATE")
            self.expire(db)
            row = db.execute("""SELECT id FROM timers WHERE state IN ('scheduled','ringing')
                             AND due <= ? ORDER BY due LIMIT 1""", (self.clock(),)).fetchone()
            if row:
                db.execute("UPDATE timers SET state='ringing' WHERE id=?", (row["id"],))
        return {"alarm_id": row["id"] if row else None}

    def acknowledge(self, alarm_id):
        with self.connect() as db:
            row = db.execute("SELECT state FROM timers WHERE id=?", (alarm_id,)).fetchone()
            if not row or row["state"] == "scheduled":
                return False
            if row["state"] == "ringing":
                db.execute("UPDATE timers SET state='played' WHERE id=?", (alarm_id,))
        logger.info("ALARM ACKNOWLEDGED: id=%s", alarm_id)
        return True


    def alarm_is_recent(self, alarm_id):
        with self.connect() as db:
            row = db.execute("SELECT due FROM timers WHERE id=?", (alarm_id,)).fetchone()
        return row is not None and 0 <= self.clock()-row["due"] <= 10


def timer_router(require_token, store, companion=None):
    router = APIRouter(dependencies=[Depends(require_token)])

    def require_https(request):
        if request.url.scheme != "https":
            raise HTTPException(426, "Alarms require HTTPS")

    @router.get("/alarms/next")
    async def next_alarm(request: Request):
        require_https(request)
        result = store.next_alarm()
        if companion is not None and result["alarm_id"] in companion.focus_timer_ids and store.alarm_is_recent(result["alarm_id"]):
            result["focus_complete"] = True
        return result

    @router.post("/alarms/{alarm_id}/ack")
    async def acknowledge(alarm_id: str, request: Request):
        require_https(request)
        if not store.acknowledge(alarm_id):
            raise HTTPException(409, "Alarm is unknown, cancelled, or not yet due")
        return {"ok": True}

    return router
