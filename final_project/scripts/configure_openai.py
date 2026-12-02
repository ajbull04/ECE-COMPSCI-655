"""Prompt on the Pi only; never include an API key in commands or chat."""
import getpass
import json
import os
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def load_openai_config(path, env):
    if path.exists():
        config = json.loads(path.read_text())
        for name in ("OPENAI_API_KEY", "DESK_OPENAI_MODEL"):
            value = config.get(name)
            if value:
                env.setdefault(name, value)
    return env


def main():
    key = getpass.getpass("OpenAI project API key (hidden; stored only on this computer): ").strip()
    if not key.startswith("sk-") or any(c.isspace() for c in key):
        raise SystemExit("Expected an OpenAI secret API key; nothing saved.")
    path = ROOT / ".openai.json"
    temporary = path.with_suffix(".tmp")
    fd = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    os.chmod(temporary, 0o600)
    with os.fdopen(fd, "w") as stream:
        json.dump({"OPENAI_API_KEY": key, "DESK_OPENAI_MODEL": "gpt-realtime-2.1-mini"}, stream)
        stream.write("\n")
    os.replace(temporary, path)
    print("Saved private .openai.json. Restart the TLS backend to load it. Key is not printed.")


if __name__ == "__main__":
    main()
