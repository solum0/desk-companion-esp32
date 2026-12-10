"""从实机读取的源码生成最小补丁；锚点变化时拒绝部署。"""
import argparse
import ast
import hashlib
import json
from pathlib import Path


def replace_once(source, old, new):
    if source.count(old) != 1:
        raise ValueError("Backend source changed: " + old[:100])
    return source.replace(old, new, 1)


def prepare(original, output):
    output.mkdir(parents=True, exist_ok=True)
    connection = (original / "connection.py").read_text(encoding="utf-8")
    audio = (original / "voice-idle-receiveAudioHandle.py").read_text(encoding="utf-8")
    patched = replace_once(connection, "from core.utils import textUtils\n",
        "from core.utils import textUtils\nfrom core.utils.persistent_connection import PersistentConnectionPolicy, track_chat_activity\n")
    patched = replace_once(patched, '        self.timeout_task = None\n\n        # {"mcp":true}',
        '        self.timeout_task = None\n        self._persistent_policy = PersistentConnectionPolicy()\n        self._idle_components_ready = False\n\n        # {"mcp":true}')
    patched = replace_once(patched, "            self._inject_tool_call_fewshot()\n",
        "            self._inject_tool_call_fewshot()\n            self._idle_components_ready = True\n            if self._persistent_policy.enabled(self):\n                self.logger.info(\"Persistent connection enabled: authenticated and bound device; transport heartbeat retained\")\n")
    patched = replace_once(patched, "        # 不需要绑定，继续处理消息\n",
        "        # 不需要绑定，继续处理消息\n        if self._persistent_policy.enabled(self):\n            self.last_activity_time = time.time() * 1000\n")
    patched = replace_once(patched, "    def chat(self, query, depth=0):\n",
        "    @track_chat_activity\n    def chat(self, query, depth=0):\n")
    patched = replace_once(patched,
        "                        loop.run_until_complete(\n                            self.memory.save_memory(\n                                self.dialogue.dialogue, self.session_id\n                            )\n                        )\n",
        "                        with self._persistent_policy.memory_lock:\n                            loop.run_until_complete(\n                                self.memory.save_memory(\n                                    self.dialogue.dialogue, self.session_id\n                                )\n                            )\n")
    patched = replace_once(patched,
        "            while not self.stop_event.is_set():\n                last_activity_time = self.last_activity_time\n",
        "            while not self.stop_event.is_set():\n                if self._persistent_policy.enabled(self):\n                    await self._persistent_policy.maintain(self)\n                    await asyncio.sleep(10)\n                    continue\n                last_activity_time = self.last_activity_time\n")
    patched_audio = replace_once(audio,
        'async def no_voice_close_connect(conn: "ConnectionHandler", have_voice):\n',
        'async def no_voice_close_connect(conn: "ConnectionHandler", have_voice):\n'
        '    # 长连接设备由独立维护任务回收空闲资源，不触发静音告别和断连。\n'
        '    if conn._persistent_policy.enabled(conn):\n'
        '        if have_voice:\n'
        '            conn.last_activity_time = time.time() * 1000\n'
        '        return\n')
    helper = Path(__file__).with_name("persistent_connection.py").read_text(encoding="utf-8")
    manifest = {}
    for name, source, old in [("connection.py", patched, connection),
                              ("receiveAudioHandle.py", patched_audio, audio),
                              ("persistent_connection.py", helper, None)]:
        ast.parse(source)
        (output / name).write_text(source, encoding="utf-8", newline="\n")
        manifest[name] = {"sha256": hashlib.sha256(source.encode()).hexdigest(),
                          "original_sha256": hashlib.sha256(old.encode()).hexdigest() if old else None}
    (output / "manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print("Prepared persistent connection patch:", output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("original", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    prepare(args.original, args.output)
