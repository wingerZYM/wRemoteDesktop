# 桌面与协议验收

从本仓库根目录执行本页的 Python 脚本。脚本依赖的 Host、Viewer、信令和测试二进制需用相应平台的工具链构建。`tools/build.py` 只打包客户端；要编译测试程序，另建 GN 输出目录，生成时包含 `--root-target=//remote_desktop --root-pattern=//remote_desktop:tests`。可用目标见 [BUILD.gn](../BUILD.gn)。

## 实机会话

1. 使用启用访客模式的测试服务，或为 Host 签发短期建房凭据。用 Viewer 连接，先在 Host 按回车验证默认取消，确认 Viewer 显示拒绝。换新码后在 Host 本机允许共享，核对首帧和滚动时的连续画面。
2. 在远程桌面检查移动、单击、右键、拖动、滚动和快捷键。切换到本机窗口后，远端不应有仍按住的键。分别在聊天窗口和画布输入同一按键，只有画布输入会转发到远端。
3. 双方各发送一条中文消息和一份文件，由接收者选定保存路径，对比发送及落盘文件的 SHA-256。分别检查拒绝和取消。Host 的文件确认及提权操作须由本机用户完成。
4. 在 Viewer 复制文本 A，再在 Host 依次复制 B 和 A，核对 Viewer 最后粘贴的内容和收发次数。使用独立的测试桌面，剪贴板用例会替换当前内容。
5. 分别从 Host 停止共享、从 Viewer 断开，检查旧码失效及原 Viewer 窗口换码重连。只允许出站 TCP 443 的网络另验中继选路，核对双方 `ICE_SELECTED`、Viewer 的 `FIRST_FRAME` 和 coturn 分配记录。

| 场景 | 运行位置与入口 |
| --- | --- |
| 一次性码、凭据、容量、协议 | Linux 运行 [信令回归](../tests/verify_linux_signaling.py)、[建房和容量回归](../tests/verify_host_admission.py)、[访客准入回归](../tests/verify_guest_admission.py)。[禁用 UDP 后的中继验证](../tests/verify_blocked_udp_relay.py)需要可用的测试 coturn 和受控桌面。 |
| Windows 原生会话 | Windows 运行 [Host 启动器](../tests/verify_windows_host_launcher.py)、[Viewer 取消与重连](../tests/verify_windows_viewer_disconnect.py)、[双向沟通](../tests/verify_conversation.py)。 |
| Linux X11 / Wayland | 从 Windows 运行 [Linux Host 首帧和输入](../tests/verify_linux_host.py)、[双向沟通及文件确认](../tests/verify_linux_host_conversation.py) 或 [剪贴板回归](../tests/verify_wayland_host_clipboard.py)。反过来用 Linux Viewer 连 Windows Host 时可运行[手势及文件回归](../tests/verify_linux_gestures.py)。 |
| macOS | Windows 端运行 [Mac Viewer 首帧](../tests/verify_mac_first_frame.py) 或 [Mac Host 会话](../tests/verify_mac_host.py)。使用 SSH 时显式传入 `--mac` 和自己的测试主机；共享授权、输入法及文件选择需在前台图形桌面验收。 |

## macOS Host 声音开关验收

2026-12-10，使用真实 Mac Host 与另一台电脑上的 Windows x64 Viewer 1.3.2（Chromium 159）完成一次有人值守的跨机会话。Mac 本机用户允许共享并操作 **协助选项 → 共享此电脑的声音**，音乐持续在 Mac 播放。Viewer 收到 3600×2338 桌面首帧，声音开关测试期间沿用同一会话、同一 Viewer 进程。

| 操作 | 接收端观测 | 结果 |
| --- | --- | --- |
| 开启共享声音 | Viewer 报告 `AUDIO_PLAYING`，该 Viewer 进程的 Windows Core Audio 独立音量计测到非零输出。 | 通过 |
| 取消勾选，Mac 音乐继续播放 | 关闭阶段选取的 114 次连续采样峰值均为 0，连接保持。 | 通过 |
| 在同一会话再次勾选 | 本机用户确认已重新开启且音乐一直播放；Viewer 连续十多秒测到非零输出，无需重连。 | 通过 |
| 验收后从 Viewer 断开 | Viewer 正常退出，退出码为 0。 | 通过 |

本次结论为 **Mac Host → Windows 159 Viewer 的会话内音频开关通过**。音量计仅测该 Viewer 进程，避免将接收电脑的其他声音误判为远端音频。

本次未核实 Mac Host 的 Chromium 基线、芯片架构和 macOS 版本，因此不能据此分别声明 138、159 两种 Mac Host 或 Apple Silicon 已完成实机验收。该记录同步收录到两条开发线，仍需补齐 Host 版本与设备信息及对应组合的覆盖。本轮未验证重新建立会话后默认关闭，也未测量音质和音画同步延迟。

## 编解码与绘制

- **Windows** · `windows_h264_test.exe --require-viewer-hardware` 检查 AV1、H.264 连续解码、像素和回退。具有 AV1 编码能力的设备可用 `--require-av1-hardware` 验证硬编实际出帧和会话中回退。
- **macOS** · `mac_host_codec_test` 验证 Host 编码器，`mac_host_codec_test --viewer-decoder` 检查解码器输出、RTP 时间戳与关键帧恢复，可在无桌面的会话运行。
- **Linux** · `linux_host_codec_test --viewer-decoder` 检查连续帧，按设备能力增加 `--expect-h264-hardware` 或 `--expect-av1-hardware`。Host 编码另用 [verify_linux_host_codecs.py](../tests/verify_linux_host_codecs.py) 检查目标格式和软硬件后端。

跨基线互通使用同一个待发布的信令实例。验收记录区分原始发布包、带统计的测试构建和合成画面，记录实际使用的客户端和服务版本、选路及编解码后端。
