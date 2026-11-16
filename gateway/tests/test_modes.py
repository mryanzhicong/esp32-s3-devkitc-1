
import pytest

from helpers import config, headers, running
from test_ws import consume


def routes(app):
    return {route.path for route in app.routes}


@pytest.mark.parametrize("mode,present,absent,health", [
    ("http", {"/v1/turn", "/v1/text-turn"}, {"/ws/v1/turn"}, {"status": "ready"}),
    ("ws", {"/ws/v1/turn"}, {"/v1/turn", "/v1/text-turn"},
     {"status": "ready", "transport": "websocket", "protocol": 1}),
    ("both", {"/v1/turn", "/v1/text-turn", "/ws/v1/turn"}, set(),
     {"status": "ready", "transports": ["http", "websocket"], "protocol": 1}),
])
def test_mode_registers_routes_and_health(mode, present, absent, health):
    with running(config(mode)) as (app, client):
        assert present <= routes(app) and not absent & routes(app)
        assert client.get("/health").json() == health


def test_both_mode_uses_separate_pipelines_and_shared_history():
    with running(config("both")) as (app, client):
        http, ws = app.state.pipelines["http"], app.state.pipelines["ws"]
        assert http is not ws
        assert client.post("/v1/text-turn", headers=headers(), json={"text": "第一句"}).status_code == 200
        with client.websocket_connect("/ws/v1/turn", headers=headers()) as socket:
            socket.receive_json()
            socket.send_json({"type": "text", "text": "第二句"})
            consume(socket)
        history = app.state.runtime.sessions["test"].history
        assert [item["content"] for item in history if item["role"] == "user"] == ["第一句", "第二句"]


def test_ws_recording_is_capped_at_15_seconds_even_if_http_allows_more():
    settings = config("both")
    settings["server"]["max_record_seconds"] = 60
    with running(settings) as (_, client):
        with client.websocket_connect("/ws/v1/turn", headers=headers()) as socket:
            socket.receive_json()
            socket.send_json({"type": "start", "sample_rate": 16000, "channels": 1})
            socket.receive_json()
            frame = b"\x00\x00" * 1600
            for _ in range(15 * 10):
                socket.send_bytes(frame)
            socket.send_bytes(frame)
            message = socket.receive_json()
            assert message == {"type": "error", "code": "RECORDING_LIMIT", "message": "Recording is too long"}
