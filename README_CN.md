# wRD 远程协助

[English](README.md) · 简体中文

wRD 让两位用户在 Windows、macOS 或 Linux 之间共享并操作桌面。被协助方运行 **wRDHost**，协助方运行 **wRDViewer**。双方通过一次性协助码建立连接，每次共享都要由被协助方在本机确认。画面、键鼠、纯文本剪贴板、聊天和文件通过 WebRTC 传输，网络需要时可经 TURN 中继。

## 开始一次协助

1. 双方解压各自平台的客户端包。Windows 运行对应的 `.exe`，macOS 打开 `.app`，Linux 在已登录的图形桌面运行 `./wRDHost` 或 `./wRDViewer`。
2. 被协助方打开 Host，将窗口显示的 **12 位协助码**发给协助方。Host 需要服务运营者签发的建房凭据，默认从当前用户主目录的 `.wrd-host-grant` 读取。Viewer 只需协助码。[签发和安装凭据](docs/signaling-public-plan.md#给-host-签发建房凭据)
3. 协助方在 Viewer 输入协助码并点击 **连接**。被协助方核对请求后点击 **允许共享**。协助码可领取一次，未领取时五分钟过期。
4. 共享期间，双方可从 **会话沟通** 打开独立窗口，收发文字或文件。被协助方随时可以点 **停止共享**。Viewer 也可以取消待确认的请求、断开会话，随后在原窗口输入新码。

| Host 平台 | 首次共享时需要做什么 |
| --- | --- |
| Windows | 共享普通桌面时直接确认。需要操作高权限窗口时，由被协助方点 **授权完全控制** 并完成 UAC 授权，再用新码连接。 |
| macOS | 登录并解锁前台桌面。在 Host 的 **检查并授权…** 中打开系统设置，授予屏幕录制及辅助功能权限，按系统提示重新打开应用。 |
| Linux | X11 需要支持 XTEST 的 Xorg。Wayland 需要 PipeWire 和支持 RemoteDesktop、ScreenCast 的桌面门户，确认共享后还需在系统选择器中选屏并允许控制。 |

Windows 和 Linux 可在 **设置 → 语言 / Language** 切换简体中文和英语，macOS 使用应用菜单。默认跟随系统语言。

## 连接到哪个服务

Host 和 Viewer 默认连接 `wrd.alundra.uk:443`，使用 HTTPS 验证证书链和域名。自建部署时，两端启动时传入相同的 `--signaling-server=主机名[:端口]`，省略端口时使用 443。例如在 Linux 上运行 `./wRDViewer --signaling-server=assist.example.org`。建房凭据须由对应服务签发。

也可以使用 `--signaling-config=文件路径` 或将客户端 `signaling.conf` 放在程序旁边（macOS 放在 `.app` 旁）。优先顺序为 `--signaling-server`、`--signaling-config`、程序旁配置、内置地址。完整邀请携带自己的端点及证书校验方式。

## 从源码构建

本仓库放在 Chromium 源码的 `src/remote_desktop`，与 `src/remoting` 同级。`master` 是独立应用的正式发布分支，当前构建基线为 **159.0.8154.100**。以下命令从已准备好的 Chromium `src` 根目录执行。

```sh
python3 remote_desktop/tools/build.py --platform linux-x64
```

同一脚本支持 Windows x64、Linux x64、macOS arm64 和 x64，可在配置好交叉工具链的 Linux 或 WSL 中批量打包。每个客户端包含完整 ICU 数据。信令服务从 `master` 分支单独构建，可以部署在没有图形桌面的 Linux 主机上。[构建、打包与验证](docs/build.md)

## 文档

- [桌面使用与故障排查](docs/desktop.md) · 共享授权、文件确认、剪贴板、视频编解码与绘制。
- [自建信令与 TURN](docs/signaling-public-plan.md) · 建房凭据、HTTPS 和 TURN/TLS 共用 443、日志轮转及升级验收。
- [公网监控](docs/public-monitoring.md) · 证书、协议探活、真实中继收发与容量告警。
- [发布路线](docs/release-roadmap.md) · Chromium 基线、跨版本互通、无人值守与 Electron 集成计划。

## 许可证

wRD 原创代码的版权归 wingerZYM 所有（2026 年），采用 [BSD-3-Clause 许可证](LICENSE)。Chromium、WebRTC 及其他第三方组件保留各自的许可证和版权声明。

发布包附有本项目许可证及第三方许可正文，macOS 的每个应用内也有一份。159 的 Host 内置自行编译的 OpenH264，公开分发前需单独确认适用的 AVC 专利许可。详见[二进制分发说明](docs/binary-distribution.md)。
