"""只监听本机的 UI 验证服务；示例登录和音频与生产环境完全独立。"""
import asyncio
import importlib.util
import io
import os
import shutil
import tempfile
import wave
from pathlib import Path

from aiohttp import web

source = Path(__file__).parents[1]
spec = importlib.util.spec_from_file_location("music_library_ui", source / "app.py")
library = importlib.util.module_from_spec(spec)
spec.loader.exec_module(library)

import sys
sys.path.insert(0, str(Path(__file__).parent))
import fixture_jpeg  # noqa: E402  本地夹具画面，不进入生产镜像

library.FIXTURE_JPEG = fixture_jpeg.monitor_fixture_jpeg()


async def main():
    os.environ["PUBLIC_ORIGIN"] = "http://127.0.0.1:18090"
    with tempfile.TemporaryDirectory(prefix="music-library-ui-") as folder:
        root = Path(folder)
        library.ROOT = root / "music"
        library.ROOT.mkdir()
        library.STATIC = root / "static"
        shutil.copytree(source / "static", library.STATIC)
        javascript = (library.STATIC / "library.js").read_text(encoding="utf-8")
        javascript = javascript.replace("localStorage.getItem('token') || ''", "localStorage.getItem('token') || 'demo-admin'")
        (library.STATIC / "library.js").write_text(javascript, encoding="utf-8")
        monitor = (library.STATIC / "monitor.js").read_text(encoding="utf-8")
        monitor = monitor.replace("localStorage.getItem('token') || ''", "localStorage.getItem('token') || 'demo-admin'")
        (library.STATIC / "monitor.js").write_text(monitor, encoding="utf-8")
        for name in ["一念千年_国风版.wav", "中秋月.wav", "廉波老矣，尚能饭否.wav"]:
            with wave.open(str(library.ROOT / name), "wb") as output:
                output.setnchannels(1); output.setsampwidth(2); output.setframerate(16000)
                output.writeframes(b"\0\0" * 16000)
        reference = source.parents[1] / "tmp" / "music-preview-reference.mp3"
        if reference.is_file():
            shutil.copy2(reference, library.ROOT / "周杰伦 - 好久不见 [qmms2].mp3")

        async def mock_auth(request):
            return web.json_response({"code": 0, "data": {"id": 1, "superAdmin": 1}})

        auth = web.Application()
        auth.router.add_get("/user/info", mock_auth)
        auth_runner = web.AppRunner(auth)
        await auth_runner.setup()
        await web.TCPSite(auth_runner, "127.0.0.1", 18091).start()
        library.UPSTREAM = "http://127.0.0.1:18091"
        # 真实格式验证由容器隔离测试覆盖，此 fixture 专用于 Windows 浏览器 UI。
        async def fixture_probe(path, suffix):
            with wave.open(str(path), "rb") as audio:
                if audio.getnframes() == 0:
                    raise ValueError("音频为空")
        library.probe = fixture_probe
        app = library.create_app()
        async def role(request):
            return web.json_response({"code": 0, "data": {"agentName": "xiaozhi", "functions": [{"pluginId": "SYSTEM_PLUGIN_MUSIC"}]}})
        app.router.add_get("/xiaozhi/agent/{id}", role)
        # 监控夹具：模拟网关下发设备列表、票据与 WebSocket 状态/画面/音频。
        # 只验证网页侧解析与渲染，不接触生产网关。
        async def monitor_devices(request):
            return web.json_response({"devices": [{"id": "aa:bb:cc:dd:ee:ff", "name": "test-device", "online": True}]})
        async def monitor_ticket(request):
            return web.json_response({"ticket": "fixture-ticket"})
        async def monitor_ws(request):
            ws = web.WebSocketResponse()
            await ws.prepare(request)
            await ws.send_json({"type": "status", "state": "ready"})
            try:
                # 每 200 ms 突发四帧，验证实际浏览器解码后的播放节奏。
                for _ in range(600):
                    for _ in range(4):
                        await ws.send_bytes(b"F" + library.FIXTURE_JPEG)
                    await asyncio.sleep(0.2)
                    if ws.closed:
                        break
            except ConnectionResetError:
                pass
            finally:
                await ws.close()
            return ws
        app.router.add_get("/monitor/api/devices", monitor_devices)
        app.router.add_post("/monitor/api/ticket", monitor_ticket)
        app.router.add_get("/monitor/api/ws", monitor_ws)
        runner = web.AppRunner(app)
        await runner.setup()
        await web.TCPSite(runner, "127.0.0.1", 18090).start()
        print("UI fixture: http://127.0.0.1:18090/music-library/", flush=True)
        try:
            await asyncio.Event().wait()
        finally:
            await runner.cleanup(); await auth_runner.cleanup()


if __name__ == "__main__":
    asyncio.run(main())
