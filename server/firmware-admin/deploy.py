"""在现有 SSH/Compose 部署中安装网页 OTA 管理；不发布任何设备固件。"""
import datetime
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import time

import yaml

DEPLOY = Path(os.environ["XIAOZHI_DEPLOY_ROOT"])
SOURCE = Path(__file__).resolve().parent
HYBRID = DEPLOY / 'hybrid'
GATEWAY_IMAGE = 'xiaozhi-hybrid-gateway:firmware-web-20261013'
MUSIC_IMAGE = 'xiaozhi-music-library:firmware-web-20261013'


def run(args, cwd=DEPLOY, **kwargs):
    return subprocess.run(args, cwd=cwd, check=True, **kwargs)


def output(args):
    return subprocess.check_output(args)


def main():
    stamp = datetime.datetime.now(datetime.timezone(datetime.timedelta(hours=8))).strftime('%Y%m%d-%H%M%S')
    backup = DEPLOY / 'backups' / ('firmware-web-' + stamp)
    backup.mkdir(mode=0o700)
    for path in (DEPLOY / 'compose.yaml', DEPLOY / 'edge-proxy.conf', HYBRID / 'ota.override.yaml',
                 HYBRID / 'gateway.py', HYBRID / 'firmware.py', HYBRID / 'Dockerfile', HYBRID / 'releases/current.json'):
        shutil.copy2(path, backup / (path.parent.name + '-' + path.name))
    for service, path, filename in [('xiaozhi-music-library-1', '/music-app/app.py', 'music-app.py'),
                                    ('xiaozhi-music-library-1', '/music-app/static/entry.js', 'entry.js')]:
        (backup / filename).write_bytes(output(['docker', 'exec', service, 'cat', path]))
    before_catalog = (HYBRID / 'releases/current.json').read_bytes()
    release_stat = (HYBRID / 'releases').stat()
    (backup / 'release-permissions.json').write_text(json.dumps({'mode': release_stat.st_mode & 0o7777,
                                                               'uid': release_stat.st_uid, 'gid': release_stat.st_gid}))
    print('Backup:', backup, flush=True)
    run(['docker', 'exec', 'xiaozhi-hybrid-gateway-1', 'python', '-c',
         "import sqlite3,os; a=sqlite3.connect('/data/credentials.sqlite3'); b=sqlite3.connect('/data/credentials.firmware-web.before.sqlite3'); a.backup(b); b.close(); a.close(); os.chmod('/data/credentials.firmware-web.before.sqlite3',0o600)"])

    gateway_context = SOURCE / 'gateway'
    (gateway_context / 'Dockerfile').write_text('FROM xiaozhi-hybrid-gateway:ota-wifi-20261013\n'
        'COPY gateway.py firmware.py firmware_admin.py /app/\n', encoding='utf-8')
    music_context = SOURCE / 'music'
    music_context.mkdir(exist_ok=True)
    app = (backup / 'music-app.py').read_text(encoding='utf-8')
    marker = '"lights.html", "lights.js", "lights.css"'
    if marker not in app:
        raise RuntimeError('线上静态路由结构不匹配，未部署')
    app = app.replace(marker, marker + ', "firmware.html", "firmware.js", "firmware.css"', 1)
    (music_context / 'app.py').write_text(app, encoding='utf-8')
    (music_context / 'Dockerfile').write_text('FROM xiaozhi-music-library:20261009\n'
        'COPY app.py /music-app/app.py\nCOPY static/ /music-app/static/\n', encoding='utf-8')
    run(['docker', 'build', '-t', GATEWAY_IMAGE, str(gateway_context)])
    run(['docker', 'build', '-t', MUSIC_IMAGE, str(music_context)])
    # 在没有生产网络与挂载的容器中测试后端，不访问真实设备或发布目录。
    run(['docker', 'run', '--rm', '--network', 'none', '-v', str(gateway_context / 'tests') + ':/app/tests:ro',
         GATEWAY_IMAGE, 'python', '-m', 'unittest', 'discover', '-s', 'tests', '-p', 'test_*.py', '-v'])
    run(['docker', 'run', '--rm', '--network', 'none', '-v', str(HYBRID / 'releases') + ':/releases:ro',
         GATEWAY_IMAGE, 'python', '-c',
         "from pathlib import Path; from firmware_admin import image_manifest; p=Path('/releases/1.0.6.bin'); m=image_manifest(p.read_bytes()); print('Existing release validated:', m['version'], m['size'])"])
    print('Images and isolated backend checks passed', flush=True)

    compose_path = DEPLOY / 'compose.yaml'
    ota_path = HYBRID / 'ota.override.yaml'
    edge_path = DEPLOY / 'edge-proxy.conf'
    gateway_compose = ['docker', 'compose', '-f', 'compose.yaml', '-f', 'monitor-timeout.override.yaml', '-f', 'ota.override.yaml']
    try:
        config = yaml.safe_load(compose_path.read_text())
        config['services']['music-library']['image'] = MUSIC_IMAGE
        compose_path.write_text(yaml.safe_dump(config, sort_keys=False, allow_unicode=True))
        ota_path = HYBRID / 'ota.override.yaml'
        ota = yaml.safe_load(ota_path.read_text())
        service = ota['services']['gateway']
        service['image'] = GATEWAY_IMAGE
        service['volumes'] = ['./releases:/releases:rw']
        service['group_add'] = [str(release_stat.st_gid)]
        ota_path.write_text(yaml.safe_dump(ota, sort_keys=False))
        run(['sudo', 'chmod', '2775', str(HYBRID / 'releases')])
        edge_path = DEPLOY / 'edge-proxy.conf'
        edge = edge_path.read_text()
        if 'location ^~ /firmware/api/' not in edge:
            edge = edge.replace('    location / {', '''    location ^~ /firmware/api/ {
            set $firmware_gateway http://gateway:8080;
            proxy_pass $firmware_gateway;
            client_max_body_size 7m;
            proxy_request_buffering off;
            proxy_http_version 1.1;
            proxy_set_header Host $host;
            proxy_connect_timeout 10s;
            proxy_read_timeout 120s;
            proxy_send_timeout 120s;
        }
        location / {''', 1)
        edge_path.write_text(edge)
        gateway_compose = ['docker', 'compose', '-f', 'compose.yaml', '-f', 'monitor-timeout.override.yaml', '-f', 'ota.override.yaml']
        run(gateway_compose + ['config', '--quiet'], cwd=HYBRID)
        run(['docker', 'compose', 'config', '--quiet'])
        run(['docker', 'exec', 'xiaozhi-edge-proxy-1', 'nginx', '-t'])
        # 音乐服务使用宿主机代码挂载，必须同步挂载源，镜像内 COPY 不会覆盖挂载。
        shutil.copy2(music_context / 'app.py', DEPLOY / 'music-library/app.py')
        for name in ('firmware.html', 'firmware.js', 'firmware.css', 'entry.js'):
            shutil.copy2(music_context / 'static' / name, DEPLOY / 'music-library/static' / name)
        run(gateway_compose + ['up', '-d', '--no-deps', 'gateway'], cwd=HYBRID)
        run(['docker', 'compose', 'up', '-d', '--no-deps', '--no-build', 'music-library'])
        run(['docker', 'exec', 'xiaozhi-edge-proxy-1', 'nginx', '-s', 'reload'])
        for _ in range(12):
            health = subprocess.run(
                ['docker', 'exec', 'xiaozhi-hybrid-gateway-1', 'python', '-c',
                 "import urllib.request; urllib.request.urlopen('http://127.0.0.1:8080/health')"],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            if health.returncode == 0:
                break
            time.sleep(2)
        else:
            raise RuntimeError('OTA 网关健康检查失败')
        if (HYBRID / 'releases/current.json').read_bytes() != before_catalog:
            raise RuntimeError('发布清单发生意外改变')
    except Exception:
        shutil.copy2(backup / 'deploy-compose.yaml', compose_path)
        shutil.copy2(backup / 'deploy-edge-proxy.conf', edge_path)
        shutil.copy2(backup / 'hybrid-ota.override.yaml', ota_path)
        shutil.copy2(backup / 'music-app.py', DEPLOY / 'music-library/app.py')
        shutil.copy2(backup / 'entry.js', DEPLOY / 'music-library/static/entry.js')
        run(['sudo', 'chmod', format(release_stat.st_mode & 0o7777, 'o'), str(HYBRID / 'releases')])
        run(gateway_compose + ['up', '-d', '--no-deps', 'gateway'], cwd=HYBRID)
        run(['docker', 'compose', 'up', '-d', '--no-deps', '--no-build', 'music-library'])
        run(['docker', 'exec', 'xiaozhi-edge-proxy-1', 'nginx', '-s', 'reload'])
        raise
    for name in ('gateway.py', 'firmware.py', 'firmware_admin.py'):
        shutil.copy2(gateway_context / name, HYBRID / name)
    dockerfile = HYBRID / 'Dockerfile'
    text = dockerfile.read_text()
    if 'firmware_admin.py' not in text:
        dockerfile.write_text(text.replace('gateway.py lights.py firmware.py',
                                          'gateway.py lights.py firmware.py firmware_admin.py', 1))
    for name in ('firmware.html', 'firmware.js', 'firmware.css', 'entry.js'):
        shutil.copy2(music_context / 'static' / name, DEPLOY / 'music-library/static' / name)
    (SOURCE / 'deployment.json').write_text(json.dumps({'backup': str(backup), 'gatewayImage': GATEWAY_IMAGE,
        'musicImage': MUSIC_IMAGE, 'firmwareCatalogUnchanged': True}, indent=2))
    print('Deployed: https://gateway.example.invalid/music-library/firmware.html', flush=True)


if __name__ == '__main__':
    main()
