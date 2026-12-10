"""为指定的已认证、已绑定设备保留连接，独立回收空闲业务资源。"""
import asyncio
import copy
import functools
import os
import threading
import time


class PersistentConnectionPolicy:
    def __init__(self, devices=None):
        if devices is None:
            devices = os.environ.get("XIAOZHI_PERSISTENT_DEVICE_IDS", "").split(",")
        self.devices = frozenset(device.strip().lower() for device in devices if device.strip())
        self.activity_lock = threading.Lock()
        self.memory_lock = threading.Lock()
        self.active_chats = 0
        self.cleaned_activity = None

    def enabled(self, conn):
        # 认证发生在创建 ConnectionHandler 前；仍须等待绑定及组件初始化成功。
        return (
            (conn.device_id or "").lower() in self.devices
            and conn.bind_completed_event.is_set()
            and not conn.need_bind
            and conn._idle_components_ready
        )

    def busy(self, conn):
        with self.activity_lock:
            if self.active_chats:
                return True
        if conn.client_is_speaking or conn.client_have_voice or conn.calling or conn.close_after_chat:
            return True
        queues = [conn.asr_audio_queue, conn.report_queue]
        if conn.tts is not None:
            queues.extend([conn.tts.tts_text_queue, conn.tts.tts_audio_queue])
        return any(not q.empty() for q in queues)

    async def maintain(self, conn):
        activity = conn.last_activity_time
        idle_seconds = max(1, int(conn.config.get("close_connection_no_voice_time", 120)))
        if (activity <= 0 or time.time() * 1000 - activity < idle_seconds * 1000
                or self.cleaned_activity == activity or self.busy(conn)):
            return

        # 此段不 await，与消息路由在同一事件循环串行，避免清空新收到的语音。
        conn.reset_audio_states()
        for name in ("aec_audio_cache", "aec_audio_cache_time"):
            cache = getattr(conn, name, None)
            if cache is not None:
                cache.clear()
        self.cleaned_activity = activity
        conn.logger.info("Persistent connection idle: audio buffers released; transport retained")

        messages = conn.dialogue.dialogue
        user_indexes = [i for i, msg in enumerate(messages)
                        if msg.role == "user" and not msg.is_temporary]
        if not user_indexes or conn.memory is None:
            return

        # 现有记忆提供者包含同步 LLM/文件操作，放到工作线程，不能阻塞网络心跳。
        previous_memory = getattr(conn.memory, "short_memory", None)
        try:
            snapshot = copy.deepcopy(messages)

            def save_snapshot():
                with self.memory_lock:
                    return asyncio.run(conn.memory.save_memory(snapshot, conn.session_id))

            saved = await asyncio.to_thread(save_snapshot)
        except Exception as error:
            conn.logger.warning("Persistent connection memory save failed; history retained: {}", type(error).__name__)
            return

        # 某些提供者会吞掉保存异常并返回旧摘要；只有确认新摘要后才裁剪历史。
        if not saved or saved == previous_memory:
            return
        if (conn.stop_event.is_set() or conn.last_activity_time != activity
                or self.busy(conn) or len(messages) != len(snapshot)
                or any(current.uniq_id != old.uniq_id for current, old in zip(messages, snapshot))):
            return
        if len(user_indexes) > 8:
            cutoff = user_indexes[-8]
            messages[:] = [msg for i, msg in enumerate(messages)
                           if i >= cutoff or msg.role == "system" or msg.is_temporary]
            conn.logger.info("Persistent connection idle: memory saved; recent 8 dialogue turns retained")


def track_chat_activity(function):
    """LLM 和工具在线程池运行；阻止空闲维护误清理正在生成的对话。"""
    @functools.wraps(function)
    def tracked(conn, *args, **kwargs):
        policy = conn._persistent_policy
        if not policy.enabled(conn):
            return function(conn, *args, **kwargs)
        with policy.activity_lock:
            policy.active_chats += 1
            conn.last_activity_time = time.time() * 1000
        try:
            return function(conn, *args, **kwargs)
        finally:
            with policy.activity_lock:
                policy.active_chats -= 1
                conn.last_activity_time = time.time() * 1000
    return tracked
