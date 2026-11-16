"""SenseAudio ASR/TTS 双向流及 OpenAI 格式 LLM SSE；不落盘音频。"""
from __future__ import annotations

import asyncio
import json
import re
from collections.abc import AsyncIterator, Awaitable, Callable
from urllib.parse import urlencode, urlsplit, urlunsplit

import httpx
from websockets.asyncio.client import connect


from ..errors import GatewayError, api_key


def headers(config: dict) -> dict:
    key = api_key(config)
    return {"Authorization": f"Bearer {key}"} if key else {}


async def provider_event(ws, label: str, timeout: float) -> dict:
    raw = await asyncio.wait_for(ws.recv(), timeout)
    try:
        value = json.loads(raw)
    except (ValueError, TypeError, UnicodeDecodeError) as exc:
        raise GatewayError("PROVIDER_PROTOCOL", f"{label} returned invalid JSON") from exc
    if not isinstance(value, dict):
        raise GatewayError("PROVIDER_PROTOCOL", f"{label} returned invalid event")
    response = value.get("base_resp", {})
    if not isinstance(response, dict):
        raise GatewayError("PROVIDER_PROTOCOL", f"{label} returned invalid base_resp")
    status = response.get("status_code", 0)
    if type(status) is not int:
        raise GatewayError("PROVIDER_PROTOCOL", f"{label} returned invalid status code")
    if status != 0 or value.get("event") == "task_failed":
        # Keep only bounded identifiers and numeric codes, never status_msg,
        # account details, text, audio or the complete provider response.
        event = value.get("event")
        known_events = {"connected_success", "task_started", "task_continued",
                        "task_finished", "task_failed", "result_final"}
        diagnostics = {"provider": label, "event": event if isinstance(event, str) and event in known_events else "unknown"}
        if -(10 ** 9) <= status <= 10 ** 9:
            diagnostics["status_code"] = status
        for field in ("trace_id", "request_id"):
            identifier = value.get(field)
            if isinstance(identifier, str) and re.fullmatch(r"[A-Za-z0-9_-]{8,96}", identifier):
                diagnostics[field] = identifier
        raise GatewayError("PROVIDER_REJECTED", f"{label} rejected the request", diagnostics=diagnostics)
    return value


async def expect(ws, event: str, label: str, timeout: float):
    value = await provider_event(ws, label, timeout)
    if value.get("event") != event:
        raise GatewayError("PROVIDER_PROTOCOL", f"{label} expected {event}")


def open_provider(config: dict, *, tts: bool = False):
    auth = headers(config)
    if tts:
        auth["Content-Type"] = "application/json"
    return connect(
        config["endpoint_url"], additional_headers=auth,
        open_timeout=15, close_timeout=3, max_size=2 * 1024 * 1024,
        max_queue=4, compression=None, proxy=None,
    )


async def _recognize_senseaudio(config: dict, audio: AsyncIterator[bytes], ready: Callable[[], Awaitable[None]]) -> str:
    timeout = float(config.get("timeout_seconds", 60))
    async with open_provider(config) as ws:
        await expect(ws, "connected_success", "STT", timeout)
        start = {
            "event": "task_start", "model": config["model"],
            "audio_setting": {"format": "pcm", "sample_rate": 16000, "channel": 1},
        }
        for key in ("vad_setting", "transcription_setting"):
            if key in config:
                start[key] = config[key]
        await ws.send(json.dumps(start, ensure_ascii=False))
        await expect(ws, "task_started", "STT", timeout)
        await ready()
        parts: dict[int, str] = {}
        finished_sent = False

        async def upload():
            nonlocal finished_sent
            async for chunk in audio:
                await ws.send(chunk)
            finished_sent = True
            await ws.send('{"event":"task_finish"}')

        async def receive():
            while True:
                item = await provider_event(ws, "STT", timeout)
                if item.get("event") == "result_final":
                    data = item.get("data") or {}
                    if not isinstance(data, dict) or not isinstance(data.get("text"), str):
                        raise GatewayError("PROVIDER_PROTOCOL", "STT returned invalid transcript")
                    segment = data.get("segment_id", len(parts))
                    if not isinstance(segment, int) or isinstance(segment, bool):
                        raise GatewayError("PROVIDER_PROTOCOL", "STT returned invalid segment")
                    parts[segment] = data["text"]
                    if len(parts) > 128 or sum(map(len, parts.values())) > 4000:
                        raise GatewayError("TRANSCRIPT_LIMIT", "Transcript is too long")
                elif item.get("event") == "task_finished":
                    if not finished_sent:
                        raise GatewayError("PROVIDER_PROTOCOL", "STT finished before audio ended")
                    return

        async with asyncio.TaskGroup() as group:
            group.create_task(upload())
            group.create_task(receive())
        transcript = "".join(parts[key] for key in sorted(parts)).strip()
        if not transcript:
            raise GatewayError("NO_SPEECH", "No speech was recognized")
        return transcript


async def recognize(config: dict, audio: AsyncIterator[bytes], ready: Callable[[], Awaitable[None]]) -> str:
    if config.get("protocol", "senseaudio") != "senseaudio":
        raise GatewayError(
            "PROVIDER_UNSUPPORTED",
            "STT provider does not support WebSocket streaming",
        )
    return await _recognize_senseaudio(config, audio, ready)


async def sse_events(response: httpx.Response):
    data: list[str] = []
    async for line in response.aiter_lines():
        if not line:
            if data:
                yield "\n".join(data)
                data.clear()
        elif line.startswith("data:"):
            data.append(line[5:].lstrip())
            if sum(map(len, data)) > 65536:
                raise GatewayError("PROVIDER_PROTOCOL", "LLM event is too large")
    if data:
        yield "\n".join(data)


async def complete(config: dict, assistant: dict, history: list, text: str, chunks: asyncio.Queue) -> str:
    messages = list(history)
    if assistant.get("system_prompt"):
        messages.insert(0, {"role": "system", "content": assistant["system_prompt"]})
    messages.append({"role": "user", "content": text})
    body = {"model": config["model"], "messages": messages, "stream": True}
    limit = int(assistant.get("max_reply_chars", 500))
    chunk_size = int(assistant.get("text_chunk_chars", 24))
    reply = pending = ""
    finished = False
    timeout = httpx.Timeout(float(config.get("timeout_seconds", 60)), connect=15)
    async with httpx.AsyncClient(timeout=timeout, follow_redirects=False, trust_env=False) as client:
        async with client.stream("POST", config["base_url"].rstrip("/") + "/chat/completions", headers=headers(config), json=body) as response:
            if response.status_code != 200:
                raise GatewayError("LLM_HTTP", f"LLM returned HTTP {response.status_code}")
            if not response.headers.get("content-type", "").startswith("text/event-stream"):
                raise GatewayError("PROVIDER_PROTOCOL", "LLM did not return SSE")
            async for event in sse_events(response):
                if event == "[DONE]":
                    finished = True
                    break
                try:
                    value = json.loads(event)
                    if "error" in value:
                        raise GatewayError("LLM_STREAM", "LLM stream failed")
                    choices = value.get("choices") or []
                    if not choices:
                        continue
                    choice = choices[0]
                    delta = choice.get("delta", {}).get("content") or ""
                    if not isinstance(delta, str):
                        raise ValueError("content must be text")
                    if choice.get("finish_reason"):
                        finished = True
                except (ValueError, TypeError, KeyError, AttributeError, IndexError) as exc:
                    raise GatewayError("PROVIDER_PROTOCOL", "LLM returned invalid delta") from exc
                reply += delta
                pending += delta
                if len(reply) > limit:
                    raise GatewayError("REPLY_LIMIT", "LLM reply exceeds configured speech limit")
                # Send early at punctuation, then cap chunk length to avoid waiting
                # for a long sentence. Nothing is synthesized twice.
                while pending:
                    boundary = next((i + 1 for i, ch in enumerate(pending) if i >= 3 and ch in "。！？!?；;\n"), 0)
                    if not boundary and len(pending) < chunk_size:
                        break
                    boundary = min(boundary or chunk_size, chunk_size)
                    await chunks.put(pending[:boundary])
                    pending = pending[boundary:]
    if not finished or not reply.strip():
        raise GatewayError("LLM_STREAM", "LLM stream ended without a complete reply")
    if pending:
        await chunks.put(pending)
    await chunks.put(None)
    return reply.strip()


async def synthesize(config: dict, chunks: asyncio.Queue, output: Callable[[bytes], Awaitable[None]]):
    if config.get("protocol", "senseaudio") == "deepseek":
        await _synthesize_deepseek(config, chunks, output)
        return
    progress = {"tts_phase": "connecting", "text_chunks_sent": 0,
                "text_chars_sent": 0, "blank_chunks_skipped": 0,
                "audio_bytes_received": 0, "finish_sent": False}
    try:
        await _synthesize_senseaudio(config, chunks, output, progress)
    except Exception as exc:
        def annotate(error):
            if isinstance(error, BaseExceptionGroup):
                for child in error.exceptions:
                    annotate(child)
            elif isinstance(error, GatewayError):
                error.diagnostics.update(progress)
        annotate(exc)
        raise


def _deepseek_tts_url(config: dict) -> str:
    parts = urlsplit(config["endpoint_url"])
    query = {"voice_id": config["voice_id"], "format": config.get("format", "pcm")}
    if "filter_markdown" in config:
        query["filter_markdown"] = "true" if config["filter_markdown"] else "false"
    return urlunsplit((parts.scheme, parts.netloc, parts.path, urlencode(query), parts.fragment))


async def _synthesize_deepseek(config: dict, chunks: asyncio.Queue, output: Callable[[bytes], Awaitable[None]]):
    timeout = float(config.get("timeout_seconds", 60))
    rate = int(config.get("sample_rate", 24000))
    total = 0
    tail = b""
    sent_finish = False

    async with connect(
        _deepseek_tts_url(config), additional_headers=headers(config),
        open_timeout=15, close_timeout=3, max_size=2 * 1024 * 1024,
        max_queue=4, compression=None, proxy=None,
    ) as ws:
        async def send_text():
            nonlocal sent_finish
            while True:
                text = await chunks.get()
                if text is None:
                    sent_finish = True
                    await ws.send('{"event":"finish_text"}')
                    return
                if not isinstance(text, str):
                    raise GatewayError("PROVIDER_PROTOCOL", "TTS text chunk must be a string")
                if not text.strip():
                    continue
                await ws.send(json.dumps({"event": "text", "text": text}, ensure_ascii=False))

        async def receive_audio():
            nonlocal total, tail
            while True:
                raw = await asyncio.wait_for(ws.recv(), timeout)
                if isinstance(raw, bytes):
                    pcm = tail + raw
                    tail = pcm[len(pcm) & ~1:]
                    pcm = pcm[:len(pcm) & ~1]
                    total += len(pcm)
                    if total > rate * 2 * 120:
                        raise GatewayError("AUDIO_LIMIT", "TTS audio exceeds 120 seconds")
                    for offset in range(0, len(pcm), 2048):
                        await output(pcm[offset:offset + 2048])
                    continue
                try:
                    item = json.loads(raw)
                except (ValueError, TypeError, UnicodeDecodeError) as exc:
                    raise GatewayError("PROVIDER_PROTOCOL", "TTS returned invalid event") from exc
                if not isinstance(item, dict):
                    raise GatewayError("PROVIDER_PROTOCOL", "TTS returned invalid event")
                if item.get("event") != "finish":
                    continue
                code = item.get("code")
                if code != "success":
                    diagnostics = {"provider": "TTS"}
                    if isinstance(code, str) and re.fullmatch(r"[a-z_]{1,32}", code):
                        diagnostics["code"] = code
                    raise GatewayError("PROVIDER_REJECTED", "TTS rejected the request", diagnostics=diagnostics)
                if not sent_finish or tail or not total:
                    raise GatewayError("AUDIO_FORMAT", "TTS ended with empty or incomplete PCM")
                return

        async with asyncio.TaskGroup() as group:
            group.create_task(send_text())
            group.create_task(receive_audio())


async def _synthesize_senseaudio(config, chunks, output, progress):
    timeout = float(config.get("timeout_seconds", 60))
    rate = int(config["sample_rate"])
    async with open_provider(config, tts=True) as ws:
        await expect(ws, "connected_success", "TTS", timeout)
        progress["tts_phase"] = "starting"
        await ws.send(json.dumps({
            "event": "task_start", "model": config["model"],
            "voice_setting": {"voice_id": config["voice_id"], "speed": config.get("speed", 1), "vol": config.get("vol", 1), "pitch": config.get("pitch", 0)},
            "audio_setting": {"format": "pcm", "sample_rate": rate, "channel": 1},
        }, ensure_ascii=False))
        await expect(ws, "task_started", "TTS", timeout)
        progress["tts_phase"] = "streaming"
        sent_finish = False
        total = 0
        tail = b""

        async def send_text():
            nonlocal sent_finish
            while True:
                text = await chunks.get()
                if text is None:
                    sent_finish = True
                    await ws.send('{"event":"task_finish"}')
                    progress["finish_sent"] = True
                    return
                if not isinstance(text, str):
                    raise GatewayError("PROVIDER_PROTOCOL", "TTS text chunk must be a string")
                if not text.strip():
                    progress["blank_chunks_skipped"] += 1
                    continue
                await ws.send(json.dumps({"event": "task_continue", "text": text}, ensure_ascii=False))
                progress["text_chunks_sent"] += 1
                progress["text_chars_sent"] += len(text)

        async def receive_audio():
            nonlocal total, tail
            while True:
                item = await provider_event(ws, "TTS", timeout)
                info = item.get("extra_info") or {}
                if not isinstance(info, dict):
                    raise GatewayError("PROVIDER_PROTOCOL", "TTS returned invalid audio metadata")
                if info and (info.get("audio_format", "pcm") != "pcm" or info.get("audio_channel", 1) != 1 or info.get("audio_sample_rate", rate) != rate):
                    raise GatewayError("AUDIO_FORMAT", "TTS returned an unexpected audio format")
                data = item.get("data") or {}
                encoded = data.get("audio") if isinstance(data, dict) else None
                if encoded:
                    try:
                        pcm = tail + bytes.fromhex(encoded)
                    except (TypeError, ValueError) as exc:
                        raise GatewayError("PROVIDER_PROTOCOL", "TTS returned invalid PCM") from exc
                    tail = pcm[len(pcm) & ~1:]
                    pcm = pcm[:len(pcm) & ~1]
                    total += len(pcm)
                    progress["audio_bytes_received"] = total
                    if total > rate * 2 * 120:
                        raise GatewayError("AUDIO_LIMIT", "TTS audio exceeds 120 seconds")
                    for offset in range(0, len(pcm), 2048):
                        await output(pcm[offset:offset + 2048])
                if item.get("event") == "task_finished":
                    if not sent_finish or tail or not total:
                        raise GatewayError("AUDIO_FORMAT", "TTS ended with empty or incomplete PCM")
                    return

        async with asyncio.TaskGroup() as group:
            group.create_task(send_text())
            group.create_task(receive_audio())
