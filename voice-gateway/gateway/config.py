"""Validate config.json into settings for the enabled transports.

``server.mode`` enables HTTP, WebSocket or both. Each enabled transport has its
own pipeline of providers; admission, rate limits and history are shared.
"""
from __future__ import annotations

from dataclasses import dataclass
from typing import Literal

from pydantic import BaseModel, ConfigDict, Field, ValidationError, field_validator, model_validator

from .providers import adapter, protocols
from .providers.base import Provider, StageConfig

STAGES = ("stt", "llm", "tts")
TRANSPORTS = {"http": ("http",), "ws": ("ws",), "both": ("http", "ws")}
WS_MAX_RECORD_SECONDS = 15
PLACEHOLDER_TOKEN = "CHANGE_THIS_TO_A_LONG_RANDOM_VALUE"


class Strict(BaseModel):
    model_config = ConfigDict(extra="forbid", strict=True)


class ServerConfig(Strict):
    mode: Literal["http", "ws", "both"]
    device_token: str
    host: str = Field("127.0.0.1", min_length=1)
    port: int = Field(8766, ge=1, le=65535)
    max_record_seconds: int = Field(15, ge=1, le=120)
    max_concurrent_turns: int = Field(2, ge=1, le=16)
    max_turns_per_minute: int = Field(20, ge=1, le=1000)
    max_sessions: int = Field(64, ge=1, le=1024)
    session_idle_seconds: int = Field(3600, ge=60, le=86400)
    turn_timeout_seconds: int = Field(210, ge=30, le=300)
    max_connections: int = Field(8, ge=1, le=64)
    idle_timeout_seconds: int = Field(300, ge=30, le=3600)
    audio_window_bytes: int = Field(65536, ge=4096, le=65536)

    @field_validator("mode", mode="before")
    @classmethod
    def alias_websocket(cls, value):
        return "ws" if value == "websocket" else value

    @field_validator("device_token")
    @classmethod
    def long_token(cls, value):
        if len(value) < 32 or value == PLACEHOLDER_TOKEN:
            raise ValueError("must be a unique value of at least 32 characters")
        return value

    @model_validator(mode="after")
    def limits(self):
        if self.audio_window_bytes % 2:
            raise ValueError("audio_window_bytes must be even")
        return self

    @property
    def transports(self) -> tuple[str, ...]:
        return TRANSPORTS[self.mode]


class AutoEndConfig(Strict):
    grace_ms: int = Field(300, ge=0, le=5000)
    no_speech_ms: int = Field(5000, ge=500, le=30000)
    silence_ms: int = Field(800, ge=200, le=6000)


class AssistantConfig(Strict):
    auto_end: AutoEndConfig = Field(default_factory=AutoEndConfig)
    system_prompt: str = ""
    history_turns: int = Field(6, ge=0, le=20)
    max_reply_chars: int = Field(500, ge=1, le=4000)
    text_chunk_chars: int = Field(24, ge=4, le=80)


@dataclass(frozen=True)
class Stage:
    adapter: type[Provider]
    config: StageConfig
    route: str


@dataclass(frozen=True)
class Settings:
    server: dict
    assistant: dict
    pipelines: dict[str, dict[str, Stage]]  # enabled transport -> stage name -> Stage

    @property
    def transports(self) -> tuple[str, ...]:
        return tuple(self.pipelines)

    @property
    def secrets(self) -> tuple[str, ...]:
        keys = (stage.config.api_key for stages in self.pipelines.values() for stage in stages.values())
        return (self.server["device_token"], *keys)


def model(cls, value, where: str):
    if not isinstance(value, dict):
        raise ValueError(f"{where} must be an object")
    try:
        return cls.model_validate(value)
    except ValidationError as exc:
        error = exc.errors()[0]
        field = ".".join(str(part) for part in error["loc"])
        raise ValueError(f"{where}{'.' + field if field else ''}: {error['msg']}") from None


def reject_env_keys(value, where: str):
    if isinstance(value, dict):
        if "api_key_env" in value:
            raise ValueError(f"{where}.api_key_env is no longer supported; set api_key directly")
        for key, child in value.items():
            reject_env_keys(child, f"{where}.{key}")
    elif isinstance(value, list):
        for index, child in enumerate(value):
            reject_env_keys(child, f"{where}[{index}]")


def validate(config: dict) -> Settings:
    if not isinstance(config, dict):
        raise ValueError("config must be an object")
    if "http" in config or "ws" in config:
        raise ValueError("per-mode provider groups are no longer supported; use providers and pipelines")
    unknown = set(config) - {"server", "assistant", "providers", "pipelines"}
    if unknown:
        raise ValueError(f"unknown top-level keys: {', '.join(sorted(unknown))}")
    server = model(ServerConfig, config.get("server"), "server")
    assistant = model(AssistantConfig, config.get("assistant", {}), "assistant")
    providers, pipelines = config.get("providers"), config.get("pipelines")
    if not isinstance(providers, dict):
        raise ValueError("providers must be an object")
    if not isinstance(pipelines, dict):
        raise ValueError("pipelines must be an object")
    reject_env_keys(providers, "providers")
    resolved = {}
    for transport in server.transports:  # pipelines of disabled transports are not checked
        pipeline = pipelines.get(transport)
        if not isinstance(pipeline, dict):
            raise ValueError(f"pipelines.{transport} must be an object")
        resolved[transport] = {name: stage(transport, name, pipeline.get(name), providers) for name in STAGES}
    return Settings(server.model_dump(), assistant.model_dump(), resolved)


def stage(transport: str, name: str, route, providers: dict) -> Stage:
    where = f"pipelines.{transport}.{name}"
    parts = route.split(".") if isinstance(route, str) else []
    if len(parts) not in (2, 3) or not all(parts):
        raise ValueError(f"{where} must be vendor.stage[.variant]")
    if parts[1] != name:
        raise ValueError(f"{where} points to {parts[1]}")
    vendor_name = parts[0]
    vendor = providers.get(vendor_name)
    if not isinstance(vendor, dict):
        raise ValueError(f"providers.{vendor_name} must be an object")
    unknown = set(vendor) - {"api_key", *STAGES}
    if unknown:
        raise ValueError(f"providers.{vendor_name} has unknown keys: {', '.join(sorted(unknown))}")
    raw, where = vendor.get(name), f"providers.{vendor_name}.{name}"
    if len(parts) == 3:
        raw = raw.get(parts[2]) if isinstance(raw, dict) else None
        where += f".{parts[2]}"
    if not isinstance(raw, dict):
        raise ValueError(f"{where} must be an object")

    options = raw.get("options") or {}
    if not isinstance(options, dict):
        raise ValueError(f"{where}.options must be an object")
    merged = {**options, **{key: value for key, value in raw.items() if key != "options"}}
    if not merged.get("api_key") and vendor.get("api_key"):
        merged["api_key"] = vendor["api_key"]

    protocol = merged.get("protocol")
    if protocol not in protocols(name):
        raise ValueError(f"{where}.protocol must be one of: {', '.join(protocols(name))}")
    url_field = "base_url" if name == "llm" else "endpoint_url"
    cls = adapter(name, protocol, str(merged.get(url_field, "")))
    if cls is None:
        raise ValueError(f"{where}.{url_field} scheme is not supported by {protocol} {name}")
    if name == "stt" and transport == "ws" and not cls.STREAMING:
        raise ValueError(f"{where} does not support WebSocket streaming; use it in pipelines.http")
    stage_config = model(cls.Config, merged, where)
    if problem := cls.check_url(stage_config):
        raise ValueError(f"{where}.{url_field} {problem}")
    return Stage(cls, stage_config, route)
