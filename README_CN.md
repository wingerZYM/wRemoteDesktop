# wRemoteDesktop 远程协助

[English](README.md) · 简体中文

**wRemoteDesktop**（wRD）支持 Windows、macOS 和 Linux。双方打开同一个应用，在首页选择 **获取协助**（Host，共享本机）或 **帮助他人**（Viewer，控制对方）。每次会话由独立子进程运行，使用一次性协助码，并由被协助方在本机确认共享。画面、键鼠、文本剪贴板、聊天和文件通过 WebRTC 传输，必要时经 TURN 中继。

## 开始一次协助

1. 双方解压各自平台的客户端包。Windows 运行 `wRemoteDesktop.exe`，macOS 打开 `wRemoteDesktop.app`，Linux 在已登录的图形桌面运行 `./wRemoteDesktop`。
2. 被协助方在首页选择 **获取协助 → 生成协助码**。将 **12 位协助码**发给协助方。默认公网服务支持免登录访客，无需注册账号或安装凭据文件。自建服务可选择要求运营者签发凭据。[访客与受管 Host](docs/signaling-public-plan.md#免登录访客)
3. 协助方在首页的 **帮助他人** 下输入协助码，点击 **连接对方**。被协助方在本机核对请求后点击 **允许共享**。协助码可领取一次，未领取时五分钟过期。
4. 共享期间，双方可从 **会话沟通** 打开独立窗口，收发文字或文件。每个文件需单独确认，卡片显示已确认的传输量、近期速度和保存结果。收件后可点 **在文件夹中显示**。未收到保存回执时，先向对方核实再重发。被协助方随时可以点 **停止共享**。Viewer 也可以取消待确认的请求、断开会话，随后在原窗口输入新码。

| Host 平台 | 首次共享时需要做什么 |
| --- | --- |
| Windows | 共享普通桌面时直接确认。需要操作高权限窗口时，由被协助方点 **授权完全控制** 并完成 UAC 授权，再用新码连接。 |
| macOS | 登录并解锁前台桌面。通过 **检查并授权…** 为 **wRemoteDesktop** 授予屏幕录制及辅助功能权限。从旧版升级时可能需要重新授权，按系统提示重新打开应用。仅帮助他人时无需申请这两项共享权限。 |
| Linux | X11 需要支持 XTEST 的 Xorg。Wayland 需要 PipeWire 和支持 RemoteDesktop、ScreenCast 的桌面门户，确认共享后还需在系统选择器中选屏并允许控制。 |

共享声音默认关闭。连接支持音频的 Viewer 后，被协助方可勾选 **共享此电脑的声音**。macOS 和 Linux 在共享页面显示此选项，Windows 在 **协助选项** 中显示。取消勾选会停止采集，再次勾选即可在当前会话恢复。macOS 采集需要 13 或更新版本。Linux 采集默认输出设备的监听源，需要 PulseAudio 或 PipeWire 的 PulseAudio 兼容服务。在 Wayland 上，选中该控件后按本机 **F12** 确认更改。

wRemoteDesktop 默认使用固定的视频码率上限，WebRTC 根据网络状况调节实际发送量。实验性的动态上限、设备调档和画质菜单默认关闭。

Windows 和 Linux 从 **菜单 → 设置 / Settings…** 打开[设置](docs/desktop.md#设置)，macOS 使用应用菜单或 **⌘,**。可调整语言、消息提醒、声音播放、视频编码偏好、接收上限、文本剪贴板方向和文件传输。语言默认跟随系统，保存后立即更新，其他偏好从下次取码或连接起生效。帮助他人时，可在 **画面与网络 → 视频编码偏好** 选择 **优先 VP9**。两端各自尝试硬件加速，不可用时回退到 libvpx。任一端不支持时会自动协商其他可用格式。

在 Windows、macOS 和 Linux X11 上，被协助方可以从共享状态栏的 **详情** 暂停或恢复远端键鼠。暂停期间对方仍可看见屏幕，聊天、声音、剪贴板和文件传输沿用原授权。

共享方可在 **设置 → 常规 → 继续共享提醒** 中选择每 15、30（默认）或 60 分钟提醒一次，也可选择 **不限时共享**。确认共享时可仅为本次请求改选。定时提醒会暂停远端输入，屏幕仍可能可见。5 分钟内未在本机确认会自动断开。不限时共享会跳过提醒和相应的超时断开。每次新连接仍需本机同意，随时可以停止共享。

菜单提供 **关于**、离线 **开源许可与第三方声明**、实时 **连接信息**，以及带内容预览的 **导出诊断信息**。诊断包保存在本机，由你决定是否分享。[菜单与诊断说明](docs/support-menu.md)

## 连接到哪个服务

Host 和 Viewer 默认连接 `wrd.alundra.uk:443`，使用 HTTPS 验证证书链和域名。自建部署时，两端启动时传入相同的 `--signaling-server=主机名[:端口]`，省略端口时使用 443。例如在 Linux 上运行 `./wRemoteDesktop --signaling-server=assist.example.org`。建房凭据须由对应服务签发。

也可以使用 `--signaling-config=文件路径` 或将客户端 `signaling.conf` 放在程序旁边（macOS 放在 `.app` 旁）。优先顺序为 `--signaling-server`、`--signaling-config`、程序旁配置、内置地址。完整邀请携带自己的端点及证书校验方式。

## 从源码构建

本仓库放在 Chromium 源码的 `src/remote_desktop`，与 `src/remoting` 同级。`master` 是独立应用的正式发布分支，当前构建基线为 **159.0.8154.112**。以下命令从已准备好的 Chromium `src` 根目录执行。

```sh
python3 remote_desktop/tools/build.py --platform linux-x64
```

同一脚本支持 Windows x64、Linux x64、macOS arm64 和 x64，可在配置好交叉工具链的 Linux 或 WSL 中批量打包。每个客户端包含完整 ICU 数据。信令服务从 `master` 分支单独构建，可以部署在没有图形桌面的 Linux 主机上。[构建、打包与验证](docs/build.md)

## 文档

- [桌面使用与故障排查](docs/desktop.md) · 共享授权、文件确认、剪贴板、视频编解码与绘制。
- [自建信令与 TURN](docs/signaling-public-plan.md) · 建房凭据、HTTPS 和 TURN/TLS 共用 443、日志轮转及升级验收。
- [公网监控](docs/public-monitoring.md) · 证书、协议探活、真实中继收发与容量告警。
- [桌面与协议验收](docs/testing.md) · 双角色入口、本机确认、跨版本互通与视频测试。

## 许可证

wRD 原创代码的版权归 wingerZYM 所有（2026 年），采用 [BSD-3-Clause 许可证](LICENSE)。Chromium、WebRTC 及其他第三方组件保留各自的许可证和版权声明。

发布包保留本项目许可证，第三方许可正文内嵌在各平台的统一客户端中。159 的 Host 内置自行编译的 OpenH264，公开分发前需单独确认适用的 AVC 专利许可。详见[二进制分发说明](docs/binary-distribution.md)。

客户端内嵌完整第三方声明，可在 **关于 → 开源许可与第三方声明** 离线阅读及导出。发布包同时保留本项目的 `LICENSE`。
