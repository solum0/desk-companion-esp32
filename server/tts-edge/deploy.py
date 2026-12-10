"""服务器执行：备份后仅替换 Edge TTS 适配器，失败时恢复语音服务配置。"""
import datetime
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time

import yaml

BASE=Path(os.environ["XIAOZHI_DEPLOY_ROOT"])
STAGE=Path(sys.argv[1]).resolve()
TARGET="/opt/xiaozhi-esp32-server/core/providers/tts/edge.py"
original=BASE/"emoji-stage-20261012/original/edge.py"
code="from pathlib import Path; import hashlib; print(hashlib.sha256(Path("+repr(TARGET)+").read_bytes()).hexdigest())"
actual=subprocess.check_output(["docker","exec","xiaozhi-voice-1","python","-c",code],text=True).strip()
if actual!=hashlib.sha256(original.read_bytes()).hexdigest():
    raise RuntimeError("Edge adapter changed after inspection")
compile((STAGE/"edge.py").read_text(),"edge.py","exec")
compose=BASE/"compose.yaml"
config=yaml.safe_load(compose.read_text())
volumes=config["services"]["voice"]["volumes"]
if any((isinstance(m,str) and TARGET in m) or (isinstance(m,dict) and m.get("target")==TARGET) for m in volumes):
    raise RuntimeError("An existing mount owns the Edge adapter")
backup=BASE/"backups"/("edge-tts-"+datetime.datetime.now().strftime("%Y%m%d-%H%M%S"))
backup.mkdir(mode=0o700)
shutil.copy2(compose,backup/"compose.yaml")
shutil.copy2(original,backup/"edge.py")
destination=BASE/"voice/tts-edge"
destination.mkdir(exist_ok=True)
shutil.copy2(STAGE/"edge.py",destination/"edge.py")
volumes.append("./voice/tts-edge/edge.py:"+TARGET+":ro")
try:
    compose.write_text(yaml.safe_dump(config,sort_keys=False,allow_unicode=True))
    subprocess.run(["docker","compose","config","--quiet"],cwd=BASE,check=True)
    subprocess.run(["docker","compose","up","-d","--no-deps","--pull","never","--force-recreate","voice"],cwd=BASE,check=True)
    for _ in range(24):
        info=json.loads(subprocess.check_output(["docker","inspect","xiaozhi-voice-1"]))[0]
        if info["State"].get("Health",{}).get("Status")=="healthy": break
        time.sleep(2)
    else: raise RuntimeError("Voice health check did not pass")
    validation='''import asyncio,os
from core.providers.tts.edge import TTSProvider
async def main():
 provider=TTSProvider({"voice":"zh-CN-XiaoxiaoNeural","volume":"50"},True)
 data=await provider.text_to_speak("你好，语音连接已经恢复。",None)
 assert len(data)>1000
 print("Actual Edge provider audio bytes:",len(data))
asyncio.run(main())'''
    subprocess.run(["docker","exec","xiaozhi-voice-1","python","-c",validation],check=True)
except BaseException:
    shutil.copy2(backup/"compose.yaml",compose)
    subprocess.run(["docker","compose","up","-d","--no-deps","--pull","never","--force-recreate","voice"],cwd=BASE,check=True)
    raise
(destination/"last-backup.txt").write_text(str(backup)+"\n")
print("Edge TTS repair healthy; rollback:",backup)
