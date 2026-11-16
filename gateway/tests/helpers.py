"""Shared test helpers: example config, WAV builders and fake providers."""

import asyncio
import copy
import io
import json
import struct
import wave
from contextlib import asynccontextmanager, contextmanager
from pathlib import Path

from fastapi.testclient import TestClient

from gateway.app import create_app

ROOT = Path(__file__).resolve().parents[1]
TOKEN = "test-" + "x" * 40


def config(mode="http"):
    value = json.loads((ROOT / "config.example.json").read_text(encoding="utf-8"))
    value["server"].update(mode=mode, device_token=TOKEN)
    return value


def headers(content_type="application/json", session="test"):
    return {"X-Device-Token": TOKEN, "X-Session-Id": session, "Content-Type": content_type}


def wav_input(channels=1, rate=16000, samples=None):
    output = io.BytesIO()
    with wave.open(output, "wb") as wav:
        wav.setparams((channels, 2, rate, 0, "NONE", "not compressed"))
        wav.writeframes(samples if samples is not None else b"\x00\x00" * rate * channels)
    return output.getvalue()


def streamed_wav(pcm: bytes, rate=16000, size=0xFFFFFFFF):
    """A WAV whose writer did not know the data length in advance."""
    fmt = struct.pack("<HHIIHH", 1, 1, rate, rate * 2, 2, 16)
    return (b"RIFF" + struct.pack("<I", size) + b"WAVE" + b"fmt " + struct.pack("<I", 16) + fmt
            + b"data" + struct.pack("<I", size) + pcm)


class FakeSTT:
    STREAMING = True
    RATES = frozenset({16000})

    def __init__(self, text="你好"):
        self.text = text

    async def transcribe(self, rate, audio, ready):
        await ready()
        async for _ in audio:
            pass
        return self.text


class FakeLLM:
    def __init__(self, *deltas):
        self.deltas = deltas or ("收到",)
        self.calls = []

    async def stream(self, messages):
        self.calls.append(copy.deepcopy(messages))
        for delta in self.deltas:
            yield delta


class FakeTTS:
    sample_rate = 32000

    def __init__(self):
        self.texts = []

    async def synthesize(self, text, output):
        async for chunk in text:
            self.texts.append(chunk)
            await output(b"\x01\x00" * 100)


@contextmanager
def running(settings, *, stt=None, llm=None, tts=None):
    app = create_app(settings)
    with TestClient(app) as client:
        stt, llm, tts = stt or FakeSTT(), llm or FakeLLM(), tts or FakeTTS()
        for pipeline in app.state.pipelines.values():
            pipeline.stt, pipeline.llm, pipeline.tts = stt, llm, tts
        yield app, client


class FakeSocket:
    """Scripted upstream WebSocket. ``reply(sent)`` returns frames to queue."""

    def __init__(self, reply, opening=()):
        self.reply, self.sent, self.closed = reply, [], False
        self.events = asyncio.Queue()
        for frame in opening:
            self.events.put_nowait(frame)

    async def send(self, data):
        self.sent.append(data)
        for frame in self.reply(data):
            await self.events.put(frame)

    async def recv(self):
        frame = await self.events.get()
        return frame if isinstance(frame, (bytes, str)) else json.dumps(frame)


def fake_ws(monkeypatch, *factories):
    """Patch provider WebSocket connections to hand out scripted sockets in order."""
    from gateway.providers import base

    sockets, urls, pending = [], [], list(factories)

    @asynccontextmanager
    async def connect(url, headers):
        urls.append((url, headers))
        socket = pending.pop(0)()
        sockets.append(socket)
        try:
            yield socket
        finally:
            socket.closed = True

    monkeypatch.setattr(base, "ws_connect", connect)
    return sockets, urls


async def collect_text(*chunks):
    for chunk in chunks:
        yield chunk
