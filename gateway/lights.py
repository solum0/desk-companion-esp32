"""基于 MAC 的外部灯光绑定、MQTT 权限及带执行回执的控制。"""
import asyncio
import hashlib
import hmac
import json
import re
import secrets

from aiohttp import web

PREFIX = "esp32/light"
TOOLS = [
    {"name": "self.lights.set_power", "description": "控制绑定的外部ESP32灯光。用户说开灯、打开灯、关灯、关闭灯时调用。只有设备确认执行成功才能告知成功。device可填写灯光名称或MAC；只有一盏灯时省略。",
     "inputSchema": {"type": "object", "properties": {"on": {"type": "boolean", "description": "true开灯，false关灯"}, "device": {"type": "string", "description": "灯光名称或MAC，可省略"}}, "required": ["on"], "additionalProperties": False}},
    {"name": "self.lights.get_status", "description": "查询绑定的外部灯光实际状态，确认开关状态或设备是否可控制。",
     "inputSchema": {"type": "object", "properties": {"device": {"type": "string"}}, "additionalProperties": False}},
]


def mac(value):
    if not isinstance(value, str):
        raise ValueError("请填写设备 MAC")
    compact = value.lower().replace(":", "").replace("-", "")
    if not re.fullmatch("[0-9a-f]{12}", compact):
        raise ValueError("MAC 格式不正确")
    return ":".join(compact[i:i + 2] for i in range(0, 12, 2))


def client_id(device):
    return "light_" + mac(device).replace(":", "")


def digest(value):
    return hashlib.sha256(value.encode()).hexdigest()


class Lights:
    def __init__(self, gateway):
        self.gateway = gateway
        self.db = gateway.credentials.db
        self.db.execute("""CREATE TABLE IF NOT EXISTS lights (
            mac TEXT PRIMARY KEY, secret_digest TEXT NOT NULL,
            claim_digest TEXT NOT NULL, speaker TEXT, name TEXT NOT NULL)""")
        self.db.commit()
        self.online = set()
        self.states = {}
        self.pending = {}
        self.locks = {}

    def lookup(self, device):
        row = self.db.execute("SELECT * FROM lights WHERE mac=?", (mac(device),)).fetchone()
        return dict(row) if row else None

    def register(self, device, password, claim, speaker=None, name="灯"):
        device = mac(device)
        if not isinstance(password, str) or len(password) < 32 or not isinstance(claim, str) or len(claim) < 12:
            raise ValueError("设备凭据或绑定码长度不足")
        if self.lookup(device):
            raise web.HTTPConflict(text="设备已注册，不能覆盖已有凭据")
        self.db.execute("INSERT INTO lights VALUES (?,?,?,?,?)", (
            device, digest(password), digest(claim), mac(speaker) if speaker else None, self.valid_name(name)))
        self.db.commit()

    @staticmethod
    def valid_name(name):
        if not isinstance(name, str) or not name.strip() or len(name) > 32 or any(ord(c) < 32 for c in name):
            raise ValueError("灯光名称须为 1～32 个字符")
        return name.strip()

    def authenticated(self, data):
        identity = data.get("username", "")
        if not re.fullmatch("light_[0-9a-f]{12}", identity) or data.get("clientid") != identity:
            return False
        row = self.lookup(identity[6:])
        password = data.get("password")
        return bool(row and isinstance(password, str) and hmac.compare_digest(row["secret_digest"], digest(password)))

    def authorized(self, data):
        identity = data.get("username", "")
        if not re.fullmatch("light_[0-9a-f]{12}", identity) or data.get("clientid") != identity or not self.lookup(identity[6:]):
            return False
        topic = data.get("topic", "")
        retained = data.get("retain") in [True, "true", 1, "1"]
        base = f"{PREFIX}/{identity}"
        return ((data.get("action") == "subscribe" and topic == base + "/set") or
                (data.get("action") == "publish" and
                 (topic == base + "/availability" or (topic == base + "/state" and not retained))))

    def receive(self, topic, payload):
        match = re.fullmatch(re.escape(PREFIX) + r"/(light_[0-9a-f]{12})/(state|availability)", topic)
        if not match:
            return False
        device = mac(match[1][6:])
        if not self.lookup(device):
            return True
        if match[2] == "availability":
            if payload == b"online":
                self.online.add(device)
            else:
                self.online.discard(device)
        elif len(payload) <= 2048:
            try:
                response = json.loads(payload)
                if not isinstance(response, dict):
                    return True
                state = json.loads(response.get("result", "{}"))
                if isinstance(state, dict):
                    self.states[device] = state
                request_id = response.get("id")
                if isinstance(request_id, str):
                    waiter = self.pending.get((device, request_id))
                    if waiter and not waiter.done():
                        waiter.set_result(response)
            except (ValueError, TypeError):
                pass
        return True

    def disconnected(self):
        self.online.clear()
        for future in self.pending.values():
            if not future.done():
                future.set_exception(ConnectionError("MQTT 连接中断，未确认执行"))

    def bound(self, speaker):
        return [dict(row) for row in self.db.execute("SELECT * FROM lights WHERE speaker=? ORDER BY name,mac", (mac(speaker),))]

    async def command(self, speaker, selector, on=None):
        candidates = self.bound(speaker)
        if selector:
            candidates = [row for row in candidates if selector == row["name"] or
                          selector.lower().replace(":", "").replace("-", "") == row["mac"].replace(":", "")]
        if not candidates:
            raise ValueError("没有找到绑定的灯光，请先在设备绑定页面绑定")
        if len(candidates) != 1:
            raise ValueError("绑定了多盏灯，请指定灯光名称或MAC")
        row = candidates[0]
        device = row["mac"]
        async with self.locks.setdefault(device, asyncio.Lock()):
            # 等锁期间可能被解绑；执行前再次检查当前绑定。
            current = self.lookup(device)
            if not current or current["speaker"] != mac(speaker):
                raise ValueError("设备绑定已变更，请重新查询")
            if self.gateway.mqtt is None or device not in self.online:
                raise ConnectionError("灯光设备离线，未执行操作")
            request_id = secrets.token_hex(12)
            waiter = asyncio.get_running_loop().create_future()
            self.pending[(device, request_id)] = waiter
            try:
                command = {"id": request_id, "name": "get_status" if on is None else "set_led",
                           "arguments": {} if on is None else {"on": on}}
                await asyncio.wait_for(self.gateway.mqtt.publish(
                    f"{PREFIX}/{client_id(device)}/set", json.dumps(command), qos=1, retain=False), 3)
                response = await asyncio.wait_for(waiter, 6)
                state = json.loads(response.get("result", "{}"))
                if response.get("ok") is not True or not isinstance(state, dict) or state.get("hardware_status") != 0:
                    raise RuntimeError("灯光设备报告执行失败，未确认成功")
                if on is not None and (state.get("on") is not on or state.get("blink") is not False):
                    raise RuntimeError("灯光状态与目标不一致，未确认成功")
                return {"mac": device, "name": row["name"], "confirmed": True, "state": state}
            except asyncio.TimeoutError as exc:
                raise ConnectionError("灯光设备未及时确认，请检查供电和网络后查询状态") from exc
            finally:
                self.pending.pop((device, request_id), None)

    async def registered(self, request):
        self.gateway.internal_auth(request)
        data = await request.json()
        self.register(data.get("mac"), data.get("password"), data.get("claim"), data.get("speaker"), data.get("name", "灯"))
        return web.json_response({"registered": True})

    async def scoped(self, request, data):
        self.gateway.monitor_origin(request)
        devices = await self.gateway.monitor_authorized_devices(request, data.get("agentId"))
        speaker = mac(data.get("speaker"))
        if not any(str(item.get("macAddress", "")).lower() == speaker for item in devices):
            raise web.HTTPForbidden(text="无权控制该小智设备")
        return speaker

    async def listing(self, request):
        speaker = await self.scoped(request, request.query)
        return web.json_response({"lights": [{"mac": row["mac"], "name": row["name"],
                                               "online": row["mac"] in self.online,
                                               "state": self.states.get(row["mac"])} for row in self.bound(speaker)]})

    async def binding(self, request):
        data = await request.json()
        speaker = await self.scoped(request, data)
        device = mac(data.get("mac"))
        row = self.lookup(device)
        if not row:
            raise web.HTTPNotFound(text="设备尚未配置，请先通过USB配置设备")
        if row["speaker"] and row["speaker"] != speaker:
            raise web.HTTPConflict(text="该灯光已绑定其他小智，请先在原设备下解绑")
        claim = data.get("claim", "")
        if not isinstance(claim, str) or not hmac.compare_digest(row["claim_digest"], digest(claim)):
            raise web.HTTPForbidden(text="绑定码不正确")
        name = self.valid_name(data.get("name", "灯"))
        if any(other["name"] == name and other["mac"] != device for other in self.bound(speaker)):
            raise web.HTTPConflict(text="该小智已有同名灯光，请换一个名称")
        self.db.execute("UPDATE lights SET speaker=?,name=? WHERE mac=?", (speaker, name, device))
        self.db.commit()
        return web.json_response({"bound": True})

    async def unbinding(self, request):
        data = await request.json()
        speaker = await self.scoped(request, data)
        device = mac(data.get("mac"))
        row = self.lookup(device)
        if not row or row["speaker"] != speaker:
            raise web.HTTPForbidden(text="无权解绑该灯光")
        async with self.locks.setdefault(device, asyncio.Lock()):
            self.db.execute("UPDATE lights SET speaker=NULL WHERE mac=? AND speaker=?", (device, speaker))
            self.db.commit()
        return web.json_response({"unbound": True})

    async def control(self, request):
        data = await request.json()
        speaker = await self.scoped(request, data)
        on = data.get("on")
        if on is not None and type(on) is not bool:
            raise ValueError("开关状态须为布尔值")
        device = data.get("mac")
        if not isinstance(device, str):
            raise ValueError("请指定灯光MAC")
        return web.json_response(await self.command(speaker, device, on))

    def augment_tools(self, session, data):
        payload = data.get("payload")
        if not isinstance(payload, dict):
            return
        request_id = payload.get("id")
        if request_id not in session.light_tool_lists:
            return
        session.light_tool_lists.discard(request_id)
        result = payload.get("result")
        if isinstance(result, dict) and isinstance(result.get("tools"), list) and not result.get("nextCursor"):
            existing = {tool.get("name") for tool in result["tools"] if isinstance(tool, dict)}
            result["tools"].extend(tool for tool in TOOLS if tool["name"] not in existing)

    async def mcp(self, session, data):
        payload = data.get("payload")
        if not isinstance(payload, dict):
            return False
        request_id = payload.get("id")
        if not isinstance(request_id, (str, int)) or isinstance(request_id, bool):
            return False
        if payload.get("method") == "tools/list":
            session.light_tool_lists.add(request_id)
            return False
        params = payload.get("params")
        if payload.get("method") != "tools/call" or not isinstance(params, dict) or params.get("name") not in {tool["name"] for tool in TOOLS}:
            return False

        async def execute():
            try:
                args = params.get("arguments", {})
                power = params["name"] == "self.lights.set_power"
                if not isinstance(args, dict) or set(args) - ({"device", "on"} if power else {"device"}):
                    raise ValueError("灯光工具参数不正确")
                if power and type(args.get("on")) is not bool:
                    raise ValueError("请明确开灯还是关灯")
                if not isinstance(args.get("device", ""), str):
                    raise ValueError("灯光名称须为字符串")
                result = await self.command(session.credential["device"], args.get("device", ""), args.get("on") if power else None)
                content, error = json.dumps(result, ensure_ascii=False), False
            except (ValueError, ConnectionError, RuntimeError, OSError) as exc:
                content, error = str(exc), True
            except Exception:
                content, error = "灯光服务暂时不可用，未确认执行成功", True
            await session.upstream.send_str(json.dumps({"type": "mcp", "payload": {
                "jsonrpc": "2.0", "id": request_id,
                "result": {"isError": error, "content": [{"type": "text", "text": content}]}}}, ensure_ascii=False))

        # 执行等待回执不能阻塞对话下行，否则会影响TTS和打断。
        if len(session.light_tasks) >= 8:
            await session.upstream.send_json({"type": "mcp", "payload": {"jsonrpc": "2.0", "id": request_id,
                "result": {"isError": True, "content": [{"type": "text", "text": "灯光请求繁忙，请稍后重试"}]}}})
        else:
            task = asyncio.create_task(execute())
            session.light_tasks.add(task)
            task.add_done_callback(session.light_tasks.discard)
        return True


@web.middleware
async def light_errors(request, handler):
    if not request.path.startswith("/lights/api/") and request.path != "/internal/lights/register":
        return await handler(request)
    try:
        result = await handler(request)
    except web.HTTPException as exc:
        result = web.json_response({"error": exc.text}, status=exc.status)
    except (ValueError, TypeError) as exc:
        result = web.json_response({"error": str(exc)}, status=400)
    except (ConnectionError, RuntimeError, OSError) as exc:
        result = web.json_response({"error": str(exc)}, status=503)
    result.headers["Cache-Control"] = "no-store"
    result.headers["X-Content-Type-Options"] = "nosniff"
    return result
