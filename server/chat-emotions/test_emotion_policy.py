"""流式心情生成回归：空白片段、普通文本、工具回答、白名单及发送协议。"""
import asyncio
import importlib.util
import json
from pathlib import Path
import sys
import tempfile
import types
import unittest

from emotion_policy import EmotionBuffer, EMOJI_MAP, NAMES, load_policy


class EmotionTests(unittest.TestCase):
    def test_split_prefix_and_once(self):
        detector = EmotionBuffer()
        self.assertIsNone(detector.feed(" \n"))
        self.assertIsNone(detector.feed(""))
        self.assertEqual(detector.feed("😔"), ("😔", "sad"))
        self.assertIsNone(detector.feed("我陪你聊聊🙂"))
        self.assertIsNone(detector.finish())

    def test_neutral_fallback(self):
        detector = EmotionBuffer()
        self.assertIsNone(detector.feed("今天是星期一"))
        self.assertEqual(detector.finish(), ("😶", "neutral"))
        self.assertEqual(EmotionBuffer().feed("普通文字" * 20), ("😶", "neutral"))
        self.assertIsNone(EmotionBuffer().finish())

    def test_all_emotions(self):
        self.assertEqual(len(NAMES), 21)
        for emoji, name in EMOJI_MAP.items():
            self.assertEqual(EmotionBuffer().feed(emoji + "回复"), (emoji, name))

    def test_short_direct_answer_finalization(self):
        # 短回答全部留在五字安全缓冲区，只有末尾刷新时进入情绪提取。
        detector = EmotionBuffer()
        self.assertIsNone(detector.finish())
        self.assertEqual(detector.feed("🙂好"), ("🙂", "happy"))
        self.assertIsNone(detector.finish())
        detector = EmotionBuffer()
        self.assertIsNone(detector.feed("好"))
        self.assertEqual(detector.finish(), ("😶", "neutral"))

    def test_policy(self):
        policy = {"enabled": True, "default": "neutral", "allowed": ["neutral", "sad"]}
        self.assertEqual(EmotionBuffer(policy).feed("🙂好消息"), ("😶", "neutral"))
        policy["enabled"] = False
        self.assertIsNone(EmotionBuffer(policy).feed("😔"))
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)/"policy.json"
            path.write_text('{"allowed":["invalid"]}',encoding="utf-8")
            self.assertEqual(load_policy(path)["default"], "neutral")
            path.write_text('{"allowed":["sad"],"default":"happy"}',encoding="utf-8")
            self.assertEqual(load_policy(path)["default"], "sad")

    def test_actual_sender(self):
        patched = Path(__file__).resolve().parents[2]/"output/expression_2026-10-12/backend_patch/textUtils.py"
        if not patched.exists():
            self.skipTest("Generate inspected backend patch first")
        core = types.ModuleType("core")
        utils = types.ModuleType("core.utils")
        sys.modules.setdefault("core",core)
        sys.modules.setdefault("core.utils",utils)
        sys.modules["core.utils.emotion_policy"] = sys.modules["emotion_policy"]
        spec=importlib.util.spec_from_file_location("patched_text_utils",patched)
        module=importlib.util.module_from_spec(spec);spec.loader.exec_module(module)
        messages=[]
        class Socket:
            async def send(self,data): messages.append(json.loads(data))
        conn=types.SimpleNamespace(websocket=Socket(),session_id="test")
        asyncio.run(module.get_emotion(conn,"😠这个情况让我生气"))
        self.assertEqual(messages,[{"type":"llm","text":"😠","emotion":"angry","session_id":"test"}])
        messages.clear()
        asyncio.run(module.get_emotion(conn,"普通解释"))
        self.assertEqual(messages[0]["emotion"],"neutral")

    def test_web_policy_reload_between_replies(self):
        import emotion_policy
        from unittest.mock import patch
        with tempfile.TemporaryDirectory() as directory:
            root=Path(directory)
            path=root/'data/expression-settings/emotion-policy.json'
            path.parent.mkdir(parents=True)
            path.write_text('{"allowed":["neutral"],"default":"neutral"}',encoding='utf-8')
            with patch.object(emotion_policy,'__file__',str(root/'core/utils/emotion_policy.py')):
                previous=EmotionBuffer()
                path.write_text('{"allowed":["happy"],"default":"happy"}',encoding='utf-8')
                updated=EmotionBuffer()
                # 正在生成的回复使用其开始时的快照；下一轮立即读取网页的新配置。
                self.assertEqual(previous.feed('😔遗憾')[1],'neutral')
                self.assertEqual(updated.feed('😔遗憾')[1],'happy')


if __name__ == "__main__":
    unittest.main(verbosity=2)
