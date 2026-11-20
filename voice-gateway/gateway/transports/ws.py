"""WebSocket v1: per-connection turn state machine with playback credit.

Phases: idle -> recording -> finishing -> responding -> idle. Output audio is
limited to ``audio_window_bytes`` sent but not yet acknowledged by the device.
"""
from __future__ import annotations

import asyncio
import json
import logging

from fastapi import WebSocket, WebSocketDisconnect

from .. import timing
from ..config import WS_MAX_RECORD_SECONDS
from ..errors import GatewayError, failure_details, identity, public_error
from ..runtime import Runtime, Session, Turn

logger = logging.getLogger("uvicorn.error")

INPUT_RATE = 16000
MAX_INPUT_FRAME = 3200
MIN_INPUT_BYTES = 9600  # 0.3 s of 16 kHz mono PCM16
ACK_TIMEOUT = 15


class Connection:
    def __init__(self, socket: WebSocket, runtime: Runtime, settings, pipeline, identifier: str):
        self.socket, self.runtime, self.identifier = socket, runtime, identifier
        self.server, self.assistant, self.pipeline = settings.server, settings.assistant, pipeline
        self.secrets = settings.secrets
        self.max_record_seconds = min(self.server["max_record_seconds"], WS_MAX_RECORD_SECONDS)
        self.phase = "idle"
        self.task: asyncio.Task | None = None
        self.timeline: timing.Timeline | None = None
        self.reserved: Turn | None = None
        self.send_lock = asyncio.Lock()
        self.credit = asyncio.Condition()
        self.reset()

    def reset(self):
        self.phase = "idle"
        self.input_ready = False
        self.audio: asyncio.Queue = asyncio.Queue(maxsize=16)
        self.sent = self.played = self.received = 0

    def release(self):
        if self.reserved is not None:
            self.reserved.release()
            self.reserved = None

    async def stop_turn(self):
        try:
            if self.task is not None:
                self.task.cancel()
                await asyncio.gather(self.task, return_exceptions=True)
                if self.timeline is not None and "end" not in self.timeline.points:
                    # A task cancelled before its first step never enters run_turn.
                    with timing.turn(self.timeline):
                        if self.timeline.status == "ok":
                            self.timeline.status = "cancelled"
        finally:
            self.task = None
            self.timeline = None
            self.release()
        self.reset()

    async def control(self, kind: str, **fields):
        async with self.send_lock:
            await self.socket.send_json({"type": kind, **fields})

    async def send_audio(self, pcm: bytes):
        window = self.server["audio_window_bytes"]
        async with self.credit, asyncio.timeout(ACK_TIMEOUT):
            await self.credit.wait_for(lambda: self.sent - self.played + len(pcm) <= window)
            self.sent += len(pcm)
        async with self.send_lock:
            await self.socket.send_bytes(pcm)

    async def recording_ready(self):
        self.input_ready = True
        await self.control("recording", sample_rate=INPUT_RATE, channels=1)

    async def audio_input(self):
        while (chunk := await self.audio.get()) is not None:
            yield chunk
        if self.received < MIN_INPUT_BYTES:
            raise GatewayError("TOO_SHORT", "Recording is too short")

    async def respond(self, text: str, session: Session, captions: bool) -> str:
        self.phase = "responding"
        await self.control("thinking")
        await self.control("transcript", text=text)
        await self.control("audio_start", sample_rate=self.pipeline.sample_rate, channels=1, format="pcm_s16le")
        async def send_caption(piece: str):
            await self.control("reply_text", text=piece)

        if captions:
            reply = await self.pipeline.respond(session.history, text, self.send_audio, on_text=send_caption)
        else:
            reply = await self.pipeline.respond(session.history, text, self.send_audio)
        # An explicit end lets the device play a final prebuffer below its threshold.
        await self.control("audio_end", bytes=self.sent)
        timing.mark("audio_end")
        async with self.credit, asyncio.timeout(ACK_TIMEOUT):
            await self.credit.wait_for(lambda: self.played == self.sent)
        session.commit(text, reply, self.assistant["history_turns"])
        return reply

    async def run_turn(self, session: Session, text: str | None, captions: bool,
                       timeline: timing.Timeline):
        with timing.turn(timeline):
            error, reply = None, ""
            try:
                async with asyncio.timeout(self.server["turn_timeout_seconds"]):
                    if text is None:
                        async with asyncio.timeout(self.max_record_seconds + 30):
                            text = await self.pipeline.recognize(INPUT_RATE, self.audio_input(), self.recording_ready)
                    reply = await self.respond(text, session, captions)
            except asyncio.CancelledError:
                raise
            except Exception as exc:
                error = public_error(exc)
                timeline.status = error.code
                logger.warning("Voice turn failed: phase=%s input_bytes=%d sent_bytes=%d ack_bytes=%d details=%r",
                               self.phase, self.received, self.sent, self.played,
                               failure_details(exc, self.secrets))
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
        text = None
        if command["type"] == "text":
            text = command.get("text")
            if not isinstance(text, str) or not text.strip() or len(text) > 4000:
                raise GatewayError("PROTOCOL", "text must contain 1-4000 characters")
            text = text.strip()
        elif command.get("sample_rate") != INPUT_RATE or command.get("channels") != 1:
            raise GatewayError("PROTOCOL", "Recording must be 16 kHz mono PCM16")
        timeline = timing.Timeline("ws", self.pipeline.routes, voice=text is None)
        self.reserved = self.runtime.reserve(self.identifier)
        self.timeline = timeline
        self.reset()
        self.phase = "recording" if text is None else "responding"
        self.task = asyncio.create_task(self.run_turn(
            self.reserved.session, text, command.get("captions") is True, timeline))

    async def recording_frame(self, data: bytes):
        if self.phase != "recording" or not self.input_ready or not data \
                or len(data) > MAX_INPUT_FRAME or len(data) % 2:
            raise GatewayError("PROTOCOL", "Invalid recording frame")
        self.received += len(data)
        if self.received > self.max_record_seconds * INPUT_RATE * 2:
            raise GatewayError("RECORDING_LIMIT", "Recording is too long")
        async with asyncio.timeout(3):
            await self.audio.put(data)

    async def acknowledge(self, count):
        if type(count) is not int or not self.played <= count <= self.sent or count % 2:
            raise GatewayError("PROTOCOL", "Invalid playback acknowledgement")
        async with self.credit:
            self.played = count
            self.credit.notify_all()

    async def serve(self):
        await self.control("ready", protocol=1, audio_window_bytes=self.server["audio_window_bytes"])
        try:
            while True:
                async with asyncio.timeout(self.server["idle_timeout_seconds"]):
                    message = await self.socket.receive()
                if message["type"] == "websocket.disconnect":
                    return
                if (data := message.get("bytes")) is not None:
                    await self.recording_frame(data)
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
                    self.timeline.mark("record_end")
                    self.phase = "finishing"
                    async with asyncio.timeout(3):
                        await self.audio.put(None)
                elif kind == "ack":
                    await self.acknowledge(command.get("bytes"))
                elif kind == "cancel":
                    await self.stop_turn()
                    await self.control("cancelled")
                else:
                    raise GatewayError("PROTOCOL", "Unexpected control message")
        except Exception as exc:
            if self.timeline and self.task and not self.task.done():
                self.timeline.status = public_error(exc).code
            raise
        finally:
            await self.stop_turn()


def register(app, runtime: Runtime, settings):
    server = settings.server

    @app.websocket("/ws/v1/turn")
    async def turn(socket: WebSocket):
        try:
            identifier = identity(socket.headers, server["device_token"])
        except GatewayError:
            await socket.close(code=1008)
            return
        if runtime.connections >= server["max_connections"]:
            await socket.close(code=1013)
            return
        runtime.connections += 1
        try:
            await socket.accept()
            await Connection(socket, runtime, settings, socket.app.state.pipelines["ws"], identifier).serve()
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
            runtime.connections -= 1
