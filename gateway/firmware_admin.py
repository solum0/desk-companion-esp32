"""复用智控台管理员会话的应用固件上传、按设备发布和结果查询。"""
import asyncio
import hashlib
from functools import reduce
import json
import logging
import os
from operator import xor
import re
import struct
import time
import uuid
from pathlib import Path

import aiohttp
from aiohttp import web
from firmware import BOARD, MAC, PROJECT, VERSION

MAX_IMAGE = 6 * 1024 * 1024
BASE = '/firmware/api'
LOG = logging.getLogger('firmware_admin')


def image_manifest(image):
    # 应用描述符固定在首段起始处，整片合并镜像和 bootloader 不接受上传。
    if not 288 <= len(image) <= MAX_IMAGE or image[0] != 0xE9:
        raise ValueError('请上传不超过 6 MiB 的应用 .bin 文件')
    if struct.unpack_from('<H', image, 12)[0] != 9 or struct.unpack_from('<I', image, 32)[0] != 0xABCD5432:
        raise ValueError('文件不是 ESP32-S3 应用固件，请勿上传合并镜像或 bootloader')
    if not 1 <= image[1] <= 16 or image[23] not in (0, 1):
        raise ValueError('固件镜像头无效')
    offset, checksum = 24, 0xef
    for _ in range(image[1]):
        if offset + 8 > len(image):
            raise ValueError('固件镜像不完整')
        size = struct.unpack_from('<I', image, offset + 4)[0]
        offset += 8
        if size % 4 or offset + size > len(image):
            raise ValueError('固件段长度无效或文件不完整')
        checksum = reduce(xor, memoryview(image)[offset:offset + size], checksum)
        offset += size
    checksum_offset = offset | 15
    end = checksum_offset + 1
    if checksum_offset >= len(image) or image[checksum_offset] != checksum:
        raise ValueError('固件镜像校验失败，请重新编译或上传完整文件')
    if image[23]:
        if bytes(image[end:end + 32]) != hashlib.sha256(image[:end]).digest():
            raise ValueError('固件内置 SHA-256 校验失败')
        end += 32
    if len(image) != end:
        raise ValueError('请上传独立应用镜像，文件包含额外数据')
    try:
        version = image[48:80].split(b'\0')[0].decode('ascii')
        project = image[80:112].split(b'\0')[0].decode('ascii')
    except UnicodeError as exc:
        raise ValueError('应用描述符无效') from exc
    if not VERSION.fullmatch(version) or project != PROJECT:
        raise ValueError('固件必须属于 esp32_xiaozhi_ai，版本格式为 x.x.x')
    return dict(schema=1, version=version, board=BOARD, chip='esp32s3', assets_version=1,
                size=len(image), sha256=hashlib.sha256(image).hexdigest())


def atomic_json(path, data):
    temporary = path.with_name('.' + path.name + '.' + uuid.uuid4().hex)
    try:
        with temporary.open('x', encoding='utf-8') as stream:
            json.dump(data, stream, ensure_ascii=False, indent=2)
            stream.flush()
            os.fsync(stream.fileno())
        temporary.chmod(0o644)
        os.replace(temporary, path)
    finally:
        temporary.unlink(missing_ok=True)


@web.middleware
async def firmware_errors(request, handler):
    if not request.path.startswith(BASE + '/'):
        # 只为上传接口扩容，其余原有 HTTP 接口仍使用 32 KiB 上限。
        request._client_max_size = 32768
        return await handler(request)
    try:
        if not request.path.endswith('/upload'):
            request._client_max_size = 32768
        response = await handler(request)
    except web.HTTPException as exc:
        response = web.json_response({'error': exc.text}, status=exc.status)
    except (ValueError, TypeError, KeyError) as exc:
        response = web.json_response({'error': str(exc)}, status=400)
    except (aiohttp.ClientError, asyncio.TimeoutError):
        response = web.json_response({'error': '智控台登录或设备服务暂时不可用'}, status=503)
    except Exception:
        LOG.exception('固件管理请求失败')
        response = web.json_response({'error': '固件管理操作失败，请稍后重试'}, status=500)
    response.headers.update({'Cache-Control': 'no-store', 'X-Content-Type-Options': 'nosniff'})
    return response


class FirmwareAdmin:
    def __init__(self, gateway):
        self.gateway = gateway
        self.lock = asyncio.Lock()
        self.release_cache = {}
        self.db = gateway.credentials.db
        self.db.execute('''CREATE TABLE IF NOT EXISTS firmware_devices (
            device TEXT PRIMARY KEY, version TEXT NOT NULL, updated INTEGER NOT NULL)''')
        # 现有设备不用重新升级即可出现在管理页；版本来自此前已落库的报告。
        for row in self.db.execute('SELECT device,payload,updated FROM ota_results ORDER BY updated'):
            payload = json.loads(row['payload'])
            if payload.get('board') == BOARD and payload.get('chip') == 'esp32s3':
                self.remember(row['device'], payload.get('running_version'), row['updated'])
        self.db.commit()

    @property
    def root(self):
        return self.gateway.firmware.root

    def remember(self, device, version, updated=None):
        device = device.lower()
        if MAC.fullmatch(device) and isinstance(version, str) and VERSION.fullmatch(version):
            self.db.execute('''INSERT INTO firmware_devices VALUES (?,?,?)
                ON CONFLICT(device) DO UPDATE SET version=excluded.version,updated=excluded.updated
                WHERE excluded.updated>=firmware_devices.updated''', (device, version, updated or int(time.time())))
            self.db.commit()

    def report(self, device, body):
        if self.gateway.firmware.recognizes(body):
            self.remember(device, body['application'].get('version'))

    def catalog(self):
        try:
            value = json.loads((self.root / 'current.json').read_text(encoding='utf-8'))
        except FileNotFoundError:
            return {'enabled': False}
        if not isinstance(value, dict):
            raise ValueError('服务器发布清单无效')
        return value

    async def authorize(self, request):
        auth = request.headers.get('Authorization', '')
        if not re.fullmatch(r'Bearer [A-Za-z0-9._~-]{1,256}', auth):
            raise web.HTTPUnauthorized(text='请先登录智控台')
        self.gateway.monitor_origin(request)
        data = await self.manager('/user/info', auth)
        if not isinstance(data, dict) or data.get('superAdmin') not in (1, True):
            raise web.HTTPForbidden(text='只有管理员可以管理 OTA 固件')
        return auth, data

    async def manager(self, path, auth):
        async with self.gateway.http.get(self.gateway.settings.manager_url + path,
                                         headers={'Authorization': auth}, allow_redirects=False) as response:
            data = await response.json(content_type=None)
            if response.status != 200 or data.get('code') != 0:
                if response.status == 401 or data.get('code') == 401:
                    raise web.HTTPUnauthorized(text='登录已过期，请重新登录')
                raise web.HTTPForbidden(text='无权访问智控台设备')
        return data.get('data')

    async def device_list(self, auth):
        agents = await self.manager('/agent/list', auth)
        if not isinstance(agents, list):
            raise web.HTTPBadGateway(text='设备列表格式异常')
        known = {r['device']: dict(r) for r in self.db.execute('SELECT * FROM firmware_devices')}
        devices = {}
        for agent in agents:
            agent_id = agent.get('id', '')
            if not isinstance(agent_id, str) or not re.fullmatch('[a-f0-9]{32}', agent_id):
                continue
            items = await self.manager('/device/bind/' + agent_id, auth)
            if not isinstance(items, list):
                raise web.HTTPBadGateway(text='设备绑定列表格式异常')
            for item in items:
                device = str(item.get('macAddress', '')).lower()
                if not MAC.fullmatch(device):
                    continue
                record = known.get(device)
                devices[device] = {'id': device, 'name': item.get('alias') or device,
                    'agent': agent.get('agentName') or '', 'supported': record is not None,
                    'version': record['version'] if record else item.get('appVersion', ''),
                    'lastSeen': record['updated'] if record else None,
                    'online': any(s.credential['device'].lower() == device for s in self.gateway.sessions.values())}
        return list(devices.values())

    def releases(self):
        items = []
        for path in self.root.glob('*.bin'):
            if path.is_symlink() or not VERSION.fullmatch(path.stem):
                continue
            try:
                signature = (path.stat().st_mtime_ns, path.stat().st_size)
                cached = self.release_cache.get(path.name)
                manifest = cached[1] if cached and cached[0] == signature else image_manifest(path.read_bytes())
                self.release_cache[path.name] = (signature, manifest)
                if manifest['version'] != path.stem:
                    continue
                metadata = {}
                sidecar = self.root / (path.stem + '.meta.json')
                if sidecar.exists():
                    metadata = json.loads(sidecar.read_text(encoding='utf-8'))
                items.append({**metadata, **manifest, 'uploadedAt': metadata.get('uploadedAt', int(path.stat().st_mtime)),
                              'name': metadata.get('name', path.name)})
            except (ValueError, OSError, TypeError):
                continue
        return sorted(items, key=lambda item: tuple(map(int, item['version'].split('.'))), reverse=True)

    async def state(self, request):
        auth, _ = await self.authorize(request)
        devices = await self.device_list(auth)
        accessible = {d['id'] for d in devices}
        rows = self.db.execute('SELECT device,payload,created,updated FROM ota_results ORDER BY updated DESC LIMIT 500')
        results = [{**json.loads(row['payload']), 'device': row['device'], 'createdAt': row['created'],
                    'updatedAt': row['updated']} for row in rows if row['device'] in accessible]
        catalog = self.catalog()
        publications = []
        for publication in reversed(catalog.get('publications', [])[-200:]):
            targets = []
            for device in publication['devices']:
                if device not in accessible:
                    continue
                matching = [r for r in results if r['device'] == device and
                            r['target_version'] == publication['version'] and r['createdAt'] >= publication['createdAt']]
                assignment = catalog.get('assignments', {}).get(device, {})
                active = assignment.get('publication_id') == publication['id'] and assignment.get('enabled') is True
                result = matching[0] if matching else None
                status = result['result'] if result else ('waiting' if active else 'withdrawn')
                targets.append({'device': device, 'status': status, 'active': active,
                                'reason': result['reason'] if result else '',
                                'runningVersion': result['running_version'] if result else '',
                                'updatedAt': result['updatedAt'] if result else None})
            if targets:
                publications.append({**publication, 'targets': targets})
        return web.json_response({'admin': True, 'maxFileBytes': MAX_IMAGE, 'devices': devices,
                                  'releases': await asyncio.to_thread(self.releases), 'publications': publications, 'results': results})

    async def upload(self, request):
        _, user = await self.authorize(request)
        if request.content_type != 'multipart/form-data':
            raise ValueError('请使用文件上传表单')
        if request.content_length and request.content_length > MAX_IMAGE + 65536:
            raise web.HTTPRequestEntityTooLarge(max_size=MAX_IMAGE, actual_size=request.content_length)
        async with self.lock:
            reader = await request.multipart()
            image = bytearray()
            name, note = '', ''
            fields = set()
            async for part in reader:
                if part.name in fields or part.name not in ('file', 'note'):
                    raise ValueError('上传表单字段无效')
                fields.add(part.name)
                if part.name == 'file':
                    name = (part.filename or '').replace('\\', '/').split('/')[-1]
                    if not name.lower().endswith('.bin') or len(name) > 180 or any(ord(c) < 32 for c in name):
                        raise ValueError('请选择应用 .bin 文件')
                    while True:
                        chunk = await part.read_chunk(65536)
                        if not chunk:
                            break
                        image.extend(chunk)
                        if len(image) > MAX_IMAGE:
                            raise ValueError('应用固件不能超过 6 MiB')
                else:
                    data = await part.read_chunk(2048)
                    if not part.at_eof() or len(data) > 2000:
                        raise ValueError('备注过长')
                    note = data.decode('utf-8').strip()
            manifest = await asyncio.to_thread(image_manifest, image)
            self.root.mkdir(parents=True, exist_ok=True)
            path = self.root / (manifest['version'] + '.bin')
            if path.exists():
                if path.is_symlink() or hashlib.sha256(path.read_bytes()).hexdigest() != manifest['sha256']:
                    raise web.HTTPConflict(text='该版本已有不同内容，请提高固件版本号后重新编译')
                return web.json_response({'release': manifest, 'alreadyExists': True})
            temporary = self.root / ('.upload-' + uuid.uuid4().hex)
            try:
                with temporary.open('xb') as stream:
                    stream.write(image)
                    stream.flush()
                    os.fsync(stream.fileno())
                temporary.chmod(0o644)
                # 硬链接防止与命令行发布器并发时覆盖同版本镜像。
                try:
                    os.link(temporary, path)
                except FileExistsError:
                    if hashlib.sha256(path.read_bytes()).hexdigest() != manifest['sha256']:
                        raise web.HTTPConflict(text='该版本已被发布为其他内容，请提高版本号')
                metadata = dict(name=name, note=note, uploadedAt=int(time.time()), uploadedBy=str(user.get('id', '')))
                atomic_json(self.root / (manifest['version'] + '.meta.json'), metadata)
            finally:
                temporary.unlink(missing_ok=True)
            return web.json_response({'release': {**manifest, **metadata}}, status=201)

    async def publish(self, request):
        auth, user = await self.authorize(request)
        data = await request.json()
        if not isinstance(data, dict) or not isinstance(data.get('devices'), list):
            raise ValueError('请选择要升级的设备')
        selected = data['devices']
        if not selected or len(selected) > 256 or any(not isinstance(d, str) or not MAC.fullmatch(d) for d in selected):
            raise ValueError('请选择 1～256 台有效设备')
        selected = sorted(set(selected))
        devices = {d['id']: d for d in await self.device_list(auth)}
        async with self.lock:
            release = next((r for r in await asyncio.to_thread(self.releases) if r['version'] == data.get('version')), None)
            if release is None:
                raise ValueError('请先上传该版本的有效应用固件')
            for device in selected:
                item = devices.get(device)
                if item is None:
                    raise web.HTTPForbidden(text='无权向所选设备发布')
                if not item['supported']:
                    raise ValueError('所选设备尚未报告兼容的 OTA 信息')
                if not VERSION.fullmatch(item['version'] or '') or tuple(map(int, release['version'].split('.'))) <= tuple(map(int, item['version'].split('.'))):
                    raise ValueError(device + ' 的目标版本必须高于设备当前报告版本')
            catalog = self.catalog()
            assignments = catalog.setdefault('assignments', {})
            if not isinstance(assignments, dict):
                raise ValueError('服务器设备发布清单无效')
            if catalog.get('enabled') is True:
                for device in catalog.get('devices', []):
                    assignments.setdefault(device, {'enabled': True, 'manifest': catalog['manifest']})
            publication = dict(id=uuid.uuid4().hex, version=release['version'], devices=selected,
                               createdAt=int(time.time()), createdBy=str(user.get('id', '')))
            manifest = {key: release[key] for key in ('schema', 'version', 'board', 'chip', 'assets_version', 'size', 'sha256')}
            for device in selected:
                previous = assignments.get(device, {})
                previous_version = previous.get('manifest', {}).get('version')
                if previous.get('enabled') is True and previous_version and tuple(map(int, previous_version.split('.'))) > tuple(map(int, release['version'].split('.'))):
                    raise web.HTTPConflict(text='该设备已安排更高版本，请先撤回原发布')
                assignments[device] = {'enabled': True, 'manifest': manifest, 'publication_id': publication['id']}
            catalog.setdefault('publications', []).append(publication)
            catalog['publications'] = catalog['publications'][-200:]
            atomic_json(self.root / 'current.json', catalog)
            return web.json_response({'publication': publication}, status=201)

    async def withdraw(self, request):
        await self.authorize(request)
        data = await request.json()
        async with self.lock:
            catalog = self.catalog()
            publication = next((p for p in catalog.get('publications', []) if p['id'] == data.get('id')), None)
            if publication is None:
                raise web.HTTPNotFound(text='发布记录不存在')
            for assignment in catalog.get('assignments', {}).values():
                if assignment.get('publication_id') == publication['id']:
                    assignment['enabled'] = False
            publication['withdrawnAt'] = int(time.time())
            atomic_json(self.root / 'current.json', catalog)
        return web.json_response({'withdrawn': True})

    def routes(self):
        return [web.get(BASE + '/state', self.state), web.post(BASE + '/upload', self.upload),
                web.post(BASE + '/publish', self.publish), web.post(BASE + '/withdraw', self.withdraw)]
