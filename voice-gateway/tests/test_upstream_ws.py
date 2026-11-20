"""Provider WebSocket failures against a real local server: each names its
stage, so devices and logs see e.g. "TTS returned HTTP 404"."""

import asyncio
import json
import socket
import threading
from http import HTTPStatus

import pytest
from websockets.asyncio.server import serve

from gateway.errors import GatewayError, public_error
from helpers import collect_text, config, headers, running
from test_providers import build, nothing, pcm_frames
from test_ws import record


def free_port():
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


async def run_server(handler=None, *, status=None):
    def reject(connection, request):
        return connection.respond(status, "not found\n")

    async def default(ws):
        await ws.wait_closed()

    return await serve(handler or default, "127.0.0.1", 0,
                       process_request=reject if status else None)


def url(server, path):
    port = next(iter(server.sockets)).getsockname()[1]
    return f"ws://127.0.0.1:{port}{path}"


def run(coro):
    return asyncio.run(coro)


def test_handshake_status_names_stage():
    async def scenario():
        async with await run_server(status=HTTPStatus.NOT_FOUND) as server:
            tts = build("ws", "tts", endpoint_url=url(server, "/ws/v1/t2a_v2"))
            with pytest.raises(GatewayError) as error:
                await tts.synthesize(collect_text("你好"), nothing)
            return error.value

    error = run(scenario())
    assert (error.code, str(error), error.status) == ("UPSTREAM_HTTP", "TTS returned HTTP 404", 502)
    assert error.diagnostics == {"provider": "TTS", "status": 404}


def test_unreachable_upstream_names_stage():
    stt = build("ws", "stt", endpoint_url=f"ws://127.0.0.1:{free_port()}/ws/v1/audio/transcriptions")
    with pytest.raises(GatewayError) as error:
        run(stt.transcribe(16000, pcm_frames(b"\x00\x00"), nothing))
    assert (error.value.code, str(error.value)) == ("UPSTREAM_FAILED", "STT is unavailable")


def test_upstream_close_and_timeout_name_stage():
    async def close_after_hello(ws):
        await ws.send(json.dumps({"event": "connected_success"}))
        await ws.close(code=1011)

    async def silent(ws):
        await ws.wait_closed()

    async def scenario(handler, seconds):
        async with await run_server(handler) as server:
            tts = build("ws", "tts", endpoint_url=url(server, "/tts"), timeout_seconds=seconds)
            with pytest.raises(BaseException) as caught:
                await tts.synthesize(collect_text("你好"), nothing)
            return public_error(caught.value)

    error = run(scenario(close_after_hello, 5))
    assert (error.code, str(error)) == ("UPSTREAM_CLOSED", "TTS closed the connection")
    assert error.diagnostics["close_code"] == 1011

    error = run(scenario(silent, 1))
    assert (error.code, str(error), error.status) == ("UPSTREAM_TIMEOUT", "TTS timed out", 504)


def test_group_of_labelled_failures_keeps_the_label():
    group = ExceptionGroup("x", [GatewayError("UPSTREAM_FAILED", "TTS is unavailable")])
    assert str(public_error(group)) == "TTS is unavailable"
    group = ExceptionGroup("x", [RuntimeError("boom")])
    assert str(public_error(group)) == "Voice service unavailable"


def test_device_sees_stage_and_status(caplog):
    """End to end over the gateway's WS transport with the real TTS adapter."""
    async def start():
        return await run_server(status=HTTPStatus.NOT_FOUND)

    loop = asyncio.new_event_loop()
    server = loop.run_until_complete(start())
    thread = threading.Thread(target=loop.run_forever, daemon=True)
    thread.start()
    try:
        settings = config("ws")
        settings["providers"]["qwen"]["tts"]["ws"]["endpoint_url"] = url(server, "/api-ws/v1/inference")
        with running(settings) as (app, client):
            pipeline = app.state.pipelines["ws"]
            # running() installs fakes; put the real TTS adapter back.
            stage = app.state.settings.pipelines["ws"]["tts"]
            pipeline.tts = stage.adapter(stage.config, None)
            with client.websocket_connect("/ws/v1/turn", headers=headers()) as ws:
                ws.receive_json()
                ws.send_json({"type": "text", "text": "你好"})
                messages = [ws.receive_json() for _ in range(4)]
        assert messages[-1] == {"type": "error", "code": "UPSTREAM_HTTP", "message": "TTS returned HTTP 404"}
        assert '"status": 404' in caplog.text
    finally:
        loop.call_soon_threadsafe(server.close)
        asyncio.run_coroutine_threadsafe(server.wait_closed(), loop).result(5)
        loop.call_soon_threadsafe(loop.stop)
        thread.join(5)
        loop.close()


async def dashscope_protocol(ws):
    """Minimal Bailian WS implementation: ASR returns one sentence, TTS returns PCM."""
    task = None
    async for raw in ws:
        if isinstance(raw, (bytes, bytearray)):
            continue
        message = json.loads(raw)
        header, payload = message["header"], message["payload"]
        action, task_id = header["action"], header["task_id"]
        if action == "run-task":
            task = payload["task"]
            await ws.send(json.dumps({"header": {"event": "task-started", "task_id": task_id}}))
        elif action == "continue-task" and task == "tts":
            await ws.send(b"\x01\x00" * 100)
            await ws.send(json.dumps({"header": {"event": "result-generated", "task_id": task_id},
                                      "payload": {"output": {"type": "sentence-end"}}}))
        elif action == "finish-task":
            if task == "asr":
                await ws.send(json.dumps({
                    "header": {"event": "result-generated", "task_id": task_id},
                    "payload": {"output": {"sentence": {"sentence_id": 1, "text": "你好",
                                                        "sentence_end": True}}}}))
            await ws.send(json.dumps({"header": {"event": "task-finished", "task_id": task_id}}))


def read_turn(socket):
    """Read one turn, acknowledging audio, and keep the transcript."""
    audio, transcript, controls = 0, None, []
    while True:
        event = socket.receive()
        if event.get("bytes") is not None:
            audio += len(event["bytes"])
            socket.send_json({"type": "ack", "bytes": audio})
            continue
        control = json.loads(event["text"])
        assert control["type"] != "error", control
        controls.append(control["type"])
        if control["type"] == "transcript":
            transcript = control["text"]
        if control["type"] == "done":
            return audio, transcript, controls


def test_qwen_tts_recovers_when_server_closes_before_run_task():
    async def scenario():
        connections = 0
        first_closed = asyncio.Event()

        async def handler(ws):
            nonlocal connections
            connections += 1
            if connections == 1:
                await ws.close(code=1000)
                first_closed.set()
                return
            await dashscope_protocol(ws)

        async def text():
            await first_closed.wait()
            yield "你好"

        audio = []

        async def output(chunk):
            audio.append(chunk)

        async with await run_server(handler) as server:
            tts = build("ws", "tts", route="qwen.tts.ws", endpoint_url=url(server, "/api-ws/v1/inference"))
            await asyncio.wait_for(tts.synthesize(text(), output), 5)
        assert connections == 2 and b"".join(audio)

    run(scenario())


def test_gateway_ws_end_to_end_with_qwen():
    """qwen.stt.ws -> fake LLM -> qwen.tts.ws against a real local WS server."""
    loop = asyncio.new_event_loop()
    server = loop.run_until_complete(run_server(dashscope_protocol))
    thread = threading.Thread(target=loop.run_forever, daemon=True)
    thread.start()
    try:
        settings = config("ws")
        endpoint = url(server, "/api-ws/v1/inference")
        settings["providers"]["qwen"]["stt"]["ws"]["endpoint_url"] = endpoint
        settings["providers"]["qwen"]["tts"]["ws"]["endpoint_url"] = endpoint
        with running(settings) as (app, client):
            stages = app.state.settings.pipelines["ws"]
            pipeline = app.state.pipelines["ws"]
            pipeline.stt = stages["stt"].adapter(stages["stt"].config, None)
            pipeline.tts = stages["tts"].adapter(stages["tts"].config, None)
            with client.websocket_connect("/ws/v1/turn", headers=headers()) as socket:
                socket.receive_json()
                record(socket)
                audio, transcript, controls = read_turn(socket)
    finally:
        loop.call_soon_threadsafe(server.close)
        asyncio.run_coroutine_threadsafe(server.wait_closed(), loop).result(5)
        loop.call_soon_threadsafe(loop.stop)
        thread.join(5)
        loop.close()
    assert transcript == "你好"
    assert audio > 0
    assert controls == ["thinking", "transcript", "audio_start", "audio_end", "done"]
