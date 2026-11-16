import asyncio
import base64
import io
import wave

import pytest

from gateway.config import validate
from gateway.errors import GatewayError
from gateway.runtime import Runtime
from helpers import FakeLLM, FakeSTT, FakeTTS, config, headers, running, wav_input


def decode(value):
    return base64.b64decode(value).decode()


def test_http_contract_and_history():
    llm = FakeLLM()
    with running(config(), llm=llm) as (app, client):
        assert "/ws/v1/turn" not in {route.path for route in app.routes}
        assert client.get("/health").json() == {"status": "ready"}
        assert client.get("/v1/turn").status_code == 405
        assert client.post("/v1/text-turn", json={"text": "你好"}).status_code == 401
        text = client.post("/v1/text-turn", headers=headers(), json={"text": "你好"})
        assert text.status_code == 200 and text.headers["content-type"].startswith("audio/wav")
        assert decode(text.headers["x-reply-base64"]) == "收到"
        with wave.open(io.BytesIO(text.content)) as audio:
            assert (audio.getnchannels(), audio.getframerate(), audio.getnframes()) == (1, 32000, 100)
        voice = client.post("/v1/turn", headers=headers("audio/wav"), content=wav_input())
        assert voice.status_code == 200
        assert decode(voice.headers["x-transcript-base64"]) == "你好"
        assert decode(voice.headers["x-reply-base64"]) == "收到"
        assert llm.calls[1][-3:] == [{"role": "user", "content": "你好"}, {"role": "assistant", "content": "收到"},
                                     {"role": "user", "content": "你好"}]


def test_http_input_rejection():
    with running(config()) as (_, client):
        assert client.post("/v1/turn", headers=headers(), content=b"{}").status_code == 415
        assert client.post("/v1/turn", headers=headers("audio/wav"), content=b"bad").status_code == 422
        assert client.post("/v1/turn", headers=headers("audio/wav"), content=wav_input(rate=11025)).status_code == 422
        assert client.post("/v1/text-turn", headers=headers(), json={"text": ""}).status_code == 422
        assert client.post("/v1/text-turn", headers=headers(session="../bad"), json={"text": "你好"}).status_code == 400
        assert client.post("/v1/text-turn", headers=headers(), content=b"{").status_code == 422
        too_big = b"x" * (3 * 1024 * 1024 + 1)
        assert client.post("/v1/turn", headers=headers("audio/wav"), content=too_big).status_code == 413


def test_stereo_upload_reaches_stt_as_mono():
    seen = []

    class RecordingSTT(FakeSTT):
        async def transcribe(self, rate, audio, ready):
            seen.append((rate, b"".join([chunk async for chunk in audio])))
            return "你好"

    with running(config(), stt=RecordingSTT()) as (_, client):
        stereo = wav_input(channels=2, samples=b"\x02\x00\x04\x00" * 8000)
        assert client.post("/v1/turn", headers=headers("audio/wav"), content=stereo).status_code == 200
    assert seen == [(16000, b"\x03\x00" * 8000)]


def test_failure_releases_capacity_without_history():
    settings = config()
    settings["server"]["max_concurrent_turns"] = 1

    class FailingTTS(FakeTTS):
        async def synthesize(self, text, output):
            raise GatewayError("PROVIDER_REJECTED", "TTS rejected the request")

    with running(settings, tts=FailingTTS()) as (app, client):
        response = client.post("/v1/text-turn", headers=headers(), json={"text": "你好"})
        assert response.status_code == 502 and response.json() == {"detail": "TTS rejected the request"}
        assert app.state.runtime.sessions["test"].history == []
        assert app.state.runtime.active == 0


def test_http_rate_limit():
    settings = config()
    settings["server"]["max_turns_per_minute"] = 1
    with running(settings) as (_, client):
        assert client.post("/v1/text-turn", headers=headers(), json={"text": "你好"}).status_code == 200
        assert client.post("/v1/text-turn", headers=headers(), json={"text": "你好"}).status_code == 429


def test_runtime_serializes_http_and_releases_cancelled_waiter():
    async def scenario():
        runtime = Runtime(validate(config()).server)
        async with runtime.reserve("same", wait_for_session=True):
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
    runtime = Runtime({**validate(config()).server, "max_sessions": 1})
    first = runtime.reserve("first")
    with pytest.raises(GatewayError) as error:
        runtime.reserve("second")
    assert error.value.code == "SESSION_LIMIT"
    first.release()
    runtime.sessions["first"].touched -= 4000
    second = runtime.reserve("second")
    assert "first" not in runtime.sessions
    second.release()
