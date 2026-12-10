"""Edge TTS 适配：使用当前服务器实测可用的合成端点，保留角色音色和参数。"""
import os
import tempfile
import uuid
from datetime import datetime

import edge_tts
import edge_tts.communicate as edge_communicate
from edge_tts.constants import TRUSTED_CLIENT_TOKEN, WSS_HEADERS
from core.providers.tts.base import TTSProviderBase

# 与 edge-tts 上游 7.2.3 的 Edge 合成协议一致；证书验证仍由库负责。
# 当前服务器的旧 speech.platform.bing.com 合成路径返回 403，此路径实测可用。
edge_communicate.WSS_URL = (
    "wss://api.msedgeservices.com/tts/cognitiveservices/websocket/v1"
    "?Ocp-Apim-Subscription-Key=" + TRUSTED_CLIENT_TOKEN
)
WSS_HEADERS["Sec-WebSocket-Protocol"] = "synthesize"


class TTSProvider(TTSProviderBase):
    TTS_PARAM_CONFIG = [
        ("ttsVolume", "volume", 0, 100, 50, int),
        ("ttsRate", "speech_rate", -100, 100, 0, int),
        ("ttsPitch", "pitch_rate", -100, 100, 0, int),
    ]

    def __init__(self, config, delete_audio_file):
        super().__init__(config, delete_audio_file)
        self.voice = config.get("private_voice") or config.get("voice")
        self.audio_file_type = config.get("format", "mp3")
        self.volume = int(config.get("volume") or 50)
        self.speech_rate = int(config.get("rate") or 0)
        self.pitch_rate = int(config.get("pitch") or 0)
        self._apply_percentage_params(config)
        self.edge_rate = f"{self.speech_rate:+}%"
        self.edge_volume = f"{self.volume:+}%"
        self.edge_pitch = f"{self.pitch_rate:+}Hz"

    def generate_filename(self, extension=".mp3"):
        return os.path.join(self.output_file, f"tts-{datetime.now().date()}@{uuid.uuid4().hex}{extension}")

    async def text_to_speak(self, text, output_file):
        temporary = None
        try:
            communicate = edge_tts.Communicate(text, voice=self.voice, rate=self.edge_rate,
                                               volume=self.edge_volume, pitch=self.edge_pitch)
            if output_file:
                directory = os.path.dirname(os.path.abspath(output_file))
                os.makedirs(directory, exist_ok=True)
                # 成功后原子替换，失败或空音频不会留下供播放方读取的空 MP3。
                with tempfile.NamedTemporaryFile(dir=directory, prefix=".edge-", suffix=".mp3", delete=False) as file:
                    temporary = file.name
                    total = 0
                    async for chunk in communicate.stream():
                        if chunk["type"] == "audio":
                            total += file.write(chunk["data"])
                if total == 0:
                    raise RuntimeError("Edge TTS returned no audio")
                os.replace(temporary, output_file)
                temporary = None
            else:
                audio = bytearray()
                async for chunk in communicate.stream():
                    if chunk["type"] == "audio":
                        audio.extend(chunk["data"])
                if not audio:
                    raise RuntimeError("Edge TTS returned no audio")
                return bytes(audio)
        except Exception as error:
            raise RuntimeError(f"Edge TTS请求失败: {error}") from error
        finally:
            if temporary is not None:
                os.unlink(temporary)
