"""准备并原子发布按设备范围分发的 OTA 应用镜像；拒绝复用版本替换内容。"""
import argparse
import base64
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess

ROOT = Path(__file__).resolve().parents[1]
VERSION = re.compile(r"(?:0|[1-9][0-9]{0,5})\.(?:0|[1-9][0-9]{0,5})\.(?:0|[1-9][0-9]{0,5})\Z")
DEVICE = re.compile(r"[0-9a-f]{2}(?::[0-9a-f]{2}){5}\Z")


def prepare(binary, devices, output, development=False):
    image = Path(binary).read_bytes()
    if len(image) < 288 or len(image) > 6 * 1024 * 1024 or image[0] != 0xE9:
        raise ValueError("Not a supported application image")
    if struct.unpack_from("<H", image, 12)[0] != 9 or struct.unpack_from("<I", image, 32)[0] != 0xABCD5432:
        raise ValueError("Expected an ESP32-S3 app descriptor")
    version = image[48:80].split(b"\0")[0].decode("ascii")
    project = image[80:112].split(b"\0")[0].decode("ascii")
    if not VERSION.fullmatch(version) or project != "esp32_xiaozhi_ai":
        raise ValueError("Unexpected application version or project")
    devices = sorted(set(device.lower() for device in devices))
    if not devices or any(not DEVICE.fullmatch(device) for device in devices):
        raise ValueError("Explicit valid target devices are required")
    revision = subprocess.check_output(["git", "describe", "--always", "--dirty"], cwd=ROOT, text=True).strip()
    status = subprocess.check_output(["git", "status", "--porcelain", "--untracked-files=normal"], cwd=ROOT, text=True)
    if status and not development:
        raise ValueError("Production publication requires committed source; use --development for device-scoped validation")
    sha256 = hashlib.sha256(image).hexdigest()
    manifest = {"schema": 1, "version": version, "board": "desk_companion_s3", "chip": "esp32s3",
                "assets_version": 1, "size": len(image), "sha256": sha256}
    catalog = {"enabled": True, "devices": devices, "manifest": manifest,
               "source_revision": revision, "channel": "development" if development else "production"}
    directory = Path(output) / version
    directory.mkdir(parents=True, exist_ok=True)
    destination = directory / (version + ".bin")
    if destination.exists() and hashlib.sha256(destination.read_bytes()).hexdigest() != sha256:
        raise ValueError("A release version is immutable; increase the version macro")
    shutil.copyfile(binary, destination)
    (directory / "current.json").write_text(json.dumps(catalog, indent=2) + "\n", encoding="utf-8")
    return directory, catalog


def deploy(directory, catalog, server, key, root):
    options = ["-o", "BatchMode=yes", "-o", "IdentitiesOnly=yes", "-i", str(key)]
    version = catalog["manifest"]["version"]
    incoming = version + "." + catalog["manifest"]["sha256"][:12] + ".incoming"
    subprocess.run(["ssh", *options, server, "mkdir", "-p", root], check=True)
    subprocess.run(["scp", *options, str(directory / (version + ".bin")), server + ":" + root + "/" + incoming], check=True)
    encoded = base64.b64encode(json.dumps(catalog).encode()).decode()
    script = f'''
import base64,hashlib,json,os,time,uuid
from pathlib import Path
root=Path({root!r})
catalog=json.loads(base64.b64decode({encoded!r}))
version=catalog["manifest"]["version"]
incoming=root/{incoming!r}
destination=root/(version+".bin")
digest=hashlib.sha256(incoming.read_bytes()).hexdigest()
assert digest==catalog["manifest"]["sha256"]
assert incoming.stat().st_size==catalog["manifest"]["size"]
if destination.exists():
    assert hashlib.sha256(destination.read_bytes()).hexdigest()==digest, "Version already exists with different content"
    incoming.unlink()
else:
    incoming.chmod(0o644)
    os.replace(incoming,destination)
# 保留网页管理的其他设备分配和发布历史，命令行只更新明确选择的设备。
current_path=root/"current.json"
current=json.loads(current_path.read_text()) if current_path.exists() else {{}}
assignments=current.setdefault("assignments",{{}})
if current.get("enabled") is True:
    for device in current.get("devices",[]):
        assignments.setdefault(device,{{"enabled":True,"manifest":current["manifest"]}})
publication={{"id":uuid.uuid4().hex,"version":version,"devices":catalog["devices"],
             "createdAt":int(time.time()),"createdBy":"CLI"}}
for device in catalog["devices"]:
    assignments[device]={{"enabled":True,"manifest":catalog["manifest"],"publication_id":publication["id"]}}
current.setdefault("publications",[]).append(publication)
current["publications"]=current["publications"][-200:]
current.update(catalog)
temporary=root/(".current-"+uuid.uuid4().hex+".json")
temporary.write_text(json.dumps(current,indent=2)+"\\n")
temporary.chmod(0o644)
os.replace(temporary,current_path)
print("Published",version,"bytes",catalog["manifest"]["size"],"devices",len(catalog["devices"]))
'''
    subprocess.run(["ssh", *options, server, "python3", "-"], input=script, text=True, check=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--device", action="append", required=True)
    parser.add_argument("--out", type=Path, default=ROOT / "output/ota-releases")
    parser.add_argument("--development", action="store_true")
    parser.add_argument("--deploy", action="store_true")
    parser.add_argument("--server", default=os.getenv("OTA_SSH_TARGET"))
    parser.add_argument("--release-dir", default=os.getenv("OTA_RELEASE_DIR"))
    parser.add_argument("--key", type=Path, default=Path(os.environ.get("USERPROFILE", str(Path.home()))) / ".ssh/id_ed25519")
    args = parser.parse_args()
    if args.deploy and not (args.server and re.fullmatch(r"[\w.-]+@[\w.-]+", args.server)):
        parser.error("--deploy requires --server user@host or OTA_SSH_TARGET")
    if args.deploy and not (args.release_dir and re.fullmatch(r"/[A-Za-z0-9_./-]+", args.release_dir)):
        parser.error("--deploy requires an absolute --release-dir or OTA_RELEASE_DIR")
    directory, catalog = prepare(args.binary, args.device, args.out, args.development)
    print(json.dumps(catalog, indent=2))
    if args.deploy:
        deploy(directory, catalog, args.server, args.key, args.release_dir)
