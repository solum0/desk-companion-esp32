"""管理员管理全局表情策略；配置经现有 MQTT 会话下发并记录设备回执。"""
import asyncio
import json
import os
import re
from pathlib import Path

import aiohttp
from aiohttp import web

NAMES = ('neutral happy laughing funny sad angry crying loving embarrassed surprised '
         'shocked thinking winking cool relaxed delicious kissy confident sleepy silly confused').split()
DEFAULT = dict(enabled=True, default='neutral', allowed=NAMES, auto_ready=True,
               rearm_on_wake=True, listening='confident', thinking='thinking', speaking='backend')
BASE = '/expressions/api'


def validate(value):
    if not isinstance(value, dict) or set(value) != set(DEFAULT):
        raise ValueError('表情配置字段不完整，请刷新页面后重试')
    for key in ('enabled', 'auto_ready', 'rearm_on_wake'):
        if not isinstance(value[key], bool):
            raise ValueError('显示开关必须是布尔值')
    allowed = value['allowed']
    if not isinstance(allowed, list) or not allowed or len(allowed) > len(NAMES):
        raise ValueError('至少选择一种允许的聊天心情')
    if any(not isinstance(n, str) or n not in NAMES for n in allowed) or len(set(allowed)) != len(allowed):
        raise ValueError('允许列表包含无效或重复表情')
    if value['default'] not in allowed:
        raise ValueError('默认表情必须在允许列表中')
    if any(value[k] not in NAMES for k in ('listening', 'thinking')):
        raise ValueError('阶段表情无效')
    if value['speaking'] not in NAMES + ['backend']:
        raise ValueError('说话表情无效')
    return {**value, 'allowed': list(allowed)}


@web.middleware
async def expression_errors(request, handler):
    if not request.path.startswith(BASE + '/'):
        return await handler(request)
    try:
        response = await handler(request)
    except web.HTTPException as exc:
        response = web.json_response({'error': exc.text}, status=exc.status)
    except (ValueError, TypeError, KeyError):
        response = web.json_response({'error': '表情配置无效，请检查选择或刷新页面'}, status=400)
    except (aiohttp.ClientError, asyncio.TimeoutError):
        response = web.json_response({'error': '登录或设备服务暂时不可用'}, status=503)
    response.headers.update({'Cache-Control': 'no-store', 'X-Content-Type-Options': 'nosniff'})
    return response


class Expressions:
    def __init__(self, gateway):
        self.gateway = gateway
        self.path = Path(os.getenv('EMOTION_POLICY_PATH', '/emotion-data/emotion-policy.json'))
        self.lock = asyncio.Lock()
        self.confirmed = {}

    def current(self):
        try:
            stored = json.loads(self.path.read_text(encoding='utf-8'))
        except FileNotFoundError:
            stored = {}
        config = validate({key: stored.get(key, value) for key, value in DEFAULT.items()})
        revision = stored.get('revision', 1)
        if type(revision) is not int or not 1 <= revision < 2147483647:
            raise ValueError('配置版本无效')
        return dict(config=config, revision=revision)

    async def authorize(self, request):
        self.gateway.monitor_origin(request)
        auth = request.headers.get('Authorization', '')
        if not re.fullmatch(r'Bearer [A-Za-z0-9._~-]{1,256}', auth):
            raise web.HTTPUnauthorized(text='请先登录智控台')
        async with self.gateway.http.get(self.gateway.settings.manager_url + '/user/info',
                                         headers={'Authorization': auth}) as response:
            data = await response.json(content_type=None)
        if response.status != 200 or data.get('code') != 0:
            raise web.HTTPUnauthorized(text='登录已过期，请重新登录智控台')
        if data.get('data', {}).get('superAdmin') not in (1, True):
            raise web.HTTPForbidden(text='表情配置影响所有设备，仅管理员可以管理')

    def state(self):
        value = self.current()
        online = {s.credential['device'].lower() for s in self.gateway.sessions.values() if s.hello_complete}
        known = {r['device'].lower() for r in self.gateway.credentials.db.execute('SELECT DISTINCT device FROM credentials')}
        value['names'] = NAMES
        supported = {s.credential['device'].lower() for s in self.gateway.sessions.values() if s.expression_config}
        value['devices'] = [dict(id=device, online=device in online, supported=device in supported,
                                 confirmed=self.confirmed.get(device) == value['revision'])
                            for device in sorted(known | online)]
        return value

    async def get(self, request):
        await self.authorize(request)
        return web.json_response(self.state())

    async def save(self, request):
        await self.authorize(request)
        data = await request.json()
        if not isinstance(data, dict) or set(data) != {'revision', 'config'} or type(data['revision']) is not int:
            raise ValueError('配置请求无效')
        config = validate(data.get('config'))
        async with self.lock:
            previous = self.current()
            if data.get('revision') != previous['revision']:
                raise web.HTTPConflict(text='另一页面已修改配置，请刷新后再保存')
            revision = previous['revision'] + 1
            if revision >= 2147483647:
                raise web.HTTPConflict(text='配置版本已达上限')
            # 挂载目录而非单文件，原子替换同时对语音服务可见。
            self.path.parent.mkdir(parents=True, exist_ok=True)
            temp = self.path.with_suffix('.tmp')
            with temp.open('w', encoding='utf-8') as stream:
                json.dump({**config, 'revision': revision}, stream, ensure_ascii=False, indent=2)
                stream.flush()
                os.fsync(stream.fileno())
            os.replace(temp, self.path)
            self.confirmed.clear()
            sessions = [s for s in self.gateway.sessions.values() if s.hello_complete]
            # 持久化成功后，下发失败仍保留配置，设备下一次 hello 补同步。
            await asyncio.gather(*(self.push(s) for s in sessions), return_exceptions=True)
            return web.json_response(self.state())

    async def push(self, session):
        if not session.expression_config:
            return
        self.confirmed.pop(session.credential['device'].lower(), None)
        value = self.current()
        config = value['config']
        payload = {**config, 'type': 'expression', 'op': 'config', 'v': 1,
                   'revision': value['revision']}
        payload.pop('allowed')  # 聊天心情白名单由语音服务处理。
        async with session.downlink_lock:
            session.sequence += 1
            if session.sequence >= 0xFFFFFFFF or self.gateway.mqtt is None:
                raise ConnectionError('设备连接不可用')
            payload.update(hybrid_epoch=session.epoch, hybrid_seq=session.sequence)
            await asyncio.wait_for(self.gateway.mqtt.publish(
                'xiaozhi/hybrid/' + session.credential['route'] + '/down',
                json.dumps(payload), qos=1, retain=False), 5)

    def receive(self, session, data):
        if session.expression_config and data.get('op') == 'applied' and type(data.get('revision')) is int and data['revision'] == self.current()['revision']:
            self.confirmed[session.credential['device'].lower()] = data['revision']

    def routes(self):
        return [web.get(BASE + '/config', self.get), web.put(BASE + '/config', self.save)]
