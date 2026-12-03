from pathlib import Path
import shutil
import stat
import subprocess

import pytest

from scripts.configure_presence import configure

ROOT = Path(__file__).resolve().parents[1]


def test_presence_policy_warmup_debounce_quiet_rearm_and_cooldown(tmp_path):
    compiler = shutil.which("cc")
    if not compiler:
        pytest.skip("Host C compiler required for native presence policy test")
    executable = tmp_path / "presence-policy-test"
    subprocess.run([compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-I", str(ROOT / "firmware/main"),
                    str(ROOT / "tests/presence_policy_test.c"), "-o", str(executable)],
                   check=True, capture_output=True)
    subprocess.run([str(executable)], check=True, capture_output=True)


def test_presence_config_preserves_other_hardware_and_credentials(tmp_path):
    path = tmp_path / "sdkconfig"
    original = ('CONFIG_DESK_AUDIO_ASSISTANT_ENABLE=y\nCONFIG_DESK_CAMERA_ENABLE=y\n'
                'CONFIG_DESK_HEAD_ENABLE=y\nCONFIG_DESK_LAMP_SERVO_ENABLE=y\n'
                'CONFIG_DESK_LAMP_REST_ANGLE=91\nCONFIG_DESK_WIFI_SSID="test-only"\n'
                'CONFIG_DESK_DEVICE_TOKEN="dummy-test-token-not-a-real-secret"\n')
    path.write_text(original + '# CONFIG_DESK_PRESENCE_ENABLE is not set\n')
    configure(path, idle=20)
    text = path.read_text()
    assert text.startswith(original)
    assert text.count("CONFIG_DESK_PRESENCE_ENABLE") == 1
    assert "CONFIG_DESK_PRESENCE_ENABLE=y" in text
    assert "CONFIG_DESK_PRESENCE_IDLE_SECONDS=20" in text
    assert stat.S_IMODE(path.stat().st_mode) == 0o600
    configure(path, enabled=False)
    assert path.read_text().startswith(original)
    assert "# CONFIG_DESK_PRESENCE_ENABLE is not set" in path.read_text()


@pytest.mark.parametrize("settings", [{"warmup": 0}, {"warmup": True},
    {"cooldown": 601}, {"idle": 9}, {"idle": 1.5}])
def test_presence_config_rejects_invalid_durations_without_writing(tmp_path, settings):
    path = tmp_path / "sdkconfig"
    original = "CONFIG_DESK_AUDIO_ASSISTANT_ENABLE=y\n"
    path.write_text(original)
    with pytest.raises(ValueError):
        configure(path, **settings)
    assert path.read_text() == original


def test_presence_enable_requires_voice_setup(tmp_path):
    path = tmp_path / "sdkconfig"
    path.write_text("CONFIG_DESK_UI_ENABLE=y\n")
    with pytest.raises(ValueError, match="assistant"):
        configure(path)
