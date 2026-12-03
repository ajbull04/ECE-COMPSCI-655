import asyncio
import base64
from datetime import datetime, timezone
import json
from pathlib import Path
import shutil
import stat
import subprocess

import httpx
import pytest
from pydantic import ValidationError

from backend.actuators import Actuators
from backend.app import create_app
from backend.companion import Companion, CompanionReport, Settings
from backend.timer_tools import TimerTools
from backend.timers import TimerStore
from backend.voice import openai_reply
from scripts.configure_companion import configure
from tests.test_audio import TOKEN
from tests.test_voice import FakeSocket

ROOT = Path(__file__).resolve().parents[1]
AUTH = {"Authorization": "Bearer " + TOKEN}


def report(name=None, seq=1, *, activity="idle", age=0):
    return CompanionReport(boot_id="abcdef12", activity=activity,
        events=[] if name is None else [{"seq": seq, "name": name, "age_ms": age}])


def policy(tmp_path, provider=None, random_value=lambda: 0):
    now = [datetime(2026, 12, 2, 17, tzinfo=timezone.utc).timestamp()] # Noon New York.
    store = TimerStore(tmp_path / "timers.db", clock=lambda: now[0])
    service = Companion(store, path=tmp_path / "companion.json", clock=lambda: now[0],
                        line_provider=provider, random_value=random_value)
    service.last_interaction = now[0] - 120
    return service, now, store


def test_periodic_polls_and_status_never_call_cloud(tmp_path):
    async def scenario():
        calls = []
        async def provider(context):
            calls.append(context)
            return b"\0\0" * 100
        p, now, _ = policy(tmp_path, provider)
        for _ in range(100):
            p.poll(report())
            p.status()
            now[0] += 1
        await asyncio.sleep(0)
        assert not calls and p.generating is None
    asyncio.run(scenario())


@pytest.mark.parametrize("blocked", ["quiet", "talk_zero", "focus", "quiet_hours", "busy", "old_interaction",
                                     "no_interaction", "cooldown", "dismissed", "random_skip"])
def test_speech_gates_run_before_provider_is_called(tmp_path, blocked):
    async def scenario():
        async def provider(context):
            pytest.fail("A blocked initiative contacted AI")
        p, now, _ = policy(tmp_path, provider)
        activity = "idle"
        if blocked == "quiet": p.preset("quiet")
        if blocked == "talk_zero": p.configure({**p.settings.model_dump(), "talkativeness": 0})
        if blocked == "focus": p.start_focus(300, "focus")
        if blocked == "quiet_hours": p.configure({**p.settings.model_dump(), "quiet_start": 12, "quiet_end": 13})
        if blocked == "busy": activity = "listening"
        if blocked == "old_interaction": p.last_interaction = now[0] - 901
        if blocked == "no_interaction": p.last_interaction = 0
        if blocked == "cooldown": p.last_attempt = now[0]
        if blocked == "dismissed": p.dismiss()
        if blocked == "random_skip": p.random_value = lambda: 0.99
        p.poll(report("idle_opportunity", activity=activity))
        await asyncio.sleep(0)
        assert p.generating is None and p.comment is None
    asyncio.run(scenario())


def test_eligible_comment_is_generated_once_delivered_once_and_ignored_backoff_applies(tmp_path):
    async def scenario():
        calls = []
        pcm = b"\0\0" * 100
        async def provider(context):
            calls.append(context)
            return pcm
        p, now, _ = policy(tmp_path, provider)
        p.poll(report("idle_opportunity"))
        await p.generating
        assert len(calls) == 1
        data = p.poll(report("idle_opportunity")) # Same event cannot call twice; ready audio offered once.
        comment_id = data["comment_id"]
        assert comment_id and data["comment_ttl_ms"] > 0
        assert p.poll(report())["comment_id"] is None
        assert p.take_comment("wrong") is None
        assert p.take_comment(comment_id) == pcm
        assert p.take_comment(comment_id) is None
        p.poll(report("speech_played", 2))
        assert p.last_speech == now[0] and p.awaiting_until == now[0] + 30
        now[0] += 31
        p.status()
        assert p.misses == 1 and p.awaiting_until == 0
        p.last_seen = now[0]
        p.last_interaction = now[0] - 120
        assert not p.speech_eligible()
        assert len(calls) == 1
        p.interact()
        assert p.misses == 0
    asyncio.run(scenario())


@pytest.mark.parametrize("change", ["quiet", "focus", "busy", "expired", "dismiss"])
def test_comment_is_dropped_when_context_or_moment_changes(tmp_path, change):
    async def scenario():
        async def provider(context): return b"\0\0" * 100
        p, now, _ = policy(tmp_path, provider)
        p.poll(report("idle_opportunity"))
        await p.generating
        assert p.comment
        if change == "quiet": p.preset("quiet")
        if change == "focus": p.start_focus(60, "focus")
        if change == "busy": p.poll(report(activity="speaking"))
        if change == "expired": now[0] += 13
        if change == "dismiss": p.dismiss()
        assert p.poll(report())["comment_id"] is None
        assert p.comment is None
    asyncio.run(scenario())


def test_inflight_generation_cancelled_and_late_or_failed_results_never_play(tmp_path, caplog):
    async def scenario():
        started = asyncio.Event()
        async def slow(context):
            started.set()
            await asyncio.Event().wait()
        p, now, _ = policy(tmp_path, slow)
        p.poll(report("idle_opportunity"))
        task = p.generating
        await started.wait()
        p.preset("quiet")
        await task
        assert p.comment is None and p.generating is None
        p.preset("companion")
        p.last_attempt = 0
        async def late(context):
            now[0] += 9
            return b"\0\0" * 100
        p.line_provider = late
        p.poll(report("idle_opportunity", 2))
        await p.generating
        assert p.comment is None
        p.last_attempt = 0
        async def fail(context): raise RuntimeError("SECRET")
        p.line_provider = fail
        p.poll(report("idle_opportunity", 3))
        await p.generating
        assert p.comment is None and "SECRET" not in caplog.text
    asyncio.run(scenario())


def test_settings_persist_independent_axes_and_quiet_hours_across_midnight(tmp_path):
    p, now, store = policy(tmp_path)
    p.preset("quiet")
    assert p.settings.playfulness > 0 and p.settings.talkativeness == 0
    p.configure({**p.settings.model_dump(), "playfulness": 0.9, "talkativeness": 0.8})
    assert p.settings.preset == "quiet" and not p.speech_eligible()
    assert stat.S_IMODE(p.path.stat().st_mode) == 0o600
    restored = Companion(store, path=p.path, clock=lambda: now[0])
    assert restored.settings.playfulness == 0.9 and restored.settings.talkativeness == 0.8
    for hour, expected in ((3, True), (12, False), (23, True)):
        now[0] = datetime(2026, 12, 2, hour + 5 if hour < 19 else hour - 19,
                          tzinfo=timezone.utc).timestamp()
        assert restored.quiet() is expected


def test_focus_survives_restart_alarms_ignore_quiet_and_manual_end_cancels_only_focus_timer(tmp_path):
    p, now, store = policy(tmp_path)
    unrelated = store.set_timer(300, "unrelated")
    p.preset("quiet")
    assert p.start_focus(10, "focus")["ok"]
    focus_id = p.focus["timer_id"]
    restored = Companion(store, path=p.path, clock=lambda: now[0])
    assert restored.focus_status()["focus_active"]
    now[0] += 11
    assert restored.status()["focus_active"] is False
    assert store.next_alarm()["alarm_id"] == focus_id
    store.acknowledge(focus_id)
    assert restored.start_focus(60, "another")["ok"]
    assert restored.end_focus(completed=False)["ok"]
    assert restored.pending_cue is None or restored.pending_cue["expression"] != "delighted"
    assert [t["timer_id"] for t in store.list_timers()["timers"]] == [unrelated["timer_id"]]


def test_expressions_preserve_activity_drop_for_alarm_and_expire_without_replay(tmp_path):
    p, now, _ = policy(tmp_path)
    p.cue("curious")
    result = p.poll(report(activity="listening"))
    assert result["cue"]["expression"] == "curious"
    assert p.activity == "listening" and p.focus is None
    assert p.poll(report())["cue"] is None
    p.cue("delighted")
    assert p.poll(report(activity="alarm"))["cue"] is None
    assert p.poll(report())["cue"] is None
    p.cue("playful")
    now[0] += 6
    assert p.poll(report())["cue"] is None


def test_nfc_events_are_deduplicated_and_old_events_do_not_start_late_focus(tmp_path):
    p, now, store = policy(tmp_path)
    p.configure({**p.settings.model_dump(), "nfc_action": "toggle_focus"})
    p.poll(report("nfc"))
    assert p.focus
    timer_id = p.focus["timer_id"]
    p.poll(report("nfc"))
    assert p.focus["timer_id"] == timer_id
    assert p.poll(report("nfc", 2))["cue"]["expression"] == "delighted"
    assert p.focus is None
    p.poll(report("nfc", 3, age=6000))
    assert p.focus is None
    assert not store.list_timers()["timers"]


def test_delayed_played_ack_does_not_misclassify_later_engagement(tmp_path):
    p, now, _ = policy(tmp_path)
    p.last_interaction = now[0] - 2
    p.poll(report("speech_played", age=10000))
    assert p.last_speech == now[0] - 10 and p.awaiting_until == 0


@pytest.mark.parametrize("data", [{"playfulness": True}, {"talkativeness": 1.1}, {"timezone": "not/a/zone"},
                                  {"quiet_start": -1}, {"movement": "yes"}, {"preset": "wild"}])
def test_invalid_settings_rejected(data):
    with pytest.raises(ValidationError): Settings(**data)


def test_https_routes_mcp_validation_and_legacy_firmware_compatibility(tmp_path):
    async def scenario():
        p, now, store = policy(tmp_path)
        service = Actuators()
        app = create_app(TOKEN, actuators=service, timer_store=store, companion=p)
        async with httpx.AsyncClient(transport=httpx.ASGITransport(app=app), base_url="https://testserver") as client:
            assert (await client.get("/companion/status")).status_code == 401
            assert (await client.get("http://testserver/companion/status", headers=AUTH)).status_code == 426
            caps = {"servo_enabled": False, "calibrated": False}
            assert (await client.post("/actuators/poll", headers=AUTH, json=caps)).json() == {"command_id": None}
            caps["companion"] = report().model_dump()
            context = (await client.post("/actuators/poll", headers=AUTH, json=caps)).json()["companion"]
            assert context["preset"] == "companion" and not context["movement"]
            assert (await client.post("/companion/cue", headers=AUTH, json={"expression": "unsafe"})).status_code == 422
            assert (await client.post("/companion/focus", headers=AUTH, json={"duration_seconds": True})).status_code == 422
            await client.post("/companion/preset/quiet", headers=AUTH, json={})
            await client.post("/companion/focus", headers=AUTH, json={"duration_seconds": 1})
            now[0] += 2
            alarm = (await client.get("/alarms/next", headers=AUTH)).json()
            assert alarm["alarm_id"] and alarm["focus_complete"] is True
            now[0] += 20
            late = (await client.get("/alarms/next", headers=AUTH)).json()
            assert late["alarm_id"] == alarm["alarm_id"] and "focus_complete" not in late
        async with TimerTools(store, companion=p) as tools:
            assert not (await tools.call("start_focus_session", {"duration_seconds": True}, "bad"))["ok"]
            assert not (await tools.call("show_expression", {"expression": "unsafe"}, "bad"))["ok"]
            assert (await tools.call("show_expression", {"expression": "playful"}, "play"))["ok"]
            assert (await tools.call("set_personality", {"preset": "quiet"}, "quiet"))["ok"]
            assert (await tools.call("get_companion_status", {}, "status"))["settings"]["preset"] == "quiet"
            assert (await tools.call("dismiss_companion", {}, "dismiss"))["ok"]
        assert service.current is None and not service.queued.is_set()
    asyncio.run(scenario())


def test_text_initiative_uses_realtime_text_input_without_recording_or_tools(monkeypatch):
    monkeypatch.setenv("OPENAI_API_KEY", "sk-unit-test-placeholder")
    pcm = b"\0\0" * 100
    socket = FakeSocket([{"type": "session.created"}, {"type": "session.updated"},
        {"type": "response.output_audio.delta", "delta": base64.b64encode(pcm).decode()},
        {"type": "response.done", "response": {"status": "completed"}}])
    result = asyncio.run(openai_reply(b"", text_prompt="One warm line.", connector=lambda *a, **k: socket))
    assert result == pcm
    assert [e["type"] for e in socket.sent] == ["session.update", "conversation.item.create", "response.create"]
    assert socket.sent[1]["item"]["content"] == [{"type": "input_text", "text": "One warm line."}]
    assert "tools" not in socket.sent[0]["session"]


def test_comment_download_is_authenticated_uncached_and_never_replayed(tmp_path):
    async def scenario():
        pcm = b"\0\0" * 100
        async def provider(context): return pcm
        p, now, store = policy(tmp_path, provider)
        p.poll(report("idle_opportunity"))
        await p.generating
        offered = p.poll(report())
        url = "/companion/comments/" + offered["comment_id"]
        app = create_app(TOKEN, timer_store=store, companion=p)
        async with httpx.AsyncClient(transport=httpx.ASGITransport(app=app), base_url="https://testserver") as client:
            assert (await client.get(url)).status_code == 401
            assert (await client.get("http://testserver" + url, headers=AUTH)).status_code == 426
            response = await client.get(url, headers=AUTH)
            assert response.content == pcm
            assert response.headers["cache-control"] == "no-store"
            assert response.headers["x-audio-format"] == "pcm_s16le_24000_mono"
            assert (await client.get(url, headers=AUTH)).status_code == 410
    asyncio.run(scenario())


def test_capabilities_expire_and_expressions_are_not_accepted_as_activity(tmp_path):
    p, now, _ = policy(tmp_path)
    r = report().model_copy(update={"leds_available": True, "nfc_available": True})
    p.poll(r)
    assert p.status()["device_capabilities"]["leds_available"] is True
    assert p.status()["device_capabilities"]["gestures_available"] is False
    now[0] += 11
    assert not p.status()["device_connected"]
    assert p.status()["device_capabilities"] is None
    with pytest.raises(ValidationError):
        CompanionReport(boot_id="abcdef12", activity="curious")


def test_demo_expires_after_ten_minutes_and_survives_restart_with_same_deadline(tmp_path):
    p, now, store = policy(tmp_path)
    p.set_activity("demo")
    deadline=p.demo_until
    assert p.status()["demo_remaining_seconds"]==600
    assert p.speech_cooldown()==30
    restored=Companion(store,path=p.path,clock=lambda:now[0])
    assert restored.demo_until==deadline
    now[0]+=601
    assert restored.status()["settings"]["activity_level"]=="normal"
    assert restored.status()["demo_remaining_seconds"]==0
    assert restored.speech_cooldown()==1800
    restored.set_activity("demo")
    assert restored.status()["demo_remaining_seconds"]==600
    restored.set_activity("lively")
    assert restored.speech_cooldown()==120 and restored.demo_until==0


def test_faster_profiles_raise_chance_but_do_not_bypass_speech_gates(tmp_path):
    async def scenario():
        calls=[]
        async def provider(context):
            calls.append(context)
            return b"\0\0"*100
        p,now,_=policy(tmp_path,provider,random_value=lambda:0.9)
        p.configure({**p.settings.model_dump(),"playfulness":1,"talkativeness":1})
        p.poll(report("idle_opportunity",1))
        assert p.generating is None # Normal max speech chance is still 20%.
        p.set_activity("demo")
        p.last_interaction=now[0]-6
        p.poll(report("idle_opportunity",2))
        await p.generating
        assert len(calls)==1
        p.dismiss()
        p.poll(report("idle_opportunity",3))
        assert p.generating is None and p.comment is None
        assert p.suppressed_until>now[0]
        p.suppressed_until=0
        p.last_attempt=0
        p.preset("quiet")
        p.poll(report("idle_opportunity",4))
        assert p.generating is None
        p.preset("chatty")
        p.start_focus(60,"focused")
        p.poll(report("idle_opportunity",5))
        assert p.generating is None and len(calls)==1
    asyncio.run(scenario())


def test_demo_cooldown_and_ignored_backoff_remain_enforced(tmp_path):
    p,now,_=policy(tmp_path)
    p.set_activity("demo")
    p.last_attempt=now[0]-20
    p.last_seen=now[0]
    assert not p.speech_eligible()
    now[0]+=11
    p.last_seen=now[0]
    assert p.speech_eligible()
    p.misses=1
    assert not p.speech_eligible()


def test_config_helper_preserves_hardware_and_requires_tested_head(tmp_path):
    path = tmp_path / "sdkconfig"
    original = ('CONFIG_DESK_AUDIO_ASSISTANT_ENABLE=y\nCONFIG_DESK_LAMP_SERVO_ENABLE=y\n'
        'CONFIG_DESK_LAMP_REST_ANGLE=91\nCONFIG_DESK_PRESENCE_ENABLE=y\n'
        'CONFIG_DESK_DEVICE_TOKEN="dummy-unit-test-token"\nCONFIG_DESK_AUDIO_VOLUME=75\n')
    path.write_text(original)
    with pytest.raises(ValueError, match="head motion"): configure(path, gestures=True)
    assert path.read_text() == original
    configure(path)
    assert path.read_text().startswith(original)
    assert "# CONFIG_DESK_COMPANION_GESTURES_ENABLE is not set" in path.read_text()
    assert stat.S_IMODE(path.stat().st_mode) == 0o600
    path.write_text(path.read_text() + "CONFIG_DESK_HEAD_ENABLE=y\n")
    configure(path, gestures=True, nfc=True)
    assert "CONFIG_DESK_COMPANION_GESTURES_ENABLE=y" in path.read_text()
    assert "CONFIG_DESK_COMPANION_NFC_ENABLE=y" in path.read_text()


def test_native_gesture_bounds_are_relative_clamped_and_reject_unsafe_inputs(tmp_path):
    compiler = shutil.which("cc")
    if not compiler: pytest.skip("Host C compiler required")
    executable = tmp_path / "companion-policy-test"
    subprocess.run([compiler, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "firmware/main"),
                    str(ROOT / "tests/companion_policy_test.c"), "-o", str(executable)], check=True, capture_output=True)
    subprocess.run([str(executable)], check=True, capture_output=True)


def test_wide_look_settings_are_opt_in_bounded_and_sent_to_device(tmp_path):
    p, _, _ = policy(tmp_path)
    assert not p.settings.wide_looks
    p.configure({**p.settings.model_dump(), "movement": True, "wide_looks": True, "look_angle": 75})
    context = p.poll(report())
    assert context["wide_looks"] is True and context["look_angle"] == 75
    loaded, _, _ = policy(tmp_path)
    assert loaded.settings.wide_looks and loaded.settings.look_angle == 75
    for invalid in (9, 76, True, 45.5):
        with pytest.raises(ValidationError):
            Settings(look_angle=invalid)


def test_optional_speech_requires_centered_person_before_generation(tmp_path):
    async def scenario():
        calls = []
        async def provider(context):
            calls.append("speech")
            return b"\0\0" * 100
        p, now, _ = policy(tmp_path, provider)
        async def attention(**kwargs):
            assert kwargs["initiative"] and kwargs["valid"]()
            calls.append("camera")
            return {"centered": False}
        p.attention_provider = attention
        p.settings.movement = True
        p.poll(report("idle_opportunity"))
        await p.generating
        assert calls == ["camera"] and p.comment is None and not p.seeking
        p.last_attempt = 0
        async def centered(**kwargs):
            calls.append("camera")
            now[0] += 20
            p.last_seen = now[0]
            return {"centered": True}
        p.attention_provider = centered
        p.poll(report("idle_opportunity", seq=2))
        await p.generating
        assert calls == ["camera", "camera", "speech"]
        assert p.comment is not None and p.comment["expires"] == now[0] + 12
        context = p.poll(report())
        assert context["attention_busy"] and not p.seeking
    asyncio.run(scenario())


def test_touch_cancels_attention_and_prevents_optional_speech(tmp_path):
    async def scenario():
        calls = []
        started = asyncio.Event()
        async def provider(context):
            calls.append("speech")
            return b"\0\0" * 100
        async def attention(**kwargs):
            started.set()
            await asyncio.Event().wait()
        p, _, _ = policy(tmp_path, provider)
        p.attention_provider = attention
        p.settings.movement = True
        p.poll(report("idle_opportunity"))
        task = p.generating
        await started.wait()
        assert p.seeking and p.poll(report())["attention_busy"]
        p.poll(report("tap", seq=2))
        await task
        assert not calls and not p.seeking and p.comment is None and p.generating is None
    asyncio.run(scenario())


def test_automatic_camera_attention_respects_movement_permission(tmp_path):
    async def scenario():
        async def forbidden(*args, **kwargs):
            pytest.fail("Movement-disabled optional speech must not invoke camera or speech")
        p, _, _ = policy(tmp_path, forbidden)
        p.attention_provider=forbidden
        p.poll(report("idle_opportunity"))
        await p.generating
        assert p.comment is None and not p.seeking
    asyncio.run(scenario())


def test_manual_camera_work_suppresses_idle_motion_in_device_context(tmp_path):
    p, _, _ = policy(tmp_path)
    p.camera_busy = lambda: True
    assert p.poll(report())["attention_busy"]
    assert p.status()["finding_person"]
    p.camera_busy = lambda: False
    assert not p.poll(report())["attention_busy"]
