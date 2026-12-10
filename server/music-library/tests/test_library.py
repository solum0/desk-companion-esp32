"""隔离验证权限、文件发布、路径限制和回收站；不访问生产数据。"""
import importlib.util
import io
import json
import os
import subprocess
import tempfile
import unittest
import wave
from pathlib import Path
from unittest.mock import patch

from aiohttp import FormData, web
from aiohttp.test_utils import TestClient, TestServer

spec = importlib.util.spec_from_file_location("music_library", Path(__file__).parents[1] / "app.py")
library = importlib.util.module_from_spec(spec)
spec.loader.exec_module(library)


class LibraryTests(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.original_root, self.original_upstream = library.ROOT, library.UPSTREAM
        library.ROOT = Path(self.temp.name)
        self.revoked = False

        async def auth(request):
            token = request.headers.get("Authorization")
            if self.revoked or token not in {"Bearer admin-test", "Bearer member-test"}:
                return web.json_response({"code": 401})
            return web.json_response({"code": 0, "data": {"id": 1, "superAdmin": int(token == "Bearer admin-test")}})

        mock = web.Application()
        mock.router.add_get("/user/info", auth)
        self.auth_server = TestServer(mock)
        await self.auth_server.start_server()
        library.UPSTREAM = str(self.auth_server.make_url("/" )).rstrip("/")
        self.client = TestClient(TestServer(library.create_app()))
        await self.client.start_server()
        self.headers = {"Authorization": "Bearer admin-test"}

    async def asyncTearDown(self):
        await self.client.close()
        await self.auth_server.close()
        library.ROOT, library.UPSTREAM = self.original_root, self.original_upstream
        self.temp.cleanup()

    def wav(self):
        content = io.BytesIO()
        with wave.open(content, "wb") as output:
            output.setnchannels(1)
            output.setsampwidth(2)
            output.setframerate(16000)
            output.writeframes(b"\0\0" * 1600)
        return content.getvalue()

    async def upload(self, name="测试歌曲.wav", content=None, headers=None):
        form = FormData()
        # quote_fields=False 避免测试客户端将 Unicode 文件名预先百分号编码。
        form = FormData(quote_fields=False)
        form.add_field("file", content if content is not None else self.wav(), filename=name, content_type="audio/wav")
        return await self.client.post("/music-library/api/upload", data=form, headers=headers or self.headers)

    async def test_auth_and_permissions(self):
        for headers in [{}, {"Authorization": "Bearer expired"}]:
            res = await self.client.get("/music-library/api/songs", headers=headers)
            self.assertEqual(res.status, 401)
        member = {"Authorization": "Bearer member-test"}
        res = await self.client.get("/music-library/api/session", headers=member)
        self.assertFalse((await res.json())["admin"])
        res = await self.upload(headers=member)
        self.assertEqual(res.status, 403)
        res = await self.client.get("/music-library/api/trash", headers=member)
        self.assertEqual(res.status, 403)
        res = await self.upload(headers={**self.headers, "Origin": "https://other.invalid"})
        self.assertEqual(res.status, 403)

    async def test_upload_real_audio_and_range(self):
        res = await self.upload()
        self.assertEqual(res.status, 201, await res.text())
        item = await res.json()
        self.assertEqual(item["name"], "测试歌曲.wav")
        res = await self.client.get("/music-library/api/songs", headers=self.headers)
        songs = (await res.json())["songs"]
        self.assertEqual(len(songs), 1)
        res = await self.client.get("/music-library/api/songs/测试歌曲.wav/audio", headers={**self.headers, "Range": "bytes=0-15"})
        self.assertEqual(res.status, 206)
        self.assertEqual(len(await res.read()), 16)
        self.assertTrue((await res.read()).startswith(b"RIFF"))

    async def test_duplicate_keeps_original(self):
        self.assertEqual((await self.upload()).status, 201)
        original = (library.ROOT / "测试歌曲.wav").read_bytes()
        res = await self.upload()
        self.assertEqual(res.status, 409)
        self.assertEqual((library.ROOT / "测试歌曲.wav").read_bytes(), original)
        self.assertEqual(list((library.ROOT / ".incoming").iterdir()), [])

    async def test_invalid_audio_empty_extension_and_size(self):
        for name, content in [("bad.mp3", b"not music"), ("bad.wav", b""), ("wrong.mp3", self.wav()), ("bad.p3", b"data")]:
            res = await self.upload(name, content)
            self.assertEqual(res.status, 400, await res.text())
        with patch.object(library, "MAX_FILE", 100):
            res = await self.upload("large.wav", self.wav())
            self.assertEqual(res.status, 413)
        self.assertEqual(list((library.ROOT / ".incoming").iterdir()), [])

    async def test_names_and_symlinks(self):
        for name in ["../escape.mp3", ".hidden.mp3", "a\\b.wav", "x\x00.wav", " name.wav", "a.txt"]:
            with self.assertRaises(ValueError):
                library.validate_name(name)
        outside = library.ROOT / ".outside.wav"
        outside.write_bytes(self.wav())
        (library.ROOT / "link.wav").symlink_to(outside)
        res = await self.client.get("/music-library/api/songs/link.wav/audio", headers=self.headers)
        self.assertEqual(res.status, 400)
        res = await self.client.get("/music-library/api/songs", headers=self.headers)
        self.assertEqual((await res.json())["songs"], [])

    async def test_rename_trash_restore(self):
        self.assertEqual((await self.upload()).status, 201)
        res = await self.client.post("/music-library/api/rename", json={"name": "测试歌曲.wav", "newName": "新名字.wav"}, headers=self.headers)
        self.assertEqual(res.status, 200)
        res = await self.client.post("/music-library/api/rename", json={"name": "新名字.wav", "newName": "新名字.mp3"}, headers=self.headers)
        self.assertEqual(res.status, 400)
        res = await self.client.delete("/music-library/api/songs/新名字.wav", headers=self.headers)
        self.assertEqual(res.status, 200)
        deleted = await res.json()
        res = await self.client.get("/music-library/api/songs", headers=self.headers)
        self.assertEqual((await res.json())["songs"], [])
        res = await self.client.get("/music-library/api/trash", headers=self.headers)
        self.assertEqual(len((await res.json())["songs"]), 1)
        res = await self.client.post("/music-library/api/trash/" + deleted["id"] + "/restore", headers=self.headers)
        self.assertEqual(res.status, 200)
        self.assertTrue((library.ROOT / "新名字.wav").is_file())

    async def test_restore_conflict_and_static_allowlist(self):
        await self.upload()
        res = await self.client.delete("/music-library/api/songs/测试歌曲.wav", headers=self.headers)
        deleted = await res.json()
        await self.upload()
        res = await self.client.post("/music-library/api/trash/" + deleted["id"] + "/restore", headers=self.headers)
        self.assertEqual(res.status, 409)
        for file in ["index.html", "library.js", "library.css", "entry.js"]:
            res = await self.client.get("/music-library/" + file)
            self.assertEqual(res.status, 200)
        res = await self.client.get("/music-library/app.py")
        self.assertEqual(res.status, 404)

    async def test_stream_preview_grant_is_read_only_and_scoped(self):
        await self.upload()
        member = {"Authorization": "Bearer member-test"}
        res = await self.client.post("/music-library/api/songs/测试歌曲.wav/preview", headers=member)
        self.assertEqual(res.status, 200, await res.text())
        cookie = res.cookies["xz_music_preview"]
        self.assertTrue(cookie["httponly"])
        self.assertTrue(cookie["secure"])
        self.assertEqual(cookie["samesite"], "Strict")
        url = (await res.json())["audioUrl"]
        self.assertEqual(cookie["path"], url)
        self.assertNotIn("member-test", url)
        self.assertNotIn(cookie.value, url)
        headers = {"Cookie": "xz_music_preview=" + cookie.value, "Range": "bytes=0-15"}
        res = await self.client.get(url, headers=headers)
        self.assertEqual(res.status, 206, repr(await res.read()))
        self.assertEqual(len(await res.read()), 16)
        for target in ["/music-library/api/songs", "/music-library/api/songs/other.wav/audio"]:
            res = await self.client.get(target, headers=headers)
            self.assertEqual(res.status, 401)
        res = await self.client.post("/music-library/api/rename", json={"name": "测试歌曲.wav", "newName": "bad.wav"}, headers=headers)
        self.assertEqual(res.status, 401)
        self.revoked = True
        res = await self.client.get(url, headers=headers)
        self.assertEqual(res.status, 401)

    async def test_expired_preview_and_cross_origin_denied(self):
        await self.upload()
        res = await self.client.post("/music-library/api/songs/测试歌曲.wav/preview", headers={**self.headers, "Origin": "https://other.invalid"})
        self.assertEqual(res.status, 403)
        res = await self.client.post("/music-library/api/songs/测试歌曲.wav/preview", headers=self.headers)
        self.assertEqual(res.status, 200)
        cookie = res.cookies["xz_music_preview"]
        url = (await res.json())["audioUrl"]
        self.client.server.app[library.PREVIEWS][cookie.value]["expires"] = 0
        res = await self.client.get(url, headers={"Cookie": "xz_music_preview=" + cookie.value})
        self.assertEqual(res.status, 401)


if __name__ == "__main__":
    unittest.main()
