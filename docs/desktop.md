# 使用桌面客户端

## 连接、授权和结束

Host 和 Viewer 需要能访问同一信令服务。Viewer 输入有效的 12 位协助码或完整邀请后，**连接**按钮可用。Host 出现原生确认框时，Viewer 显示“等待对方确认共享”。WebRTC 连接建立后显示“已连接，等待首帧”。收到首帧后打开远程桌面。等待期间可取消，连上后可主动断开，并在原窗口输入新码。拒绝、超时、无可用桌面或缺少权限时，可在窗口查看原因。

- **Windows。** 需要控制高权限窗口时，由被协助方在 Host 点 **授权完全控制** 并完成系统 UAC 确认。提升权限成功后，用新 Host 窗口里的新码重连，再次允许共享。
- **macOS。** Host 要在当前用户已解锁的前台图形桌面运行。点击 **检查并授权…** 可查看桌面、屏幕录制和辅助功能状态，直接打开对应的系统设置。系统要求重新启动时，重新打开 Host 再取码。
- **Linux X11。** 以桌面用户运行 Host，需 GTK 3 和支持 XTEST 的 Xorg。每个 X 显示一次可建立一个协助会话。
- **Linux Wayland。** 需 PipeWire、支持 RemoteDesktop 和 ScreenCast 的桌面门户以及当前用户私有的 `XDG_RUNTIME_DIR`。Host 确认共享后还需在系统选择器中选屏、允许控制，两步共用 60 秒。每个桌面用户一次可建立一个协助会话。

共享确认默认选中 **取消**。共享期间，被协助方可以从提示条 **停止共享**。协助码未领取时五分钟到期，Windows Host 自动换码，Linux 和 macOS 可在原窗口生成新码。

## 会话沟通与剪贴板

双方从 **会话沟通** 打开独立窗口，可以拖到另一块显示器。收到的消息在左边，发送的在右边，气泡下方显示本机时间和送达状态。窗口关闭时收到文字或文件请求会自动打开。按 Enter 发送、Shift+Enter 换行，输入聊天内容时键盘作用于本机。单条文字最多 4096 个 UTF-8 字节，会话保留最近 128 条记录。

用 **发送文件…** 选择单个文件。接收方在同一张卡片选择保存位置或拒绝，卡片显示进度和最终结果。双方可在传输中取消，同名文件会保留。Host 用户操作沟通窗口或选择文件时暂停远端输入。在 Wayland Host 上，用户在主窗口按本机 **F12** 打开沟通面板，选好文件或保存路径后，再在最终确认窗口核对完整路径并按本机 **F12**。关闭沟通面板后恢复桌面控制。

剪贴板支持双向传送纯文本，包括中文、emoji 和换行。连接前两端保留各自的内容，结束共享后停止同步。Wayland 需要桌面门户提供并授权 Clipboard。图片留在复制端，文件可通过沟通面板传送。文本与协议封装须能放入单条 WebRTC 控制消息（本版上限为 256 KiB）。

## 画面与视频后端

Viewer 根据本机显示器的可用区域设置首帧窗口大小，远端桌面等比缩放、居中。拖动窗口可放大或缩小。高 DPI 下按物理像素计算，鼠标位置映射到实际画面。点击黑边会被忽略。

Host 优先协商 AV1 Profile 0，其次是 H.264 Main，每种格式优先硬编，硬件不可用时分别回退 libaom 或 OpenH264。硬编出错或超时会从同格式软件关键帧恢复。Viewer 同样优先硬解，表中列出各平台的实现。

| 平台 | Host 硬编 | Viewer 解码与软件回退 | Viewer 绘制与回退 |
| --- | --- | --- | --- |
| Windows | Media Foundation 视频编码加速器 | Media Foundation / D3D11。AV1 回退 dav1d，H.264 回退 Media Foundation 软件解码。 | Direct2D，回退 GDI。缩小时分别使用高质量三次插值和 HALFTONE。 |
| macOS | VideoToolbox | VideoToolbox 硬解。AV1 回退 dav1d，H.264 回退 VideoToolbox 软件解码。 | Metal，回退 AppKit。 |
| Linux | GStreamer VA-API | VA-API。AV1 回退 dav1d，H.264 回退 GStreamer 的 `avdec_h264`。 | GtkGLArea / OpenGL，回退 Cairo。 |

Linux 的 VA 插件和码流解析器在 Debian/Ubuntu 上由 `gstreamer1.0-plugins-bad` 提供，使用硬件需有对应的驱动和 DRM render 节点权限。`gstreamer1.0-libav` 提供 H.264 软件解码器。Linux Viewer 检测到可用的软件后端后才宣告 H.264，确保同格式回退可用。

排查视频问题时，可从两端日志核对实际路径。

| 日志或参数 | 可确认的内容 |
| --- | --- |
| Host `VIDEO_ENCODER`、`VIDEO_ENCODER_FALLBACK` | 首个有效关键帧的实际编码后端，以及触发回退的原因。 |
| Viewer `VIDEO_DECODER`、`VIDEO_DECODER_FALLBACK`、`FIRST_FRAME` | 解码后端、运行中回退，以及交付首帧的尺寸。 |
| Viewer `--viewer-video-codec=h264` | 本次只协商 H.264，便于单独验证驱动与软件回退。 |
| Windows Viewer `--viewer-renderer=gdi`、`--render-log=<路径>` | 强制使用 GDI 对照，或记录实际后端、交付帧数和绘制耗时。 |

编解码工厂和真实窗口有独立的[测试入口](testing.md)。
