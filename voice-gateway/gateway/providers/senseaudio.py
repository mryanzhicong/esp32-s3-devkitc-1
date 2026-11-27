"""SenseAudio ASR and TTS over WebSocket and HTTP.

Reference: https://docs.senseaudio.cn/api-reference/introduction
"""
from __future__ import annotations

import asyncio
import json
from collections.abc import AsyncIterator
from typing import Literal

from pydantic import Field

from ..audio import pcm_wav
from ..errors import GatewayError
from .. import timing
from . import base

KNOWN_EVENTS = {"connected_success", "task_started", "task_continued",
                "task_finished", "task_failed", "result_final"}
TTSRate = Literal[8000, 16000, 22050, 24000, 32000, 44100]


def checked(value: dict, label: str) -> dict:
    """Raise on a SenseAudio error envelope, keeping only bounded identifiers."""
    response = value.get("base_resp", {})
    if not isinstance(response, dict):
        raise GatewayError("PROVIDER_PROTOCOL", f"{label} returned invalid base_resp")
    status = response.get("status_code", 0)
    if type(status) is not int:
        raise GatewayError("PROVIDER_PROTOCOL", f"{label} returned invalid status code")
    if status == 0 and value.get("event") != "task_failed":
        return value
    # Never keep status_msg, text, audio or the provider response itself.
    event = value.get("event")
    diagnostics = {"provider": label, "event": event if event in KNOWN_EVENTS else "unknown"}
    if -(10 ** 9) <= status <= 10 ** 9:
        diagnostics["status_code"] = status
    for field in ("trace_id", "request_id"):
        if identifier := base.safe_id(value.get(field)):
            diagnostics[field] = identifier
    raise GatewayError("PROVIDER_REJECTED", f"{label} rejected the request", diagnostics=diagnostics)


async def event(ws, label: str, seconds: float) -> dict:
    return checked(await base.recv_json(ws, label, seconds), label)


async def expect(ws, name: str, label: str, seconds: float):
    if (await event(ws, label, seconds)).get("event") != name:
        raise GatewayError("PROVIDER_PROTOCOL", f"{label} expected {name}")


# ASR ------------------------------------------------------------------------

class StreamingASRConfig(base.EndpointConfig):
    model: str = Field(min_length=1)
    vad_setting: dict | None = None
    transcription_setting: dict | None = None


class StreamingASR(base.STT):
    """Realtime ASR: 16 kHz mono PCM in binary frames, one result per sentence."""
    PROTOCOL = "senseaudio"
    SCHEMES = ("ws", "wss")
    STREAMING = True
    RATES = frozenset({16000})
    Config = StreamingASRConfig

    async def transcribe(self, rate, audio, ready, on_speech_end=None):
        config = self.config
        seconds = config.timeout_seconds
        start = {"event": "task_start", "model": config.model,
                 "audio_setting": {"format": "pcm", "sample_rate": 16000, "channel": 1}}
        for key in ("vad_setting", "transcription_setting"):
            if getattr(config, key) is not None:
                start[key] = getattr(config, key)
        if on_speech_end is not None and hasattr(on_speech_end, "silence_ms"):
            start["vad_setting"] = {**(config.vad_setting or {}),
                                    "silence_duration": on_speech_end.silence_ms}
        async with base.upstream(config.endpoint_url, base.bearer(config.api_key), "STT") as ws:
            await expect(ws, "connected_success", "STT", seconds)
            await ws.send(json.dumps(start, ensure_ascii=False))
            await expect(ws, "task_started", "STT", seconds)
            timing.mark("stt_ready")
            # The device may start recording only once upstream accepts audio.
            await ready()
            parts: dict[int, str] = {}
            finish_sent = False

            async def upload():
                nonlocal finish_sent
                async for chunk in audio:
                    await ws.send(chunk)
                finish_sent = True
                await ws.send('{"event":"task_finish"}')

            async def receive():
                while True:
                    item = await event(ws, "STT", seconds)
                    if item.get("event") == "result_final":
                        data = item.get("data") or {}
                        if not isinstance(data, dict) or not isinstance(data.get("text"), str):
                            raise GatewayError("PROVIDER_PROTOCOL", "STT returned invalid transcript")
                        segment = data.get("segment_id", len(parts))
                        if type(segment) is not int:
                            raise GatewayError("PROVIDER_PROTOCOL", "STT returned invalid segment")
                        parts[segment] = data["text"]
                        if len(parts) > 128 or sum(map(len, parts.values())) > 4000:
                            raise GatewayError("TRANSCRIPT_LIMIT", "Transcript is too long")
                        if not finish_sent and on_speech_end and data["text"].strip():
                            await on_speech_end("vad")
                    elif item.get("event") == "task_finished":
                        if not finish_sent:
                            raise GatewayError("PROVIDER_PROTOCOL", "STT finished before audio ended")
                        return

            async with asyncio.TaskGroup() as group:
                group.create_task(upload())
                group.create_task(receive())
        return base.require_text("".join(parts[key] for key in sorted(parts)), "STT")


class FileASRConfig(base.EndpointConfig):
    model: str = Field(min_length=1)
    language: str | None = None


class FileASR(base.STT):
    """OpenAI-style multipart transcription of a whole recording."""
    PROTOCOL = "senseaudio"
    SCHEMES = ("http", "https")
    STREAMING = False
    Config = FileASRConfig

    async def transcribe(self, rate, audio, ready):
        wav = pcm_wav(rate, await base.collect(audio, ready))
        form = {"model": self.config.model}
        if self.config.language:
            form["language"] = self.config.language
        data = await base.post(self.client, self.config, "STT",
                               files={"file": ("speech.wav", wav, "audio/wav")}, data=form)
        return base.require_text(base.decode_json(data, "STT").get("text"), "STT")


# TTS ------------------------------------------------------------------------

class TTSConfig(base.EndpointConfig):
    model: str = Field(min_length=1)
    voice_id: str = Field(min_length=1)
    speed: float = Field(1, ge=0.5, le=2)
    vol: float = Field(1, ge=0.01, le=10)
    pitch: int = Field(0, ge=-12, le=12)
    sample_rate: TTSRate = 32000


def task_settings(config: TTSConfig) -> dict:
    return {
        "model": config.model,
        "voice_setting": {"voice_id": config.voice_id, "speed": config.speed,
                          "vol": config.vol, "pitch": config.pitch},
        "audio_setting": {"format": "pcm", "sample_rate": config.sample_rate, "channel": 1},
    }


def check_format(item: dict, rate: int):
    info = item.get("extra_info") or {}
    if not isinstance(info, dict):
        raise GatewayError("PROVIDER_PROTOCOL", "TTS returned invalid audio metadata")
    if info and (info.get("audio_format", "pcm") != "pcm" or info.get("audio_channel", 1) != 1
                 or info.get("audio_sample_rate", rate) != rate):
        raise GatewayError("AUDIO_FORMAT", "TTS returned an unexpected audio format")


def hex_audio(item: dict) -> bytes:
    data = item.get("data") or {}
    encoded = data.get("audio") if isinstance(data, dict) else None
    if not encoded:
        return b""
    try:
        return bytes.fromhex(encoded)
    except (TypeError, ValueError) as exc:
        raise GatewayError("PROVIDER_PROTOCOL", "TTS returned invalid PCM") from exc


class StreamingTTS(base.TTS):
    """Incremental text via task_continue, hex PCM back in task_continued."""
    PROTOCOL = "senseaudio"
    SCHEMES = ("ws", "wss")
    Config = TTSConfig

    @property
    def sample_rate(self):
        return self.config.sample_rate

    async def synthesize(self, text: AsyncIterator[str], output):
        config, seconds = self.config, self.config.timeout_seconds
        pcm = base.PcmStream(config.sample_rate, output)
        headers = {**base.bearer(config.api_key), "Content-Type": "application/json"}
        async with base.upstream(config.endpoint_url, headers, "TTS") as ws:
            await expect(ws, "connected_success", "TTS", seconds)
            await ws.send(json.dumps({"event": "task_start", **task_settings(config)}, ensure_ascii=False))
            await expect(ws, "task_started", "TTS", seconds)
            timing.mark("tts_ready")
            finish_sent = False

            async def send():
                nonlocal finish_sent
                async for chunk in text:
                    await ws.send(json.dumps({"event": "task_continue", "text": chunk}, ensure_ascii=False))
                finish_sent = True
                await ws.send('{"event":"task_finish"}')

            async def receive():
                while True:
                    item = await event(ws, "TTS", seconds)
                    check_format(item, config.sample_rate)
                    await pcm.feed(hex_audio(item))
                    if item.get("event") == "task_finished":
                        if not finish_sent:
                            raise GatewayError("PROVIDER_PROTOCOL", "TTS finished before text ended")
                        pcm.finish()
                        return

            async with asyncio.TaskGroup() as group:
                group.create_task(send())
                group.create_task(receive())


class HttpTTS(base.TTS):
    """Non-streaming t2a_v2: the whole reply in one request, hex PCM in JSON."""
    PROTOCOL = "senseaudio"
    SCHEMES = ("http", "https")
    Config = TTSConfig

    @property
    def sample_rate(self):
        return self.config.sample_rate

    async def synthesize(self, text, output):
        reply = "".join([chunk async for chunk in text])
        body = {**task_settings(self.config), "text": reply, "stream": False}
        item = checked(base.decode_json(await base.post(self.client, self.config, "TTS", json=body), "TTS"), "TTS")
        check_format(item, self.config.sample_rate)
        pcm = base.PcmStream(self.config.sample_rate, output)
        await pcm.feed(hex_audio(item))
        pcm.finish()
