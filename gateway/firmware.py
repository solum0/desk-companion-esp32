"""只读、按板型与设备范围下发的应用固件发布目录。"""
import hashlib
import json
import re
from pathlib import Path

VERSION = re.compile(r"(?:0|[1-9][0-9]{0,5})\.(?:0|[1-9][0-9]{0,5})\.(?:0|[1-9][0-9]{0,5})\Z")
MAC = re.compile(r"[0-9a-f]{2}(?::[0-9a-f]{2}){5}\Z")
PROJECT = "esp32_xiaozhi_ai"
BOARD = "desk_companion_s3"


class FirmwareCatalog:
    def __init__(self, root, public_origin):
        self.root = Path(root)
        self.public_origin = public_origin.rstrip("/")

    def path(self, version):
        if not VERSION.fullmatch(version):
            raise ValueError("Invalid version")
        path = self.root / (version + ".bin")
        if path.resolve().parent != self.root.resolve():
            raise ValueError("Invalid firmware path")
        return path

    @staticmethod
    def recognizes(body):
        return (isinstance(body, dict) and isinstance(body.get("application"), dict)
                and body["application"].get("name") == PROJECT
                and isinstance(body.get("board"), dict) and body["board"].get("type") == BOARD
                and isinstance(body.get("ota"), dict) and body["ota"].get("manifest_schema") == 1)

    def select(self, device, board, chip, assets_version, current):
        device = device.lower()
        if not MAC.fullmatch(device) or board != BOARD or chip != "esp32s3" or not VERSION.fullmatch(current):
            return None
        try:
            release = json.loads((self.root / "current.json").read_text(encoding="utf-8"))
            if not isinstance(release, dict):
                return None
            # 网页按设备发布优先；没有设备条目时继续兼容命令行旧清单。
            assignments = release.get("assignments", {})
            if device in assignments:
                assignment = assignments[device]
                release = {"enabled": assignment.get("enabled"), "devices": [device],
                           "manifest": assignment.get("manifest")}
            if release.get("enabled") is not True:
                return None
            devices = release["devices"]
            if not isinstance(devices, list) or not devices or device not in devices:
                return None
            manifest = dict(release["manifest"])
            version = manifest["version"]
            if not isinstance(version, str) or not VERSION.fullmatch(version):
                return None
            if tuple(map(int, version.split("."))) <= tuple(map(int, current.split("."))):
                return None
            if (type(manifest.get("schema")) is not int or manifest.get("schema") != 1
                    or manifest.get("board") != board or manifest.get("chip") != chip
                    or type(assets_version) is not int or type(manifest.get("assets_version")) is not int
                    or manifest.get("assets_version") != assets_version):
                return None
            size = manifest.get("size")
            sha256 = manifest.get("sha256", "")
            if (type(size) is not int or not 288 <= size <= 6 * 1024 * 1024
                    or not isinstance(sha256, str) or not re.fullmatch(r"[0-9a-f]{64}", sha256)):
                return None
            path = self.path(version)
            if path.stat().st_size != size or hashlib.sha256(path.read_bytes()).hexdigest() != sha256:
                return None
            manifest["url"] = self.public_origin + "/xiaozhi/hybrid/firmware/" + version + ".bin"
            return manifest
        except (OSError, ValueError, TypeError, KeyError):
            # 文件或目录暂时不可用时不下发半发布的固件，原聊天服务继续工作。
            return None

    def for_report(self, device, body):
        if not self.recognizes(body):
            return None
        return self.select(device, body["board"].get("type", ""), body["board"].get("name", ""),
                           body["ota"].get("assets_version"), body["application"].get("version", ""))
