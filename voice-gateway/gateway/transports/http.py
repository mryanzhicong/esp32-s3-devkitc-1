"""HTTP v1: one request per turn, the reply as a mono PCM16 WAV."""

import asyncio
import base64
import json

from fastapi import Request
from fastapi.responses import Response

from .. import timing
from ..audio import parse_wav, pcm_wav
from ..errors import GatewayError, identity

MAX_BODY = 3 * 1024 * 1024
STT_FRAME = 3200


def encoded(text: str) -> str:
    return base64.b64encode(text.encode("utf-8")).decode("ascii")


async def read_body(request: Request, content_type: str) -> bytes:
    actual = request.headers.get("content-type", "").split(";", 1)[0].strip().lower()
    if actual != content_type:
        raise GatewayError("CONTENT_TYPE", f"Content-Type must be {content_type}", 415)
    try:
        declared = int(request.headers.get("content-length", "0"))
    except ValueError:
        raise GatewayError("PROTOCOL", "Invalid Content-Length", 400) from None
    if declared < 0:
        raise GatewayError("PROTOCOL", "Invalid Content-Length", 400)
    if declared > MAX_BODY:
        raise GatewayError("BODY_LIMIT", "Request body is too large", 413)
    data = bytearray()
    async for chunk in request.stream():
        if len(data) + len(chunk) > MAX_BODY:
            raise GatewayError("BODY_LIMIT", "Request body is too large", 413)
        data.extend(chunk)
    return bytes(data)


async def frames(pcm: bytes):
    for offset in range(0, len(pcm), STT_FRAME):
        yield pcm[offset:offset + STT_FRAME]


async def nothing():
    pass


def register(app, runtime, settings):
    server, assistant = settings.server, settings.assistant

    async def process(request, identifier, *, recording=None, text=None):
        pipeline = request.app.state.pipelines["http"]
        with timing.turn(timing.Timeline("http", pipeline.routes)):
            async with asyncio.timeout(server["turn_timeout_seconds"]):
                async with runtime.reserve(identifier, wait_for_session=True) as session:
                    if recording is not None:
                        rate, pcm = recording
                        text = await pipeline.recognize(rate, frames(pcm), nothing)
                    audio = bytearray()

                    async def collect(chunk: bytes):
                        audio.extend(chunk)

                    reply = await pipeline.respond(session.history, text, collect)
                    session.commit(text, reply, assistant["history_turns"])
                    return text, reply, pcm_wav(pipeline.sample_rate, bytes(audio))

    @app.post("/v1/turn")
    async def voice_turn(request: Request):
        identifier = identity(request.headers, server["device_token"])
        recording = parse_wav(await read_body(request, "audio/wav"), max_seconds=server["max_record_seconds"])
        transcript, reply, audio = await process(request, identifier, recording=recording)
        return Response(audio, media_type="audio/wav", headers={
            "X-Transcript-Base64": encoded(transcript), "X-Reply-Base64": encoded(reply),
        })

    @app.post("/v1/text-turn")
    async def text_turn(request: Request):
        identifier = identity(request.headers, server["device_token"])
        raw = await read_body(request, "application/json")
        try:
            payload = json.loads(raw)
        except (ValueError, UnicodeDecodeError):
            raise GatewayError("PROTOCOL", "Invalid JSON body", 422) from None
        text = payload.get("text") if isinstance(payload, dict) else None
        if not isinstance(text, str) or not text.strip() or len(text) > 4000:
            raise GatewayError("PROTOCOL", "text must contain 1-4000 characters", 422)
        _, reply, audio = await process(request, identifier, text=text.strip())
        return Response(audio, media_type="audio/wav", headers={"X-Reply-Base64": encoded(reply)})
