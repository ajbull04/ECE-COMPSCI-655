"""Bounded arrival automation and opt-in, session-only focus checks."""
import asyncio
import logging
from uuid import uuid4

logger=logging.getLogger('uvicorn.error')


class Routines:
    def __init__(self, companion, actuators, camera, memory):
        self.companion,self.actuators,self.camera,self.memory=companion,actuators,camera,memory
        self.task=None
        self.busy=False
        self.focus_id=None
        self.next_check=0
        self.last_result={"state":"idle"}

    def allowed(self,kind):
        c=self.companion
        return (c.settings.preset!='quiet' and not c.quiet() and c.clock()>=c.suppressed_until and
                c.clock()-c.last_seen<=10 and c.activity in ('idle','focusing') and
                (bool(c.focus) and c.settings.focus_phone_checks if kind=='phone' else
                 not c.focus and c.settings.arrival_routine))

    def arrival(self,event_key):
        c=self.companion
        if not self.allowed('arrival') or self.busy or c.generating or c.comment or self.camera.busy.locked():
            return {"ok":False,"error":"Arrival routine is suppressed or busy"}
        if c.clock()-self.memory.get_time('arrival_attempt')<c.settings.arrival_cooldown_seconds:
            return {"ok":False,"error":"Arrival cooldown is active"}
        # Reserve before dispatch. A repeated event/server restart cannot replay a lamp press.
        self.memory.set_time('arrival_attempt',c.clock())
        return self.start('arrival',event_key)

    def start(self,kind,key):
        c=self.companion
        if self.busy or c.generating or c.comment:
            return {"ok":False,"error":"Another interaction is busy"}
        if kind=='phone' and c.clock()-self.memory.get_time('phone_warning')<c.settings.phone_warning_cooldown_seconds:
            return {"ok":False,"error":"Phone reminder cooldown is active"}
        revision=c.revision
        focus_id=c.focus['timer_id'] if c.focus else None
        def valid():
            return (revision==c.revision and self.allowed(kind) and
                    (kind!='phone' or c.focus['timer_id']==focus_id))
        self.busy=True
        self.last_result={"state":"running","kind":kind}
        self.task=asyncio.create_task(self.run(kind,str(key),valid))
        return {"ok":True,"started":True,"kind":kind}

    def tick(self):
        c=self.companion
        current=c.focus['timer_id'] if c.focus else None
        if current!=self.focus_id:
            self.focus_id=current
            self.next_check=c.clock()+c.settings.focus_check_seconds
        if self.busy or not self.allowed('phone') or self.camera.busy.locked(): return
        if c.clock()>=self.next_check:
            # Skip missed slots; no queued checks or catch-up scan after an interaction.
            self.next_check=c.clock()+c.settings.focus_check_seconds
            self.start('phone',str(uuid4()))

    def check_now(self):
        if not self.allowed('phone'):
            return {"ok":False,"error":"Start a focus session and enable focus phone checks first"}
        self.next_check=self.companion.clock()+self.companion.settings.focus_check_seconds
        return self.start('phone',str(uuid4()))

    async def run(self,kind,key,valid):
        c=self.companion
        try:
            if not valid(): return
            if kind=='arrival':
                lamp=await self.actuators.execute('set_desk_light',{'state':'on'},f'arrival:{key}')
                if not lamp.get('ok'):
                    self.last_result={"state":"lamp_failed","kind":kind,"error":lamp.get("error","No lamp acknowledgment")}
                    return
            if not valid(): return
            # Focus checks always center first, even if ordinary reply attention is off.
            if kind=='phone' or c.settings.face_before_speech:
                if not c.settings.movement or not c.attention_provider:
                    self.last_result={"state":"movement_disabled","kind":kind}
                    return
                centered=await c.attention_provider(initiative=True,force=True,valid=valid,
                    target="upper_body" if kind=="phone" else "face")
                if not centered.get('centered'):
                    self.last_result={"state":"centering_failed","kind":kind,"error":centered.get("error","Centering not verified")}
                    return
            if not valid(): return
            if kind=='phone':
                result=await self.camera.check_phone(key,valid=valid)
                if not result.get('ok') or result.get('using_phone') is not True:
                    self.last_result={"state":"no_confirmed_phone_use","kind":kind}
                    return
                if c.clock()-self.memory.get_time('phone_warning')<c.settings.phone_warning_cooldown_seconds:
                    self.last_result={"state":"reminder_cooldown","kind":kind}
                    return
                self.memory.set_time('phone_warning',c.clock())
                text='Want to put your phone aside and return to your focus session?'
            else:
                text='What do you want to get completed today?'
            offered=await c.offer_notice(text,kind,valid)
            self.last_result={"state":"speech_offered" if offered else 'speech_dropped',"kind":kind}
            logger.info('ROUTINE COMPLETE: kind=%s state=%s',kind,self.last_result['state'])
        except asyncio.CancelledError:
            self.last_result={"state":"interrupted","kind":kind}
        except Exception as exc:
            self.last_result={"state":"failed","kind":kind,"error":type(exc).__name__}
            logger.info('ROUTINE DROPPED: kind=%s error=%s',kind,type(exc).__name__)
        finally:
            if self.last_result.get("state")=="running": self.last_result={"state":"interrupted","kind":kind}
            self.busy=False
            self.task=None
            if kind=='phone': self.next_check=c.clock()+c.settings.focus_check_seconds

    def cancel(self):
        if self.task and self.task is not asyncio.current_task() and not self.task.cancelling():
            self.task.cancel()

    async def close(self):
        if self.task:
            task=self.task
            task.cancel()
            await task
