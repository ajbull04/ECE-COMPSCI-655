import ssl
import subprocess

import pytest

from scripts.setup_tls import setup
from scripts.pair_stackchan import configure


def test_certificate_reused_and_wrong_ip_refused(tmp_path):
    cert = setup(tmp_path / "tls", "127.0.0.1")
    original = cert.read_bytes()
    setup(tmp_path / "tls", "127.0.0.1")
    assert cert.read_bytes() == original
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(cert, cert.parent / "server.key")
    with pytest.raises(subprocess.CalledProcessError):
        setup(tmp_path / "tls", "127.0.0.2")


def test_audio_pairing_requires_tls_and_preserves_wifi(tmp_path):
    token = tmp_path / "token"
    token.write_text("unit-test-only-token-for-audio-pairing-1234\n")
    config = tmp_path / "sdkconfig"
    config.write_text('CONFIG_DESK_WIFI_SSID="TestNet"\nCONFIG_DESK_AUDIO_VOLUME=75\n')
    with pytest.raises(ValueError, match="requires --tls"):
        configure(config, token, "127.0.0.1", audio_echo=True)
    cert = setup(tmp_path / "tls", "127.0.0.1")
    configure(config, token, "127.0.0.1", tls=True, audio_echo=True, certificate=cert)
    result = config.read_text()
    assert 'CONFIG_DESK_WIFI_SSID="TestNet"' in result
    assert "CONFIG_DESK_AUDIO_VOLUME=75" in result
    assert "CONFIG_DESK_TLS_ENABLE=y" in result
    assert "CONFIG_DESK_AUDIO_ECHO_ENABLE=y" in result
    assert '"https://127.0.0.1:8443/audio/echo"' in result
