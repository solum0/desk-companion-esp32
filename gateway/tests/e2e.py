import asyncio
import json
import struct
import aiohttp
import aiomqtt

DEVICE = "11:22:33:44:55:66"
CLIENT = "12345678-1234-1234-1234-123456789abc"


async def main():
    async with aiohttp.ClientSession() as http:
        for attempt in range(60):
            try:
                async with http.get("http://gateway:8080/health") as response:
                    if response.status == 200:
                        break
            except aiohttp.ClientError:
                pass
            await asyncio.sleep(1)
        else:
            raise RuntimeError("Gateway MQTT bridge not ready")
        headers = {"Device-Id": DEVICE, "Client-Id": CLIENT}
        async with http.post("http://gateway:8080/xiaozhi/hybrid/ota/", json={}, headers=headers) as response:
            assert response.status == 200
            config = await response.json()
        assert config["transport_mode"] == "mqtt_websocket"
        mqtt = config["mqtt"]
        try:
            async with aiomqtt.Client("broker", username=mqtt["username"], password="wrong",
                                      identifier=mqtt["client_id"]):
                raise AssertionError("Invalid password accepted")
        except aiomqtt.MqttError:
            print("PASS: real broker rejects invalid password")
        async with aiomqtt.Client("broker", username=mqtt["username"], password=mqtt["password"],
                                  identifier=mqtt["client_id"]) as client:
            await client.subscribe(mqtt["subscribe_topic"], qos=1)
            async with http.ws_connect("http://gateway:8080/xiaozhi/hybrid/audio/", headers={
                **headers, "Authorization": "Bearer " + config["websocket"]["token"]}) as ws:
                marker = await ws.receive_bytes(timeout=5)
                epoch = struct.unpack("!I", marker[4:])[0]
                hello = {"type": "hello", "hybrid_epoch": epoch, "hybrid_seq": 1,
                         "features": {"mcp": True}, "audio_params": {"format": "opus", "sample_rate": 16000}}
                await client.publish(mqtt["publish_topic"], json.dumps(hello), qos=1)
                answer = json.loads((await asyncio.wait_for(anext(client.messages), 5)).payload)
                assert answer["type"] == "hello" and answer["hybrid_seq"] == 1
                print("PASS: hello round trip through MQTT and upstream WebSocket")
                await client.publish(mqtt["publish_topic"], json.dumps(hello), qos=1)
                # 故意让第 3 号音频先到，再发第 2 号 MQTT 消息。
                await ws.send_bytes(b"XZ01" + struct.pack("!II", epoch, 3) + b"audio-echo")
                await client.publish(mqtt["publish_topic"], json.dumps({"type": "listen", "state": "start",
                    "hybrid_epoch": epoch, "hybrid_seq": 2}), qos=1)
                start = json.loads((await asyncio.wait_for(anext(client.messages), 5)).payload)
                audio = await ws.receive_bytes(timeout=5)
                stop = json.loads((await asyncio.wait_for(anext(client.messages), 5)).payload)
                assert start["state"] == "start" and stop["state"] == "stop"
                assert [start["hybrid_seq"], struct.unpack("!II", audio[4:12])[1], stop["hybrid_seq"]] == [2, 3, 4]
                assert audio[12:] == b"audio-echo"
                print("PASS: microphone and response audio use WebSocket; TTS states use MQTT")
                print("PASS: reordered uplink and duplicate MQTT message handled")
                await client.publish(mqtt["publish_topic"], json.dumps({"type": "mcp", "payload": {"id": 9},
                    "hybrid_epoch": epoch, "hybrid_seq": 4}), qos=1)
                response = json.loads((await asyncio.wait_for(anext(client.messages), 5)).payload)
                assert response["type"] == "mcp" and response["payload"]["id"] == 9
                print("PASS: MCP round trip uses MQTT")
            # 真实 Broker 的越权订阅必须拒绝或断开。
            try:
                result = await client.subscribe("xiaozhi/hybrid/#", qos=1)
                assert all(int(code) >= 128 for code in result), result
            except aiomqtt.MqttError:
                pass
            print("PASS: real broker rejects wildcard cross-device subscription")
        print("ALL MQTT + WEBSOCKET INTEGRATION CHECKS PASSED")


asyncio.run(main())
