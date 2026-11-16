"""Validate one selected transport and return an isolated runtime config."""

import copy
from urllib.parse import urlsplit

from .errors import api_key


DEFAULT_PROTOCOLS = {
    "http": {"stt": "openai", "llm": "openai", "tts": "openai"},
    "ws": {"stt": "senseaudio", "llm": "openai", "tts": "senseaudio"},
}
STAGE_PROTOCOLS = {
    "stt": ("openai", "senseaudio", "deepseek"),
    "llm": ("openai",),
    "tts": ("openai", "senseaudio", "deepseek"),
}
TTS_RATES = (8000, 16000, 22050, 24000, 32000, 44100)
STAGES = ("stt", "llm", "tts")


def object_at(config, key):
    value = config.get(key)
    if not isinstance(value, dict):
        raise ValueError(f"{key} must be an object")
    return copy.deepcopy(value)


def integer(config, name, low, high, default):
    value = config.setdefault(name, default)
    if type(value) is not int or not low <= value <= high:
        raise ValueError(f"{name} must be an integer in {low}..{high}")


def reject_env_key(stage: dict, where: str):
    if "api_key_env" in stage:
        raise ValueError(
            f"{where}.api_key_env is no longer supported; set api_key directly"
        )


def reject_env_tree(value, where: str):
    if isinstance(value, dict):
        reject_env_key(value, where)
        for key, child in value.items():
            reject_env_tree(child, f"{where}.{key}")
    elif isinstance(value, list):
        for index, child in enumerate(value):
            reject_env_tree(child, f"{where}[{index}]")


def validate(config: dict) -> dict:
    server = object_at(config, "server")
    mode = server.get("mode")
    if mode == "websocket":
        mode = "ws"
    if mode not in ("http", "ws"):
        raise ValueError("server.mode must be http, ws or websocket")
    server["mode"] = mode
    token = server.get("device_token")
    if not isinstance(token, str) or len(token) < 32 or token == "CHANGE_THIS_TO_A_LONG_RANDOM_VALUE":
        raise ValueError("server.device_token must be a unique value of at least 32 characters")
    if not isinstance(server.setdefault("host", "127.0.0.1"), str) or not server["host"]:
        raise ValueError("server.host must be a nonempty string")
    integer(server, "port", 1, 65535, 8766)
    for name, low, high, default in (
        ("max_record_seconds", 1, 15 if mode == "ws" else 120, 15),
        ("max_concurrent_turns", 1, 16, 2), ("max_turns_per_minute", 1, 1000, 20),
        ("max_sessions", 1, 1024, 64), ("session_idle_seconds", 60, 86400, 3600),
        ("turn_timeout_seconds", 30, 300, 210), ("max_connections", 1, 64, 8),
        ("idle_timeout_seconds", 30, 3600, 300), ("audio_window_bytes", 4096, 65536, 65536),
    ):
        integer(server, name, low, high, default)
    if server["audio_window_bytes"] % 2:
        raise ValueError("audio_window_bytes must be even")
    assistant = object_at(config, "assistant")
    for name, low, high, default in (
        ("history_turns", 0, 20, 6), ("max_reply_chars", 1, 4000, 500),
        ("text_chunk_chars", 4, 80, 24),
    ):
        integer(assistant, name, low, high, default)
    if not isinstance(assistant.get("system_prompt", ""), str):
        raise ValueError("assistant.system_prompt must be a string")

    if "providers" in config or "pipelines" in config:
        stages = pipeline_stages(config, mode)
    else:
        stages = legacy_stages(config, mode)
    return {"server": server, "assistant": assistant, **stages}


def pipeline_stages(config: dict, mode: str) -> dict:
    providers = config.get("providers")
    pipelines = config.get("pipelines")
    if not isinstance(providers, dict):
        raise ValueError("providers must be an object")
    if not isinstance(pipelines, dict):
        raise ValueError("pipelines must be an object")
    reject_env_tree(providers, "providers")
    for vendor_name, vendor in providers.items():
        if not isinstance(vendor, dict):
            raise ValueError(f"providers.{vendor_name} must be an object")

    pipeline = pipelines.get(mode)
    if not isinstance(pipeline, dict):
        raise ValueError(f"pipelines.{mode} must be an object")
    stages = {}
    for name in STAGES:
        route = pipeline.get(name)
        if not isinstance(route, str) or not route:
            raise ValueError(f"pipelines.{mode}.{name} must be a provider route")
        parts = route.split(".")
        if len(parts) not in (2, 3) or any(not part for part in parts):
            raise ValueError(f"pipelines.{mode}.{name} must be vendor.stage[.variant]")
        vendor_name, stage_name = parts[0], parts[1]
        if stage_name != name:
            raise ValueError(f"pipelines.{mode}.{name} points to {stage_name}")
        vendor = providers.get(vendor_name)
        if not isinstance(vendor, dict):
            raise ValueError(f"providers.{vendor_name} must be an object")
        raw_stage = vendor.get(name)
        if not isinstance(raw_stage, dict):
            raise ValueError(f"providers.{vendor_name}.{name} must be an object")
        if len(parts) == 3:
            raw_stage = raw_stage.get(parts[2])
            if not isinstance(raw_stage, dict):
                raise ValueError(f"providers.{vendor_name}.{name}.{parts[2]} must be an object")
        stages[name] = validate_stage(
            mode, name, raw_stage, vendor.get("api_key"), route
        )
    return stages


def legacy_stages(config: dict, mode: str) -> dict:
    providers = object_at(config, mode)
    stages = {}
    for name in STAGES:
        raw_stage = object_at(providers, name)
        stages[name] = validate_stage(mode, name, raw_stage, None, f"{mode}.{name}")
    return stages


def validate_stage(mode: str, name: str, raw_stage: dict, inherited_key, where: str) -> dict:
    if not isinstance(raw_stage, dict):
        raise ValueError(f"{where} must be an object")
    stage = copy.deepcopy(raw_stage)
    reject_env_key(stage, where)
    options = stage.pop("options", {})
    if options is None:
        options = {}
    if not isinstance(options, dict):
        raise ValueError(f"{where}.options must be an object")
    merged = copy.deepcopy(options)
    merged.update(stage)
    stage = merged
    reject_env_key(stage, where)

    protocol = stage.get("protocol", DEFAULT_PROTOCOLS[mode][name])
    if not isinstance(protocol, str) or protocol not in STAGE_PROTOCOLS[name]:
        raise ValueError(f"{where}.protocol is unsupported")
    if name == "tts" and mode == "ws" and protocol == "openai":
        raise ValueError(f"{where}.protocol cannot be openai in ws mode")
    if name == "stt" and mode == "ws" and protocol != "senseaudio":
        raise ValueError(
            f"{where}.protocol does not support WebSocket streaming"
        )
    stage["protocol"] = protocol

    if inherited_key is not None:
        if not isinstance(inherited_key, str):
            raise ValueError(f"{where}.api_key must be a string")
        if not stage.get("api_key"):
            stage["api_key"] = inherited_key
    if "api_key" in stage and not isinstance(stage["api_key"], str):
        raise ValueError(f"{where}.api_key must be a string")

    if name == "llm" or protocol in ("openai", "senseaudio"):
        if not isinstance(stage.get("model"), str) or not stage["model"]:
            raise ValueError(f"{where}.model is required")

    if protocol == "deepseek":
        unsupported = ("model", "language") if name == "stt" else ("model", "speed", "vol", "pitch")
        for key in unsupported:
            if key in stage:
                raise ValueError(f"{where}.{key} is not supported by deepseek {name}")
        if name == "tts" and mode == "http" and "sample_rate" in stage:
            raise ValueError(f"{where}.sample_rate is only valid for deepseek TTS in ws mode")
        if "filter_markdown" in stage and not isinstance(stage["filter_markdown"], bool):
            raise ValueError(f"{where}.filter_markdown must be a boolean")

    field = "base_url" if name == "llm" else "endpoint_url"
    url = urlsplit(str(stage.get(field, "")))
    if name == "llm":
        schemes = ("http", "https")
    elif mode == "http":
        schemes = ("http", "https")
    elif name == "stt" and protocol in ("openai", "deepseek"):
        schemes = ("http", "https")
    else:
        schemes = ("ws", "wss")
    if url.scheme not in schemes or not url.hostname or url.username or url.password or url.query or url.fragment:
        raise ValueError(f"{where}.{field} is invalid")
    if name == "llm" and url.path.rstrip("/").endswith("/chat/completions"):
        raise ValueError("llm.base_url must not include /chat/completions")
    if name != "llm" and url.path in ("", "/"):
        raise ValueError(f"{where}.{field} requires a complete path")
    if "allow_insecure_http" in stage and not isinstance(stage["allow_insecure_http"], bool):
        raise ValueError(f"{where}.allow_insecure_http must be a boolean")
    if url.scheme in ("http", "ws") and url.hostname not in ("localhost", "127.0.0.1", "::1") and api_key(stage) and not stage.get("allow_insecure_http", False):
        raise ValueError(f"{where} cannot send an API key over plaintext")

    timeout = stage.setdefault("timeout_seconds", 60)
    if type(timeout) not in (int, float) or not 1 <= timeout <= 120:
        raise ValueError(f"{where}.timeout_seconds must be in 1..120")

    if name == "stt":
        if "language" in stage and not isinstance(stage["language"], str):
            raise ValueError(f"{where}.language must be a string")

    if name == "tts":
        if protocol in ("senseaudio", "deepseek"):
            if not isinstance(stage.get("voice_id"), str) or not stage["voice_id"]:
                raise ValueError(f"{where}.voice_id is required")
        if mode == "ws":
            stage.setdefault("sample_rate", 24000 if protocol == "deepseek" else 32000)
            if stage["sample_rate"] not in TTS_RATES:
                raise ValueError(f"{where}.sample_rate is unsupported")
            if protocol == "deepseek" and stage["sample_rate"] != 24000:
                raise ValueError("deepseek TTS sample_rate must be 24000")
        if protocol == "deepseek":
            stage.setdefault("format", "pcm" if mode == "ws" else "wav")
            if stage["format"] not in ("pcm", "wav"):
                raise ValueError(f"{where}.format must be pcm or wav")
            if mode == "ws" and stage["format"] != "pcm":
                raise ValueError("deepseek TTS in ws mode requires format pcm")

    return stage
