"""对现场运行代码只追加表情功能；检查每个锚点，保留 OTA 等已有修改。"""
import difflib
import hashlib
import json
import shutil
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WORK = ROOT/'output/expression_web_2026-10-13'
PACKAGE = WORK/'package'


def replace(text, old, new):
    if text.count(old) != 1:
        raise RuntimeError('现场代码锚点不唯一：'+old[:70])
    return text.replace(old,new,1)


def main():
    PACKAGE.mkdir(exist_ok=True)
    source = (WORK/'gateway-running.py').read_text(encoding='utf-8')
    source = replace(source,'from lights import Lights, light_errors, PREFIX as LIGHT_PREFIX',
                     'from lights import Lights, light_errors, PREFIX as LIGHT_PREFIX\nfrom expressions import Expressions, expression_errors')
    source = replace(source,'    hello_complete: bool = False','    hello_complete: bool = False\n    expression_config: bool = False')
    source = replace(source,'        self.lights = Lights(self)','        self.lights = Lights(self)\n        self.expressions = Expressions(self)')
    source = replace(source,'middlewares=[firmware_errors, light_errors])',
                     'middlewares=[expression_errors, firmware_errors, light_errors])\n        app.add_routes(self.expressions.routes())')
    source = replace(source,'                else:\n                    if data.get("type") == "monitor":',
                     '                else:\n                    if data.get("type") == "expression":\n                        self.expressions.receive(session, data)\n                        continue\n                    if data.get("type") == "monitor":')
    source = replace(source,'                    if data.get("type") == "hello":\n                        data["transport"] = "websocket"\n                        data["version"] = 1',
                     '                    if data.get("type") == "hello":\n                        session.expression_config = data.get("features", {}).get("expression_config") == 1\n                        data["transport"] = "websocket"\n                        data["version"] = 1')
    source = replace(source,'        # 监控媒体只在设备与网页之间转发。',
                     '            if message.type == aiohttp.WSMsgType.TEXT and data.get("type") == "hello":\n                try:\n                    await self.expressions.push(session)\n                except (OSError, ValueError, ConnectionError, asyncio.TimeoutError, aiomqtt.MqttError):\n                    LOG.warning("Expression config sync failed; keeping voice session")\n        # 监控媒体只在设备与网页之间转发。')
    compile(source,'gateway.py','exec')
    (PACKAGE/'gateway.py').write_text(source,encoding='utf-8')
    delta=list(difflib.unified_diff(source.splitlines(),(ROOT/'gateway/gateway.py').read_text(encoding='utf-8').splitlines()))
    (WORK/'gateway-local-diff.txt').write_text('\n'.join(delta),encoding='utf-8')
    print('现场与工程网关代码差异行数：',len(delta))
    # app.py 使用部署目录最新代码，避免覆盖尚未重启生效的网页改动。
    app=(WORK/'music-live.py').read_text(encoding='utf-8')
    app=replace(app,'    if name not in {"index.html",',
                '    expression_png = re.fullmatch(r"expression-(?:'+ '|'.join(p.stem[11:] for p in (ROOT/'server/music-library/static').glob('expression-*.png'))+')\\.png", name)\n    if not expression_png and name not in {"expressions.html", "expressions.js", "expressions.css", "index.html",')
    compile(app,'app.py','exec')
    (PACKAGE/'app.py').write_text(app,encoding='utf-8')
    entry=(WORK/'entry-live.js').read_text(encoding='utf-8')
    entry=replace(entry,'    nav.append(lights);','''    nav.append(lights);
    const expressions = link.cloneNode(false);
    expressions.removeAttribute('data-music-library');
    expressions.dataset.expressionManagement = 'true';
    expressions.textContent = '表情管理';
    expressions.href = '/music-library/expressions.html';
    nav.append(expressions);''')
    (PACKAGE/'entry.js').write_text(entry,encoding='utf-8')
    edge=(WORK/'edge-live.conf').read_text(encoding='utf-8')
    edge=replace(edge,'    location ^~ /lights/api/ {','''    location ^~ /expressions/api/ {
        set $expression_gateway http://gateway:8080;
        proxy_pass $expression_gateway;
        proxy_http_version 1.1;
        proxy_set_header Host $host;
        proxy_read_timeout 30s;
    }
    location ^~ /lights/api/ {''')
    (PACKAGE/'edge-proxy.conf').write_text(edge,encoding='utf-8')
    for source,name in [(ROOT/'gateway/expressions.py','expressions.py'),
                        (ROOT/'server/chat-emotions/emotion_policy.py','emotion_policy.py'),
                        (ROOT/'server/expression-web/deploy.py','deploy.py'),
                        (ROOT/'server/expression-web/production_smoke.py','production_smoke.py')]:
        shutil.copyfile(source,PACKAGE/name)
    static=PACKAGE/'static'
    static.mkdir(exist_ok=True)
    for p in (ROOT/'server/music-library/static').glob('expression*'):
        shutil.copyfile(p,static/p.name)
    manifest={name:hashlib.sha256((WORK/source).read_bytes()).hexdigest() for name,source in
              [('gateway.py','gateway-running.py'),('app.py','music-live.py'),('entry.js','entry-live.js'),('edge-proxy.conf','edge-live.conf')]}
    (PACKAGE/'expected.json').write_text(json.dumps(manifest,indent=2),encoding='utf-8')


if __name__=='__main__':
    main()
