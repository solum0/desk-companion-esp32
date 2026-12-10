"""服务器执行：核对当前源码、备份并只重建语音服务；失败时自动回退。"""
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

BASE = Path(os.environ["XIAOZHI_DEPLOY_ROOT"])
STAGE = Path(sys.argv[1]).resolve()
ROOT = "/opt/xiaozhi-esp32-server/"
TARGETS = {"connection.py": "core/connection.py", "textUtils.py": "core/utils/textUtils.py",
           "agent-base-prompt.txt": "agent-base-prompt.txt", "emotion_policy.py": "core/utils/emotion_policy.py"}


def health():
    for _ in range(24):
        info = json.loads(subprocess.check_output(["docker", "inspect", "xiaozhi-voice-1"]))[0]
        if info["State"].get("Health", {}).get("Status") == "healthy":
            return
        if not info["State"]["Running"]:
            break
        time.sleep(2)
    raise RuntimeError("Voice service did not become healthy")


manifest = json.loads((STAGE / "patch/manifest.json").read_text())
for name, expected in manifest.items():
    code = "from pathlib import Path; import hashlib; print(hashlib.sha256(Path(" + repr(ROOT + TARGETS[name]) + ").read_bytes()).hexdigest())"
    current = subprocess.check_output(["docker", "exec", "xiaozhi-voice-1", "python", "-c", code], text=True).strip()
    if current != expected["original_sha256"]:
        raise RuntimeError("Running backend changed after inspection: " + name)
    if hashlib.sha256((STAGE / "patch" / name).read_bytes()).hexdigest() != expected["sha256"]:
        raise RuntimeError("Staged patch checksum mismatch: " + name)

compose = BASE / "compose.yaml"
backup = BASE / "backups" / ("chat-emotions-" + datetime.datetime.now().strftime("%Y%m%d-%H%M%S"))
backup.mkdir(mode=0o700)
shutil.copy2(compose, backup / "compose.yaml")
for name in manifest:
    subprocess.run(["docker", "cp", "xiaozhi-voice-1:" + ROOT + TARGETS[name], str(backup / name)], check=True)
policy = BASE / "voice/data/emotion-policy.json"
if policy.exists():
    shutil.copy2(policy, backup / policy.name)
shutil.copy2(STAGE / "emotion-policy.json", policy)
destination = BASE / "voice/emotions"
destination.mkdir(exist_ok=True)
for name in TARGETS:
    shutil.copy2((STAGE / "patch" / name) if name in manifest else STAGE / name, destination / name)
config = yaml.safe_load(compose.read_text())
mounts = config["services"]["voice"].setdefault("volumes", [])
for name, relative in TARGETS.items():
    target = ROOT + relative
    if any((isinstance(m, str) and ":" + target + ":" in m) or
           (isinstance(m, dict) and m.get("target") == target) for m in mounts):
        raise RuntimeError("A mount already owns the patched backend file: " + target)
    mounts.append("./voice/emotions/" + name + ":" + target + ":ro")
compose.write_text(yaml.safe_dump(config, sort_keys=False, allow_unicode=True))
try:
    subprocess.run(["docker", "compose", "config", "--quiet"], cwd=BASE, check=True)
    subprocess.run(["docker", "compose", "up", "-d", "--no-deps", "--pull", "never", "--force-recreate", "voice"], cwd=BASE, check=True)
    health()
    subprocess.run(["docker", "exec", "xiaozhi-voice-1", "python", "-c",
                    "from core.utils.emotion_policy import EmotionBuffer; from core.utils.textUtils import send_emotion; "
                    "assert EmotionBuffer().feed('😔') == ('😔','sad'); print('Voice emotion imports and policy OK')"], check=True)
except BaseException:
    shutil.copy2(backup / "compose.yaml", compose)
    if (backup / policy.name).exists():
        shutil.copy2(backup / policy.name, policy)
    subprocess.run(["docker", "compose", "up", "-d", "--no-deps", "--pull", "never", "--force-recreate", "voice"], cwd=BASE, check=True)
    raise
(destination / "last-backup.txt").write_text(str(backup) + "\n")
print("Backend emotion deployment healthy; rollback:", backup)
