"""与现有智控台共用登录鉴权的服务器音乐库。"""
import asyncio
import json
import logging
import os
import re
import shutil
import stat
import time
import unicodedata
import uuid
from datetime import datetime, timezone
from pathlib import Path
from urllib.parse import quote

from aiohttp import ClientSession, ClientTimeout, web

ROOT = Path(os.environ.get("MUSIC_ROOT", "/music"))
UPSTREAM = os.environ.get("MANAGER_URL", "http://web:8002/xiaozhi").rstrip("/")
STATIC = Path(__file__).parent / "static"
MAX_FILE = int(os.environ.get("MAX_FILE_BYTES", 50 * 1024 * 1024))
FORMATS = {".mp3", ".wav", ".p3"}
JSON_TYPE = "application/json"
LOG = logging.getLogger("music-library")
PREVIEWS = web.AppKey("previews", dict)
PREVIEW_TTL = 600


def fail(status, message):
    return web.json_response({"error": message}, status=status)


def validate_name(value):
    if not isinstance(value, str):
        raise ValueError("请填写文件名")
    name = unicodedata.normalize("NFC", value)
    if (not name or name != name.strip() or name.startswith(".")
            or any(c in name for c in '/\\<>:"|?*')
            or any(unicodedata.category(c).startswith("C") for c in name)
            or len(name.encode("utf-8")) > 240
            or Path(name).suffix.lower() not in FORMATS):
        raise ValueError("文件名不能包含路径或特殊符号，格式需为 MP3、WAV 或 P3")
    return name


def song_path(name):
    path = ROOT / validate_name(name)
    try:
        if not stat.S_ISREG(path.lstat().st_mode):
            raise ValueError("该文件不可访问")
    except FileNotFoundError:
        raise web.HTTPNotFound(text="歌曲不存在")
    return path


def describe(path):
    info = path.stat()
    return {"name": path.name, "title": path.stem,
            "format": path.suffix[1:].upper(), "size": info.st_size,
            "modified": datetime.fromtimestamp(info.st_mtime, timezone.utc).isoformat(),
            "preview": path.suffix.lower() in {".mp3", ".wav"}}


@web.middleware
async def errors(request, handler):
    try:
        response = await handler(request)
    except ValueError as exc:
        response = fail(400, str(exc))
    except web.HTTPException as exc:
        response = fail(exc.status, exc.text)
    except Exception:
        LOG.exception("音乐库请求处理失败: %s %s", request.method, request.path)
        response = fail(500, "操作失败，请稍后重试")
    response.headers["X-Content-Type-Options"] = "nosniff"
    response.headers["Referrer-Policy"] = "same-origin"
    response.headers["Cache-Control"] = "no-store"
    return response


@web.middleware
async def authenticate(request, handler):
    if not request.path.startswith("/music-library/api/"):
        return await handler(request)
    auth = request.headers.get("Authorization", "")
    if not auth and request.method in {"GET", "HEAD"} and request.match_info.route.name == "audio":
        grant = request.app[PREVIEWS].get(request.cookies.get("xz_music_preview", ""))
        if (grant and grant["expires"] > time.monotonic()
                and grant["name"] == request.match_info.get("name")):
            auth = grant["authorization"]
    if not re.fullmatch(r"Bearer [A-Za-z0-9._~-]{1,256}", auth):
        return fail(401, "请先登录智控台")
    # 每次向已有管理后端确认会话，退出或过期的凭据不会继续获得访问权。
    try:
        async with request.app["client"].get(
                UPSTREAM + "/user/info", headers={"Authorization": auth}) as res:
            data = await res.json(content_type=None)
            user = data.get("data")
            if res.status != 200 or data.get("code") != 0 or not isinstance(user, dict):
                return fail(401, "登录已过期，请重新登录")
    except (OSError, asyncio.TimeoutError, ValueError):
        return fail(503, "登录服务暂时不可用，请稍后重试")
    request["user"] = user
    request["admin"] = user.get("superAdmin") in (1, True)
    if request.method not in {"GET", "HEAD"}:
        if not request["admin"] and request.match_info.route.name != "preview":
            return fail(403, "只有管理员可以管理共享音乐库")
        origin = request.headers.get("Origin")
        allowed = os.environ.get("PUBLIC_ORIGIN", "https://gateway.example.invalid")
        if origin and origin != allowed:
            return fail(403, "请求来源不允许")
    return await handler(request)


async def session(request):
    return web.json_response({"admin": request["admin"], "maxFileBytes": MAX_FILE,
                              "uploadFormats": ["mp3", "wav"]})


async def list_songs(request):
    songs = [describe(p) for p in ROOT.iterdir()
             if not p.name.startswith(".") and p.suffix.lower() in FORMATS
             and stat.S_ISREG(p.lstat().st_mode)]
    songs.sort(key=lambda s: s["name"].casefold())
    return web.json_response({"songs": songs, "totalBytes": sum(s["size"] for s in songs)})


async def probe(path, suffix):
    proc = await asyncio.create_subprocess_exec(
        "ffprobe", "-v", "error", "-protocol_whitelist", "file,pipe",
        "-show_entries", "format=format_name,duration:stream=codec_type,codec_name",
        "-of", "json", str(path), stdout=asyncio.subprocess.PIPE,
        stderr=asyncio.subprocess.DEVNULL)
    try:
        output, _ = await asyncio.wait_for(proc.communicate(), timeout=12)
    except (asyncio.TimeoutError, asyncio.CancelledError):
        proc.kill()
        await proc.wait()
        raise ValueError("音频检查超时，请检查文件是否完整")
    if proc.returncode:
        raise ValueError("文件不是有效的 MP3/WAV 音频")
    try:
        data = json.loads(output)
        streams = data.get("streams", [])
        formats = data.get("format", {}).get("format_name", "").split(",")
        audio = [s for s in streams if s.get("codec_type") == "audio"]
        expected = "mp3" if suffix == ".mp3" else "wav"
        if len(audio) != 1 or expected not in formats or float(data["format"]["duration"]) <= 0:
            raise ValueError()
    except (KeyError, TypeError, ValueError):
        raise ValueError("音频格式与扩展名不符，或文件内容不完整")


async def upload(request):
    async with request.app["uploads"]:
        if request.content_type != "multipart/form-data":
            return fail(400, "请使用文件上传表单")
        if shutil.disk_usage(ROOT).free < MAX_FILE + 256 * 1024 * 1024:
            return fail(507, "服务器可用空间不足，请先整理音乐库")
        reader = await request.multipart()
        field = await reader.next()
        if field is None or field.name != "file" or not field.filename:
            return fail(400, "请选择音乐文件")
        name = validate_name(field.filename)
        suffix = Path(name).suffix.lower()
        if suffix not in {".mp3", ".wav"}:
            return fail(400, "上传支持 MP3 或 WAV")
        temp = ROOT / ".incoming" / (uuid.uuid4().hex + suffix)
        total = 0
        try:
            with temp.open("xb") as output:
                while True:
                    chunk = await field.read_chunk(64 * 1024)
                    if not chunk:
                        break
                    total += len(chunk)
                    if total > MAX_FILE:
                        return fail(413, "单首歌曲不能超过 50 MB")
                    output.write(chunk)
                output.flush()
                os.fsync(output.fileno())
            if not total:
                return fail(400, "不能上传空文件")
            if await reader.next() is not None:
                return fail(400, "每次请求只允许上传一首歌曲")
            await probe(temp, suffix)
            async with request.app["lock"]:
                try:
                    # 同一磁盘的硬链接一次发布完整文件；已有歌曲永不被覆盖。
                    os.link(temp, ROOT / name)
                except FileExistsError:
                    return fail(409, "已有同名歌曲，请先修改文件名")
            LOG.info("upload user=%s name=%s size=%s", request["user"].get("id"), name, total)
            return web.json_response(describe(ROOT / name), status=201)
        finally:
            temp.unlink(missing_ok=True)


async def audio(request):
    path = song_path(request.match_info["name"])
    if path.suffix.lower() == ".p3":
        return fail(400, "P3 文件仅支持设备播放，请使用 MP3/WAV 进行网页试听")
    return web.FileResponse(path, headers={
        "Content-Type": "audio/mpeg" if path.suffix.lower() == ".mp3" else "audio/wav"})


async def preview(request):
    path = song_path(request.match_info["name"])
    if path.suffix.lower() == ".p3":
        return fail(400, "P3 文件仅支持设备播放")
    grants = request.app[PREVIEWS]
    now = time.monotonic()
    for key in list(grants):
        if grants[key]["expires"] <= now:
            del grants[key]
    if len(grants) >= 512:
        del grants[min(grants, key=lambda key: grants[key]["expires"])]
    ticket = uuid.uuid4().hex + uuid.uuid4().hex
    grants[ticket] = {"name": path.name, "expires": now + PREVIEW_TTL,
                      "authorization": request.headers["Authorization"]}
    url = "/music-library/api/songs/" + quote(path.name, safe="") + "/audio"
    response = web.json_response({"audioUrl": url})
    # 原登录凭据只保存在服务内存。短期 Cookie 仅能读取这一首歌，
    # 不进入 URL，也不能用于列表或写操作；每次 Range 仍检查原登录会话。
    response.set_cookie("xz_music_preview", ticket, max_age=PREVIEW_TTL,
                        path=url, secure=os.environ.get("PUBLIC_ORIGIN", "https://gateway.example.invalid").startswith("https://"),
                        httponly=True, samesite="Strict")
    return response


async def rename(request):
    data = await request.json()
    if not isinstance(data, dict):
        return fail(400, "请求格式无效")
    source_name = validate_name(data.get("name"))
    target_name = validate_name(data.get("newName"))
    if Path(source_name).suffix.lower() != Path(target_name).suffix.lower():
        return fail(400, "重命名不能改变音频格式")
    async with request.app["lock"]:
        source = song_path(source_name)
        if source_name == target_name:
            return web.json_response(describe(source))
        target = ROOT / target_name
        try:
            os.link(source, target)
        except FileExistsError:
            return fail(409, "已有同名歌曲")
        source.unlink()
    LOG.info("rename user=%s name=%s new_name=%s", request["user"].get("id"), source_name, target_name)
    return web.json_response(describe(target))


async def delete(request):
    name = validate_name(request.match_info["name"])
    async with request.app["lock"]:
        source = song_path(name)
        ident = uuid.uuid4().hex
        folder = ROOT / ".trash" / ident
        folder.mkdir()
        metadata = {"id": ident, "name": name,
                    "deletedAt": datetime.now(timezone.utc).isoformat()}
        try:
            (folder / "record.json").write_text(json.dumps(metadata, ensure_ascii=False), encoding="utf-8")
            source.rename(folder / name)
        except Exception:
            shutil.rmtree(folder)
            raise
    LOG.info("trash user=%s name=%s", request["user"].get("id"), name)
    return web.json_response(metadata)


async def trash(request):
    if not request["admin"]:
        return fail(403, "只有管理员可以查看回收站")
    records = []
    for folder in (ROOT / ".trash").iterdir():
        if not re.fullmatch(r"[0-9a-f]{32}", folder.name) or folder.is_symlink():
            continue
        try:
            item = json.loads((folder / "record.json").read_text(encoding="utf-8"))
            name = validate_name(item["name"])
            path = folder / name
            if stat.S_ISREG(path.lstat().st_mode):
                records.append({**item, "size": path.stat().st_size})
        except (OSError, ValueError, KeyError):
            continue
    records.sort(key=lambda s: s["deletedAt"], reverse=True)
    return web.json_response({"songs": records})


async def restore(request):
    ident = request.match_info["id"]
    if not re.fullmatch(r"[0-9a-f]{32}", ident):
        return fail(400, "回收站记录无效")
    async with request.app["lock"]:
        folder = ROOT / ".trash" / ident
        if not folder.is_dir() or folder.is_symlink():
            return fail(404, "回收站记录不存在")
        data = json.loads((folder / "record.json").read_text(encoding="utf-8"))
        name = validate_name(data["name"])
        source = folder / name
        if not stat.S_ISREG(source.lstat().st_mode):
            return fail(400, "回收站文件不可访问")
        try:
            os.link(source, ROOT / name)
        except FileExistsError:
            return fail(409, "音乐库已有同名歌曲，请先重命名该歌曲")
        shutil.rmtree(folder)
    return web.json_response(describe(ROOT / name))


async def static(request):
    name = request.match_info.get("file", "index.html")
    expression_png = re.fullmatch(r"expression-(?:neutral|happy|laughing|funny|sad|angry|crying|loving|embarrassed|surprised|shocked|thinking|winking|cool|relaxed|delicious|kissy|confident|sleepy|silly|confused)\.png", name)
    if not expression_png and name not in {"index.html", "library.js", "library.css", "entry.js",
                    "monitor.html", "monitor.js", "monitor.css", "monitor-worklet.js",
                    "lights.html", "lights.js", "lights.css",
                    "firmware.html", "firmware.js", "firmware.css",
                    "expressions.html", "expressions.js", "expressions.css"}:
        raise web.HTTPNotFound()
    response = web.FileResponse(STATIC / name)
    # connect-src 必须放行监控 WebSocket：页面同源，实际请求为 wss://<当前主机>/monitor/api/ws。
    # CSP 依据访问来源生成，支持不同的域名和端口。
    # 表现为"监控连接失败"，且无法从界面看出是 CSP 拒绝。
    response.headers["Content-Security-Policy"] = (
        "default-src 'self'; script-src 'self'; style-src 'self'; "
        "media-src 'self' blob:; img-src 'self' data: blob:; "
        "connect-src 'self' ws: wss:; worker-src 'self' blob:; object-src 'none'; "
        "base-uri 'none'; frame-ancestors 'self'")
    return response


async def lifecycle(app):
    ROOT.mkdir(parents=True, exist_ok=True)
    for folder in [".trash", ".incoming"]:
        (ROOT / folder).mkdir(exist_ok=True)
    # 中断的上传未对曲库发布；启动时清理遗留临时文件。
    for path in (ROOT / ".incoming").iterdir():
        if path.is_file() and not path.is_symlink():
            path.unlink()
    app["client"] = ClientSession(timeout=ClientTimeout(total=15), trust_env=False)
    yield
    await app["client"].close()


def create_app():
    app = web.Application(client_max_size=MAX_FILE + 1024 * 1024,
                          middlewares=[errors, authenticate])
    app["lock"] = asyncio.Lock()
    app["uploads"] = asyncio.Semaphore(2)
    app[PREVIEWS] = {}
    app.cleanup_ctx.append(lifecycle)
    base = "/music-library"
    app.router.add_get("/health", lambda request: web.json_response({"status": "ok"}))
    app.router.add_get(base + "/api/session", session)
    app.router.add_get(base + "/api/songs", list_songs)
    app.router.add_post(base + "/api/upload", upload)
    app.router.add_post(base + "/api/rename", rename)
    app.router.add_get(base + "/api/trash", trash)
    app.router.add_post(base + "/api/trash/{id}/restore", restore)
    app.router.add_post(base + "/api/songs/{name}/preview", preview, name="preview")
    app.router.add_get(base + "/api/songs/{name}/audio", audio, name="audio")
    app.router.add_delete(base + "/api/songs/{name}", delete)
    app.router.add_get(base + "/", static)
    app.router.add_get(base + "/{file}", static)
    return app


if __name__ == "__main__":
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
    web.run_app(create_app(), host="0.0.0.0", port=8090, access_log=None)
