"""Adapter registry: (stage, protocol, URL scheme) -> provider class."""

from urllib.parse import urlsplit

from . import dashscope, deepseek, openai, senseaudio
from .base import LLM, STT, TTS, Provider

ADAPTERS: tuple[type[Provider], ...] = (
    openai.Chat,
    senseaudio.StreamingASR, senseaudio.FileASR, senseaudio.StreamingTTS, senseaudio.HttpTTS,
    deepseek.ASR, deepseek.StreamingTTS, deepseek.HttpTTS,
    dashscope.StreamingASR, dashscope.FileASR, dashscope.StreamingTTS, dashscope.HttpTTS,
)


def adapter(stage: str, protocol: str, url: str) -> type[Provider] | None:
    scheme = urlsplit(url).scheme
    for cls in ADAPTERS:
        if cls.STAGE == stage and cls.PROTOCOL == protocol and scheme in cls.SCHEMES:
            return cls
    return None


def protocols(stage: str) -> list[str]:
    return sorted({cls.PROTOCOL for cls in ADAPTERS if cls.STAGE == stage})


__all__ = ["ADAPTERS", "LLM", "STT", "TTS", "Provider", "adapter", "protocols"]
