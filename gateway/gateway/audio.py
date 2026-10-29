"""PCM16 WAV validation and normalization."""

import io
import struct
import wave

from .errors import GatewayError


def wav_info(data: bytes, *, max_seconds: int | None = None) -> tuple[int, bytes]:
    try:
        with wave.open(io.BytesIO(data), "rb") as wav:
            rate = wav.getframerate()
            channels = wav.getnchannels()
            width = wav.getsampwidth()
            frames = wav.getnframes()
            if wav.getcomptype() != "NONE" or width != 2 or channels not in (1, 2):
                raise GatewayError("AUDIO_FORMAT", "WAV must contain PCM16 mono or stereo", 422)
            if not 8000 <= rate <= 48000:
                raise GatewayError("AUDIO_FORMAT", "WAV sample rate must be 8-48 kHz", 422)
            if max_seconds is not None and frames > rate * max_seconds:
                raise GatewayError("RECORDING_LIMIT", "Recording is too long", 413)
            pcm = wav.readframes(frames)
    except (wave.Error, EOFError) as exc:
        raise GatewayError("AUDIO_FORMAT", "Invalid WAV file", 422) from exc
    if len(pcm) != frames * channels * 2 or frames == 0:
        raise GatewayError("AUDIO_FORMAT", "WAV is empty or truncated", 422)
    if channels == 2:
        values = struct.iter_unpack("<hh", pcm)
        pcm = b"".join(struct.pack("<h", (left + right) // 2) for left, right in values)
    return rate, pcm


def pcm_wav(rate: int, pcm: bytes) -> bytes:
    output = io.BytesIO()
    with wave.open(output, "wb") as wav:
        wav.setnchannels(1)
        wav.setsampwidth(2)
        wav.setframerate(rate)
        wav.writeframes(pcm)
    return output.getvalue()
