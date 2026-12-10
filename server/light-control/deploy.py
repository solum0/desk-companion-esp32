"""在服务器暂存目录执行；仅更新灯控相关服务，先保存回退文件。"""
import datetime
import hashlib
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import sys

BASE = Path(os.environ["XIAOZHI_DEPLOY_ROOT"])
STAGE = Path(sys.argv[1]).resolve()
HYBRID = BASE / "hybrid"
LIBRARY = BASE / "music-library"
original = HYBRID / "gateway.py"
expected = "7829abebbce4b39bed1834eafb846b25e4c0c8bc2260abe3d62a7ac06f3ece1b"
if hashlib.sha256(original.read_bytes()).hexdigest() != expected:
    raise RuntimeError("服务器网关版本已变化，请核对差异后再部署")
backup = BASE / "backups" / ("light-control-" + datetime.datetime.now().strftime("%Y%m%d-%H%M%S"))
backup.mkdir(mode=0o700)
for relative in ["hybrid/gateway.py", "hybrid/Dockerfile", "music-library/app.py",
                 "music-library/static/entry.js", "edge-proxy.conf"]:
    destination = backup / relative
    destination.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(BASE / relative, destination)

# 不读取或输出数据库凭据；使用 SQLite 在线备份保存原网关状态。
subprocess.run(["docker", "exec", "xiaozhi-hybrid-gateway-1", "python", "-c",
    "import sqlite3; src=sqlite3.connect('/data/credentials.sqlite3'); dst=sqlite3.connect('/data/before-lights.sqlite3'); src.backup(dst); dst.close(); src.close()"], check=True)
subprocess.run(["docker", "cp", "xiaozhi-hybrid-gateway-1:/data/before-lights.sqlite3", str(backup / "credentials.sqlite3")], check=True)
for name in ["gateway.py", "lights.py", "Dockerfile"]:
    shutil.copy2(STAGE / "gateway" / name, HYBRID / name)
for name in ["entry.js", "lights.html", "lights.js", "lights.css"]:
    shutil.copy2(STAGE / "static" / name, LIBRARY / "static" / name)

# 服务器音乐库含其他已部署功能，仅扩展其静态资源白名单。
app = LIBRARY / "app.py"
text = app.read_text(encoding="utf-8")
old = '"monitor.html", "monitor.js", "monitor.css", "monitor-worklet.js"}'
new = '"monitor.html", "monitor.js", "monitor.css", "monitor-worklet.js", "lights.html", "lights.js", "lights.css"}'
if old not in text:
    raise RuntimeError("音乐库静态资源白名单不匹配，请检查备份后重试")
text = text.replace(old, new, 1)
compile(text, str(app), "exec")
app.write_text(text, encoding="utf-8")

edge = BASE / "edge-proxy.conf"
text = edge.read_text()
marker = "    location / {"
if marker not in text or "location ^~ /lights/api/" in text:
    raise RuntimeError("网页入口配置不匹配")
text = text.replace(marker, '''    location ^~ /lights/api/ {
        set $light_gateway http://gateway:8080;
        proxy_pass $light_gateway;
        proxy_http_version 1.1;
        proxy_set_header Host $host;
        proxy_read_timeout 15s;
    }
''' + marker, 1)
edge.write_text(text)
subprocess.run(["docker", "compose", "config", "--quiet"], cwd=HYBRID, check=True)
subprocess.run(["docker", "compose", "config", "--quiet"], cwd=BASE, check=True)
subprocess.run(["docker", "exec", "xiaozhi-edge-proxy-1", "nginx", "-t"], check=True)
subprocess.run(["docker", "compose", "up", "-d", "--build", "gateway"], cwd=HYBRID, check=True)
subprocess.run(["docker", "compose", "up", "-d", "--build", "--no-deps", "music-library"], cwd=BASE, check=True)
subprocess.run(["docker", "exec", "xiaozhi-edge-proxy-1", "nginx", "-s", "reload"], check=True)
print("Deployment backup:", backup)
