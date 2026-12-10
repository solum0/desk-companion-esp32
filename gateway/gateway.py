"""设备 MQTT 消息/WSS 音频与现有小智 WebSocket 服务之间的通信网关。"""

import asyncio
import contextlib
import hashlib
import hmac
import json
import logging
import os
import re
import secrets
import sqlite3
import struct
import time
from dataclasses import dataclass, field
from pathlib import Path

import aiohttp
import aiomqtt
from aiohttp import web
from lights import Lights, light_errors, PREFIX as LIGHT_PREFIX
from expressions import Expressions, expression_errors
from firmware import FirmwareCatalog, VERSION as FIRMWARE_VERSION
from firmware_admin import FirmwareAdmin, firmware_errors, MAX_IMAGE

LOG = logging.getLogger("xiaozhi_gateway")
PREFIX = "xiaozhi/hybrid"
MAX_MESSAGE = 32768


@dataclass(frozen=True)
class Settings:
    public_origin: str
    public_mqtt: str
    ota_upstream: str
    ws_upstream: str
    internal_secret: str
    service_password: str
    database: str = "/data/credentials.sqlite3"
    broker_host: str = "broker"
    broker_port: int = 1883
    max_sessions: int = 32
    token_ttl: int = 86400
    manager_url: str = "http://web:8002/xiaozhi"

    @classmethod
    def from_env(cls):
        required = {key: os.environ[key] for key in (
            "PUBLIC_ORIGIN", "PUBLIC_MQTT", "OTA_UPSTREAM", "WS_UPSTREAM",
            "GATEWAY_INTERNAL_SECRET", "GATEWAY_SERVICE_PASSWORD")}
        if not required["PUBLIC_ORIGIN"].startswith("https://"):
            raise ValueError("PUBLIC_ORIGIN requires HTTPS")
        if not required["PUBLIC_MQTT"].startswith("mqtts://"):
            raise ValueError("PUBLIC_MQTT requires MQTT over TLS")
        if min(len(required[k]) for k in (
                "GATEWAY_INTERNAL_SECRET", "GATEWAY_SERVICE_PASSWORD")) < 32:
            raise ValueError("Gateway secrets require at least 32 characters")
        return cls(required["PUBLIC_ORIGIN"].rstrip("/"), required["PUBLIC_MQTT"],
                   required["OTA_UPSTREAM"], required["WS_UPSTREAM"],
                   required["GATEWAY_INTERNAL_SECRET"], required["GATEWAY_SERVICE_PASSWORD"],
                   database=os.getenv("GATEWAY_DATABASE", "/data/credentials.sqlite3"),
                   broker_host=os.getenv("BROKER_HOST", "broker"),
                   broker_port=int(os.getenv("BROKER_PORT", "1883")),
                   manager_url=os.getenv("MANAGER_URL", cls.manager_url).rstrip("/"))


class Credentials:
    """持久化短期凭据；设备只持有随机票据，不持有服务账户或服务器密钥。"""

    def __init__(self, filename, ttl=86400):
        if filename != ":memory:":
            Path(filename).parent.mkdir(parents=True, exist_ok=True)
        self.db = sqlite3.connect(filename)
        self.db.row_factory = sqlite3.Row
        self.ttl = ttl
        self.db.execute("""CREATE TABLE IF NOT EXISTS credentials (
            route TEXT PRIMARY KEY, digest TEXT UNIQUE NOT NULL,
            device TEXT NOT NULL, client TEXT NOT NULL,
            upstream_token TEXT NOT NULL, expires INTEGER NOT NULL)""")
        self.db.commit()
        self.db.execute("""CREATE TABLE IF NOT EXISTS ota_results (
            device TEXT NOT NULL, report_id TEXT NOT NULL, client TEXT NOT NULL,
            result TEXT NOT NULL, success INTEGER NOT NULL, payload TEXT NOT NULL,
            created INTEGER NOT NULL, updated INTEGER NOT NULL,
            PRIMARY KEY (device, report_id))""")
        self.db.commit()
        if filename != ":memory:":
            os.chmod(filename, 0o600)

    def issue(self, device, client, upstream_token):
        now = int(time.time())
        self.db.execute("DELETE FROM credentials WHERE expires <= ?", (now,))
        # 限制设备重复取配置导致的凭据增长；保留仍可能连接中的旧凭据至自然过期。
        if self.db.execute("SELECT count(*) FROM credentials").fetchone()[0] >= 4096:
            raise web.HTTPServiceUnavailable(text="Credential capacity reached")
        route, token = secrets.token_hex(12), secrets.token_urlsafe(32)
        self.db.execute("INSERT INTO credentials VALUES (?,?,?,?,?,?)", (
            route, hashlib.sha256(token.encode()).hexdigest(), device, client,
            upstream_token, now + self.ttl))
        self.db.commit()
        return route, token

    def by_route(self, route):
        row = self.db.execute("SELECT * FROM credentials WHERE route=? AND expires>?",
                              (route, int(time.time()))).fetchone()
        return dict(row) if row else None

    def verify(self, route, token):
        row = self.by_route(route)
        if row and isinstance(token, str) and hmac.compare_digest(
                row["digest"], hashlib.sha256(token.encode()).hexdigest()):
            return row
        return None

    def by_token(self, token):
        if not isinstance(token, str) or len(token) != 43:
            return None
        row = self.db.execute("SELECT * FROM credentials WHERE digest=? AND expires>?",
                              (hashlib.sha256(token.encode()).hexdigest(), int(time.time()))).fetchone()
        return dict(row) if row else None


@dataclass
class Session:
    credential: dict
    audio: web.WebSocketResponse
    upstream: aiohttp.ClientWebSocketResponse
    epoch: int = field(default_factory=lambda: secrets.randbelow(0xFFFFFFFE) + 1)
    sequence: int = 0
    uplink_sequence: int = 0
    controls: asyncio.Queue = field(default_factory=lambda: asyncio.Queue(maxsize=32))
    hello_complete: bool = False
    expression_config: bool = False
    downlink_lock: asyncio.Lock = field(default_factory=asyncio.Lock)
    monitor: web.WebSocketResponse | None = None
    monitor_active: bool = False
    monitor_frame_id: int = -1
    monitor_chunks: list = field(default_factory=list)
    monitor_video_queue: asyncio.Queue | None = None
    video: web.WebSocketResponse | None = None
    light_tool_lists: set = field(default_factory=set)
    light_tasks: set = field(default_factory=set)


class Gateway:
    def __init__(self, settings):
        self.firmware = FirmwareCatalog(os.getenv("FIRMWARE_DIRECTORY", "/releases"), settings.public_origin)
        self.settings = settings
        self.credentials = Credentials(settings.database, settings.token_ttl)
        self.firmware_admin = FirmwareAdmin(self)
        self.lights = Lights(self)
        self.expressions = Expressions(self)
        self.sessions = {}
        self.opening = set()
        self.monitor_tickets = {}
        self.mqtt = None
        self.http = None

    def create_app(self):
        app = web.Application(client_max_size=MAX_IMAGE + 65536, middlewares=[expression_errors, firmware_errors, light_errors])
        app.add_routes(self.expressions.routes())
        app.add_routes(self.firmware_admin.routes())
        app.add_routes([
            web.get("/health", self.health),
            web.post("/xiaozhi/hybrid/ota/", self.ota),
            web.get("/xiaozhi/hybrid/firmware/check", self.firmware_check),
            web.post("/xiaozhi/hybrid/firmware/result", self.firmware_result),
            web.get(r"/xiaozhi/hybrid/firmware/{version:\d+\.\d+\.\d+}.bin", self.firmware_download),
            web.get("/xiaozhi/hybrid/audio/", self.audio),
            web.get("/xiaozhi/hybrid/video/", self.video),
            web.get("/monitor/api/devices", self.monitor_devices),
            web.post("/monitor/api/ticket", self.monitor_ticket),
            web.get("/monitor/api/ws", self.monitor_websocket),
            web.post("/internal/mqtt/auth", self.authenticate),
            web.post("/internal/mqtt/acl", self.authorize),
            web.post("/internal/lights/register", self.lights.registered),
            web.get("/lights/api/devices", self.lights.listing),
            web.post("/lights/api/bind", self.lights.binding),
            web.post("/lights/api/unbind", self.lights.unbinding),
            web.post("/lights/api/control", self.lights.control),
        ])
        app.cleanup_ctx.append(self.lifecycle)
        return app

    async def lifecycle(self, app):
        self.http = aiohttp.ClientSession(timeout=aiohttp.ClientTimeout(total=30))
        mqtt_task = asyncio.create_task(self.mqtt_loop())
        try:
            yield
        finally:
            mqtt_task.cancel()
            with contextlib.suppress(asyncio.CancelledError):
                await mqtt_task
            await self.close_sessions()
            await self.http.close()
            self.credentials.db.close()

    async def health(self, request):
        return web.json_response({"mqtt_ready": self.mqtt is not None,
                                  "sessions": len(self.sessions)},
                                 status=200 if self.mqtt is not None else 503)

    def internal_auth(self, request):
        if not hmac.compare_digest(request.headers.get("Authorization", ""),
                                   "Bearer " + self.settings.internal_secret):
            raise web.HTTPForbidden()

    async def authenticate(self, request):
        self.internal_auth(request)
        data = await request.json()
        route = data.get("username", "")
        if route == "gateway":
            allowed = (data.get("clientid") == "xiaozhi-hybrid-gateway" and
                       hmac.compare_digest(str(data.get("password", "")),
                                           self.settings.service_password))
        elif route.startswith("light_"):
            allowed = self.lights.authenticated(data)
        else:
            allowed = (data.get("clientid") == "xz-" + route and
                       self.credentials.verify(route, data.get("password")) is not None)
        return web.json_response({"result": "allow" if allowed else "deny",
                                  "is_superuser": False})

    async def authorize(self, request):
        self.internal_auth(request)
        data = await request.json()
        route, topic, action = data.get("username", ""), data.get("topic", ""), data.get("action")
        allowed = False
        if route == "gateway" and data.get("clientid") == "xiaozhi-hybrid-gateway":
            allowed = ((action == "subscribe" and topic in [PREFIX + "/+/up", PREFIX + "/+/offline",
                        LIGHT_PREFIX + "/+/state", LIGHT_PREFIX + "/+/availability"])
                       or (action == "publish" and (re.fullmatch(PREFIX + r"/[a-f0-9]{24}/down", topic)
                           or (re.fullmatch(LIGHT_PREFIX + r"/light_[a-f0-9]{12}/set", topic)
                               and data.get("retain") not in [True, "true", 1, "1"]))))
        elif route.startswith("light_"):
            allowed = self.lights.authorized(data)
        elif (data.get("clientid") == "xz-" + route and self.credentials.by_route(route)
              and data.get("retain") not in [True, "true", 1, "1"]):
            allowed = ((action == "subscribe" and topic == f"{PREFIX}/{route}/down") or
                       (action == "publish" and topic in [f"{PREFIX}/{route}/up", f"{PREFIX}/{route}/offline"]))
        return web.json_response({"result": "allow" if allowed else "deny"})

    async def ota(self, request):
        if self.mqtt is None:
            raise web.HTTPServiceUnavailable(text="MQTT not ready")
        device, client = request.headers.get("Device-Id", ""), request.headers.get("Client-Id", "")
        if not re.fullmatch(r"[0-9a-fA-F]{2}(:[0-9a-fA-F]{2}){5}", device) or not re.fullmatch(r"[0-9a-fA-F-]{36}", client):
            raise web.HTTPBadRequest(text="Device identity required")
        headers = {k: request.headers[k] for k in ["Device-Id", "Client-Id", "Content-Type", "User-Agent"] if k in request.headers}
        body = await request.read()
        async with self.http.post(self.settings.ota_upstream, data=body,
                                  headers=headers, allow_redirects=False) as response:
            if response.status != 200:
                return web.Response(status=response.status, body=await response.read())
            data = await response.json(content_type=None)
        # 首次绑定仍交给原管理服务；不给未激活设备签发可用的网关凭据。
        if data.get("activation"):
            return web.json_response(data)
        try:
            reported = json.loads(body)
        except (ValueError, TypeError):
            reported = None
        if self.firmware.recognizes(reported):
            self.firmware_admin.report(device, reported)
            data.pop("firmware", None)
            manifest = self.firmware.for_report(device, reported)
            if manifest is not None:
                data["firmware"] = manifest
        ws = data.get("websocket")
        if not isinstance(ws, dict) or not isinstance(ws.get("token", ""), str):
            raise web.HTTPBadGateway(text="Upstream OTA must provide WebSocket configuration")
        route, token = self.credentials.issue(device, client, ws.get("token", ""))
        data["transport_mode"] = "mqtt_websocket"
        data["mqtt"] = {
            "endpoint": self.settings.public_mqtt, "client_id": "xz-" + route,
            "username": route, "password": token,
            "publish_topic": f"{PREFIX}/{route}/up", "subscribe_topic": f"{PREFIX}/{route}/down",
            "offline_topic": f"{PREFIX}/{route}/offline", "hybrid": 1,
        }
        data["websocket"] = {"url": self.settings.public_origin.replace("https://", "wss://", 1) +
                             "/xiaozhi/hybrid/audio/", "token": token, "version": 1}
        return web.json_response(data)

    async def firmware_check(self, request):
        try:
            assets = int(request.query.get("assets_version", ""))
        except ValueError:
            raise web.HTTPBadRequest(text="Invalid resource version")
        manifest = self.firmware.select(request.headers.get("Device-Id", ""), request.query.get("board", ""),
                                        request.query.get("chip", ""), assets, request.query.get("version", ""))
        return web.json_response(manifest, headers={"Cache-Control": "no-store"}) if manifest is not None else web.Response(status=204)

    async def firmware_download(self, request):
        try:
            path = self.firmware.path(request.match_info["version"])
        except ValueError:
            raise web.HTTPNotFound()
        if not path.is_file():
            raise web.HTTPNotFound()
        return web.FileResponse(path, headers={"Content-Type": "application/octet-stream",
                                               "Cache-Control": "public, max-age=31536000, immutable"})

    async def firmware_result(self, request):
        token = request.headers.get("Authorization", "").removeprefix("Bearer ")
        credential = self.credentials.by_token(token)
        device, client = request.headers.get("Device-Id", "").lower(), request.headers.get("Client-Id", "")
        if (credential is None or credential["device"].lower() != device or credential["client"] != client):
            raise web.HTTPUnauthorized()
        try:
            data = await request.json()
        except (ValueError, TypeError):
            raise web.HTTPBadRequest(text="Invalid OTA result")
        if not isinstance(data, dict):
            raise web.HTTPBadRequest(text="Invalid OTA result")
        if (not isinstance(data.get("report_id"), str) or not re.fullmatch(r"[0-9a-f]{16}", data["report_id"])
                or data.get("board") != "desk_companion_s3" or data.get("chip") != "esp32s3"
                or any(not isinstance(data.get(key), str) or not FIRMWARE_VERSION.fullmatch(data[key])
                       for key in ("target_version", "running_version"))
                or not isinstance(data.get("previous_version"), str)
                or (data["previous_version"] and not FIRMWARE_VERSION.fullmatch(data["previous_version"]))
                or data.get("result") not in ("success", "failed", "self_test_failed", "rolled_back")
                or not isinstance(data.get("reason"), str) or len(data["reason"]) > 127
                or (data["result"] == "success" and data["running_version"] != data["target_version"])
                or (data["result"] == "rolled_back" and data["running_version"] == data["target_version"])):
            raise web.HTTPBadRequest(text="Invalid OTA result")
        now = int(time.time())
        db = self.credentials.db
        existing = db.execute("SELECT result,payload FROM ota_results WHERE device=? AND report_id=?",
                              (device, data["report_id"])).fetchone()
        if existing is not None and json.loads(existing["payload"])["target_version"] != data["target_version"]:
            raise web.HTTPConflict(text="OTA report identity conflict")
        # 回滚是终态；迟到的重试不能将已回滚结果退回自检失败。
        if (existing is None or existing["result"] not in ("rolled_back", "success")
                or existing["result"] == data["result"] or data["result"] == "rolled_back"):
            db.execute("""INSERT INTO ota_results VALUES (?,?,?,?,?,?,?,?)
                ON CONFLICT(device,report_id) DO UPDATE SET result=excluded.result,
                success=excluded.success,payload=excluded.payload,updated=excluded.updated""",
                       (device, data["report_id"], client, data["result"], int(data["result"] == "success"),
                        json.dumps(data, ensure_ascii=False), now, now))
            db.commit()
            self.firmware_admin.remember(device, data["running_version"], now)
        LOG.info("OTA result device=%s target=%s result=%s", device, data["target_version"], data["result"])
        return web.Response(status=204)

    async def mqtt_loop(self):
        while True:
            try:
                async with aiomqtt.Client(self.settings.broker_host, port=self.settings.broker_port,
                                          username="gateway", password=self.settings.service_password,
                                          identifier="xiaozhi-hybrid-gateway", max_queued_incoming_messages=256) as client:
                    await client.subscribe([(PREFIX + "/+/up", 1), (PREFIX + "/+/offline", 1),
                                            (LIGHT_PREFIX + "/+/state", 1), (LIGHT_PREFIX + "/+/availability", 1)])
                    self.mqtt = client
                    LOG.info("MQTT bridge connected")
                    async for message in client.messages:
                        if self.lights.receive(str(message.topic), message.payload):
                            continue
                        if message.retain:
                            continue
                        parts = str(message.topic).split("/")
                        if len(parts) != 4:
                            continue
                        session = self.sessions.get(parts[2])
                        if session is None:
                            continue
                        if parts[3] == "offline":
                            await session.audio.close(code=1011, message=b"MQTT disconnected")
                            continue
                        try:
                            if len(message.payload) > MAX_MESSAGE:
                                raise ValueError("Control payload too large")
                            session.controls.put_nowait(json.loads(message.payload))
                        except (ValueError, asyncio.QueueFull):
                            await session.audio.close(code=1008, message=b"Invalid control stream")
            except aiomqtt.MqttError:
                LOG.warning("MQTT bridge disconnected; closing audio sessions")
            finally:
                self.mqtt = None
                self.lights.disconnected()
                await self.close_sessions()
            await asyncio.sleep(3)

    async def close_sessions(self):
        for session in list(self.sessions.values()):
            if session.video is not None:
                await session.video.close(code=1011, message=b"Device disconnected")
            if session.monitor is not None:
                await session.monitor.close(code=1011, message=b"Device disconnected")
            await session.audio.close(code=1011, message=b"Gateway unavailable")
            await session.upstream.close()

    def monitor_origin(self, request):
        expected = self.settings.public_origin.rsplit(":", 1)[0] if self.settings.public_origin.endswith(":9443") else self.settings.public_origin
        origin = request.headers.get("Origin")
        if origin != expected and (origin is not None or request.method != "GET" or
                                   request.path.endswith("/ws")):
            raise web.HTTPForbidden(text="Invalid request origin")

    async def monitor_authorized_devices(self, request, agent_id):
        if not re.fullmatch(r"[a-f0-9]{32}", agent_id or ""):
            raise web.HTTPBadRequest(text="Invalid agent")
        auth = request.headers.get("Authorization", "")
        if not re.fullmatch(r"Bearer [A-Za-z0-9._~-]{1,256}", auth):
            raise web.HTTPUnauthorized()
        headers = {"Authorization": auth}
        try:
            async with self.http.get(self.settings.manager_url + "/user/info", headers=headers) as response:
                user = await response.json(content_type=None)
            if response.status != 200 or user.get("code") != 0:
                raise web.HTTPUnauthorized()
            async with self.http.get(self.settings.manager_url + "/device/bind/" + agent_id,
                                     headers=headers) as response:
                result = await response.json(content_type=None)
            if response.status != 200 or result.get("code") != 0 or not isinstance(result.get("data"), list):
                raise web.HTTPForbidden(text="Agent access denied")
        except (aiohttp.ClientError, asyncio.TimeoutError, ValueError) as exc:
            raise web.HTTPServiceUnavailable(text="Manager unavailable") from exc
        return result["data"]

    async def monitor_devices(self, request):
        self.monitor_origin(request)
        devices = await self.monitor_authorized_devices(request, request.query.get("agentId"))
        return web.json_response({"devices": [{"id": item.get("macAddress"),
                                               "name": item.get("alias") or item.get("macAddress"),
                                               "online": any(s.credential["device"].lower() ==
                                                             str(item.get("macAddress", "")).lower()
                                                             for s in self.sessions.values())}
                                              for item in devices]})

    async def monitor_ticket(self, request):
        self.monitor_origin(request)
        data = await request.json()
        agent_id, device = data.get("agentId"), data.get("deviceId")
        devices = await self.monitor_authorized_devices(request, agent_id)
        if not any(str(item.get("macAddress", "")).lower() == str(device).lower() for item in devices):
            raise web.HTTPForbidden(text="Device access denied")
        session = next((s for s in self.sessions.values()
                        if s.credential["device"].lower() == str(device).lower()), None)
        if session is None:
            raise web.HTTPConflict(text="Device offline")
        if session.monitor is not None:
            raise web.HTTPConflict(text="Device already monitored")
        now = time.monotonic()
        self.monitor_tickets = {key: value for key, value in self.monitor_tickets.items()
                                if value[1] > now}
        ticket = secrets.token_urlsafe(32)
        self.monitor_tickets[ticket] = (session.credential["route"], now + 30)
        return web.json_response({"ticket": ticket})

    async def monitor_send_control(self, session, op):
        async with session.downlink_lock:
            session.sequence += 1
            if session.sequence >= 0xFFFFFFFF or self.mqtt is None:
                raise web.HTTPServiceUnavailable()
            data = {"type": "monitor", "op": op, "hybrid_epoch": session.epoch,
                    "hybrid_seq": session.sequence}
            await asyncio.wait_for(self.mqtt.publish(
                f"{PREFIX}/{session.credential['route']}/down", json.dumps(data), qos=1,
                retain=False), 5)

    async def monitor_websocket(self, request):
        self.monitor_origin(request)
        ticket = request.query.get("ticket", "")
        entry = self.monitor_tickets.pop(ticket, None)
        if not entry or entry[1] < time.monotonic():
            raise web.HTTPUnauthorized()
        session = self.sessions.get(entry[0])
        if session is None or session.monitor is not None:
            raise web.HTTPConflict(text="Device unavailable")
        ws = web.WebSocketResponse(heartbeat=15, max_msg_size=4096)
        await ws.prepare(request)
        session.monitor = ws
        session.monitor_active = False
        # 网页出口与设备视频入口分开：最多保留一张待发新帧，不能积压旧画面。
        video_queue = asyncio.Queue(maxsize=1)
        session.monitor_video_queue = video_queue
        video_sender = asyncio.create_task(self.monitor_video_sender(session, ws, video_queue))
        async def activation_timeout():
            await asyncio.sleep(12)
            if session.monitor is ws and not session.monitor_active:
                await ws.send_json({"type": "status", "state": "error", "reason": "设备未响应"})
                await ws.close()
        watchdog = asyncio.create_task(activation_timeout())
        try:
            await self.monitor_send_control(session, "start")
            async for message in ws:
                if message.type == aiohttp.WSMsgType.BINARY and session.monitor_active:
                    payload = message.data
                    if len(payload) < 2 or len(payload) > 1500 or payload[:1] != b"A":
                        await ws.close(code=1008, message=b"Invalid audio")
                        break
                    async with session.downlink_lock:
                        session.sequence += 1
                        frame = (b"XZ01" + struct.pack("!II", session.epoch, session.sequence) +
                                 b"MDA0" + payload[1:])
                        await asyncio.wait_for(session.audio.send_bytes(frame), 5)
                elif message.type in (aiohttp.WSMsgType.TEXT, aiohttp.WSMsgType.BINARY):
                    await ws.close(code=1008, message=b"Monitor not ready")
                    break
        finally:
            video_sender.cancel()
            with contextlib.suppress(Exception, asyncio.CancelledError):
                await video_sender
            if session.monitor is ws:
                session.monitor = None
                session.monitor_active = False
                session.monitor_chunks.clear()
                session.monitor_video_queue = None
                stop_task = asyncio.create_task(self.monitor_send_control(session, "stop"))
                with contextlib.suppress(Exception, asyncio.CancelledError):
                    await asyncio.shield(stop_task)
                if session.video is not None:
                    await session.video.close(code=1000, message=b"Monitor stopped")
            watchdog.cancel()
            with contextlib.suppress(asyncio.CancelledError):
                await watchdog
        return ws

    async def monitor_video_sender(self, session, ws, queue):
        try:
            while not ws.closed:
                image = await queue.get()
                await asyncio.wait_for(ws.send_bytes(b"F" + image), 2)
        except (asyncio.TimeoutError, ConnectionError, RuntimeError) as error:
            LOG.warning("Monitor video receiver stalled: device=%s error=%s",
                        session.credential["device"], type(error).__name__)
            await ws.close(code=1011, message=b"Monitor receiver stalled")

    async def monitor_uplink(self, session, data):
        ws = session.monitor
        if ws is None or ws.closed:
            return
        if isinstance(data, dict) and data.get("type") == "monitor":
            op = data.get("op")
            if op in ("ready", "busy", "stopped", "error"):
                session.monitor_active = op == "ready"
                await ws.send_json({"type": "status", "state": op,
                                    "reason": str(data.get("reason", ""))[:100]})
                if op != "ready":
                    await ws.close()
            return
        if not isinstance(data, bytes) or not session.monitor_active:
            return
        if data.startswith(b"MUA0") and 4 < len(data) <= 1500:
            await asyncio.wait_for(ws.send_bytes(b"A" + data[4:]), 2)
        elif data.startswith(b"MJF0") and len(data) > 12:
            frame_id, index, total = struct.unpack("!IHH", data[4:12])
            if total < 1 or total > 64 or index >= total:
                return
            if frame_id != session.monitor_frame_id:
                session.monitor_frame_id = frame_id
                session.monitor_chunks = [None] * total
            if len(session.monitor_chunks) != total:
                return
            session.monitor_chunks[index] = data[12:]
            if all(chunk is not None for chunk in session.monitor_chunks):
                image = b"".join(session.monitor_chunks)
                session.monitor_chunks.clear()
                if len(image) <= 128 * 1024 and image.startswith(b"\xff\xd8") and image.endswith(b"\xff\xd9"):
                    queue = session.monitor_video_queue
                    if queue is not None:
                        if queue.full():
                            queue.get_nowait()
                        queue.put_nowait(image)

    async def audio(self, request):
        token = request.headers.get("Authorization", "").removeprefix("Bearer ")
        credential = self.credentials.by_token(token)
        if (not credential or credential["device"] != request.headers.get("Device-Id") or
                credential["client"] != request.headers.get("Client-Id")):
            raise web.HTTPUnauthorized()
        route = credential["route"]
        if route in self.opening:
            raise web.HTTPConflict(text="Connection already opening")
        if self.mqtt is None or (route not in self.sessions and
                                len(self.sessions) + len(self.opening) >= self.settings.max_sessions):
            raise web.HTTPServiceUnavailable()
        headers = {"Device-Id": credential["device"], "Client-Id": credential["client"],
                   "Protocol-Version": "1"}
        if credential["upstream_token"]:
            headers["Authorization"] = "Bearer " + credential["upstream_token"].removeprefix("Bearer ")
        # 地址固定配置，不接受设备指定任意上游地址。
        self.opening.add(route)
        try:
            upstream = await self.http.ws_connect(self.settings.ws_upstream, headers=headers,
                                                 heartbeat=20, max_msg_size=MAX_MESSAGE)
        except BaseException:
            self.opening.discard(route)
            raise
        audio = web.WebSocketResponse(heartbeat=20, max_msg_size=4096)
        try:
            await audio.prepare(request)
            previous = self.sessions.get(route)
            if previous:
                await previous.audio.close(code=1012, message=b"Connection replaced")
                await previous.upstream.close()
            session = Session(credential, audio, upstream)
            self.sessions[route] = session
            self.opening.discard(route)
            # 仅协议二进制头，不传应用文本；建立本次连接的排序代号。
            await audio.send_bytes(b"XZ00" + struct.pack("!I", session.epoch))
            tasks = [asyncio.create_task(self.audio_uplink(session)),
                     asyncio.create_task(self.control_uplink(session)),
                     asyncio.create_task(self.downlink(session)),
                     asyncio.create_task(self.expire(session))]
            try:
                done, _ = await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
                for task in done:
                    task.result()
            finally:
                for task in list(session.light_tasks):
                    task.cancel()
                await asyncio.gather(*session.light_tasks, return_exceptions=True)
                for task in tasks:
                    task.cancel()
                await asyncio.gather(*tasks, return_exceptions=True)
                if session.monitor is not None:
                    await session.monitor.close(code=1011, message=b"Device disconnected")
                if session.video is not None:
                    await session.video.close(code=1011, message=b"Audio session closed")
                if self.sessions.get(route) is session:
                    del self.sessions[route]
        finally:
            self.opening.discard(route)
            await upstream.close()
            await audio.close()
        return audio

    async def video(self, request):
        # 视频使用同一设备票据，但必须绑定当前音频会话，拒绝旧连接串入新监控。
        token = request.headers.get("Authorization", "").removeprefix("Bearer ")
        credential = self.credentials.by_token(token)
        if (not credential or credential["device"] != request.headers.get("Device-Id") or
                credential["client"] != request.headers.get("Client-Id")):
            raise web.HTTPUnauthorized()
        session = self.sessions.get(credential["route"])
        if (session is None or session.audio.closed or session.monitor is None or
                session.monitor.closed or session.video is not None or
                request.headers.get("Hybrid-Epoch") != str(session.epoch)):
            raise web.HTTPConflict(text="Video session unavailable")
        ws = web.WebSocketResponse(heartbeat=20, max_msg_size=4096)
        # prepare 会让出事件循环，先占位以拒绝同时开启第二条视频连接。
        session.video = ws
        session.monitor_frame_id = -1
        session.monitor_chunks.clear()
        try:
            await ws.prepare(request)
            await ws.send_bytes(b"XZV0" + struct.pack("!I", session.epoch))
            async for message in ws:
                if (message.type != aiohttp.WSMsgType.BINARY or
                        not 12 < len(message.data) <= 4012 or
                        not message.data.startswith(b"MJF0")):
                    await ws.close(code=1008, message=b"Invalid video packet")
                    break
                await self.monitor_uplink(session, message.data)
        finally:
            if session.video is ws:
                session.video = None
                session.monitor_frame_id = -1
                session.monitor_chunks.clear()
                if session.monitor is not None and not session.monitor.closed:
                    await session.monitor.send_json({"type": "status", "state": "error",
                                                     "reason": "视频连接已断开"})
                    await session.monitor.close(code=1011, message=b"Video disconnected")
        return ws

    async def expire(self, session):
        await asyncio.sleep(max(0, session.credential["expires"] - time.time()))

    async def audio_uplink(self, session):
        async for message in session.audio:
            if message.type == aiohttp.WSMsgType.BINARY:
                if len(message.data) <= 12 or message.data[:4] != b"XZ01":
                    raise ValueError("Invalid audio header")
                epoch, sequence = struct.unpack("!II", message.data[4:12])
                if epoch != session.epoch:
                    continue
                session.controls.put_nowait((sequence, message.data[12:]))
            elif message.type == aiohttp.WSMsgType.TEXT:
                await session.audio.close(code=1003, message=b"Messages require MQTT")
                return

    async def control_uplink(self, session):
        pending = {}
        while True:
            # 两条网络通道没有共同的到达顺序；按设备生成的统一序号转发。
            data = await asyncio.wait_for(session.controls.get(), 10 if pending else
                                          max(1, session.credential["expires"] - time.time()))
            if isinstance(data, tuple):
                sequence, data = data
            elif isinstance(data, dict) and data.pop("hybrid_epoch", None) == session.epoch:
                sequence = data.pop("hybrid_seq", None)
            else:
                continue
            if not isinstance(sequence, int) or isinstance(sequence, bool) or sequence < 1:
                raise ValueError("Invalid control sequence")
            if sequence <= session.uplink_sequence:
                continue
            pending.setdefault(sequence, data)
            if len(pending) > 64 or sequence > session.uplink_sequence + 64:
                raise ValueError("Uplink reorder capacity exceeded")
            while session.uplink_sequence + 1 in pending:
                data = pending.pop(session.uplink_sequence + 1)
                session.uplink_sequence += 1
                if isinstance(data, bytes):
                    if not session.hello_complete:
                        raise ValueError("Audio before hello")
                    if data.startswith((b"MJF0", b"MUA0")):
                        await self.monitor_uplink(session, data)
                    else:
                        await asyncio.wait_for(session.upstream.send_bytes(data), 5)
                else:
                    if data.get("type") == "expression":
                        self.expressions.receive(session, data)
                        continue
                    if data.get("type") == "monitor":
                        await self.monitor_uplink(session, data)
                        continue
                    if data.get("type") == "hello":
                        session.expression_config = data.get("features", {}).get("expression_config") == 1
                        data["transport"] = "websocket"
                        data["version"] = 1
                    if data.get("type") == "mcp":
                        self.lights.augment_tools(session, data)
                    await asyncio.wait_for(session.upstream.send_str(json.dumps(data)), 5)

    async def downlink(self, session):
        route = session.credential["route"]
        async for message in session.upstream:
            if message.type not in [aiohttp.WSMsgType.TEXT, aiohttp.WSMsgType.BINARY]:
                continue
            if message.type == aiohttp.WSMsgType.TEXT:
                data = json.loads(message.data)
                if not isinstance(data, dict):
                    raise ValueError("Invalid upstream control")
                if data.get("type") == "mcp" and await self.lights.mcp(session, data):
                    continue
            async with session.downlink_lock:
                session.sequence += 1
                if session.sequence >= 0xFFFFFFFF:
                    raise ValueError("Sequence exhausted")
                if message.type == aiohttp.WSMsgType.TEXT:
                    data = json.loads(message.data)
                    if not isinstance(data, dict):
                        raise ValueError("Invalid upstream control")
                    if data.get("type") == "hello":
                        data["transport"] = "websocket"
                        session.hello_complete = True
                    data.update(hybrid_epoch=session.epoch, hybrid_seq=session.sequence)
                    if self.mqtt is None:
                        raise aiomqtt.MqttError("Broker disconnected")
                    await asyncio.wait_for(self.mqtt.publish(f"{PREFIX}/{route}/down",
                                                             json.dumps(data), qos=1, retain=False), 5)
                else:
                    await asyncio.wait_for(session.audio.send_bytes(
                        b"XZ01" + struct.pack("!II", session.epoch, session.sequence) + message.data), 5)
            if message.type == aiohttp.WSMsgType.TEXT and data.get("type") == "hello":
                try:
                    await self.expressions.push(session)
                except (OSError, ValueError, ConnectionError, asyncio.TimeoutError, aiomqtt.MqttError):
                    LOG.warning("Expression config sync failed; keeping voice session")
        # 监控媒体只在设备与网页之间转发。语音上游空闲关闭后，继续保留两条设备 WSS；
        # 本轮监控停止后才结束旧音频会话，由设备正常重连恢复 AI 对话。
        while session.monitor is not None and not session.audio.closed:
            await asyncio.sleep(0.1)


if __name__ == "__main__":
    logging.basicConfig(level=logging.INFO)
    # 请求路径不打印身份票据，认证接口不记录请求正文。
    web.run_app(Gateway(Settings.from_env()).create_app(), port=8080, access_log=None)
