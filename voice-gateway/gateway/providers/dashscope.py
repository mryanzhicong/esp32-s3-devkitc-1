"""Alibaba Cloud Bailian (DashScope) ASR and TTS over WebSocket and HTTP.

References:
- https://docs.bailian.console.aliyun.com/zh/model-studio/realtime-api-overview
- https://docs.bailian.console.aliyun.com/zh/model-studio/qwen-audio-asr-streaming-websocket-api
- https://docs.bailian.console.aliyun.com/zh/model-studio/qwen-audio-tts-websocket-api
- https://docs.bailian.console.aliyun.com/zh/model-studio/qwen-audio-asr-http-api
- https://docs.bailian.console.aliyun.com/zh/model-studio/qwen-audio-tts-http-api
"""
from __future__ import annotations

import asyncio
import base64
import json
import logging
import re
import uuid
from collections.abc import AsyncIterator
from time import monotonic
from typing import Literal

from pydantic import Field, field_validator

from ..audio import pcm_wav
from ..errors import GatewayError
from .. import timing
from . import base
from .openai import sse_events

logger = logging.getLogger("uvicorn.error")

KNOWN_EVENTS = {"task-started", "task-finished", "task-failed", "result-generated"}
MAX_SENTENCES = 128
MAX_TRANSCRIPT = 4000
TTS_ENGINE_ERROR = re.compile(r"\[tts:\]Engine return error code: ([0-9]{1,6})")
TTS_ERROR_REASONS = {
    "Request format is invalid!": "invalid_request_format",
    "Text request limit violated, expected 1.": "text_request_limit",
}
StreamingTTSRate = Literal[8000, 16000, 22050, 24000, 44100, 48000]
HttpTTSRate = Literal[8000, 12000, 16000, 22050, 24000, 44100, 48000]


def message(action: str, task_id: str, payload: dict) -> str:
    """Control message framing shared by the ASR and TTS tasks."""
    return json.dumps({"header": {"action": action, "task_id": task_id, "streaming": "duplex"},
                       "payload": payload}, ensure_ascii=False)


def header_of(value: dict, label: str) -> dict:
    header = value.get("header")
    if not isinstance(header, dict):
        raise GatewayError("PROVIDER_PROTOCOL", f"{label} returned invalid header")
    return header


def checked(value: dict, label: str) -> dict:
    """Raise on a DashScope task-failed event, keeping only bounded identifiers."""
    header = header_of(value, label)
    event = header.get("event")
    if not isinstance(event, str):
        raise GatewayError("PROVIDER_PROTOCOL", f"{label} returned invalid event")
    if event != "task-failed":
        return value
    # Upstream messages can contain user text. Keep only known errors or a
    # numeric engine code, never the provider's full error_message.
    diagnostics = {"provider": label, "event": event if event in KNOWN_EVENTS else "unknown"}
    for key in ("error_code", "task_id"):
        if identifier := base.safe_id(header.get(key)):
            diagnostics[key] = identifier
    if label == "TTS" and isinstance(detail := header.get("error_message"), str):
        if reason := TTS_ERROR_REASONS.get(detail.strip()):
            diagnostics["tts_reason"] = reason
        elif match := TTS_ENGINE_ERROR.fullmatch(detail.strip()):
            diagnostics["tts_engine_code"] = int(match[1])
    raise GatewayError("PROVIDER_REJECTED", f"{label} rejected the request", diagnostics=diagnostics)


async def event(ws: base.Upstream, label: str, seconds: float) -> dict:
    raw = await ws.recv(seconds)
    if isinstance(raw, (bytes, bytearray)):
        raise GatewayError("PROVIDER_PROTOCOL", f"{label} returned a binary frame")
    return checked(base.decode_json(raw, label), label)


async def start(ws: base.Upstream, label: str, seconds: float, task_id: str, payload: dict):
    """Send run-task and require the next event to be task-started."""
    await ws.send(message("run-task", task_id, payload))
    item = await event(ws, label, seconds)
    if header_of(item, label).get("event") != "task-started":
        raise GatewayError("PROVIDER_PROTOCOL", f"{label} did not start the task")
    return item


def rejected_body(value: dict, label: str) -> dict:
    """An HTTP 200 body or SSE event that carries ``code`` instead of audio is an error."""
    if value.get("code") is None:
        return value
    output = value.get("output")
    audio = output.get("audio") if isinstance(output, dict) else None
    if isinstance(audio, dict) and audio.get("data"):
        return value
    if isinstance(output, dict) and output.get("finish_reason") is not None:
        return value
    diagnostics = {"provider": label}
    if code := base.safe_id(value.get("code")):
        diagnostics["code"] = code
    if request_id := base.safe_id(value.get("request_id")):
        diagnostics["request_id"] = request_id
    raise GatewayError("PROVIDER_REJECTED", f"{label} rejected the request", diagnostics=diagnostics)


def output_of(value: dict, label: str) -> dict:
    output = value.get("output")
    if not isinstance(output, dict):
        raise GatewayError("PROVIDER_PROTOCOL", f"{label} returned no output")
    return output


def sentence_of(item: dict, label: str) -> dict:
    payload = item.get("payload")
    output = payload.get("output") if isinstance(payload, dict) else None
    sentence = output.get("sentence") if isinstance(output, dict) else None
    if not isinstance(sentence, dict):
        raise GatewayError("PROVIDER_PROTOCOL", f"{label} returned invalid sentence")
    return sentence


def retain_sentence(sentence: dict, parts: dict[int, str]):
    """Keep the latest text for one sentence; final results overwrite interim ones."""
    index, text = sentence.get("sentence_id"), sentence.get("text")
    if sentence.get("heartbeat") is True or (type(index) is int and index == 0):
        return  # heartbeat packet, not a sentence
    if type(index) is not int or index < 1:
        raise GatewayError("PROVIDER_PROTOCOL", "STT returned invalid sentence")
    if not isinstance(text, str):
        raise GatewayError("PROVIDER_PROTOCOL", "STT returned invalid transcript")
    parts[index] = text
    if len(parts) > MAX_SENTENCES or sum(map(len, parts.values())) > MAX_TRANSCRIPT:
        raise GatewayError("TRANSCRIPT_LIMIT", "Transcript is too long")


# ASR ------------------------------------------------------------------------

class ASRBase(base.EndpointConfig):
    model: str = Field(min_length=1)
    language_hints: list[str] | None = None
    keep_dialect: bool | None = None

    @field_validator("language_hints")
    @classmethod
    def few_hints(cls, value):
        if value is not None and len(value) > 4:
            raise ValueError("must contain at most 4 language codes")
        return value


class StreamingASRConfig(ASRBase):
    vad_model: Literal["near_meeting_16k", "far_field_meeting_16k"] | None = None
    max_sentence_silence: int | None = Field(None, ge=200, le=6000)


class FileASRConfig(ASRBase):
    pass


def asr_parameters(config: StreamingASRConfig | FileASRConfig, **required) -> dict:
    parameters = dict(required)
    for key in ("language_hints", "keep_dialect", "vad_model", "max_sentence_silence"):
        value = getattr(config, key, None)
        if value is not None:
            parameters[key] = value
    return parameters


class StreamingASR(base.STT):
    """Realtime recognition: 16-bit PCM in binary frames, one final text per sentence."""
    PROTOCOL = "dashscope"
    SCHEMES = ("ws", "wss")
    STREAMING = True
    Config = StreamingASRConfig

    async def transcribe(self, rate, audio, ready, on_speech_end=None):
        config, seconds = self.config, self.config.timeout_seconds
        task_id = str(uuid.uuid4())
        payload = {"task_group": "audio", "task": "asr", "function": "recognition",
                   "model": config.model, "input": {},
                   "parameters": asr_parameters(config, format="pcm", sample_rate=rate)}
        if on_speech_end is not None and hasattr(on_speech_end, "silence_ms"):
            payload["parameters"]["max_sentence_silence"] = on_speech_end.silence_ms
        async with base.upstream(config.endpoint_url, base.bearer(config.api_key), "STT") as ws:
            await start(ws, "STT", seconds, task_id, payload)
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
                await ws.send(message("finish-task", task_id, {"input": {}}))

            async def receive():
                while True:
                    item = await event(ws, "STT", seconds)
                    name = header_of(item, "STT").get("event")
                    if name == "result-generated":
                        sentence = sentence_of(item, "STT")
                        retain_sentence(sentence, parts)
                        if not finish_sent and on_speech_end and sentence["text"].strip():
                            await on_speech_end("vad" if sentence.get("sentence_end") is True else "activity")
                    elif name == "task-finished":
                        if not finish_sent:
                            raise GatewayError("PROVIDER_PROTOCOL", "STT finished before audio ended")
                        return

            async with asyncio.TaskGroup() as group:
                group.create_task(upload())
                group.create_task(receive())
        return base.require_text("".join(parts[key] for key in sorted(parts)), "STT")


class FileASR(base.STT):
    """Whole recording as a Base64 WAV data URI, one synchronous reply."""
    PROTOCOL = "dashscope"
    SCHEMES = ("http", "https")
    STREAMING = False
    Config = FileASRConfig

    async def transcribe(self, rate, audio, ready):
        wav = pcm_wav(rate, await base.collect(audio, ready))
        encoded = base64.b64encode(wav).decode("ascii")
        body = {
            "model": self.config.model,
            "input": {"messages": [{"role": "user", "content": [{
                "type": "input_audio",
                "input_audio": {"data": f"data:audio/wav;base64,{encoded}"},
            }]}]},
            # DashScope documents this field as a string for the HTTP API.
            "parameters": asr_parameters(self.config, format="wav", sample_rate=str(rate)),
        }
        data = await base.post(self.client, self.config, "STT",
                               headers={"X-DashScope-SSE": "disable"}, json=body)
        reply = rejected_body(base.decode_json(data, "STT"), "STT")
        return base.require_text(output_of(reply, "STT").get("text"), "STT")


# TTS ------------------------------------------------------------------------

class TTSBase(base.EndpointConfig):
    model: str = Field(min_length=1)
    voice: str = Field(min_length=1)
    volume: int = Field(50, ge=0, le=100)
    rate: float = Field(1.0, ge=0.5, le=2.0)
    pitch: float = Field(1.0, ge=0.5, le=2.0)
    language_hints: list[str] | None = None
    instruction: str | None = None

    @field_validator("language_hints")
    @classmethod
    def few_hints(cls, value):
        if value is not None and len(value) > 4:
            raise ValueError("must contain at most 4 language codes")
        return value


class StreamingTTSConfig(TTSBase):
    sample_rate: StreamingTTSRate = 24000


class HttpTTSConfig(TTSBase):
    sample_rate: HttpTTSRate = 24000


def tts_parameters(config: TTSBase, **required) -> dict:
    parameters = dict(required)
    for key in ("language_hints", "instruction"):
        value = getattr(config, key)
        if value is not None:
            parameters[key] = value
    return parameters


class StreamingTTS(base.TTS):
    """Incremental text via continue-task, binary PCM back from the same connection."""
    PROTOCOL = "dashscope"
    SCHEMES = ("ws", "wss")
    Config = StreamingTTSConfig

    @property
    def sample_rate(self):
        return self.config.sample_rate

    async def synthesize(self, text: AsyncIterator[str], output):
        config, seconds = self.config, self.config.timeout_seconds
        pcm = base.PcmStream(config.sample_rate, output)
        chunks = text.__aiter__()
        payload = {"task_group": "audio", "task": "tts", "function": "SpeechSynthesizer",
                   "model": config.model, "input": {},
                   "parameters": tts_parameters(config, text_type="PlainText", voice=config.voice,
                                                format="pcm", sample_rate=config.sample_rate,
                                                volume=config.volume, rate=config.rate,
                                                pitch=config.pitch)}
        headers = base.bearer(config.api_key)
        idle_ms = 0
        for attempt in range(2):
            async with base.upstream(config.endpoint_url, headers, "TTS") as ws:
                if attempt == 0:
                    connected = monotonic()
                    # Warm the socket while the LLM generates text. The synthesis
                    # task's text deadline starts later, when we send run-task.
                    try:
                        first = await anext(chunks)
                    except StopAsyncIteration:
                        pcm.finish()  # raises AUDIO_FORMAT: nothing was synthesized
                        return
                    idle_ms = round((monotonic() - connected) * 1000)
                else:
                    logger.info("TTS connection went stale before run-task; reconnected idle_ms=%d", idle_ms)

                task_id = str(uuid.uuid4())
                # A preconnected socket can be half-open without a close frame.
                start_timeout = min(seconds, 5) if attempt == 0 else seconds
                try:
                    await start(ws, "TTS", start_timeout, task_id, payload)
                except GatewayError as exc:
                    if attempt == 0 and exc.code in {"UPSTREAM_CLOSED", "UPSTREAM_TIMEOUT"}:
                        continue
                    raise
                timing.mark("tts_ready")
                finish_sent = False

                async def send():
                    nonlocal finish_sent
                    await ws.send(message("continue-task", task_id, {"input": {"text": first}}))
                    async for chunk in chunks:
                        await ws.send(message("continue-task", task_id, {"input": {"text": chunk}}))
                    finish_sent = True
                    await ws.send(message("finish-task", task_id, {"input": {}}))

                async def receive():
                    while True:
                        raw = await ws.recv(seconds)
                        if isinstance(raw, (bytes, bytearray)):
                            await pcm.feed(bytes(raw))
                            continue
                        item = checked(base.decode_json(raw, "TTS"), "TTS")
                        name = header_of(item, "TTS").get("event")
                        if name == "result-generated":
                            continue  # sentence metadata only
                        if name == "task-finished":
                            if not finish_sent:
                                raise GatewayError("PROVIDER_PROTOCOL", "TTS finished before text ended")
                            pcm.finish()
                            return

                async with asyncio.TaskGroup() as group:
                    group.create_task(send())
                    group.create_task(receive())
                return


class HttpTTS(base.TTS):
    """SSE synthesis: Base64 PCM chunks in events until finish_reason is ``stop``."""
    PROTOCOL = "dashscope"
    SCHEMES = ("http", "https")
    Config = HttpTTSConfig

    @property
    def sample_rate(self):
        return self.config.sample_rate

    async def synthesize(self, text: AsyncIterator[str], output):
        config = self.config
        reply = "".join([chunk async for chunk in text])
        body = {"model": config.model, "input": tts_parameters(
            config, text=reply, voice=config.voice, format="pcm", sample_rate=config.sample_rate,
            volume=config.volume, rate=config.rate, pitch=config.pitch)}
        pcm = base.PcmStream(config.sample_rate, output)
        stopped = False
        async with base.post_stream(self.client, config, "TTS",
                                    headers={"X-DashScope-SSE": "enable"}, json=body) as response:
            async for item in sse_events(response):
                value = rejected_body(base.decode_json(item, "TTS"), "TTS")
                result = value.get("output")
                if not isinstance(result, dict):
                    continue
                chunk = result.get("audio")
                encoded = chunk.get("data") if isinstance(chunk, dict) else None
                if encoded:
                    if not isinstance(encoded, str):
                        raise GatewayError("PROVIDER_PROTOCOL", "TTS returned invalid audio")
                    try:
                        await pcm.feed(base64.b64decode(encoded, validate=True))
                    except (ValueError, TypeError) as exc:
                        raise GatewayError("PROVIDER_PROTOCOL", "TTS returned invalid audio") from exc
                if result.get("finish_reason") == "stop":
                    stopped = True
        if not stopped:
            raise GatewayError("PROVIDER_PROTOCOL", "TTS stream ended early")
        pcm.finish()
