"""Protocol v2 tests for the WebSocket transport (docs/02-protocol-v2 §6)."""
import asyncio
import json
import logging
import time

import pytest
from starlette.websockets import WebSocketDisconnect

from gateway.end_of_turn import EndOfTurn
from gateway.errors import GatewayError
from gateway.pipeline import context_prompt
from gateway.transports import ws
from helpers import FakeTTS, config, headers, running

AUDIO = {"downlink": ["pcm_s16le"], "uplink": ["pcm_s16le"]}
CAPABILITIES = ["turn_id", "keep_alive_on_error", "context", "commands", "speech_end"]
CONTEXT = {"time": "2026-11-20T21:05:12+08:00", "timezone": "Asia/Shanghai",
           "time_source": "ntp", "indoor": {"temperature_c": 22.4, "humidity_pct": 41.0},
           "volume": 12, "light": {"on": False}}


def hello(**overrides):
    message = {"type": "hello", "protocol": 2, "firmware": "portable-test",
               "capabilities": list(CAPABILITIES), "commands": ["echo"], "audio": AUDIO}
    message.update(overrides)
    return message


def connect(client):
    return client.websocket_connect("/ws/v1/turn", headers=headers())


def negotiate(socket, **overrides):
    """Receive ready, send hello, return the hello_ack."""
    socket.receive_json()
    socket.send_json(hello(**overrides))
    return socket.receive_json()


def collect(socket, turn_id=None):
    """Read one turn to `done`, acknowledging audio; return the control frames."""
    received, controls = 0, []
    while True:
        event = socket.receive()
        if event.get("bytes") is not None:
            received += len(event["bytes"])
            ack = {"type": "ack", "bytes": received}
            if turn_id is not None:
                ack["turn_id"] = turn_id
            socket.send_json(ack)
            continue
        control = json.loads(event["text"])
        controls.append(control)
        assert control["type"] != "error", control
        if control["type"] == "done":
            return controls


def record(socket, turn_id=None):
    message = {"type": "start", "sample_rate": 16000, "channels": 1}
    if turn_id is not None:
        message["turn_id"] = turn_id
    socket.send_json(message)
    recording = socket.receive_json()
    assert recording["type"] == "recording"
    for _ in range(3):
        socket.send_bytes(b"\x00\x00" * 1600)
    finish = {"type": "finish"}
    if turn_id is not None:
        finish["turn_id"] = turn_id
    socket.send_json(finish)


def timing_rows(caplog):
    return [dict(field.split("=", 1) for field in message.split()[3:])
            for message in caplog.messages if message.startswith("Voice turn timing: ")]


# Compatibility -------------------------------------------------------------


def test_v1_without_hello_keeps_existing_behavior():
    with running(config("ws")) as (app, client):
        with connect(client) as socket:
            assert socket.receive_json() == {"type": "ready", "protocol": 1, "protocols": [1, 2],
                                             "audio_window_bytes": 65536}
            socket.send_json({"type": "text", "text": "你好", "captions": True})
            controls = collect(socket)
            assert [control["type"] for control in controls] == [
                "thinking", "transcript", "audio_start", "reply_text", "audio_end", "done"]
            assert all("turn_id" not in control for control in controls)
            record(socket)
            controls = collect(socket)
            assert [control["type"] for control in controls] == [
                "thinking", "transcript", "audio_start", "audio_end", "done"]
            assert all("turn_id" not in control for control in controls)
        assert len(app.state.runtime.sessions["test"].history) == 4
        assert app.state.runtime.active == 0


def test_hello_ack_is_intersection_in_device_order():
    with running(config("ws")) as (_, client):
        with connect(client) as socket:
            socket.receive_json()
            socket.send_json(hello(capabilities=["speech_end", "turn_id", "unknown",
                                                 "commands", "context", "turn_id"]))
            assert socket.receive_json() == {
                "type": "hello_ack", "protocol": 2,
                "enabled": ["speech_end", "turn_id", "commands", "context"],
                "audio": {"downlink": "pcm_s16le", "uplink": "pcm_s16le"}}


def test_hello_audio_without_pcm_is_protocol():
    with running(config("ws")) as (_, client):
        with connect(client) as socket:
            socket.receive_json()
            socket.send_json(hello(audio={"downlink": ["opus"], "uplink": ["pcm_s16le"]}))
            assert socket.receive_json()["code"] == "PROTOCOL"
            with pytest.raises(WebSocketDisconnect):
                socket.receive_json()


def test_repeated_hello_is_protocol():
    with running(config("ws")) as (_, client):
        with connect(client) as socket:
            negotiate(socket)
            socket.send_json(hello())
            assert socket.receive_json()["code"] == "PROTOCOL"
            with pytest.raises(WebSocketDisconnect):
                socket.receive_json()


def test_late_hello_after_first_turn_is_protocol():
    with running(config("ws")) as (_, client):
        with connect(client) as socket:
            socket.receive_json()
            socket.send_json({"type": "text", "text": "你好"})
            collect(socket)
            socket.send_json(hello())
            assert socket.receive_json()["code"] == "PROTOCOL"
            with pytest.raises(WebSocketDisconnect):
                socket.receive_json()


# turn_id -------------------------------------------------------------------


def test_v2_turn_echoes_turn_id_on_every_downlink():
    with running(config("ws")) as (_, client):
        with connect(client) as socket:
            assert negotiate(socket)["enabled"] == CAPABILITIES
            socket.send_json({"type": "text", "text": "你好", "captions": True, "turn_id": "t1"})
            controls = collect(socket, turn_id="t1")
            assert [control["type"] for control in controls] == [
                "thinking", "transcript", "audio_start", "reply_text", "audio_end", "done"]
            assert {control["turn_id"] for control in controls} == {"t1"}


def test_stale_ack_and_cancel_are_dropped_silently():
    with running(config("ws")) as (_, client):
        with connect(client) as socket:
            negotiate(socket, capabilities=["turn_id"])
            socket.send_json({"type": "text", "text": "你好", "turn_id": "t1"})
            for kind in ("thinking", "transcript", "audio_start"):
                assert socket.receive_json()["type"] == kind
            pcm = socket.receive_bytes()
            assert pcm
            socket.send_json({"type": "ack", "turn_id": "t0", "bytes": len(pcm) + 1000})
            socket.send_json({"type": "cancel", "turn_id": "t0"})
            socket.send_json({"type": "ack", "turn_id": "t1", "bytes": len(pcm)})
            controls = []
            while True:
                event = socket.receive()
                assert event.get("bytes") is None
                control = json.loads(event["text"])
                controls.append(control)
                if control["type"] == "done":
                    break
            assert [control["type"] for control in controls] == ["audio_end", "done"]
            assert all(control["turn_id"] == "t1" for control in controls)


def test_stale_finish_does_not_end_current_recording():
    with running(config("ws")) as (_, client):
        with connect(client) as socket:
            negotiate(socket, capabilities=["turn_id"])
            socket.send_json({"type": "start", "sample_rate": 16000, "channels": 1, "turn_id": "t1"})
            assert socket.receive_json()["type"] == "recording"
            socket.send_json({"type": "finish", "turn_id": "t0"})
            for _ in range(3):
                socket.send_bytes(b"\x00\x00" * 1600)
            socket.send_json({"type": "finish", "turn_id": "t1"})
            controls = collect(socket, turn_id="t1")
            assert controls[-1]["type"] == "done"


def test_v2_turn_requires_turn_id():
    with running(config("ws")) as (_, client):
        with connect(client) as socket:
            negotiate(socket, capabilities=["turn_id"])
            socket.send_json({"type": "text", "text": "你好"})
            assert socket.receive_json()["code"] == "PROTOCOL"
            with pytest.raises(WebSocketDisconnect):
                socket.receive_json()


def test_turn_id_is_optional_when_capability_is_not_enabled():
    with running(config("ws")) as (_, client):
        with connect(client) as socket:
            assert negotiate(socket, capabilities=["context"])["enabled"] == ["context"]
            socket.send_json({"type": "text", "text": "你好"})
            controls = collect(socket)
            assert [control["type"] for control in controls] == [
                "thinking", "transcript", "audio_start", "audio_end", "done"]
            assert all("turn_id" not in control for control in controls)


# keep_alive_on_error -------------------------------------------------------


def test_keep_alive_after_too_short_then_next_turn():
    with running(config("ws")) as (app, client):
        with connect(client) as socket:
            negotiate(socket, capabilities=["turn_id", "keep_alive_on_error"])
            socket.send_json({"type": "start", "sample_rate": 16000, "channels": 1, "turn_id": "t1"})
            assert socket.receive_json()["type"] == "recording"
            socket.send_bytes(b"\x00\x00" * 100)
            socket.send_json({"type": "finish", "turn_id": "t1"})
            assert socket.receive_json() == {"type": "error", "turn_id": "t1",
                                             "code": "TOO_SHORT",
                                             "message": "Recording is too short"}
            socket.send_json({"type": "text", "text": "你好", "turn_id": "t2"})
            controls = collect(socket, turn_id="t2")
            assert [control["type"] for control in controls] == [
                "thinking", "transcript", "audio_start", "audio_end", "done"]
            assert all(control["turn_id"] == "t2" for control in controls)
        assert app.state.runtime.active == 0


def test_keep_alive_ignores_audio_while_error_send_is_pending(monkeypatch):
    class InterruptedSTT:
        STREAMING = True
        RATES = frozenset({16000})

        async def transcribe(self, rate, audio, ready, on_speech_end=None):
            await ready()
            async for _ in audio:
                raise GatewayError("UPSTREAM_HTTP", "STT disconnected")

    trailing_frame = asyncio.Event()
    control = ws.Connection.control
    recording_frame = ws.Connection.recording_frame

    async def send(self, kind, **fields):
        await control(self, kind, **fields)
        if kind == "error" and fields.get("code") == "UPSTREAM_HTTP":
            # Keep the send pending until the receive loop handles a trailing frame.
            await asyncio.wait_for(trailing_frame.wait(), 2)

    async def receive(self, data):
        await recording_frame(self, data)
        if len(data) == 640:
            trailing_frame.set()

    monkeypatch.setattr(ws.Connection, "control", send)
    monkeypatch.setattr(ws.Connection, "recording_frame", receive)
    with running(config("ws"), stt=InterruptedSTT()) as (_, client):
        with connect(client) as socket:
            negotiate(socket, capabilities=["turn_id", "keep_alive_on_error"])
            socket.send_json({"type": "start", "sample_rate": 16000, "channels": 1, "turn_id": "t1"})
            assert socket.receive_json()["type"] == "recording"
            socket.send_bytes(bytes(3200))
            assert socket.receive_json()["code"] == "UPSTREAM_HTTP"
            socket.send_bytes(bytes(640))
            socket.send_json({"type": "finish", "turn_id": "t1"})
            socket.send_json({"type": "ack", "turn_id": "t1", "bytes": 200})
            socket.send_json({"type": "text", "text": "你好", "turn_id": "t2"})
            controls = collect(socket, turn_id="t2")
            assert [control["type"] for control in controls] == [
                "thinking", "transcript", "audio_start", "audio_end", "done"]
            assert all(control["turn_id"] == "t2" for control in controls)


def test_keep_alive_after_upstream_http_then_next_turn():
    class FlakyTTS(FakeTTS):
        fail = True

        async def synthesize(self, text, output):
            if FlakyTTS.fail:
                raise GatewayError("UPSTREAM_HTTP", "TTS returned HTTP 502")
            return await super().synthesize(text, output)

    with running(config("ws"), tts=FlakyTTS()) as (_, client):
        with connect(client) as socket:
            negotiate(socket, capabilities=["turn_id", "keep_alive_on_error"])
            socket.send_json({"type": "text", "text": "你好", "turn_id": "t1"})
            controls = []
            while True:
                control = socket.receive_json()
                controls.append(control)
                if control["type"] == "error":
                    assert control == {"type": "error", "turn_id": "t1",
                                       "code": "UPSTREAM_HTTP",
                                       "message": "TTS returned HTTP 502"}
                    break
            assert [control["type"] for control in controls] == [
                "thinking", "transcript", "audio_start", "error"]
            FlakyTTS.fail = False
            socket.send_json({"type": "text", "text": "再来", "turn_id": "t2"})
            controls = collect(socket, turn_id="t2")
            assert controls[-1]["type"] == "done"


def test_error_without_keep_alive_still_disconnects():
    with running(config("ws")) as (_, client):
        with connect(client) as socket:
            negotiate(socket, capabilities=["turn_id"])
            socket.send_json({"type": "start", "sample_rate": 16000, "channels": 1, "turn_id": "t1"})
            socket.receive_json()
            socket.send_bytes(b"\x00\x00" * 100)
            socket.send_json({"type": "finish", "turn_id": "t1"})
            assert socket.receive_json()["code"] == "TOO_SHORT"
            with pytest.raises(WebSocketDisconnect):
                socket.receive_json()


def test_protocol_always_disconnects_even_with_keep_alive():
    with running(config("ws")) as (_, client):
        with connect(client) as socket:
            negotiate(socket, capabilities=["turn_id", "keep_alive_on_error"])
            socket.send_json({"type": "text", "text": "你好", "turn_id": "bad id!"})
            assert socket.receive_json()["code"] == "PROTOCOL"
            with pytest.raises(WebSocketDisconnect):
                socket.receive_json()


# context -------------------------------------------------------------------


def test_context_is_passed_to_the_pipeline():
    captured = {}

    async def respond(history, text, output, on_text=None, *, context=None, commands=None):
        captured["context"] = context
        return "收到"

    with running(config("ws")) as (app, client):
        app.state.pipelines["ws"].respond = respond
        with connect(client) as socket:
            negotiate(socket, capabilities=["turn_id", "context"])
            socket.send_json({"type": "text", "text": "你好", "turn_id": "t1", "context": CONTEXT})
            controls = collect(socket, turn_id="t1")
            assert controls[-1]["type"] == "done"
    assert captured["context"] == CONTEXT


def test_invalid_context_fields_are_dropped(caplog):
    captured = {}
    raw = {"time": "2026-11-20T21:05:12+08:00", "time_source": "gps",
           "indoor": {"temperature_c": "hot", "humidity_pct": 41.0, "pressure": 1},
           "volume": "loud", "light": {"on": "yes"}, "unknown": {"x": 1}}

    async def respond(history, text, output, on_text=None, *, context=None, commands=None):
        captured["context"] = context
        return "收到"

    with caplog.at_level(logging.DEBUG, logger="uvicorn.error"):
        with running(config("ws")) as (app, client):
            app.state.pipelines["ws"].respond = respond
            with connect(client) as socket:
                negotiate(socket, capabilities=["turn_id", "context"])
                socket.send_json({"type": "text", "text": "你好", "turn_id": "t1", "context": raw})
                controls = collect(socket, turn_id="t1")
                assert controls[-1]["type"] == "done"
    assert captured["context"] == {"time": "2026-11-20T21:05:12+08:00",
                                   "indoor": {"humidity_pct": 41.0}}
    assert "volume" in caplog.text and "context" in caplog.text


def test_context_over_1_kib_is_protocol():
    with running(config("ws")) as (_, client):
        with connect(client) as socket:
            negotiate(socket, capabilities=["turn_id", "context"])
            socket.send_json({"type": "text", "text": "你好", "turn_id": "t1",
                              "context": {"timezone": "Asia/" + "A" * 1100}})
            assert socket.receive_json()["code"] == "PROTOCOL"
            with pytest.raises(WebSocketDisconnect):
                socket.receive_json()


def test_context_prompt_formats_valid_fields():
    line = context_prompt(CONTEXT)
    assert "2026-11-20T21:05:12+08:00" in line
    assert "22.4" in line and "41" in line
    assert "音量 12" in line and "关闭" in line
    assert "可能不准" not in line
    assert "可能不准" in context_prompt({"time": "2026-11-20T21:05:12+08:00",
                                         "time_source": "rtc"})
    assert "当前时间" not in context_prompt({"time": "2026-11-20T21:05:12+08:00",
                                             "time_source": "none"})
    assert context_prompt({}) == ""


# commands ------------------------------------------------------------------


@pytest.mark.parametrize("with_turn_id", [False, True])
def test_command_echo_round_trip_and_undeclared_command(with_turn_id):
    results = []
    turn = {"turn_id": "t1"} if with_turn_id else {}
    capabilities = ["turn_id", "commands"] if with_turn_id else ["commands"]

    async def respond(history, text, output, on_text=None, *, context=None, commands=None):
        results.append(await commands("echo", {"value": "hi"}))
        results.append(await commands("timer.set", {"seconds": 300}))
        return "收到"

    with running(config("ws")) as (app, client):
        app.state.pipelines["ws"].respond = respond
        with connect(client) as socket:
            assert negotiate(socket, capabilities=capabilities)["enabled"] == capabilities
            socket.send_json({"type": "text", "text": "你好", **turn})
            for kind in ("thinking", "transcript", "audio_start"):
                assert socket.receive_json()["type"] == kind
            assert socket.receive_json() == {"type": "command", "id": "c1", **turn,
                                             "name": "echo", "args": {"value": "hi"}}
            socket.send_json({"type": "command_result", "id": "c1", **turn,
                              "ok": True, "data": {"echo": {"value": "hi"}}})
            controls = []
            while True:
                control = socket.receive_json()
                controls.append(control)
                if control["type"] == "done":
                    break
            assert [control["type"] for control in controls] == ["audio_end", "done"]
    assert results == [{"ok": True, "data": {"echo": {"value": "hi"}}},
                       {"ok": False, "error": "UNSUPPORTED"}]


def test_command_timeout_returns_failure(monkeypatch):
    monkeypatch.setattr(ws, "COMMAND_TIMEOUT", 0.05)
    results = []

    async def respond(history, text, output, on_text=None, *, context=None, commands=None):
        started = time.monotonic()
        results.append(await commands("echo", {"value": "hi"}))
        results.append(time.monotonic() - started)
        return "收到"

    with running(config("ws")) as (app, client):
        app.state.pipelines["ws"].respond = respond
        with connect(client) as socket:
            negotiate(socket, capabilities=["turn_id", "commands"])
            socket.send_json({"type": "text", "text": "你好", "turn_id": "t1"})
            for kind in ("thinking", "transcript", "audio_start"):
                assert socket.receive_json()["type"] == kind
            assert socket.receive_json()["type"] == "command"  # the device never replies
            controls = []
            while True:
                control = socket.receive_json()
                controls.append(control)
                if control["type"] == "done":
                    break
            assert [control["type"] for control in controls] == ["audio_end", "done"]
    assert results[0] == {"ok": False, "error": "TIMEOUT"}
    assert 0.04 <= results[1] < 3


# speech_end ----------------------------------------------------------------


class SpeechEndSTT:
    STREAMING = True
    RATES = frozenset({16000})

    async def transcribe(self, rate, audio, ready, on_speech_end=None):
        await ready()
        signalled = False
        async for _ in audio:
            if not signalled and on_speech_end is not None:
                signalled = True
                await on_speech_end("vad")
        return "你好"


@pytest.mark.parametrize("with_turn_id", [False, True])
def test_speech_end_auto_mode_then_finish_finishes_turn(with_turn_id):
    turn_id = "t1" if with_turn_id else None
    turn = {"turn_id": turn_id} if with_turn_id else {}
    capabilities = ["turn_id", "speech_end"] if with_turn_id else ["speech_end"]
    with running(config("ws"), stt=SpeechEndSTT()) as (_, client):
        with connect(client) as socket:
            assert negotiate(socket, capabilities=capabilities)["enabled"] == capabilities
            socket.send_json({"type": "start", "sample_rate": 16000, "channels": 1,
                              "trigger": "wake", "end_mode": "auto", **turn})
            assert socket.receive_json() == {"type": "recording", "sample_rate": 16000,
                                             "channels": 1, **turn}
            for _ in range(3):
                socket.send_bytes(bytes(3200))
            assert socket.receive_json() == {"type": "speech_end", "reason": "vad", **turn}
            socket.send_json({"type": "finish", **turn})
            controls = collect(socket, turn_id=turn_id)
            assert [control["type"] for control in controls] == [
                "thinking", "transcript", "audio_start", "audio_end", "done"]
            assert all(control.get("turn_id") == turn_id for control in controls)


@pytest.mark.parametrize("case", ["manual", "capability_disabled"])
def test_speech_end_not_sent_unless_auto_and_enabled(case):
    capabilities = ["turn_id"] if case == "capability_disabled" else ["turn_id", "speech_end"]
    with running(config("ws"), stt=SpeechEndSTT()) as (_, client):
        with connect(client) as socket:
            negotiate(socket, capabilities=capabilities)
            start = {"type": "start", "sample_rate": 16000, "channels": 1, "turn_id": "t1",
                     "trigger": "button", "end_mode": "auto" if case == "capability_disabled" else "manual"}
            socket.send_json(start)
            assert socket.receive_json()["type"] == "recording"
            for _ in range(3):
                socket.send_bytes(b"\x00\x00" * 1600)
            socket.send_json({"type": "finish", "turn_id": "t1"})
            controls = collect(socket, turn_id="t1")
            assert "speech_end" not in [control["type"] for control in controls]
            assert controls[-1]["type"] == "done"


@pytest.mark.parametrize("reason", ["no_speech", "max_duration"])
def test_auto_end_deadline_and_connection_reuse(reason):
    cfg = config("ws")
    cfg["assistant"]["auto_end"] = {"no_speech_ms": 500 if reason == "no_speech" else 5000}

    class SilentSTT(SpeechEndSTT):
        async def transcribe(self, rate, audio, ready, on_speech_end=None):
            await ready()
            async for _ in audio:
                pass
            return "你好"

    capabilities = ["turn_id", "speech_end", "auto_end", "keep_alive_on_error"]
    with running(cfg, stt=SilentSTT()) as (_, client):
        with connect(client) as socket:
            assert negotiate(socket, capabilities=capabilities)["enabled"] == capabilities
            socket.send_json({"type": "start", "sample_rate": 16000, "channels": 1,
                              "turn_id": "t1", "end_mode": "auto", "max_seconds": 1})
            assert socket.receive_json()["type"] == "recording"
            for _ in range(3):
                socket.send_bytes(bytes(3200))
            assert socket.receive_json() == {"type": "speech_end", "reason": reason, "turn_id": "t1"}
            socket.send_json({"type": "finish", "turn_id": "t1"})
            if reason == "no_speech":
                assert socket.receive_json()["code"] == "NO_SPEECH"
            else:
                assert collect(socket, turn_id="t1")[-1]["type"] == "done"
            socket.send_json({"type": "text", "text": "下一轮", "turn_id": "t2"})
            assert collect(socket, turn_id="t2")[-1]["type"] == "done"


def test_auto_end_activity_cancels_the_previous_sentence_deadline():
    async def exercise():
        reasons = asyncio.Queue()
        detector = EndOfTurn({"grace_ms": 25, "no_speech_ms": 5000, "silence_ms": 800},
                             15, reasons.put)
        detector.start()
        try:
            await detector("vad")
            await detector("activity")
            await asyncio.sleep(0.06)
            assert reasons.empty()
            await detector("vad")
            assert await asyncio.wait_for(reasons.get(), 2) == "vad"
        finally:
            await detector.stop()

    asyncio.run(exercise())


# timing --------------------------------------------------------------------


def test_timing_log_includes_protocol_and_trigger(caplog):
    with caplog.at_level(logging.INFO, logger="uvicorn.error"):
        with running(config("ws")) as (_, client):
            with connect(client) as socket:
                negotiate(socket, capabilities=["turn_id"])
                socket.send_json({"type": "start", "sample_rate": 16000, "channels": 1,
                                  "turn_id": "t1", "trigger": "wake", "end_mode": "manual"})
                assert socket.receive_json()["type"] == "recording"
                for _ in range(3):
                    socket.send_bytes(b"\x00\x00" * 1600)
                socket.send_json({"type": "finish", "turn_id": "t1"})
                collect(socket, turn_id="t1")
    row, = timing_rows(caplog)
    assert row["protocol"] == "2" and row["trigger"] == "wake"
