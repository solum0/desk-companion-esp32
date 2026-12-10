"""在现有 xiaozhi Compose 部署中加入音乐库，运行前先完成独立测试。"""
import datetime
import os
from pathlib import Path
import shutil
import subprocess

import yaml

DEPLOY = Path(os.environ["XIAOZHI_DEPLOY_ROOT"])
SOURCE = DEPLOY / "music-library"


def run(args):
    subprocess.run(args, check=True, cwd=DEPLOY)


def prepare():
    if "./music:/opt/xiaozhi-esp32-server/music" in (DEPLOY / "compose.yaml").read_text():
        raise RuntimeError("已部署音乐库，请使用现有配置更新，不要重复首次安装")
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    backup = DEPLOY / "backups" / ("music-library-" + stamp)
    backup.mkdir(mode=0o700)
    for name in ["compose.yaml", "edge-proxy.conf", "backup.py"]:
        shutil.copy2(DEPLOY / name, backup / name)
    run(["docker", "cp", "xiaozhi-web-1:/usr/share/nginx/html/index.html", str(backup / "index.html")])
    run(["docker", "cp", "xiaozhi-voice-1:/opt/xiaozhi-esp32-server/plugins_func/functions/play_music.py", str(backup / "play_music.py")])
    music = DEPLOY / "music"
    if not music.exists():
        music.mkdir()
        run(["docker", "cp", "xiaozhi-voice-1:/opt/xiaozhi-esp32-server/music/.", str(music)])
    run(["sudo", "chown", "-R", "10001:10001", str(music)])
    run(["sudo", "chmod", "755", str(music)])

    # 保存原入口并只追加独立脚本；原前端的全部资源和功能继续使用原镜像。
    index = (backup / "index.html").read_text(encoding="utf-8")
    injection = '<script defer src="/music-library/entry.js"></script>'
    if injection not in index:
        index = index.replace("</head>", injection + "</head>")
    (SOURCE / "web-index.html").write_text(index, encoding="utf-8")

    # 每次点歌重新扫描，并排除上传暂存及回收站，避免播放已删除音乐。
    plugin = (backup / "play_music.py").read_text(encoding="utf-8")
    old = '        if file.is_file():\n'
    new = '        if file.is_file() and not any(part.startswith(".") for part in file.relative_to(music_dir).parts):\n'
    if old not in plugin:
        raise RuntimeError("音乐扫描代码不匹配，停止部署")
    plugin = plugin.replace(old, new, 1)
    start = plugin.index('        if time.time() - MUSIC_CACHE["scan_time"] > MUSIC_CACHE["refresh_time"]:')
    end = plugin.index('        potential_song = ', start)
    plugin = plugin[:start] + '''        # 音乐库支持在线管理，每次点歌读取最新文件列表。
        MUSIC_CACHE["music_files"], MUSIC_CACHE["music_file_names"] = get_music_files(
            MUSIC_CACHE["music_dir"], MUSIC_CACHE["music_ext"]
        )
        MUSIC_CACHE["scan_time"] = time.time()

''' + plugin[end:]
    compile(plugin, "play_music.py", "exec")
    (SOURCE / "play_music.py").write_text(plugin, encoding="utf-8")

    compose_file = DEPLOY / "compose.yaml"
    config = yaml.safe_load(compose_file.read_text())
    services = config["services"]
    voice_mounts = services["voice"]["volumes"]
    voice_mounts.extend([
        "./music:/opt/xiaozhi-esp32-server/music:ro",
        "./music-library/play_music.py:/opt/xiaozhi-esp32-server/plugins_func/functions/play_music.py:ro"])
    services["web"]["volumes"].append("./music-library/web-index.html:/usr/share/nginx/html/index.html:ro")
    services["music-library"] = {
        "build": "./music-library", "image": "xiaozhi-music-library:20261009",
        "restart": "unless-stopped", "mem_limit": "192m", "cpus": 0.5,
        "environment": {"TZ": "Asia/Shanghai", "MUSIC_ROOT": "/music",
                        "MANAGER_URL": "http://web:8002/xiaozhi", "PUBLIC_ORIGIN": os.environ["PUBLIC_ORIGIN"],
                        "PYTHONDONTWRITEBYTECODE": "1", "PYTHONUNBUFFERED": "1"},
        "volumes": ["./music:/music"], "read_only": True,
        "tmpfs": ["/tmp:rw,noexec,nosuid,size=16m"],
        "cap_drop": ["ALL"], "security_opt": ["no-new-privileges:true"],
        "healthcheck": {"test": ["CMD", "python", "-c", "import urllib.request; urllib.request.urlopen('http://127.0.0.1:8090/health')"],
                        "interval": "15s", "timeout": "5s", "retries": 5},
        "logging": services["web"]["logging"]}
    compose_file.write_text(yaml.safe_dump(config, sort_keys=False, allow_unicode=True))

    edge_file = DEPLOY / "edge-proxy.conf"
    edge = edge_file.read_text()
    block = '''    location = /music-library { return 302 /music-library/; }
    location ^~ /music-library/ {
        set $music_library http://music-library:8090;
        proxy_pass $music_library;
        client_max_body_size 52m;
        proxy_request_buffering off;
        proxy_http_version 1.1;
        proxy_set_header Host $host;
        proxy_set_header X-Forwarded-Proto $http_x_forwarded_proto;
        proxy_connect_timeout 10s;
        proxy_read_timeout 240s;
        proxy_send_timeout 240s;
    }
'''
    edge = edge.replace("    location / {", block + "    location / {", 1)
    monitor_block = '''    location ^~ /monitor/api/ {
        set $monitor_gateway http://gateway:8080;
        proxy_pass $monitor_gateway;
        proxy_http_version 1.1;
        proxy_set_header Host $host;
        proxy_set_header Upgrade $http_upgrade;
        proxy_set_header Connection "upgrade";
        proxy_read_timeout 90s;
        proxy_send_timeout 90s;
        proxy_buffering off;
    }
'''
    edge = edge.replace("    location / {", monitor_block + "    location / {", 1)
    edge_file.write_text(edge)
    backup_script = (DEPLOY / "backup.py").read_text()
    marker = "with tarfile.open(destination / 'deployment.tar.gz', 'w:gz') as archive:"
    if marker not in backup_script:
        raise RuntimeError("每日备份脚本结构不匹配")
    backup_script = backup_script.replace(marker,
        "with tarfile.open(destination / 'music.tar.gz', 'w:gz') as archive:\n"
        "    archive.add(base / 'music', arcname='music')\n" + marker)
    backup_script = backup_script.replace("'voice/data/.config.yaml'):",
        "'voice/data/.config.yaml', 'music-library'):")
    (DEPLOY / "backup.py").write_text(backup_script)
    run(["docker", "compose", "config", "--quiet"])
    (SOURCE / "last-backup.txt").write_text(str(backup) + "\n")
    print("Prepared deployment; rollback files:", backup)


if __name__ == "__main__":
    prepare()
