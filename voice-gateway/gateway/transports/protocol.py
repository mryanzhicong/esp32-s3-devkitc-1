"""Protocol v2 messages for the WebSocket transport.

v1 messages are unchanged. This module owns the v2 additions: the ``hello``
negotiation, turn ids, the optional device context, ``command_result`` and
``speech_end`` values. Malformed messages become ``GatewayError("PROTOCOL")``
so the WebSocket transport closes the connection, except for uplink turn ids:
those are filtered by the transport and never raise (a stale id is dropped).
"""
from __future__ import annotations

import json
import logging
import re
from dataclasses import dataclass
from datetime import datetime

from pydantic import BaseModel, ConfigDict, Field, ValidationError

from ..errors import GatewayError

logger = logging.getLogger("uvicorn.error")

# Capabilities this gateway can enable. The device's declared order is kept in
# hello_ack.enabled. auto_end distinguishes a working endpoint detector from
# older gateways that advertise only the speech_end message channel.
CAPABILITIES = ("turn_id", "keep_alive_on_error", "context", "commands", "speech_end", "auto_end")
CODECS = ("pcm_s16le",)
CODEC = "pcm_s16le"
AUDIO = {"downlink": CODEC, "uplink": CODEC}
CONTEXT_LIMIT = 1024
COMMAND_RESULT_LIMIT = 4096
END_MODES = ("manual", "auto")
TRIGGERS = ("button", "wake")
TIME_SOURCES = ("ntp", "rtc", "none")
SPEECH_END_REASONS = ("vad", "no_speech", "max_duration")

TURN_ID = re.compile(r"[A-Za-z0-9_-]{1,32}")
COMMAND_ID = re.compile(r"[A-Za-z0-9_-]{1,64}")
COMMAND_NAME = re.compile(r"[A-Za-z0-9_.-]{1,64}")
TIMEZONE = re.compile(r"[A-Za-z][A-Za-z0-9_+\-/]{0,63}")

MISSING = object()


class Model(BaseModel):
    model_config = ConfigDict(extra="ignore", strict=True)


class AudioCapabilities(Model):
    downlink: list[str]
    uplink: list[str]


class Hello(Model):
    protocol: int
    firmware: str = ""
    capabilities: list[str] = Field(default_factory=list)
    commands: list[str] = Field(default_factory=list)
    # v1 has no codec negotiation; when the field is omitted assume the only
    # codec this gateway implements.
    audio: AudioCapabilities = Field(
        default_factory=lambda: AudioCapabilities(downlink=[CODEC], uplink=[CODEC]))


class CommandResult(Model):
    type: str
    turn_id: str | None = None
    id: str
    ok: bool
    data: dict | None = None
    error: str | None = None


@dataclass(frozen=True)
class Negotiated:
    firmware: str
    enabled: list[str]
    commands: list[str]
    audio: dict[str, str]


def invalid(exc: ValidationError) -> str:
    """First validation problem without echoing any device payload."""
    problem = exc.errors()[0]
    field = ".".join(str(part) for part in problem["loc"])
    return f"{field}: {problem['msg']}" if field else problem["msg"]


def parse_hello(command: dict) -> Negotiated:
    try:
        hello = Hello.model_validate(command)
    except ValidationError as exc:
        raise GatewayError("PROTOCOL", f"Invalid hello: {invalid(exc)}") from None
    if hello.protocol != 2:
        raise GatewayError("PROTOCOL", "hello.protocol must be 2")
    enabled: list[str] = []
    for capability in hello.capabilities:
        if capability in CAPABILITIES and capability not in enabled:
            enabled.append(capability)
    commands = []
    for name in hello.commands:
        if COMMAND_NAME.fullmatch(name):
            commands.append(name)
        else:
            logger.debug("Dropped invalid command name from hello")
    if not any(codec in hello.audio.downlink for codec in CODECS) \
            or not any(codec in hello.audio.uplink for codec in CODECS):
        raise GatewayError("PROTOCOL", f"hello.audio must declare {CODEC} downlink and uplink")
    return Negotiated(hello.firmware, enabled, commands, dict(AUDIO))


def parse_turn_id(command: dict) -> str:
    value = command.get("turn_id")
    if not isinstance(value, str) or not TURN_ID.fullmatch(value):
        raise GatewayError("PROTOCOL", "turn_id must be 1-32 characters: [A-Za-z0-9_-]")
    return value


def parse_trigger(command: dict) -> str | None:
    if "trigger" not in command:
        return None
    value = command["trigger"]
    if value not in TRIGGERS:
        raise GatewayError("PROTOCOL", "trigger must be button or wake")
    return value


def parse_end_mode(command: dict) -> str:
    value = command.get("end_mode", "manual")
    if value not in END_MODES:
        raise GatewayError("PROTOCOL", "end_mode must be manual or auto")
    return value


def _string(value, *, limit: int, pattern=None):
    if not isinstance(value, str) or not 1 <= len(value) <= limit:
        return MISSING
    if pattern is not None and not pattern.fullmatch(value):
        return MISSING
    return value


def _time(value):
    if not isinstance(value, str) or len(value) > 40:
        return MISSING
    try:
        datetime.fromisoformat(value)
    except ValueError:
        return MISSING
    return value


def _timezone(value):
    return _string(value, limit=64, pattern=TIMEZONE)


def _time_source(value):
    return value if value in TIME_SOURCES else MISSING


def _number(value, minimum: float, maximum: float):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return MISSING
    if not minimum <= value <= maximum:
        return MISSING
    return value


def _indoor(value):
    if not isinstance(value, dict):
        return MISSING
    fields = {"temperature_c": (-40, 125), "humidity_pct": (0, 100)}
    cleaned = {}
    for name, (minimum, maximum) in fields.items():
        if name not in value:
            continue
        result = _number(value[name], minimum, maximum)
        if result is MISSING:
            logger.debug("Dropped invalid context field indoor.%s", name)
        else:
            cleaned[name] = result
    for name in value:
        if name not in fields:
            logger.debug("Dropped unknown context field indoor.%s", name)
    return cleaned or MISSING


def _volume(value):
    if isinstance(value, bool) or not isinstance(value, int) or not 0 <= value <= 100:
        return MISSING
    return value


def _light(value):
    if not isinstance(value, dict) or not isinstance(value.get("on"), bool):
        return MISSING
    for name in value:
        if name != "on":
            logger.debug("Dropped unknown context field light.%s", name)
    return {"on": value["on"]}


CONTEXT_FIELDS = {
    "time": _time,
    "timezone": _timezone,
    "time_source": _time_source,
    "indoor": _indoor,
    "volume": _volume,
    "light": _light,
}


def parse_context(value) -> dict:
    """Validate a device context, dropping invalid fields instead of failing.

    Only field names are logged, never the values (the context is private).
    """
    if value is None:
        return {}
    try:
        size = len(json.dumps(value, ensure_ascii=False, separators=(",", ":")).encode("utf-8"))
    except (TypeError, ValueError):
        raise GatewayError("PROTOCOL", "context must be a JSON object") from None
    if size > CONTEXT_LIMIT:
        raise GatewayError("PROTOCOL", "context exceeds 1 KiB")
    if not isinstance(value, dict):
        logger.debug("Dropped context: not an object")
        return {}
    cleaned = {}
    for name in value:
        if name not in CONTEXT_FIELDS:
            logger.debug("Dropped unknown context field %s", name)
            continue
        result = CONTEXT_FIELDS[name](value[name])
        if result is MISSING:
            logger.debug("Dropped invalid context field %s", name)
        else:
            cleaned[name] = result
    return cleaned


def parse_command_result(command: dict) -> CommandResult:
    try:
        size = len(json.dumps(command, ensure_ascii=False, separators=(",", ":")).encode("utf-8"))
    except (TypeError, ValueError):
        raise GatewayError("PROTOCOL", "command_result must be a JSON object") from None
    if size > COMMAND_RESULT_LIMIT:
        raise GatewayError("PROTOCOL", "command_result is too large")
    try:
        result = CommandResult.model_validate(command)
    except ValidationError as exc:
        raise GatewayError("PROTOCOL", f"Invalid command_result: {invalid(exc)}") from None
    if result.type != "command_result":
        raise GatewayError("PROTOCOL", "Invalid command_result: type")
    if not COMMAND_ID.fullmatch(result.id):
        raise GatewayError("PROTOCOL", "Invalid command_result: id")
    return result
