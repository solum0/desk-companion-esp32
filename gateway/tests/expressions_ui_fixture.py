"""仅本机 UI 夹具，真实接口、模拟管理员和设备；不连接生产环境。"""
import asyncio
import importlib.util
import json
import sys
import tempfile
from pathlib import Path
from unittest.mock import AsyncMock

import aiohttp
from aiohttp import web

sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from gateway import Gateway, Session, Settings
from expressions import DEFAULT


async def main():
    async def user(request):
        return web.json_response({'code':0,'data':{'superAdmin':1}})
    manager=web.Application()
    manager.router.add_get('/user/info',user)
    runner=web.AppRunner(manager)
    await runner.setup()
    await web.TCPSite(runner,'127.0.0.1',18095).start()
    with tempfile.TemporaryDirectory() as folder:
        gateway=Gateway(Settings('http://127.0.0.1:18094','mqtts://fixture','','','i'*48,'s'*48,
                                 database=':memory:',manager_url='http://127.0.0.1:18095'))
        gateway.expressions.path=Path(folder)/'emotion-policy.json'
        gateway.http=aiohttp.ClientSession()
        route,_=gateway.credentials.issue('11:22:33:44:55:66','fixture','fixture')
        session=Session(gateway.credentials.by_route(route),None,None,hello_complete=True,expression_config=True)
        gateway.sessions[route]=session
        async def published(topic,payload,**kwargs):
            gateway.expressions.receive(session,{'op':'applied','revision':json.loads(payload)['revision']})
        gateway.mqtt=AsyncMock()
        gateway.mqtt.publish.side_effect=published
        spec=importlib.util.spec_from_file_location('music',Path(__file__).parents[2]/'server/music-library/app.py')
        music=importlib.util.module_from_spec(spec)
        spec.loader.exec_module(music)
        app=gateway.create_app()
        app.cleanup_ctx.clear()
        app.router.add_get('/music-library/{file}',music.static)
        site=web.AppRunner(app)
        await site.setup()
        await web.TCPSite(site,'127.0.0.1',18094).start()
        print('UI fixture http://127.0.0.1:18094/music-library/expressions.html',flush=True)
        try:
            await asyncio.Event().wait()
        finally:
            await gateway.http.close()
            await site.cleanup()
            await runner.cleanup()


if __name__=='__main__':
    asyncio.run(main())
