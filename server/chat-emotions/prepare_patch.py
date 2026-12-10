"""根据运行中的后端源码生成最小补丁，并记录部署时需要核对的哈希。"""
import argparse
import hashlib
import json
from pathlib import Path


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError("Backend source no longer matches the inspected implementation")
    return text.replace(old, new, 1)


def prepare(original, output):
    output.mkdir(parents=True, exist_ok=True)
    utils = (original / "textUtils.py").read_text(encoding="utf-8")
    utils = replace_once(utils, "import json\n", "import json\nfrom core.utils.emotion_policy import EmotionBuffer\n")
    start = utils.index("async def get_emotion(")
    end = utils.index("\ndef is_emoji(", start)
    utils = utils[:start] + '''async def send_emotion(conn, emoji, emotion):
    """发送后端选定的心情；流式提取与 TTS 文本保持独立。"""
    try:
        await conn.websocket.send(json.dumps({
            "type": "llm", "text": emoji, "emotion": emotion,
            "session_id": conn.session_id,
        }))
    except Exception as error:
        conn.logger.bind(tag=TAG).warning(f"发送情绪表情失败，错误:{error}")


async def get_emotion(conn: "ConnectionHandler", text):
    detector = EmotionBuffer()
    result = detector.feed(text) or detector.finish()
    if result:
        await send_emotion(conn, *result)

''' + utils[end:]
    connection = (original / "connection.py").read_text(encoding="utf-8")
    connection = replace_once(connection, "        emotion_flag = True\n", '''        emotion_buffer = textUtils.EmotionBuffer()

        def publish_emotion(result):
            if result and (self.features or {}).get("emoji", True) and not self.client_abort:
                asyncio.run_coroutine_threadsafe(
                    textUtils.send_emotion(self, *result), self.loop,
                )
''')
    connection = replace_once(connection, '''                                    if new_part:
                                        tc["_da_sent"] = safe_end
''', '''                                    if new_part:
                                        publish_emotion(emotion_buffer.feed(new_part))
                                        tc["_da_sent"] = safe_end
''')
    connection = replace_once(connection, '''                # 在llm回复中获取情绪表情，一轮对话只在开头获取一次
                if emotion_flag and content is not None and content.strip():
                    if (self.features or {}).get("emoji", True):
                        asyncio.run_coroutine_threadsafe(
                            textUtils.get_emotion(self, content),
                            self.loop,
                        )
                    emotion_flag = False
''', '''                # 累积模型回复前缀；工具参数不作为自然语言情绪来源。
                if not tool_call_flag:
                    publish_emotion(emotion_buffer.feed(content))
''')
    connection = replace_once(connection, '''        except Exception as e:
            self.logger.bind(tag=TAG).error(f"LLM stream processing error: {e}")
''', '''            publish_emotion(emotion_buffer.finish())
        except Exception as e:
            self.logger.bind(tag=TAG).error(f"LLM stream processing error: {e}")
''')
    connection = replace_once(connection, '''                        if da_response:
                            # 刷新流式缓冲区中未发送的部分
''', '''                        if da_response:
                            # 极短的回答可能全部留在安全缓冲区，结束时仍需发送心情。
                            publish_emotion(emotion_buffer.feed(da_response[tc.get("_da_sent", 0):]))
                            publish_emotion(emotion_buffer.finish())
                            # 刷新流式缓冲区中未发送的部分
''')
    prompt = (original / "agent-base-prompt.txt").read_text(encoding="utf-8")
    prompt = replace_once(prompt, '''- [Single emoji prefix] Only ONE emoji is allowed, and only at the very beginning of each regular reply (no emoji when calling tools).
''', '''- [Single emoji prefix] Start each regular reply with exactly ONE emoji from the whitelist (no emoji when calling tools). The server uses this prefix to select the device's facial expression; it is not read aloud.
- [Emotion selection] Choose the expression from the meaning and tone of your response. Use 😶 for factual/neutral replies; 🙂 for cheerful replies; 😔 for sadness or gentle sympathy; 😠 for anger; 😲 for surprise; 🤔 for uncertainty/reflection; 😌 for reassurance. Choose other whitelist emotions when appropriate. Never default every response to happy, and never infer a medical diagnosis or a hidden mental state from the user.
- [Tool response emotion] If a direct_answer tool is used, its spoken response string also starts with exactly one matching whitelist emoji. Actual tool arguments and JSON syntax remain valid.
''')
    manifest = {}
    for name, text in [("textUtils.py", utils), ("connection.py", connection), ("agent-base-prompt.txt", prompt)]:
        if name.endswith(".py"):
            compile(text, name, "exec")
        (output / name).write_text(text, encoding="utf-8")
        manifest[name] = {"original_sha256": hashlib.sha256((original / name).read_bytes()).hexdigest(),
                          "sha256": hashlib.sha256((output / name).read_bytes()).hexdigest()}
    (output / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print("Backend emotion patch generated; Python syntax verified")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--original", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    prepare(args.original, args.output)
