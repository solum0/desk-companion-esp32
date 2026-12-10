"""验证实际适配器的角色参数、音频返回、原子文件及错误清理。"""
import asyncio
import importlib.util
from pathlib import Path
import sys
import tempfile
import types
import unittest

edge = types.ModuleType("edge_tts")
communicate = types.ModuleType("edge_tts.communicate")
constants = types.ModuleType("edge_tts.constants")
constants.TRUSTED_CLIENT_TOKEN = "public-test-token"
constants.WSS_HEADERS = {}
edge.communicate = communicate
sys.modules.update({"edge_tts": edge, "edge_tts.communicate": communicate, "edge_tts.constants": constants})
base = types.ModuleType("core.providers.tts.base")
class Base:
    def __init__(self,config,delete): self.output_file="tmp"
    def _apply_percentage_params(self,config): pass
base.TTSProviderBase = Base
sys.modules["core.providers.tts.base"] = base
spec=importlib.util.spec_from_file_location("actual_edge_adapter",Path(__file__).with_name("edge.py"))
adapter=importlib.util.module_from_spec(spec);spec.loader.exec_module(adapter)


class ProviderTests(unittest.TestCase):
    def setUp(self):
        self.chunks=[{"type":"audio","data":b"audio"},{"type":"WordBoundary"},{"type":"audio","data":b"more"}]
        self.failure=None
        self.options=None
        outer=self
        class Communication:
            def __init__(self,text,**kwargs): outer.options=kwargs
            async def stream(self):
                for chunk in outer.chunks: yield chunk
                if outer.failure: raise outer.failure
        edge.Communicate=Communication
        self.provider=adapter.TTSProvider({"voice":"old","private_voice":"zh-CN-XiaoxiaoNeural",
                                          "rate":"5","volume":"60","pitch":"2"},True)

    def test_memory_and_voice(self):
        self.assertEqual(asyncio.run(self.provider.text_to_speak("测试",None)),b"audiomore")
        self.assertEqual(self.options,{"voice":"zh-CN-XiaoxiaoNeural","rate":"+5%","volume":"+60%","pitch":"+2Hz"})
        self.assertIn("api.msedgeservices.com",communicate.WSS_URL)
        self.assertEqual(constants.WSS_HEADERS["Sec-WebSocket-Protocol"],"synthesize")

    def test_file_atomic_and_failure(self):
        with tempfile.TemporaryDirectory() as directory:
            file=Path(directory)/"test.mp3"
            asyncio.run(self.provider.text_to_speak("测试",str(file)))
            self.assertEqual(file.read_bytes(),b"audiomore")
            self.failure=RuntimeError("network failure after a partial chunk")
            with self.assertRaises(RuntimeError): asyncio.run(self.provider.text_to_speak("测试",str(file)))
            self.assertEqual(file.read_bytes(),b"audiomore")
            self.assertEqual(list(Path(directory).iterdir()),[file])

    def test_empty_audio_rejected(self):
        self.chunks=[]
        with self.assertRaisesRegex(RuntimeError,"no audio"):
            asyncio.run(self.provider.text_to_speak("测试",None))
        with tempfile.TemporaryDirectory() as directory:
            file=Path(directory)/"empty.mp3"
            with self.assertRaises(RuntimeError): asyncio.run(self.provider.text_to_speak("测试",str(file)))
            self.assertFalse(file.exists())
            self.assertEqual(list(Path(directory).iterdir()),[])


if __name__ == "__main__":
    unittest.main(verbosity=2)
