import pytest

from gateway.app import create_app
from gateway.config import validate
from gateway.providers import dashscope, deepseek, senseaudio
from helpers import config


@pytest.mark.parametrize("field,value", [
    ("mode", "all"), ("port", 0), ("port", "8766"), ("max_concurrent_turns", 0),
    ("device_token", "short"), ("device_token", "CHANGE_THIS_TO_A_LONG_RANDOM_VALUE"),
    ("audio_window_bytes", 4097), ("unknown_field", 1),
])
def test_invalid_server_config(field, value):
    settings = config()
    settings["server"][field] = value
    with pytest.raises(ValueError):
        create_app(settings)


@pytest.mark.parametrize("mode,transports", [
    ("http", ("http",)), ("ws", ("ws",)), ("websocket", ("ws",)), ("both", ("http", "ws")),
])
def test_mode_selects_transports(mode, transports):
    settings = validate(config(mode))
    assert settings.transports == transports and tuple(settings.pipelines) == transports


def test_example_routes_resolve_to_adapters():
    pipelines = validate(config("both")).pipelines
    http, ws = pipelines["http"], pipelines["ws"]
    assert (http["stt"].adapter, http["tts"].adapter) == (deepseek.ASR, deepseek.HttpTTS)
    assert (ws["stt"].adapter, ws["tts"].adapter) == (dashscope.StreamingASR, dashscope.StreamingTTS)


def test_only_selected_pipeline_is_validated():
    settings = config("http")
    settings["pipelines"]["http"]["stt"] = "missing.stt"
    with pytest.raises(ValueError, match="providers.missing"):
        validate(settings)

    settings = config("ws")
    settings["pipelines"]["http"]["stt"] = "missing.stt"
    validate(settings)
    del settings["pipelines"]["http"]
    validate(settings)
    settings["pipelines"]["ws"]["stt"] = "senseaudio.tts.ws"
    with pytest.raises(ValueError, match="points to tts"):
        validate(settings)

    settings = config("both")
    settings["pipelines"]["http"]["stt"] = "missing.stt"
    with pytest.raises(ValueError, match="providers.missing"):
        validate(settings)


def test_api_key_is_inherited_and_env_field_is_rejected():
    settings = config()
    settings["providers"]["deepseek"]["api_key"] = "sk-direct"
    stages = validate(settings).pipelines["http"]
    assert stages["llm"].config.api_key == stages["stt"].config.api_key == "sk-direct"

    settings = config()
    settings["providers"]["deepseek"]["tts"]["http"]["api_key"] = "sk-stage"
    settings["providers"]["deepseek"]["api_key"] = "sk-vendor"
    assert validate(settings).pipelines["http"]["tts"].config.api_key == "sk-stage"

    for path in (("deepseek",), ("deepseek", "llm", "options"), ("deepseek", "stt")):
        settings = config()
        target = settings["providers"]
        for key in path:
            target = target[key]
        target["api_key_env"] = "DEEPSEEK_API_KEY"
        with pytest.raises(ValueError, match="api_key_env"):
            validate(settings)


@pytest.mark.parametrize("path,key,value", [
    (("deepseek", "tts", "http", "options"), "speed", 1.2),
    (("deepseek", "stt", "http"), "model", "unsupported"),
    (("deepseek", "stt", "http"), "language", "zh"),
    (("deepseek", "tts", "http", "options"), "sample_rate", 16000),
    (("deepseek", "tts", "http", "options"), "format", "wav"),
])
def test_unsupported_provider_options_are_rejected(path, key, value):
    settings = config("http")
    target = settings["providers"]
    for part in path:
        target = target[part]
    target[key] = value
    with pytest.raises(ValueError, match=key):
        validate(settings)


@pytest.mark.parametrize("key,value", [("speed", 3.0), ("vol", 0), ("pitch", 13), ("sample_rate", 48000), ("model", "")])
def test_senseaudio_tts_ranges(key, value):
    settings = config("ws")
    settings["pipelines"]["ws"]["tts"] = "senseaudio.tts.ws"
    settings["providers"]["senseaudio"]["tts"]["ws"]["options"][key] = value
    with pytest.raises(ValueError, match=key):
        validate(settings)


def test_ws_mode_requires_streaming_asr():
    settings = config("ws")
    settings["pipelines"]["ws"]["stt"] = "deepseek.stt.http"
    with pytest.raises(ValueError, match="WebSocket streaming"):
        validate(settings)
    settings["pipelines"]["ws"]["stt"] = "senseaudio.stt.http"
    with pytest.raises(ValueError, match="WebSocket streaming"):
        validate(settings)


def test_any_tts_works_in_ws_mode():
    settings = config("ws")
    settings["pipelines"]["ws"]["tts"] = "deepseek.tts.ws"
    assert validate(settings).pipelines["ws"]["tts"].adapter is deepseek.StreamingTTS


@pytest.mark.parametrize("url,message", [
    ("http://api.deepseek.com", "plaintext"),
    ("https://api.deepseek.com/chat/completions", "chat/completions"),
    ("https://user:pw@api.deepseek.com", "invalid"),
    ("ftp://api.deepseek.com", "scheme"),
])
def test_llm_url_checks(url, message):
    settings = config()
    settings["providers"]["deepseek"]["api_key"] = "sk-test"
    settings["providers"]["deepseek"]["llm"]["base_url"] = url
    with pytest.raises(ValueError, match=message):
        validate(settings)


def test_plaintext_allowed_locally_or_explicitly():
    settings = config()
    settings["providers"]["deepseek"]["api_key"] = "sk-test"
    settings["providers"]["deepseek"]["llm"]["base_url"] = "http://127.0.0.1:8000/v1"
    validate(settings)
    settings["providers"]["deepseek"]["llm"]["base_url"] = "http://llm.internal/v1"
    settings["providers"]["deepseek"]["llm"]["allow_insecure_http"] = True
    validate(settings)


def test_legacy_and_unknown_keys_are_rejected():
    settings = config()
    settings["http"] = {}
    with pytest.raises(ValueError, match="no longer supported"):
        validate(settings)
    settings = config()
    settings["providers"]["deepseek"]["extra"] = {}
    with pytest.raises(ValueError, match="extra"):
        validate(settings)
    settings = config()
    settings["providers"]["deepseek"]["llm"]["protocol"] = "anthropic"
    with pytest.raises(ValueError, match="protocol"):
        validate(settings)
