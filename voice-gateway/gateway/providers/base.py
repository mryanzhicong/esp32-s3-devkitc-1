"""Provider interfaces, shared stage config and upstream helpers.

Every adapter declares the stage it serves, its protocol name, the URL
schemes it accepts and a pydantic ``Config`` model. Configuration is checked
against that model at startup, so unsupported options fail before serving.
"""
from __future__ import annotations

import asyncio
import json
import re
from collections.abc import AsyncIterator, Awaitable, Callable
from contextlib import asynccontextmanager
from typing import ClassVar
from urllib.parse import urlsplit

import httpx
from pydantic import BaseModel, ConfigDict, Field
from websockets.asyncio.client import connect
from websockets.exceptions import ConnectionClosed, InvalidHandshake, InvalidStatus, InvalidURI

from ..errors import GatewayError

Output = Callable[[bytes], Awaitable[None]]
Ready = Callable[[], Awaitable[None]]
# Speech-end events: the adapter calls it with a v2 reason ("vad", "no_speech",
# "max_duration") when it can tell the user stopped talking (plan 04).
SpeechEnd = Callable[[str], Awaitable[None]]

LOCAL_HOSTS = ("localhost", "127.0.0.1", "::1")
MAX_RESPONSE = 16 * 1024 * 1024
MAX_SPEECH_SECONDS = 120
FRAME_BYTES = 2048
SAFE_ID = re.compile(r"[A-Za-z0-9_.-]{1,96}")


class StageConfig(BaseModel):
    model_config = ConfigDict(extra="forbid", frozen=True, strict=True)
    URL_FIELD: ClassVar[str] = "endpoint_url"

    protocol: str
    api_key: str = ""
    timeout_seconds: float = Field(60, ge=1, le=120)
    allow_insecure_http: bool = False

    @property
    def url(self) -> str:
        return getattr(self, self.URL_FIELD)


class EndpointConfig(StageConfig):
    endpoint_url: str


class Provider:
    STAGE: ClassVar[str]
    PROTOCOL: ClassVar[str]
    SCHEMES: ClassVar[tuple[str, ...]]
    Config: ClassVar[type[StageConfig]]
    URL_FIELD_NEEDS_PATH: ClassVar[bool] = True

    def __init__(self, config: StageConfig, client: httpx.AsyncClient):
        self.config, self.client = config, client

    @classmethod
    def check_url(cls, config: StageConfig) -> str | None:
        """Return a problem with the configured URL, or None."""
        url = urlsplit(config.url)
        if url.scheme not in cls.SCHEMES or not url.hostname or url.username or url.password \
                or url.query or url.fragment:
            return "is invalid"
        if url.scheme in ("http", "ws") and url.hostname not in LOCAL_HOSTS \
                and config.api_key and not config.allow_insecure_http:
            return "cannot send an API key over plaintext"
        if cls.URL_FIELD_NEEDS_PATH and url.path in ("", "/"):
            return "requires a complete path"
        return None


class STT(Provider):
    STAGE = "stt"
    STREAMING: ClassVar[bool]
    RATES: ClassVar[frozenset[int] | None] = None

    async def transcribe(self, rate: int, audio: AsyncIterator[bytes], ready: Ready,
                         on_speech_end: SpeechEnd | None = None) -> str:
        raise NotImplementedError


class LLM(Provider):
    STAGE = "llm"
    URL_FIELD_NEEDS_PATH = False

    def stream(self, messages: list[dict]) -> AsyncIterator[str]:
        raise NotImplementedError


class TTS(Provider):
    STAGE = "tts"

    @property
    def sample_rate(self) -> int:
        raise NotImplementedError

    async def synthesize(self, text: AsyncIterator[str], output: Output):
        raise NotImplementedError


def bearer(api_key: str) -> dict:
    return {"Authorization": f"Bearer {api_key}"} if api_key else {}


def safe_id(value) -> str | None:
    return value if isinstance(value, str) and SAFE_ID.fullmatch(value) else None


async def collect(audio: AsyncIterator[bytes], ready: Ready) -> bytes:
    """Buffer a whole recording for providers without streaming input."""
    await ready()
    data = bytearray()
    async for chunk in audio:
        data.extend(chunk)
    return bytes(data)


def require_text(text, label: str) -> str:
    if not isinstance(text, str):
        raise GatewayError("PROVIDER_PROTOCOL", f"{label} returned no text")
    if not text.strip():
        raise GatewayError("NO_SPEECH", "No speech was recognized", 422)
    return text.strip()


class PcmStream:
    """Forward upstream PCM16 in even 2 KiB frames and bound its length."""

    def __init__(self, rate: int, output: Output):
        self.limit = rate * 2 * MAX_SPEECH_SECONDS
        self.output, self.total, self.tail = output, 0, b""

    async def feed(self, data: bytes):
        pcm = self.tail + data
        even = len(pcm) & ~1
        self.tail, pcm = pcm[even:], pcm[:even]
        self.total += len(pcm)
        if self.total > self.limit:
            raise GatewayError("AUDIO_LIMIT", f"TTS audio exceeds {MAX_SPEECH_SECONDS} seconds")
        for offset in range(0, len(pcm), FRAME_BYTES):
            await self.output(pcm[offset:offset + FRAME_BYTES])

    def finish(self):
        if self.tail or not self.total:
            raise GatewayError("AUDIO_FORMAT", "TTS ended with empty or incomplete PCM")


# HTTP helpers ---------------------------------------------------------------

def timeout(config: StageConfig) -> httpx.Timeout:
    return httpx.Timeout(config.timeout_seconds, connect=15)


async def rejected(response: httpx.Response, label: str) -> GatewayError:
    """Map a non-2xx response to an error without exposing its body."""
    diagnostics = {"provider": label, "status": response.status_code}
    body = bytearray()
    async for chunk in response.aiter_bytes():
        body.extend(chunk)
        if len(body) > 4096:
            break
    try:
        value = json.loads(bytes(body))
        error = value.get("error", value) if isinstance(value, dict) else {}
        code = safe_id(error.get("code")) if isinstance(error, dict) else None
        if code:
            diagnostics["code"] = code
    except (ValueError, UnicodeDecodeError):
        pass
    return GatewayError("UPSTREAM_HTTP", f"{label} returned HTTP {response.status_code}",
                        diagnostics=diagnostics)


@asynccontextmanager
async def post_stream(client: httpx.AsyncClient, config: StageConfig, label: str, url: str | None = None,
                      headers: dict | None = None, **kwargs):
    try:
        merged = {**bearer(config.api_key), **(headers or {})}
        async with client.stream("POST", url or config.url, headers=merged,
                                 timeout=timeout(config), **kwargs) as response:
            if not 200 <= response.status_code < 300:
                raise await rejected(response, label)
            yield response
    except httpx.HTTPError as exc:
        raise GatewayError("UPSTREAM_FAILED", f"{label} is unavailable") from exc


async def post(client: httpx.AsyncClient, config: StageConfig, label: str,
               headers: dict | None = None, **kwargs) -> bytes:
    async with post_stream(client, config, label, headers=headers, **kwargs) as response:
        data = bytearray()
        async for chunk in response.aiter_bytes():
            if len(data) + len(chunk) > MAX_RESPONSE:
                raise GatewayError("RESPONSE_LIMIT", f"{label} response is too large")
            data.extend(chunk)
        return bytes(data)


def decode_json(data, label: str) -> dict:
    try:
        value = json.loads(data)
    except (ValueError, TypeError, UnicodeDecodeError) as exc:
        raise GatewayError("PROVIDER_PROTOCOL", f"{label} returned invalid JSON") from exc
    if not isinstance(value, dict):
        raise GatewayError("PROVIDER_PROTOCOL", f"{label} returned invalid JSON")
    return value


# WebSocket helpers ----------------------------------------------------------

def ws_connect(url: str, headers: dict):
    """Raw connection; adapters use ``upstream`` for labelled errors."""
    return connect(url, additional_headers=headers, open_timeout=15, close_timeout=3,
                   max_size=2 * 1024 * 1024, max_queue=4, compression=None, proxy=None)


def closed(label: str, exc: ConnectionClosed) -> GatewayError:
    diagnostics = {"provider": label}
    if exc.rcvd is not None:
        diagnostics["close_code"] = exc.rcvd.code
    return GatewayError("UPSTREAM_CLOSED", f"{label} closed the connection", diagnostics=diagnostics)


class Upstream:
    """An open provider WebSocket whose failures name the stage."""

    def __init__(self, ws, label: str):
        self.ws, self.label = ws, label

    async def send(self, data):
        try:
            await self.ws.send(data)
        except ConnectionClosed as exc:
            raise closed(self.label, exc) from exc

    async def recv(self, seconds: float):
        # asyncio.timeout, not wait_for: on Python 3.11 wait_for can swallow a
        # cancellation that races with completion and hang a TaskGroup.
        try:
            async with asyncio.timeout(seconds):
                return await self.ws.recv()
        except ConnectionClosed as exc:
            raise closed(self.label, exc) from exc
        except TimeoutError as exc:
            raise GatewayError("UPSTREAM_TIMEOUT", f"{self.label} timed out", 504,
                               diagnostics={"provider": self.label}) from exc


@asynccontextmanager
async def upstream(url: str, headers: dict, label: str):
    """Connect to a provider WebSocket, mapping handshake failures to errors
    such as ``TTS returned HTTP 404`` instead of a generic upstream failure."""
    context = ws_connect(url, headers)
    try:
        connection = await context.__aenter__()
    except InvalidStatus as exc:
        status = exc.response.status_code
        raise GatewayError("UPSTREAM_HTTP", f"{label} returned HTTP {status}",
                           diagnostics={"provider": label, "status": status}) from exc
    except (OSError, InvalidHandshake, InvalidURI, TimeoutError) as exc:
        raise GatewayError("UPSTREAM_FAILED", f"{label} is unavailable",
                           diagnostics={"provider": label}) from exc
    try:
        yield Upstream(connection, label)
    except BaseException as exc:
        if not await context.__aexit__(type(exc), exc, exc.__traceback__):
            raise
    else:
        await context.__aexit__(None, None, None)


async def recv_json(ws: Upstream, label: str, seconds: float) -> dict:
    return decode_json(await ws.recv(seconds), label)
