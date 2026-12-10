"""生成独立配置分区和后台注册记录；输出目录应位于源码树之外。"""
import argparse
import csv
import json
from pathlib import Path
import re
import secrets
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--mac", required=True)
    parser.add_argument("--idf", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--wifi", type=Path, help='可选私有JSON文件：{"ssid":"...","password":"..."}')
    parser.add_argument("--speaker", help="可选，初次绑定的小智MAC")
    parser.add_argument("--name", default="灯")
    parser.add_argument("--uri", required=True, help="MQTT Broker 地址，如 mqtts://gateway.example.invalid:8884")
    args = parser.parse_args()
    compact = args.mac.lower().replace(":", "").replace("-", "")
    if not re.fullmatch("[a-f0-9]{12}", compact):
        parser.error("MAC格式不正确")
    device = ":".join(compact[i:i+2] for i in range(0,12,2))
    args.out.mkdir(parents=True, exist_ok=True)
    record = args.out / "light-registration.json"
    if record.exists():
        registration = json.loads(record.read_text(encoding="utf-8"))
        if registration["mac"] != device:
            parser.error("输出目录属于另一块设备，请另选目录")
    else:
        registration = {"mac":device,"password":secrets.token_urlsafe(36),"claim":secrets.token_urlsafe(15),
                        "speaker":args.speaker,"name":args.name}
        record.write_text(json.dumps(registration, ensure_ascii=False),encoding="utf-8")
    values = {"mac":compact,"mqtt_uri":args.uri,"mqtt_username":"light_"+compact,"mqtt_password":registration["password"]}
    if args.wifi:
        wifi = json.loads(args.wifi.read_text(encoding="utf-8"))
        if not isinstance(wifi.get("ssid"),str) or not 1 <= len(wifi["ssid"].encode()) <= 32 or not isinstance(wifi.get("password"),str) or len(wifi["password"].encode()) > 64:
            parser.error("Wi-Fi字段或长度不正确")
        values.update(wifi_ssid=wifi["ssid"],wifi_password=wifi["password"])
    with (args.out/"device-config.csv").open("w",encoding="utf-8",newline="") as file:
        writer = csv.writer(file); writer.writerow(["key","type","encoding","value"]); writer.writerow(["device","namespace","",""])
        for key,value in values.items(): writer.writerow([key,"data","string",value])
    subprocess.run([sys.executable,str(args.idf/"components/nvs_flash/nvs_partition_generator/nvs_partition_gen.py"),
        "generate",str(args.out/"device-config.csv"),str(args.out/"device-config.bin"),"0x10000"],check=True)
    (args.out/"binding.txt").write_text("灯光MAC："+device+"\n绑定码："+registration["claim"]+"\n",encoding="utf-8")
    print("配置已生成。将device-config.bin烧录到0x1f0000；注册记录和绑定码含私有凭据，请妥善保存。")


if __name__ == "__main__":
    main()
