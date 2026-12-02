"""Generate a Pi-local TLS identity; never transfer the server private key."""
import argparse
import ipaddress
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def setup(directory, host, replace=False):
    address = str(ipaddress.IPv4Address(host))
    directory.mkdir(mode=0o700, parents=True, exist_ok=True)
    os.chmod(directory, 0o700)
    certificate, key = directory / "server.crt", directory / "server.key"
    if certificate.exists() or key.exists():
        if not replace:
            if not (certificate.exists() and key.exists()):
                raise ValueError("Incomplete TLS identity; inspect .tls before using --replace")
            subprocess.run(["openssl", "x509", "-in", str(certificate), "-noout", "-checkip", address], check=True,
                           stdout=subprocess.DEVNULL)
            subprocess.run(["openssl", "x509", "-in", str(certificate), "-noout", "-checkend", "86400"], check=True,
                           stdout=subprocess.DEVNULL)
            return certificate
    with tempfile.TemporaryDirectory(dir=directory) as temp:
        temp = Path(temp)
        subprocess.run([
            "openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1",
            "-sha256", "-nodes", "-days", "365", "-subj", "/CN=desk-assistant",
            "-addext", f"subjectAltName=IP:{address},DNS:desk-assistant.local",
            "-addext", "basicConstraints=critical,CA:TRUE",
            "-addext", "keyUsage=critical,digitalSignature,keyCertSign",
            "-addext", "extendedKeyUsage=serverAuth",
            "-keyout", str(temp / "server.key"), "-out", str(temp / "server.crt"),
        ], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        os.chmod(temp / "server.key", 0o600)
        os.replace(temp / "server.key", key)
        os.replace(temp / "server.crt", certificate)
    return certificate


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", required=True, help="Pi's current IPv4 address")
    parser.add_argument("--replace", action="store_true", help="Rotate identity; requires re-pairing every client")
    args = parser.parse_args()
    try:
        path = setup(ROOT / ".tls", args.host, args.replace)
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        raise SystemExit(f"TLS setup failed: {exc}")
    print(f"TLS certificate ready: {path}")
    print("Private key stays in .tls/server.key on the Pi. Copy only server.crt to the Mac.")
