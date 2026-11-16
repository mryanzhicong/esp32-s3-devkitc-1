"""Asynchronous whole-recording STT, chat and WAV synthesis adapters."""

import json

import httpx

from ..audio import pcm_wav, wav_info
from ..errors import GatewayError, api_key

MAX_RESPONSE = 16 * 1024 * 1024


class HttpProviders:
    def __init__(self, config, client: httpx.AsyncClient):
        self.config, self.client = config, client

    async def request(self, name, *, body=None, files=None, form=None) -> bytes:
        stage = self.config[name]
        url = (stage["base_url"].rstrip("/") + "/chat/completions") if name == "llm" else stage["endpoint_url"]
        headers = {"Authorization": f"Bearer {api_key(stage)}"} if api_key(stage) else {}
        try:
            async with self.client.stream(
                "POST", url, headers=headers, json=body, files=files, data=form,
                timeout=httpx.Timeout(stage["timeout_seconds"], connect=15),
            ) as response:
                if not 200 <= response.status_code < 300:
                    raise GatewayError("UPSTREAM_HTTP", f"{name.upper()} returned HTTP {response.status_code}")
                data = bytearray()
                async for chunk in response.aiter_bytes():
                    if len(data) + len(chunk) > MAX_RESPONSE:
                        raise GatewayError("RESPONSE_LIMIT", f"{name.upper()} response is too large")
                    data.extend(chunk)
                return bytes(data)
        except httpx.HTTPError as exc:
            raise GatewayError("UPSTREAM_FAILED", f"{name.upper()} is unavailable") from exc

    @staticmethod
    def decode(data, label):
        try:
            result = json.loads(data)
            if not isinstance(result, dict):
                raise ValueError()
            return result
        except (ValueError, UnicodeDecodeError) as exc:
            raise GatewayError("PROVIDER_PROTOCOL", f"{label} returned invalid JSON") from exc

    async def transcribe(self, wav: bytes) -> str:
        stage = self.config["stt"]
        protocol = stage.get("protocol", "openai")
        if protocol == "deepseek":
            result = self.decode(
                await self.request(
                    "stt", files={"file": ("speech.wav", wav, "audio/wav")}
                ),
                "STT",
            )
        else:
            form = {"model": stage["model"]}
            if stage.get("language"):
                form["language"] = stage["language"]
            result = self.decode(
                await self.request(
                    "stt",
                    files={"file": ("speech.wav", wav, "audio/wav")},
                    form=form,
                ),
                "STT",
            )
        text = result.get("text")
        if not isinstance(text, str):
            raise GatewayError("PROVIDER_PROTOCOL", "STT returned no text")
        if not text.strip():
            raise GatewayError("NO_SPEECH", "No speech was recognized", 422)
        return text.strip()

    async def complete(self, text: str, history: list) -> str:
        assistant = self.config["assistant"]
        messages = list(history)
        if assistant.get("system_prompt"):
            messages.insert(0, {"role": "system", "content": assistant["system_prompt"]})
        messages.append({"role": "user", "content": text})
        result = self.decode(await self.request("llm", body={"model": self.config["llm"]["model"], "messages": messages}), "LLM")
        try:
            reply = result["choices"][0]["message"]["content"]
        except (KeyError, TypeError, IndexError) as exc:
            raise GatewayError("PROVIDER_PROTOCOL", "LLM returned no message") from exc
        if not isinstance(reply, str) or not reply.strip():
            raise GatewayError("PROVIDER_PROTOCOL", "LLM returned no text")
        if len(reply) > assistant["max_reply_chars"]:
            raise GatewayError("REPLY_LIMIT", "LLM reply exceeds configured speech limit")
        return reply.strip()

    async def synthesize(self, text: str) -> bytes:
        stage = self.config["tts"]
        protocol = stage.get("protocol", "openai")
        if protocol == "deepseek":
            fmt = stage.get("format", "wav")
            body = {"text": text, "voice_id": stage["voice_id"], "format": fmt}
            if "filter_markdown" in stage:
                body["filter_markdown"] = stage["filter_markdown"]
            data = await self.request("tts", body=body)
            if fmt == "pcm":
                data = pcm_wav(24000, data)
        elif protocol == "senseaudio":
            body = {
                "model": stage["model"], "text": text, "stream": False,
                "voice_setting": {"voice_id": stage["voice_id"], "speed": stage.get("speed", 1), "vol": stage.get("vol", 1), "pitch": stage.get("pitch", 0)},
                "audio_setting": {"format": "wav", "sample_rate": stage.get("sample_rate", 16000), "channel": 1},
            }
            data = await self.request("tts", body=body)
            result = self.decode(data, "TTS")
            try:
                encoded = result["data"]["audio"]
                if not isinstance(encoded, str) or not encoded:
                    raise ValueError()
                data = bytes.fromhex(encoded)
            except (KeyError, TypeError, ValueError) as exc:
                raise GatewayError("PROVIDER_PROTOCOL", "TTS returned invalid audio") from exc
        else:
            body = {"model": stage["model"], "voice": stage.get("voice", "alloy"), "input": text, "response_format": "wav"}
            data = await self.request("tts", body=body)
        try:
            rate, pcm = wav_info(data)
        except GatewayError as exc:
            raise GatewayError("AUDIO_FORMAT", "TTS returned unsupported WAV") from exc
        return pcm_wav(rate, pcm)
