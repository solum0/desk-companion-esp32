import asyncio
import hashlib
import json
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import AsyncMock

import aiohttp
from aiohttp import web
from aiohttp.test_utils import TestClient, TestServer

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from gateway import Credentials, Gateway, Session, Settings, PREFIX
from firmware import FirmwareCatalog

DEVICE = "11:22:33:44:55:66"
CLIENT = "12345678-1234-1234-1234-123456789abc"


class CredentialTests(unittest.TestCase):
    def test_random_ticket_and_expiry(self):
        store = Credentials(":memory:")
        self.addCleanup(store.db.close)
        route, token = store.issue(DEVICE, CLIENT, "upstream-secret")
        self.assertEqual(len(token), 43)
        self.assertEqual(store.verify(route, token)["client"], CLIENT)
        self.assertIsNone(store.verify(route, "wrong"))
        self.assertIsNone(store.by_token("wrong"))
        store.db.execute("UPDATE credentials SET expires=0")
        self.assertIsNone(store.verify(route, token))


class GatewayTests(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.backend_received = asyncio.Queue()
        self.activation = False

        async def ota(request):
            if self.activation:
                return web.json_response({"activation": {"code": "123456"}})
            return web.json_response({"server_time": {"timestamp": 1000},
                                      "websocket": {"url": "ws://unused/", "token": "original-token"}})

        async def backend(request):
            self.assertEqual(request.headers["Authorization"], "Bearer original-token")
            ws = web.WebSocketResponse()
            await ws.prepare(request)
            async for message in ws:
                if message.type == aiohttp.WSMsgType.TEXT:
                    data = json.loads(message.data)
                    await self.backend_received.put(data)
                    if data["type"] == "hello":
                        await ws.send_json({"type": "hello", "session_id": "session-1", "transport": "websocket"})
                    elif data["type"] == "listen":
                        await ws.send_json({"type": "tts", "state": "start"})
                        await ws.send_bytes(b"opus-test")
                        await ws.send_json({"type": "tts", "state": "stop"})
                elif message.type == aiohttp.WSMsgType.BINARY:
                    await self.backend_received.put(message.data)
            return ws

        async def user_info(request):
            if request.headers.get("Authorization") != "Bearer manager-test":
                return web.json_response({"code": 401})
            return web.json_response({"code": 0, "data": {"id": 1}})

        async def devices(request):
            if request.headers.get("Authorization") != "Bearer manager-test" or request.match_info["agent"] != "a" * 32:
                return web.json_response({"code": 403})
            return web.json_response({"code": 0, "data": [{"macAddress": DEVICE, "alias": "Desk"}]})

        app = web.Application()
        app.add_routes([web.post("/ota", ota), web.get("/ws", backend),
                        web.get("/user/info", user_info), web.get("/device/bind/{agent}", devices)])
        self.backend_server = TestServer(app)
        await self.backend_server.start_server()
        self.gateway = Gateway(Settings("https://example.test:9443", "mqtts://example.test:8884",
                                        str(self.backend_server.make_url("/ota")),
                                        str(self.backend_server.make_url("/ws")), "i" * 48, "s" * 48,
                                        database=":memory:",
                                        manager_url=str(self.backend_server.make_url("/")).rstrip("/")))
        self.published = asyncio.Queue()
        self.broker = AsyncMock()
        self.broker.publish.side_effect = lambda topic, payload, **kw: self.published.put_nowait(json.loads(payload))

        async def mock_broker():
            self.gateway.mqtt = self.broker
            await asyncio.Future()

        self.gateway.mqtt_loop = mock_broker
        self.client = TestClient(TestServer(self.gateway.create_app()))
        await self.client.start_server()
        await asyncio.sleep(0)

    async def asyncTearDown(self):
        await self.client.close()
        await self.backend_server.close()

    async def issue(self):
        response = await self.client.post("/xiaozhi/hybrid/ota/", json={},
                                          headers={"Device-Id": DEVICE, "Client-Id": CLIENT})
        self.assertEqual(response.status, 200)
        return await response.json()

    async def connect(self, config):
        return await self.client.ws_connect("/xiaozhi/hybrid/audio/", headers={
            "Device-Id": DEVICE, "Client-Id": CLIENT,
            "Authorization": "Bearer " + config["websocket"]["token"]})

    async def test_ota_mode_and_both_configs(self):
        config = await self.issue()
        self.assertEqual(config["transport_mode"], "mqtt_websocket")
        self.assertEqual(config["mqtt"]["password"], config["websocket"]["token"])
        self.assertTrue(config["websocket"]["url"].startswith("wss://"))
        self.assertNotIn("original-token", json.dumps(config))
        self.assertNotIn("udp", config)

    async def test_ota_result_authentication_and_idempotent_rollback(self):
        config = await self.issue()
        headers = {"Device-Id": DEVICE, "Client-Id": CLIENT,
                   "Authorization": "Bearer " + config["websocket"]["token"]}
        body = {"report_id": "123456789abcdef0", "target_version": "1.0.5", "previous_version": "1.0.4",
                "running_version": "1.0.5", "result": "self_test_failed", "reason": "Camera error",
                "board": "desk_companion_s3", "chip": "esp32s3"}
        url = "/xiaozhi/hybrid/firmware/result"
        response = await self.client.post(url, json=body, headers={**headers, "Device-Id": "00:00:00:00:00:00"})
        self.assertEqual(response.status, 401)
        response = await self.client.post(url, json={**body, "target_version": "invalid"}, headers=headers)
        self.assertEqual(response.status, 400)
        for data in [body, body, {**body, "running_version": "1.0.4", "result": "rolled_back"}, body]:
            response = await self.client.post(url, json=data, headers=headers)
            self.assertEqual(response.status, 204)
        rows = self.gateway.credentials.db.execute("SELECT * FROM ota_results").fetchall()
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["result"], "rolled_back")
        self.assertEqual(rows[0]["success"], 0)
        self.assertEqual(json.loads(rows[0]["payload"])["reason"], "Camera error")

    async def test_ota_success_result_requires_running_target(self):
        config = await self.issue()
        headers = {"Device-Id": DEVICE, "Client-Id": CLIENT,
                   "Authorization": "Bearer " + config["websocket"]["token"]}
        body = {"report_id": "123456789abcdef1", "target_version": "1.0.4", "previous_version": "1.0.3",
                "running_version": "1.0.3", "result": "success", "reason": "",
                "board": "desk_companion_s3", "chip": "esp32s3"}
        url = "/xiaozhi/hybrid/firmware/result"
        response = await self.client.post(url, json=body, headers=headers)
        self.assertEqual(response.status, 400)
        response = await self.client.post(url, json={**body, "running_version": "1.0.4"}, headers=headers)
        self.assertEqual(response.status, 204)
        self.assertEqual(self.gateway.credentials.db.execute("SELECT success FROM ota_results").fetchone()[0], 1)

    async def test_firmware_query_download_and_credentials_unchanged(self):
        config = await self.issue()
        token = config["websocket"]["token"]
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        root = Path(directory.name)
        image = b"firmware" * 40
        manifest = {"schema": 1, "version": "1.1.0", "board": "desk_companion_s3", "chip": "esp32s3",
                    "assets_version": 1, "size": len(image), "sha256": hashlib.sha256(image).hexdigest()}
        (root / "1.1.0.bin").write_bytes(image)
        (root / "current.json").write_text(json.dumps({"enabled": True, "devices": [DEVICE], "manifest": manifest}))
        self.gateway.firmware = FirmwareCatalog(root, "https://example.test:9443")
        query = "/xiaozhi/hybrid/firmware/check?board=desk_companion_s3&chip=esp32s3&assets_version=1&version=1.0.0"
        response = await self.client.get(query, headers={"Device-Id": DEVICE})
        self.assertEqual(response.status, 200)
        self.assertEqual((await response.json())["sha256"], manifest["sha256"])
        self.assertIsNotNone(self.gateway.credentials.by_token(token))
        self.assertEqual(self.gateway.credentials.db.execute("SELECT count(*) FROM credentials").fetchone()[0], 1)
        response = await self.client.get(query, headers={"Device-Id": "00:00:00:00:00:00"})
        self.assertEqual(response.status, 204)
        response = await self.client.get(query.replace("assets_version=1", "assets_version=invalid"))
        self.assertEqual(response.status, 400)
        response = await self.client.get("/xiaozhi/hybrid/firmware/1.1.0.bin")
        self.assertEqual(response.status, 200)
        self.assertEqual(int(response.headers["Content-Length"]), len(image))
        self.assertEqual(await response.read(), image)
        response = await self.client.get("/xiaozhi/hybrid/firmware/9.9.9.bin")
        self.assertEqual(response.status, 404)
        body = {"application": {"name": "esp32_xiaozhi_ai", "version": "1.0.0"},
                "board": {"type": "desk_companion_s3", "name": "esp32s3"},
                "ota": {"manifest_schema": 1, "assets_version": 1}}
        response = await self.client.post("/xiaozhi/hybrid/ota/", json=body,
                                          headers={"Device-Id": DEVICE, "Client-Id": CLIENT})
        self.assertEqual((await response.json())["firmware"]["version"], "1.1.0")
        self.activation = True
        response = await self.client.post("/xiaozhi/hybrid/ota/", json=body,
                                          headers={"Device-Id": DEVICE, "Client-Id": CLIENT})
        self.assertNotIn("firmware", await response.json())

    async def test_activation_passes_through(self):
        self.activation = True
        config = await self.issue()
        self.assertEqual(config, {"activation": {"code": "123456"}})
        self.assertEqual(self.gateway.credentials.db.execute("SELECT count(*) FROM credentials").fetchone()[0], 0)

    async def test_wrong_identity_is_rejected(self):
        config = await self.issue()
        with self.assertRaises(aiohttp.WSServerHandshakeError) as raised:
            await self.client.ws_connect("/xiaozhi/hybrid/audio/", headers={
                "Device-Id": "00:00:00:00:00:00", "Client-Id": CLIENT,
                "Authorization": "Bearer " + config["websocket"]["token"]})
        self.assertEqual(raised.exception.status, 401)

    async def test_broker_identity_and_acl(self):
        config = await self.issue()
        mqtt = config["mqtt"]
        headers = {"Authorization": "Bearer " + "i" * 48}
        data = {"username": mqtt["username"], "password": mqtt["password"], "clientid": mqtt["client_id"]}
        response = await self.client.post("/internal/mqtt/auth", json=data, headers=headers)
        self.assertEqual((await response.json())["result"], "allow")
        data["password"] = "wrong"
        response = await self.client.post("/internal/mqtt/auth", json=data, headers=headers)
        self.assertEqual((await response.json())["result"], "deny")
        for action, topic, retain, result in [
            ("publish", mqtt["publish_topic"], False, "allow"),
            ("subscribe", mqtt["subscribe_topic"], False, "allow"),
            ("publish", mqtt["subscribe_topic"], False, "deny"),
            ("subscribe", PREFIX + "/#", False, "deny"),
            ("publish", mqtt["publish_topic"], True, "deny"),
        ]:
            response = await self.client.post("/internal/mqtt/acl", headers=headers, json={
                "username": mqtt["username"], "clientid": mqtt["client_id"],
                "action": action, "topic": topic, "retain": retain})
            self.assertEqual((await response.json())["result"], result)
        response = await self.client.post("/internal/mqtt/auth", json=data)
        self.assertEqual(response.status, 403)

    async def test_two_channel_routing_order_and_duplicates(self):
        config = await self.issue()
        ws = await self.connect(config)
        marker = await ws.receive_bytes(timeout=2)
        self.assertEqual(marker[:4], b"XZ00")
        epoch = struct.unpack("!I", marker[4:])[0]
        session = self.gateway.sessions[config["mqtt"]["username"]]
        hello = {"type": "hello", "hybrid_epoch": epoch, "hybrid_seq": 1}
        session.controls.put_nowait(hello.copy())
        self.assertEqual((await asyncio.wait_for(self.backend_received.get(), 2))["transport"], "websocket")
        self.assertEqual((await asyncio.wait_for(self.published.get(), 2))["hybrid_seq"], 1)
        session.controls.put_nowait(hello.copy())  # MQTT QoS 1 重投不触发重复 hello。
        # 模拟音频先于 MQTT listen 到达，后端仍先看到 listen。
        await ws.send_bytes(b"XZ01" + struct.pack("!II", epoch, 3) + b"microphone")
        session.controls.put_nowait({"type": "listen", "hybrid_epoch": epoch, "hybrid_seq": 2})
        self.assertEqual((await asyncio.wait_for(self.backend_received.get(), 2))["type"], "listen")
        self.assertEqual(await asyncio.wait_for(self.backend_received.get(), 2), b"microphone")
        start = await asyncio.wait_for(self.published.get(), 2)
        audio = await ws.receive_bytes(timeout=2)
        stop = await asyncio.wait_for(self.published.get(), 2)
        self.assertEqual([start["hybrid_seq"], struct.unpack("!II", audio[4:12])[1], stop["hybrid_seq"]], [2, 3, 4])
        self.assertEqual(audio[12:], b"opus-test")
        session.controls.put_nowait({"type": "mcp", "hybrid_epoch": epoch, "hybrid_seq": 4, "payload": {"id": 1}})
        self.assertEqual((await asyncio.wait_for(self.backend_received.get(), 2))["type"], "mcp")
        await ws.close()
        await asyncio.sleep(0.05)
        self.assertFalse(self.gateway.sessions)

    async def test_websocket_text_rejected(self):
        config = await self.issue()
        ws = await self.connect(config)
        await ws.receive_bytes(timeout=2)
        await ws.send_str('{"type":"listen"}')
        message = await ws.receive(timeout=2)
        self.assertEqual(message.type, aiohttp.WSMsgType.CLOSE)
        self.assertEqual(message.data, 1003)
        await ws.close()

    async def test_reconnect_gets_new_epoch(self):
        config = await self.issue()
        first = await self.connect(config)
        epoch1 = (await first.receive_bytes(timeout=2))[4:]
        await first.close()
        second = await self.connect(config)
        epoch2 = (await second.receive_bytes(timeout=2))[4:]
        self.assertNotEqual(epoch1, epoch2)
        await second.close()

    async def test_monitor_ownership_and_media_routing(self):
        config = await self.issue()
        device = await self.connect(config)
        epoch = struct.unpack("!I", (await device.receive_bytes(timeout=2))[4:])[0]
        route = config["mqtt"]["username"]
        session = self.gateway.sessions[route]
        session.controls.put_nowait({"type": "hello", "hybrid_epoch": epoch, "hybrid_seq": 1})
        await asyncio.wait_for(self.backend_received.get(), 2)
        await asyncio.wait_for(self.published.get(), 2)
        origin = {"Origin": "https://example.test", "Authorization": "Bearer manager-test"}
        response = await self.client.get("/monitor/api/devices?agentId=" + "a" * 32,
                                         headers={"Origin": "https://example.test"})
        self.assertEqual(response.status, 401)
        response = await self.client.get("/monitor/api/devices?agentId=" + "a" * 32, headers=origin)
        self.assertEqual((await response.json())["devices"][0]["online"], True)
        response = await self.client.post("/monitor/api/ticket", json={"agentId": "a" * 32,
                                  "deviceId": "ff:ff:ff:ff:ff:ff"}, headers=origin)
        self.assertEqual(response.status, 403)
        response = await self.client.post("/monitor/api/ticket", json={"agentId": "a" * 32,
                                  "deviceId": DEVICE}, headers=origin)
        ticket = (await response.json())["ticket"]
        monitor = await self.client.ws_connect("/monitor/api/ws?ticket=" + ticket,
                                               headers={"Origin": "https://example.test"})
        self.assertEqual((await asyncio.wait_for(self.published.get(), 2))["op"], "start")
        video_headers = {"Device-Id": DEVICE, "Client-Id": CLIENT,
                         "Authorization": "Bearer " + config["websocket"]["token"],
                         "Hybrid-Epoch": str(epoch)}
        for changed, expected in [({"Authorization": "Bearer wrong"}, 401),
                                  ({"Device-Id": "00:00:00:00:00:00"}, 401),
                                  ({"Client-Id": "wrong"}, 401),
                                  ({"Hybrid-Epoch": str(epoch + 1)}, 409)]:
            with self.assertRaises(aiohttp.WSServerHandshakeError) as raised:
                await self.client.ws_connect("/xiaozhi/hybrid/video/", headers=video_headers | changed)
            self.assertEqual(raised.exception.status, expected)
        video = await self.client.ws_connect("/xiaozhi/hybrid/video/", headers=video_headers)
        self.assertEqual(await video.receive_bytes(timeout=2), b"XZV0" + struct.pack("!I", epoch))
        with self.assertRaises(aiohttp.WSServerHandshakeError) as raised:
            await self.client.ws_connect("/xiaozhi/hybrid/video/", headers=video_headers)
        self.assertEqual(raised.exception.status, 409)
        session.controls.put_nowait({"type": "monitor", "op": "ready",
                                     "hybrid_epoch": epoch, "hybrid_seq": 2})
        self.assertEqual((await monitor.receive_json(timeout=2))["state"], "ready")
        # 通过真实设备 WebSocket 验证 4 KB 分片，覆盖网关消息大小限制。
        jpeg = b"\xff\xd8" + b"pixels" * 1000 + b"\xff\xd9"
        halfway = 4000
        for index, chunk in [(0, jpeg[:halfway]), (1, jpeg[halfway:])]:
            await video.send_bytes(b"MJF0" + struct.pack("!IHH", 9, index, 2) + chunk)
        self.assertEqual(await monitor.receive_bytes(timeout=2), b"F" + jpeg)
        # 视频不消耗音频序号；下一包音频仍从 ready 后的 3 开始。
        await device.send_bytes(b"XZ01" + struct.pack("!II", epoch, 3) + b"MUA0microphone-opus")
        self.assertEqual(await monitor.receive_bytes(timeout=2), b"A" + b"microphone-opus")
        await monitor.send_bytes(b"A" + b"speaker-opus")
        self.assertEqual((await device.receive_bytes(timeout=2))[12:], b"MDA0speaker-opus")
        await monitor.close()
        await asyncio.sleep(0.05)
        self.assertIsNone(session.monitor)
        self.assertIsNone(session.monitor_video_queue)
        self.assertEqual((await asyncio.wait_for(self.published.get(), 2))["op"], "stop")
        self.assertEqual((await video.receive(timeout=2)).type, aiohttp.WSMsgType.CLOSE)
        await video.close()
        self.assertIsNone(session.video)
        await device.close()

    async def open_monitor_video(self):
        config = await self.issue()
        device = await self.connect(config)
        epoch = struct.unpack("!I", (await device.receive_bytes(timeout=2))[4:])[0]
        session = self.gateway.sessions[config["mqtt"]["username"]]
        session.controls.put_nowait({"type": "hello", "hybrid_epoch": epoch, "hybrid_seq": 1})
        await asyncio.wait_for(self.backend_received.get(), 2)
        await asyncio.wait_for(self.published.get(), 2)
        headers = {"Origin": "https://example.test", "Authorization": "Bearer manager-test"}
        response = await self.client.post("/monitor/api/ticket", headers=headers,
                    json={"agentId": "a" * 32, "deviceId": DEVICE})
        ticket = (await response.json())["ticket"]
        monitor = await self.client.ws_connect("/monitor/api/ws?ticket=" + ticket, headers=headers)
        await asyncio.wait_for(self.published.get(), 2)
        video = await self.client.ws_connect("/xiaozhi/hybrid/video/", headers={
            "Device-Id": DEVICE, "Client-Id": CLIENT, "Hybrid-Epoch": str(epoch),
            "Authorization": "Bearer " + config["websocket"]["token"]})
        await video.receive_bytes(timeout=2)
        session.controls.put_nowait({"type": "monitor", "op": "ready",
                                     "hybrid_epoch": epoch, "hybrid_seq": 2})
        await monitor.receive_json(timeout=2)
        return device, video, monitor, session, epoch

    async def test_video_disconnect_stops_monitor_but_keeps_audio(self):
        device, video, monitor, session, epoch = await self.open_monitor_video()
        await video.close()
        self.assertEqual((await monitor.receive_json(timeout=2))["state"], "error")
        await monitor.close()
        self.assertEqual((await asyncio.wait_for(self.published.get(), 2))["op"], "stop")
        self.assertFalse(device.closed)
        self.assertIsNone(session.video)
        await device.send_bytes(b"XZ01" + struct.pack("!II", epoch, 3) + b"voice-after-monitor")
        self.assertEqual(await asyncio.wait_for(self.backend_received.get(), 2), b"voice-after-monitor")
        await device.close()

    async def test_slow_browser_keeps_device_video_and_audio_unblocked(self):
        monitor = AsyncMock()
        monitor.closed = False
        session = Session({"device": DEVICE}, AsyncMock(), AsyncMock(),
                          monitor=monitor, monitor_active=True,
                          monitor_video_queue=asyncio.Queue(maxsize=1))
        blocked = asyncio.Event()
        release = asyncio.Event()
        sent = asyncio.Queue()

        async def send(data):
            if data.startswith(b"F") and not blocked.is_set():
                blocked.set()
                await release.wait()
            sent.put_nowait(data)

        monitor.send_bytes.side_effect = send
        worker = asyncio.create_task(self.gateway.monitor_video_sender(
            session, monitor, session.monitor_video_queue))
        try:
            images = [b"\xff\xd8" + bytes([index]) + b"\xff\xd9" for index in range(3)]
            await self.gateway.monitor_uplink(session, b"MJF0" + struct.pack("!IHH", 1, 0, 1) + images[0])
            await asyncio.wait_for(blocked.wait(), 1)
            for index in (1, 2):
                await asyncio.wait_for(self.gateway.monitor_uplink(
                    session, b"MJF0" + struct.pack("!IHH", index + 1, 0, 1) + images[index]), 0.2)
            self.assertEqual(session.monitor_video_queue.qsize(), 1)
            await self.gateway.monitor_uplink(session, b"MUA0mic")
            self.assertEqual(await asyncio.wait_for(sent.get(), 1), b"Amic")
            release.set()
            self.assertEqual(await asyncio.wait_for(sent.get(), 1), b"F" + images[0])
            self.assertEqual(await asyncio.wait_for(sent.get(), 1), b"F" + images[2])
            monitor.close.assert_not_called()
        finally:
            worker.cancel()
            with self.assertRaises(asyncio.CancelledError):
                await worker

    async def test_stalled_browser_is_closed_without_unbounded_video_queue(self):
        monitor = AsyncMock()
        monitor.closed = False
        session = Session({"device": DEVICE}, AsyncMock(), AsyncMock())
        queue = asyncio.Queue(maxsize=1)
        queue.put_nowait(b"\xff\xd8pixels\xff\xd9")

        async def stalled(data):
            await asyncio.Future()

        monitor.send_bytes.side_effect = stalled
        await asyncio.wait_for(self.gateway.monitor_video_sender(session, monitor, queue), 3)
        monitor.close.assert_awaited_once_with(code=1011, message=b"Monitor receiver stalled")

    async def test_video_rejects_audio_and_cleans_up_on_audio_disconnect(self):
        device, video, monitor, session, epoch = await self.open_monitor_video()
        await video.send_bytes(b"MUA0not-video")
        closed = await video.receive(timeout=2)
        self.assertEqual((closed.type, closed.data), (aiohttp.WSMsgType.CLOSE, 1008))
        await video.close()
        self.assertEqual((await monitor.receive_json(timeout=2))["state"], "error")
        await monitor.close()
        await device.close()
        device, video, monitor, session, epoch = await self.open_monitor_video()
        await device.close()
        self.assertEqual((await monitor.receive(timeout=2)).type, aiohttp.WSMsgType.CLOSE)
        self.assertEqual((await video.receive(timeout=2)).type, aiohttp.WSMsgType.CLOSE)
        await monitor.close()
        await video.close()
        await asyncio.sleep(0.05)
        self.assertIsNone(session.video)
        self.assertFalse(self.gateway.sessions)

    async def test_upstream_idle_close_keeps_monitor_media_until_stop(self):
        device, video, monitor, session, epoch = await self.open_monitor_video()
        await session.upstream.close()
        await asyncio.sleep(0.15)
        self.assertIn(session.credential["route"], self.gateway.sessions)
        self.assertFalse(session.audio.closed)
        jpeg = b"\xff\xd8pixels\xff\xd9"
        await video.send_bytes(b"MJF0" + struct.pack("!IHH", 1, 0, 1) + jpeg)
        self.assertEqual(await monitor.receive_bytes(timeout=2), b"F" + jpeg)
        await device.send_bytes(b"XZ01" + struct.pack("!II", epoch, 3) + b"MUA0mic")
        self.assertEqual(await monitor.receive_bytes(timeout=2), b"Amic")
        await monitor.send_bytes(b"Aspeaker")
        self.assertEqual((await device.receive_bytes(timeout=2))[12:], b"MDA0speaker")
        await monitor.close()
        self.assertEqual((await asyncio.wait_for(self.published.get(), 2))["op"], "stop")
        self.assertEqual((await video.receive(timeout=2)).type, aiohttp.WSMsgType.CLOSE)
        await video.close()
        self.assertEqual((await device.receive(timeout=2)).type, aiohttp.WSMsgType.CLOSE)
        await device.close()


if __name__ == "__main__":
    unittest.main()
