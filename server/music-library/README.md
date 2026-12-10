# 小智服务器音乐库

部署入口：`https://gateway.example.invalid/music-library/`。角色配置页导航增加“音乐库”，会携带当前 `agentId`。

使用原智控台登录；后端逐次调用现有 `/xiaozhi/user/info` 验证 Bearer 会话。已登录用户可查看和试听，超级管理员可多选上传 MP3/WAV（每首最多 50 MiB）、重命名、移入回收站和恢复。歌曲是服务器共享库，不按角色隔离。P3 可管理，网页不提供 P3 试听或上传。

曲库位于服务器 `/opt/xiaozhi/music`，语音容器只读挂载，新服务读写挂载。文件格式经实际 ffprobe 验证；上传使用暂存文件及硬链接原子发布，同名歌曲返回冲突且不覆盖。删除是移入 `.trash`，没有永久删除接口。播放插件在每次点歌时重新扫描，并排除所有隐藏目录，上传和回收站文件不会参与点歌。

## 文件及部署

`app.py` 为独立 aiohttp 服务，`static/` 为同域页面和导航入口。原前端仅将 `web-index.html` 挂载到原镜像的 index.html，追加 `entry.js`；原页面和 Java API 保留原镜像。音乐 API 经既有 edge-proxy 反代，无新增公网端口。

Dockerfile 复用现场固定摘要的语音镜像，使用其中的 aiohttp 3.13.2 和 ffprobe，不安装新的第三方依赖。服务以 UID/GID 10001 运行，只读根文件系统，禁止新增权限，限制为 192 MiB / 0.5 CPU，同时最多检查两个上传文件。

试听使用浏览器原生流式读取，支持 HTTP Range 和进度拖动，不再将整首歌下载成 Blob 后才播放。登录用户通过 `POST /api/songs/{name}/preview` 获取相应歌曲的短期 HttpOnly / Secure / SameSite=Strict Cookie；凭据只保存在服务内存，Cookie 仅可读取指定音频路径，每次 Range 仍验证原登录会话，不能用于列表或写操作。前端处理缓冲、播放错误及 20 秒加载超时。

2026-10-09 试听修复后，现场将 `app.py` 及 `static/` 只读挂载到服务容器，源码更新后重建该服务即可生效；现有代码同时保留在每日部署备份中。镜像仍提供固定版本 Python、aiohttp 和 ffprobe 运行环境。

`deploy.py` 是本服务器的首次安装脚本，不应重复执行。它备份 Compose、代理、备份脚本、原前端入口及音乐插件；迁移原曲库、加入挂载和服务、更新每日备份内容。后续更新直接构建并重建 `music-library`，导航脚本和页面随该镜像更新。

```sh
cd /opt/xiaozhi
docker compose build music-library
docker compose up -d --no-deps music-library
docker exec xiaozhi-edge-proxy-1 nginx -t
docker exec xiaozhi-edge-proxy-1 nginx -s reload
```

每日备份额外保存 `music.tar.gz`（含回收站）及部署源码。单次备份目录在 `backups/data-*`。首次安装原文件备份目录见 `music-library/last-backup.txt`。回退时保留 music 目录，将备份中的 Compose、edge-proxy.conf 和 backup.py 恢复，再重建原 web/voice 并重载代理；原歌曲还在原语音镜像中，新增歌曲则保留在宿主机 music 中。

## 验证

隔离测试使用本机假鉴权和临时目录，不触碰生产数据库或曲库；真实调用 ffprobe 验证音频。覆盖匿名/失效登录、普通用户写入拒绝、跨域来源拒绝、音频上传、重复文件保护、Range 试听、非法格式、扩展名不符、空文件、超限、路径/符号链接、重命名、回收站和恢复冲突。

```sh
docker run --rm --network none \
  -v /opt/xiaozhi/music-library:/checks:ro \
  --workdir /checks --entrypoint python \
  ghcr.nju.edu.cn/xinnan-tech/xiaozhi-esp32-server@sha256:c008cddff83fb5a65d57f2844a6251f7e97af6278682312ecc89c5ba84ace943 \
  -m unittest discover -s tests -v
```

`tests/ui_fixture.py` 为仅监听 Windows 本机 18090/18091 的网页交互验证夹具，使用临时示例音频和假登录，不用于部署。生产环境里仍需设备重新连接服务后实际语音点歌，确认扬声器播放。
