"""PCM16 WAV parsing and writing. All gateway audio is mono PCM16LE."""

import io
import struct
import sys
import wave
from array import array

from .errors import GatewayError

# Streaming writers leave the data size unknown and use one of these values.
UNKNOWN_SIZES = (0, 0xFFFFFFFF)


def invalid(message: str) -> GatewayError:
    return GatewayError("AUDIO_FORMAT", message, 422)


def parse_wav(data: bytes, *, max_seconds: int | None = None) -> tuple[int, bytes]:
    """Return (sample_rate, mono PCM16LE) from a PCM16 mono or stereo WAV."""
    if len(data) < 12 or data[:4] != b"RIFF" or data[8:12] != b"WAVE":
        raise invalid("Invalid WAV file")
    offset, fmt, pcm = 12, None, None
    while offset + 8 <= len(data):
        chunk, size = data[offset:offset + 4], struct.unpack_from("<I", data, offset + 4)[0]
        body = offset + 8
        if chunk == b"fmt ":
            if size < 16 or body + size > len(data):
                raise invalid("Invalid WAV file")
            fmt = struct.unpack_from("<HHIIHH", data, body)
        elif chunk == b"data":
            if fmt is None:
                raise invalid("Invalid WAV file")
            remaining = len(data) - body
            if size in UNKNOWN_SIZES:
                size = remaining
            elif size > remaining:
                raise invalid("WAV is empty or truncated")
            pcm = data[body:body + size]
            break
        offset = body + size + (size & 1)
    if fmt is None or pcm is None:
        raise invalid("Invalid WAV file")

    kind, channels, rate, _, _, bits = fmt
    if kind not in (1, 0xFFFE) or bits != 16 or channels not in (1, 2):
        raise invalid("WAV must contain PCM16 mono or stereo")
    if not 8000 <= rate <= 48000:
        raise invalid("WAV sample rate must be 8-48 kHz")
    frame = 2 * channels
    pcm = pcm[:len(pcm) - len(pcm) % frame]
    frames = len(pcm) // frame
    if not frames:
        raise invalid("WAV is empty or truncated")
    if max_seconds is not None and frames > rate * max_seconds:
        raise GatewayError("RECORDING_LIMIT", "Recording is too long", 413)
    return rate, pcm if channels == 1 else downmix(pcm)


def downmix(pcm: bytes) -> bytes:
    samples = array("h", pcm)
    if sys.byteorder == "big":
        samples.byteswap()
    mono = array("h", ((samples[i] + samples[i + 1]) // 2 for i in range(0, len(samples), 2)))
    if sys.byteorder == "big":
        mono.byteswap()
    return mono.tobytes()


def pcm_wav(rate: int, pcm: bytes) -> bytes:
    output = io.BytesIO()
    with wave.open(output, "wb") as wav:
        wav.setnchannels(1)
        wav.setsampwidth(2)
        wav.setframerate(rate)
        wav.writeframes(pcm)
    return output.getvalue()
