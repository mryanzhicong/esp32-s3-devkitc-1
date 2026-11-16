import asyncio
import struct

import pytest

from gateway.audio import parse_wav
from gateway.errors import GatewayError
from gateway.pipeline import Pipeline, Segmenter
from helpers import FakeLLM, FakeTTS, config, streamed_wav, wav_input

from gateway.config import validate


def test_wav_mono_stereo_and_streamed_header():
    assert parse_wav(wav_input()) == (16000, b"\x00\x00" * 16000)
    stereo = struct.pack("<hhhh", 100, 300, -100, -301)
    assert parse_wav(wav_input(channels=2, samples=stereo)) == (16000, struct.pack("<hh", 200, -201))
    pcm = b"\x01\x00" * 800
    assert parse_wav(streamed_wav(pcm)) == (16000, pcm)
    assert parse_wav(streamed_wav(pcm, size=0)) == (16000, pcm)


@pytest.mark.parametrize("data,code", [
    (b"bad", "AUDIO_FORMAT"),
    (streamed_wav(b"\x00\x00" * 10, size=1000), "AUDIO_FORMAT"),
    (streamed_wav(b""), "AUDIO_FORMAT"),
    (wav_input(rate=16000, samples=b"\x00\x00" * 16000 * 3), "RECORDING_LIMIT"),
])
def test_wav_rejection(data, code):
    with pytest.raises(GatewayError) as error:
        parse_wav(data, max_seconds=2)
    assert error.value.code == code


def test_segmenter_prefers_sentences_then_clauses():
    segmenter = Segmenter(12)
    assert segmenter.feed("今天天气很好。明天") == ["今天天气很好。"]
    assert segmenter.feed("可能会下雨，记得带伞出门哦") == ["明天可能会下雨，"]
    assert segmenter.flush() == "记得带伞出门哦"
    segmenter = Segmenter(8)
    assert segmenter.feed("abcdefghijk") == ["abcdefgh"]
    assert segmenter.flush() == "ijk"
    segmenter = Segmenter(8)
    assert segmenter.feed("one two three") == ["one two "]


def test_segmenter_never_cuts_tiny_leading_sentences():
    assert Segmenter(24).feed("嗯。好的，我明白了。") == ["嗯。好的，我明白了。"]


def pipeline(*deltas, chars=500, size=24):
    settings = validate(config())
    settings.assistant.update(max_reply_chars=chars, text_chunk_chars=size)
    result = Pipeline(settings.pipelines["http"], settings.assistant, client=None)
    result.llm, result.tts = FakeLLM(*deltas), FakeTTS()
    return result


def run(p, history=(), text="你好"):
    audio = []

    async def output(pcm):
        audio.append(pcm)

    reply = asyncio.run(p.respond(list(history), text, output))
    return reply, b"".join(audio)


def test_respond_streams_chunks_and_builds_messages():
    p = pipeline("今天天气", "很好。明天", "下雨。")
    p.assistant["system_prompt"] = "简洁"
    reply, audio = run(p, history=[{"role": "user", "content": "a"}, {"role": "assistant", "content": "b"}])
    assert reply == "今天天气很好。明天下雨。"
    assert p.tts.texts == ["今天天气很好。", "明天下雨。"]
    assert len(audio) == 400
    assert [m["role"] for m in p.llm.calls[0]] == ["system", "user", "assistant", "user"]


def test_reply_is_truncated_on_a_boundary():
    p = pipeline("第一句话。第二句话，还有很多很多内容", chars=14, size=24)
    reply, _ = run(p)
    assert reply == "第一句话。第二句话，"
    assert "".join(p.tts.texts) == reply


def test_blank_chunks_never_reach_tts_and_empty_reply_fails():
    p = pipeline("你好。", "\n\n", "  ")
    reply, _ = run(p)
    assert reply == "你好。" and p.tts.texts == ["你好。\n"]
    with pytest.raises(GatewayError) as error:
        run(pipeline("  "))
    assert error.value.code == "LLM_STREAM"


def test_recognize_rejects_unsupported_rate():
    p = pipeline()

    class STT:
        RATES = frozenset({16000})

    p.stt = STT()
    with pytest.raises(GatewayError) as error:
        asyncio.run(p.recognize(11025, None, None))
    assert error.value.status == 422


def test_tts_failure_carries_progress_diagnostics():
    p = pipeline("今天很好。明天下雨。")

    class FailingTTS(FakeTTS):
        async def synthesize(self, text, output):
            await output(b"\x00\x00" * 10)
            async for _ in text:
                pass
            raise GatewayError("PROVIDER_REJECTED", "TTS rejected the request")

    p.tts = FailingTTS()
    with pytest.raises(GatewayError) as caught:
        run(p)
    error = caught.value
    assert error.code == "PROVIDER_REJECTED"
    assert error.diagnostics["tts_text_chunks"] == 2
    assert error.diagnostics["tts_audio_bytes"] == 20


def test_upstream_audio_drains_while_output_is_blocked():
    async def scenario():
        p = pipeline()
        generated, release = asyncio.Event(), asyncio.Event()
        sent = []

        class BurstTTS(FakeTTS):
            async def synthesize(self, text, output):
                async for _ in text:
                    for _ in range(16):
                        await output(b"\x00" * 2048)
                generated.set()

        async def output(pcm):
            sent.append(pcm)
            await release.wait()

        p.tts = BurstTTS()
        task = asyncio.create_task(p.respond([], "你好", output))
        await asyncio.wait_for(generated.wait(), 1)
        assert len(sent) == 1 and not task.done()
        release.set()
        assert await asyncio.wait_for(task, 1) == "收到"
        assert len(sent) == 16
    asyncio.run(scenario())
