"""浏览器验证用的隔离管理页；不连接 MQTT、不访问生产后端、不包含真实设备。"""
import asyncio
import json
import sys
import tempfile
import time
from pathlib import Path

import aiohttp
from aiohttp import web
from aiohttp.test_utils import TestServer

from test_firmware_admin import Gateway, Settings, FirmwareCatalog, manager_app, image, DEVICE, SECOND

STATIC = Path(__file__).resolve().parents[2] / 'server/music-library/static'


async def main():
    directory = tempfile.TemporaryDirectory()
    root = Path(directory.name)
    manager = TestServer(manager_app())
    await manager.start_server()
    gateway = Gateway(Settings('https://example.test:9443', 'mqtts://unused', 'unused', 'unused',
        'i' * 48, 's' * 48, database=':memory:', manager_url=str(manager.make_url('/')).rstrip('/')))
    gateway.firmware = FirmwareCatalog(root, 'https://example.test:9443')
    gateway.http = aiohttp.ClientSession()
    gateway.monitor_origin = lambda request: None  # 夹具只监听本机，生产 origin 检查在 API 测试覆盖。
    for device in (DEVICE, SECOND):
        gateway.firmware_admin.remember(device, '1.0.6')
    for version in ('1.0.6', '1.0.7'):
        (root / (version + '.bin')).write_bytes(image(version))
    report = dict(report_id='123456789abcdef0', target_version='1.0.6', previous_version='1.0.4',
                  running_version='1.0.6', result='success', reason='', board='desk_companion_s3', chip='esp32s3')
    now = int(time.time()) - 100
    gateway.credentials.db.execute('INSERT INTO ota_results VALUES (?,?,?,?,?,?,?,?)',
        (DEVICE, report['report_id'], 'fixture', 'success', 1, json.dumps(report), now, now))
    gateway.credentials.db.commit()
    app = gateway.create_app()
    app.cleanup_ctx.clear()

    async def page(request):
        filename = request.match_info['file']
        if filename not in ('firmware.html', 'firmware.js', 'firmware.css'):
            raise web.HTTPNotFound()
        if filename == 'firmware.html':
            content = (STATIC / filename).read_text(encoding='utf-8').replace('<script defer src="firmware.js">',
                '<script src="/fixture-bootstrap.js"></script><script defer src="firmware.js">')
            return web.Response(text=content, content_type='text/html')
        return web.FileResponse(STATIC / filename)

    app.router.add_get('/music-library/{file}', page)
    app.router.add_get('/fixture-bootstrap.js', lambda request: web.Response(
        text="localStorage.setItem('token','admin-test');", content_type='application/javascript'))
    runner = web.AppRunner(app)
    await runner.setup()
    await web.TCPSite(runner, '127.0.0.1', 18091).start()
    print('Fixture: http://127.0.0.1:18091/music-library/firmware.html', flush=True)
    try:
        await asyncio.Future()
    finally:
        await runner.cleanup()
        await gateway.http.close()
        gateway.credentials.db.close()
        await manager.close()
        directory.cleanup()


if __name__ == '__main__':
    asyncio.run(main())
