"""编译并运行真实 C 协议/业务代码；硬件和 RTOS 用最小夹具替代。"""

import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cc", default="gcc")
    parser.add_argument("--idf", required=True, type=Path)
    options = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    cjson = options.idf / "components/json/cJSON"
    sources = [
        root / "tests/host/protocol_harness.c",
        root / "components/project_common/project_json.c",
        root / "components/project_mcp/project_mcp.c",
        root / "main/service/device_service.c",
        cjson / "cJSON.c",
    ]
    includes = [
        root / "tests/host/include", root / "main", cjson,
        *[root / f"components/{name}/include" for name in
          ("project_common", "project_mcp", "project_wifi", "project_ws2812")],
    ]
    with tempfile.TemporaryDirectory(prefix="esp32_protocol_") as folder:
        binary = Path(folder) / ("protocol.exe" if os.name == "nt" else "protocol")
        subprocess.run([options.cc, "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *[str(path) for path in sources],
                        *[f"-I{path}" for path in includes], "-lm", "-o", str(binary)], check=True)
        process = subprocess.Popen([str(binary)], stdin=subprocess.PIPE,
                                   stdout=subprocess.PIPE, text=True)
        count = 0

        def send(message):
            nonlocal count
            count += 1
            wire = message if isinstance(message, str) else json.dumps(message, separators=(",", ":"))
            process.stdin.write(wire + "\n")
            process.stdin.flush()
            return json.loads(process.stdout.readline())

        def request(method, params=None, id=1):
            value = {"jsonrpc": "2.0", "id": id, "method": method}
            if params is not None:
                value["params"] = params
            return send(value)

        def call(name, arguments):
            return request("tools/call", {"name": name, "arguments": arguments})

        def state():
            return json.loads(call("get_status", {})["result"]["content"][0]["text"])

        try:
            for version, expected in [("2025-06-18", "2025-06-18"),
                                      ("2025-03-26", "2025-03-26"),
                                      ("2099-01-01", "2025-06-18")]:
                result = request("initialize", {"protocolVersion": version,
                                 "capabilities": {}, "clientInfo": {"name": "test", "version": "1"}})
                assert result["result"]["protocolVersion"] == expected
            assert request("initialize", {})["error"]["code"] == -32602
            assert request("ping", id="string-id")["id"] == "string-id"
            assert request("ping")["result"] == {}
            names = [tool["name"] for tool in request("tools/list")["result"]["tools"]]
            assert names == ["get_status", "set_led", "set_blink"]
            assert request("tools/list", {"cursor": "invalid"})["error"]["code"] == -32602
            assert request("unknown")["error"]["code"] == -32601
            assert send("{")["error"]["code"] == -32700
            assert send('{"jsonrpc":"2.0","id":1,"method":"ping"} trailing')["error"]["code"] == -32700
            assert send([])["error"]["code"] == -32600
            assert send({"jsonrpc": "1.0", "id": 1, "method": "ping"})["error"]["code"] == -32600
            assert send('{"jsonrpc":"2.0","id":1,"method":"ping","method":"tools/list"}')["error"]["code"] == -32600
            assert send({"jsonrpc": "2.0", "id": None, "method": "ping"})["error"]["code"] == -32600
            assert request("ping", params=[])["error"]["code"] == -32600
            assert send({"jsonrpc": "2.0", "method": "notifications/initialized"}) is None
            assert send({"jsonrpc": "2.0", "id": 1, "result": {}}) is None
            assert call("missing_tool", {})["error"]["code"] == -32602
            assert call("set_led", {})["error"]["code"] == -32602
            for arguments in ({"red": -1}, {"red": 256}, {"red": 1.5}, {"on": 1},
                              {"unknown": 1}, {"red": "255"}):
                assert call("set_led", arguments)["error"]["code"] == -32602
            duplicate = '{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"set_led","arguments":{"red":1,"red":2}}}'
            assert send(duplicate)["error"]["code"] == -32602
            assert call("set_blink", {"enabled": True, "period_ms": 49})["error"]["code"] == -32602
            assert call("set_blink", {"period_ms": 1000})["error"]["code"] == -32602
            assert call("set_blink", {"enabled": True, "period_ms": 200})["result"]["isError"] is False
            assert state()["blink"] is True
            assert call("set_led", {"red": 255, "green": 0, "blue": 0, "brightness": 32})["result"]["isError"] is False
            light = state()
            assert light["red"] == 255 and light["brightness"] == 32 and light["on"] and not light["blink"]
            # 无 id 工具通知不修改硬件状态。
            assert send({"jsonrpc": "2.0", "method": "tools/call", "params": {
                "name": "set_led", "arguments": {"red": 17}}}) is None
            assert state()["red"] == 255
            assert call("set_led", {"on": False})["result"]["isError"] is False
            assert state()["on"] is False
            assert call("set_led", {"red": 13})["result"]["isError"] is True
            assert state()["hardware_status"] == -4
            deep = '{"x":' * 17 + '0' + '}' * 17
            assert send(deep)["error"]["code"] == -32700
            assert send('"' + 'a' * 2050 + '"')["error"]["code"] == -32700
            print(f"PASS: {count} protocol and device-service checks")
        finally:
            process.stdin.close()
            process.wait(timeout=10)
        assert process.returncode == 0


if __name__ == "__main__":
    main()
