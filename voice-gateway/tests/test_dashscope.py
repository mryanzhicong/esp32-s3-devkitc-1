"""DashScope (Bailian) wire formats, checked against the published protocol."""

import asyncio
import base64
import io
import json
import wave

import httpx
import pytest
from websockets.exceptions import ConnectionClosedError

from gateway import timing
from gateway.config import validate
from gateway.errors import GatewayError, failure_details, public_error
from gateway.providers import dashscope, openai
from helpers import FakeSocket, collect_text, config, fake_ws, headers, running, wav_input
from test_providers import build, gather_output, nothing, pcm_frames


def qwen_routes(mode):
    raw = config(mode)
    raw["pipelines"]["http"].update(stt="qwen.stt.http", tts="qwen.tts.http", llm="qwen.llm")
    raw["pipelines"]["ws"].update(stt="qwen.stt.ws", tts="qwen.tts.ws", llm="qwen.llm")
    return raw


# Configuration --------------------------------------------------------------

def test_qwen_routes_resolve_to_adapters():
    stages = validate(qwen_routes("both")).pipelines
    http, ws = stages["http"], stages["ws"]
    assert (http["stt"].adapter, http["tts"].adapter, http["llm"].adapter) == (
        dashscope.FileASR, dashscope.HttpTTS, openai.Chat)
    assert (ws["stt"].adapter, ws["tts"].adapter) == (
        dashscope.StreamingASR, dashscope.StreamingTTS)


def test_example_ws_pipeline_uses_qwen():
    stages = validate(config("ws")).pipelines["ws"]
    assert (stages["stt"].adapter, stages["tts"].adapter) == (
        dashscope.StreamingASR, dashscope.StreamingTTS)


def test_qwen_requires_voice_and_model():
    raw = qwen_routes("ws")
    del raw["providers"]["qwen"]["tts"]["ws"]["options"]["voice"]
    with pytest.raises(ValueError, match="voice"):
        validate(raw)
    raw = qwen_routes("ws")
    raw["providers"]["qwen"]["tts"]["ws"]["options"]["model"] = ""
    with pytest.raises(ValueError, match="model"):
        validate(raw)


@pytest.mark.parametrize("variant,rate,accepted", [
    ("ws", 12000, False), ("ws", 32000, False), ("ws", 16000, True), ("ws", 24000, True),
    ("http", 12000, True), ("http", 32000, False),
])
def test_qwen_tts_sample_rates(variant, rate, accepted):
    raw = qwen_routes("http" if variant == "http" else "ws")
    raw["providers"]["qwen"]["tts"][variant]["options"]["sample_rate"] = rate
    if accepted:
        validate(raw)
    else:
        with pytest.raises(ValueError, match="sample_rate"):
            validate(raw)


@pytest.mark.parametrize("key,value", [
    ("volume", 101), ("volume", -1), ("rate", 2.5), ("pitch", 0.4),
])
def test_qwen_tts_ranges(key, value):
    raw = qwen_routes("ws")
    raw["providers"]["qwen"]["tts"]["ws"]["options"][key] = value
    with pytest.raises(ValueError, match=key):
        validate(raw)


@pytest.mark.parametrize("value", [100, 7000])
def test_qwen_asr_silence(value):
    raw = qwen_routes("ws")
    raw["providers"]["qwen"]["stt"]["ws"]["options"]["max_sentence_silence"] = value
    with pytest.raises(ValueError, match="max_sentence_silence"):
        validate(raw)


def test_qwen_language_hints_limited():
    raw = qwen_routes("ws")
    raw["providers"]["qwen"]["stt"]["ws"]["options"]["language_hints"] = ["zh", "en", "ja", "ko", "de"]
    with pytest.raises(ValueError, match="language_hints"):
        validate(raw)
    raw = qwen_routes("ws")
    raw["providers"]["qwen"]["tts"]["ws"]["options"]["language_hints"] = ["zh", "en", "ja", "ko", "de"]
    with pytest.raises(ValueError, match="language_hints"):
        validate(raw)


def test_qwen_vad_model_only_streams():
    raw = qwen_routes("http")
    raw["providers"]["qwen"]["stt"]["http"]["options"]["vad_model"] = "near_meeting_16k"
    with pytest.raises(ValueError, match="vad_model"):
        validate(raw)


def test_qwen_file_asr_is_not_streaming():
    raw = config("ws")
    raw["pipelines"]["ws"]["stt"] = "qwen.stt.http"
    with pytest.raises(ValueError, match="WebSocket streaming"):
        validate(raw)


# WebSocket frames -----------------------------------------------------------

def control(frame):
    return json.loads(frame)["header"]


def frame(event, sent=None, **fields):
    header = {"event": event}
    if sent is not None:
        header["task_id"] = control(sent)["task_id"]
    header.update(fields)
    return {"header": header}


def sentence_frame(sent, sentence_id, text, heartbeat=False):
    return {"header": frame("result-generated", sent)["header"],
            "payload": {"output": {"sentence": {"sentence_id": sentence_id, "text": text,
                                                "heartbeat": heartbeat,
                                                "sentence_end": not heartbeat}}}}


def asr_socket(sentences=(), *, early_finish=False, rejected=False):
    def reply(sent):
        if isinstance(sent, (bytes, bytearray)):
            return [frame("task-finished")] if early_finish else []
        action = control(sent)["action"]
        if action == "run-task":
            if rejected:
                return [{"header": {"event": "task-failed", "task_id": control(sent)["task_id"],
                                    "error_code": "InvalidParameter",
                                    "error_message": "private account text"}}]
            return [frame("task-started", sent)]
        if action == "finish-task":
            return [sentence_frame(sent, *item) for item in sentences] + [frame("task-finished", sent)]
        return []
    return lambda: FakeSocket(reply)


def test_dashscope_streaming_asr_start_and_sentences(monkeypatch):
    sockets, urls = fake_ws(monkeypatch, asr_socket([(1, "你"), (2, "世界")]))
    stt = build("ws", "stt", route="qwen.stt.ws", api_key="sk-qwen")
    ready = []

    async def on_ready():
        ready.append(len(sockets[0].sent))

    timeline = timing.Timeline("ws", {})
    token = timing.current.set(timeline)
    try:
        text = asyncio.run(stt.transcribe(16000, pcm_frames(b"\x00\x00" * 800), on_ready))
    finally:
        timing.current.reset(token)
    assert "stt_ready" in timeline.points
    assert text == "你世界"
    frames = [json.loads(item) for item in sockets[0].sent if isinstance(item, str)]
    assert frames[0]["header"]["action"] == "run-task"
    assert frames[0]["payload"] == {
        "task_group": "audio", "task": "asr", "function": "recognition",
        "model": stt.config.model, "input": {},
        "parameters": {"format": "pcm", "sample_rate": 16000,
                       "language_hints": stt.config.language_hints},
    }
    assert len({item["header"]["task_id"] for item in frames}) == 1
    assert frames[-1]["header"]["action"] == "finish-task"
    assert frames[-1]["payload"] == {"input": {}}
    assert ready == [1]  # only run-task was sent when the device may start recording
    assert urls[0][1] == {"Authorization": "Bearer sk-qwen"}


def test_dashscope_streaming_asr_merges_sentences(monkeypatch):
    fake_ws(monkeypatch, asr_socket([(2, "世界"), (0, "", True), (1, "你"), (1, "你好，")]))
    stt = build("ws", "stt", route="qwen.stt.ws")
    text = asyncio.run(stt.transcribe(16000, pcm_frames(b"\x00\x00"), nothing))
    assert text == "你好，世界"  # final text overwrites the interim one, heartbeats are skipped


def test_dashscope_streaming_asr_empty_is_no_speech(monkeypatch):
    fake_ws(monkeypatch, asr_socket([]))
    stt = build("ws", "stt", route="qwen.stt.ws")
    with pytest.raises(GatewayError) as error:
        asyncio.run(stt.transcribe(16000, pcm_frames(b"\x00\x00"), nothing))
    assert (error.value.code, error.value.status) == ("NO_SPEECH", 422)


def test_dashscope_streaming_asr_finished_before_audio(monkeypatch):
    fake_ws(monkeypatch, asr_socket(early_finish=True))

    async def stalled_audio():
        yield b"\x00\x00"
        await asyncio.Event().wait()

    stt = build("ws", "stt", route="qwen.stt.ws")
    with pytest.raises(BaseExceptionGroup) as caught:
        asyncio.run(stt.transcribe(16000, stalled_audio(), nothing))
    assert public_error(caught.value).code == "PROVIDER_PROTOCOL"


def test_dashscope_task_failed_keeps_codes_only(monkeypatch):
    fake_ws(monkeypatch, asr_socket(rejected=True))
    stt = build("ws", "stt", route="qwen.stt.ws")
    with pytest.raises(GatewayError) as caught:
        asyncio.run(stt.transcribe(16000, pcm_frames(b"\x00\x00"), nothing))
    error = caught.value
    assert error.code == "PROVIDER_REJECTED" and str(error) == "STT rejected the request"
    assert error.diagnostics["event"] == "task-failed"
    assert error.diagnostics["error_code"] == "InvalidParameter"
    assert "task_id" in error.diagnostics
    assert "private" not in failure_details(error, [])


# HTTP ASR -------------------------------------------------------------------

def test_dashscope_file_asr_body():
    def upstream(request):
        assert request.headers["Authorization"] == "Bearer sk-qwen"
        assert request.headers["X-DashScope-SSE"] == "disable"
        body = json.loads(request.content)
        assert body["parameters"]["format"] == "wav"
        assert body["parameters"]["sample_rate"] == "16000"
        assert body["parameters"].get("language_hints") == stt.config.language_hints
        content = body["input"]["messages"][0]["content"][0]
        assert content["type"] == "input_audio"
        uri = content["input_audio"]["data"]
        assert uri.startswith("data:audio/wav;base64,")
        with wave.open(io.BytesIO(base64.b64decode(uri.split(",", 1)[1]))) as wav:
            assert (wav.getnchannels(), wav.getsampwidth(), wav.getframerate()) == (1, 2, 16000)
        return httpx.Response(200, json={"output": {"text": " 你好 "}})

    stt = build("http", "stt", route="qwen.stt.http", api_key="sk-qwen", transport=upstream)
    assert asyncio.run(stt.transcribe(16000, pcm_frames(b"\x00\x00" * 10), nothing)) == "你好"


def test_dashscope_file_asr_empty_text_is_no_speech():
    stt = build("http", "stt", route="qwen.stt.http",
                transport=lambda request: httpx.Response(200, json={"output": {"text": ""}}))
    with pytest.raises(GatewayError) as error:
        asyncio.run(stt.transcribe(16000, pcm_frames(b"\x00\x00"), nothing))
    assert error.value.code == "NO_SPEECH"


def test_dashscope_http_error_keeps_code_without_message():
    stt = build("http", "stt", route="qwen.stt.http", transport=lambda request: httpx.Response(
        400, json={"code": "InvalidParameter", "message": "private account", "request_id": "req_1"}))
    with pytest.raises(GatewayError) as error:
        asyncio.run(stt.transcribe(16000, pcm_frames(b"\x00\x00"), nothing))
    assert error.value.code == "UPSTREAM_HTTP"
    assert error.value.diagnostics == {"provider": "STT", "status": 400, "code": "InvalidParameter"}
    assert "private" not in str(error.value)


def test_dashscope_http_200_code_is_rejected():
    stt = build("http", "stt", route="qwen.stt.http", transport=lambda request: httpx.Response(
        200, json={"code": "InvalidParameter", "message": "private", "request_id": "req_1"}))
    with pytest.raises(GatewayError) as error:
        asyncio.run(stt.transcribe(16000, pcm_frames(b"\x00\x00"), nothing))
    assert error.value.code == "PROVIDER_REJECTED"
    assert error.value.diagnostics == {"provider": "STT", "code": "InvalidParameter",
                                       "request_id": "req_1"}
    assert "private" not in failure_details(error.value, [])


# WebSocket TTS --------------------------------------------------------------

def tts_socket(frames=(), *, rejected=False):
    def reply(sent):
        if isinstance(sent, (bytes, bytearray)):
            return []
        action = control(sent)["action"]
        if action == "run-task":
            if rejected:
                return [{"header": {"event": "task-failed", "task_id": control(sent)["task_id"],
                                    "error_code": "InvalidParameter", "error_message": "private"}}]
            return [frame("task-started", sent)]
        if action == "continue-task":
            return list(frames)
        if action == "finish-task":
            return [frame("task-finished", sent)]
        return []
    return lambda: FakeSocket(reply)


@pytest.mark.parametrize(("message", "extra"), [
    ("[tts:]Engine return error code: 418", {"tts_engine_code": 418}),
    ("Request format is invalid!", {"tts_reason": "invalid_request_format"}),
    ("Text request limit violated, expected 1.", {"tts_reason": "text_request_limit"}),
    ("[tts:]Engine return error code: 418 private reply", {}),
])
def test_dashscope_tts_failure_details_are_bounded(message, extra):
    from gateway.providers.dashscope import checked

    with pytest.raises(GatewayError) as caught:
        checked({"header": {"event": "task-failed", "task_id": "turn1",
                            "error_code": "InvalidParameter", "error_message": message}}, "TTS")
    assert caught.value.code == "PROVIDER_REJECTED"
    assert caught.value.diagnostics == {
        "provider": "TTS", "event": "task-failed", "task_id": "turn1",
        "error_code": "InvalidParameter", **extra,
    }
    assert message not in failure_details(caught.value, [])


def test_dashscope_streaming_tts_protocol(monkeypatch):
    audio_sent = []

    def reply(sent):
        if isinstance(sent, (bytes, bytearray)):
            return []
        action = control(sent)["action"]
        if action == "run-task":
            return [frame("task-started", sent)]
        if action == "continue-task":
            if audio_sent:
                return [frame("result-generated", sent)]
            audio_sent.append(True)
            return [frame("result-generated", sent), b"\x01\x00\x02", b"\x00"]
        if action == "finish-task":
            return [frame("task-finished", sent)]
        return []

    sockets, urls = fake_ws(monkeypatch, lambda: FakeSocket(reply))
    tts = build("ws", "tts", route="qwen.tts.ws", api_key="sk-qwen")
    audio, output = gather_output()
    timeline = timing.Timeline("ws", {})
    token = timing.current.set(timeline)
    try:
        asyncio.run(tts.synthesize(collect_text("你", "好"), output))
    finally:
        timing.current.reset(token)
    assert "tts_ready" in timeline.points
    assert b"".join(audio) == b"\x01\x00\x02\x00"  # odd frames are re-joined
    frames = [json.loads(item) for item in sockets[0].sent if isinstance(item, str)]
    assert [item["header"]["action"] for item in frames] == [
        "run-task", "continue-task", "continue-task", "finish-task"]
    assert [item["payload"]["input"]["text"] for item in frames[1:3]] == ["你", "好"]
    assert frames[0]["payload"]["parameters"] == {
        "text_type": "PlainText", "voice": tts.config.voice, "format": "pcm",
        "sample_rate": tts.config.sample_rate, "volume": tts.config.volume,
        "rate": tts.config.rate, "pitch": tts.config.pitch,
    }
    assert urls[0][1] == {"Authorization": "Bearer sk-qwen"}


@pytest.mark.parametrize("outcome", ["success", "empty", "cancel"])
def test_dashscope_tts_connects_before_text(monkeypatch, outcome):
    async def scenario():
        waiting = asyncio.Event()
        release = asyncio.Event()

        async def text():
            waiting.set()
            await release.wait()
            if outcome == "success":
                yield "first"
                yield "second"

        def reply(sent):
            action = control(sent)["action"]
            if action == "run-task":
                return [frame("task-started", sent)]
            if action == "continue-task":
                return [b"\x01\x00"]
            return [frame("task-finished", sent)]

        sockets, urls = fake_ws(monkeypatch, lambda: FakeSocket(reply))
        tts = build("ws", "tts", route="qwen.tts.ws")
        audio, output = gather_output()
        task = asyncio.create_task(tts.synthesize(text(), output))
        try:
            await asyncio.wait_for(waiting.wait(), 2)
            assert len(urls) == 1 and sockets[0].sent == []
            if outcome == "cancel":
                task.cancel()
                with pytest.raises(asyncio.CancelledError):
                    await task
            elif outcome == "empty":
                release.set()
                with pytest.raises(GatewayError) as error:
                    await task
                assert error.value.code == "AUDIO_FORMAT"
            else:
                release.set()
                await asyncio.wait_for(task, 2)
                frames = [json.loads(sent) for sent in sockets[0].sent]
                assert [item["header"]["action"] for item in frames] == [
                    "run-task", "continue-task", "continue-task", "finish-task"]
                assert [item["payload"]["input"]["text"] for item in frames[1:3]] == ["first", "second"]
                assert b"".join(audio) == b"\x01\x00" * 2
            assert len(sockets) == 1 and sockets[0].closed
        finally:
            if not task.done():
                task.cancel()
                await asyncio.gather(task, return_exceptions=True)

    asyncio.run(scenario())


@pytest.mark.parametrize("failure", [ConnectionClosedError, TimeoutError])
@pytest.mark.parametrize("second_fails", [False, True])
def test_dashscope_retries_tts_start_once(monkeypatch, caplog, failure, second_fails):
    class StaleSocket(FakeSocket):
        async def recv(self):
            if failure is ConnectionClosedError:
                raise ConnectionClosedError(None, None)
            raise TimeoutError

    def stale():
        return StaleSocket(lambda _: [])

    def reply(sent):
        action = control(sent)["action"]
        if action == "run-task":
            return [frame("task-started", sent)]
        if action == "continue-task":
            return [b"\x01\x00"]
        return [frame("task-finished", sent)]

    sockets, urls = fake_ws(monkeypatch, stale, stale if second_fails else lambda: FakeSocket(reply))
    tts = build("ws", "tts", route="qwen.tts.ws")
    audio, output = gather_output()
    with caplog.at_level("INFO", logger="uvicorn.error"):
        if second_fails:
            with pytest.raises(GatewayError) as error:
                asyncio.run(tts.synthesize(collect_text("first", "second"), output))
            assert error.value.code == ("UPSTREAM_CLOSED" if failure is ConnectionClosedError else "UPSTREAM_TIMEOUT")
            assert not audio
        else:
            asyncio.run(tts.synthesize(collect_text("first", "second"), output))
            assert b"".join(audio) == b"\x01\x00" * 2
            frames = [json.loads(sent) for sent in sockets[1].sent]
            assert [item["payload"]["input"]["text"] for item in frames[1:3]] == ["first", "second"]
    assert len(urls) == 2 and all(item.closed for item in sockets)
    assert [control(sent)["action"] for sent in sockets[0].sent] == ["run-task"]
    assert "TTS connection went stale before run-task; reconnected idle_ms=" in caplog.text


@pytest.mark.parametrize("timeout_seconds,first_timeout", [(60, 5), (2, 2)])
def test_dashscope_tts_half_open_socket_uses_short_start_timeout(monkeypatch, timeout_seconds, first_timeout):
    def reply(sent):
        action = control(sent)["action"]
        if action == "run-task":
            return [frame("task-started", sent)]
        if action == "continue-task":
            return [b"\x01\x00"]
        return [frame("task-finished", sent)]

    sockets, _ = fake_ws(monkeypatch, lambda: FakeSocket(lambda _: []), lambda: FakeSocket(reply))
    waits = []
    recv = dashscope.base.Upstream.recv

    async def observe_timeout(self, seconds):
        first_socket = self.ws is sockets[0]
        if first_socket or not waits or len(waits) == 1:
            waits.append(seconds)
        # Exercise the actual timeout path without waiting seconds in the test.
        return await recv(self, 0.001 if first_socket else seconds)

    monkeypatch.setattr(dashscope.base.Upstream, "recv", observe_timeout)
    tts = build("ws", "tts", route="qwen.tts.ws", timeout_seconds=timeout_seconds)
    audio, output = gather_output()
    asyncio.run(tts.synthesize(collect_text("first"), output))

    assert waits == [first_timeout, timeout_seconds]
    assert len(sockets) == 2 and all(socket.closed for socket in sockets)
    assert b"".join(audio) == b"\x01\x00"


def test_dashscope_streaming_tts_empty_audio(monkeypatch):
    fake_ws(monkeypatch, tts_socket())
    tts = build("ws", "tts", route="qwen.tts.ws")
    with pytest.raises(BaseExceptionGroup) as caught:
        asyncio.run(tts.synthesize(collect_text("你好"), gather_output()[1]))
    assert public_error(caught.value).code == "AUDIO_FORMAT"


def test_dashscope_streaming_tts_odd_tail(monkeypatch):
    fake_ws(monkeypatch, tts_socket([b"\x01"]))
    tts = build("ws", "tts", route="qwen.tts.ws")
    with pytest.raises(BaseExceptionGroup) as caught:
        asyncio.run(tts.synthesize(collect_text("你好"), gather_output()[1]))
    assert public_error(caught.value).code == "AUDIO_FORMAT"


def test_dashscope_streaming_tts_rejected(monkeypatch):
    fake_ws(monkeypatch, tts_socket(rejected=True))
    tts = build("ws", "tts", route="qwen.tts.ws")
    with pytest.raises(GatewayError) as caught:
        asyncio.run(tts.synthesize(collect_text("你好"), gather_output()[1]))
    assert caught.value.code == "PROVIDER_REJECTED"
    assert "private" not in failure_details(caught.value, [])


# HTTP TTS -------------------------------------------------------------------

def sse(*events):
    body = "".join(f"data: {json.dumps(event)}\n\n" for event in events)
    return lambda request: httpx.Response(200, headers={"content-type": "text/event-stream"},
                                          text=body)


def audio_event(data, **extra):
    return {"output": {"audio": {"data": data}, **extra}}


def test_dashscope_http_tts_streams_base64_pcm():
    def upstream(request):
        assert request.headers["Authorization"] == "Bearer sk-qwen"
        assert request.headers["X-DashScope-SSE"] == "enable"
        body = json.loads(request.content)
        assert body["input"]["text"] == "你好"
        assert body["input"]["voice"] == tts.config.voice
        assert body["input"]["format"] == "pcm"
        assert body["input"]["sample_rate"] == tts.config.sample_rate
        return sse({"output": {"type": "sentence-begin"}},
                   audio_event(base64.b64encode(b"\x01\x00").decode()),
                   audio_event(base64.b64encode(b"\x02\x00").decode(),
                               finish_reason="stop"))(request)

    tts = build("http", "tts", route="qwen.tts.http", api_key="sk-qwen", transport=upstream)
    assert tts.sample_rate == tts.config.sample_rate
    audio, output = gather_output()
    asyncio.run(tts.synthesize(collect_text("你", "好"), output))
    assert b"".join(audio) == b"\x01\x00\x02\x00"


def test_dashscope_http_tts_requires_stop():
    tts = build("http", "tts", route="qwen.tts.http",
                transport=sse(audio_event(base64.b64encode(b"\x01\x00").decode())))
    with pytest.raises(GatewayError) as caught:
        asyncio.run(tts.synthesize(collect_text("你好"), gather_output()[1]))
    assert caught.value.code == "PROVIDER_PROTOCOL"


def test_dashscope_http_tts_rejects_code_event():
    tts = build("http", "tts", route="qwen.tts.http", transport=sse(
        {"code": "InvalidParameter", "message": "private", "request_id": "req_1"}))
    with pytest.raises(GatewayError) as caught:
        asyncio.run(tts.synthesize(collect_text("你好"), gather_output()[1]))
    assert caught.value.code == "PROVIDER_REJECTED"
    assert caught.value.diagnostics == {"provider": "TTS", "code": "InvalidParameter",
                                        "request_id": "req_1"}
    assert "private" not in failure_details(caught.value, [])


def test_dashscope_http_tts_invalid_base64():
    tts = build("http", "tts", route="qwen.tts.http", transport=sse(audio_event("!!!")))
    with pytest.raises(GatewayError) as caught:
        asyncio.run(tts.synthesize(collect_text("你好"), gather_output()[1]))
    assert caught.value.code == "PROVIDER_PROTOCOL"


# End to end over the gateway's HTTP v1 transport ----------------------------

def dashscope_http(request):
    if request.url.path.endswith("/multimodal-generation/generation"):
        return httpx.Response(200, json={"output": {"text": "你好"}})
    events = [audio_event(base64.b64encode(b"\x01\x00" * 40).decode()),
              audio_event(base64.b64encode(b"\x02\x00" * 40).decode(), finish_reason="stop")]
    return httpx.Response(200, headers={"content-type": "text/event-stream"},
                          text="".join(f"data: {json.dumps(event)}\n\n" for event in events))


def test_gateway_http_end_to_end_with_qwen():
    """qwen.stt.http -> fake LLM -> qwen.tts.http over /v1/turn returns a WAV."""
    settings = config("http")
    settings["pipelines"]["http"].update(stt="qwen.stt.http", tts="qwen.tts.http")
    with running(settings) as (app, client):
        stages = app.state.settings.pipelines["http"]
        pipeline = app.state.pipelines["http"]
        upstream = httpx.AsyncClient(transport=httpx.MockTransport(dashscope_http))
        pipeline.stt = stages["stt"].adapter(stages["stt"].config, upstream)
        pipeline.tts = stages["tts"].adapter(stages["tts"].config, upstream)
        response = client.post("/v1/turn", headers=headers("audio/wav"), content=wav_input())
    assert response.status_code == 200
    assert response.headers["content-type"] == "audio/wav"
    assert base64.b64decode(response.headers["X-Transcript-Base64"]).decode() == "你好"
    with wave.open(io.BytesIO(response.content)) as wav:
        assert (wav.getnchannels(), wav.getframerate()) == (1, pipeline.sample_rate)
