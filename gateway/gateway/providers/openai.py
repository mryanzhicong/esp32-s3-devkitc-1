"""OpenAI-compatible Chat Completions with SSE streaming."""
from __future__ import annotations

import json
from collections.abc import AsyncIterator
from typing import ClassVar

from pydantic import Field

from ..errors import GatewayError
from . import base

MAX_EVENT = 65536


class ChatConfig(base.StageConfig):
    URL_FIELD: ClassVar[str] = "base_url"
    base_url: str
    model: str = Field(min_length=1)


async def sse_events(response) -> AsyncIterator[str]:
    data: list[str] = []
    async for line in response.aiter_lines():
        if not line:
            if data:
                yield "\n".join(data)
                data.clear()
        elif line.startswith("data:"):
            data.append(line[5:].lstrip())
            if sum(map(len, data)) > MAX_EVENT:
                raise GatewayError("PROVIDER_PROTOCOL", "LLM event is too large")
    if data:
        yield "\n".join(data)


def delta_of(event: str) -> tuple[str, bool]:
    """Return (text delta, finished) for one SSE data payload."""
    try:
        value = json.loads(event)
        if not isinstance(value, dict):
            raise ValueError("event must be an object")
        if "error" in value:
            raise GatewayError("LLM_STREAM", "LLM stream failed")
        choices = value.get("choices") or []
        if not choices:
            return "", False
        choice = choices[0]
        delta = (choice.get("delta") or {}).get("content") or ""
        if not isinstance(delta, str):
            raise ValueError("content must be text")
        return delta, bool(choice.get("finish_reason"))
    except (ValueError, TypeError, AttributeError, IndexError) as exc:
        raise GatewayError("PROVIDER_PROTOCOL", "LLM returned invalid delta") from exc


class Chat(base.LLM):
    PROTOCOL = "openai"
    SCHEMES = ("http", "https")
    Config = ChatConfig

    @classmethod
    def check_url(cls, config):
        if config.base_url.rstrip("/").endswith("/chat/completions"):
            return "must not include /chat/completions"
        return super().check_url(config)

    async def stream(self, messages: list[dict]) -> AsyncIterator[str]:
        body = {"model": self.config.model, "messages": messages, "stream": True}
        url = self.config.base_url.rstrip("/") + "/chat/completions"
        finished = False
        async with base.post_stream(self.client, self.config, "LLM", url=url, json=body) as response:
            if not response.headers.get("content-type", "").startswith("text/event-stream"):
                raise GatewayError("PROVIDER_PROTOCOL", "LLM did not return SSE")
            async for event in sse_events(response):
                if event == "[DONE]":
                    finished = True
                    break
                delta, done = delta_of(event)
                finished = finished or done
                if delta:
                    yield delta
        if not finished:
            raise GatewayError("LLM_STREAM", "LLM stream ended without a complete reply")
