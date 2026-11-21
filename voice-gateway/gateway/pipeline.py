"""The one voice pipeline shared by HTTP and WebSocket transports.

STT -> LLM deltas -> sentence segmenter -> TTS -> bounded PCM backlog -> output
"""
from __future__ import annotations

import asyncio
import logging
from collections import deque
from collections.abc import AsyncIterator
from contextlib import aclosing

import httpx

from . import timing
from .config import STAGES, Stage
from .errors import GatewayError, annotate, single_error
from .providers.base import FRAME_BYTES, MAX_SPEECH_SECONDS, Output, Ready

logger = logging.getLogger("uvicorn.error")

SENTENCE_ENDS = "。！？!?；;\n"
CLAUSE_ENDS = "，,、：:"
MIN_CHUNK = 4


class Segmenter:
    """Cut streamed text for TTS: at sentence ends, else clause marks or
    spaces, and only as a last resort at the length cap."""

    def __init__(self, size: int):
        self.size, self.pending = size, ""

    def feed(self, text: str) -> list[str]:
        self.pending += text
        pieces = []
        while cut := self.cut():
            pieces.append(self.pending[:cut])
            self.pending = self.pending[cut:]
        return pieces

    def cut(self) -> int:
        head = self.pending[:self.size]
        for index, char in enumerate(head):
            if index >= MIN_CHUNK - 1 and char in SENTENCE_ENDS:
                return index + 1
        if len(self.pending) < self.size:
            return 0
        for marks in (CLAUSE_ENDS, " "):
            index = max(head.rfind(mark, MIN_CHUNK - 1) for mark in marks)
            if index >= 0:
                return index + 1
        return self.size

    def flush(self, *, truncated: bool = False) -> str:
        rest, self.pending = self.pending, ""
        if truncated:
            # Prefer ending a cut-off reply on a natural boundary.
            index = max(rest.rfind(mark) for mark in SENTENCE_ENDS + CLAUSE_ENDS)
            if index >= 0:
                rest = rest[:index + 1]
        return rest


async def until_none(queue: asyncio.Queue) -> AsyncIterator:
    while (item := await queue.get()) is not None:
        yield item


def context_prompt(context: dict) -> str:
    """One short line for the system prompt; values never reach the logs."""
    if not context:
        return ""
    parts = []
    source = context.get("time_source")
    if context.get("time") and source != "none":
        timezone = context.get("timezone")
        note = {"ntp": "来源 NTP", "rtc": "来源 RTC，可能不准"}.get(source, "")
        inside = "；".join(piece for piece in (f"时区 {timezone}" if timezone else "", note) if piece)
        parts.append(f"当前时间 {context['time']}" + (f"（{inside}）" if inside else ""))
    indoor = context.get("indoor") or {}
    readings = []
    if "temperature_c" in indoor:
        readings.append(f"{indoor['temperature_c']:g}°C")
    if "humidity_pct" in indoor:
        readings.append(f"湿度 {indoor['humidity_pct']:g}%")
    if readings:
        parts.append("室内 " + "，".join(readings))
    if "volume" in context:
        parts.append(f"音量 {context['volume']}")
    light = context.get("light") or {}
    if "on" in light:
        parts.append("灯光" + ("开" if light["on"] else "关闭"))
    return "【设备状态】" + "；".join(parts) + "。" if parts else ""


class Pipeline:
    def __init__(self, stages: dict[str, Stage], assistant: dict, client: httpx.AsyncClient):
        self.assistant = assistant
        self.routes = {name: stages[name].route for name in STAGES}
        self.stt, self.llm, self.tts = (stages[name].adapter(stages[name].config, client) for name in STAGES)

    @property
    def sample_rate(self) -> int:
        return self.tts.sample_rate

    async def recognize(self, rate: int, audio: AsyncIterator[bytes], ready: Ready,
                        on_speech_end=None) -> str:
        if self.stt.RATES is not None and rate not in self.stt.RATES:
            raise GatewayError("AUDIO_FORMAT", f"STT does not accept {rate} Hz audio", 422)
        with single_error():
            if on_speech_end is None:
                text = await self.stt.transcribe(rate, audio, ready)
            else:
                text = await self.stt.transcribe(rate, audio, ready, on_speech_end=on_speech_end)
        timing.mark("stt_done")
        return text

    async def respond(self, history: list, text: str, output: Output, on_text=None, *,
                      context: dict | None = None, commands=None) -> str:
        messages = list(history) + [{"role": "user", "content": text}]
        system_prompt = self.assistant["system_prompt"]
        if context:
            line = context_prompt(context)
            if line:
                system_prompt = f"{system_prompt}\n\n{line}" if system_prompt else line
        if system_prompt:
            messages.insert(0, {"role": "system", "content": system_prompt})
        chunks: asyncio.Queue = asyncio.Queue(maxsize=8)
        with single_error():
            async with asyncio.TaskGroup() as group:
                reply = group.create_task(self.write(messages, chunks, on_text, commands=commands))
                group.create_task(self.speak(chunks, output))
        return reply.result()

    async def write(self, messages: list, chunks: asyncio.Queue, on_text=None, *, commands=None) -> str:
        """Stream one LLM reply. ``commands`` is the v2 device command channel
        reserved for tool calls (plan 03); this plan only carries it through."""
        limit = self.assistant["max_reply_chars"]
        segmenter = Segmenter(self.assistant["text_chunk_chars"])
        sent: list[str] = []
        used = 0
        truncated = False

        async def emit(piece: str):
            sent.append(piece)
            if piece and on_text is not None:
                await on_text(piece)
            if piece.strip():
                await chunks.put(piece)
                timing.mark("text_first")

        async with aclosing(self.llm.stream(messages)) as deltas:
            async for delta in deltas:
                if delta:
                    timing.mark("llm_first")
                room = limit - used
                if len(delta) > room:
                    delta, truncated = delta[:room], True
                used += len(delta)
                for piece in segmenter.feed(delta):
                    await emit(piece)
                if truncated:
                    logger.info("LLM reply truncated at %d characters", limit)
                    break
        timing.mark("llm_done")
        await emit(segmenter.flush(truncated=truncated))
        reply = "".join(sent).strip()
        if not reply:
            raise GatewayError("LLM_STREAM", "LLM stream ended without a complete reply")
        await chunks.put(None)
        return reply

    async def speak(self, chunks: asyncio.Queue, output: Output):
        """Read TTS audio as fast as upstream sends it, and forward it as fast
        as the device takes it, holding at most two minutes in between."""
        pending: deque[bytearray] = deque()
        available = asyncio.Event()
        queued = 0
        finished = False
        limit = self.tts.sample_rate * 2 * MAX_SPEECH_SECONDS
        progress = {"tts_text_chunks": 0, "tts_text_chars": 0, "tts_audio_bytes": 0}

        async def text():
            async for chunk in until_none(chunks):
                progress["tts_text_chunks"] += 1
                progress["tts_text_chars"] += len(chunk)
                yield chunk

        async def enqueue(pcm: bytes):
            nonlocal queued
            if queued + len(pcm) > limit:
                raise GatewayError("AUDIO_LIMIT", f"Speech backlog exceeds {MAX_SPEECH_SECONDS} seconds")
            if pcm:
                timing.mark("tts_first_audio")
            queued += len(pcm)
            progress["tts_audio_bytes"] += len(pcm)
            offset = 0
            if pending and len(pending[-1]) < FRAME_BYTES:
                offset = min(FRAME_BYTES - len(pending[-1]), len(pcm))
                pending[-1].extend(pcm[:offset])
            while offset < len(pcm):
                pending.append(bytearray(pcm[offset:offset + FRAME_BYTES]))
                offset += FRAME_BYTES
            available.set()

        async def generate():
            nonlocal finished
            async with aclosing(text()) as stream:
                await self.tts.synthesize(stream, enqueue)
            timing.mark("tts_done")
            finished = True
            available.set()

        async def deliver():
            nonlocal queued
            while True:
                if pending:
                    pcm = pending.popleft()
                    queued -= len(pcm)
                    await output(bytes(pcm))
                    timing.mark("device_first_audio")
                elif finished:
                    return
                else:
                    available.clear()
                    await available.wait()

        try:
            async with asyncio.TaskGroup() as group:
                group.create_task(generate())
                group.create_task(deliver())
        except Exception as exc:
            annotate(exc, progress)
            raise
