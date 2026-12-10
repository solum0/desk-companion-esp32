"""现场部署：备份、检查漂移、继承运行镜像，健康检查失败时恢复旧服务。"""
import datetime
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import time

import yaml

ROOT=Path(os.environ["XIAOZHI_DEPLOY_ROOT"])
PACKAGE=ROOT/'expression-web-stage-20261013/package'
HYBRID=ROOT/'hybrid'
IMAGE='xiaozhi-hybrid-gateway:expressions-web-20261013'


def run(args, cwd=ROOT):
    return subprocess.check_output(args,cwd=cwd,text=True).strip()


def compose_gateway():
    return ['docker','compose','-f',str(HYBRID/'compose.yaml'),'-f',str(HYBRID/'monitor-timeout.override.yaml'),'-f',str(HYBRID/'ota.override.yaml')]


def healthy(container):
    for _ in range(30):
        state=json.loads(run(['docker','inspect',container]))[0]['State']
        if state.get('Health',{}).get('Status')=='healthy':
            return
        if not state.get('Running'):
            break
        time.sleep(2)
    raise RuntimeError(container+' health check failed')


def main():
    expected=json.loads((PACKAGE/'expected.json').read_text())
    info=json.loads(run(['docker','inspect','xiaozhi-hybrid-gateway-1']))[0]
    actual=run(['docker','exec','xiaozhi-hybrid-gateway-1','sha256sum','/app/gateway.py']).split()[0]
    if actual!=expected['gateway.py']:
        raise RuntimeError('正在运行的网关已变更，请重新检查')
    files={'app.py':ROOT/'music-library/app.py','entry.js':ROOT/'music-library/static/entry.js',
           'edge-proxy.conf':ROOT/'edge-proxy.conf'}
    for key,path in files.items():
        if hashlib.sha256(path.read_bytes()).hexdigest()!=expected[key]:
            raise RuntimeError(key+' 已变更，请重新检查')
    override=HYBRID/'ota.override.yaml'
    override_before=override.read_bytes()
    backup=ROOT/'backups'/('expression-web-'+datetime.datetime.now().strftime('%Y%m%d-%H%M%S'))
    backup.mkdir(mode=0o700)
    voice_policy=ROOT/'voice/emotions/emotion_policy.py'
    targets={**files,'gateway.py':HYBRID/'gateway.py','emotion_policy.py':voice_policy,
             'ota.override.yaml':override}
    for name,path in targets.items():
        shutil.copyfile(path,backup/name)
    (backup/'gateway-running.py').write_text(run(['docker','exec','xiaozhi-hybrid-gateway-1','cat','/app/gateway.py'])+'\n')
    (backup/'image.txt').write_text(info['Config']['Image'])
    (backup/'policy-before.json').write_bytes((ROOT/'voice/data/emotion-policy.json').read_bytes())
    print('Backup:',backup,flush=True)
    run(['docker','image','tag',info['Image'],'xiaozhi-hybrid-gateway:expression-base-20261013'])
    (PACKAGE/'Dockerfile').write_text('FROM xiaozhi-hybrid-gateway:expression-base-20261013\nCOPY gateway.py expressions.py /app/\n')
    print('Building expression gateway from current runtime',flush=True)
    subprocess.run(['docker','build','-t',IMAGE,str(PACKAGE)],check=True)
    # 构建期间如果其他任务修改覆盖配置，保留其修改并停止本次部署。
    if override.read_bytes()!=override_before:
        raise RuntimeError('网关覆盖配置在构建时已变更')
    data_dir=ROOT/'voice/data/expression-settings'
    existed=data_dir.exists()
    if not existed:
        data_dir.mkdir()
        shutil.copyfile(ROOT/'voice/data/emotion-policy.json',data_dir/'emotion-policy.json')
        run(['sudo','chown','10001:10001',str(data_dir),str(data_dir/'emotion-policy.json')])
    originals=[]
    try:
        for name,path in files.items():
            shutil.copyfile(PACKAGE/name,path)
        shutil.copyfile(PACKAGE/'gateway.py',HYBRID/'gateway.py')
        shutil.copyfile(PACKAGE/'expressions.py',HYBRID/'expressions.py')
        shutil.copyfile(PACKAGE/'emotion_policy.py',voice_policy)
        for path in (PACKAGE/'static').iterdir():
            target=ROOT/'music-library/static'/path.name
            if target.exists():
                shutil.copyfile(target,backup/path.name)
                originals.append(path.name)
            shutil.copyfile(path,target)
        config=yaml.safe_load(override.read_text())
        service=config['services']['gateway']
        service['image']=IMAGE
        mount='../voice/data/expression-settings:/emotion-data'
        if mount not in service.setdefault('volumes',[]):
            service['volumes'].append(mount)
        override.write_text(yaml.safe_dump(config,sort_keys=False))
        print('Applying gateway, voice policy and management page',flush=True)
        run(compose_gateway()+['up','-d','--no-deps','--force-recreate','gateway'])
        run(['docker','compose','up','-d','--no-deps','--force-recreate','voice','music-library'])
        run(['docker','exec','xiaozhi-edge-proxy-1','nginx','-t'])
        run(['docker','exec','xiaozhi-edge-proxy-1','nginx','-s','reload'])
        for name in ['xiaozhi-hybrid-gateway-1','xiaozhi-voice-1','xiaozhi-music-library-1']:
            healthy(name)
        run(['docker','exec','xiaozhi-hybrid-gateway-1','python','-c',
             'from expressions import Expressions; from gateway import Gateway,Settings; g=Gateway(Settings.from_env()); assert len(g.expressions.current()["config"]["allowed"])>0; print("expression policy import OK")'])
        print('Deployment healthy; backup:',backup,flush=True)
        (ROOT/'expression-web-stage-20261013/last-backup.txt').write_text(str(backup))
    except Exception:
        print('Deployment failed; restoring previous services',flush=True)
        for name,path in targets.items():
            shutil.copyfile(backup/name,path)
        for name in originals:
            shutil.copyfile(backup/name,ROOT/'music-library/static'/name)
        # 当原覆盖文件与运行镜像存在漂移时，回滚按实际旧镜像恢复。
        rollback=backup/'rollback.override.yaml'
        rollback.write_text(yaml.safe_dump({'services':{'gateway':{'image':info['Config']['Image']}}}))
        run(compose_gateway()+['-f',str(rollback),'up','-d','--no-deps','--force-recreate','gateway'])
        run(['docker','compose','up','-d','--no-deps','--force-recreate','voice','music-library'])
        run(['docker','exec','xiaozhi-edge-proxy-1','nginx','-s','reload'])
        raise


if __name__=='__main__':
    main()
