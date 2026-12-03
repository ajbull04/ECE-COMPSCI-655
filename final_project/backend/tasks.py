"""Explicit task memory on the Pi. No transcripts or inferred personal context."""
from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import sqlite3
import time
from uuid import uuid4

from fastapi import APIRouter, Depends, HTTPException, Request, Response
from pydantic import BaseModel, ConfigDict, Field


class TaskStore:
    def __init__(self, path, *, clock=time.time):
        self.path, self.clock = Path(path), clock

    @contextmanager
    def connect(self):
        self.path.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
        self.path.touch(mode=0o600, exist_ok=True)
        os.chmod(self.path,0o600)
        db=sqlite3.connect(self.path,timeout=3)
        db.row_factory=sqlite3.Row
        db.executescript('''CREATE TABLE IF NOT EXISTS tasks (
            id TEXT PRIMARY KEY, description TEXT NOT NULL, state TEXT NOT NULL, created REAL NOT NULL);
            CREATE TABLE IF NOT EXISTS task_calls (id TEXT PRIMARY KEY, signature TEXT NOT NULL, result TEXT NOT NULL);
            CREATE TABLE IF NOT EXISTS routine_state (key TEXT PRIMARY KEY, value REAL NOT NULL);''')
        try:
            with db: yield db
        finally:
            db.close()

    def list_tasks(self, include_completed=False):
        with self.connect() as db:
            rows=db.execute("SELECT * FROM tasks" + ("" if include_completed else " WHERE state='open'") +
                            " ORDER BY created,id LIMIT 200").fetchall()
        return {"ok":True,"tasks":[dict(row) for row in rows]}

    def change(self, action, text, call_id):
        if action not in ('remember','complete','forget') or not isinstance(text,str) or not 1<=len(text.strip())<=300:
            return {"ok":False,"error":"Provide a task description or identifier, 1..300 characters"}
        text=text.strip()
        signature=hashlib.sha256((action+'\0'+text).encode()).hexdigest()
        with self.connect() as db:
            db.execute("BEGIN IMMEDIATE")
            previous=db.execute("SELECT * FROM task_calls WHERE id=?",(call_id,)).fetchone()
            if previous:
                return json.loads(previous['result']) if previous['signature']==signature else {"ok":False,"error":"Call ID reused for a different task action"}
            rows=db.execute("SELECT * FROM tasks ORDER BY created").fetchall()
            if action=='remember':
                existing=next((row for row in rows if row['state']=='open' and row['description'].casefold()==text.casefold()),None)
                if existing:
                    result={"ok":True,"task_id":existing['id'],"state":"open","already_remembered":True}
                elif len(rows)>=200:
                    return {"ok":False,"error":"Task memory is full; forget old tasks before adding more"}
                else:
                    task_id=str(uuid4())[:8]
                    db.execute("INSERT INTO tasks VALUES (?,?,?,?)",(task_id,text,'open',self.clock()))
                    result={"ok":True,"task_id":task_id,"state":"open"}
            else:
                exact=[row for row in rows if row['id']==text or row['description'].casefold()==text.casefold()]
                matches=exact or [row for row in rows if len(text)>=3 and text.casefold() in row['description'].casefold()]
                if len(matches)!=1:
                    return {"ok":False,"error":"Task is ambiguous; ask which one" if matches else "No matching task",
                            "candidates":[dict(row) for row in matches[:10]]}
                row=matches[0]
                if action=='complete':
                    db.execute("UPDATE tasks SET state='done' WHERE id=?",(row['id'],))
                else:
                    db.execute("DELETE FROM tasks WHERE id=?",(row['id'],))
                result={"ok":True,"task_id":row['id'],"state":"done" if action=='complete' else 'forgotten'}
            # Idempotency records contain identifiers/hashes, never task descriptions.
            db.execute("INSERT INTO task_calls VALUES (?,?,?)",(call_id,signature,json.dumps(result)))
            db.execute("DELETE FROM task_calls WHERE rowid NOT IN (SELECT rowid FROM task_calls ORDER BY rowid DESC LIMIT 1000)")
            return result

    def get_time(self,key):
        with self.connect() as db:
            row=db.execute("SELECT value FROM routine_state WHERE key=?",(key,)).fetchone()
        return row['value'] if row else 0

    def set_time(self,key,value):
        with self.connect() as db:
            db.execute("INSERT OR REPLACE INTO routine_state VALUES (?,?)",(key,value))


class TaskRequest(BaseModel):
    model_config=ConfigDict(extra='forbid')
    task: str=Field(min_length=1,max_length=300)


def task_router(require_token,store):
    router=APIRouter(dependencies=[Depends(require_token)])
    def secure(request):
        if request.url.scheme!='https': raise HTTPException(426,'Task memory requires HTTPS')

    @router.get('/tasks')
    async def listing(request:Request,response:Response,include_completed:bool=False):
        secure(request)
        response.headers['Cache-Control']='no-store'
        return store.list_tasks(include_completed)

    @router.post('/tasks/{action}')
    async def change(action:str,request:Request,body:TaskRequest):
        secure(request)
        return store.change(action,body.task,str(uuid4()))
    return router
