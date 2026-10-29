"""HTTP wire contract; conversation state belongs to the shared runtime."""

import asyncio
import base64
import json

from fastapi import Request
from fastapi.responses import Response

from .audio import wav_info
from .errors import GatewayError, identity

MAX_BODY = 3 * 1024 * 1024


def encoded(text):
    return base64.b64encode(text.encode("utf-8")).decode("ascii")


async def read_body(request, content_type):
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


def register(app, runtime):
    config = runtime.config

    async def process(request, identifier, *, wav=None, text=None):
        providers = request.app.state.providers
        async with asyncio.timeout(config["server"]["turn_timeout_seconds"]):
            async with runtime.reserve(identifier, wait_for_session=True) as session:
                transcript = await providers.transcribe(wav) if wav is not None else text
                reply = await providers.complete(transcript, session.history)
                audio = await providers.synthesize(reply)
                session.commit(transcript, reply, config["assistant"]["history_turns"])
                return transcript, reply, audio

    @app.post("/v1/turn")
    async def voice_turn(request: Request):
        identifier = identity(request.headers, config["server"]["device_token"])
        wav = await read_body(request, "audio/wav")
        wav_info(wav, max_seconds=config["server"]["max_record_seconds"])
        transcript, reply, audio = await process(request, identifier, wav=wav)
        return Response(audio, media_type="audio/wav", headers={
            "X-Transcript-Base64": encoded(transcript), "X-Reply-Base64": encoded(reply),
        })

    @app.post("/v1/text-turn")
    async def text_turn(request: Request):
        identifier = identity(request.headers, config["server"]["device_token"])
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
