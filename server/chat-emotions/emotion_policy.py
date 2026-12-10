"""后端流式情绪提取；不增加 LLM 请求或阻塞 TTS。"""
import json
from pathlib import Path

EMOJI_MAP = {
    "😶": "neutral", "🙂": "happy", "😆": "laughing", "😂": "funny",
    "😔": "sad", "😠": "angry", "😭": "crying", "😍": "loving",
    "😳": "embarrassed", "😲": "surprised", "😯": "surprised", "😱": "shocked",
    "🤔": "thinking", "😉": "winking", "😎": "cool", "😌": "relaxed",
    "🤤": "delicious", "😘": "kissy", "😏": "confident", "😴": "sleepy",
    "😜": "silly", "🙄": "confused",
}
NAMES = frozenset(EMOJI_MAP.values())


def load_policy(path=None):
    defaults = {"enabled": True, "default": "neutral", "allowed": sorted(NAMES)}
    if path is None:
        root = Path(__file__).resolve().parents[2] / "data"
        path = root / "expression-settings/emotion-policy.json"
        if not path.exists():
            path = root / "emotion-policy.json"
    path = Path(path)
    try:
        value = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return defaults
    if not isinstance(value, dict):
        return defaults
    allowed = value.get("allowed", defaults["allowed"])
    if not isinstance(allowed, list) or not allowed or any(not isinstance(item, str) or item not in NAMES for item in allowed):
        return defaults
    default = value.get("default", "neutral")
    if default not in allowed:
        default = "neutral" if "neutral" in allowed else allowed[0]
    return {"enabled": value.get("enabled") is not False, "default": default, "allowed": allowed}


POLICY = load_policy()


class EmotionBuffer:
    """每次模型回复拥有独立实例；前导空白或拆分片段不会过早固定为开心。"""

    def __init__(self, policy=None):
        # 每轮回复重新读取网页保存的策略，当前流保持快照，避免中途切换心情。
        self.policy = policy if policy is not None else load_policy()
        self.text = ""
        self.sent = False

    def _fallback(self):
        name = self.policy["default"]
        emoji = next(symbol for symbol, value in EMOJI_MAP.items() if value == name)
        self.sent = True
        return emoji, name

    def feed(self, text):
        if self.sent or not self.policy["enabled"] or not isinstance(text, str):
            return None
        self.text = (self.text + text).lstrip()[:128]
        for emoji in self.text:
            name = EMOJI_MAP.get(emoji)
            if name:
                if name not in self.policy["allowed"]:
                    return self._fallback()
                self.sent = True
                return emoji, name
        if len(self.text.strip()) >= 32:
            return self._fallback()
        return None

    def finish(self):
        if self.sent or not self.policy["enabled"] or not self.text.strip():
            return None
        return self._fallback()
