"""DeepSeek ASR and TTS tool APIs.

References: https://api-docs.deepseek.com/guides/asr/ and /guides/tts/
"""
from __future__ import annotations

import asyncio
import json
import re
from urllib.parse import urlencode

import httpx
from pydantic import Field

from ..audio import pcm_wav
from ..errors import GatewayError
from .. import timing
from . import base

ASR_RATES = frozenset({8000, 16000, 22050, 24000, 32000, 44100, 48000})
TTS_RATE = 24000  # raw PCM output is always 16-bit mono 24 kHz


class ASRConfig(base.EndpointConfig):
    pass


class ASR(base.STT):
    """Whole-file recognition; there is no model or language parameter."""
    PROTOCOL = "deepseek"
    SCHEMES = ("http", "https")
    STREAMING = False
    RATES = ASR_RATES
    Config = ASRConfig

    async def transcribe(self, rate, audio, ready):
        wav = pcm_wav(rate, await base.collect(audio, ready))
        data = await base.post(self.client, self.config, "STT", files={"file": ("speech.wav", wav, "audio/wav")})
        return base.require_text(base.decode_json(data, "STT").get("text"), "STT")


class TTSConfig(base.EndpointConfig):
    voice_id: str = Field("stella", min_length=1)
    filter_markdown: bool | None = None


class StreamingTTS(base.TTS):
    """WebSocket TTS: text events in, binary PCM out, one final finish event."""
    PROTOCOL = "deepseek"
    SCHEMES = ("ws", "wss")
    Config = TTSConfig

    @property
    def sample_rate(self):
        return TTS_RATE

    def url(self) -> str:
        query = {"voice_id": self.config.voice_id, "format": "pcm"}
        if self.config.filter_markdown is not None:
            query["filter_markdown"] = "true" if self.config.filter_markdown else "false"
        return f"{self.config.endpoint_url}?{urlencode(query)}"

    async def synthesize(self, text, output):
        seconds = self.config.timeout_seconds
        pcm = base.PcmStream(TTS_RATE, output)
        async with base.upstream(self.url(), base.bearer(self.config.api_key), "TTS") as ws:
            timing.mark("tts_ready")
            finish_sent = False

            async def send():
                nonlocal finish_sent
                async for chunk in text:
                    await ws.send(json.dumps({"event": "text", "text": chunk}, ensure_ascii=False))
                finish_sent = True
                await ws.send('{"event":"finish_text"}')

            async def receive():
                while True:
                    raw = await ws.recv(seconds)
                    if isinstance(raw, bytes):
                        await pcm.feed(raw)
                        continue
                    item = base.decode_json(raw, "TTS")
                    if item.get("event") != "finish":
                        continue
                    code = item.get("code")
                    if code != "success":
                        diagnostics = {"provider": "TTS"}
                        if isinstance(code, str) and re.fullmatch(r"[a-z_]{1,32}", code):
                            diagnostics["code"] = code
                        raise GatewayError("PROVIDER_REJECTED", "TTS rejected the request", diagnostics=diagnostics)
                    if not finish_sent:
                        raise GatewayError("PROVIDER_PROTOCOL", "TTS finished before text ended")
                    pcm.finish()
                    return

            async with asyncio.TaskGroup() as group:
                group.create_task(send())
                group.create_task(receive())


class HttpTTS(base.TTS):
    """Full-text TTS. PCM is requested so a streamed WAV header never matters;
    a response cut off mid-synthesis surfaces as an HTTP transport error."""
    PROTOCOL = "deepseek"
    SCHEMES = ("http", "https")
    Config = TTSConfig

    @property
    def sample_rate(self):
        return TTS_RATE

    async def synthesize(self, text, output):
        body = {"text": "".join([chunk async for chunk in text]),
                "voice_id": self.config.voice_id, "format": "pcm"}
        if self.config.filter_markdown is not None:
            body["filter_markdown"] = self.config.filter_markdown
        pcm = base.PcmStream(TTS_RATE, output)
        async with base.post_stream(self.client, self.config, "TTS", json=body) as response:
            try:
                async for chunk in response.aiter_bytes():
                    await pcm.feed(chunk)
            except httpx.HTTPError as exc:
                raise GatewayError("UPSTREAM_FAILED", "TTS response was cut off") from exc
        pcm.finish()
