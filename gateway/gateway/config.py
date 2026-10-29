"""Validate one selected transport and return an isolated runtime config."""

import copy
from urllib.parse import urlsplit

from .errors import api_key


def object_at(config, key):
    value = config.get(key)
    if not isinstance(value, dict):
        raise ValueError(f"{key} must be an object")
    return copy.deepcopy(value)


def integer(config, name, low, high, default):
    value = config.setdefault(name, default)
    if type(value) is not int or not low <= value <= high:
        raise ValueError(f"{name} must be an integer in {low}..{high}")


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
    providers = object_at(config, mode)
    for name in ("stt", "llm", "tts"):
        stage = object_at(providers, name)
        providers[name] = stage
        if not isinstance(stage.get("model"), str) or not stage["model"]:
            raise ValueError(f"{mode}.{name}.model is required")
        field = "base_url" if name == "llm" else "endpoint_url"
        url = urlsplit(str(stage.get(field, "")))
        schemes = ("ws", "wss") if mode == "ws" and name != "llm" else ("http", "https")
        if url.scheme not in schemes or not url.hostname or url.username or url.password or url.query or url.fragment:
            raise ValueError(f"{mode}.{name}.{field} is invalid")
        if name == "llm" and url.path.rstrip("/").endswith("/chat/completions"):
            raise ValueError("llm.base_url must not include /chat/completions")
        if name != "llm" and url.path in ("", "/"):
            raise ValueError(f"{name}.endpoint_url requires a complete path")
        for key in ("api_key", "api_key_env"):
            if not isinstance(stage.get(key, ""), str):
                raise ValueError(f"{name}.{key} must be a string")
        if url.scheme in ("http", "ws") and url.hostname not in ("localhost", "127.0.0.1", "::1") and api_key(stage) and not stage.get("allow_insecure_http", False):
            raise ValueError(f"{name} cannot send an API key over plaintext")
        timeout = stage.setdefault("timeout_seconds", 60)
        if type(timeout) not in (int, float) or not 1 <= timeout <= 120:
            raise ValueError(f"{name}.timeout_seconds must be in 1..120")
    tts = providers["tts"]
    if mode == "ws" or tts.get("protocol", "openai") == "senseaudio":
        if not isinstance(tts.get("voice_id"), str) or not tts["voice_id"]:
            raise ValueError("tts.voice_id is required")
    if mode == "ws":
        if tts.get("sample_rate") not in (8000, 16000, 22050, 24000, 32000, 44100):
            raise ValueError("tts.sample_rate is unsupported")
    elif tts.get("protocol", "openai") not in ("openai", "senseaudio"):
        raise ValueError("tts.protocol must be openai or senseaudio")
    return {"server": server, "assistant": assistant, **{name: providers[name] for name in ("stt", "llm", "tts")}}
