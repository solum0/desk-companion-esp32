import asyncio
import json
import sys
import unittest
from pathlib import Path
from unittest.mock import AsyncMock

from aiohttp import web
from aiohttp.test_utils import TestClient, TestServer

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from gateway import Gateway, Settings, Session
from lights import PREFIX, TOOLS

SPEAKER = "02:00:00:00:00:01"
LIGHT = "02:00:00:00:00:02"
OTHER = "11:22:33:44:55:66"
AGENT = "a" * 32
IDENTITY = "light_020000000002"


class LightTests(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.gateway = Gateway(Settings("https://example.test:9443", "mqtts://example.test:8884",
            "http://unused", "ws://unused", "i" * 48, "s" * 48, database=":memory:"))
        self.lights = self.gateway.lights
        self.lights.register(LIGHT, "p" * 48, "claim-code-1234", SPEAKER, "灯")
        self.gateway.mqtt = AsyncMock()
        self.lights.online.add(LIGHT)
        self.state = {"on": False, "blink": False, "hardware_status": 0}

        async def published(topic, payload, **kwargs):
            data = json.loads(payload)
            if data["name"] == "set_led":
                self.state["on"] = data["arguments"]["on"]
            self.lights.receive(f"{PREFIX}/{IDENTITY}/state", json.dumps({
                "id": data["id"], "ok": True, "result": json.dumps(self.state)}).encode())
        self.gateway.mqtt.publish.side_effect = published

    async def asyncTearDown(self):
        self.gateway.credentials.db.close()

    async def test_confirmation_and_isolation(self):
        result = await self.lights.command(SPEAKER, "灯", True)
        self.assertTrue(result["confirmed"])
        self.assertTrue(result["state"]["on"])
        self.assertFalse((await self.lights.command(SPEAKER, LIGHT, False))["state"]["on"])
        with self.assertRaises(ValueError):
            await self.lights.command(OTHER, LIGHT, True)
        self.lights.online.clear()
        with self.assertRaises(ConnectionError):
            await self.lights.command(SPEAKER, LIGHT, True)

    async def test_failed_hardware_and_wrong_correlation(self):
        self.state["hardware_status"] = -1
        with self.assertRaises(RuntimeError):
            await self.lights.command(SPEAKER, LIGHT, True)
        future = asyncio.get_running_loop().create_future()
        self.lights.pending[(LIGHT, "expected")] = future
        self.lights.receive(f"{PREFIX}/{IDENTITY}/state", b'{"id":"old","ok":true,"result":"{}"}')
        self.assertFalse(future.done())
        self.lights.pending.clear()
        future.cancel()

    async def test_credentials_and_topic_acl(self):
        credentials = {"username": IDENTITY, "clientid": IDENTITY, "password": "p" * 48}
        self.assertTrue(self.lights.authenticated(credentials))
        self.assertFalse(self.lights.authenticated({**credentials, "password": "wrong"}))
        self.assertFalse(self.lights.authenticated({**credentials, "clientid": "other"}))
        for action, suffix, retain, allowed in [("subscribe", "set", False, True),
                ("publish", "state", False, True), ("publish", "state", True, False),
                ("publish", "availability", True, True), ("publish", "set", False, False)]:
            self.assertEqual(self.lights.authorized({**credentials, "action": action,
                "topic": f"{PREFIX}/{IDENTITY}/{suffix}", "retain": retain}), allowed)
        self.assertFalse(self.lights.authorized({**credentials, "action": "subscribe", "topic": PREFIX + "/#"}))

    async def test_virtual_mcp_discovery_and_execution(self):
        session = Session({"device": SPEAKER}, AsyncMock(), AsyncMock())
        self.assertFalse(await self.lights.mcp(session, {"payload": {"id": 2, "method": "tools/list"}}))
        response = {"payload": {"id": 2, "result": {"tools": [{"name": "existing"}]}}}
        self.lights.augment_tools(session, response)
        self.assertEqual([v["name"] for v in response["payload"]["result"]["tools"]], ["existing", *[v["name"] for v in TOOLS]])
        self.assertTrue(await self.lights.mcp(session, {"payload": {"id": 10, "method": "tools/call",
            "params": {"name": "self.lights.set_power", "arguments": {"on": True}}}}))
        await asyncio.gather(*session.light_tasks)
        result = json.loads(session.upstream.send_str.call_args[0][0])["payload"]
        self.assertEqual(result["id"], 10)
        self.assertFalse(result["result"]["isError"])
        self.assertTrue(json.loads(result["result"]["content"][0]["text"])["state"]["on"])

    async def test_bind_page_scope_and_claim(self):
        async def authorized(request, agent):
            if request.headers.get("Authorization") != "Bearer valid" or agent != AGENT:
                raise web.HTTPForbidden()
            return [{"macAddress": SPEAKER}]
        self.gateway.monitor_authorized_devices = authorized
        app = self.gateway.create_app()
        app.cleanup_ctx.clear()
        client = TestClient(TestServer(app))
        await client.start_server()
        try:
            base = {"agentId": AGENT, "speaker": SPEAKER, "mac": LIGHT}
            headers = {"Authorization": "Bearer valid", "Origin": "https://example.test"}
            r = await client.get("/lights/api/devices", params={"agentId": AGENT, "speaker": SPEAKER}, headers=headers)
            self.assertEqual(r.status, 200)
            self.assertNotIn("digest", await r.text())
            r = await client.post("/lights/api/control", json={**base, "on": True}, headers=headers)
            self.assertEqual(r.status, 200)
            r = await client.post("/lights/api/control", json={**base, "speaker": OTHER, "on": True}, headers=headers)
            self.assertEqual(r.status, 403)
            r = await client.post("/lights/api/unbind", json=base, headers=headers)
            self.assertEqual(r.status, 200)
            r = await client.post("/lights/api/bind", json={**base, "name": "卧室灯", "claim": "wrong"}, headers=headers)
            self.assertEqual(r.status, 403)
            r = await client.post("/lights/api/bind", json={**base, "name": "卧室灯", "claim": "claim-code-1234"}, headers=headers)
            self.assertEqual(r.status, 200)
            self.assertEqual(self.lights.lookup(LIGHT)["name"], "卧室灯")
            r = await client.post("/lights/api/unbind", json=base, headers={**headers, "Origin": "https://evil.test"})
            self.assertEqual(r.status, 403)
        finally:
            await client.close()
