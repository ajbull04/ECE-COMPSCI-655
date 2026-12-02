"""One push-to-talk exchange over OpenAI's GA Realtime WebSocket API.

No API key on the robot; no recordings or transcripts written to disk. Each
request opens a fresh session, so conversation memory and tools aren't enabled.
"""
import asyncio
import base64
import json
import os
import struct
from urllib.parse import urlencode

from websockets.asyncio.client import connect
from websockets.exceptions import InvalidStatus

MAX_REPLY_BYTES = 24000 * 2 * 30


class VoiceError(Exception):
    """Safe message suitable for a device response or backend log."""


def provider_error(error):
    """Use only known diagnostic identifiers; messages may echo private input."""
    hints = {
        "invalid_api_key": "check the saved API key",
        "model_not_found": "check the configured model and project access",
        "invalid_model": "check the configured model and project access",
        "insufficient_quota": "check API billing and project quota",
        "rate_limit_exceeded": "wait, then check project rate limits",
        "permission_denied": "check project permissions",
        "invalid_request_error": "check the Realtime request schema",
        "invalid_value": "check the Realtime request field value",
        "unknown_parameter": "check the Realtime request schema",
        "unsupported_parameter": "check model support for the request field",
        "unsupported_value": "check model support for the request value",
        "invalid_parameter": "check the Realtime request field",
    }
    error = error if isinstance(error, dict) else {}
    code = error.get("code")
    if code not in hints:
        code = error.get("type")
    if code not in hints:
        return "unclassified provider error (raw message withheld)"
    param = error.get("param")
    safe_params = {
        "model", "session.type", "session.output_modalities", "session.audio",
        "session.audio.input", "session.audio.input.format", "session.audio.input.format.rate",
        "session.audio.input.turn_detection", "session.audio.output", "session.audio.output.format",
        "session.audio.output.format.rate", "session.audio.output.voice", "response.output_modalities",
    }
    field = f", field={param}" if isinstance(param, str) and param in safe_params else ""
    return f"{code}{field}; {hints[code]}"


def pcm_16_to_24(pcm):
    """Linear interpolation of our bounded 16 kHz mono recording to 24 kHz."""
    samples = struct.unpack(f"<{len(pcm) // 2}h", pcm)
    output = []
    for i in range(len(samples) * 3 // 2):
        index, fraction = divmod(i * 2, 3)
        left = samples[index]
        right = samples[min(index + 1, len(samples) - 1)]
        output.append((left * (3 - fraction) + right * fraction) // 3)
    return struct.pack(f"<{len(output)}h", *output)


async def openai_reply(pcm, *, connector=connect):
    key = os.environ.get("OPENAI_API_KEY", "").strip()
    if not key:
        raise VoiceError("OpenAI is not configured; run scripts/configure_openai.py on the Pi")
    model = os.environ.get("DESK_OPENAI_MODEL", "gpt-realtime-2.1-mini")
    url = "wss://api.openai.com/v1/realtime?" + urlencode({"model": model})
    try:
        async with asyncio.timeout(75):
            async with connector(url, additional_headers={"Authorization": f"Bearer {key}"},
                                 open_timeout=15, max_size=2**22, max_queue=8) as socket:
                async def send(event):
                    await socket.send(json.dumps(event))

                async def receive():
                    event = json.loads(await socket.recv())
                    if event.get("type") == "error":
                        # Never log the provider's raw event: it may contain user input.
                        raise VoiceError("OpenAI rejected the request: " + provider_error(event.get("error")))
                    return event

                while (await receive()).get("type") != "session.created":
                    pass
                await send({"type": "session.update", "session": {
                    "type": "realtime", "output_modalities": ["audio"],
                    "instructions": (
                        "You are a friendly AI desk assistant. Reply in one short sentence, "
                        "at most 25 words, in English. Your voice is AI-generated. "
                        "You have no connected tools or physical controls yet. Never claim "
                        "to set an alarm, change lights, see the room, or perform an action. "
                        "If the recording is unclear, ask the user to repeat it."
                    ),
                    "audio": {
                        "input": {"format": {"type": "audio/pcm", "rate": 24000},
                                  "turn_detection": None},
                        "output": {"format": {"type": "audio/pcm", "rate": 24000},
                                   "voice": "marin"},
                    },
                }})
                while (await receive()).get("type") != "session.updated":
                    pass
                await send({"type": "input_audio_buffer.append",
                            "audio": base64.b64encode(pcm_16_to_24(pcm)).decode("ascii")})
                await send({"type": "input_audio_buffer.commit"})
                await send({"type": "response.create", "response": {"output_modalities": ["audio"]}})
                reply = bytearray()
                while True:
                    event = await receive()
                    if event.get("type") == "response.output_audio.delta":
                        chunk = base64.b64decode(event["delta"], validate=True)
                        if len(reply) + len(chunk) > MAX_REPLY_BYTES:
                            raise VoiceError("AI reply exceeded the 30-second limit")
                        reply.extend(chunk)
                    elif event.get("type") == "response.done":
                        if event.get("response", {}).get("status") != "completed":
                            details = event.get("response", {}).get("status_details") or {}
                            raise VoiceError("OpenAI did not complete the voice reply: " +
                                             provider_error(details.get("error")))
                        if not reply or len(reply) % 2:
                            raise VoiceError("OpenAI returned no playable audio")
                        return bytes(reply)
    except VoiceError:
        raise
    except TimeoutError:
        raise VoiceError("OpenAI voice request timed out; try again") from None
    except InvalidStatus as exc:
        status = exc.response.status_code
        hint = {401: "check the saved API key", 403: "check project/model permissions",
                404: "check the configured model", 429: "check API quota, billing, and rate limits"}.get(
                    status, "check OpenAI service availability and Pi internet")
        raise VoiceError(f"OpenAI WebSocket handshake HTTP {status}; {hint}") from None
    except Exception as exc:
        # Class names distinguish DNS/TLS/socket/protocol failures; never log str(exc).
        raise VoiceError(f"OpenAI connection failed ({type(exc).__name__}); "
                         "check Pi internet and API configuration") from None
