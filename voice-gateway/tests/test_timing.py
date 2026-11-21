import asyncio
import logging

import pytest

from gateway import timing
from helpers import FakeLLM, FakeSTT, config, headers, running, wav_input
from test_ws import consume, record


def timing_rows(caplog):
    return [dict(field.split("=", 1) for field in message.split()[3:])
            for message in caplog.messages if message.startswith("Voice turn timing: ")]


def assert_order(row, *names):
    values = [int(row[name]) for name in names]
    assert values == sorted(values)


def test_timeline_first_mark_order_and_input_offset(monkeypatch):
    monkeypatch.setattr(timing, "monotonic", iter([10, 10.25, 11, 11.5]).__next__)
    timing.mark("ignored")
    timeline = timing.Timeline("ws", {"stt": "a", "llm": "b", "tts": "c"}, voice=True)
    timeline.mark("record_end")
    timeline.mark("record_end")
    timeline.mark("device_first_audio")
    timeline.mark("end")
    row = dict(field.split("=", 1) for field in timeline.summary("ok").split())
    assert tuple(row) == ("transport", "protocol", "trigger", "status", "stt", "llm", "tts",
                          *timing.MARKS, "first_audio_after_input")
    assert row["record_end"] == "250"
    assert row["device_first_audio"] == "1000"
    assert row["first_audio_after_input"] == "750"
    assert row["tts_ready"] == "-"


def test_child_task_shares_timeline_and_context_is_restored():
    async def run():
        timeline = timing.Timeline("http", {"stt": "a", "llm": "b", "tts": "c"})
        async def child():
            timing.mark("tts_ready")

        with timing.turn(timeline):
            async with asyncio.TaskGroup() as group:
                group.create_task(child())
        assert "tts_ready" in timeline.points
        assert timing.current.get() is None

    asyncio.run(run())


@pytest.mark.parametrize("case,status", [("voice", "ok"), ("short", "TOO_SHORT"),
                                         ("cancel", "cancelled")])
def test_ws_timing(caplog, case, status):
    settings = config("ws")
    with caplog.at_level(logging.INFO, logger="uvicorn.error"):
        with running(settings, stt=FakeSTT("private-transcript"), llm=FakeLLM("private-reply")) as (_, client):
            with client.websocket_connect("/ws/v1/turn", headers=headers()) as socket:
                socket.receive_json()
                if case == "voice":
                    record(socket)
                    consume(socket)
                else:
                    socket.send_json({"type": "start", "sample_rate": 16000, "channels": 1})
                    assert socket.receive_json()["type"] == "recording"
                    socket.send_json({"type": "cancel" if case == "cancel" else "finish"})
                    assert socket.receive_json()["type"] == ("cancelled" if case == "cancel" else "error")

    row, = timing_rows(caplog)
    assert row["status"] == status and row["transport"] == "ws"
    for stage in ("stt", "llm", "tts"):
        assert row[stage] == settings["pipelines"]["ws"][stage]
    if case == "voice":
        assert_order(row, "record_end", "stt_done", "llm_first", "text_first",
                     "tts_first_audio", "device_first_audio", "audio_end", "end")
        assert_order(row, "tts_first_audio", "tts_done", "audio_end", "end")
        assert int(row["first_audio_after_input"]) == int(row["device_first_audio"]) - int(row["record_end"])
    assert "private-transcript" not in caplog.text and "private-reply" not in caplog.text


def test_http_voice_and_text_timing(caplog):
    with caplog.at_level(logging.INFO, logger="uvicorn.error"):
        with running(config("http")) as (_, client):
            assert client.post("/v1/turn", headers=headers("audio/wav"), content=wav_input()).status_code == 200
            assert client.post("/v1/text-turn", headers=headers(), json={"text": "hello"}).status_code == 200

    voice, text = timing_rows(caplog)
    for row in voice, text:
        assert row["status"] == "ok" and row["transport"] == "http"
        assert_order(row, "text_first", "tts_first_audio", "device_first_audio", "end")
        assert row["record_end"] == row["audio_end"] == "-"
        assert row["first_audio_after_input"] == row["device_first_audio"]
    assert voice["stt_done"] != "-" and text["stt_done"] == "-"
