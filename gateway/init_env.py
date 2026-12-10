"""生成独立网关的服务密钥，不覆盖已存在的部署凭据。"""
import os
import secrets
from pathlib import Path

target = Path(__file__).with_name(".env")
with target.open("x", encoding="utf-8") as stream:
    os.chmod(target, 0o600)
    stream.write("GATEWAY_INTERNAL_SECRET=" + secrets.token_urlsafe(48) + "\n")
    stream.write("GATEWAY_SERVICE_PASSWORD=" + secrets.token_urlsafe(48) + "\n")
print("Created .env; existing secrets are never overwritten.")
