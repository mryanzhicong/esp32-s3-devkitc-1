import asyncio
import json

import pytest
from starlette.websockets import WebSocketDisconnect

from gateway.config import validate
from gateway.errors import GatewayError
from gateway.runtime import Runtime
from gateway.transports.ws import Connection
from helpers import FakeTTS, config, headers, running


def consume(socket):
    """Read one turn, acknowledging audio, until done."""
    received, controls = 0, []
    while True:
        event = socket.receive()
        if event.get("bytes") is not None:
            received += len(event["bytes"])
            socket.send_json({"type": "ack", "bytes": received})
            continue
        control = json.loads(event["text"])
        controls.append(control["type"])
        assert control["type"] != "error", control
        if control["type"] == "done":
            return received, controls


def record(socket):
    socket.send_json({"type": "start", "sample_rate": 16000, "channels": 1})
    assert socket.receive_json() == {"type": "recording", "sample_rate": 16000, "channels": 1}
    for _ in range(3):
        socket.send_bytes(b"\x00\x00" * 1600)
    socket.send_json({"type": "finish"})


@pytest.mark.parametrize("mode", ["ws", "websocket"])
def test_ws_contract_voice_and_text(mode):
    with running(config(mode)) as (app, client):
        assert "/v1/turn" not in {route.path for route in app.routes}
        assert client.get("/health").json() == {"status": "ready", "transport": "websocket", "protocol": 1}
        with client.websocket_connect("/ws/v1/turn", headers=headers()) as socket:
            assert socket.receive_json() == {"type": "ready", "protocol": 1, "protocols": [1, 2],
                                             "audio_window_bytes": 65536}
            socket.send_json({"type": "text", "text": "你好"})
            count, events = consume(socket)
            assert count == 200 and events == ["thinking", "transcript", "audio_start", "audio_end", "done"]
            record(socket)
            assert consume(socket)[0] == 200
        assert len(app.state.runtime.sessions["test"].history) == 4
        assert app.state.runtime.active == 0


def test_ws_audio_start_reports_tts_rate():
    with running(config("ws")) as (_, client):
        with client.websocket_connect("/ws/v1/turn", headers=headers()) as socket:
            socket.receive_json()
            socket.send_json({"type": "text", "text": "你好"})
            assert socket.receive_json()["type"] == "thinking"
            assert socket.receive_json() == {"type": "transcript", "text": "你好"}
            assert socket.receive_json() == {"type": "audio_start", "sample_rate": 32000,
                                             "channels": 1, "format": "pcm_s16le"}


def test_ws_caption_opt_in_delivers_text_before_corresponding_audio():
    with running(config("ws")) as (_, client):
        with client.websocket_connect("/ws/v1/turn", headers=headers()) as socket:
            assert socket.receive_json()["type"] == "ready"
            socket.send_json({"type": "start", "sample_rate": 16000, "channels": 1, "captions": True})
            assert socket.receive_json()["type"] == "recording"
            for _ in range(3):
                socket.send_bytes(b"\x00\x00" * 1600)
            socket.send_json({"type": "finish"})
            assert socket.receive_json() == {"type": "thinking"}
            assert socket.receive_json() == {"type": "transcript", "text": "你好"}
            assert socket.receive_json()["type"] == "audio_start"
            assert socket.receive_json() == {"type": "reply_text", "text": "收到"}
            pcm = socket.receive_bytes()
            socket.send_json({"type": "ack", "bytes": len(pcm)})
            assert socket.receive_json() == {"type": "audio_end", "bytes": len(pcm)}
            assert socket.receive_json() == {"type": "done", "reply": "收到"}


def test_ws_auth_and_invalid_ack():
    with running(config("ws")) as (app, client):
        with pytest.raises(WebSocketDisconnect):
            with client.websocket_connect("/ws/v1/turn"):
                pass
        with client.websocket_connect("/ws/v1/turn", headers=headers()) as socket:
            socket.receive_json()
            socket.send_json({"type": "ack", "bytes": 2})
            assert socket.receive_json()["code"] == "PROTOCOL"
        assert app.state.runtime.active == 0


def test_ws_short_recording_fails_turn():
    with running(config("ws")) as (app, client):
        with client.websocket_connect("/ws/v1/turn", headers=headers()) as socket:
            socket.receive_json()
            socket.send_json({"type": "start", "sample_rate": 16000, "channels": 1})
            socket.receive_json()
            socket.send_bytes(b"\x00\x00" * 100)
            socket.send_json({"type": "finish"})
            assert socket.receive_json() == {"type": "error", "code": "TOO_SHORT", "message": "Recording is too short"}
        assert app.state.runtime.active == 0


def test_ws_credit_window_blocks_until_ack():
    async def scenario():
        sent = []

        class Socket:
            async def send_bytes(self, data):
                sent.append(data)

        raw = config("ws")
        raw["server"]["audio_window_bytes"] = 4096
        settings = validate(raw)
        connection = Connection(Socket(), Runtime(settings.server), settings, None, "test")
        await connection.send_audio(b"\x00" * 4096)
        blocked = asyncio.create_task(connection.send_audio(b"\x00" * 2))
        await asyncio.sleep(0)
        assert not blocked.done() and len(sent) == 1
        await connection.acknowledge(4096)
        await asyncio.wait_for(blocked, 1)
        assert len(sent) == 2
    asyncio.run(scenario())


def test_ws_disconnect_cancels_turn_and_releases_slot():
    with running(config("ws")) as (app, client):
        with client.websocket_connect("/ws/v1/turn", headers=headers()) as socket:
            socket.receive_json()
            socket.send_json({"type": "start", "sample_rate": 16000, "channels": 1})
            assert socket.receive_json()["type"] == "recording"
            assert app.state.runtime.active == 1
        assert app.state.runtime.active == 0
        assert app.state.runtime.sessions["test"].history == []


def test_ws_cancel_playback_then_record_on_same_connection():
    cancelled = []

    class HangingTTS(FakeTTS):
        calls = 0

        async def synthesize(self, text, output):
            HangingTTS.calls += 1
            if HangingTTS.calls > 1:
                return await super().synthesize(text, output)
            try:
                async for _ in text:
                    await output(b"\x01\x00" * 100)
                    await asyncio.Event().wait()
            finally:
                cancelled.append(True)

    with running(config("ws"), tts=HangingTTS()) as (app, client):
        with client.websocket_connect("/ws/v1/turn", headers=headers()) as socket:
            socket.receive_json()
            socket.send_json({"type": "text", "text": "打断这轮"})
            for kind in ("thinking", "transcript", "audio_start"):
                assert socket.receive_json()["type"] == kind
            assert len(socket.receive_bytes()) == 200
            socket.send_json({"type": "cancel"})
            assert socket.receive_json() == {"type": "cancelled"}
            assert cancelled == [True]
            assert app.state.runtime.active == 0
            assert app.state.runtime.sessions["test"].history == []
            record(socket)
            assert consume(socket)[0] == 200
        assert len(app.state.runtime.sessions["test"].history) == 2


def test_midstream_failure_releases_session_and_allows_reconnect(caplog, monkeypatch):
    delivered = asyncio.Event()
    send_audio = Connection.send_audio

    async def tracked_send(self, pcm):
        await send_audio(self, pcm)
        delivered.set()

    monkeypatch.setattr(Connection, "send_audio", tracked_send)

    class FailingTTS(FakeTTS):
        fail = True

        async def synthesize(self, text, output):
            if not FailingTTS.fail:
                return await super().synthesize(text, output)
            async for _ in text:
                await output(b"\x01\x00" * 100)
            await delivered.wait()
            raise GatewayError("PROVIDER_REJECTED", "TTS rejected the request",
                               diagnostics={"status_code": 1002, "trace_id": "trace_0123456789"})

    with running(config("ws"), tts=FailingTTS()) as (app, client):
        with client.websocket_connect("/ws/v1/turn", headers=headers()) as socket:
            socket.receive_json()
            socket.send_json({"type": "text", "text": "hello"})
            kinds = []
            while True:
                message = socket.receive()
                if message.get("bytes") is not None:
                    kinds.append("pcm")
                    continue
                control = json.loads(message["text"])
                kinds.append(control["type"])
                if control["type"] == "error":
                    assert control == {"type": "error", "code": "PROVIDER_REJECTED", "message": "TTS rejected the request"}
                    break
            assert "pcm" in kinds and "done" not in kinds and "audio_end" not in kinds
            with pytest.raises(WebSocketDisconnect):
                socket.receive_json()
        runtime = app.state.runtime
        assert runtime.active == 0 and runtime.connections == 0
        assert runtime.sessions["test"].history == []
        assert "1002" in caplog.text and "trace_0123456789" in caplog.text and "tts_audio_bytes" in caplog.text

        FailingTTS.fail = False
        with client.websocket_connect("/ws/v1/turn", headers=headers()) as socket:
            assert socket.receive_json()["type"] == "ready"
            socket.send_json({"type": "text", "text": "hello"})
            assert consume(socket)[0] == 200
        assert len(runtime.sessions["test"].history) == 2


def test_ws_rejects_second_connection_on_busy_session():
    class SlowTTS(FakeTTS):
        async def synthesize(self, text, output):
            await asyncio.Event().wait()

    with running(config("ws"), tts=SlowTTS()) as (_, client):
        with client.websocket_connect("/ws/v1/turn", headers=headers()) as first:
            first.receive_json()
            first.send_json({"type": "text", "text": "一"})
            assert first.receive_json()["type"] == "thinking"
            with client.websocket_connect("/ws/v1/turn", headers=headers()) as second:
                second.receive_json()
                second.send_json({"type": "text", "text": "二"})
                assert second.receive_json()["code"] == "BUSY"
                with pytest.raises(WebSocketDisconnect):
                    second.receive_json()
            first.send_json({"type": "cancel"})
            while first.receive_json()["type"] != "cancelled":
                pass
