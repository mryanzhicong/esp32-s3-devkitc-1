"""Upstream wire formats, checked against each vendor's published protocol."""

import asyncio
import io
import json
import wave

import httpx
import pytest

from gateway import timing
from gateway.config import validate
from gateway.errors import GatewayError, failure_details, public_error
from gateway.providers import senseaudio
from helpers import TOKEN, FakeSocket, collect_text, config, fake_ws


def build(mode, stage, route=None, transport=None, **options):
    raw = config(mode)
    if route:
        raw["pipelines"][mode][stage] = route
    settings = validate(raw)
    item = settings.pipelines[mode][stage]
    cfg = item.config.model_copy(update=options) if options else item.config
    client = httpx.AsyncClient(transport=httpx.MockTransport(transport or (lambda r: httpx.Response(500))))
    return item.adapter(cfg, client)


async def pcm_frames(*chunks):
    for chunk in chunks:
        yield chunk


async def nothing():
    pass


def gather_output():
    audio = []

    async def output(pcm):
        assert len(pcm) % 2 == 0
        audio.append(pcm)
    return audio, output


def multipart_wav(request) -> bytes:
    body = request.content
    start = body.index(b"RIFF")
    return body[start:]


# DeepSeek -------------------------------------------------------------------

def test_deepseek_asr_uploads_mono_wav_without_model():
    def upstream(request):
        assert request.url.path == "/v1/tools/asr"
        assert b'name="file"' in request.content and b'name="model"' not in request.content
        with wave.open(io.BytesIO(multipart_wav(request))) as wav:
            assert (wav.getnchannels(), wav.getframerate()) == (1, 16000)
        return httpx.Response(200, json={"request_id": "r", "text": " 你好 ", "duration_ms": 300})

    stt = build("http", "stt", transport=upstream)
    assert asyncio.run(stt.transcribe(16000, pcm_frames(b"\x00\x00" * 4800), nothing)) == "你好"


def test_deepseek_asr_empty_text_is_no_speech():
    stt = build("http", "stt", transport=lambda r: httpx.Response(200, json={"text": ""}))
    with pytest.raises(GatewayError) as error:
        asyncio.run(stt.transcribe(16000, pcm_frames(b"\x00\x00"), nothing))
    assert (error.value.code, error.value.status) == ("NO_SPEECH", 422)


def test_deepseek_http_tts_requests_pcm_and_streams_it():
    def upstream(request):
        body = json.loads(request.content)
        assert body == {"text": "你好", "voice_id": tts.config.voice_id, "format": "pcm"}
        return httpx.Response(200, content=b"\x01\x00" * 3000)

    tts = build("http", "tts", transport=upstream)
    assert tts.sample_rate == 24000
    audio, output = gather_output()
    asyncio.run(tts.synthesize(collect_text("你", "好"), output))
    assert b"".join(audio) == b"\x01\x00" * 3000 and len(audio) == 3


def test_deepseek_http_tts_rejects_incomplete_pcm():
    tts = build("http", "tts", transport=lambda r: httpx.Response(200, content=b"\x01\x00\x02"))
    with pytest.raises(GatewayError) as error:
        asyncio.run(tts.synthesize(collect_text("你好"), gather_output()[1]))
    assert error.value.code == "AUDIO_FORMAT"


def test_http_error_keeps_code_but_not_message():
    def upstream(request):
        return httpx.Response(400, json={"error": {"code": "invalid_input", "message": "private text"}})

    tts = build("http", "tts", transport=upstream)
    with pytest.raises(GatewayError) as error:
        asyncio.run(tts.synthesize(collect_text("你好"), gather_output()[1]))
    assert error.value.code == "UPSTREAM_HTTP" and "400" in str(error.value)
    assert error.value.diagnostics == {"provider": "TTS", "status": 400, "code": "invalid_input"}
    assert "private" not in failure_details(error.value, [])


def test_deepseek_ws_tts_url_events_and_pcm(monkeypatch):
    def reply(sent):
        if json.loads(sent)["event"] == "finish_text":
            return [b"\x01\x00\x02", b"\x00", {"event": "finish", "code": "success"}]
        return []

    sockets, urls = fake_ws(monkeypatch, lambda: FakeSocket(reply))
    tts = build("ws", "tts", route="deepseek.tts.ws")
    audio, output = gather_output()
    timeline = timing.Timeline("ws", {})
    token = timing.current.set(timeline)
    try:
        asyncio.run(tts.synthesize(collect_text("你好"), output))
    finally:
        timing.current.reset(token)
    assert "tts_ready" in timeline.points
    assert b"".join(audio) == b"\x01\x00\x02\x00"
    url, headers = urls[0]
    assert url == f"wss://api.deepseek.com/v1/tools/tts?voice_id={tts.config.voice_id}&format=pcm"
    assert [json.loads(frame) for frame in sockets[0].sent] == [{"event": "text", "text": "你好"},
                                                                {"event": "finish_text"}]
    assert sockets[0].closed


def test_deepseek_ws_tts_finish_error(monkeypatch):
    def reply(sent):
        return [{"event": "finish", "code": "content_filter", "message": "private"}] \
            if json.loads(sent)["event"] == "finish_text" else []

    fake_ws(monkeypatch, lambda: FakeSocket(reply))
    tts = build("ws", "tts", route="deepseek.tts.ws")
    with pytest.raises(BaseExceptionGroup) as caught:
        asyncio.run(tts.synthesize(collect_text("你好"), gather_output()[1]))
    error = public_error(caught.value)
    assert error.code == "PROVIDER_REJECTED" and error.diagnostics["code"] == "content_filter"


# SenseAudio -----------------------------------------------------------------

def test_senseaudio_file_asr_form():
    def upstream(request):
        assert request.url.path == "/v1/audio/transcriptions"
        content = request.content
        assert f'name="model"\r\n\r\n{stt.config.model}'.encode() in content
        assert f'name="language"\r\n\r\n{stt.config.language}'.encode() in content
        return httpx.Response(200, json={"text": "你好"})

    stt = build("http", "stt", route="senseaudio.stt.http", transport=upstream)
    assert asyncio.run(stt.transcribe(16000, pcm_frames(b"\x00\x00" * 10), nothing)) == "你好"


def test_senseaudio_http_tts_body_and_base_resp():
    bodies = []

    def ok(request):
        bodies.append(json.loads(request.content))
        return httpx.Response(200, json={"data": {"audio": "01000200", "status": 2},
                                         "extra_info": {"audio_format": "pcm", "audio_channel": 1,
                                                        "audio_sample_rate": tts.config.sample_rate},
                                         "base_resp": {"status_code": 0, "status_msg": "success"}})

    tts = build("http", "tts", route="senseaudio.tts.http", transport=ok)
    audio, output = gather_output()
    asyncio.run(tts.synthesize(collect_text("你", "好"), output))
    assert b"".join(audio) == b"\x01\x00\x02\x00"
    assert bodies[0]["text"] == "你好" and bodies[0]["stream"] is False
    assert bodies[0]["audio_setting"] == {"format": "pcm", "sample_rate": tts.config.sample_rate,
                                          "channel": 1}
    assert bodies[0]["voice_setting"]["voice_id"] == tts.config.voice_id

    def rejected(request):
        return httpx.Response(200, json={"trace_id": "trace_0123456789",
                                         "base_resp": {"status_code": 1004, "status_msg": "private"}})

    tts = build("http", "tts", route="senseaudio.tts.http", transport=rejected)
    with pytest.raises(GatewayError) as error:
        asyncio.run(tts.synthesize(collect_text("你好"), output))
    assert error.value.code == "PROVIDER_REJECTED"
    assert error.value.diagnostics["status_code"] == 1004
    assert "private" not in failure_details(error.value, [])


def senseaudio_socket(kind):
    def reply(sent):
        if isinstance(sent, bytes):
            return []
        name = json.loads(sent)["event"]
        if name == "task_start":
            return [{"event": "task_started"}]
        if name == "task_continue":
            return [{"event": "task_continued", "data": {"audio": "01"}},
                    {"event": "task_continued", "data": {"audio": "000200"}}]
        if name == "task_finish":
            results = [{"event": "result_final", "data": {"segment_id": 0, "text": "你"}},
                       {"event": "result_final", "data": {"segment_id": 0, "text": "你好，"}},
                       {"event": "result_final", "data": {"segment_id": 1, "text": "世界"}}] if kind == "stt" else []
            return results + [{"event": "task_finished"}]
        return []
    return lambda: FakeSocket(reply, opening=[{"event": "connected_success"}])


def test_senseaudio_streaming_asr_segments_and_upload(monkeypatch):
    sockets, urls = fake_ws(monkeypatch, senseaudio_socket("stt"))
    stt = build("ws", "stt", route="senseaudio.stt.ws")
    ready = []

    async def on_ready():
        ready.append(True)

    text = asyncio.run(stt.transcribe(16000, pcm_frames(b"\x00\x00" * 1600, b"\x00\x00" * 1600), on_ready))
    assert text == "你好，世界" and ready == [True]
    start = json.loads(sockets[0].sent[0])
    assert start == {"event": "task_start", "model": stt.config.model,
                     "audio_setting": {"format": "pcm", "sample_rate": 16000, "channel": 1}}
    assert [len(frame) for frame in sockets[0].sent[1:3]] == [3200, 3200]
    assert json.loads(sockets[0].sent[3]) == {"event": "task_finish"}
    assert urls[0][1] == {}


def test_senseaudio_streaming_tts_joins_fragments(monkeypatch):
    sockets, urls = fake_ws(monkeypatch, senseaudio_socket("tts"))
    tts = build("ws", "tts", route="senseaudio.tts.ws", api_key="sk-sense")
    audio, output = gather_output()
    timeline = timing.Timeline("ws", {})
    token = timing.current.set(timeline)
    try:
        asyncio.run(tts.synthesize(collect_text("你好"), output))
    finally:
        timing.current.reset(token)
    assert "tts_ready" in timeline.points
    assert b"".join(audio) == b"\x01\x00\x02\x00"
    events = [json.loads(frame)["event"] for frame in sockets[0].sent]
    assert events == ["task_start", "task_continue", "task_finish"]
    assert json.loads(sockets[0].sent[0])["audio_setting"] == {"format": "pcm",
                                                              "sample_rate": tts.config.sample_rate,
                                                              "channel": 1}
    assert urls[0][1] == {"Authorization": "Bearer sk-sense", "Content-Type": "application/json"}


def test_senseaudio_tts_rejects_wrong_format(monkeypatch):
    def reply(sent):
        name = json.loads(sent)["event"]
        if name == "task_start":
            return [{"event": "task_started"}]
        if name == "task_continue":
            return [{"event": "task_continued", "extra_info": {"audio_format": "mp3"}}]
        return []

    fake_ws(monkeypatch, lambda: FakeSocket(reply, opening=[{"event": "connected_success"}]))
    with pytest.raises(BaseExceptionGroup) as caught:
        asyncio.run(build("ws", "tts", route="senseaudio.tts.ws").synthesize(collect_text("你好"), gather_output()[1]))
    assert public_error(caught.value).code == "AUDIO_FORMAT"


@pytest.mark.parametrize("event", [
    {"event": "task_failed", "base_resp": {"status_code": 1002, "status_msg": "private account and text"}},
    {"event": "task_continued", "base_resp": {"status_code": 2013}},
    {"event": "task_failed"},
])
def test_senseaudio_rejection_keeps_codes_without_response_body(event):
    event = {**event, "trace_id": "trace_0123456789", "data": {"text": "private reply"}}
    with pytest.raises(GatewayError) as caught:
        senseaudio.checked(event, "TTS")
    error = caught.value
    assert error.code == "PROVIDER_REJECTED" and str(error) == "TTS rejected the request"
    assert error.diagnostics["status_code"] == event.get("base_resp", {}).get("status_code", 0)
    detail = failure_details(error, [])
    assert "trace_0123456789" in detail and "private" not in detail


@pytest.mark.parametrize("response", [[], None, {"status_code": "1002"}, {"status_code": False}])
def test_senseaudio_invalid_status_is_protocol_error(response):
    with pytest.raises(GatewayError) as caught:
        senseaudio.checked({"base_resp": response}, "TTS")
    assert caught.value.code == "PROVIDER_PROTOCOL"


def test_senseaudio_diagnostics_reject_unbounded_ids():
    with pytest.raises(GatewayError) as caught:
        senseaudio.checked({"event": "task_failed", "trace_id": "bad\n" + "x" * 1000,
                            "base_resp": {"status_code": 1002}}, "TTS")
    assert "trace_id" not in caught.value.diagnostics


# OpenAI-compatible LLM ------------------------------------------------------

def sse(*events, content_type="text/event-stream"):
    body = "".join(f"data: {event}\n\n" for event in events)
    return lambda request: httpx.Response(200, headers={"content-type": content_type}, text=body)


def chunk(text, finish=None):
    return json.dumps({"choices": [{"delta": {"content": text}, "finish_reason": finish}]})


async def drain(llm):
    return [delta async for delta in llm.stream([{"role": "user", "content": "你好"}])]


def test_llm_streams_deltas():
    requests = []

    def upstream(request):
        requests.append(json.loads(request.content))
        assert request.url.path == "/chat/completions"
        return sse(chunk("你"), chunk("好", "stop"), "[DONE]")(request)

    llm = build("http", "llm", transport=upstream)
    assert asyncio.run(drain(llm)) == ["你", "好"]
    assert requests[0] == {"model": "deepseek-flash", "stream": True,
                           "messages": [{"role": "user", "content": "你好"}]}


@pytest.mark.parametrize("transport,code", [
    (sse(chunk("你")), "LLM_STREAM"),
    (sse("[DONE]", content_type="application/json"), "PROVIDER_PROTOCOL"),
    (sse('{"choices": [{"delta": {"content": 5}}]}'), "PROVIDER_PROTOCOL"),
    (sse('{"error": {"message": "private"}}'), "LLM_STREAM"),
    (lambda r: httpx.Response(403, text="private account details"), "UPSTREAM_HTTP"),
])
def test_llm_failures(transport, code):
    with pytest.raises(GatewayError) as error:
        asyncio.run(drain(build("http", "llm", transport=transport)))
    assert error.value.code == code and "private" not in str(error.value)


def test_diagnostics_redact_credentials():
    raw = config()
    raw["providers"]["deepseek"]["api_key"] = "private-key"
    settings = validate(raw)
    detail = failure_details(RuntimeError(f"{TOKEN} private-key Bearer other-secret"), settings.secrets)
    assert TOKEN not in detail and "private-key" not in detail and "other-secret" not in detail
