"""服务器端部署：校验当前源码、备份、重建 voice 服务；失败自动恢复。"""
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
ROOT = "/opt/xiaozhi-esp32-server/"
TARGETS = {"connection.py": "core/connection.py",
           "receiveAudioHandle.py": "core/handle/receiveAudioHandle.py",
           "persistent_connection.py": "core/utils/persistent_connection.py"}


def health():
    for _ in range(25):
        info = json.loads(subprocess.check_output(["docker", "inspect", "xiaozhi-voice-1"]))[0]
        if info["State"].get("Health", {}).get("Status") == "healthy":
            return
        if not info["State"]["Running"]:
            break
        time.sleep(2)
    raise RuntimeError("Voice service did not become healthy")


def deploy(stage, devices):
    manifest = json.loads((stage / "patch/manifest.json").read_text())
    for name, relative in TARGETS.items():
        source = (stage / "patch" / name).read_bytes()
        if hashlib.sha256(source).hexdigest() != manifest[name]["sha256"]:
            raise RuntimeError("Staged checksum mismatch: " + name)
        if manifest[name]["original_sha256"]:
            code = "from pathlib import Path; import hashlib; print(hashlib.sha256(Path(" + repr(ROOT + relative) + ").read_text().encode()).hexdigest())"
            current = subprocess.check_output(["docker", "exec", "xiaozhi-voice-1", "python", "-c", code], text=True).strip()
            if current != manifest[name]["original_sha256"]:
                raise RuntimeError("Live source changed since inspection: " + name)

    compose = BASE / "compose.yaml"
    config = yaml.safe_load(compose.read_text())
    voice = config["services"]["voice"]
    mounts = voice.setdefault("volumes", [])
    destination = BASE / "voice/persistent"
    destination.mkdir(exist_ok=True)
    destinations = {"connection.py": BASE / "voice/emotions/connection.py",
                    "receiveAudioHandle.py": destination / "receiveAudioHandle.py",
                    "persistent_connection.py": destination / "persistent_connection.py"}
    for name, relative in TARGETS.items():
        target = ROOT + relative
        owners = [mount for mount in mounts if
                  (isinstance(mount, str) and ":" + target + ":" in mount) or
                  (isinstance(mount, dict) and mount.get("target") == target)]
        expected = "./" + str(destinations[name].relative_to(BASE)) + ":" + target + ":ro"
        if owners and owners != [expected]:
            raise RuntimeError("Unexpected mount owner: " + relative)
        if not owners:
            mounts.append(expected)
    environment = voice.setdefault("environment", {})
    if not isinstance(environment, dict):
        raise RuntimeError("Expected mapping for voice environment")
    environment["XIAOZHI_PERSISTENT_DEVICE_IDS"] = ",".join(devices)

    backup = BASE / "backups" / ("voice-idle-" + datetime.datetime.now().strftime("%Y%m%d-%H%M%S"))
    backup.mkdir(mode=0o700)
    shutil.copy2(compose, backup / "compose.yaml")
    existed = {}
    for name, path in destinations.items():
        existed[name] = path.exists()
        if path.exists():
            shutil.copy2(path, backup / name)
    (backup / "destinations.json").write_text(json.dumps(
        {name: {"path": str(path), "existed": existed[name]} for name, path in destinations.items()}, indent=2))
    print("Rollback backup:", backup, flush=True)

    try:
        for name, path in destinations.items():
            shutil.copy2(stage / "patch" / name, path)
        compose.write_text(yaml.safe_dump(config, sort_keys=False, allow_unicode=True))
        subprocess.run(["docker", "compose", "config", "--quiet"], cwd=BASE, check=True)
        subprocess.run(["docker", "compose", "up", "-d", "--no-deps", "--pull", "never", "--force-recreate", "voice"], cwd=BASE, check=True)
        health()
        code = "from core.connection import ConnectionHandler; from core.utils.persistent_connection import PersistentConnectionPolicy; "
        code += "assert PersistentConnectionPolicy().devices == " + repr(frozenset(devices)) + "; print('Live policy imports and device scope verified')"
        subprocess.run(["docker", "exec", "xiaozhi-voice-1", "python", "-c", code], check=True)
    except BaseException:
        shutil.copy2(backup / "compose.yaml", compose)
        for name, path in destinations.items():
            if existed[name]:
                shutil.copy2(backup / name, path)
            elif path.exists():
                path.unlink()
        subprocess.run(["docker", "compose", "up", "-d", "--no-deps", "--pull", "never", "--force-recreate", "voice"], cwd=BASE, check=True)
        health()
        raise
    (destination / "last-backup.txt").write_text(str(backup) + "\n")
    print("Persistent connection deployment healthy", flush=True)


if __name__ == "__main__":
    deploy(Path(sys.argv[1]).resolve(), [device.lower() for device in sys.argv[2:]])
