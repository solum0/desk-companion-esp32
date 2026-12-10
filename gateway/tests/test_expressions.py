import asyncio
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import AsyncMock

import aiohttp
from aiohttp import web
from aiohttp.test_utils import TestClient, TestServer

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from expressions import DEFAULT, validate
from gateway import Gateway, Session, Settings

DEVICE = '11:22:33:44:55:66'
HEADERS = {'Authorization': 'Bearer admin-test', 'Origin': 'https://example.test'}


class ExpressionsTests(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        async def user(request):
            auth = request.headers.get('Authorization')
            if auth not in ['Bearer admin-test', 'Bearer member-test']:
                return web.json_response({'code': 401})
            return web.json_response({'code': 0, 'data': {'superAdmin': int(auth == 'Bearer admin-test')}})
        manager = web.Application()
        manager.router.add_get('/user/info', user)
        self.manager = TestServer(manager)
        await self.manager.start_server()
        self.gateway = Gateway(Settings('https://example.test', 'mqtts://example.test', '', '',
                                        'i'*48, 's'*48, database=':memory:',
                                        manager_url=str(self.manager.make_url('/')).rstrip('/')))
        self.directory = tempfile.TemporaryDirectory()
        self.gateway.expressions.path = Path(self.directory.name)/'emotion-policy.json'
        self.gateway.http = aiohttp.ClientSession()
        self.gateway.mqtt = AsyncMock()
        self.route, _ = self.gateway.credentials.issue(DEVICE, 'client', 'upstream')
        self.session = Session(self.gateway.credentials.by_route(self.route), None, None,
                               hello_complete=True, expression_config=True)
        self.gateway.sessions[self.route] = self.session
        app = self.gateway.create_app()
        app.cleanup_ctx.clear()
        self.client = TestClient(TestServer(app))
        await self.client.start_server()

    async def asyncTearDown(self):
        await self.client.close()
        await self.gateway.http.close()
        await self.manager.close()
        self.gateway.credentials.db.close()
        self.directory.cleanup()

    async def save(self, config=None, revision=1, headers=HEADERS):
        return await self.client.put('/expressions/api/config', json={'config': config or DEFAULT, 'revision': revision}, headers=headers)

    async def test_admin_required_and_origin_checked(self):
        for auth, status in [('',401), ('Bearer expired',401), ('Bearer member-test',403)]:
            r = await self.client.get('/expressions/api/config', headers={'Authorization':auth})
            self.assertEqual(r.status,status)
        for origin in ['', 'https://evil.test']:
            r = await self.save(headers={**HEADERS,'Origin':origin})
            self.assertEqual(r.status,403)
        self.assertFalse(self.gateway.expressions.path.exists())

    async def test_persist_push_ack_and_conflict(self):
        config = {**DEFAULT, 'allowed':['sad','happy'], 'default':'sad', 'listening':'cool', 'speaking':'loving'}
        r = await self.save(config)
        self.assertEqual(r.status,200)
        value = await r.json()
        self.assertFalse(value['devices'][0]['confirmed'])
        self.assertEqual(json.loads(self.gateway.expressions.path.read_text())['default'],'sad')
        args = self.gateway.mqtt.publish.call_args
        payload = json.loads(args.args[1])
        self.assertEqual(payload['revision'],2)
        self.assertEqual(payload['hybrid_seq'],1)
        self.assertNotIn('allowed',payload)
        self.assertFalse(args.kwargs['retain'])
        self.gateway.expressions.receive(self.session,{'op':'applied','revision':1})
        self.assertFalse(self.gateway.expressions.state()['devices'][0]['confirmed'])
        self.gateway.expressions.receive(self.session,{'op':'applied','revision':2})
        self.assertTrue(self.gateway.expressions.state()['devices'][0]['confirmed'])
        self.assertEqual((await self.save(config)).status,409)
        # 重连清除上次回执，只有本次收到的设备应用回执可确认。
        await self.gateway.expressions.push(self.session)
        self.assertFalse(self.gateway.expressions.state()['devices'][0]['confirmed'])

    async def test_invalid_inputs_do_not_mutate(self):
        for config in [{**DEFAULT,'allowed':[]},{**DEFAULT,'default':'../secret'},
                       {**DEFAULT,'allowed':['happy']},{**DEFAULT,'thinking':'invalid'},
                       {**DEFAULT,'enabled':'true'},{**DEFAULT,'allowed':['neutral','neutral']}]:
            self.assertEqual((await self.save(config)).status,400)
        r = await self.client.put('/expressions/api/config',json=[],headers=HEADERS)
        self.assertEqual(r.status,400)
        self.assertFalse(self.gateway.expressions.path.exists())
        self.gateway.mqtt.publish.assert_not_called()

    async def test_offline_saved_and_unsupported_skipped(self):
        self.session.expression_config=False
        self.assertEqual((await self.save()).status,200)
        self.gateway.mqtt.publish.assert_not_called()
        self.gateway.sessions.clear()
        self.assertEqual((await self.save(revision=2)).status,200)
        self.assertFalse(self.gateway.expressions.state()['devices'][0]['online'])

    async def test_ack_consumed_without_forwarding_to_llm(self):
        task=asyncio.create_task(self.gateway.control_uplink(self.session))
        try:
            self.session.controls.put_nowait({'type':'expression','op':'applied','revision':1,
                                             'hybrid_epoch':self.session.epoch,'hybrid_seq':1})
            for _ in range(10):
                if self.gateway.expressions.confirmed:
                    break
                await asyncio.sleep(.01)
            self.assertEqual(self.gateway.expressions.confirmed,{DEVICE:1})
        finally:
            task.cancel()
            await asyncio.gather(task,return_exceptions=True)


if __name__ == '__main__':
    unittest.main()
