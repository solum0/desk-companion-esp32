"""仅测试网页/后端；全部设备、镜像、管理服务与发布目录均为隔离夹具。"""
import asyncio
import json
import io
from functools import reduce
from operator import xor
import struct
import sys
import tempfile
import time
import unittest
from pathlib import Path

import aiohttp
from aiohttp import web
from aiohttp.test_utils import TestClient, TestServer

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from gateway import Gateway, Settings
from firmware import FirmwareCatalog
from firmware_admin import image_manifest, atomic_json

DEVICE = '11:22:33:44:55:66'
SECOND = '11:22:33:44:55:77'
UNKNOWN = '11:22:33:44:55:88'
HEADERS = {'Authorization': 'Bearer admin-test', 'Origin': 'https://example.test'}


def image(version='1.0.7'):
    data = bytearray(320)
    data[0] = 0xe9
    data[1] = 1
    struct.pack_into('<II', data, 24, 0x3c000020, 272)
    struct.pack_into('<H', data, 12, 9)
    struct.pack_into('<I', data, 32, 0xabcd5432)
    data[48:48 + len(version)] = version.encode()
    data[80:80 + len('esp32_xiaozhi_ai')] = b'esp32_xiaozhi_ai'
    data[319] = reduce(xor, data[32:304], 0xef)
    return bytes(data)


def manager_app():
    async def user(request):
        auth = request.headers.get('Authorization')
        if auth not in ('Bearer admin-test', 'Bearer member-test'):
            return web.json_response({'code': 401})
        return web.json_response({'code': 0, 'data': {'id': 1, 'superAdmin': int(auth == 'Bearer admin-test')}})

    async def agents(request):
        return web.json_response({'code': 0, 'data': [{'id': 'a' * 32, 'agentName': '桌面助手'}]})

    async def devices(request):
        return web.json_response({'code': 0, 'data': [
            {'macAddress': DEVICE, 'alias': '书房小智', 'appVersion': '1.0.6'},
            {'macAddress': SECOND, 'alias': '客厅小智', 'appVersion': '1.0.6'},
            {'macAddress': UNKNOWN, 'alias': '其他板型', 'appVersion': '1.0.6'}]})
    app = web.Application()
    app.add_routes([web.get('/user/info', user), web.get('/agent/list', agents), web.get('/device/bind/{agent}', devices)])
    return app


class AdminTests(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)
        self.manager = TestServer(manager_app())
        await self.manager.start_server()
        self.gateway = Gateway(Settings('https://example.test:9443', 'mqtts://unused', 'unused', 'unused',
                                        'i' * 48, 's' * 48, database=':memory:',
                                        manager_url=str(self.manager.make_url('/')).rstrip('/')))
        self.gateway.firmware = FirmwareCatalog(self.root, 'https://example.test:9443')
        self.gateway.http = aiohttp.ClientSession()
        for device in (DEVICE, SECOND):
            self.gateway.firmware_admin.remember(device, '1.0.6')
        app = self.gateway.create_app()
        app.cleanup_ctx.clear()
        self.client = TestClient(TestServer(app))
        await self.client.start_server()

    async def asyncTearDown(self):
        await self.client.close()
        await self.gateway.http.close()
        self.gateway.credentials.db.close()
        await self.manager.close()

    async def upload(self, binary=None, headers=HEADERS):
        form = aiohttp.FormData()
        form.add_field('file', io.BytesIO(image() if binary is None else binary), filename='firmware.bin', content_type='application/octet-stream')
        form.add_field('note', '修复显示问题')
        return await self.client.post('/firmware/api/upload', data=form, headers=headers)

    async def publish(self, version='1.0.7', devices=None):
        return await self.client.post('/firmware/api/publish', json={'version': version, 'devices': devices or [DEVICE]}, headers=HEADERS)

    async def state(self):
        response = await self.client.get('/firmware/api/state', headers=HEADERS)
        self.assertEqual(response.status, 200, await response.text())
        return await response.json()

    async def test_admin_session_required_for_reads_and_uploads(self):
        for headers, expected in [({}, 401), ({**HEADERS, 'Authorization': 'Bearer expired'}, 401),
                                  ({**HEADERS, 'Authorization': 'Bearer member-test'}, 403)]:
            response = await self.client.get('/firmware/api/state', headers=headers)
            self.assertEqual(response.status, expected)
            response = await self.upload(headers=headers)
            self.assertEqual(response.status, expected)
        self.assertFalse((self.root / 'current.json').exists())

    async def test_origin_required_for_mutations(self):
        for headers in ({'Authorization': 'Bearer admin-test'}, {**HEADERS, 'Origin': 'https://evil.test'}):
            response = await self.upload(headers=headers)
            self.assertEqual(response.status, 403)

    async def test_upload_saves_without_publishing_and_keeps_note(self):
        response = await self.upload()
        self.assertEqual(response.status, 201, await response.text())
        self.assertFalse((self.root / 'current.json').exists())
        data = await self.state()
        self.assertEqual(data['releases'][0]['version'], '1.0.7')
        self.assertEqual(data['releases'][0]['note'], '修复显示问题')
        self.assertIsNone(self.gateway.firmware.select(DEVICE, 'desk_companion_s3', 'esp32s3', 1, '1.0.6'))

    async def test_invalid_and_oversize_image_rejected(self):
        for binary in (b'bad', image().replace(b'esp32_xiaozhi_ai', b'esp32_wrong_app'), image() + b'x' * (6 * 1024 * 1024)):
            response = await self.upload(binary)
            self.assertIn(response.status, (400, 413))
        self.assertFalse(list(self.root.glob('*.bin')))

    async def test_version_content_is_immutable(self):
        self.assertEqual((await self.upload()).status, 201)
        self.assertEqual((await self.upload()).status, 200)
        altered = bytearray(image()); altered[200] ^= 1; altered[319] ^= 1
        response = await self.upload(bytes(altered))
        self.assertEqual(response.status, 409)
        self.assertEqual((self.root / '1.0.7.bin').read_bytes(), image())

    async def test_publish_scope_and_version_validation(self):
        await self.upload()
        for device, expected in [('00:00:00:00:00:00', 403), (UNKNOWN, 400)]:
            self.assertEqual((await self.publish(devices=[device])).status, expected)
        self.assertEqual((await self.publish('9.0.0')).status, 400)
        await self.upload(image('1.0.6'))
        self.assertEqual((await self.publish('1.0.6')).status, 400)
        self.assertFalse((self.root / 'current.json').exists())

    async def test_publish_only_selected_device_and_waiting_is_not_success(self):
        await self.upload()
        response = await self.publish()
        self.assertEqual(response.status, 201, await response.text())
        self.assertIsNotNone(self.gateway.firmware.select(DEVICE, 'desk_companion_s3', 'esp32s3', 1, '1.0.6'))
        self.assertIsNone(self.gateway.firmware.select(SECOND, 'desk_companion_s3', 'esp32s3', 1, '1.0.6'))
        data = await self.state()
        self.assertEqual(data['publications'][0]['targets'][0]['status'], 'waiting')

    async def test_separate_device_versions_preserve_legacy_and_withdraw(self):
        (self.root / '1.0.6.bin').write_bytes(image('1.0.6'))
        atomic_json(self.root / 'current.json', {'enabled': True, 'devices': [SECOND], 'manifest': image_manifest(image('1.0.6'))})
        await self.upload()
        await self.publish()
        self.assertEqual(self.gateway.firmware.select(SECOND, 'desk_companion_s3', 'esp32s3', 1, '1.0.5')['version'], '1.0.6')
        await self.upload(image('1.0.8'))
        response = await self.publish('1.0.8', [SECOND])
        ident = (await response.json())['publication']['id']
        self.assertEqual(self.gateway.firmware.select(DEVICE, 'desk_companion_s3', 'esp32s3', 1, '1.0.6')['version'], '1.0.7')
        self.assertEqual(self.gateway.firmware.select(SECOND, 'desk_companion_s3', 'esp32s3', 1, '1.0.6')['version'], '1.0.8')
        response = await self.client.post('/firmware/api/withdraw', json={'id': ident}, headers=HEADERS)
        self.assertEqual(response.status, 200)
        self.assertIsNone(self.gateway.firmware.select(SECOND, 'desk_companion_s3', 'esp32s3', 1, '1.0.5'))
        self.assertIsNotNone(self.gateway.firmware.select(DEVICE, 'desk_companion_s3', 'esp32s3', 1, '1.0.6'))

    async def test_superseded_withdraw_does_not_cancel_new_publication(self):
        await self.upload()
        first = await (await self.publish()).json()
        await self.upload(image('1.0.8'))
        await self.publish('1.0.8')
        response = await self.publish('1.0.7')
        self.assertEqual(response.status, 409)
        await self.client.post('/firmware/api/withdraw', json={'id': first['publication']['id']}, headers=HEADERS)
        self.assertEqual(self.gateway.firmware.select(DEVICE, 'desk_companion_s3', 'esp32s3', 1, '1.0.6')['version'], '1.0.8')

    async def test_report_visible_and_old_reports_do_not_complete_new_publication(self):
        report = {'report_id': '123456789abcdef0', 'target_version': '1.0.7', 'running_version': '1.0.6',
                  'previous_version': '1.0.6', 'result': 'rolled_back', 'reason': 'Camera error',
                  'board': 'desk_companion_s3', 'chip': 'esp32s3'}
        db = self.gateway.credentials.db
        db.execute('INSERT INTO ota_results VALUES (?,?,?,?,?,?,?,?)', (DEVICE, report['report_id'], 'client',
                   report['result'], 0, json.dumps(report), int(time.time()) - 100, int(time.time()) - 100))
        db.commit()
        await self.upload(); await self.publish()
        data = await self.state()
        self.assertEqual(data['results'][0]['result'], 'rolled_back')
        self.assertEqual(data['publications'][0]['targets'][0]['status'], 'waiting')
        client = '12345678-1234-1234-1234-123456789abc'
        _, token = self.gateway.credentials.issue(DEVICE, client, 'upstream')
        report.update(report_id='123456789abcdef1', result='success', running_version='1.0.7', reason='')
        response = await self.client.post('/xiaozhi/hybrid/firmware/result', json=report,
            headers={'Device-Id': DEVICE, 'Client-Id': client, 'Authorization': 'Bearer ' + token})
        self.assertEqual(response.status, 204)
        data = await self.state()
        self.assertEqual(data['publications'][0]['targets'][0]['status'], 'success')
        self.assertEqual(next(d for d in data['devices'] if d['id'] == DEVICE)['version'], '1.0.7')


if __name__ == '__main__':
    unittest.main()
