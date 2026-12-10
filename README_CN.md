# wRD 远程协助

[English](README.md) · 简体中文

wRD 让两位用户在 Windows、macOS 或 Linux 之间共享并操作桌面。被协助方运行 **wRDHost**，协助方运行 **wRDViewer**。双方通过一次性协助码建立连接，每次共享都要由被协助方在本机确认。画面、键鼠、纯文本剪贴板、聊天和文件通过 WebRTC 传输，网络需要时可经 TURN 中继。

## 开始一次协助

1. 双方解压各自平台的客户端包。Windows 运行对应的 `.exe`，macOS 打开 `.app`，Linux 在已登录的图形桌面运行 `./wRDHost` 或 `./wRDViewer`。
2. 被协助方打开 Host，将窗口显示的 **12 位协助码**发给协助方。默认公网服务支持免登录访客，无需注册账号或安装凭据文件。Viewer 只需协助码。自建服务可选择要求运营者签发凭据。[访客与受管 Host](docs/signaling-public-plan.md#免登录访客)
3. 协助方在 Viewer 输入协助码并点击 **连接**。被协助方核对请求后点击 **允许共享**。协助码可领取一次，未领取时五分钟过期。
4. 共享期间，双方可从 **会话沟通** 打开独立窗口，收发文字或文件。被协助方随时可以点 **停止共享**。Viewer 也可以取消待确认的请求、断开会话，随后在原窗口输入新码。

| Host 平台 | 首次共享时需要做什么 |
| --- | --- |
| Windows | 共享普通桌面时直接确认。需要操作高权限窗口时，由被协助方点 **授权完全控制** 并完成 UAC 授权，再用新码连接。 |
| macOS | 登录并解锁前台桌面。在 Host 的 **检查并授权…** 中打开系统设置，授予屏幕录制及辅助功能权限，按系统提示重新打开应用。 |
| Linux | X11 需要支持 XTEST 的 Xorg。Wayland 需要 PipeWire 和支持 RemoteDesktop、ScreenCast 的桌面门户，确认共享后还需在系统选择器中选屏并允许控制。 |

共享声音默认关闭。连接支持音频的 Viewer 后，被协助方可在 Host 的 **协助选项** 中勾选 **共享此电脑的声音**。取消勾选会停止采集，再次勾选即可在当前会话恢复。macOS 采集需要 13 或更新版本。Linux 采集默认输出设备的监听源，需要 PulseAudio 或 PipeWire 的 PulseAudio 兼容服务。在 Wayland 上，选中该控件后按本机 **F12** 确认更改。

v1.3.2 已在 Windows 和 GNOME Wayland Host 验证会话内声音开关，在 Windows、Linux 和 Intel macOS Viewer 验证播放。另已通过 Mac Host → Windows 159 Viewer 的会话内声音开启、关闭、再次开启实测，无需重连。本次 Mac Host 的 Chromium 基线及芯片架构未记录，Mac Host 按基线及 Apple Silicon 的覆盖仍待核实。[验收记录](docs/testing.md#macos-host-声音开关验收)

Windows 和 Linux 可在 **菜单 → 语言 / Language** 切换简体中文和英语，macOS 使用应用菜单。默认跟随系统语言。

v1.3.3 的菜单提供 **关于**、离线 **开源许可与第三方声明**、实时 **连接信息**，以及带内容预览的 **导出诊断信息**。诊断包保存在本机，由你决定是否分享。[菜单与诊断说明](docs/support-menu.md)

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

发布包保留本项目许可证，第三方许可正文内嵌在各平台的两个客户端中。159 的 Host 内置自行编译的 OpenH264，公开分发前需单独确认适用的 AVC 专利许可。详见[二进制分发说明](docs/binary-distribution.md)。

客户端内嵌完整第三方声明，可在 **关于 → 开源许可与第三方声明** 离线阅读及导出。发布包同时保留本项目的 `LICENSE`。
