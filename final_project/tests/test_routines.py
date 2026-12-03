import asyncio
from types import SimpleNamespace
import pytest
from backend.companion import Companion,CompanionReport
from backend.routines import Routines
from backend.tasks import TaskStore
from backend.timers import TimerStore
from backend.camera import Camera,PhoneUse


def report(event=None,seq=1,activity='idle'):
    return CompanionReport(boot_id='abcdefff',activity=activity,events=[] if not event else [
        {'seq':seq,'name':event,'age_ms':0}])


def setup(tmp_path):
    now=[1800000000.0]
    calls=[]
    async def speech(context):
        calls.append(('speech',context['kind'],context['text']))
        return b'\0\0'*100
    c=Companion(TimerStore(tmp_path/'timers.db',clock=lambda:now[0]),clock=lambda:now[0],line_provider=speech)
    c.settings.quiet_hours=False
    c.settings.movement=True
    c.settings.focus_phone_checks=True
    async def attention(**kwargs):
        calls.append(('center',))
        return {'centered':True}
    c.attention_provider=attention
    class Actuators:
        async def execute(self,action,args,call):
            calls.append(('lamp',args['state']))
            return {'ok':True}
    class FakeCamera:
        busy=asyncio.Lock()
        async def check_phone(self,call,**kwargs):
            calls.append(('phone',))
            return {'ok':True,'using_phone':True,'confirmed_frames':2}
    routine=Routines(c,Actuators(),FakeCamera(),TaskStore(tmp_path/'tasks.db'))
    c.routines=routine
    return c,routine,now,calls


def test_arrival_runs_once_lamp_then_center_then_question(tmp_path):
    async def scenario():
        c,r,now,calls=setup(tmp_path)
        result=c.poll(report('arrival'))
        assert result['attention_busy'] and r.task
        await r.task
        assert calls[:2]==[('lamp','on'),('center',)]
        assert calls[2][1:] == ('arrival','What do you want to get completed today?')
        context=c.poll(report())
        assert context['comment_id'] and context['unsolicited_speech']
        assert c.take_comment(context['comment_id'])
        c.poll(report('speech_played',seq=2))
        assert not c.awaiting_until
        c.poll(report('arrival',seq=3))
        assert not r.task and len(calls)==3
        c.poll(report('arrival',seq=3)) # Duplicate event never replays.
        assert len(calls)==3
        # Cooldown also survives constructing a new routine with the same memory DB.
        other=Routines(c,r.actuators,r.camera,TaskStore(tmp_path/'tasks.db'))
        assert not other.arrival('after-restart')['ok']
    asyncio.run(scenario())


def test_arrival_failure_stops_without_claiming_light_or_speaking(tmp_path):
    async def scenario():
        c,r,_,calls=setup(tmp_path)
        async def failed(*args): return {'ok':False}
        r.actuators.execute=failed
        c.poll(report('arrival'))
        await r.task
        assert not calls and c.comment is None and r.last_result['state']=='lamp_failed'
    asyncio.run(scenario())


@pytest.mark.parametrize('blocked',['quiet','focus','dismissed','busy'])
def test_arrival_is_not_queued_for_later(tmp_path,blocked):
    async def scenario():
        c,r,now,calls=setup(tmp_path)
        if blocked=='quiet': c.settings.preset='quiet'
        if blocked=='focus': c.start_focus(600,'focus')
        if blocked=='dismissed': c.suppressed_until=now[0]+600
        c.poll(report('arrival',activity='listening' if blocked=='busy' else 'idle'))
        assert r.task is None and not calls
    asyncio.run(scenario())


def test_focus_check_centers_confirms_phone_and_delivers_during_focus(tmp_path):
    async def scenario():
        c,r,now,calls=setup(tmp_path)
        c.start_focus(600,'focus')
        c.poll(report(activity='focusing'))
        now[0]+=121
        context=c.poll(report(activity='focusing'))
        assert r.task
        await r.task
        assert calls[:2]==[('center',),('phone',)]
        assert calls[-1][1]=='phone'
        context=c.poll(report(activity='focusing'))
        assert context['comment_id'] and context['unsolicited_speech']
        assert c.take_comment(context['comment_id'])
        # Playback remains permitted after fetch; next poll doesn't cut it off.
        context=c.poll(report(activity='speaking'))
        assert context['unsolicited_speech']
        assert not r.check_now()['ok'] # Warning cooldown checked before any new scan.
        assert len(calls)==3
    asyncio.run(scenario())


def test_focus_false_detection_and_end_session_prevent_reminder(tmp_path):
    async def scenario():
        c,r,_,calls=setup(tmp_path)
        c.start_focus(600,'focus')
        c.poll(report(activity='focusing'))
        async def no_phone(*args,**kwargs): return {'ok':True,'using_phone':None}
        r.camera.check_phone=no_phone
        assert r.check_now()['ok']
        await r.task
        assert calls==[('center',)] and c.comment is None
        started=asyncio.Event()
        async def wait(**kwargs):
            started.set()
            await asyncio.Event().wait()
        c.attention_provider=wait
        assert r.check_now()['ok']
        task=r.task
        await started.wait()
        c.end_focus(False)
        await task
        assert not r.busy and c.comment is None
        assert not r.check_now()['ok']
    asyncio.run(scenario())


def test_disabled_focus_checks_never_call_camera_or_cloud(tmp_path):
    c,r,now,calls=setup(tmp_path)
    c.settings.focus_phone_checks=False
    c.start_focus(600,'focus')
    c.poll(report(activity='focusing'))
    now[0]+=300
    c.poll(report(activity='focusing'))
    assert not r.task and not calls


def observation(using=True,confidence='high',evidence='looking_at_held_phone',people=1):
    return {'people_count':people,'using_phone':using,'confidence':confidence,'evidence':evidence}


@pytest.mark.parametrize('bad',[observation(confidence='low'),observation(evidence='phone_on_desk'),observation(people=2)])
def test_phone_positive_requires_clear_active_use(bad):
    with pytest.raises(ValueError): PhoneUse.model_validate(bad)


def test_phone_requires_two_fresh_confirmations_and_cancels_on_interaction():
    async def scenario():
        camera=Camera(None)
        captures=[]
        observations=iter([observation(),observation()])
        async def capture(key): captures.append(key); return b'fake'
        async def inspect(image): return next(observations)
        camera.capture=capture
        camera.phone_inspector=inspect
        assert (await camera.check_phone('phone',delay=0))['using_phone'] is True
        assert len(captures)==2
        observations=iter([observation(),observation(using=None,confidence='uncertain',evidence='unclear')])
        assert (await camera.check_phone('uncertain',delay=0))['using_phone'] is None
        observations=iter([observation(using=False,evidence='phone_on_desk')])
        captures.clear()
        assert (await camera.check_phone('desk',delay=0))['using_phone'] is False
        assert len(captures)==1
        captures.clear()
        assert not (await camera.check_phone('cancel',valid=lambda:False,delay=0))['ok']
        assert not captures
    asyncio.run(scenario())


def test_arrival_http_poll_ack_and_audio_fetch_are_one_full_loop(tmp_path):
    import httpx
    from backend.actuators import Actuators
    from backend.app import create_app
    from tests.test_audio import TOKEN
    async def scenario():
        c,_,_,_=setup(tmp_path)
        c.settings.face_before_speech=False
        service=Actuators()
        app=create_app(TOKEN,companion=c,actuators=service,timer_store=c.timers)
        auth={'Authorization':'Bearer '+TOKEN}
        capabilities={'servo_enabled':True,'calibrated':True,'companion':report('arrival').model_dump()}
        async with httpx.AsyncClient(transport=httpx.ASGITransport(app=app),base_url='https://testserver') as client:
            await client.post('/actuators/poll',headers=auth,json=capabilities)
            task=c.routines.task
            await service.queued.wait()
            capabilities['companion']=report().model_dump()
            command=(await client.post('/actuators/poll',headers=auth,json=capabilities)).json()
            assert command['action']=='set_desk_light' and command['state']=='on'
            assert c.comment is None # No greeting before physical ACK.
            await client.post('/actuators/'+command['command_id']+'/ack',headers=auth,json={'status':'ok','error':'none'})
            await task
            context=(await client.post('/actuators/poll',headers=auth,json=capabilities)).json()['companion']
            assert context['unsolicited_speech'] and context['comment_id']
            path='/companion/comments/'+context['comment_id']
            response=await client.get(path,headers=auth)
            assert response.status_code==200 and response.content==b'\0\0'*100
            assert response.headers['x-audio-format']=='pcm_s16le_24000_mono'
            assert (await client.get(path,headers=auth)).status_code==410
    asyncio.run(scenario())


def test_phone_schema_is_enforced_in_cloud_request(monkeypatch):
    import json
    import httpx2
    from backend.camera import inspect_scene
    from tests.test_camera import scene_response,vision_client
    monkeypatch.setenv('OPENAI_API_KEY','sk-test-only')
    def handler(request):
        payload=json.loads(request.content)
        schema=payload['text']['format']['schema']
        assert set(schema['required'])=={'people_count','using_phone','confidence','evidence'}
        assert payload['store'] is False
        return httpx2.Response(200,json=scene_response(observation()))
    result=asyncio.run(inspect_scene(b'fake','Assess active phone use',phone=True,client_factory=vision_client(handler)))
    assert result['using_phone'] is True
