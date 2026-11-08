"""WebSocket 语音网关：认证、会话、流量限制和播放确认。Python 3.11+。"""
from __future__ import annotations

import asyncio
import json
import logging
from collections import deque

from fastapi import WebSocket, WebSocketDisconnect

from .providers.streaming import complete, recognize, synthesize
from .errors import GatewayError, identity, public_error, failure_details
from .runtime import Runtime, Session, Turn

logger = logging.getLogger("uvicorn.error")


async def provider_call(stage: str, operation):
    try:
        return await operation
    except (GatewayError, TimeoutError, BaseExceptionGroup):
        # TaskGroup failures already carry the individual provider errors.
        # Wrapping them here would hide their code behind UPSTREAM_FAILED.
        raise
    except Exception as exc:
        raise GatewayError("UPSTREAM_FAILED", f"{stage} failed") from exc


async def stream_speech(config: dict, text: asyncio.Queue, output):
    # Reading cloud audio must not wait for the device's playback ACK window.
    # Keep generated PCM in bounded server memory, still forwarding first audio
    # immediately. Coalescing fragments bounds object overhead as well as bytes.
    pending = deque()
    available = asyncio.Event()
    queued = 0
    finished = False
    limit = int(config["sample_rate"]) * 2 * 120

    async def enqueue(pcm):
        nonlocal queued
        if queued + len(pcm) > limit:
            raise GatewayError("AUDIO_LIMIT", "Speech backlog exceeds 120 seconds")
        queued += len(pcm)
        offset = 0
        if pending and len(pending[-1]) < 2048:
            count = min(2048 - len(pending[-1]), len(pcm))
            pending[-1].extend(pcm[:count])
            offset = count
        while offset < len(pcm):
            pending.append(bytearray(pcm[offset:offset + 2048]))
            offset += 2048
        available.set()

    async def generate():
        nonlocal finished
        await synthesize(config, text, enqueue)
        finished = True
        available.set()

    async def deliver():
        nonlocal queued
        while True:
            if pending:
                pcm = pending.popleft()
                queued -= len(pcm)
                await output(bytes(pcm))
            elif finished:
                return
            else:
                available.clear()
                await available.wait()

    async with asyncio.TaskGroup() as group:
        group.create_task(generate())
        group.create_task(deliver())


class Connection:
    def __init__(self, socket: WebSocket, gateway: Runtime, identifier: str):
        self.socket, self.gateway, self.identifier = socket, gateway, identifier
        self.phase = "idle"
        self.task: asyncio.Task | None = None
        self.audio: asyncio.Queue = asyncio.Queue(maxsize=16)
        self.send_lock = asyncio.Lock()
        self.credit = asyncio.Condition()
        self.sent = self.played = self.received = 0
        self.input_ready = False
        self.reserved: Turn | None = None

    def release(self):
        if self.reserved is not None:
            self.reserved.release()
            self.reserved = None

    async def stop_turn(self):
        try:
            if self.task is not None:
                self.task.cancel()
                await asyncio.gather(self.task, return_exceptions=True)
        finally:
            self.task = None
            self.release()
        self.phase = "idle"
        self.input_ready = False
        self.audio = asyncio.Queue(maxsize=16)
        self.sent = self.played = self.received = 0

    async def control(self, kind: str, **fields):
        async with self.send_lock:
            await self.socket.send_json({"type": kind, **fields})

    async def send_audio(self, pcm: bytes):
        window = self.gateway.config["server"]["audio_window_bytes"]
        async with self.credit:
            await asyncio.wait_for(self.credit.wait_for(lambda: self.sent - self.played + len(pcm) <= window), 15)
            self.sent += len(pcm)
        async with self.send_lock:
            await self.socket.send_bytes(pcm)

    async def recording_ready(self):
        self.input_ready = True
        await self.control("recording", sample_rate=16000, channels=1)

    async def audio_input(self):
        while True:
            chunk = await self.audio.get()
            if chunk is None:
                if self.received < 9600:
                    raise GatewayError("TOO_SHORT", "Recording is too short")
                return
            yield chunk

    async def respond(self, text: str, session: Session):
        self.phase = "responding"
        await self.control("thinking")
        config = self.gateway.config
        await self.control("transcript", text=text)
        await self.control("audio_start", sample_rate=config["tts"]["sample_rate"], channels=1, format="pcm_s16le")
        chunks: asyncio.Queue = asyncio.Queue(maxsize=8)
        async with asyncio.TaskGroup() as group:
            llm = group.create_task(provider_call("LLM", complete(config["llm"], config["assistant"], session.history, text, chunks)))
            group.create_task(provider_call("TTS/output", stream_speech(config["tts"], chunks, self.send_audio)))
        # Explicit end permits the device to play a short final prebuffer, even
        # when it is below the normal playback threshold.
        await self.control("audio_end", bytes=self.sent)
        async with self.credit:
            await asyncio.wait_for(self.credit.wait_for(lambda: self.played == self.sent), 15)
        reply = llm.result()
        session.commit(text, reply, config["assistant"]["history_turns"])
        return reply

    async def run_turn(self, session: Session, text: str | None):
        error = None
        reply = ""
        try:
            async with asyncio.timeout(self.gateway.config["server"]["turn_timeout_seconds"]):
                if text is None:
                    text = await asyncio.wait_for(provider_call("STT", recognize(self.gateway.config["stt"], self.audio_input(), self.recording_ready)), self.gateway.config["server"]["max_record_seconds"] + 30)
                reply = await self.respond(text, session)
        except asyncio.CancelledError:
            raise
        except Exception as exc:
            error = public_error(exc)
            logger.warning("Voice turn failed: phase=%s input_bytes=%d sent_bytes=%d ack_bytes=%d pending_bytes=%d details=%r",
                           self.phase, self.received, self.sent, self.played, self.sent - self.played,
                           failure_details(exc, self.gateway.config))
        finally:
            self.phase = "idle"
            self.input_ready = False
            self.release()
        if error:
            await self.control("error", code=error.code, message=str(error))
            await self.socket.close(code=1011)
        else:
            await self.control("done", reply=reply)

    async def start(self, command: dict):
        if self.phase != "idle" or (self.task and not self.task.done()):
            raise GatewayError("BUSY", "A turn is already active")
        text = command.get("text") if command["type"] == "text" else None
        if command["type"] == "text":
            if not isinstance(text, str) or not text.strip() or len(text) > 4000:
                raise GatewayError("PROTOCOL", "text must contain 1-4000 characters")
            text = text.strip()
        elif command.get("sample_rate") != 16000 or command.get("channels") != 1:
            raise GatewayError("PROTOCOL", "Recording must be 16 kHz mono PCM16")
        self.reserved = self.gateway.reserve(self.identifier)
        session = self.reserved.session
        self.audio = asyncio.Queue(maxsize=16)
        self.sent = self.played = self.received = 0
        self.phase = "recording" if text is None else "responding"
        self.input_ready = False
        self.task = asyncio.create_task(self.run_turn(session, text))

    async def serve(self):
        await self.control("ready", protocol=1, audio_window_bytes=self.gateway.config["server"]["audio_window_bytes"])
        try:
            while True:
                message = await asyncio.wait_for(self.socket.receive(), self.gateway.config["server"]["idle_timeout_seconds"])
                if message["type"] == "websocket.disconnect":
                    break
                binary = message.get("bytes")
                if binary is not None:
                    if self.phase != "recording" or not self.input_ready or not binary or len(binary) > 3200 or len(binary) % 2:
                        raise GatewayError("PROTOCOL", "Invalid recording frame")
                    self.received += len(binary)
                    if self.received > self.gateway.config["server"]["max_record_seconds"] * 32000:
                        raise GatewayError("RECORDING_LIMIT", "Recording is too long")
                    await asyncio.wait_for(self.audio.put(binary), 3)
                    continue
                raw = message.get("text", "")
                if len(raw) > 8192:
                    raise GatewayError("PROTOCOL", "Control message is too large")
                try:
                    command = json.loads(raw)
                except (ValueError, TypeError) as exc:
                    raise GatewayError("PROTOCOL", "Invalid JSON control") from exc
                if not isinstance(command, dict):
                    raise GatewayError("PROTOCOL", "Control must be an object")
                kind = command.get("type")
                if kind in ("start", "text"):
                    await self.start(command)
                elif kind == "finish" and self.phase == "recording" and self.input_ready:
                    self.phase = "finishing"
                    await asyncio.wait_for(self.audio.put(None), 3)
                elif kind == "ack":
                    count = command.get("bytes")
                    if type(count) is not int or not self.played <= count <= self.sent or count % 2:
                        raise GatewayError("PROTOCOL", "Invalid playback acknowledgement")
                    async with self.credit:
                        self.played = count
                        self.credit.notify_all()
                elif kind == "cancel":
                    await self.stop_turn()
                    await self.control("cancelled")
                else:
                    raise GatewayError("PROTOCOL", "Unexpected control message")
        finally:
            await self.stop_turn()


def register(app, gateway: Runtime):
    config = gateway.config

    @app.websocket("/ws/v1/turn")
    async def turn(socket: WebSocket):
        try:
            identifier = identity(socket.headers, config["server"]["device_token"])
        except GatewayError:
            await socket.close(code=1008)
            return
        if gateway.connections >= config["server"]["max_connections"]:
            await socket.close(code=1013)
            return
        gateway.connections += 1
        try:
            await socket.accept()
            await Connection(socket, gateway, identifier).serve()
        except (WebSocketDisconnect, RuntimeError):
            pass
        except Exception as exc:
            error = public_error(exc)
            try:
                await socket.send_json({"type": "error", "code": error.code, "message": str(error)})
                await socket.close(code=1008 if isinstance(exc, GatewayError) else 1011)
            except (WebSocketDisconnect, RuntimeError):
                pass
        finally:
            gateway.connections -= 1
