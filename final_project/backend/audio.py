"""Bounded authenticated HTTPS endpoints for PCM echo and cloud voice."""
import asyncio
import logging

from backend.timer_tools import TimerTools
from backend.voice import MAX_REPLY_BYTES, VoiceError, openai_reply

from fastapi import APIRouter, Depends, HTTPException, Request, Response

logger = logging.getLogger("uvicorn.error")
MAX_AUDIO_BYTES = 64000  # 2 seconds, 16 kHz, mono, signed 16-bit little-endian


async def read_pcm(request: Request):
    if request.url.scheme != "https":
        raise HTTPException(426, "Audio transfer requires HTTPS")
    if request.headers.get("content-type") != "application/octet-stream":
        raise HTTPException(415, "Expected application/octet-stream PCM")
    if request.headers.get("x-audio-format") != "pcm_s16le_16000_mono":
        raise HTTPException(422, "Expected pcm_s16le_16000_mono")
    declared_length = request.headers.get("content-length")
    if declared_length is not None:
        try:
            size = int(declared_length)
        except ValueError:
            raise HTTPException(400, "Invalid content length")
        if size < 0 or size > MAX_AUDIO_BYTES:
            raise HTTPException(413, "Audio clip exceeds two-second limit")

    async def collect():
        body = bytearray()
        async for chunk in request.stream():
            if len(body) + len(chunk) > MAX_AUDIO_BYTES:
                raise HTTPException(413, "Audio clip exceeds two-second limit")
            body.extend(chunk)
        return bytes(body)

    try:
        pcm = await asyncio.wait_for(collect(), timeout=10)
    except asyncio.TimeoutError:
        raise HTTPException(408, "Audio upload timed out")
    if not pcm or len(pcm) % 2:
        raise HTTPException(422, "Expected complete 16-bit PCM samples")
    return pcm


def audio_router(require_token, voice_provider=None, timer_store=None, actuators=None, camera=None, companion=None):
    router = APIRouter()
    busy = asyncio.Lock()

    @router.post("/audio/echo", dependencies=[Depends(require_token)])
    async def echo(request: Request):
        pcm = await read_pcm(request)
        logger.info("AUDIO ECHO: received %d bytes (%d ms); returning PCM", len(pcm), len(pcm) // 32)
        return Response(pcm, media_type="application/octet-stream", headers={
            "X-Audio-Format": "pcm_s16le_16000_mono", "Cache-Control": "no-store",
        })

    @router.post("/audio/assistant", dependencies=[Depends(require_token)])
    async def assistant(request: Request):
        pcm = await read_pcm(request)
        if len(pcm) < 3200:
            raise HTTPException(422, "Hold the screen for at least 100 ms")
        if companion is not None:
            companion.interact()
        if busy.locked():
            raise HTTPException(429, "Assistant is busy; try again after the current reply")
        async with busy:
            try:
                async def generate():
                    if voice_provider:
                        return await voice_provider(pcm)
                    async with TimerTools(timer_store, actuators=actuators, camera=camera, companion=companion) as tools:
                        return await openai_reply(pcm, tools=tools,
                            personality=companion.settings.model_dump() if companion else None)

                reply = await asyncio.wait_for(generate(), timeout=155)
                if not reply or len(reply) % 2 or len(reply) > MAX_REPLY_BYTES:
                    raise VoiceError("Invalid voice reply length")
            except VoiceError as exc:
                logger.warning("AI VOICE FAILED: %s", exc)
                raise HTTPException(502, str(exc)) from None
            except TimeoutError:
                raise HTTPException(504, "AI voice request timed out") from None
            except Exception:
                logger.warning("AI VOICE FAILED: unexpected provider failure")
                raise HTTPException(502, "AI voice request failed") from None
        logger.info("AI VOICE COMPLETE: input=%d bytes, reply=%d bytes", len(pcm), len(reply))
        return Response(reply, media_type="application/octet-stream", headers={
            "X-Audio-Format": "pcm_s16le_24000_mono", "Cache-Control": "no-store",
        })

    return router
