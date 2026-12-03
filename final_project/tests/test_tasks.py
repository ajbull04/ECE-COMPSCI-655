import asyncio
import httpx
import pytest
from backend.app import create_app
from backend.tasks import TaskStore
from backend.timers import TimerStore
from backend.timer_tools import TimerTools
from tests.test_audio import TOKEN

AUTH={'Authorization':'Bearer '+TOKEN}


def test_tasks_persist_deduplicate_and_delete_without_description_in_call_log(tmp_path):
    path=tmp_path/'tasks.db'
    store=TaskStore(path)
    first=store.change('remember','Finish the project report','call-1')
    assert first['ok']
    assert store.change('remember','Finish the project report','call-1')==first
    assert not store.change('remember','Another task','call-1')['ok']
    assert store.change('remember','finish the project report','call-2')['already_remembered']
    store=TaskStore(path)
    assert len(store.list_tasks()['tasks'])==1
    assert store.change('complete','report','call-3')['state']=='done'
    assert not store.list_tasks()['tasks']
    assert len(store.list_tasks(True)['tasks'])==1
    assert store.change('forget',first['task_id'],'call-4')['state']=='forgotten'
    assert not store.list_tasks(True)['tasks']
    with store.connect() as db:
        assert 'project' not in str([tuple(row) for row in db.execute('SELECT * FROM task_calls')])
    assert path.stat().st_mode & 0o777 == 0o600


def test_ambiguous_task_changes_never_pick_a_task(tmp_path):
    store=TaskStore(tmp_path/'tasks.db')
    store.change('remember','Read chapter one','a')
    store.change('remember','Read chapter two','b')
    for action in ('complete','forget'):
        result=store.change(action,'chapter',action)
        assert not result['ok'] and len(result['candidates'])==2
    assert len(store.list_tasks()['tasks'])==2
    assert not store.change('remember','   ','empty')['ok']


def test_task_mcp_and_https_routes_share_persistent_store(tmp_path):
    async def scenario():
        timers=TimerStore(tmp_path/'timers.db')
        tasks=TaskStore(tmp_path/'tasks.sqlite3')
        async with TimerTools(timers,tasks=tasks) as tools:
            names={item['name'] for item in tools.definitions}
            assert {'remember_task','list_tasks','complete_task','forget_task'}<=names
            assert not (await tools.call('remember_task',{'description':True},'bad'))['ok']
            assert (await tools.call('remember_task',{'description':'Submit homework'},'save'))['ok']
            assert len((await tools.call('list_tasks',{},'list'))['tasks'])==1
            assert (await tools.call('complete_task',{'task':'homework'},'done'))['ok']
        app=create_app(TOKEN,timer_store=timers)
        async with httpx.AsyncClient(transport=httpx.ASGITransport(app=app),base_url='https://testserver') as client:
            assert (await client.get('/tasks')).status_code==401
            assert (await client.get('http://testserver/tasks',headers=AUTH)).status_code==426
            response=await client.get('/tasks?include_completed=true',headers=AUTH)
            assert len(response.json()['tasks'])==1 and response.headers['cache-control']=='no-store'
            assert (await client.post('/tasks/forget',headers=AUTH,json={'task':'homework'})).json()['ok']
            assert not tasks.list_tasks(True)['tasks']
    asyncio.run(scenario())
