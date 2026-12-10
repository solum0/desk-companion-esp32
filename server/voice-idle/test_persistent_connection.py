"""验证实际补丁的两条超时路径、忙碌保护、记忆回收及并发活动。"""
import ast
import asyncio
import copy
import os
from pathlib import Path
import queue
import threading
import time
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from persistent_connection import PersistentConnectionPolicy, track_chat_activity

PATCH = Path(os.environ.get("VOICE_IDLE_PATCH", Path(__file__).resolve().parents[2] / "build/voice_idle_patch"))
DEVICE = "02:00:00:00:00:01"


def connection():
    event = asyncio.Event()
    event.set()
    conn = SimpleNamespace(
        device_id=DEVICE, bind_completed_event=event, need_bind=False,
        _idle_components_ready=True, client_is_speaking=False, client_have_voice=False,
        calling=False, close_after_chat=False, last_activity_time=time.time() * 1000 - 200000,
        first_activity_time=time.time() * 1000 - 200000, timeout_seconds=180,
        config={"close_connection_no_voice_time": 120}, stop_event=threading.Event(),
        asr_audio_queue=queue.Queue(), report_queue=queue.Queue(),
        tts=SimpleNamespace(tts_text_queue=queue.Queue(), tts_audio_queue=queue.Queue()),
        logger=Mock(), reset_audio_states=Mock(), aec_audio_cache={1: b"audio"},
        aec_audio_cache_time={1: 1}, dialogue=SimpleNamespace(dialogue=[]), memory=None,
        session_id="test-session", websocket=object())
    conn._persistent_policy = PersistentConnectionPolicy([DEVICE])
    return conn


def message(role, number, temporary=False, **extra):
    return SimpleNamespace(role=role, content=str(number), uniq_id=str(number),
                           is_temporary=temporary, **extra)


def extract_function(file, name, namespace):
    tree = ast.parse((PATCH / file).read_text(encoding="utf-8"))
    function = next(node for node in ast.walk(tree)
                    if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)) and node.name == name)
    function.decorator_list = []
    exec(compile(ast.Module(body=[function], type_ignores=[]), file, "exec"), namespace)
    return namespace[name]


class IdlePolicyTests(unittest.IsolatedAsyncioTestCase):
    async def test_only_allowlisted_bound_initialized_devices(self):
        conn = connection()
        self.assertTrue(conn._persistent_policy.enabled(conn))
        for key, value in [("need_bind", True), ("_idle_components_ready", False),
                           ("device_id", "unknown")]:
            altered = copy.copy(conn)
            setattr(altered, key, value)
            self.assertFalse(conn._persistent_policy.enabled(altered))
        conn.bind_completed_event.clear()
        self.assertFalse(conn._persistent_policy.enabled(conn))
        with patch.dict("os.environ", {}, clear=True):
            self.assertFalse(PersistentConnectionPolicy().devices)

    async def test_idle_audio_cleanup_once_and_no_close(self):
        conn = connection()
        await conn._persistent_policy.maintain(conn)
        await conn._persistent_policy.maintain(conn)
        conn.reset_audio_states.assert_called_once()
        self.assertFalse(conn.aec_audio_cache)
        self.assertFalse(conn.stop_event.is_set())

    async def test_recent_activity_and_busy_work_are_preserved(self):
        conn = connection()
        conn.last_activity_time = time.time() * 1000
        await conn._persistent_policy.maintain(conn)
        conn.reset_audio_states.assert_not_called()
        for name in ["client_is_speaking", "client_have_voice", "calling", "close_after_chat"]:
            conn = connection()
            setattr(conn, name, True)
            await conn._persistent_policy.maintain(conn)
            conn.reset_audio_states.assert_not_called()
        for queue_name in ["asr_audio_queue", "report_queue"]:
            conn = connection()
            getattr(conn, queue_name).put("pending")
            await conn._persistent_policy.maintain(conn)
            conn.reset_audio_states.assert_not_called()
        conn = connection()
        conn.tts.tts_text_queue.put("pending TTS")
        await conn._persistent_policy.maintain(conn)
        conn.reset_audio_states.assert_not_called()
        conn = connection()
        conn._persistent_policy.active_chats = 1
        await conn._persistent_policy.maintain(conn)
        conn.reset_audio_states.assert_not_called()

    async def test_saved_history_keeps_complete_recent_turns_and_prompts(self):
        conn = connection()
        system = message("system", "system")
        example = message("user", "example", temporary=True)
        conn.dialogue.dialogue = [system, example]
        for i in range(12):
            conn.dialogue.dialogue.extend([message("user", f"u{i}"),
                                          message("assistant", f"a{i}", tool_calls=[{"id": str(i)}]),
                                          message("tool", f"t{i}", tool_call_id=str(i))])
        original = list(conn.dialogue.dialogue)

        async def save(snapshot, session):
            self.assertEqual(len(snapshot), len(original))
            self.assertEqual(session, conn.session_id)
            self.assertNotEqual(threading.current_thread(), threading.main_thread())
            return "new memory"

        conn.memory = SimpleNamespace(save_memory=save, short_memory="old memory")
        await conn._persistent_policy.maintain(conn)
        self.assertEqual(conn.dialogue.dialogue, [system, example] + original[14:])

    async def test_failed_or_unchanged_memory_does_not_drop_history(self):
        for result in [None, "old memory", RuntimeError("failed")]:
            conn = connection()
            conn.dialogue.dialogue = [message("user", i) for i in range(12)]
            original = list(conn.dialogue.dialogue)

            async def save(snapshot, session):
                if isinstance(result, Exception):
                    raise result
                return result

            conn.memory = SimpleNamespace(save_memory=save, short_memory="old memory")
            await conn._persistent_policy.maintain(conn)
            self.assertEqual(conn.dialogue.dialogue, original)

    async def test_new_activity_during_memory_save_preserves_history(self):
        conn = connection()
        conn.dialogue.dialogue = [message("user", i) for i in range(12)]
        started, finish = threading.Event(), threading.Event()

        async def save(snapshot, session):
            started.set()
            finish.wait(2)
            return "new memory"

        conn.memory = SimpleNamespace(save_memory=save, short_memory="old memory")
        task = asyncio.create_task(conn._persistent_policy.maintain(conn))
        await asyncio.to_thread(started.wait, 2)
        conn.last_activity_time = time.time() * 1000
        conn.dialogue.dialogue.append(message("user", "new"))
        finish.set()
        await task
        self.assertEqual(len(conn.dialogue.dialogue), 13)

    async def test_chat_tracking_is_exception_safe_and_recursive(self):
        conn = connection()

        @track_chat_activity
        def chat(current, depth):
            self.assertEqual(current._persistent_policy.active_chats, 3 - depth)
            if depth:
                return chat(current, depth - 1)
            raise ValueError("interrupted")

        with self.assertRaises(ValueError):
            chat(conn, 2)
        self.assertEqual(conn._persistent_policy.active_chats, 0)

    async def test_actual_180_second_watcher_keeps_enabled_and_closes_legacy(self):
        for persistent in [True, False]:
            conn = connection()
            closed = []

            async def close(ws):
                closed.append(ws)

            async def sleep(seconds):
                conn.stop_event.set()

            conn.close = close
            if not persistent:
                conn._persistent_policy.devices = frozenset()
            function = extract_function("connection.py", "_check_timeout", {
                "asyncio": SimpleNamespace(sleep=sleep), "time": time, "TAG": "test"})
            await function(conn)
            self.assertEqual(bool(closed), not persistent)

    async def test_actual_120_second_silence_path_keeps_enabled_and_closes_legacy(self):
        for persistent in [True, False]:
            conn = connection()
            conn.config["end_prompt"] = {"enable": False}
            conn.close = Mock()

            async def close():
                conn.close()

            if not persistent:
                conn._persistent_policy.devices = frozenset()
            function = extract_function("receiveAudioHandle.py", "no_voice_close_connect", {"time": time, "TAG": "test"})
            proxy = copy.copy(conn)
            proxy.close = close
            await function(proxy, False)
            self.assertEqual(conn.close.called, not persistent)
            self.assertEqual(proxy.close_after_chat, not persistent)


if __name__ == "__main__":
    unittest.main()
