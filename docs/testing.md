# 桌面与协议验收

从本仓库根目录执行本页的 Python 脚本。脚本依赖的 Host、Viewer、信令和测试二进制需用相应平台的工具链构建。`tools/build.py` 只打包客户端；要编译测试程序，另建 GN 输出目录，生成时包含 `--root-target=//remote_desktop --root-pattern=//remote_desktop:tests`。可用目标见 [BUILD.gn](../BUILD.gn)。

## 统一客户端归档

在对应平台解压客户端包，运行 `python3 tests/verify_product_version.py --bin /path/to/extracted --client-only`。Windows 使用 `python`。清空试验参数，从首页依次使用两个角色，核对会话结束后子进程退出。对照显式 `--wrd-adaptive-video=off`，两组均不应动态调整上限或显示画质菜单。检查同版、两个 Chromium 基线双向互通和上一公开版本的双向连接。

Windows 用 `python tests/verify_windows_unified.py --bin C:\qa\client --signaling-bin C:\qa\server` 验证取码、取消、默认拒绝、旧码失效和返回首页。两个参数分别指向含 `wRemoteDesktop.exe` 和 `wRDSignaling.exe` 的目录。另用 `verify_support_windows.py --bin C:\qa\client\wRemoteDesktop.exe --out C:\qa\results` 验证支持菜单和诊断导出。

## Linux 双角色入口

单独构建 `wRDSignaling`，用 `--signaling-bin` 指向包含该测试服务的目录，省略时从 `--bin` 查找。使用能导入 PyGObject 和 AT-SPI 的 Python，并安装 `xvfb-run`、`xauth` 与 `dbus-run-session`。

```sh
/usr/bin/python3 tests/verify_linux_unified.py --bin /path/to/linux-x64 --signaling-bin /path/to/server
/usr/bin/python3 tests/verify_linux_unified.py --bin /path/to/138/linux-x64 --peer-bin /path/to/159/linux-x64 --signaling-bin /path/to/server
```

脚本创建独立的 Xvfb 桌面、临时配置和回环信令。它检查首页空闲、角色子进程、邀请保密、换码与旧码失效、桌面互斥、拒绝、互换角色、允许共享、显示首帧、默认静音和退出清理。交换两个目录再运行一次可覆盖反向连接。另在 Wayland 桌面验证拒绝后不弹系统选择器、允许后取消选屏、重新连接并授权选屏和控制。

### Wayland 键盘输入

在 Linux 测试构建目录运行 `./wayland_input_queue_test --private-bus`。需要 `dbus-daemon`。测试在私有总线上模拟门户延迟回复、报错和超时，检查上一按键得到回执后才会发送下一次按下或松开，并覆盖组合键、本机面板、队列溢出和会话退出。不带参数可单独运行队列测试。

实机复测使用空白测试页。共享方手动确认共享并在系统窗口选屏和允许控制。分别记录 Wayland 本地控制台和远程登录会话。让 Viewer 输入固定文本 `wrd42`，每组输入前清空测试框，核对最终文本和测试框的按下、松开事件。短按和延长按键分别重复至少 6 组，交换测试顺序或使用新会话，避免把上组未松开的影响算作下一组的输入延迟。只记录匹配结果、计数和耗时，不采集个人输入。复测 Ctrl 组合键、鼠标与修饰键配合、本机面板暂停输入和共享撤销。单独记录 Xvfb 对照。

门户调用失败、超时或输入队列溢出时，Host 停止当前共享，避免重放状态未知的按键。会话子进程分别报告 `WAYLAND_INPUT_ERROR`、`WAYLAND_INPUT_TIMEOUT`、`WAYLAND_INPUT_OVERFLOW`。

### 连续会话与回执回归

从仓库根目录运行。将 `A` 和 `B` 指向两个解包目录，`SERVER` 指向当前测试版信令目录。使用与仓库版本一致的信令。先跑统一入口测试，再做长测。Linux 测试需要 GTK 3、AT-SPI、X11、XTest、Xvfb 和 D-Bus。不要使用 Python 的优化模式，测试依赖断言。

```sh
python3 -B tests/verify_linux_soak.py --bin "$A" --peer-bin "$B" --signaling-bin "$SERVER" --rounds 200 > cycles.jsonl
python3 -B tests/verify_linux_soak.py --bin "$A" --peer-bin "$B" --signaling-bin "$SERVER" --explicit-off > off.jsonl
python3 -B tests/verify_linux_calls.py --bin "$A" --peer-bin "$B" --signaling-bin "$SERVER" --rounds 80 --messages 0 > channels.jsonl
python3 -B tests/verify_linux_calls.py --bin "$A" --peer-bin "$B" --signaling-bin "$SERVER" --rounds 4 --messages 6 > chat.jsonl
python3 -B tests/session_report.py cycles.jsonl off.jsonl channels.jsonl chat.jsonl
```

- `verify_linux_soak.py` 复用同一对首页窗口，逐轮交换角色。检查本机确认、首帧、默认静音、旧码失效、子进程退出及试验参数。记录从点击生成协助码至确认首帧和共享状态的耗时，以及进程常驻内存、线程数和打开的文件描述符数。用 `--rounds 1 --hold 28800` 保持一条连接 8 小时，每分钟检查共享状态与进程资源。密集循环使用只监听回环地址的独立信令并临时提高该进程的建房和失败查询额度。
- `verify_linux_calls.py` 在两个私有显示器上运行。每轮每个方向各建一次连接，`--one-way` 限第一个目录做 Host。消息数为零时只核对首帧和两端的对端诊断。其余轮次逐条交替输入中文和 ASCII，检查 Viewer 的已送达计数递增、Host 的消息正文和顺序。加 `--one-way --motion 7200` 可持续运行 2 小时合成文字滚动，每 20 秒运动后静止 10 秒。最后发送消息验证会话仍可用。
- `session_report.py` 按输入顺序输出 JSON 汇总。对失败、截断、缺轮或顺序错误的运行返回非零状态。分开保存每次尝试的结果，失败后不可覆盖原记录。单个方向、版本或网络条件的耗时对照须分开统计。至少 20 个样本才显示 P95。
- 两个 Linux 版本的协议程序可运行 `python3 tests/verify_cross_platform_upload.py --local-peer "$A_TEST/upload_peer_test" --linux-peer "$B_TEST/upload_peer_test" --concurrent-rounds 100`。聊天和文件使用独立模拟管道，检查接收内容、取消、拒绝、重名保护、断开及临时文件清理。真实会话中的文件确认与落盘需另测。

### 隔离中继对照与恢复分析

仅在测试机运行。指定已安装的 coturn 可执行文件 `TURN`、该机可绑定的内网 IPv4 地址 `IP` 和与 Host 对应的 `adaptive_video_test` 路径 `CONTROLLER`。脚本每次创建带随机临时密钥的专用中继，只允许测试机同地址的对端，信令仅监听回环。使用全新的输出目录。

```sh
python3 -B tests/verify_relay_video.py --bin "$A" --peer-bin "$B" --signaling-bin "$SERVER" \
  --turnserver "$TURN" --relay-ip "$IP" --controller "$CONTROLLER" \
  --modes default off observe on --limit-kbps 3200 --output modes > modes.jsonl
python3 -B tests/verify_relay_video.py --bin "$A" --peer-bin "$A" --signaling-bin "$SERVER" \
  --turnserver "$TURN" --relay-ip "$IP" --controller "$CONTROLLER" \
  --abba --duration 20 --rounds 2 --output comparison > comparison.jsonl
python3 -B tests/verify_relay_video.py --bin "$A" --peer-bin "$B" --signaling-bin "$SERVER" \
  --turnserver "$TURN" --relay-ip "$IP" --interrupt --rounds 25 > interrupted.jsonl
python3 -B tests/session_report.py modes.jsonl comparison.jsonl interrupted.jsonl
```

`--abba` 按默认、开启、开启、默认的顺序建立独立会话。检查两端的 ICE 路径、Sender 写入和实际预算。默认 coturn 每会话预算为 7200 kbit/s，信令上限为 12000 kbit/s，分别通过 `--relay-kbps` 和 `--limit-kbps` 指定。运动期统计 Viewer 报告的绘制帧率，略过每次恢复运动的前两秒。该指标不能替代带帧号的画面间隔、SSIM 或真实 4K 设备测试。`--interrupt` 在首帧和双方通道就绪后停止专用中继，核对两端退出，下一轮重新取码。

2.3.8 的 Host 样本增加了 `initial_bps` 和 `adaptive_mode`。前者是每个自适应路径代次首次采样前的控制器上限，后者区分观察、动态和固定码率试验。旧的单次会话日志可从首个样本之前成功的 TCP/TLS 中继 `VIDEO_LIMIT` 恢复初始上限。无首段的历史 ZIP 可能缺少初始状态，检查失败时保留差异。显式 `off` 向 Host 子进程透传，默认启动无试验参数。

```sh
python3 tests/replay_video.py modes/001-03-observe.jsonl --controller "$CONTROLLER" --check-decisions --expect-mode observe > observed.csv
python3 tests/video_recovery.py host.log --drop-ms 90000 --restore-ms 135000
```

恢复分析只用于主动降速且启用动态上限的持续运动测试。传入限速器实际降速和恢复时刻，单位为相对 Host 的 `elapsed_ms` 毫秒，示例数字需替换。每个文件只包含一次降档及恢复观察期。分别统计带宽估计达到目标、首次提速、持续恢复至目标以及首传速率和绘制帧率恢复到降速前 85% 的时间。后两项使用至少 5 秒的连续窗口。未降档、未恢复、缺测分别报告，不将空值当成零，跨路径变化及测量中断须另行分析。

## macOS 双角色入口

- 构建 `wRemoteDesktop`、`mac_launch_options_test`、`mac_host_launcher_test`、`mac_viewer_disconnect_test`、`mac_host_permissions_test` 和 `mac_sharing_language_test`。客户端和测试都要生成时，GN 使用 `--root-target=//remote_desktop '--root-pattern=//remote_desktop/*'`。`mac_launch_options_test` 也能在 Linux 检查同一份角色解析、兼容参数和子进程选项。
- 在已登录 Mac 图形会话中，从测试程序目录运行下列命令。模拟子进程只读写管道。权限面板与 Finder 脚本要求已登录但当前不可共享的桌面，真实共享仍需本机确认。

```sh
./mac_launch_options_test
WRD_TEST_UNIFIED=1 ./mac_host_launcher_test
WRD_TEST_EXPIRY=1 ./mac_host_launcher_test
for scenario in waiting accepted connected frame declined slow; do
  WRD_TEST_SCENARIO="$scenario" ./mac_viewer_disconnect_test || exit 1
done
./mac_sharing_language_test
./mac_host_permissions_test
```

检查排版时，给上面的 `WRD_TEST_UNIFIED=1` 测试同时设置 `WRD_TEST_UI_LANGUAGE=zh` 或 `en`，并用 `WRD_TEST_SNAPSHOT_DIR` 指向已有的空目录。测试只把自身窗口的首页、不可共享提示、模拟取码和模拟 Viewer 会话渲染为 PNG，不采集实际桌面。

在解压目录按[构建说明](build.md)核对版本与签名。使用 [Finder 启动测试](../tests/verify_mac_host_launcher.py) 的 `--app` 参数指向解压的 `wRemoteDesktop.app`，检查默认入口和两个固定角色。另在前台桌面检查升级后重新授权、首次拒绝和再次允许、连接时关闭主窗口及重新取码。仅使用 Viewer 时应能在未授予共享权限的情况下连接。

## 实机会话

1. 使用启用访客模式的测试服务，或为 Host 签发短期建房凭据。用 Viewer 连接，先在 Host 按回车验证默认取消，确认 Viewer 显示拒绝。换新码后在 Host 本机允许共享，核对首帧和滚动时的连续画面。
2. 在远程桌面检查移动、单击、右键、拖动、滚动和快捷键。切换到本机窗口后，远端不应有仍按住的键。分别在聊天窗口和画布输入同一按键，只有画布输入会转发到远端。
3. 双方各发送一条中文消息和一份文件，由接收者选定保存路径，对比发送及落盘文件的 SHA-256。分别检查拒绝和取消。Host 的文件确认及提权操作须由本机用户完成。
4. 在 Viewer 复制文本 A，再在 Host 依次复制 B 和 A，核对 Viewer 最后粘贴的内容和收发次数。使用独立的测试桌面，剪贴板用例会替换当前内容。
5. 分别从 Host 停止共享、从 Viewer 断开，检查旧码失效及原 Viewer 窗口换码重连。只允许出站 TCP 443 的网络另验中继选路，核对双方 `ICE_SELECTED`、Viewer 的 `FIRST_FRAME` 和 coturn 分配记录。

| 场景 | 运行位置与入口 |
| --- | --- |
| 一次性码、凭据、容量、协议 | Linux 运行 [信令回归](../tests/verify_linux_signaling.py)、[建房和容量回归](../tests/verify_host_admission.py)、[访客准入回归](../tests/verify_guest_admission.py)。[禁用 UDP 后的中继验证](../tests/verify_blocked_udp_relay.py)需要可用的测试 coturn 和受控桌面。 |
| Windows 原生会话 | Windows 运行[统一首页与本机拒绝共享](../tests/verify_windows_unified.py)、[Host 启动器](../tests/verify_windows_host_launcher.py)、[Viewer 取消与重连](../tests/verify_windows_viewer_disconnect.py)、[双向沟通](../tests/verify_conversation.py)。 |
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

Linux 和 macOS 的 Host 及离屏测试默认使用 `WRD_HOST_ENCODER=auto`。设置为 `vea` 可跳过原生兼容路径，设置为 `native` 可跳过 Chromium VEA。两种模式都保留同格式软件回退。用 `VIDEO_ENCODER_PATH` 确认实际硬编出帧，用 `VIDEO_VEA_FALLBACK` 和 `VIDEO_ENCODER_FALLBACK` 区分重试原生硬编和切到软编。

在 `linux_host_codec_test` 或 `mac_host_codec_test` 后加 `--continuous` 验证每种格式连续 90 帧的编码和解码。单独加 `--check-encoder-retry` 模拟 H.264 硬编出错、超时和迟到回调，验证原帧重试及软件关键帧恢复。Linux 验收脚本的 `--av1`、`--h264` 可分别指定 `hardware`、`vea`、`native` 或 `software`。例如 `python3 tests/verify_linux_host_codecs.py <测试程序路径> --av1 software --h264 vea` 要求 AV1 软编、H.264 通过 VEA 硬编。

- **Windows** · `windows_h264_test.exe --require-viewer-hardware` 检查 AV1、H.264 连续解码、像素和回退。具有 AV1 编码能力的设备可用 `--require-av1-hardware` 验证硬编实际出帧和会话中回退。
- **macOS** · `mac_host_codec_test` 验证 Host 编码器，`mac_host_codec_test --viewer-decoder` 检查解码器输出、RTP 时间戳与关键帧恢复，可在无桌面的会话运行。
- **Linux** · `linux_host_codec_test --viewer-decoder` 检查连续帧，按设备能力增加 `--expect-h264-hardware` 或 `--expect-av1-hardware`。Host 编码另用 [verify_linux_host_codecs.py](../tests/verify_linux_host_codecs.py) 检查目标格式和软硬件后端。

跨基线互通使用同一个待发布的信令实例。验收记录区分原始发布包、带统计的测试构建和合成画面，记录实际使用的客户端和服务版本、选路及编解码后端。

### TURN 码率和关键帧

信令通过 ICE 的 `max_rate_kbps` 下发中继上限，默认 12000 kbit/s。可用服务配置 `TURN_MAX_RATE_KBPS` 或命令行 `--turn-max-rate-kbps` 调整，范围为 1–100000。该值使用千比特每秒，coturn 的 `max-bps` 使用字节每秒。给音频、重传和协议开销预留余量。旧信令未指定上限时，新客户端也按 12000 kbit/s 处理。直连不受这项限制。

TCP/TLS 中继取消原来的 10485760 bit/s 视频下限，初始值为 3 Mbit/s，上限为 5.5 Mbit/s。信令或窗口另有更低的上限时按较低值处理。Viewer 会通过控制通道报告下行限制。切换 ICE 路径时重新计算，重复协商或窗口更新不会反复提升初始码率。调试时同时检查两端的 `ICE_SELECTED` 和 Host 的 `VIDEO_LIMIT`。其中 `start=0` 表示本次更新没有重设起始值。

Host 创建 WebRTC 连接时将发送批次间隔设为 5 毫秒。此时还没有选出 ICE 路径，因此该设置也适用于 UDP 和直连。低码率大画面的软件 AV1 关键帧优先缩小体积，后续帧再细化。Mac 原生 VideoToolbox 兼容路径在设备支持时设置一秒内的输出限制，允许平均目标的 1.5 倍。此限制不保证单个关键帧的大小。VEA 使用 Chromium 自己的码率控制，不设置这项限制。

从 2.3.7 起，双方继续报告连接级 `VIDEO_LIMIT`。仅 Host 写入视频发送参数并报告 `VIDEO_SENDER_LIMIT`。纯接收的 Viewer 即使存在 WebRTC Sender 对象，也无需配置发送参数。其本地诊断应为 `sender_count=0`、`sender_failures=0`，不应有 `sender_ok`。成功建立视频传输后，应同时核对 Host 的 Sender 限制已成功写入。缺少编码项或写入失败仍按 Host 故障处理。

### 固定策略回放

两条基线分别构建并运行 `desktop_core_test`、`diagnostics_test`、`video_rate_replay_test`。后者覆盖预算骤降、小幅回升、多流计数、RTX、静止和计数重置。具备 H.264 硬编的机器额外运行 `windows_h264_test.exe --check-vea-rates`、`mac_host_codec_test --check-vea-rates` 或 `linux_host_codec_test --check-vea-rates`。该项直接检查 VEA 出包和请求值，设备缺少支持时会失败。Windows 再运行 `--require-h264-rate-changes`，Mac 用 `--continuous` 按声明的 30 fps 提交 H.264 连续帧。

在 Host 导出诊断时同时选中会话信息和事件。用下列命令重放一次上限固定为 5.5 Mbit/s 的 TCP/TLS 中继会话。输入也可换成包内的 `video_samples.jsonl` 或带 `VIDEO_SAMPLE` 的单次 Host 会话输出。只使用本机匿名样本进行分享。

```sh
python3 tests/test_replay_video.py
python3 tests/replay_video.py diagnostics.zip --expect-limit-bps 5500000 > replay.csv
```

窗口或信令限制更低时传入实际的固定上限。多次切换预算时省略 `--expect-limit-bps`。该选项逐个检查活跃区间的连接和 Sender 写入、出帧时的编码请求。绝对时间、IP、流 ID 和未识别的字段不会出现在 CSV 中。

| 层次 | 核对方法 |
| --- | --- |
| 连接与 Sender | `limit_bps`、`limit_ok` 对应连接写入。`sender_count`、`sender_failures` 统计本轮连接设置以来的视频 Sender 写入次数和失败次数。`sender_limit_bps`、`sender_ok` 对应最后一次写入。 |
| 编码 | 对齐 `requested_video_bps`、`adjusted_video_bps`、`encoder_request_bps` 和 `encoded_bps`。前两项来自 WebRTC 的 SetRates。后两项分别是最近编码请求和本区间的实际编码产出。检查 `encoder_path` 与 `encoder_backend`。 |
| 发网 | 本项目的两条 WebRTC 基线已把 RTX 负载合入发送字节。先减去重传得到首传。`retry_pct` 的分母为首传和重传之和，零流量时留空。RTP 负载不含音频、包头和 TURN 开销。 |
| 分段 | `baseline` 表示建立基准或样本不可比较。`idle` 表示区间内无编码帧且无 RTP 负载。其余有效区间标为 `active`。缺少 RTT 或带宽估计时留空。离线回放不改变连接上限。 |

### Windows Viewer 硬解和绘制

在硬解可用时，默认通过 D3D11 视频处理器直接缩放并显示 NV12 纹理。诊断中的 `decoder_backend=D3D11` 表示硬解，`renderer=D3D11` 表示 GPU 呈现。使用 `--viewer-renderer=d2d` 可对照原先的 CPU 回读和 Direct2D 上传路径，`--viewer-renderer=gdi` 可验证 GDI。设备不支持原生绘制时自动回退。比较 CPU 和 `paint_fps` 时保持 Viewer 可见。DXGI 报告窗口被遮挡时，接收帧数不能代表实际显示帧数。

### Mac Host 按 Windows Viewer 窗口编码

Mac Host 默认在 TCP/TLS 中继且 Windows Viewer 报告有效窗口尺寸时按窗口编码。直连和 UDP 默认发送原图。要让其他路径也按窗口编码，退出已运行的 Host 后执行以下命令。

```sh
open -n -a wRemoteDesktop --args --role=host --wrd-viewport-scale=auto
```

159 通过认证后的控制通道协商窗口能力。Windows Viewer 在能力协商后报告当前显示器可用的视频区域，显示后按实际客户区更新。Host 保持桌面分辨率，在采集线程等比缩图。接近原图一半时优先使用精确的 2:1 缩放，每边最多超过窗口 10%。同机对照可用 `fit` 精确适配窗口，或用 `native` 在同一套码率控制下发送原始像素。旧 Viewer 沿用原有行为。

在 Viewer 诊断中核对 `peer_desktop_w/h`、`peer_viewer_w/h` 与接收的 `width/height`。比较 `peer_scale_ms`、`peer_encode_ms` 和 `paint_fps` 可区分缩放、编码与实际绘制。码率分别看 `peer_requested_video_bps`、`peer_adjusted_video_bps`、`peer_vt_average_bps` 和实际视频载荷 `peer_video_bps`。导出诊断前先持续滚动，并记下当时 Viewer 的进程 CPU。

### 自适应视频试验

从 2.3.7 起，Windows、Linux 和 macOS 启动器按相同规则向各自的会话子进程传递视频选项。只有显式指定 `observe` 或 `on` 才启用试验模式。反馈、设备调档和画质菜单目前由 Mac Host 协商。重建会话后生效，保留原生共享确认。

| 选项 | 用途 |
| --- | --- |
| `--wrd-adaptive-video=off` | 默认。保持旧协议、窗口预算和固定上限。 |
| `--wrd-adaptive-video=observe` | 协商 `wrd-video-route-v1`，每秒记录提议值，TCP/TLS 仍守住 5.5 Mbit/s 和更低硬上限。 |
| `--wrd-adaptive-video=on` | 仅协商成功且任一端使用 TCP/TLS 中继时动态写入。 |
| `--wrd-video-size-table` | 在 on 模式单独启用 Mac 按实际编码像素和目标帧率插值的预算表，替换原窗口公式。 |
| `--wrd-video-refine` | 在 on 模式和网络稳定时，对没有有效量化值的编码结果试送最多两张增量帧。保留软件 AV1 原有细化。 |
| `--wrd-video-fixed-rate` | 在 `on` 下固定网络上限为 5.5 Mbit/s 或更低的硬上限，单独对照设备调档。 |
| Viewer 的 `--wrd-video-receive-bps=N` | 对支持显式选路的 Host 声明 1,000 至 100,000,000 bit/s 接收上限。旧 Host 使用原有消息。 |

从 2.3.0 起，先在 Mac Host 上使用 `--wrd-adaptive-video=observe --wrd-video-feedback`。Windows Viewer 无需额外参数。观察模式可采样和计算，不执行调档。完成观察后可按需叠加以下开关。

| Mac Host 选项 | 作用 |
| --- | --- |
| `--wrd-video-feedback` | 协商分段统计。使用帧率、尺寸或画质选项时自动启用反馈。 |
| `--wrd-video-fps` | 允许从 30 fps 降到 24、15 fps，再逐档恢复。 |
| `--wrd-video-resolution` | 允许调整采集输出尺寸，保留桌面原始几何和输入坐标。 |
| `--wrd-video-quality` | 配合 `on`、帧率和尺寸两个开关，向 Windows 提供四档画质菜单。 |

完整试验从 Mac 的应用目录启动。保留原生授权与本机共享确认。

```sh
open -n ./wRemoteDesktop.app --args --wrd-adaptive-video=on \
  --wrd-video-fps --wrd-video-resolution --wrd-video-quality
```

确认任一方向实际选择了 TURN/TCP 或 TURN/TLS，并核对 `VIDEO_FEEDBACK` 的 `complete`、`submitted`、`decoded`、`painted` 与 `reason`。在 Windows 依次选择四种模式，切屏、遮挡和最小化后检查过载计时是否中断，断开重连后应恢复自动。用上一版 Viewer 复测，确认无菜单时网络控制仍可独立使用。回退时关闭应用，以默认参数重新启动。

构建并运行 `video_feedback_test`、`diagnostics_test` 和 Linux 的 `host_video_test`，覆盖设备瓶颈、恢复、诊断脱敏和单侧 TCP 窗口往返。Windows 的 `viewer_feedback_test` 用 WebRTC 接收统计对象检查反馈增量和换流重置，`viewer_display_menu_test` 覆盖原生菜单、语言刷新和旧端隐藏，Mac 另跑 `mac_viewport_test` 核对缩放。

在 Linux 构建并执行 `adaptive_video_test`，也可将该程序传给回放工具。2.0.2 样本没有脏区统计，使用每秒超过两张编码帧近似运动，须另给硬上限。新样本优先使用自身的上限和运动字段。相同输入应产生相同的 `replay_reason` 和 `replay_bps` 序列。

```sh
python3 tests/replay_video.py host.log --controller ../out/wrd_release/adaptive_video_test --hard-bps 12000000
```

检查 `VIDEO_ROUTE`、`VIDEO_ADAPT` 和 `VIDEO_SAMPLE`，区分动态提议值、已应用限制、WebRTC 分配和发送量。缺少采样或出现 `VIDEO_ROLLBACK` 时核对下一次写入，单列计数重置和切换路径的区间。

### 实机矩阵

同一 Release 构建依次比较 A 固定上限 5.5 Mbit/s（仍取更低的硬上限）、B 仅动态上限、C 加尺寸表、D 加静止细化。二期分别开启设备反馈和缩放。每项先与相邻版本对照。固定源内容、滚动速度、窗口物理像素、编解码后端和中继条件。主要场景按 ABBA 交错至少两轮每组，有异常时追加复测并保留异常轮。

| 组别 | 操作与核验 |
| --- | --- |
| 可重复基准 | Linux 合成 4096×2160、30 Hz 文字滚动，1080p Viewer。先在 7.2 Mbit/s 复核，再分别固定 3、5、10、20 Mbit/s。每轮滚动至少 60 秒，停稳 5 秒。加入高变化内容，避免只测一直用不满上限的桌面。 |
| 突变与恢复 | 同一会话依次限速 20 → 7.2 → 3 → 10 → 20 Mbit/s，每档至少 45 秒。另测仅增加排队延迟、仅发生短突发和窗口突然缩小，记录降档与恢复时间。 |
| 目标设备 | Mac 4K Host → 前台 Windows Viewer，分别用 1080p 窗口和 4K 原尺寸，分别核对 AV1、H.264 实际后端。将 Intel 与可取得的 M4、M5 结果分开。 |
| 声音 | 7.2 Mbit/s 与突变场景分别测全程关、全程开、同会话关 → 开 → 关，每段至少 50 秒。真实系统声音由本机用户开启。固定测试音只能验证音频传输负载，单列结果。 |
| 兼容与隔离 | 直连、TURN/UDP、TURN/TLS、单边 TCP、新旧端双向组合、138 与 Stable 交叉连接。验收重连、键鼠和文件传输。网络整形仅作用于隔离测试连接，记录实际选路、下行 TCP 算法、门限、限速及 RTT。 |

### 指标怎么算

在合成桌面嵌入递增帧号，匹配源帧生成和首次可见时间。同机共用单调时钟，跨机记录时钟偏差、漂移与误差上界。误差不可控时只报告本端间隔和往返指标。首帧等待单列，分别报告全程、各段稳态和每次切换前后 5 秒。

| 指标 | 计算与排除项 |
| --- | --- |
| 绘制与冻结 | 按成功呈现的新帧计 fps，另从前台采样识别不同帧号。最长冻结取连续运动时相邻新画面间隔的最大值，段末仍未恢复时记录至段末并标注。静止和人为遮挡不计入。 |
| 画面延迟和画面年龄 | 每个可见帧首次出现时间减源帧生成时间，计算 P50/P95，另报未显示的帧数。再按固定时间间隔采样，用当前时间减屏上帧生成时间计算画面年龄 P95，计入冻结。 |
| 网络与设备 | 首传和 RTX 分列拒包次数与检查总数，无中继观测填未知。保留音频中断次数和最长中断、两端进程 CPU、编码后端、关键帧字节数和实际视频流量。 |
| 文字画质 | 以相同输出尺寸的无损参考图为准，固定缩放算法、亮度平面和文字区域。对参考亮度极差至少 56 的 8×8 块计算 SSIM，按块数加权，单列关键帧、运动稳态及停稳后各时间点。保留相同位置截图供复核。 |

### 2.3.1 原始 4K 与降档恢复

1. 在隔离的 TURN/TCP 会话中使用 4K Mac Host 和前台 Windows Viewer。临时授权仅限测试应用，每次保留本机共享确认。使用专用滚动文字页。若用 VNC 操作弹窗，同意后断开 VNC，再开始计时。
2. 在完整试验命令上增加 `--wrd-video-fixed-rate`，按 7.2 Mbit/s 限速。先依次切换画质、缩窗、最小化和恢复。另开一轮，选择原始分辨率后持续滚动至少 60 秒。确认实际编码尺寸、H.264 VEA 路径与硬解状态。支持外部控制时检查 `VIDEO_H264_RATE mode=external`。分开统计切换初期和滚动第 5 秒之后的绘制帧率、新画面间隔 P95、最长冻结。停滚后在 0、300、500、1000 和 3000 ms 取相同文字区域，核对是否停在最后一次更新。
3. 去掉固定开关，增加 `--wrd-video-size-table`，使用自动画质。同一会话依次限制为 20、7.2、3、10、20 Mbit/s，每档 45 秒。对照 `adapt_reason`、`applied_bps`、`hard_bps`、`available_bps`，按区间时长换算编码与首传速率。若只有 WebRTC 降速，另加更低限速的压力轮，直到出现 `severe` 或 `congested`，再核对冷却、首个 `raise` 及恢复目标。仅在专用中继上限速。
4. 用同版本 `adaptive_video_test` 回放日志，检查缺少带宽估计、多路、低需求和路径切换。记录旧轨迹回放与真实闭环的区别。结束后按独立应用标识撤销本轮权限，探测确认，再移除测试副本并恢复桌面。

### 2.3.2 原始 4K 切换与极端拥堵

沿用 2.3.1 的隔离、中继、确认和清理流程。两条基线使用相同的合成滚动页、前台窗口和采样方式。

1. 在固定预算下先自动滚动 15 秒，滚动中切入原始分辨率并保持 60 秒，然后回到自动画质。只取已报告原始尺寸的样本，记录切换命令到首次连续 3 个采样绘制达到 15 fps 的首个样本所需时间、前 10 秒绘制中位数、新画面间隔 P95 和最长间隔。与先选原始再滚动分开比较。
2. 使用动态上限和尺寸表，在专用中继上先限速 7.2 Mbit/s，再降至 2 Mbit/s 并短时增加排队，最后恢复到 10 Mbit/s。核对源页面仍滚动、`capture_moving`、`encoder_moving`、增量帧数、重传字节和 RTT 增量。编码输入受阻时若采集仍有变化，不应判为静止。区分保持、降档与缺样。积压尚未消退时，少量增量帧不能触发连续降档。恢复后核对冷却、按需提速和停滚时的状态。
3. 用 `adaptive_video_test`、`host_video_test` 和 `tests/replay_video.py` 验证零产出、单关键帧、少量重传、连续拥堵、窗口隐藏、多路、切换与旧样本兼容。若实测未触发某一分支，单列模拟或回放结果。

### 2.3.3 低帧率恢复、硬编回退与停滚画面

1. 沿用 2.3.2 的隔离测试，保留本机共享确认，采样期间断开远程管理画面。用自动画质和尺寸表，在 7.2 Mbit/s 连续滚动 24 秒，降至 2 Mbit/s 并短时增加排队，30 秒后恢复到 10 Mbit/s，继续滚动 100 秒。若恢复缓慢，再单独做 160 秒恢复轮。记录降档前上限、最低值、首次提速和恢复到原预算的时间，并对照实际首传、绘制帧率和编码路径。未发生降档的轮次单列。
2. 用 `adaptive_video_test` 和旧轨迹复测不超过 5 fps 时的 5 秒累计。验证可用带宽不足、只有队列排空、采集静止或关键帧打断时不会按低帧率条件提速。旧轨迹只能检验相同输入下的决策，无法预测新预算下的网络反馈。
   如果可用带宽估计仍低于 0.8 Mbit/s，结合 `device_reason=low-rate`、`scale_percent` 与实际编码尺寸检查临时缩放。验证缩小时不越过尺寸上限，恢复时不重设起始码率。在声音关闭的会话核对 `VIDEO_IDLE_AUDIO` 的限制与撤回是否成功。另用已授权声音的会话确认请求开始后不再限制。若首个一秒样本之前已有 `VIDEO_LIMIT` 收紧上限，单列使用该初值的回放结果。

3. 分别运行 `linux_host_codec_test --check-encoder-retry` 或 `mac_host_codec_test --check-encoder-retry`，确认主动跳过关键帧后用最新画面重试，连续跳过达到阈值后仍会回退。对照真实错误、超时与迟到回调。双机测试检查 `VIDEO_H264_RATE`、`VIDEO_VEA_FALLBACK`、`VIDEO_ENCODER_FALLBACK` 和实际输出路径。
4. 使用可复现的滚动终点，按 2.3.1 的时间点截取 Viewer 同一文字区域，与终点参考图对比。核对停止变化后补送不会触发连续运动或无休止刷新。保留滚动中切入原始分辨率、预选原始分辨率、五档限速、模式切换和最小化恢复对照。结束后逐个撤销本轮标识的权限并验证，删除副本，恢复原桌面。
5. 在独立补测中为每次停滚生成唯一的终点标记。标记仅在源端停止滚动并复位至已知位置后显示，Viewer 校验标记及校验字节，记录从发出停滚命令到首次读到标记的时间。分别在预选原始、滚动中切换后回自动、仍限速 2 Mbit/s 时停滚。低带宽下保留 6 秒和 10 秒的文字样本，区分终点送达与细节恢复。记录临时缩放期间的尺寸和空闲音轨限制是否按预期撤回。

### 2.3.4 原始 4K 稳定性、常规恢复与低带宽文字

1. 沿用 2.3.3 的隔离与清理步骤。固定 7.2 Mbit/s，分别重复预选原始画质和滚动中切换。记录 5 秒后的绘制中位数、新画面间隔 P95、最长间隔、目标帧率和编码耗时。用 `video_feedback_test` 分别覆盖编码轻微超时、真实过载和 Viewer 过载。
2. 动态预算和尺寸表下依次限速 20、7.2、3、10、20 Mbit/s，每档 45 秒。自解除 3 Mbit/s 限速计时，记录可用带宽达到当前上限 95%、首次提速、达到恢复目标的时间及实际首传。核对无重传、至少 15 fps 且每个样本都有足够编码和首传的连续 2 秒窗口。另测极端排队、低帧率、静止、只有队列排空、丢包和关键帧，确保不误用快速恢复。
3. 保持 2 Mbit/s 限速到停滚后 10 秒以上。在第 1、3、6、10 秒比较同一文字区域的亮度 SSIM，另报终点标记首见时间、缩放解除、`refined_frames` 和首传字节。用 `adaptive_video_test` 和 `host_video_test` 检查次数上限、跳帧、再次运动、换路和带宽门槛。静态细化不得触发主动提速或无限重试。若停滚后恢复尺寸时估计带宽仍不足 0.8 Mbit/s，检查未请求声音时已有的空闲音轨限制在 6 秒后撤回，估计回升及用户请求声音时提前撤回。

### 2.3.5 极端拥堵、突降停滚与切入原始 4K

1. 沿用 2.3.3 的隔离、逐次本机确认和清理步骤。对两条线使用相同的滚动画面，将专用中继从 7.2 降到 2 Mbit/s，模拟排队 30 秒后恢复到 10 Mbit/s，继续滚动至少 100 秒。记录 `low-rate` 持续时间、首个提速、稳定恢复到降速前预算的用时、末段首传与绘制帧率。若本轮没有进入临时缩放，单独标明。用 2.3.4 的五档场景验证常规恢复。
2. 另起会话，在突降后立即停滚，并对照第 11 秒与第 30 秒停滚。继续保持限速，分别报告终点标记、停滚后 1、3、6、10 秒的同区域 SSIM，以及画面恢复尺寸、首次实际交付和细化尝试。检查 8 秒细化窗口与 9 秒空闲音轨限制。立即停滚时单独检查没有触发缩放、有近期运动且存在实际重传的情形，确认只在队列压力减轻后尝试发送。新的画面变化会重新计时。没有交付终点标记的截图不能计作最终文字清晰度。
3. 固定 7.2 Mbit/s，重复滚动 15 秒时切换原始画质以及启动即选原始画质。比较指令到首个原始尺寸画面的时间、切换附近最长画面间隔、绘制帧率和停滚画质。结合 `viewer_feedback_test` 的 799/800 ms 边界检查反馈节奏。用 `adaptive_video_test` 核对拥堵冷却与静态细化，用 `host_video_test` 覆盖静止缺样和反馈失效。159 还需核对仅 TCP/TLS 中继配置、混合入口和空配置的差异，并观察静止后流量。

### 2.3.6 突降停滚、原始 4K 起步与常规恢复

1. 沿用 2.3.5 的独立应用标识、专用信令与限速中继，每轮核对原生共享确认。两条线都在降速约 1 秒、11 秒和 30 秒后停滚。用本轮唯一终点标记确认首见延迟及最后一帧，记录首传、重传、关键帧与文字 SSIM。检查未变画面、过期、换路、PLI 和重复请求。测试结束撤销本轮授权，清理临时应用及测试配置并恢复显示设置。
2. 预选原始画质与滚动中切换分别重复。记录从菜单指令到首个连续 3 个样本满足原始宽度和至少 15 fps 的起点，同时记录画面标记的最长间隔、前 10 秒和稳态帧率。检查隐藏窗口、过期反馈、错误流、重复选择、常规反馈回补、非 4K 源与高性能设备恢复 30 fps。
3. 重复 2.3.4 的五档限速。对照 2.3.5 日志回放，分开记录解除限速后首次提速、回到恢复目标和实际首传。检查限速期间误提速、估计横盘、重传、静止和临时缩放。连续 3 秒小幅增长后回落时不得误提速，另测持续 5 秒回升和连续两次大幅回升跨过上限 95% 的情形。区分单次交付率 68% 与整个窗口仅交付 68%，检查采集末尾连续 7 次与 8 次无变化的边界。继续做 2.3.5 的长时间极端排队回归，确认没有误回退或丢失停滚画面。
