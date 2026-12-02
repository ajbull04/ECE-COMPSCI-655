import stat

import pytest

from scripts.run_backend import load_or_create_token
from scripts.pair_stackchan import configure


def test_pairing_token_survives_restart_and_is_private(tmp_path):
    path = tmp_path / ".device-token"
    first = load_or_create_token(path)
    assert len(first) >= 24
    assert load_or_create_token(path) == first
    assert stat.S_IMODE(path.stat().st_mode) == 0o600


def test_invalid_token_is_not_silently_replaced(tmp_path):
    path = tmp_path / ".device-token"
    path.write_text("invalid\n")
    with pytest.raises(ValueError, match="Invalid pairing"):
        load_or_create_token(path)
    assert path.read_text() == "invalid\n"


def test_firmware_pairing_preserves_wifi_and_replaces_previous_token(tmp_path):
    path = tmp_path / "sdkconfig"
    path.write_text('CONFIG_DESK_WIFI_SSID="TestNet"\nCONFIG_DESK_WIFI_PASSWORD="sample-only"\n'
                    '# CONFIG_DESK_DEVICE_LINK_ENABLE is not set\n'
                    'CONFIG_DESK_DEVICE_TOKEN="previous-dummy-token"\n'
                    'CONFIG_PARTITION_TABLE_SINGLE_APP=y\n')
    token_path = tmp_path / "token"
    token_path.write_text("test-pairing-token-for-unit-test-1234\n")
    configure(path, token_path, "172.28.103.33")
    text = path.read_text()
    assert 'CONFIG_DESK_WIFI_SSID="TestNet"' in text
    assert 'CONFIG_DESK_WIFI_PASSWORD="sample-only"' in text
    assert text.count("CONFIG_DESK_DEVICE_TOKEN=") == 1
    assert "previous-dummy-token" not in text
    assert "CONFIG_DESK_DEVICE_LINK_ENABLE=y" in text
    assert "CONFIG_PARTITION_TABLE_SINGLE_APP_LARGE=y" in text
    assert stat.S_IMODE(path.stat().st_mode) == 0o600
