"""WebSocket v1/v2: per-connection turn state machine with playback credit.

Phases: idle -> recording -> finishing -> responding -> idle. Output audio is
limited to ``audio_window_bytes`` sent but not yet acknowledged by the device.

Protocol v2 (docs/02-protocol-v2) is negotiated by a ``hello`` message after
``ready``; when no ``hello`` arrives the connection keeps the v1 behavior. In
v2 every turn-scoped downlink message echoes the device's ``turn_id`` and the
v2 capabilities enabled in ``hello_ack`` decide the extra behavior.
"""
from __future__ import annotations

import asyncio
import json
import logging

from fastapi import WebSocket, WebSocketDisconnect

from .. import timing
from ..end_of_turn import EndOfTurn
from ..config import WS_MAX_RECORD_SECONDS
from ..errors import GatewayError, failure_details, identity, public_error
from ..runtime import Runtime, Session, Turn
from . import protocol

logger = logging.getLogger("uvicorn.error")

INPUT_RATE = 16000
MAX_INPUT_FRAME = 3200
MIN_INPUT_BYTES = 9600  # 0.3 s of 16 kHz mono PCM16
ACK_TIMEOUT = 15
COMMAND_TIMEOUT = 3


class Connection:
    def __init__(self, socket: WebSocket, runtime: Runtime, settings, pipeline, identifier: str):
        self.socket, self.runtime, self.identifier = socket, runtime, identifier
        self.server, self.assistant, self.pipeline = settings.server, settings.assistant, pipeline
        self.secrets = settings.secrets
        self.max_record_seconds = min(self.server["max_record_seconds"], WS_MAX_RECORD_SECONDS)
        self.protocol = 1
        self.firmware = ""
        self.enabled: list[str] = []
        self.device_commands: set[str] = set()
        self.codecs = dict(protocol.AUDIO)
        self.hello_received = False
        self.ever_started = False
        self.command_waiters: dict[str, asyncio.Future] = {}
        self.command_serial = 0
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
        self.discard_input = False
        self.audio: asyncio.Queue = asyncio.Queue(maxsize=16)
        self.sent = self.played = self.received = 0
        self.turn_id: str | None = None
        self.context: dict = {}
        self.trigger: str | None = None
        self.end_mode = "manual"
        self.record_seconds = self.max_record_seconds
        self.auto_end = None
        for waiter in self.command_waiters.values():
            if not waiter.done():
                waiter.cancel()
        self.command_waiters.clear()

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
        payload = {"type": kind, **fields}
        if self.turn_id is not None and self.protocol == 2 and "turn_id" in self.enabled \
                and kind != "cancelled":
            payload["turn_id"] = self.turn_id
        async with self.send_lock:
            await self.socket.send_json(payload)

    async def send_error(self, error: GatewayError):
        await self.control("error", code=error.code, message=str(error))

    def keeps_alive(self, code: str) -> bool:
        """Turn-level failures keep the v2 connection when the device asked for it."""
        return (self.protocol == 2 and "keep_alive_on_error" in self.enabled
                and code not in ("PROTOCOL", "UNAUTHORIZED"))

    def accepts_turn(self, command: dict) -> bool:
        """Drop uplink messages that carry another turn's id without raising."""
        if self.protocol != 2 or "turn_id" not in self.enabled:
            return True
        provided = command.get("turn_id")
        if provided is None:  # v1-style message on a v2 connection: keep accepting
            return True
        if isinstance(provided, str) and provided == self.turn_id:
            return True
        logger.debug("Dropped %s for a stale turn", command.get("type"))
        return False

    def clear_turn(self, turn_id: str | None):
        if self.turn_id != turn_id:
            return
        self.turn_id = None
        self.context = {}
        self.trigger = None
        self.end_mode = "manual"

    async def hello(self, command: dict):
        if self.hello_received or self.ever_started:
            raise GatewayError("PROTOCOL", "hello must be sent once, before the first turn")
        negotiated = protocol.parse_hello(command)
        self.hello_received = True
        self.protocol = 2
        self.firmware = negotiated.firmware
        self.enabled = negotiated.enabled
        self.device_commands = set(negotiated.commands)
        self.codecs = negotiated.audio
        logger.info("WS protocol v2 negotiated: firmware=%r enabled=%s audio=%s",
                    self.firmware[:48], ",".join(self.enabled) or "-", self.codecs["downlink"])
        await self.control("hello_ack", protocol=2, enabled=list(self.enabled), audio=self.codecs)

    async def send_command(self, name: str, args: dict | None = None,
                           timeout: float | None = None) -> dict:
        """Send a v2 device command and wait for its result.

        Returns ``{"ok": True, "data": ...}`` on success and
        ``{"ok": False, "error": code}`` on failure (``UNSUPPORTED`` for a
        command the device did not declare, ``TIMEOUT`` after the 3 s budget).
        """
        if self.protocol != 2 or "commands" not in self.enabled:
            return {"ok": False, "error": "UNSUPPORTED"}
        if not isinstance(name, str) or not protocol.COMMAND_NAME.fullmatch(name) \
                or name not in self.device_commands:
            logger.debug("Refused a command the device did not declare")
            return {"ok": False, "error": "UNSUPPORTED"}
        if self.phase == "idle":
            logger.debug("Refused a command outside a turn")
            return {"ok": False, "error": "FAILED"}
        self.command_serial += 1
        command_id = f"c{self.command_serial}"
        waiter: asyncio.Future = asyncio.get_running_loop().create_future()
        self.command_waiters[command_id] = waiter
        try:
            await self.control("command", id=command_id, name=name,
                               args=args if isinstance(args, dict) else {})
            async with asyncio.timeout(COMMAND_TIMEOUT if timeout is None else timeout):
                return await waiter
        except TimeoutError:
            logger.debug("Device command timed out")
            return {"ok": False, "error": "TIMEOUT"}
        finally:
            self.command_waiters.pop(command_id, None)

    async def command_result(self, command: dict):
        result = protocol.parse_command_result(command)
        waiter = self.command_waiters.get(result.id)
        if waiter is None or waiter.done():
            logger.debug("Ignored command_result for an unknown command")
            return
        if result.ok:
            waiter.set_result({"ok": True, "data": result.data if result.data is not None else {}})
        else:
            waiter.set_result({"ok": False, "error": result.error or "FAILED"})

    async def speech_end(self, reason: str):
        async with self.send_lock:
            if self.phase != "recording":
                return
            payload = {"type": "speech_end", "reason": reason}
            if self.turn_id is not None and "turn_id" in self.enabled:
                payload["turn_id"] = self.turn_id
            await self.socket.send_json(payload)

    def speech_end_handler(self):
        if self.protocol == 2 and "speech_end" in self.enabled and self.end_mode == "auto":
            return EndOfTurn(self.assistant["auto_end"], self.record_seconds, self.speech_end)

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
        if self.auto_end:
            self.auto_end.start()

    async def audio_input(self):
        while (chunk := await self.audio.get()) is not None:
            yield chunk
        if self.auto_end and self.auto_end.reason == "no_speech":
            raise GatewayError("NO_SPEECH", "No speech was recognized", 422)
        if self.received < MIN_INPUT_BYTES:
            raise GatewayError("TOO_SHORT", "Recording is too short")

    async def respond(self, text: str, session: Session, captions: bool, context: dict) -> str:
        self.phase = "responding"
        await self.control("thinking")
        await self.control("transcript", text=text)
        await self.control("audio_start", sample_rate=self.pipeline.sample_rate, channels=1,
                           format=self.codecs["downlink"])
        commands = self.send_command if "commands" in self.enabled else None
        async def send_caption(piece: str):
            await self.control("reply_text", text=piece)

        if captions:
            reply = await self.pipeline.respond(session.history, text, self.send_audio, on_text=send_caption,
                                                context=context, commands=commands)
        else:
            reply = await self.pipeline.respond(session.history, text, self.send_audio,
                                                context=context, commands=commands)
        # An explicit end lets the device play a final prebuffer below its threshold.
        await self.control("audio_end", bytes=self.sent)
        timing.mark("audio_end")
        async with self.credit, asyncio.timeout(ACK_TIMEOUT):
            await self.credit.wait_for(lambda: self.played == self.sent)
        session.commit(text, reply, self.assistant["history_turns"])
        return reply

    async def run_turn(self, session: Session, text: str | None, captions: bool,
                       timeline: timing.Timeline):
        turn_id = self.turn_id
        self.auto_end = self.speech_end_handler()
        with timing.turn(timeline):
            error, reply = None, ""
            try:
                async with asyncio.timeout(self.server["turn_timeout_seconds"]):
                    if text is None:
                        async with asyncio.timeout(self.max_record_seconds + 30):
                            text = await self.pipeline.recognize(INPUT_RATE, self.audio_input(),
                                                                 self.recording_ready,
                                                                 on_speech_end=self.auto_end)
                    reply = await self.respond(text, session, captions, self.context)
            except asyncio.CancelledError:
                raise
            except Exception as exc:
                error = public_error(exc)
                self.discard_input = self.keeps_alive(error.code)
                if self.discard_input:
                    # Release a receiver already waiting on a full recording queue.
                    while not self.audio.empty():
                        self.audio.get_nowait()
                timeline.status = error.code
                logger.warning("Voice turn failed: phase=%s input_bytes=%d sent_bytes=%d ack_bytes=%d details=%r",
                               self.phase, self.received, self.sent, self.played,
                               failure_details(exc, self.secrets))
            finally:
                if self.auto_end:
                    await self.auto_end.stop()
                self.phase = "idle"
                self.input_ready = False
                self.release()
            if error:
                await self.control("error", code=error.code, message=str(error))
                if self.discard_input:
                    logger.debug("Kept the WS connection open after a failed turn: code=%s", error.code)
                    self.clear_turn(turn_id)
                else:
                    await self.socket.close(code=1011)
            else:
                await self.control("done", reply=reply)
                self.clear_turn(turn_id)

    async def start(self, command: dict):
        if self.phase != "idle":
            raise GatewayError("BUSY", "A turn is already active")
        if self.task is not None and not self.task.done():
            # The device may already have received the terminal message.
            await self.task
        self.ever_started = True
        self.turn_id, self.context, self.trigger, self.end_mode = None, {}, None, "manual"
        text = None
        turn_id, context, trigger, end_mode = None, {}, None, "manual"
        if self.protocol == 2:
            # turn_id only becomes mandatory when the capability is enabled; a
            # device that did not negotiate it may still send a valid id.
            if "turn_id" in self.enabled:
                turn_id = protocol.parse_turn_id(command)
            else:
                provided = command.get("turn_id")
                if isinstance(provided, str) and protocol.TURN_ID.fullmatch(provided):
                    turn_id = provided
                elif provided is not None:
                    raise GatewayError("PROTOCOL", "turn_id must be 1-32 characters: [A-Za-z0-9_-]")
            if "context" in command:
                if "context" in self.enabled:
                    context = protocol.parse_context(command["context"])
                else:
                    logger.debug("Ignored context: the capability was not enabled")
            if command["type"] == "start":
                trigger = protocol.parse_trigger(command)
                end_mode = protocol.parse_end_mode(command)
        if command["type"] == "text":
            text = command.get("text")
            if not isinstance(text, str) or not text.strip() or len(text) > 4000:
                raise GatewayError("PROTOCOL", "text must contain 1-4000 characters")
            text = text.strip()
        elif command.get("sample_rate") != INPUT_RATE or command.get("channels") != 1:
            raise GatewayError("PROTOCOL", "Recording must be 16 kHz mono PCM16")
        record_seconds = self.max_record_seconds
        if end_mode == "auto":
            limit = command.get("max_seconds", record_seconds)
            if type(limit) is not int or not 1 <= limit <= 120:
                raise GatewayError("PROTOCOL", "max_seconds must be an integer from 1 to 120")
            record_seconds = min(limit, record_seconds)
        timeline = timing.Timeline("ws", self.pipeline.routes, voice=text is None,
                                   protocol=self.protocol, trigger=trigger)
        self.reserved = self.runtime.reserve(self.identifier)
        self.timeline = timeline
        self.reset()
        self.turn_id, self.context, self.trigger, self.end_mode = turn_id, context, trigger, end_mode
        self.record_seconds = record_seconds
        self.phase = "recording" if text is None else "responding"
        self.task = asyncio.create_task(self.run_turn(
            self.reserved.session, text, command.get("captions") is True, timeline))

    async def recording_frame(self, data: bytes):
        if not data or len(data) > MAX_INPUT_FRAME or len(data) % 2:
            raise GatewayError("PROTOCOL", "Invalid recording frame")
        if self.discard_input:
            # A kept-alive turn already failed; audio still in flight is dropped.
            return
        if self.phase != "recording" or not self.input_ready:
            raise GatewayError("PROTOCOL", "Invalid recording frame")
        remaining = self.record_seconds * INPUT_RATE * 2 - self.received
        if len(data) > remaining:
            if not self.auto_end:
                raise GatewayError("RECORDING_LIMIT", "Recording is too long")
            data = data[:remaining]
            if not data:
                return
        self.received += len(data)
        async with asyncio.timeout(3):
            await self.audio.put(data)

    async def acknowledge(self, count):
        if type(count) is not int or not self.played <= count <= self.sent or count % 2:
            raise GatewayError("PROTOCOL", "Invalid playback acknowledgement")
        async with self.credit:
            self.played = count
            self.credit.notify_all()

    async def dispatch(self, command: dict):
        kind = command.get("type")
        if self.discard_input and kind in ("finish", "ack"):
            # Late uplink traffic of a turn that was already kept alive on error.
            return
        if kind in ("start", "text"):
            await self.start(command)
        elif kind == "hello":
            await self.hello(command)
        elif kind == "command_result":
            if self.accepts_turn(command):
                await self.command_result(command)
        elif kind == "finish":
            if not self.accepts_turn(command):
                return
            if self.phase != "recording" or not self.input_ready:
                raise GatewayError("PROTOCOL", "Unexpected control message")
            self.timeline.mark("record_end")
            self.phase = "finishing"
            if self.auto_end:
                await self.auto_end.stop()
            async with asyncio.timeout(3):
                await self.audio.put(None)
        elif kind == "ack":
            if self.accepts_turn(command):
                await self.acknowledge(command.get("bytes"))
        elif kind == "cancel":
            if not self.accepts_turn(command):
                return
            await self.stop_turn()
            await self.control("cancelled")
        else:
            raise GatewayError("PROTOCOL", "Unexpected control message")

    async def serve(self):
        await self.control("ready", protocol=1, protocols=[1, 2],
                           audio_window_bytes=self.server["audio_window_bytes"])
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
                await self.dispatch(command)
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
        connection = None
        try:
            await socket.accept()
            connection = Connection(socket, runtime, settings, socket.app.state.pipelines["ws"], identifier)
            await connection.serve()
        except (WebSocketDisconnect, RuntimeError):
            pass
        except Exception as exc:
            error = public_error(exc)
            try:
                if connection is not None:
                    await connection.send_error(error)
                else:
                    await socket.send_json({"type": "error", "code": error.code, "message": str(error)})
                await socket.close(code=1008 if isinstance(exc, GatewayError) else 1011)
            except (WebSocketDisconnect, RuntimeError):
                pass
        finally:
            runtime.connections -= 1
