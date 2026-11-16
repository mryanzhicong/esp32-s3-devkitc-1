import asyncio
import base64
import copy
import io
import json
import wave
from pathlib import Path

import httpx
import pytest
from fastapi.testclient import TestClient
from starlette.websockets import WebSocketDisconnect

from gateway.app import create_app
from gateway.config import validate
from gateway.errors import GatewayError, failure_details
from gateway.providers.http import HttpProviders
from gateway.runtime import Runtime

ROOT = Path(__file__).resolve().parents[1]
TOKEN = "test-" + "x" * 40


def config(mode="http"):
    value = json.loads((ROOT / "config.example.json").read_text(encoding="utf-8"))
    value["server"].update(mode=mode, device_token=TOKEN)
    return value


def headers(content_type="application/json", session="test"):
    return {"X-Device-Token": TOKEN, "X-Session-Id": session, "Content-Type": content_type}


def wav_input(channels=1):
    output = io.BytesIO()
    with wave.open(output, "wb") as wav:
        wav.setparams((channels, 2, 16000, 0, "NONE", "not compressed"))
        wav.writeframes(b"\x00\x00" * 16000 * channels)
    return output.getvalue()


@pytest.fixture
def fake_http(monkeypatch):
    seen = []

    async def transcribe(self, wav):
        return "你好"

    async def complete(self, text, history):
        seen.append((text, copy.deepcopy(history)))
        return "收到"

    async def synthesize(self, reply):
        return wav_input()

    for name, fn in (("transcribe", transcribe), ("complete", complete), ("synthesize", synthesize)):
        monkeypatch.setattr(HttpProviders, name, fn)
    return seen


def test_http_contract_and_history(fake_http):
    app = create_app(config())
    assert "/ws/v1/turn" not in {route.path for route in app.routes}
    with TestClient(app) as client:
        assert client.get("/health").json() == {"status": "ready"}
        assert client.get("/v1/turn").status_code == 405
        assert client.post("/v1/text-turn", json={"text": "你好"}).status_code == 401
        text = client.post("/v1/text-turn", headers=headers(), json={"text": "你好"})
        assert text.status_code == 200 and text.headers["content-type"].startswith("audio/wav")
        assert base64.b64decode(text.headers["x-reply-base64"]).decode() == "收到"
        voice = client.post("/v1/turn", headers=headers("audio/wav"), content=wav_input())
        assert voice.status_code == 200
        assert base64.b64decode(voice.headers["x-transcript-base64"]).decode() == "你好"
        assert base64.b64decode(voice.headers["x-reply-base64"]).decode() == "收到"
        assert fake_http[1][1] == [{"role": "user", "content": "你好"}, {"role": "assistant", "content": "收到"}]


def test_http_input_rejection(fake_http):
    with TestClient(create_app(config())) as client:
        assert client.post("/v1/turn", headers=headers(), content=b"{}").status_code == 415
        assert client.post("/v1/turn", headers=headers("audio/wav"), content=b"bad").status_code == 422
        assert client.post("/v1/text-turn", headers=headers(), json={"text": ""}).status_code == 422
        assert client.post("/v1/text-turn", headers=headers(session="../bad"), json={"text": "你好"}).status_code == 400
        assert client.post("/v1/text-turn", headers=headers(), content=b"{" ).status_code == 422
        assert client.post("/v1/turn", headers=headers("audio/wav"), content=b"x" * (3 * 1024 * 1024 + 1)).status_code == 413


def test_failure_releases_capacity_without_history(fake_http, monkeypatch):
    value = config()
    value["server"]["max_concurrent_turns"] = 1

    async def fail(self, reply):
        raise GatewayError("PROVIDER_REJECTED", "TTS rejected the request")

    monkeypatch.setattr(HttpProviders, "synthesize", fail)
    app = create_app(value)
    with TestClient(app) as client:
        assert client.post("/v1/text-turn", headers=headers(), json={"text": "你好"}).status_code == 502
        assert app.state.runtime.sessions["test"].history == []
        assert app.state.runtime.active == 0


def test_http_rate_limit(fake_http):
    value = config()
    value["server"]["max_turns_per_minute"] = 1
    with TestClient(create_app(value)) as client:
        assert client.post("/v1/text-turn", headers=headers(), json={"text": "你好"}).status_code == 200
        assert client.post("/v1/text-turn", headers=headers(), json={"text": "你好"}).status_code == 429


@pytest.mark.parametrize("field,value", [("mode", "both"), ("port", 0), ("max_concurrent_turns", 0), ("device_token", "short"), ("audio_window_bytes", 4097)])
def test_invalid_config(field, value):
    settings = config()
    settings["server"][field] = value
    with pytest.raises(ValueError):
        create_app(settings)


def test_only_selected_pipeline_is_validated():
    settings = config("http")
    settings["pipelines"]["http"]["stt"] = "missing.stt"
    with pytest.raises(ValueError):
        validate(settings)

    settings = config("ws")
    settings["pipelines"]["http"]["stt"] = "missing.stt"
    validated = validate(settings)
    assert validated["stt"]["protocol"] == "senseaudio"
    settings["pipelines"]["ws"]["stt"] = "missing.stt"
    with pytest.raises(ValueError):
        validate(settings)


def test_api_key_is_direct_and_env_field_is_rejected():
    settings = config()
    settings["providers"]["deepseek"]["api_key"] = "sk-direct"
    settings["pipelines"]["http"]["stt"] = "deepseek.stt"
    validated = validate(settings)
    assert validated["llm"]["api_key"] == "sk-direct"
    assert validated["stt"]["api_key"] == "sk-direct"

    settings = config()
    settings["providers"]["deepseek"]["api_key_env"] = "DEEPSEEK_API_KEY"
    with pytest.raises(ValueError, match="api_key_env"):
        validate(settings)

    settings = config()
    settings["providers"]["deepseek"]["llm"]["options"]["api_key_env"] = "DEEPSEEK_API_KEY"
    settings["pipelines"]["http"]["llm"] = "deepseek.llm"
    with pytest.raises(ValueError, match="api_key_env"):
        validate(settings)

    settings = config("http")
    settings["providers"]["senseaudio"]["stt"]["api_key_env"] = "OLD_KEY"
    with pytest.raises(ValueError, match="api_key_env"):
        validate(settings)


def test_runtime_serializes_http_and_releases_cancelled_waiter():
    async def scenario():
        runtime = Runtime(validate(config()))
        first = runtime.reserve("same", wait_for_session=True)
        async with first:
            second = runtime.reserve("same", wait_for_session=True)
            task = asyncio.create_task(second.__aenter__())
            await asyncio.sleep(0)
            assert not task.done()
            task.cancel()
            with pytest.raises(asyncio.CancelledError):
                await task
            assert runtime.active == 1
        assert runtime.active == 0 and runtime.sessions["same"].users == 0
    asyncio.run(scenario())


def test_runtime_expiry_and_active_session_limit():
    runtime = Runtime(validate(config()))
    runtime.config["server"]["max_sessions"] = 1
    first = runtime.reserve("first")
    with pytest.raises(GatewayError) as error:
        runtime.reserve("second")
    assert error.value.code == "SESSION_LIMIT"
    first.release()
    runtime.sessions["first"].touched -= 4000
    second = runtime.reserve("second")
    assert "first" not in runtime.sessions
    second.release()


@pytest.fixture
def fake_streaming(monkeypatch):
    from gateway import streaming

    async def llm(config, assistant, history, text, chunks):
        await chunks.put("收到")
        await chunks.put(None)
        return "收到"

    async def tts(config, chunks, output):
        while await chunks.get() is not None:
            await output(b"\x01\x00" * 100)

    async def stt(config, audio, ready):
        await ready()
        async for _ in audio:
            pass
        return "你好"

    for name, fn in (("complete", llm), ("synthesize", tts), ("recognize", stt)):
        monkeypatch.setattr(streaming, name, fn)


def consume(socket):
    received, controls = 0, []
    while True:
        event = socket.receive()
        if event.get("bytes") is not None:
            received += len(event["bytes"])
            socket.send_json({"type": "ack", "bytes": received})
        else:
            control = json.loads(event["text"])
            controls.append(control["type"])
            assert control["type"] != "error", control
            if control["type"] == "done":
                return received, controls


@pytest.mark.parametrize("mode", ["ws", "websocket"])
def test_ws_contract_voice_and_text(fake_streaming, mode):
    app = create_app(config(mode))
    assert app.state.runtime.config["server"]["mode"] == "ws"
    assert "/v1/turn" not in {route.path for route in app.routes}
    with TestClient(app) as client:
        assert client.get("/health").json()["protocol"] == 1
        with client.websocket_connect("/ws/v1/turn", headers=headers()) as socket:
            assert socket.receive_json()["type"] == "ready"
            socket.send_json({"type": "text", "text": "你好"})
            count, events = consume(socket)
            assert count == 200 and events == ["thinking", "transcript", "audio_start", "audio_end", "done"]
            socket.send_json({"type": "start", "sample_rate": 16000, "channels": 1})
            assert socket.receive_json()["type"] == "recording"
            for _ in range(3):
                socket.send_bytes(b"\x00\x00" * 1600)
            socket.send_json({"type": "finish"})
            assert consume(socket)[0] == 200
        assert len(app.state.runtime.sessions["test"].history) == 4
        assert app.state.runtime.active == 0


def test_ws_auth_and_invalid_ack(fake_streaming):
    app = create_app(config("ws"))
    with TestClient(app) as client:
        with pytest.raises(WebSocketDisconnect):
            with client.websocket_connect("/ws/v1/turn"):
                pass
        with client.websocket_connect("/ws/v1/turn", headers=headers()) as socket:
            socket.receive_json()
            socket.send_json({"type": "ack", "bytes": 2})
            assert socket.receive_json()["code"] == "PROTOCOL"
        assert app.state.runtime.active == 0


def test_http_provider_wire_formats():
    requests = []

    def upstream(request):
        requests.append(request)
        if request.url.path == "/v1/tools/asr":
            assert b'name="file"' in request.content and b"RIFF" in request.content
            assert b'name="model"' not in request.content
            return httpx.Response(200, json={"text": "你好"})
        if request.url.path.endswith("chat/completions"):
            assert json.loads(request.content)["messages"][-1]["content"] == "你好"
            return httpx.Response(200, json={"choices": [{"message": {"content": "收到"}}]})
        if request.url.path == "/v1/tools/tts":
            body = json.loads(request.content)
            assert body["voice_id"] == "stella" and body["format"] == "wav"
            return httpx.Response(200, content=wav_input())
        raise AssertionError(request.url)

    async def scenario():
        settings = validate(config())
        async with httpx.AsyncClient(transport=httpx.MockTransport(upstream)) as client:
            providers = HttpProviders(settings, client)
            text = await providers.transcribe(wav_input())
            reply = await providers.complete(text, [])
            output = await providers.synthesize(reply)
            with wave.open(io.BytesIO(output)) as audio:
                assert audio.getnchannels() == 1 and audio.getsampwidth() == 2
        assert len(requests) == 3
    asyncio.run(scenario())


def test_deepseek_unsupported_options_are_rejected():
    settings = config("http")
    settings["providers"]["deepseek"]["tts"]["http"]["options"]["speed"] = 1.2
    with pytest.raises(ValueError, match="speed"):
        validate(settings)

    settings = config("http")
    settings["providers"]["deepseek"]["stt"]["options"] = {"model": "unsupported"}
    with pytest.raises(ValueError, match="model"):
        validate(settings)

    settings = config("http")
    settings["providers"]["deepseek"]["tts"]["http"]["options"]["sample_rate"] = 16000
    with pytest.raises(ValueError, match="sample_rate"):
        validate(settings)


def test_deepseek_http_wire_formats():
    requests = []

    def upstream(request):
        requests.append(request)
        if request.url.path == "/v1/tools/asr":
            assert b'name="file"' in request.content and b"RIFF" in request.content
            assert b'name="model"' not in request.content
            return httpx.Response(200, json={"text": "你好"})
        if request.url.path.endswith("/chat/completions"):
            assert json.loads(request.content)["messages"][-1]["content"] == "你好"
            return httpx.Response(200, json={"choices": [{"message": {"content": "收到"}}]})
        if request.url.path == "/v1/tools/tts":
            body = json.loads(request.content)
            assert body["voice_id"] == "stella" and body["format"] == "wav"
            return httpx.Response(200, content=wav_input())
        raise AssertionError(request.url)

    async def scenario():
        settings = config("http")
        settings["pipelines"]["http"] = {
            "stt": "deepseek.stt",
            "llm": "deepseek.llm",
            "tts": "deepseek.tts.http",
        }
        resolved = validate(settings)
        async with httpx.AsyncClient(transport=httpx.MockTransport(upstream)) as client:
            providers = HttpProviders(resolved, client)
            text = await providers.transcribe(wav_input())
            reply = await providers.complete(text, [])
            output = await providers.synthesize(reply)
            assert output.startswith(b"RIFF")
        assert len(requests) == 3

    asyncio.run(scenario())


def test_ws_deepseek_asr_is_rejected():
    settings = config("ws")
    settings["pipelines"]["ws"]["stt"] = "deepseek.stt"
    with pytest.raises(ValueError, match="WebSocket streaming"):
        validate(settings)


def test_deepseek_ws_tts_streams_pcm(monkeypatch):
    from contextlib import asynccontextmanager
    from gateway.providers import streaming

    sockets, urls = [], []

    class Socket:
        def __init__(self):
            self.sent = []
            self.events = asyncio.Queue()

        async def send(self, raw):
            self.sent.append(raw)
            event = json.loads(raw)
            if event["event"] == "finish_text":
                await self.events.put(b"\x01\x00\x02\x00")
                await self.events.put(json.dumps({"event": "finish", "code": "success"}))

        async def recv(self):
            return await self.events.get()

    @asynccontextmanager
    async def fake_connect(url, **kwargs):
        urls.append(url)
        socket = Socket()
        sockets.append(socket)
        yield socket

    monkeypatch.setattr(streaming, "connect", fake_connect)
    settings = config("ws")
    settings["pipelines"]["ws"]["tts"] = "deepseek.tts.ws"
    resolved = validate(settings)

    async def scenario():
        chunks = asyncio.Queue()
        chunks.put_nowait("你好")
        chunks.put_nowait(None)
        output = []

        async def collect(pcm):
            output.append(pcm)

        await streaming.synthesize(resolved["tts"], chunks, collect)
        return output

    output = asyncio.run(scenario())
    assert b"".join(output) == b"\x01\x00\x02\x00"
    assert "voice_id=stella" in urls[0] and "format=pcm" in urls[0]
    assert json.loads(sockets[0].sent[0]) == {"event": "text", "text": "你好"}
    assert json.loads(sockets[0].sent[1]) == {"event": "finish_text"}


def test_diagnostics_redact_credentials():
    settings = validate(config())
    settings["tts"]["api_key"] = "private-key"
    detail = failure_details(RuntimeError(f"{TOKEN} private-key Bearer other-secret"), settings)
    assert TOKEN not in detail and "private-key" not in detail and "other-secret" not in detail


def test_ws_credit_window_blocks_until_ack():
    from gateway.streaming import Connection

    async def scenario():
        class Socket:
            async def send_bytes(self, data):
                sent.append(data)

        sent = []
        runtime = Runtime(validate(config("ws")))
        runtime.config["server"]["audio_window_bytes"] = 4096
        connection = Connection(Socket(), runtime, "test")
        await connection.send_audio(b"\x00" * 4096)
        blocked = asyncio.create_task(connection.send_audio(b"\x00" * 2))
        await asyncio.sleep(0)
        assert not blocked.done() and len(sent) == 1
        async with connection.credit:
            connection.played = 4096
            connection.credit.notify_all()
        await asyncio.wait_for(blocked, 1)
        assert len(sent) == 2
    asyncio.run(scenario())


def test_ws_disconnect_cancels_upstream_and_releases_slot(fake_streaming):
    app = create_app(config("ws"))
    with TestClient(app) as client:
        with client.websocket_connect("/ws/v1/turn", headers=headers()) as socket:
            socket.receive_json()
            socket.send_json({"type": "start", "sample_rate": 16000, "channels": 1})
            assert socket.receive_json()["type"] == "recording"
            assert app.state.runtime.active == 1
        assert app.state.runtime.active == 0
        assert app.state.runtime.sessions["test"].history == []


def test_ws_cancel_playback_then_record_on_same_connection(fake_streaming, monkeypatch):
    from gateway import streaming

    original_synthesize = streaming.synthesize
    cancelled = []
    calls = 0

    async def synthesize(config, chunks, output):
        nonlocal calls
        calls += 1
        if calls != 1:
            await original_synthesize(config, chunks, output)
            return
        try:
            assert await chunks.get()
            await output(b"\x01\x00" * 100)
            await asyncio.Event().wait()
        finally:
            cancelled.append(True)

    monkeypatch.setattr(streaming, "synthesize", synthesize)
    app = create_app(config("ws"))
    with TestClient(app) as client:
        with client.websocket_connect("/ws/v1/turn", headers=headers()) as socket:
            assert socket.receive_json()["type"] == "ready"
            socket.send_json({"type": "text", "text": "打断这轮"})
            for kind in ("thinking", "transcript", "audio_start"):
                assert socket.receive_json()["type"] == kind
            assert len(socket.receive_bytes()) == 200
            socket.send_json({"type": "cancel"})
            assert socket.receive_json() == {"type": "cancelled"}
            assert cancelled == [True]
            assert app.state.runtime.active == 0
            assert app.state.runtime.sessions["test"].history == []

            socket.send_json({"type": "start", "sample_rate": 16000, "channels": 1})
            assert socket.receive_json()["type"] == "recording"
            for _ in range(3):
                socket.send_bytes(b"\x00\x00" * 1600)
            socket.send_json({"type": "finish"})
            assert consume(socket)[0] == 200
        assert len(app.state.runtime.sessions["test"].history) == 2


def test_streaming_provider_asr_and_pcm_fragments(monkeypatch):
    from contextlib import asynccontextmanager
    from gateway.providers import streaming

    class Socket:
        def __init__(self, kind):
            self.kind = kind
            self.events = asyncio.Queue()
            self.events.put_nowait({"event": "connected_success"})
            self.binary = []

        async def recv(self):
            return json.dumps(await self.events.get())

        async def send(self, data):
            if isinstance(data, bytes):
                self.binary.append(data)
                return
            event = json.loads(data)
            if event["event"] == "task_start":
                await self.events.put({"event": "task_started"})
            elif event["event"] == "task_continue":
                await self.events.put({"data": {"audio": "01"}})
                await self.events.put({"data": {"audio": "000200"}})
            elif event["event"] == "task_finish":
                if self.kind == "stt":
                    for text in ("你", "你好"):
                        await self.events.put({"event": "result_final", "data": {"segment_id": 0, "text": text}})
                await self.events.put({"event": "task_finished"})

    sockets = []

    @asynccontextmanager
    async def open_socket(config, *, tts=False):
        socket = Socket("tts" if tts else "stt")
        sockets.append(socket)
        yield socket

    monkeypatch.setattr(streaming, "open_provider", open_socket)

    async def scenario():
        settings = validate(config("ws"))

        async def audio():
            yield b"\x00\x00" * 4800

        async def ready():
            pass

        assert await streaming.recognize(settings["stt"], audio(), ready) == "你好"
        assert sum(map(len, sockets[0].binary)) == 9600
        text = asyncio.Queue()
        await text.put("你好")
        await text.put(None)
        output = []

        async def collect(pcm):
            output.append(pcm)

        await streaming.synthesize(settings["tts"], text, collect)
        assert b"".join(output) == b"\x01\x00\x02\x00"
    asyncio.run(scenario())


def test_openai_tts_and_provider_rejection():
    async def scenario():
        settings = validate(config())
        settings["tts"]["protocol"] = "openai"
        settings["tts"]["model"] = "tts-1"
        settings["tts"]["voice"] = "alloy"

        def upstream(request):
            assert json.loads(request.content)["response_format"] == "wav"
            return httpx.Response(200, content=wav_input())

        async with httpx.AsyncClient(transport=httpx.MockTransport(upstream)) as client:
            result = await HttpProviders(settings, client).synthesize("你好")
            assert result.startswith(b"RIFF")
        async with httpx.AsyncClient(transport=httpx.MockTransport(lambda request: httpx.Response(403, text="private account details"))) as client:
            with pytest.raises(GatewayError) as error:
                await HttpProviders(settings, client).synthesize("你好")
            assert "403" in str(error.value) and "private" not in str(error.value)
    asyncio.run(scenario())


@pytest.mark.parametrize("event", [
    {"event": "task_failed", "base_resp": {"status_code": 1002, "status_msg": "private account and text"}},
    {"event": "task_continued", "base_resp": {"status_code": 2013}},
    {"event": "task_failed"},
])
def test_provider_rejection_keeps_private_codes_without_response_body(event):
    from gateway.errors import public_error
    from gateway.providers.streaming import provider_event

    event = {**event, "trace_id": "trace_0123456789", "data": {"text": "private reply"}}

    class Socket:
        async def recv(self):
            return json.dumps(event)

    async def scenario():
        with pytest.raises(GatewayError) as caught:
            await provider_event(Socket(), "TTS", 1)
        error = caught.value
        assert error.code == "PROVIDER_REJECTED"
        assert error.diagnostics["status_code"] == event.get("base_resp", {}).get("status_code", 0)
        detail = failure_details(error, validate(config("ws")))
        assert "trace_0123456789" in detail
        assert "private account" not in detail and "private reply" not in detail
        assert str(public_error(error)) == "TTS rejected the request"
        assert "trace_" not in str(error)
    asyncio.run(scenario())


@pytest.mark.parametrize("response", [[], None, {"status_code": "1002"}, {"status_code": False}])
def test_provider_invalid_status_is_protocol_error(response):
    from gateway.providers.streaming import provider_event

    class Socket:
        async def recv(self):
            return json.dumps({"base_resp": response})

    async def scenario():
        with pytest.raises(GatewayError) as caught:
            await provider_event(Socket(), "TTS", 1)
        assert caught.value.code == "PROVIDER_PROTOCOL"
    asyncio.run(scenario())


def test_provider_diagnostics_redact_credentials_and_reject_unbounded_ids():
    from gateway.providers.streaming import provider_event

    class Socket:
        async def recv(self):
            return json.dumps({"event": "task_failed", "trace_id": TOKEN,
                               "request_id": "invalid\n" + "x" * 1000,
                               "base_resp": {"status_code": 1002, "status_msg": TOKEN}})

    async def scenario():
        with pytest.raises(GatewayError) as caught:
            await provider_event(Socket(), "TTS", 1)
        assert "request_id" not in caught.value.diagnostics
        assert TOKEN not in failure_details(caught.value, validate(config("ws")))
    asyncio.run(scenario())


@pytest.mark.parametrize("reject_after_audio", [False, True])
def test_tts_skips_blank_chunks_and_tracks_midstream_rejection(monkeypatch, reject_after_audio):
    from contextlib import asynccontextmanager
    from gateway.errors import public_error
    from gateway.providers import streaming

    class Socket:
        def __init__(self):
            self.events = asyncio.Queue()
            self.events.put_nowait({"event": "connected_success"})
            self.sent = []
            self.closed = False

        async def recv(self):
            return json.dumps(await self.events.get())

        async def send(self, raw):
            event = json.loads(raw)
            self.sent.append(event)
            if event["event"] == "task_start":
                self.events.put_nowait({"event": "task_started"})
            elif event["event"] == "task_continue":
                assert event["text"].strip(), "blank text must not reach TTS"
                self.events.put_nowait({"event": "task_continued", "data": {"audio": "01000200"}})
            elif event["event"] == "task_finish":
                result = ({"event": "task_failed", "trace_id": "trace_0123456789",
                           "base_resp": {"status_code": 1002, "status_msg": "private response"}}
                          if reject_after_audio else {"event": "task_finished"})
                self.events.put_nowait(result)

    sockets = []

    @asynccontextmanager
    async def open_socket(config, *, tts=False):
        socket = Socket()
        sockets.append(socket)
        try:
            yield socket
        finally:
            socket.closed = True

    monkeypatch.setattr(streaming, "open_provider", open_socket)

    async def scenario():
        chunks = asyncio.Queue()
        for text in ("  \n", "hello", "\t", None):
            chunks.put_nowait(text)
        audio = []

        async def output(pcm):
            audio.append(pcm)

        if reject_after_audio:
            with pytest.raises(ExceptionGroup) as caught:
                await streaming.synthesize(validate(config("ws"))["tts"], chunks, output)
            error = public_error(caught.value)
            assert error.diagnostics["audio_bytes_received"] == 4
            assert error.diagnostics["text_chunks_sent"] == 1
            assert error.diagnostics["text_chars_sent"] == 5
            assert error.diagnostics["blank_chunks_skipped"] == 2
            assert error.diagnostics["finish_sent"] is True
            assert error.diagnostics["tts_phase"] == "streaming"
            assert "1002" in failure_details(caught.value, validate(config("ws")))
        else:
            await streaming.synthesize(validate(config("ws"))["tts"], chunks, output)
        assert b"".join(audio) == b"\x01\x00\x02\x00"
        assert [e["event"] for e in sockets[0].sent] == ["task_start", "task_continue", "task_finish"]
        assert sockets[0].closed
    asyncio.run(scenario())


def test_upstream_audio_is_drained_while_device_ack_window_is_full(monkeypatch):
    from gateway import streaming

    async def scenario():
        generated, full = asyncio.Event(), asyncio.Event()
        sent = 0

        class Socket:
            async def send_bytes(self, data):
                nonlocal sent
                sent += len(data)
                if sent == 4096:
                    full.set()

        async def synthesize(config, text, output):
            for _ in range(16):
                await output(b"\x00" * 2048)
            generated.set()

        monkeypatch.setattr(streaming, "synthesize", synthesize)
        runtime = Runtime(validate(config("ws")))
        runtime.config["server"]["audio_window_bytes"] = 4096
        connection = streaming.Connection(Socket(), runtime, "test")
        task = asyncio.create_task(streaming.stream_speech({"sample_rate": 32000}, asyncio.Queue(), connection.send_audio))
        try:
            await asyncio.wait_for(generated.wait(), 1)
            await asyncio.wait_for(full.wait(), 1)
            assert not task.done() and sent == 4096
        finally:
            task.cancel()
            await asyncio.gather(task, return_exceptions=True)
    asyncio.run(scenario())


def test_midstream_tts_failure_releases_session_and_allows_reconnect(fake_streaming, monkeypatch, caplog):
    from gateway import streaming

    delivered = asyncio.Event()
    send_audio = streaming.Connection.send_audio

    async def tracked_send(self, pcm):
        await send_audio(self, pcm)
        delivered.set()

    async def fail_tts(config, chunks, output):
        await chunks.get()
        await output(b"\x01\x00" * 100)
        await delivered.wait()
        raise GatewayError("PROVIDER_REJECTED", "TTS rejected the request",
                           diagnostics={"status_code": 1002, "trace_id": "trace_0123456789"})

    monkeypatch.setattr(streaming.Connection, "send_audio", tracked_send)
    monkeypatch.setattr(streaming, "synthesize", fail_tts)
    app = create_app(config("ws"))
    with TestClient(app) as client:
        with client.websocket_connect("/ws/v1/turn", headers=headers()) as socket:
            socket.receive_json()
            socket.send_json({"type": "text", "text": "hello"})
            kinds = []
            while True:
                message = socket.receive()
                if message.get("bytes") is not None:
                    assert len(message["bytes"]) == 200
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
        assert app.state.runtime.active == 0
        assert app.state.runtime.connections == 0
        assert app.state.runtime.sessions["test"].history == []
        assert "1002" in caplog.text and "trace_0123456789" in caplog.text

        async def successful_tts(config, chunks, output):
            while await chunks.get() is not None:
                await output(b"\x01\x00" * 100)

        monkeypatch.setattr(streaming, "synthesize", successful_tts)
        with client.websocket_connect("/ws/v1/turn", headers=headers()) as socket:
            assert socket.receive_json()["type"] == "ready"
            socket.send_json({"type": "text", "text": "hello"})
            assert consume(socket)[0] == 200
        assert len(app.state.runtime.sessions["test"].history) == 2
