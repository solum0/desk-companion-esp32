# 网页与配套服务

[音乐库服务](music-library/) 托管曲库、设备监控、灯光、固件与表情网页。现有小智智控台提供登录和设备绑定，浏览器在同一 HTTPS 站点调用管理 API。[通信网关](../gateway/) 处理设备通信、监控实时数据、灯控、OTA 和全局表情配置。

## 本地预览

在仓库根目录运行 `node server/music-library/tests/ui_fixture_server.js`，打开 [监控网页夹具](http://127.0.0.1:18090/music-library/monitor.html)。灯光、表情和固件管理的接口回归见 `gateway/tests/test_*.py`，管理页独立夹具见 `gateway/tests/expressions_ui_fixture.py` 与 `gateway/tests/firmware_ui_fixture.py`。

## 接入自建小智服务

1. 部署 [xiaozhi-esp32-server](https://github.com/xinnan-tech/xiaozhi-esp32-server) 和本仓库的 [设备通信网关](../gateway/README.md)。
2. 构建 `server/music-library`。为容器设置 `MANAGER_URL`、`PUBLIC_ORIGIN` 和 `MUSIC_ROOT`。其中 `PUBLIC_ORIGIN` 填写浏览器访问智控台的 HTTPS 来源，例如 `https://gateway.example.invalid`。挂载曲库到 `MUSIC_ROOT`，确保运行用户 10001 可写：

   ```sh
   docker build -t desk-companion-music-library server/music-library
   docker run -d --name music-library --network xiaozhi_default \
     -e MANAGER_URL=http://web:8002/xiaozhi \
     -e PUBLIC_ORIGIN=https://gateway.example.invalid \
     -e MUSIC_ROOT=/music -v /opt/xiaozhi/music:/music desk-companion-music-library
   ```

3. 将管理站点的 `/music-library/` 路由到 music-library 的 8090，将 `/monitor/api/`、`/lights/api/`、`/firmware/api/` 和 `/expressions/api/` 路由到网关的 8080。使用 [Nginx 路由示例](edge-routes.conf.example) 或在现有代理中配置等价路由。保留 `/xiaozhi/` 上游管理 API 路由。监控需要 WSS 升级头。
4. 如需给智控台添加导航，将 `/music-library/entry.js` 加入现有管理页。语音扩展可按需部署，参见 [聊天表情](../docs/chat_expression_2026-10-12.md) 和 [语音空闲长连接](voice-idle/README.md)。

各子目录中的 `deploy.py` 用于已有目录结构的迁移。先核对脚本所需的挂载、Compose 服务名及镜像，再在环境中填写 `XIAOZHI_DEPLOY_ROOT`。音乐库迁移也读取 `PUBLIC_ORIGIN`。

## 回归测试

安装 `gateway/requirements.txt`、pytest 和 FFmpeg，并让 `ffprobe` 处于 PATH。语音空闲集成测试需要按 [上游补丁说明](voice-idle/README.md) 准备源码。

```sh
python -m pytest gateway/tests/test_*.py server/music-library/tests/test_library.py server/chat-emotions/test_emotion_policy.py server/tts-edge/test_edge.py
node --test server/music-library/tests/test_monitor_video.js server/music-library/tests/test_monitor_worklet.js
```
