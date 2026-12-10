"""隔离集成测试使用的后端，不连接模型、不修改真实设备绑定。"""
import json
from aiohttp import web, WSMsgType


async def ota(request):
    return web.json_response({"websocket": {"url": "ws://fixture:8081/ws", "token": "fixture-token"}})


async def websocket(request):
    if request.headers.get("Authorization") != "Bearer fixture-token":
        raise web.HTTPUnauthorized()
    ws = web.WebSocketResponse()
    await ws.prepare(request)
    listening = False
    async for message in ws:
        if message.type == WSMsgType.TEXT:
            data = json.loads(message.data)
            if data.get("type") == "hello":
                await ws.send_json({"type": "hello", "session_id": "test-session", "transport": "websocket"})
            elif data.get("type") == "listen":
                listening = True
            elif data.get("type") == "mcp":
                await ws.send_json(data)
        elif message.type == WSMsgType.BINARY:
            if not listening:
                raise ValueError("Audio arrived before listen control")
            await ws.send_json({"type": "tts", "state": "start", "session_id": "test-session"})
            await ws.send_bytes(message.data)
            await ws.send_json({"type": "tts", "state": "stop", "session_id": "test-session"})
    return ws


app = web.Application()
app.add_routes([web.post("/ota", ota), web.get("/ws", websocket)])
web.run_app(app, port=8081, access_log=None)
