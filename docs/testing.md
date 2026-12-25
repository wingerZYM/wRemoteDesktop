# 桌面与协议验收

## GTest 日常入口

小版本先检验变更涉及的行为。**续期、超时和收件重叠默认使用模拟时间。** 设备脚本按下表选用。后文保留专项复现步骤，不能把所有命令依次执行当作发布流程。

在匹配的 Chromium `src` 下使用[固定测试目录](build.md#复用构建目录)。Linux x64 需要 GTK 3 和 GStreamer 开发头文件。其他平台按工具链选择目标。报告在缓存外单独保存。

```sh
D=out/wrd-test/linux-x64
GST=${GST:-/usr/include/gstreamer-1.0}
python3 -B remote_desktop/tools/build.py --profile test --platform linux-x64 \
  --gstreamer-include-dir "$GST"
Q=$(mktemp -d)
python3 -B remote_desktop/tests/run_gtests.py --bin "$D" --output "$Q/quick" --shuffle
```

`wrd_unittests` 按[同一份清单](../tests/gtest_suites.json)编译当前平台的快速测试。两条基线各跑一次 Linux 快测，覆盖实际生成的继续共享控制器。Windows 和 macOS 可在本平台用同一入口运行公共子集。完整测试构建目标为 `remote_desktop:tests`。分进程保留各套件的 ICU、线程池、平台事件循环和命令行环境，默认并行度 4。客户端包不依赖测试程序。

| 变更或问题 | 最小回归 | 需要额外证据的条件 |
| --- | --- | --- |
| 启动、取码、连接状态、首帧前拒绝、停止、换码、设置或脱敏 | `quick` 中的启动器、配置、数据通道、诊断和 ICU | 改了系统拉起、进程间通信、归档或安装时补对应原包短测 |
| 继续共享、按钮延迟、输入暂停、聊天编辑、收件和到期 | `quick` 中的 `continue_timer_test`，按 15、30、60 分钟参数化，另测不限时共享 | 变更系统休眠、时钟、原生事件循环，或模拟与实机不一致时，仅补受影响方向 |
| Linux 设置、共享条、输入、绘制、选址及显示菜单 | `ui` 在私有 Xvfb 和 D-Bus 上跑 | 物理多屏、窗口合成、系统授权和 Wayland 门户需目标桌面 |
| 双向聊天和文件协议 | `peers` 按成功、空文件、拒收、双方取消、断开、重名和两种聊天模式跑 9 组双向传输 | 管道和文件选择用替身。真实 ICE、系统剪贴板、原生另存和旧包权限交集单独核验 |
| 视频、音频与反馈 | `quick` 中的码率、反馈、Pacer、声音授权和模拟设备。按需跑编解码 GTest | 硬件、音频回环、跨网、真实容量变化与持续绘制保留设备或网络证据 |
| 冻结包与回退包 | `release` 离线检查归档并重放分项、互通和网络 | 只补缺项和失败复现。二进制、环境或签名变更时复核证据适用范围 |

```sh
# 只重跑一个边界，或打乱顺序检查共享状态
"$D/continue_timer_test" --gtest_filter='*RenewTwiceThenExpireAtFiveMinutes/Minutes30'
"$D/continue_timer_test" --gtest_shuffle --gtest_repeat=10

# Linux 138 换轨。旧发送器开始停止后应跳过，新发送器尚无 SSRC 时也要写上限
"$D/host_video_test" --gtest_filter='VideoSendersTest.*' --gtest_shuffle --gtest_repeat=10

# Linux 隔离界面和本地双端。跨基线时将 PEER 设为另一条线的同平台 GN 目录
python3 -B remote_desktop/tools/build.py --profile test --platform linux-x64 \
  --gstreamer-include-dir "$GST" --test-target wrd_ui_tests --test-target upload_peer_test
python3 -B remote_desktop/tests/run_gtests.py --bin "$D" --suite quick --suite ui \
  --suite peers --peer-bin "${PEER:-$D}" --output "$Q/regression" --shuffle
```

`ui` 需要 `xvfb-run`、`dbus-run-session` 和可用的软件 OpenGL。文件测试每场有独立临时目录，两个端点分别写 XML。18 场对应 36 个端点结果。Windows 和 Mac 原生窗口 GTest 按后文的会话条件运行，使用 `--gtest_output=xml:文件路径` 留存结果。需要真实设备的模式显式选择，例如 `--check-vea-rates`，缺少兼容硬编码器按跳过处理。独立设备程序仍保留原有的特殊返回码。

### 模拟时间和证据范围

[文件收发 GTest](../tests/upload_flow_test.cc)在 Linux 快速测试中运行。它使用两端实际的文件协议、顺序读写和临时目录，模拟选址和有序消息的单程 50 ms 延迟。8 MiB 文件按 32 KiB 分块，旧版逐块确认，新版最多允许 8 块未确认。接收方同意且目标已打开才授予额度。发送端每收到一次按顺序的写入确认才能补发一块。元数据或初次确认没有 `window_chunks` 时按单块处理，不改文件通道名。

从发起请求到最终回执计时。在没有额外磁盘和链路瓶颈的固定对照中，新版耗时应不超过单块的一半，未确认文件数据不超过 256 KiB，最终字节必须一致。XML 记录 `elapsed_ms` 和新版的 `peak_unconfirmed_bytes`。另测卡片速度归零、空文件、延迟批准、异常确认、写入积压、取消清理、保存冲突及文件停滞期间的聊天。模拟耗时不能推算公网速度。用 `--suite peers` 配对升级前后的二进制核对旧协议双向互通。

[续期测试](../tests/continue_timer_test.cc)使用 Chromium `base::test::TaskEnvironment::TimeSource::MOCK_TIME` 和 `FastForwardBy`，驱动与客户端同源的定时器和实际收件逻辑。校验提醒前 1 毫秒、准点暂停、159 的 1999 和 2000 毫秒按钮边界、138 的即时可用、续期后重新起算、5 分钟前 1 毫秒及准点断开。分别覆盖先收件或先续期、拒绝、取消、到期后迟到回调及销毁。用 GMock 检查输入暂停顺序。模拟时间只进测试二进制，未改变产品超时或授权流程。

真实桌面短测关注窗口是否可见、焦点、输入和停止。只有需要证明操作系统行为时才安排真实计时，保留当次原始时间戳。一次真实场景足以说明的行为不按所有语言、协议和角色重复等待。模拟结果不能写成签名、实体输入、授权、真实时间或网络实测。

### 短时性能诊断

在匹配的 Chromium src 下使用测试目录中的 `diagnostics_test`、`viewer_launcher_test` 和 `host_launcher_test`，Windows 加 `.exe`。仅复核本项时分别使用 `--gtest_filter='PerformanceTest.*:DiagnosticsTest.RouteSwitch*'`、`--gtest_filter='ViewerLauncherTest.KeepsShortHistory*'` 和 `--gtest_filter='HostLauncherTest.FinalPerformance*'`。

[性能 GTest](../tests/diagnostics_performance_test.cc) 同步推进墙钟和单调时钟，覆盖回传先后顺序、无匹配及重复绘制、按秒汇总、排队与采集等待、静止和积压、路径变化、回退报告新旧、会话结束、敏感字段过滤和 ZIP 选择。启动器用例核对停止期间最后一段仍可导出，下一场拒绝旧进程迟到数据。指标含义见[短时性能记录](support-menu.md#短时性能记录)。这些用例验证计时与归档逻辑，实际流畅度仍需对应场景的诊断。

[逐帧统计 GTest](../tests/viewer_video_stats_test.cc) 使用内存消息管道和 Chromium 的真实统计解码器，验证通道早到、晚到、切屏、移除、关闭以及同名旧通道。共享通道只转交当前屏幕的统计，不根据相邻时间猜测输入回执。Windows 的 [Viewer 菜单 GTest](../tests/viewer_menu_test.cc) 在独立桌面展开原生菜单，要求外层消息循环在菜单关闭前能连续触发三次重绘，回车仍能选择菜单项。两者均已纳入对应平台的快速套件，可单独运行 `viewer_video_stats_test` 和 `viewer_menu_test.exe`。

### GTest 发布证据重放

从本仓库根执行。使用独立保管的清单摘要和对应的原始证据。没有补充材料时省略 `--closeout` 和 `--review`。有明确批准的逐包延期时才提供 `--approvals`。

```sh
python3 -B tests/run_gtests.py --suite release --bin "$BIN" --output "$REPORT" \
  --inputs "$BATCH" --rollback "$ROLLBACK" \
  --closeout "$RECEIPTS" "$EVIDENCE_SHA256" --review "$REVIEW_JSON" "$REVIEW_SHA256"
```

- `--inputs` 下默认使用 `candidate/` 和 `field/`，可用 `--candidate` 和 `--ledger` 指定。读取端复用现有归档、计划、授权与双端回执校验。补充互通报告必须与原批次、摘要和重新计算的预审一致。
- [原生 GTest](../tests/release_acceptance_test.cc)逐项注册 `ReleaseSlot`，以原始尝试次数、双向要求和逐包批准判断。失败或阻断优先。缺反向、无记录及延期分别留痕，延期不计通过。`ReleaseInterop` 要求同来源同信令组八个方向齐全。`ReleaseNetwork` 单列已核对的网络记录，缺记录时跳过。分项、网络与规则自测分别计数。
- 每次使用新目录，输出各程序的 XML、日志和 `summary.json`。汇总的 `groups` 按套件分类，`evidence.slots` 可追溯用例、方向、包及记录。默认每进程 45 秒超时。退出码 0 表示所选测试全部通过，1 表示失败、阻断或执行错误，2 表示仍有待测、跳过或延期。以运行器退出码和汇总为准，单独的 GTest 进程可能在跳过时返回成功。任何结果都不自动发布。
- Windows 的短码与完整邀请兼容检查合并到 `verify_apps.py --check-invitations`，使用本地测试信令。Linux 双向串行协议测试仅使用 `--suite peers`，Windows 与 WSL 互通、独立并发压力测试仍用 `verify_cross_platform_upload.py`。
- 同一输入、相同观察点和判据只保留一套产品断言。产品逻辑和计时边界归 GTest。运行器 `run_gtests.py` 负责启动和汇总，运行它无需再跑一遍 Python 自测。只改客户端或 GTest 时，跳过 Python 工具自测。
- 修改工具时只测受影响的工具。例如从仓库根运行 `python3 -B -m unittest discover -s tests -p 'test_*route_switch.py'` 验证双端日志归一化和证据拒绝条件。改动公共格式或跨工具依赖时再扩大范围。工具自测不增加产品通过数。实机脚本仅补 GTest 无法观察的系统行为、归档或真实网络证据。

下文命令从本仓库根目录执行，按目标平台准备所需客户端、信令和测试二进制。

## Chromium 生成代码回归

在每个开发分支的仓库根运行 `python3 -B tests/verify_remoting_generators.py --src-root /path/to/chromium/src`。指定的源码树必须通过 `remote_desktop` 指向当前仓库。脚本在临时目录中分别生成 Windows、macOS、Linux 的 Host 和传输代码，覆盖对应编解码选项的开关组合，无需编译客户端或启动桌面。

检查 Host 未声明 RTC 日志下载，传输层未设置事件日志工厂或调用录制启停方法，同时保留 ICE 选路、视频统计、声音、聊天和双向文件能力。升级 Chromium 时先复查失败的生成规则，再按下文验证真实会话和内存趋势。

## 统一客户端归档

在对应平台解压客户端包，运行 `python3 tests/verify_product_version.py --bin /path/to/extracted --client-only`。Windows 使用 `python`。清空试验参数，从首页依次使用两个角色，核对会话结束后子进程退出。对照显式 `--wrd-adaptive-video=off`，两组均不应动态调整上限或显示画质菜单。检查同版、两个 Chromium 基线双向互通和上一公开版本的双向连接。

Windows 用 `python tests/verify_windows_unified.py --bin C:\qa\client --signaling-bin C:\qa\server` 验证取码、取消、默认拒绝、旧码失效和返回首页。两个参数分别指向含 `wRemoteDesktop.exe` 和 `wRDSignaling.exe` 的目录。另用 `verify_support_windows.py --bin C:\qa\client\wRemoteDesktop.exe --out C:\qa\results` 验证支持菜单和诊断导出。

支持菜单默认用 `BitBlt` 截取前台合成桌面上的可见窗口。在已隔离的隐藏桌面可显式加 `--offscreen`，先刷新目标窗口及子控件，再用 `PrintWindow` 绘制客户区，检查图像非空白。脚本本身不创建隐藏桌面。日志和输出目录标明取图方式，两种模式均检查离线许可、诊断 ZIP 与预览内容、关闭和进程退出。取图失败会直接报错。离屏结果不覆盖前台合成、遮挡或窗口边框。设置切页会重建控件，检查键盘导航时要等目标页选中，每次按控件 ID 重新查询句柄和焦点。

Windows 文件回归在隔离桌面运行 `win_upload_test.exe`。接收端分别在识别到“另存为”选框和选框显示后结束会话，再从会话面板打开发送选框并结束会话。三种情况都要检查选框及其父窗口已销毁，未触发选中文件或用户取消的回调。重复运行时保留各阶段的标准错误输出。

### Windows x64 替换 FFmpeg 重建

1. 对每条 Chromium 基线分别保存原包、解包客户端、GN 参数与 FFmpeg 修订号的摘要。核对第三方源码包的 SHA-256 和修订号，在隔离目录解出 FFmpeg。只在副本的 `libavutil/mem.c` 增加含基线和修订号的导出常量，用于识别最终链接来源。
2. 从匹配的 Ninja 构建图提取 `ffmpeg_internal` 和 `ffmpeg_nasm` 的编译命令与对象清单。保留目录层次、配置头、目标参数及工具链，从副本重编全部 C 和汇编对象，分别生成独立静态库。逐项核对输入、对象、库和响应文件，禁止混入原 FFmpeg 对象。
3. 分别在客户端和 `windows_h264_test` 的链接命令中替换两份库，输出到单独目录。检查链接日志中实际装入的 `mem.obj` 和汇编成员，确认新程序有标记、原始程序无标记且哈希未变。试验程序不进入分发包。
4. Windows 上核对版本和首页，在原版与替换版运行视频协商、解码、硬编报错及超时回退。另用替换库的 `avcodec_send_packet` 和 `avcodec_receive_frame` 解码已知的 48 kHz 单声道 PCM S16LE，逐字节比较 480 个样本。分别记录 FFmpeg 解码结果和 WebRTC 视频路径。

## 授权隔离测试

以下为设备专项及旧批次复现步骤。日常变更先跑 GTest，不默认启动虚拟机、请求 UAC 或进行真实计时。

使用 Python 3.11 或更新版本，保留断言。只在测试机本地运行固定任务。启动前核对用例、测试账户和程序来源，用已审核构建记录中的**程序 SHA-256** 填下方变量。每条命令的 `--authorize` 只授权这一次，执行权限来自本机调用者。工具不接收远程命令，也不代替系统授权。只给测试程序传合成数据。

每次指定新的 `--output` 文件。可在本机按 Ctrl+C，或创建同路径加 `.stop` 的文件请求中止，例如 `files.jsonl.stop`。在下次检查时停止操作并清理本轮资源。异常或强行终止后核对残留进程和临时目录。报告标记 `source=assisted`，与人工实测分开。程序不保存桌面图像、协助码和聊天正文。

**Windows 单机。** [设置和诊断](../tests/assisted_windows.py)在新建的非前台桌面运行。实际客户端修改提醒草稿、取消、重开核对，并将诊断 ZIP 与预览比对。临时配置的持久化由同基线 `win_settings_test.exe` 验证。独立桌面仍使用当前账户的文件权限，使用专用测试账户。此项不共享屏幕。

```powershell
python -B tests/assisted_windows.py --authorize windows-settings --client "$Client" --client-sha256 "$ClientHash" --fixture "$SettingsTest" --fixture-sha256 "$SettingsHash" --output settings.jsonl
python -B tests/assisted_windows.py --authorize windows-guards --client "$Client" --client-sha256 "$ClientHash" --fixture "$SettingsTest" --fixture-sha256 "$SettingsHash" --output guards.jsonl
python -B tests/verify_assisted.py settings.jsonl guards.jsonl
```

第一项上限 120 秒。第二项上限 60 秒，要求另一进程的同名窗口、禁用按钮和已退出的目标都被拒绝。

**Linux 双端。** [会话工具](../tests/assisted_linux.py)为 Host、Viewer 创建各自的私有 Xvfb、D-Bus 和临时用户目录。用回环信令建立真实连接，检查首帧、输入、收件、断开和回收。以下变量均指向可执行文件或其对应摘要。按方向交换两端程序及摘要，给每轮另取报告名。

```bash
pair=(--host "$A" --host-sha256 "$A_SHA" --viewer "$B" --viewer-sha256 "$B_SHA"
      --server "$SERVER" --server-sha256 "$SERVER_SHA")
python3 -B tests/assisted_linux.py --authorize files "${pair[@]}" --output files.jsonl
python3 -B tests/assisted_linux.py --authorize renew "${pair[@]}" --output renew.jsonl
python3 -B tests/assisted_linux.py --authorize expire "${pair[@]}" --output expire.jsonl
python3 -B tests/verify_assisted.py files.jsonl renew.jsonl expire.jsonl
```

- `files` 上限 3 分钟。Viewer 发送合成文件，Host 端的模拟拒收和选址操作均应无效。验证等待时输入暂停、撤回后恢复、未落盘及两条聊天回执。
- `renew` 上限 35 分钟。默认 30 分钟提醒与收件重叠，记录提示出现和按钮可用的间隔。续期后收件仍未决，撤回后才恢复输入。
- `expire` 上限 40 分钟。保留两项待确认状态，验证提醒后约 5 分钟自动断开。两项长测均复核分钟采样、进程回收及未落盘。

**文件协议。** [独立传输测试](../tests/assisted_upload.py)使用两份 Linux `upload_peer_test`，上限 120 秒。测试程序模拟消息管道和本地文件选择，先验拒收，再从发送端源文件和接收端落盘文件分别读取字节，核对大小和 SHA-256。正式 Host 的本机拒收、选址和保存仍需实机确认。

```sh
python3 -B tests/assisted_upload.py --authorize file-protocol \
  --sender "$TX" --sender-sha256 "$TX_SHA" --receiver "$RX" --receiver-sha256 "$RX_SHA" \
  --output protocol.jsonl
python3 -B tests/verify_assisted.py protocol.jsonl
```

[离线检查](../tests/verify_assisted.py)只读报告，核对来源、程序摘要格式、事件顺序、时间和清理结果。出现中止、混合记录或缺项时返回非零。另与原构建记录比对程序摘要，保留首次失败及后续复测。

### Windows 双端授权与复核

[双端工具](../tests/assisted_pair.py)每台只运行一个角色。[Windows 适配](../tests/assisted_pair_win.py)使用同一客户端的原生会话子进程。首轮限定同一份 159 程序、直接连接、一次使用、最长 300 秒。辅助程序没有远程命令通道。辅助授权、Host 本机同意共享和系统提权分别处理。

**离线开发。** 在本仓库根目录用 Python 3.11 或更高版本运行。第一条适用于 Linux 和 Windows，其余命令仅限 Windows。用合成事件、独立的非输入桌面、模拟任务和读管道的测试进程验证，不运行客户端、不注册任务、不访问虚拟机。故障样例不得作为现场验收记录。

```sh
python -B -W error -m unittest discover -s tests -p "test_assisted_pair*.py"
python -B -W error tests/test_windows_vm_client.py
python -B -W error tests/verify_assisted_pair_win_offline.py
python -B -W error tests/verify_assisted_pair_ready_win_offline.py
powershell.exe -NoProfile -NonInteractive -File tests/verify_assisted_pair_prepare_offline.ps1 -Python (Get-Command python.exe).Source
```

**准备环境。** 以下步骤仅供获准的专用环境使用。两台可还原的 Windows x64 测试机各使用一个已解锁的普通测试账户和本地控制台。虚拟机使用基本控制台。退出其他会话，禁用共享目录和设备重定向。两端先校时，误差超过 2 秒先纠正。只接同一个隔离的私有 IPv4 /24 网络，除回环外每端一个地址，不设默认网关。工具会检查本机 IPv4 表，管理员另行确认私网只有两端，且没有其他外网通路。

1. 单独准备仅绑定 Host 测试 IP 的[临时信令](signaling-public-plan.md)。限定一个房间，启用测试访客，使用全新状态目录，无 TURN。核对信令程序摘要，把同一份 RDS1 单地址客户端配置通过可信渠道交给两端。服务端私钥留在原处。工具检查配置摘要和地址，服务的启动、隔离及回收由环境准备人员负责。
2. 两端确认无已存建房授权或 `WRD_HOST_GRANT_FILE` 设置。用[设置](desktop.md#设置)关闭文本剪贴板、文件传输和自适应，保持声音共享关闭。仅展示持续变化的合成测试卡，确保两端窗口可见。正常共享仍允许控制，测试时不要操作远端画布。
3. 使用两份已审核且内容一致的测试脚本。两端各执行 `python -B tests/assisted_pair.py --identity`，获取本地设备与账户绑定摘要 `identity` 和脚本组摘要 `helpers`。在可信环境核对脚本组、候选 EXE 和配置，再按下列结构准备同一份 UTF-8 JSON 文件（无 BOM）。清单含内网信息，只在本轮测试环境保存。

```json
{
  "task": "windows-direct-159",
  "batch": "<随机的32位小写十六进制编号>",
  "start": "<带时区的ISO时间>",
  "end": "<同一时区的截止时间>",
  "client": "<已验收的wRemoteDesktop.exe的SHA-256>",
  "helpers": "<两端相同的脚本组摘要>",
  "profile": "<本轮signaling.conf的SHA-256>",
  "host": {"ip": "192.168.77.11", "identity": "<Host绑定摘要>"},
  "viewer": {"ip": "192.168.77.12", "identity": "<Viewer绑定摘要>"}
}
```

在 PowerShell 中可用 `[guid]::NewGuid().ToString("N")` 生成批次号，用 `[DateTimeOffset]::UtcNow.ToString("o")` 确定起点。摘要统一使用 64 位小写十六进制。审核人用 `(Get-FileHash -Algorithm SHA256 -LiteralPath $Plan).Hash.ToLowerInvariant()` 核对最终清单，把审核后的摘要独立交给两端。摘要用于比对已审核内容，授权来自本机操作员。清单没有数字签名，也不能授予系统权限。

**控制台手动入口。** 在各自控制台设置 `$Plan`、`$PlanHash`、`$Client`、`$Profile` 和新的报告文件路径 `$Report`。Host 的 `$Role` 为 `host`，Viewer 为 `viewer`。在有效时间内先分别运行下面的只读检查，核对角色与设备。检查不启动会话，也不消耗批次。

```powershell
$InputsForPair = @("--plan", $Plan, "--plan-sha256", $PlanHash, "--client", $Client, "--profile", $Profile)
python -B tests/assisted_pair.py --check $Role @InputsForPair
```

双方均通过且本轮获准后，分别运行下列命令。核对显示的批次、角色、地址、截止时间和摘要，再在本机输入大写角色名。确认后在本机当前账户的 `%LOCALAPPDATA%\wRD-Assisted-Used` 保留已用标记。失败和中止也不重用。标记只能防止本机误重跑，还原快照后须废弃原计划。

```powershell
python -B tests/assisted_pair.py --authorize $Role @InputsForPair --output $Report
```

操作员把 Host 控制台的一次性码键入 Viewer，核对请求后由 Host 本机用户按“允许共享”。不把码写入命令或报告。Host 观察请求框、连接、直连和停止栏，保持约 15 秒再使用原生停止按钮。Viewer 观察同意结果、首帧、可见窗口和连续两个采样间隔的新绘制。Host 不等待来自 Viewer 的控制指令。任一端提前断开时，对端通过已有会话退出，尚未连接的一端可在本机中止。

**中止与清理。** 随时使用原生停止或断开、本机 Ctrl+C、创建报告路径加 `.stop` 的文件。控制台输入期间也可按 Esc。工具发现中止、过期、错目标、锁屏或桌面改变时停止操作，关闭本轮管道，退出超时只回收自建子进程。中止及强制回收均不计通过。检查两端退出及临时目录清理，另行关闭本轮信令，核对无残留。未获准不得更改系统设置或恢复快照。

**成对复核。** 将两端报告和原已审核清单交给[离线检查器](../tests/verify_assisted_pair.py)。复核允许在窗口结束后执行。工具核对角色、批次、摘要、时间、协议、绘制、停止、撤销和清理。记录的等待时长含系统处理时间，人工操作用时另记。只有两边都完整且匹配才通过，结果只标为 `assisted`，不登记为实机结果。

```powershell
python -B tests/verify_assisted_pair.py --plan $Plan --plan-sha256 $PlanHash --host $HostReport --viewer $ViewerReport
```

#### Windows 双端单次准备

用于已获准的 Windows 159 同包直连。每份清单只启动一次，重测用新清单。专用环境的管理脚本、设备标识、信令和凭据留在本地。[宿主机准备函数](../tests/assisted_pair_prepare.ps1)与[本机确认入口](../tests/assisted_pair_ready.py)单独核对摘要，沿用已审核的工具盘、客户端和成对复核规则。

**有人值守的准备入口。**

1. 操作者就绪后从宿主机发起一次准备。先核对固定清单、脚本语法和工具盘，再申请一次 UAC。若客体关机，先核实指定虚拟机、检查点、磁盘、工具盘和隔离网卡，再正常开机，等待心跳、私网地址与两端普通账户登录。只在已核验的普通账户交互会话里临时启动工具，无登录触发器、保存的口令或重试。身份回执到达后移除临时任务，异常时再核对回收结果。
2. 两端通过上述环境、证书、`--check` 和临时客户端副本检查后，宿主机检查两份仍在写入的 `prepared` 报告。核对同一清单、截止时间、程序和不同角色后，向各自只读的 `inbox` 原子递送 `ready.json`。两端核对自动传码提示、批次、地址、角色、摘要和截止时间，分别选择“仅本轮授权 Host”或“仅本轮授权 Viewer”。默认取消。提示出现前保留本批次的本地防重标记，取消后不再显示第二次。
3. 两份 `bound` 都与清单匹配后，宿主机才递送含相同清单摘要的 `both-bound`。任一端取消、锁屏、过期或回执错误均结束本轮。Host 核验并显示本轮合成测试卡，工具不改变终端窗口。宿主机通过两端各一条本地命名管道和现有 PowerShell Direct 传码一次。管道限本机指定账户，核对进程、程序路径、角色和清单。Viewer 为本轮生成临时密钥对，Host 用其公钥加密，管理会话只转发公钥和密文。只有 Viewer 解密，随后释放密钥。码不显示、不写入命令、文件或报告，不增加网络监听。失败不重试，不退回手输。Host 人工核对合成画面和原生请求后决定是否共享，保留拒绝、停止和断开。

**两台隔离虚拟机的自动入口。** 使用本地测试环境专属的调度器和驱动。选定两台虚拟机后，核对虚拟机标识、检查点、私有交换机、普通账户与客户端摘要。两端通过准备检查后由驱动绑定角色、自动传码。只有 Viewer 报告正在等待同意，且请求和本批次匹配时，驱动才在已核验的 Host 测试进程上操作一次原生请求框。停止栏、撤销、旧码失效、绘制和成对复核仍按同一标准检查。此入口不随产品分发，正式客户端和其他环境的确认流程保持不变。

宿主机首次启动需确认一次 Windows UAC。保留当前管理员窗口，连续任务复用同一进程，每次核对原始脚本和工具盘摘要。仅运行固定的双机回归，无脚本或命令参数入口。两端准备、执行、失败诊断和回收均由工具完成。每次销毁本轮凭据、管理会话、临时任务、信令、测试文件和规则。只有本机窗口仍在运行且测试程序集未变化时可以复用。关闭时回收宿主机的临时脚本副本。

**核算方法。** 复核两端报告、信令、临时入口、规则和文件回收。用[用时复核器](../tests/assisted_pair_effort.py)读取宿主机单调时钟记录。成功时按下列命令复核。中止时只给 `--marks`，若已发出就绪回执则另给清单和摘要。中止会输出阶段与耗时并返回非零。

```powershell
python -B tests/assisted_pair_effort.py --marks $Marks --plan $Plan --plan-sha256 $PlanHash --host $HostReport --viewer $ViewerReport
```

虚拟机自动入口要求按清单顺序提供 `vm_roles`、`both_bound`、`auto_transfer` 和 `vm_request`，并由两端完整报告佐证。首次启动计一次 UAC，复用时单列 `session_reused`，两端角色、传码与原生共享均记入自动操作。

有人值守的自动传码流程计一次 UAC、两端各一次授权和一次允许共享，共 4 项。原手动传码流程另计一次传码。保留原报告的 `code_shown` 和 `code_entered` 事件名以兼容历史复核，自动模式下分别表示 Host 已交付和 Viewer 已使用。仅当宿主机另有与清单匹配且顺序正确的 `auto_transfer` 回执时，才按自动传码核算。可另加 `--notes` 指向本轮 JSON 观察记录。字段为 `plan`（清单摘要）、`extra_prompts`（额外提示次数）、`reopens`（另行打开入口次数）、`manual_folds`（手动收窗次数）、`review_ms`（核对用时）和 `observation_ms`（观察用时）。三项额外操作次数须为已确认的非负整数，未单独计时的核对和观察时长填 `null`。缺少观察记录时不判定操作数是否达标。并行等待与观察时间不重复相加，不从一次记录推算节省时间。不得采集按键、屏幕内容或一次性码。

#### Windows 虚拟机专项复核

**复用管理员窗口。** 在获准的两台隔离虚拟机上，管理员进程固定测试机、脚本、允许的任务和网络范围。每场重新预检和清理。只更换客户端包时，普通进程用 [windows_vm_client.py](../tests/windows_vm_client.py) 按构建记录复核版本、基线、ZIP 和 EXE 的 SHA-256，将 EXE 作为数据放入独占的临时文件。管理员入口按任务选择固定目标，只接收程序摘要，不接受调用者指定的命令或路径。宿主机和两端客体分别校验，客户端只由客体普通测试账户启动。摘要不符、目标已占用或上轮清理未完成时停止本轮。保留空闲入口即可继续下一场，更新管理脚本或变更测试范围时重新确认 UAC。测试凭据、包路径和临时文件均不进入报告。

双端预检、启动、自动传码和回收继续由隔离环境的固定工具执行。两端各用独立的普通测试账户。专属驱动、设备信息和原始报告留在测试环境。仓库中的[用例定义](../tests/windows_vm_cases.py)和[离线复核](../tests/verify_windows_vm_cases.py)不操作桌面，不读取凭据。

| 组别 | 任务编号和固定顺序 | 验收重点 |
| --- | --- | --- |
| P1 | U 为 159，V 为 138 | 在同一 Viewer 首页依次取消等待、连入后主动断开、换码重连后由 Host 停止。核对主窗口、子进程、旧码、连续绘制、右键与拖放、滚轮、组合键和失焦释放。分别检查活动、断开和下一会话的诊断快照。 |
| P2 | A、B 为 159，C、D 为 138。每条线依次由新版作 Host 和 Viewer | 每组依次做缺失的单向模式、关闭和双向。确认发送端本地复制，核对接收端文本变化或原值保持。双向组另验 A → B → A、仅提示未读、收件与撤回。按钮状态与实际收件分开判定。 |
| P3 | E、G 为 159，I、K 为 138。每条线依次做续期和到期 | 按真实时间等 30 分钟并观测按钮启用，159 先续期，138 先撤回。逐段验证输入，在宽限期结束前核对待收状态。到期须自然退出。资源样本依次记录共享秒数、工作集 KiB 和句柄数。 |

P1 记录子进程退出后，等同一 Viewer 首页明确显示“已断开连接”且主按钮恢复为“连接对方”，再打开诊断。诊断窗口打开时固定快照，过早打开后再等待保存仍会读到上一状态。

Windows 输入修复版用 U、V、E、I 四组，复核时加 `--input-regression` 要求以下记录齐全。旧批次只有一次纵向滚轮和收起两个窗口后的复测，仍按原记录复核，不能计入以下新增覆盖。

- P1 主动断开场只在合成控件内测量。Viewer 在画面中心依次向纵轴、横轴各发送 +120、−120、+60、−60。Host 的 `wheelSamples` 必须按轴、符号、数值和顺序逐项匹配。零增量、画布外与文件待收时的额外滚轮消息不得增加样本。
- 同场用 `fileProbes` 对照单独的收件暂停。先在待收时测一次 F8，撤回后约 2 秒、10 秒各测一次，再只收起 Viewer 聊天窗口、最后收起 Host 聊天窗口，各测一次。Viewer 每次都要确认画布焦点，Host 应依次收到 0、1、1、1、1 次。
- P3 续期场保留两项都处理完后的首次探测。随后在两端聊天窗口仍显示及仅收起 Viewer 聊天窗口时各测一次，`panelProbes` 记录两次焦点确认与收键计数。最后两端都收起后再复测。每次均应只收到一次，迟到或重复送达不能补足前一次的缺失。`noForeground` 仅表示当时未取到前台窗口，不能据此判定输入已恢复。

短测每场最多 300 秒。续期和到期单独计时，分别最多 34、39 分钟。续期和到期各阶段都要确认 Viewer 画布有焦点，Host 聊天窗口未抢焦点。续期后解除另一个暂停条件，核对一次正常输入，再收起聊天窗口、清点迟到的输入，双端同步后复测。资源样本从首分钟开始，间隔不超过 315 秒，续期和到期分别覆盖到至少第 1795、2090 秒。

每组用宿主机记录核对两端程序来源、阶段顺序、报告摘要、进程退出和临时资源清理，再按原任务号和成对报告复核。如果管理连接中断且缺少清理回执，先暂停新任务。恢复连接后按原批次和程序摘要核对临时规则、测试路径及设置，双端确认回收后再开新场。原场保留中止记录。

```sh
python3 -B tests/test_windows_vm_cases.py
python3 -B tests/verify_windows_vm_cases.py --task U --host "$HOST_REPORT" --viewer "$VIEWER_REPORT"
```

命令退出 0 表示该组的双端指标齐全，1 表示有未通过的观察，2 表示报告不完整或格式无效。结果标记为 `assisted`。本机确认、实际落盘、跨网及跨平台仍按实机会话单列。禁止以缩短计时的模拟记录替代双端结果。

### 已授权的 Windows 双机功能验收

在专用隔离测试机上实际运行待验程序时，可把经过授权并复核的结果计入对应功能。保留 `assisted` 来源，按程序摘要、基线、方向、实际操作、观察值及清理结果分别核对。仅计入完整通过的分项。失败和中断记录保留待审。单机模拟、未执行的方向、硬件差异、跨网、系统授权或人工主观体验均不能据此通过。

对已经审核的双机控制器记录，使用 [导入器](../tests/windows_vm_acceptance.py) 的 `--inputs` 指定本批候选目录，`--ledger` 指定本批验收目录，`--reports` 指定私有记录目录，`--runs` 只列出获准计入的完整任务编号。独立核对导出文件 `assisted.json` 的摘要和授权范围后，在计划与外部校验表中冻结该摘要，再运行 [分项预审](../tests/field_results.py) 和 [交付预审](../tests/release_review.py)。不得修改原始报告的来源。

### Windows 虚拟机与 macOS 双向回归

[编排器](../tests/vm_mac_regression.py)提供 `plan()` 和 `run_case()`。测试环境绑定获准的专用 Windows 客体和已解锁的 Mac 控制台，核对候选包及程序摘要。两台设备各自只运行受限的测试驱动，使用普通账户和合成测试卡。驱动、连接信息、临时证书与系统管理脚本留在测试环境。固定任务允许同批次换向、换基线和定向复测，无需给客户端增加跳过确认的参数。在真实用户桌面上仍由本机用户决定是否共享。

- 使用独立信令、两端回环入口和只在内存中交接的协助码。保留原生拒绝、同意、继续共享和停止操作。确认前收到首帧、收到不属于本轮的输入或无法确认桌面状态时中止对应检查。
- 每条线的每个方向先拒绝，再换码连接。由 Host 测试卡记录实际按键、点击和滚轮，由 Viewer 记录首帧尺寸和连续绘制。键盘焦点或鼠标命中位置不确定时，先停止探测并重新定位测试卡。
- 需要实测计时的专项可在短测通过后用独立会话验证续期或自然到期。保持原包的计时器。约 30 分钟时检查同一按键在提醒前、提醒中及续期后的按下和抬起。自然到期场不点续期或停止，确认约 5 分钟后自动断开。每次结束复查旧码失效和两端清理回执。
- 同一桌面串行执行。中止时清理本批客户端、测试卡、证书、服务、临时网络和新增授权，按开始前记录恢复桌面。按每次连接保留 `source=assisted` 的脱敏观察值。界面文案、提醒按钮启用时刻、文件重叠、硬件和跨网选路需有各自证据。

离线执行 `python3 -B tests/test_vm_mac_regression.py` 检查编排与失败路径。对实际批次的 JSONL，用[复核器](../tests/verify_vm_mac_regression.py)核对两条线的归档清单、程序摘要和逐场证据。

```bash
python3 -B tests/verify_vm_mac_regression.py --inputs "$CANDIDATE_ROOT" --events "$BATCH/events.jsonl"
```

`--inputs` 指向包含两份 `<基线>.archives.json` 及 `candidate/` 的验收目录。退出 0 代表 16 项记录齐全且计时与回执一致。另行复核授权范围、临时资源清理及记录来源，按实测项目计入验收。离线模拟不计入实测。

#### 双向文件、中文文本与收件重叠

[专项计划](../tests/vm_mac_exchange.py)每条线各有三场短测和四场真实计时测试。先核对客体原设置。专用客体初始禁用剪贴板和文件，这时双方都不能发文件，文本聊天仍可用。正向测试仅在指定普通账户的单场会话期间启用双向文本和文件。不得覆盖其他配置。每场结束按原字节恢复，批次结束从客体独立读回核对。

- Windows 共享时，在同一连接中分别由 Mac 和 Windows 发起传输。先验证多行中文剪贴板及聊天内容和送达回执，再核对每次收件确认、原生选址保存、双方回执及断开前后的 SHA-256。另开连接双向拒收。使用每次连接和方向独有的测试文件，检查临时目录中是否出现意外文件。
- Mac 共享时，验证双向剪贴板、Windows 发出的中文消息及其回执。Windows 发文件，确认 Mac 出现收件选项，再从 Windows 撤回。Mac Host 的聊天发送、文件发送和收件决定要求本机操作，参见[输入来源检查](../shared/mac/local_action.h)。VNC 事件不符合本机条件时，保留实体协测。
- 每个方向分别验证续期和自然到期。用测试卡对比文件请求前、请求待处理、与提醒重叠时的同一按键。159 先续期，138 先撤回。两项都解除后输入才应恢复。到期场在宽限期末再次检查未决文件和输入暂停，等客户端自行断开。两种场景都不应留下收件文件。
- 离线运行 `python3 -B -m unittest discover -s tests -p 'test_vm_mac*.py'`。用 `python3 -B tests/verify_vm_mac_exchange.py --inputs "$CANDIDATE_ROOT" --events "$BATCH/events.jsonl"` 核对 14 场记录、同目录的 `admin.log` 和原始归档。一次连接的证据单独判定，失败后换码重测。另行核对 Mac 端的临时权限、应用和服务清理。

#### 双向验收收尾

[编排与统计](../tests/vm_mac_closeout.py)沿用受限双端驱动，每条基线各七组短测、三场真实计时。首页测试用连续三个不同协助码，依次核对拒绝、允许后停止、再接通。先核对旧码失效再换码，按角色记录启动器是否复用。只有同一进程的首页回执能证明该角色原窗口重连。诊断预览检查只返回脱敏检查结果和直连标志，无法打开时另记缺项。短测还要按独立连接核对输入、双向文本和传输。

- 长测覆盖 Windows 共享时收件叠加自然到期，以及 Mac 共享时叠加续期和自然到期。记录实际按钮可用时间、按键、待收文件和资源首末值及峰值。资源趋势供人工判断。两端 ICE、实际播放与可用音频端点分别记录。
- 使用 `python3 -B tests/verify_vm_mac_closeout.py --inputs "$CANDIDATE_ROOT" --batch "$BATCH"` 核对本批原包与回执。另核查 Mac 临时授权、应用、注册项及锁屏状态。重新连接前须有双方重置回执。
- 分包预审可向 `tests/release_review.py` 追加一次或多次 `--focus "$BATCH" "$MANIFEST_SHA256"`。参数为输入恢复批次目录及其上级目录内已审核的 `EVIDENCE.sha256` 摘要。核对清单中的事件、管理进程和 Mac 清理日志，再逐场校验双端程序、顺序、按键计数及文件。授权功能观察单列，保留未满足条件的完整会话和计时分项。
- 向 `tests/field_results.py` 和 `tests/release_review.py` 分别传入 `--closeout "$BATCH" "$MANIFEST_SHA256"` 可复核本轮记录。使用独立审核后固定的批次清单摘要。清单须覆盖批次中的 `events.jsonl`、`admin.log`、另测的菜单记录及上级目录的 `clean.log`、`final.locked`。整批齐备且自然到期场次没有中止时，仅归入两线 12、14 的 `expire-mac-x64`。保留原有失败和阻断，其他观察单列，缺少实体设备的项目仍待核验。

## Host 共享状态栏

在两个基线上检查中文和英文。正常宽度下，状态栏默认单行显示共享状态、对方可控制的提示、“详情”和“停止共享”。展开后显示鼠标和键盘控制说明，再次收起应恢复原尺寸。窄屏可换行。验证期间不关闭本机共享确认或文件接收确认。

- 在隔离 Windows 桌面运行 `win_settings_test.exe`，用正式对话框资源检查 96、144、192 DPI 字体，分别模拟 1200 和 280 逻辑像素的工作区。核对控件没有重叠、文字不越界。
- 在 Mac 运行 `mac_sharing_language_test`，检查正常和 280 点宽度，展开前后停止按钮位置、文字边界及语言刷新。Linux 在独立 Xvfb 以 `GDK_SCALE=1` 和 `2` 运行 `gtk_sharing_language_test`，检查状态栏尺寸、说明内容和图标缩放。
- 会话中另验持续可见、移位或拖动、不同缩放屏幕间切换和停止后的实际断开。核对收起及展开时均可直接停止。记录实际屏幕、缩放、状态栏尺寸和按钮可达性。

## 设置缩放与键盘导航

在两个基线上分别打开中英文设置。把「继续共享提醒」改为另一档，访问四页后回到常规页。确认草稿仍在。选中「不限时共享」时，说明应提示仍需逐次确认连接、可随时停止。未连接时「本次会话」不能保存。检查 Tab 和 Shift+Tab 顺序，跳过只读项。Esc 后重开应看到旧值，选中「保存」后按回车应写入新值。

- Windows 在隔离桌面运行 `win_settings_test.exe`。进程使用临时用户目录，在同一窗口依次发送 96、120、144、192、288、120、96 DPI 的 `WM_DPICHANGED`，核对工作区边界、控件重叠、当前文字尺寸和焦点。工作区过小时记录实际采用的 DPI。随后运行上面的 `verify_support_windows.py`，从首页打开设置，向焦点控件发送左右方向键、Tab 和 Esc，再重开截图。用 `verify_windows_unified.py` 复测切换角色、默认拒绝和返回首页。
- Linux 只在专用 Xvfb 中使用 `--keyboard`。以下命令用 XTEST 操作页签、选择提醒时长和保存，用 AT-SPI 检查控件边界和焦点，并继续验证连接中的语言切换。第二组只放大字体，第三组放大整个 GTK 界面。

```sh
for scales in "1 1" "1 1.25" "2 1"; do
  xvfb-run -a -s '-screen 0 2560x1800x24 -nolisten tcp -noreset' \
    dbus-run-session -- env GDK_SCALE="${scales% *}" GDK_DPI_SCALE="${scales#* }" \
    /usr/bin/python3 -B tests/verify_ui_language.py --bin /path/to/linux-x64 --keyboard || exit 1
done
```

- macOS 执行 `mac_sharing_language_test`。分别验证两个角色的应用菜单、⌘,、回车和 Esc，在换页后检查 AppKit 的正反向焦点顺序、控件边界和提醒时长的保存结果。测试不修改系统的键盘导航选项。

实机复验时记录两个屏幕的分辨率、缩放和主屏位置。保持下拉框聚焦，在两块屏幕间往返拖动设置窗口，检查标题、提示、下拉列表、底部按钮和草稿。用实体键盘重复上述流程。另在已获双方同意的真实会话内检查画面四角、拖动、失焦时按键释放和本机停止。Windows 消息模拟、Xvfb 不同进程的缩放对照和 AppKit 焦点顺序均不覆盖真实跨屏移动。

## Linux 双角色入口

单独构建 `wRDSignaling`，用 `--signaling-bin` 指向包含该测试服务的目录，省略时从 `--bin` 查找。使用能导入 PyGObject 和 AT-SPI 的 Python，并安装 `xvfb-run`、`xauth` 与 `dbus-run-session`。

```sh
/usr/bin/python3 tests/verify_linux_unified.py --bin /path/to/linux-x64 --signaling-bin /path/to/server
/usr/bin/python3 tests/verify_linux_unified.py --bin /path/to/138/linux-x64 --peer-bin /path/to/159/linux-x64 --signaling-bin /path/to/server
/usr/bin/python3 tests/verify_linux_unified.py --bin /path/to/2.3.8 --peer-bin /path/to/current --legacy-side first --signaling-bin /path/to/server
```

默认核对两个目录的客户端版本都与当前仓库一致。混测时用 `--legacy-side first` 指定 `--bin` 为 2.3.8，交换目录后改用 `--legacy-side second` 指定 `--peer-bin` 为 2.3.8。两端进入会话后会交换角色。仅两端均为当前版本时可加 `--preferences`。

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

- `verify_linux_soak.py` 复用同一对首页窗口，逐轮交换角色。检查本机确认、首帧、默认静音、旧码失效、子进程退出及试验参数。记录从点击生成协助码至确认首帧和共享状态的耗时。密集循环仅提高本次回环信令进程的建房和失败查询额度。
- `verify_linux_calls.py` 直接启动会话进程，每轮每个方向各建一次连接，`--one-way` 限第一个目录做 Host。普通短测用 `--messages 0` 检查首帧和两端的对端诊断。发送消息时逐条交替输入中文和 ASCII，检查 Viewer 已送达计数、Host 正文和顺序。
- `session_report.py` 按输入顺序输出 JSON 汇总。对失败、截断、缺轮或顺序错误的运行返回非零状态。分开保存每次尝试的结果，失败后不可覆盖原记录。各方向、版本和网络条件分开统计，至少 20 个样本才显示 P95。
- Linux 双向串行协议测试统一用 `run_gtests.py --suite peers`。仅在需要并发压力测试时运行 `python3 tests/verify_cross_platform_upload.py --local-peer "$A_TEST/upload_peer_test" --linux-peer "$B_TEST/upload_peer_test" --concurrent-rounds 100`。聊天和文件使用独立模拟管道，检查接收内容、取消、拒绝、重名保护、断开及临时文件清理。真实会话中的文件确认与落盘需另测。

### Linux 声音授权与设置存储

使用两条线的 Linux Release 测试程序目录 `A_TEST` 和 `B_TEST`。在对应 Chromium 根目录构建 `audio_consent_test`、`preferences_test` 和 `preferences_editor_peer`，回到仓库运行以下命令。`A`、`B` 为 2.3.9 客户端目录，`SERVER` 为同版本信令目录。

```sh
for dir in "$A_TEST" "$B_TEST"
do
  "$dir/audio_consent_test" && "$dir/preferences_test" || exit 1
done
logs=$(mktemp -d "${TMPDIR:-/tmp}/wrd-audio.XXXXXX")
for mode in default off on
do
  /usr/bin/python3 -B tests/verify_linux_calls.py --bin "$A" --peer-bin "$B" \
    --signaling-bin "$SERVER" --playback "$mode" --rounds 2 --messages 0 > "$logs/$mode.jsonl" || exit 1
done
python3 -B tests/session_report.py "$logs"/*.jsonl
python3 -B tests/verify_preferences_storage.py --bin "$A_TEST" --peer-bin "$B_TEST" --rounds 25
```

- `audio_consent_test` 将模拟设备接到 Host 的采集开关，检查协商与启动顺序、本机启停、重复开启、设备失败、断开清理和排队命令失效。实际客户端使用两个私有 Xvfb，Viewer 不写偏好或允许播放时 Host 只应报告 `AUDIO_READY`，关闭播放时只应报告 `AUDIO_UNAVAILABLE`。任何意外的 `AUDIO_ON` 都算失败。实机声音采集、权限和听感另测。
- 存储脚本使用普通用户及独立 XDG 目录。需要 Linux 支持 `prlimit` 和 `strace` 故障注入。仅对本轮编辑器子进程限制文件大小或拒绝第一次 `rename`。另测只读目录、共享锁、损坏、未知版本和超长文件。核对保存失败后的原文件、临时文件清理、草稿、提示和故障解除后的重试。无法解析时重新打开应禁止剪贴板和文件传输。
- 两个编辑器先读取同一份设置，再交错或并发保存。锁忙时测试脚本要求同一个编辑器重试。不同字段应合并，相同修改可重复保存，同字段不同值应提示冲突并保留先写入的值。每个方向分别执行 `--rounds` 轮合并和冲突。

### Linux 剪贴板与文件权限互通

在独立的 Xvfb 中用合成文本和临时文件测试。脚本自行启动两个显示器及回环信令。把 `--bin` 指向 Host，`--peer-bin` 指向 Viewer。两端均为 2.3.9 时直接运行 `verify_linux_privacy.py`，覆盖 16 种剪贴板组合和 4 种文件开关组合，交换两端后再跑一次。

与 2.3.8 正式包互通时，把 `NEW` 和 `OLD` 分别指向新版与旧版客户端目录，`SERVER` 指向当前信令目录。对 138 和 Stable 的每种配对执行下面两条命令。脚本检查实际版本，旧端使用空白配置目录，新端每组使用独立配置。可以加 `--only clipboard` 或 `--only files` 单独复测。

```sh
/usr/bin/python3 -B tests/verify_linux_privacy.py --bin "$NEW" --peer-bin "$OLD" --legacy-side viewer --signaling-bin "$SERVER"
/usr/bin/python3 -B tests/verify_linux_privacy.py --bin "$OLD" --peer-bin "$NEW" --legacy-side host --signaling-bin "$SERVER"
```

- 剪贴板分别检查两端读取次数和双向交付。关闭或仅接收的一端不应读取本机文本。允许发送时应实际请求文本。接收方禁止写入时应保留原有内容。
- 文件传输关闭时，两端发送按钮应禁用，尝试激活 Viewer 按钮不能打开选框，Host 不应报告文件通道就绪。开启时，Viewer 选择临时文件，Host 核对名称、大小和待确认状态，由 Viewer 撤回。核对双方恢复可发送、Host 没有保存同名文件。两种设置均验证画布 F8 和两条聊天回执。
- 自动测试保留 Host 本机确认。协议层的拒收、逐字节校验及异常清理用 `run_gtests.py --suite peers`。在[实机会话](#实机会话)中另验两个方向的本机选址、拒收、确认和落盘 SHA-256。

### Linux 继续共享和到期退出

沿用上面的 `A`、`B` 和 `SERVER`，每次使用新建的日志目录。脚本自行启动私有 Xvfb 和回环信令。仅在验证虚拟显示器、本轮 Host 进程、可执行文件、角色及窗口归属后操作本机确认。不要在真实桌面运行自动确认。产品计时保持原样，键鼠活动不会推迟提示。

先运行 `preferences_test` 核对默认值、旧语言迁移、并发保存、损坏文件和显式视频参数。Linux 的 `continue_timer_test` 使用模拟时钟验证 15、30、60 分钟的重复确认、输入暂停和到期，以及断开后的回调。选「不限时共享」后用模拟时钟推进 7 天，再手动暂停 24 小时，检查没有续期提示或超时断开，恢复键鼠仍需本机操作。下一次确认改回 30 分钟，检查到时提示和 5 分钟未确认断开。用 `xvfb-run -a dbus-run-session -- /usr/bin/python3 -B tests/verify_ui_language.py --bin "$A"` 验证改语言时保留输入与进行中的连接。两个客户端均为 2.3.9 时，给 `verify_linux_unified.py` 加 `--preferences` 复测跨基线偏好、共享期间写锁、临时选择和换码恢复。

给 `verify_linux_calls.py` 加 `--prefer-codec h264 --receive-mbps 2`、`--prefer-codec av1 --receive-mbps 5` 或 `--prefer-codec vp9` 可核对直连首帧和发送端实际设置的上限。

仅在需要原包真实计时时选择到期或单次确认。以下每条命令只跑 A Host → B Viewer，交换 A、B 后用新目录复测。首帧后约 30 分钟出现提示，`--expire` 不操作提示并检查约 5 分钟后的自然退出。确认测试显式指定 `--renewals` 及预期次数，等待按钮可用后点击，按上次确认重新计时。

```sh
logs=$(mktemp -d "${TMPDIR:-/tmp}/wrd-sessions.XXXXXX")
python3 -B tests/verify_linux_calls.py --bin "$A" --peer-bin "$B" --signaling-bin "$SERVER" --one-way --expire > "$logs/expire-direct.jsonl"
python3 -B tests/verify_linux_soak.py --bin "$A" --peer-bin "$B" --signaling-bin "$SERVER" --rounds 1 --expire > "$logs/expire-home.jsonl"
python3 -B tests/verify_linux_calls.py --bin "$A" --peer-bin "$B" --signaling-bin "$SERVER" --one-way --hold 2160 --renewals 1 --messages 2 > "$logs/renew-direct.jsonl"
python3 -B tests/verify_linux_soak.py --bin "$A" --peer-bin "$B" --signaling-bin "$SERVER" --rounds 1 --hold 2160 --renewals 1 > "$logs/renew-home.jsonl"
python3 -B tests/session_report.py "$logs"/*.jsonl
```

- 直启时两个独立的 Xvfb 分别承载 Host 和 Viewer。先确认 F8 可达，提示期间两次按键都不应到达，确认继续后须重新送达。到期时先观察 Host 自然退出，再由辅助进程等待并回收 Viewer。进程仍在运行、已经退出待回收和已回收分开记录。续期长测在结束前核对至少一条中文和一条 ASCII 消息的回执。
- 首页测试共用一个 Xvfb，检查双方子进程回收、回到首页、旧码拒绝、重新取码及停止后新码失效。远端键鼠的暂停与恢复以双显示器直启测试为准。
- `--hold` 保持静止共享，`--motion` 使用合成文字循环滚动 20 秒、静止 10 秒。两者与 `--expire` 互斥。短测可先用 `--motion 30 --messages 2`。默认每 30 分钟确认。用 `--reminder-minutes 15` 或 `--reminder-minutes 60` 在隔离目录指定其他间隔。达到所选间隔需明确指定确认次数或到期测试。汇总读取 `prompt_seconds`，旧记录按 1800 秒处理。

前述用例通过后，远程协助长测只跑两组。A 和 B 轮流做 Host，每个方向动静交替 2 小时。默认每 30 分钟提醒，每组应有 3 次确认、240 个运动段、121 次分钟采样和 2 条消息回执。串行运行，分方向保存原始记录。

```sh
logs=$(mktemp -d "${TMPDIR:-/tmp}/wrd-endurance.XXXXXX")
python3 -B tests/verify_linux_calls.py --bin "$A" --peer-bin "$B" --signaling-bin "$SERVER" --one-way --motion 7200 --renewals 3 --messages 2 > "$logs/motion-a-to-b.jsonl"
python3 -B tests/verify_linux_calls.py --bin "$B" --peer-bin "$A" --signaling-bin "$SERVER" --one-way --motion 7200 --renewals 3 --messages 2 > "$logs/motion-b-to-a.jsonl"
python3 -B tests/session_report.py "$logs"/*.jsonl
```

直启和首页各 8 小时的静止共享留到无人值守功能验收时再安排。届时需按实际设备授权和撤销流程制定用例。现有的短时静止、单次续期和自然到期用例继续保留。

每分钟从各会话进程的 `/proc/<pid>/status` 同步读取 VmRSS、RssAnon、VmSwap 和线程数，另统计文件描述符。首页启动时按 Host、Viewer 顺序另列两个首页进程。至少采样 15 次后，`resource_deltas` 按轮、方向和进程列出末 5 次相对第 6 至 10 次采样的中位数变化。

匿名常驻内存与交换量分别看 `anon_kib` 和 `swap_kib`。`anon_swap_kib` 先逐次合计同一进程的 RssAnon 和 VmSwap，再比较两个窗口的中位数。分别计算的增量不能直接相加。独立采集的 `smaps_rollup` 单列。另列整轮采样峰值 `swap_peak_kib`，以识别中途换出、结束前又换入的情况。单位均为 KiB。若任一次缺少 VmSwap（包括旧日志），该进程的交换量变化、峰值及合计变化均为 `null`，表示未知。仅凭常驻内存下降无法判定节省了内存。

动静交替还逐段检查编码和绘制。汇总检查每轮的场景、时间、事件次序、次数及回收。例如删掉一次 `continued`、缺少 `expired`、提前结束或缺少末尾回执都会得到 `complete=false`。缺少场景声明的历史长测需另查原始证据。保留各次尝试的日志，勿记录协助码、消息正文或真实桌面内容。

比较内存时固定入口、方向和负载，并保留二进制哈希。遇到换页时另行记录 `/proc/<pid>/smaps_rollup` 的 `Anonymous` 与 `Swap`，分开报告两种来源。排查持续增长时用独立开发构建检查存活分配及调用栈。wRD 不启用 Chromium 的 RTC 事件日志下载，回归时仍需确认两端 ICE 记录和视频采样可用。

### 文件接收确认与继续共享提醒重叠

两项决定独立。只要其中一项仍待确认，远端 F8 就不应送达。继续共享不授权接收文件，拒收、撤回或保存文件也不代替本机续期。

Linux 的 `continue_timer_test` 在模拟时钟下对 15、30、60 分钟分别检查先拒收、续期后取消选址、选址期间到期，以及先保存或先续期。使用临时目录和模拟选址回调，检查本机确认前没有发送额度、到期后迟到的回调无效、成功接收时内容一致。另运行 `python3 -B tests/test_session_report.py` 检查缺失事件、错误顺序和不完整日志。

以下直启测试在私有 Xvfb 使用正常计时。沿用上面的 `A`、`B` 和 `SERVER`，交换 A、B 后用新目录再跑一遍。

```sh
logs=$(mktemp -d "${TMPDIR:-/tmp}/wrd-overlap.XXXXXX")
for mode in withdraw-first continue-first offer-during
do
  /usr/bin/python3 -B tests/verify_linux_calls.py --bin "$A" --peer-bin "$B" --signaling-bin "$SERVER" \
    --one-way --reminder-minutes 15 --hold 995 --renewals 1 --messages 2 --file-overlap "$mode" > "$logs/$mode.jsonl"
done
/usr/bin/python3 -B tests/verify_linux_calls.py --bin "$A" --peer-bin "$B" --signaling-bin "$SERVER" \
  --one-way --reminder-minutes 15 --expire --file-overlap expire > "$logs/expire.jsonl"
python3 -B tests/session_report.py "$logs"/*.jsonl
```

- `withdraw-first` 与 `continue-first` 在提醒前由 Viewer 发文件，分别先撤回、先续期。`offer-during` 在提醒出现后发文件，先续期再撤回。检查文件名、大小和待确认状态，验证单项待确认和两项重叠时均暂停输入，全部处理后恢复输入并收到两条聊天回执。
- `expire` 保持两项待确认，临近 5 分钟宽限期结束时复查两项状态和输入暂停，等待自然退出。
- 四种场景都检查进程回收，确认隔离的主目录中只有 Viewer 的同名源文件。脚本不会操作 Host 的保存按钮。真实桌面的本机选址、保存和文件哈希仍按[实机会话](#实机会话)协测。

### 隔离中继对照与恢复分析

仅在测试机运行。指定已安装的 coturn 可执行文件 `TURN`、该机可绑定的内网 IPv4 地址 `IP` 和与 Host 对应的 `adaptive_video_test` 路径 `CONTROLLER`。脚本每次创建带随机临时密钥的专用中继，只允许测试机同地址的对端，信令仅监听回环。使用全新的输出目录。

```sh
python3 -B tests/verify_relay_video.py --bin "$A" --peer-bin "$B" --signaling-bin "$SERVER" \
  --turnserver "$TURN" --relay-ip "$IP" --controller "$CONTROLLER" \
  --modes default off observe on on-feedback --limit-kbps 3200 --output modes > modes.jsonl
python3 -B tests/verify_relay_video.py --bin "$A" --peer-bin "$A" --signaling-bin "$SERVER" \
  --turnserver "$TURN" --relay-ip "$IP" --controller "$CONTROLLER" \
  --abba --duration 20 --rounds 2 --output comparison > comparison.jsonl
python3 -B tests/verify_relay_video.py --bin "$A" --peer-bin "$B" --signaling-bin "$SERVER" \
  --turnserver "$TURN" --relay-ip "$IP" --interrupt --rounds 25 > interrupted.jsonl
python3 -B tests/session_report.py modes.jsonl comparison.jsonl interrupted.jsonl
```

`--abba` 按默认、开启、开启、默认的顺序建立独立会话。检查两端的 ICE 路径、Sender 写入和实际预算。默认 coturn 每会话预算为 7200 kbit/s，信令上限为 12000 kbit/s，分别通过 `--relay-kbps` 和 `--limit-kbps` 指定。运动期统计 Viewer 报告的绘制帧率，略过每次恢复运动的前两秒。该指标不能替代带帧号的画面间隔、SSIM 或真实 4K 设备测试。`--interrupt` 在首帧和双方通道就绪后停止专用中继，核对两端退出，下一轮重新取码。

`on-feedback` 只在 `on` 上加 `--wrd-video-feedback`，不启用设备调档和画质菜单。原始采样的 `adaptive_mode` 仍为 `on`。汇总的 `video_counts` 按模式列出不同反馈序号数、采集运动样本数、降档与提速决策次数。观察模式只计算建议。Linux 双端不协商 Mac Host 和 Windows Viewer 之间的设备反馈，收到零条反馈时不能据此判断快速恢复的效果。用 `host_video_test` 单独注入丢包和持续运动，对比关闭、未协商、隐藏、过期和有效反馈。

#### 固定上限下的 AV1 补帧对照

Host 原有每秒一次的本机 `VIDEO_SAMPLE` 在默认和显式 `off` 下也记录三个累计数。合并排队帧后送入编码包装器的输入为 `encoder_inputs`，其中有更新区域的输入为 `encoder_changes`，定时重编码上一张画面的次数为 `extrapolated_frames`。这些计数不传给对端。用[回放工具](../tests/replay_video.py)读取样本，再用 [encoder_activity](../tests/video_recovery.py) 按单流、同一路径和编码器代次计算相邻差值，旧包缺字段、计数回退或换代的区间留空。138 没有 159 的定时器，可作零补帧对照。实际出包、显示新画面与这三个计数需分别测量。

仅用于 Linux x64 的 Chromium 159。先按正常方式构建非组件 Release 客户端，在同一 Chromium src 下指定 GN 输出 `OUT` 和全新独立目录 `TRIAL`。以下[构建脚本](../tests/build_av1_repeat_trial.py)复用现有对象，在单独目录重编诊断与编码包装器的副本。生成的程序只用于隔离测试。回到仓库后按前述隔离中继条件运行。

```sh
TRIAL="$(mktemp -d)/av1"
python3 -B remote_desktop/tests/build_av1_repeat_trial.py --build-dir "$OUT" --output "$TRIAL"
cd remote_desktop
for arm in A B
do
  /usr/bin/python3 -B tests/verify_relay_video.py --bin "$TRIAL" --peer-bin "$TRIAL" \
    --signaling-bin "$SERVER" --turnserver "$TURN" --relay-ip "$IP" --transport tcp \
    --av1-repeat-trial "$arm" --limit-kbps 1575 --modes default off --duration 12 \
    --output "trial-$arm" > "trial-$arm.jsonl" || exit 1
done
python3 -B tests/session_report.py trial-A.jsonl trial-B.jsonl
```

A 保留原策略。B 仅向试验 Host 子进程传入 `--wrd-test-av1-repeat`。有显式自适应参数（包括 `off`）时试验停用。[试验条件](../tests/av1_repeat_trial.h)要求 TURN/TCP、单路 libaom AV1、连接和唯一 Sender 均成功应用相同的正上限且不超过 2 Mbit/s。完整统计区间为 500～1500 ms，判断结果最多保留 1500 ms。重写上限、换路或更换编码器时清除判断。仅把下一次定时补帧间隔延长到至少 250 ms，保持新输入和关键帧处理不变。

将 `--limit-kbps 1575` 替换为 `--receive-mbps 2` 测试 Viewer 保存的上限，去掉两项可验证常规 5.5 Mbit/s 不触发。每次换用新的输出路径。核对报告中的试验组、有效样本数 `trial_active_samples` 和延长间隔的次数 `trial_extensions`。后者不能当作节省的帧数。原包缺试验记录或应触发的 B 组没有实际延长间隔，检查都应失败。

上面仅检查触发条件。用户可见收益需用同一试验程序按 A、B、B、A 各建独立会话，按上限和内容分组。用随源帧变化的编号及单调时钟记录提交时间，Viewer 每 50 ms 读取合成画面，同一帧停留期间仍连续计龄。用 [frame_age](../tests/adaptive_preflight.py) 核对覆盖率与每场画面年龄 P95。另记新编号出现频率、间隔、停滚终点首见、[同尺寸文字 SSIM](#停滚终点与文字清晰度)、恢复输入至 Host 收到及 Viewer 首见响应的时间。只有终点已显示时才对对应时点的文字计分。真实声音另验。

#### 同包 H.264 动态上限预检查

[adaptive_preflight.py](../tests/adaptive_preflight.py) 核对 Linux 隔离环境的单包对照。每次用同一份解包客户端建立一个新会话，分别保存一份报告和同名目录。四模式检查可直接使用前述专用中继。

```sh
mkdir controls
for mode in default off observe on
do
  /usr/bin/python3 -B tests/verify_relay_video.py --bin "$A" --peer-bin "$A" --signaling-bin "$SERVER" \
    --turnserver "$TURN" --relay-ip "$IP" --controller "$CONTROLLER" --prefer-codec h264 \
    --modes "$mode" --duration 27 --output "controls/$mode" > "controls/$mode.jsonl" || exit 1
done
python3 -B tests/adaptive_preflight.py --client "$A/wRemoteDesktop" --controller "$CONTROLLER" \
  --series controls controls/default.jsonl controls/off.jsonl controls/observe.jsonl controls/on.jsonl
```

固定信令上限 12 Mbit/s，接收上限自动。核对两端 SHA-256、版本、双方 TURN/TCP、相同编码后端和尺寸、代次、采样连续性、PeerConnection 与 Sender 实际上限。默认和显式 `off` 维持 5.5 Mbit/s。`observe` 允许给出建议，实际仍须固定。`on` 核对建议与应用值，并对两个试验模式逐条回放决策。缺样、重置、失败场次和额外试验信号不能作为有效对照。

五档预检查需另配可记录生效时刻的隔离中继、持续运动源及前台帧号采样器。普通 `--abba` 不会生成这些数据。按默认、开启、开启、默认分别采集四场，在每场 Host 样本文件旁放同名的 `.timeline.json`。例如 `1-default.jsonl` 对应 `1-default/001-01-default.jsonl` 和 `1-default/001-01-default.timeline.json`。时间均为相对 Host 采样零点的整数微秒。

| 时间线字段 | 内容 |
| --- | --- |
| `samples_sha256` | 同一场 Host 样本 JSONL 原文件的 SHA-256。 |
| `decoder_codec`、`decoder_backend`、`renderer` | 从 Viewer 诊断逐条核对后填入的固定路径。后端变化、缺报或软硬件回退单列。 |
| `limits`、`end_us` | 五个 `[开始时间, kbit/s]` 和负载停止时间。首项取负载启动与首档生效中较晚者。依次为 20000、7200、3000、10000、20000，每档至少 45 秒。 |
| `source`、`viewer` | 分别按时间排列的 `[帧号, 生成时间]` 和 `[屏上帧号, 采样时间]`。源帧号为正且递增。Viewer 保留重复帧、不可读帧及切换前后采样。不可读帧号填 `null`。 |

```sh
python3 -B tests/adaptive_preflight.py --client "$A/wRemoteDesktop" --controller "$CONTROLLER" \
  --series abba 1-default.jsonl 2-on.jsonl 3-on.jsonl 4-default.jsonl
```

按生效时刻统计 3 Mbit/s 全段，含开始、不含结束。每 50 ms 取当前采样时间减屏上帧生成时间，重复帧继续计龄。相邻采样间隔须大于 25 ms 且小于 75 ms，首尾覆盖和总点数允许一个周期加 5 ms 的误差。无法匹配、逆序、未来帧和断档均报错。场内 P95 取升序第 ⌈0.95 × 点数⌉ 项。退出码 0 表示数据通过核对。另查 `on_sessions_with_cut`、逐场 `cuts_in_stage` 和 `recovery.status`。未降档无法评估上限恢复，实际降档后未恢复计失败。硬件、前台时钟误差、真实绘制与跨轮收益另按[实机矩阵](#实机矩阵)验收。

#### 跨机 V1 预检

[预检工具](../tests/adaptive_preflight.py)读取已采集的合成画面数据。需要先有双端报告、带连续编号的运动源、Viewer 前台读数、校时探针和限速生效记录。它不连接设备，也不会代替现场采集。先记录允许的校时误差和漂移，再固定 159 的 Intel Mac 和 Windows x64 各自的解包可执行文件。只做一组 ABBA，A 同时提供默认策略对照。显式关闭和观察各单独建一场。按下列顺序提供六份互相独立的报告。

```sh
python3 -B tests/adaptive_preflight.py --series v1 --controller "$CONTROLLER" \
  --host-client "$MAC_CLIENT" --viewer-client "$WIN_CLIENT" \
  --max-error-us "$ERROR_US" --max-drift-ppm "$DRIFT_PPM" \
  off.jsonl observe.jsonl a1.jsonl b1.jsonl b2.jsonl a2.jsonl
```

- 六场均使用上文的报告格式。首行加 `"baseline":"159"`、`"platforms":{"host":"mac-x64","viewer":"win-x64"}`，`binaries` 按 Host、Viewer 顺序填 SHA-256。要求版本一致、双方 TURN/TCP、3840 × 2160、H.264 硬编且路径一致。使用对应 159 的 `adaptive_video_test` 回放控制器。
- 四场 ABBA 的时间线另含相同顺序的 `binaries`、`foreground=true`、`decoder_backend=D3D11`，按原始诊断核对全场。保留 `samples_sha256`。限速、源帧与结束时刻使用 Host 采样时基，`viewer` 使用 Viewer 本端单调时钟。时间均为整数微秒。
- `clock` 至少两组，每组按顺序写入 `[Host 发送, Viewer 收到, Viewer 发出, Host 收到]`。用两端中点估计偏移，扣除处理时间后取单程误差上界，按相邻探针分段线性校正漂移。必须覆盖整场和全部读数，不外推。误差上限应小于半个采样周期。超出声明范围、无法确定帧的先后、源编号缺失或任一档缺样时停止。完整时段与每档分别检查，防止边界漏采。
- 输出每档样本数、新帧数、画面年龄 P95 和校时结果。两场 B 均须在 3 Mbit/s 档实际降档，限速解除后恢复目标上限及原首传速率的 85%。降档前和最后一档须有对应阶段生成的新画面。退出码 0 表示满足进入正式对照的预检条件，1 表示恢复失败，2 表示证据不足、未触发或输入有误。合成自测只核对工具，不代表实机通过或收益达标。

##### V1 采集和窗口检查

先在 Windows 运行下列只读检查。它按 Viewer 的窗口样式、菜单、工作区和每屏 DPI 计算可用客户区。没有一块屏能容纳 3840×2160 时返回 2，停止准备。窗口边框、菜单和任务栏都占空间，标称 4K 的显示器也要实测。还要确保 Viewer 启动时使用合格的工作区。首帧后移到更大的屏幕不能补救首帧缩图。

```powershell
python -B tests/v1_viewer_win.py --check-display
```

Mac 在 TURN/TCP 下按 Viewer 的窗口等比缩图，并按编码尺寸限制码率。2.3.9 的 159 原包实测，即使桌面采集为 3840×2160，1904×973 可用区也只得到 1728×972 的首帧。按 30 fps 计算，像素预算为 1728 × 972 × 3 = 5,038,848 bit/s。固定到 1600×900 后为 4,320,000 bit/s。两项都低于预设的 5,500,000 bit/s。检查原始桌面、实际编码、PeerConnection 与 Sender 四处数据，不能只看硬件能力。保持原包默认缩放，不加 `--wrd-viewport-scale=native`。

**Windows 临时显示器。** 2.3.9 的 159 已用 Windows 11、Intel UHD 770 和 5120×2880 虚拟主屏验证。在 250% 缩放下可用客户区为 5088×2623。原包首帧 3840×2160，D3D11 硬解，Mac VEA 硬编，固定上限 5,500,000 bit/s。下次如已有合适主屏，可直接跳过驱动操作。

1. 先用普通权限记录当前显示器身份、相对位置、主屏、工作区和原有驱动。检查 Mac 权限、合成卡、签名、信令、时钟和回收条件。需要临时显示时，按本轮授权在专用测试时段操作，主屏改变可能使现有窗口和任务栏移位。
2. 本轮只取 [VirtualDrivers 26.12.3 的 x64 纯驱动包](https://github.com/VirtualDrivers/Virtual-Display-Driver/releases/tag/26.12.3)。归档 SHA-256 为 `9238068c6288e05445381e7bfb111d71e1a554d44f5f9293d5156d181c83c066`。Windows 验证目录文件和 DLL 的签名者均为 SignPath Foundation。已有同名设备、驱动或配置时停止，避免替换。无需添加证书、调整签名检查或安装常驻控制端。
3. 提权仅用于本批显示设备的接入和回收。使用 [SwDeviceCreate](https://learn.microsoft.com/en-us/windows/win32/api/swdevice/nf-swdevice-swdevicecreate) 和原生回调，核对实际设备实例、绑定的 INF、唯一新增的屏幕与原有布局。该版驱动的虚拟屏声明为 HDMI。仅凭接口类型不能判断归属。
4. 仅扩展桌面时 Viewer 仍可能在原主屏计算首帧尺寸。使用 [SetDisplayConfig](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-setdisplayconfig) 验证并临时平移活动路径，使新增屏位于原点。保留实体屏的模式和相对位置，不保存新拓扑。重新检查主屏和可用区后再启动普通权限的客户端。窗口未激活时只允许在实际非客户区内检测标题栏，点击前再次检查窗口所属进程、遮挡和 `HTCAPTION`，禁止按固定像素猜测。
5. 多场复用同一设备和受限管理进程。采集工具故障可以在同一批次内短时保留显示环境复核。样本不合格或达到停止条件时结束。正常退出、超时和调度器失联都应触发回收。先结束会话，再还原主屏、关闭本次设备句柄、移除本批设备与新引入的驱动、删除临时配置。独立复核原双屏和授权状态。不得按驱动名批量卸载。

**采集流程。**

- 在已授权的 Mac 测试控制台编译[合成卡](../tests/v1_card_mac.m)，使用 `clang -fobjc-arc -framework Cocoa tests/v1_card_mac.m -o card`。用 `./card --synthetic-4k` 启动。要求仅一块 3840×2160、倍率 1 的屏幕。只在合成卡完整覆盖时确认共享。卡片按约 25 Hz 更新，标准输出每行是帧号和绘制时刻。Host 日志与探针必须同用 `CLOCK_MONOTONIC_RAW` 微秒。结束时先停止共享，再关闭卡片。
- 在专用 Windows 目录把[前台读数工具](../tests/v1_viewer_win.py)与核验过的程序放在一起。指定 `--left X --top Y` 选择可用区内的窗口左上角。可选 `--focus-title` 只在验证进程、窗口类和非客户区标题命中后尝试激活。通过管道传入本机测试信令的一次性邀请，禁止写入命令行和报告。读到 `ready` 后可在会话前后发送 `clock`，收到 `clock` 和两个微秒时间戳。最后发送 `quit`。工具以 50 ms 周期记录前台双行互补标记，保留重复帧和无法解码的空值，不存屏幕图像。`--marker-check` 仅供 1600×900 短测。
- 专用调度器负责授权、原包核对、信令、中继和自动回收。[采集模块](../tests/v1_capture.py)提供 `probe(host, viewer)`，回调发送指定命令并等待对应时间戳。Host 在收到 `clock` 和 `done` 时各返回一个本地时间戳。每组保留 9 个探针，分别选扣除处理时间后往返最短的跨端探针和往返最短的中继至 Host 探针。每场开始前、进行中每 30 秒及结束后校时。短于 30 秒的工具检查在首尾校时。预先固定误差 5000 µs、漂移 200 ppm。
- 每场独立目录保留 `host.jsonl` 和 `viewer.jsonl`。Host 使用 `["source",微秒,帧号]` 及 `["event",微秒,状态行]`，只记录诊断、选路和视频等非敏感状态。Viewer 直接保留探针标准输出中的窗口、状态和读数。另存 `clock.jsonl` 每行一组探针，`limits.csv` 每行中继实际生效的单调毫秒和 kbit/s。将调度器的计量起止微秒 `begin`、`end`、模式 `mode` 及两端摘要列表 `binaries` 写入 `trial.json`。
- 以 Host 收到各样本时刻减去 `elapsed_ms` 的中位数估算采样零点。只在探针之间内插。首档起点取计量开始与中继生效的较晚者。用下列命令复核读数。省略 `--write-trace` 仅打印采集摘要。仅合格的窗口、首帧、硬编尺寸和初始上限允许导出样本与时间线。采集摘要不能替代独立的双端会话报告和上文的六场判定。

```sh
python3 -B tests/v1_capture.py "$TRIAL" --max-error-us 5000 --max-drift-ppm 200 \
  --write-trace "$SESSION/001-01-default.jsonl"
```

##### 丢包估计器模拟时钟对照

[专项 GTest](../tests/webrtc_loss_recovery_test.cc)只在研究 WebRTC 丢包恢复或相关上游行为变化时运行。它独立于日常测试清单和发布验收。在对应基线的 Chromium `src` 运行，`GST` 指向本机 GStreamer 头文件目录。

```sh
python3 -B remote_desktop/tools/build.py --profile test --platform linux-x64 \
  --gstreamer-include-dir "${GST:-/usr/include/gstreamer-1.0}" \
  --test-target webrtc_loss_recovery_test
Q=$(mktemp -d)
out/wrd-test/linux-x64/webrtc_loss_recovery_test --gtest_output="xml:$Q/loss.xml"
```

用 WebRTC 模拟时钟每 250 ms 产生一批反馈，保持包时间、大小和延迟估计一致，比较有无丢包和三档确认吞吐量。两线均测上游默认参数，159 另用实际的 `DesktopFieldTrials` 检查 Host 常规路径。XML 记录丢包后、低确认 92 秒后及各档末值。测试只观察估计值和填充请求状态，不统计实际流量。比较确认吞吐量分档时，分别记录丢包限制是否解除及解除时间。

同一程序还会把逐包反馈送入 `GoogCcNetworkController`。对照组无丢包，试验组有一秒丢包。分别省略或补入一份有效的 RTCP 接收报告，读取随后 21 秒的发包器配置峰值。XML 的 `without_rr_bps` 和 `with_rr_bps` 表示这两种输入下的最高填充速率，不能当成网络上传量。比较不同版本时，固定反馈时序并注明 Chromium 和 WebRTC 修订。

##### 固定上限的周期探测对照

本项已结束，以下仅供复现。两组均关闭丢包恢复额外填充，`native` 只恢复上游探测间隔。仅用于 159 的 mac-x64 Host，沿用 V1 合成画面、Windows Viewer 和中继计量。先在对应 Chromium src 构建 `test` 配置的 Release 客户端，再用[独立构建脚本](../tests/build_alr_trial.py)在全新私有目录中重编所需的对象副本、链接并签名。不要打包分发或覆盖原缓存。

```sh
python3 -B remote_desktop/tools/build.py --profile test --platform mac-x64 \
  --mac-toolchain-args ../wrd-mac.gn --test-target wRemoteDesktop
python3 -B remote_desktop/tests/build_alr_trial.py --output "$NEW_TRIAL_DIR"
```

两端文件摘要保持不变。Host 不传自适应参数，PeerConnection 和 Sender 全程固定 5.5 Mbit/s。每场重启会话，只在测试子进程设 `WRD_TEST_ALR=current`（30 秒）或 `native`（移除覆盖）。按 30、5、5、30 秒顺序运行，比较同一场降速前的首传基准与解除限速后的连续至少 5 秒窗口。每档计划 46 秒。五档结束后停止刷新合成卡并记录 Host 的 `["idle",微秒]`，等 5 秒再独立计量 60 秒。静止尾段不参与运动画面判定。

仅从 Host 标准错误中提取 `P1` 数值行，转为 `["probe",微秒,事件,数值…]` 写入对应的 `host.jsonl`。保留完整时钟、源帧、实际限速时刻与两端摘要。端到端测量另需屏幕读数及全程 D3D11 解码和呈现。回到仓库后运行[分析工具](../tests/alr_probe_report.py)，核对真实间隔、应用受限时长、探测簇、反馈估算和实际采用次数。探测簇按创建时间归属，采用次数按反馈时间归属。静止开销按成功发送的 RTP 填充包字节计，不含外层协议。这里不做 V1 放行判定。

```sh
python3 -B tests/alr_probe_report.py "$TRIAL" --interval 5 --sha256 "$HOST_SHA" "$VIEWER_SHA"
```

**虚拟机只测发送端。** 客体无法提供 4K 客户区且只有软解时，独立构建加 `--sender-4k`。在测试 Host 内将有效的 Viewer 视口请求统一替换为 3840×2160，并记录原请求和替代值。两组共用同一个测试程序，Mac 仍需实际的 4K 合成画面。客体使用原版 Viewer 和 896×504 客户区，记录窗口、首帧、解码诊断及正常退出，无需采集逐帧读数。分析时加 `--sender-only`，检查双端选路、4K 首帧、实际硬编尺寸、固定双上限及中继到 Host 的校时。结果不含画面年龄。不得与实机样本合并，也不用于判定 V1、Viewer 流畅度或硬解能力。

#### 中继选路和编码回退

在同版和跨版配对中分别测两个方向。脚本默认使用 TCP，可通过 `--transport udp` 改用 UDP。两端所有 ICE 选路都须显示本地和远端候选为 relay，且各自的中继传输协议与预期一致。日志中 `ice.host` 和 `ice.viewer` 按本地候选、远端候选、传输协议的顺序记录。只有双方通过检查后才记录成功或中断退出。

```sh
logs=$(mktemp -d "${TMPDIR:-/tmp}/wrd-relay.XXXXXX")
for transport in udp tcp
do
  /usr/bin/python3 -B tests/verify_relay_video.py --bin "$A" --peer-bin "$B" --signaling-bin "$SERVER" \
    --turnserver "$TURN" --relay-ip "$IP" --transport "$transport" --modes default off \
    --output "$logs/$transport" > "$logs/$transport.jsonl"
done
/usr/bin/python3 -B tests/verify_relay_video.py --bin "$A" --peer-bin "$B" --signaling-bin "$SERVER" \
  --turnserver "$TURN" --relay-ip "$IP" --prefer-codec h264 --receive-mbps 2 \
  --output "$logs/preference" > "$logs/preference.jsonl"
python3 -B tests/session_report.py "$logs"/*.jsonl
```

- `--prefer-codec h264`、`av1` 或 `vp9` 写入 Viewer 临时偏好。对照实际编码时必须核对 `codec` 和 `backend`，协商成其他格式的场次只作回退记录。中继用例指定 `vp9` 时要求 Host 输出 VP9，Viewer 报告首张解码画面（`vp9_decoded=true`）。分别记录编码后端与 `vp9_decoder`。旧记录只在明确为 libvpx 时沿用。显式 `--h264-only` 仍优先。
- 默认与显式关闭自适应时，逐样本检查连接和 Sender 上限，取信令上限、已配置的接收上限及 TCP 的 5.5 Mbit/s 上限中的最小值。UDP 不套用 TCP 上限。限速值与实测吞吐量分别记录。
- 在具备硬编的机器上加 `--expect-hardware vea` 或 `--expect-hardware native`，要求对应路径确实编码出帧。在硬编不可用的对照组加 `--expect-software`，要求同一编码格式有软件回退原因和软件编码出帧记录。`fallback.vea` 表示从 VEA 尝试原生后端，单有这条记录无法证明已切换到软件。中断测试只等待首帧和通道建立，不与后端断言合用。

#### 隔离 TURN/TLS 443

在 Linux 上使用支持 TLS 的 coturn，另需可用的用户和网络命名空间、dummy 网卡、`ip`、`ss`、OpenSSL、C 编译器、pkg-config、NSS 和 libseccomp 开发包。沿用上面的程序目录和日志目录，交换 `A` 与 `B` 后再跑一轮，使用新的输出路径。

```sh
/usr/bin/python3 -B tests/verify_relay_video.py --bin "$A" --peer-bin "$B" --signaling-bin "$SERVER" \
  --turnserver "$TURN" --relay-ip 10.75.1.1 --transport tls --modes default off \
  --duration 10 --output "$logs/tls" > "$logs/tls.jsonl"
python3 -B tests/session_report.py "$logs/tls.jsonl"
```

地址只在新建的隔离网络内使用。每场创建临时 CA 和包含该 IP 的服务端证书。[启动程序](../tests/relay_tls_client.c)在两个独立的新 HOME 中建立 NSS 信任库，并分别拒绝和探测 IPv4、IPv6 的 UDP 套接字。coturn 保留中继之间的 UDP。两个私有 Xvfb 中保留正常的本机共享确认流程。脚本退出时删除临时目录。

只测默认或显式 `off`，运动至少 5 秒。核对 `complete=true`、`tls_port=443`、每场双方 `relay/relay/tls`、`client_ports` 中两个进程的实际连接、首帧和运动时的非零绘制样本。连接和 Sender 逐样本取信令、接收偏好与 5.5 Mbit/s 的最低适用上限。旧日志仅有 TLS 选路时，不能据此判定端口。实际跨网另验。

#### 同一会话切换检查

先按本文开头的方式构建 Linux 的 `wrd_unittests`，在 Chromium src 根运行以下用例。模拟时钟推进接收与绘制窗口，测试不需要外部信令或真实等待。

```sh
"$D/desktop_core_test" --gtest_filter='VideoRouteTest.*'
"$D/host_video_test" --gtest_filter='HostVideoTest.IceFailover*:HostVideoTest.Viewer*'
"$D/diagnostics_test" --gtest_filter='DiagnosticsTest.RouteSwitch*:DiagnosticsTest.ThreeSelections*:DiagnosticsTest.ResolvePeer*'
"$D/ice_selection_test" --gtest_shuffle --gtest_repeat=10
```

- 单边中继时，远端的 TURN 分配在 Host 上可能显示为 `prflx`。默认模式下 Viewer 通过已有控制消息发送中继和接收偏好中适用的较低上限。Host 识别旧版 TCP/TLS 的零下限提示或已协商的路径通知，继续遵守本端 TURN 限制。仅有远端提示时保持固定策略。核对双方 ICE、实际中继流量、连接和每个视频发送器。恢复直连后仍须执行用户接收偏好。
- 真实切换短测在同一会话中进行。分别记录阻断到双方选路完成的时长、其后首个接收与绘制均为正的读数及后续读数。选路时清空 Viewer 旧采样，保留最后一次绘制的帧序号，重复绘制旧帧不计入恢复。保留零值、选路过渡期、额外选路和时钟误差。另测短时丢包，核对是否误切换。
- 在隔离网络复现时，可把 TURN 分配端口限制到专用范围，先只阻断两端直连的 UDP，再单独验证双端中继回到直连。延迟 TURN 分配可触发单边候选不对称。以实测选路为准，候选不对称时可单独核对上限，不修改原始 ICE 类型或单次切换判据。

**直连候选超时。** `"$D/ice_selection_test" --gtest_filter='IceTimeoutTest.*'` 在 Linux 快速集中运行。使用 Chromium 的模拟时间、内存端口和 WebRTC 的实际连接及选路控制器。推进排队任务和连接状态，按控制器给出的间隔探测。无需启动信令、TURN 或双端桌面。只在测试中改变候选寿命。

- 从未收到回应的直连候选对，按首个未应答探测计时。12 秒恢复可重新选中。15 秒整仍保留，随后第一次超过该时限的状态检查将其移除。期间再发探测不会把起点后移。
- 20 秒才放通时，保持中继健康，再推进 14 秒，旧候选对没有新探测。显式提供新候选对后可直连。仅在试验组把该连接的超时改为 25 秒，原候选对也能在第 20 秒放通后恢复。
- 曾收到回应的直连候选对超时后可能仍被保留。中继健康时不再检查该非活动路径，中继变弱时先检查已到期的中继，再探测保留的直连路径。这些用例没有模拟网卡变化、完整的候选收集或信令重启。不能据此承诺实际跨网恢复时间。

**多段切换与候选复核（开发版）。** `ice_selection_test` 用 WebRTC 统计对象、模拟连接和模拟时钟驱动实际采样器。检查任一端先切回直连、旧统计晚到、候选缺失或冲突、视频计数重置及停止会话。测试和排查时区分以下记录。

- 每次 `ICE_SELECTED` 都增加本端 `ice_generation`。一秒内连续选路也保留每个事件。原始类型见 `ice_local`、`ice_remote`。`route_epoch` 随 Host 视频采样更新，两个采样之间可能经过多段路径。两端各自计数，按校时后的时间对齐，不能直接按序号配对。
- 仅在远端为 `prflx` 时，1.5 秒后复核一次当前选中候选对。须有唯一的传输、相符的选路次数、本端类型及完整的成功候选对。新选路或停止会话会取消旧复核。仍不能确认时保留原值。复核成功单独记录 `ICE_RESOLVED` 与 `ice_resolved_remote`，保留本端协议及原始类型。该事件只修正本地诊断，不重启绘制窗口，不触发选路或调码。
- 多段对照可先仅允许两端中继，再放通单边中继，最后恢复直连。每段对齐双端选路后核对 Host 上限和发送器写入，单独列出落在双方选路之间的样本。足够长的阶段再核对超过 5 秒后的接收与绘制。候选补全记录另存于诊断日志，保留原始 `ICE_SELECTED` 供单次切换检查。不能用补全、丢弃中间事件或重新分场取得通过。

**有 Viewer 首帧的记录优先用 GTest。** 以 `FIRST_FRAME` 为界，双方在此之前确定的路径属于建连。Viewer 使用本机时间，跨端比较扣除双方误差。起点不明、选路跨越边界、换连接、额外切换或缺少有效绘制均不能通过。候选补全 `ICE_RESOLVED` 不单独计次。Host 样本逐条核对路径、写入与上限，过渡期的零值保留并单独计数，恢复窗口从双方选路后的有效 Host 样本开始。切换前后均须超过五秒统计窗口且接收和绘制同时为正。

从 Chromium `src` 对已知摘要的单次公网 UDP 阻断记录运行以下命令。可重复传 `--receipt`。使用验收清单中已冻结的原始摘要。该入口核对两端程序、校时、阻断、停止和清理，仅支持固定 12 Mbit/s 策略，单独输出报告，保留原批次判定。

```sh
python3 -B remote_desktop/tests/run_gtests.py --bin "$D" --suite playback \
  --receipt "$RECEIPT" "$SHA256" --output "$Q/playback"
```

**历史严格口径。** 缺少明确首帧的旧记录只能按原口径重放，不用首次正绘制推测首帧。[离线检查器](../tests/verify_route_switch.py)用于固定策略下的一次直连与中继互切。按[合成样例](../tests/test_route_switch.py)整理双端事件，再运行 `python3 -B tests/verify_route_switch.py timeline.jsonl`。默认中继上限 12000 kbit/s，另有信令或接收限制时分别传入 `--limit-kbps` 和 `--receive-mbps`。

每行一个 JSON 对象。用测试记录中的匿名整数标记同一场 `session` 和每端本次 `connection`，重连必须换号。写入 `role`（`host` 或 `viewer`）、`event` 和统一单调时间轴的 `at_ms`，保留两端的原始时间依据和断开事件。时间无法对齐时保留缺口。不要写入协助码、地址或凭据。

切换前后各取一组有序证据。任一组缺失、连接变化或夹有额外切换均无法通过。

1. 两端各一条 `ICE_SELECTED`，保留 `local`、`remote`、`transport`。双方的中继候选位置须互相对应。任一端走 TURN/TCP 或 TLS 时按流式中继限速。
2. 两端选路后取 Host 的 `VIDEO_SAMPLE`，在原始 `schema=1` 样本同层补入公共字段。核对路径、连接和 Sender 上限、写入状态与无自适应写入。Host 的 `elapsed_ms` 持续前进，`route_epoch` 在切换时增加一次。
3. 持续产生运动画面。等该组第一条合格的 Host 样本过去 **超过 5 秒**，取一条 Viewer 的 `DIAG`，保留 `route`、`transport`、`receive_fps` 和 `paint_fps`。两项帧率均须大于零，让旧画面完全移出统计窗口。单次首帧或切换前的绘制记录不能证明恢复。

输出包含两组路径、协议、代次、上限和时间。合成事件只验证判据。中继中断后重连须按单独场次记录。

#### 整理双端事件日志

[整理程序](../tests/normalize_route_switch.py)读取两个测试端各一个脱敏文本文件。先在获准的会话中记录两端选路、Host 视频样本和 Viewer 绘制。普通诊断 ZIP 的事件只保留事件名和时间，无法还原两端每次选路。采集时排除协助码、凭据、地址、聊天、屏幕内容和其他身份信息。

每个文件首行为 JSON。以下为 Host 示例，Viewer 文件改用自己的角色、连接编号、时间单位和校时值。

```json
{"role":"host","session":1,"connection":1,"run":"run-A","source":"synthetic","unit":"ms","offset_ms":-20,"error_ms":2}
```

- 同场共用匿名整数 `session` 和匿名 `run`。后者以 `run-` 加字母开头，只用字母、短横线和数字。每端只有一次 `connection`，新连接另存。实测使用 `field`，合成对照使用 `synthetic`。两端来源必须一致。
- 把本端单调时间按 `unit` 从 `ms` 或 `us` 换算成整数毫秒，再加有符号 `offset_ms`。两端需事先对齐到同一时基。`error_ms` 是覆盖整个时段的误差上界，含校准误差、漂移和取整。缺校时依据时停止，不能用零补齐。程序只验证已记录的时间关系。
- 后续每行依次写本端整数时间、事件名、事件内容，用空格分隔。例如 `300 ICE_SELECTED local=host remote=srflx transport=udp`。两端都记录完整的 `ICE_SELECTED`，Host 保留 `VIDEO_SAMPLE` 原始 JSON，Viewer 保留 `DIAG` 的路径、协议和两项帧率。可附带 `VIDEO_LIMIT`、`VIDEO_SENDER_LIMIT` 成功状态。保留断开和重连标记，未知事件、写入失败或第二个文件头都会终止检查。

新记录在 Viewer 日志中单列首次收到有效画面的时间，例如 `735 FIRST_FRAME`。从 Chromium `src` 执行以下命令，保留原始文件及各自的摘要。整理成功仅表示输入结构可用，切换和恢复由 GTest 判定。

```sh
python3 -B remote_desktop/tests/normalize_route_switch.py --playback \
  --host host.log --viewer viewer.log --output "$Q/playback.in"
"$D/release_acceptance_test" --network --gtest_output="xml:$Q/playback.xml" < "$Q/playback.in"
```

没有首帧事件的旧格式仍可在仓库下运行以下命令。

```sh
python3 -B tests/normalize_route_switch.py --host host.log --viewer viewer.log --output timeline.jsonl
python3 -B tests/verify_route_switch.py timeline.jsonl
```

两条命令使用相同的信令和接收上限。程序保留验证所需的字段，以首个事件为时间原点。两端选路须确定早于 Host 样本，扣除两端误差后新绘制窗口仍须超过 5 秒。过早的 Viewer 读数不计入成功证据。检查通过才新建文件，证据不足返回 2。见[双端输入和反例](../tests/test_normalize_route_switch.py)。

#### 新旧版视频设置互通

沿用上述中继命令，把 `--bin` 指向 Host，`--peer-bin` 指向 Viewer，交替使用 2.3.8 和 2.3.9。每组单独保存会话 JSONL 和 `--output` 目录。除旧信令对照外使用 2.3.9 信令。每次检查客户端版本、哈希、实际编码、双方 ICE、首帧、绘制、连接与 Sender 上限以及 Viewer 设置文件是否原样保留。

| 附加参数 | 预期结果 |
| --- | --- |
| `--transport udp --legacy-signaling-version 1.3.1`，将 `--signaling-bin` 指向旧信令 | 核对旧服务版本，不传中继上限参数。客户端回落到 12 Mbit/s。 |
| `--limit-kbps 3200 --receive-mbps 10 --prefer-codec h264` | 两种方向均为 3.2 Mbit/s。 |
| `--receive-mbps 2 --prefer-codec h264` | 新 Viewer 即使连接旧 Host 也应为 2 Mbit/s。旧 Viewer 加 `--expect-ignored-limit`，TCP 仍为 5.5 Mbit/s。 |
| `--receive-mbps 2 --override-receive-mbps 5 --prefer-codec av1 --h264-only` | 需要可用的 H.264 解码器。新 Viewer 为 H.264、5 Mbit/s。旧 Viewer 加 `--expect-ignored-limit`，默认模式为 H.264、5.5 Mbit/s。 |
| 上一行参数配旧 Viewer，去掉 `--expect-ignored-limit`，加 `--modes observe` | 仅此专项由 Host 协商扩展选路，旧 Viewer 才发送显式的 5 Mbit/s。保持 H.264，逐样本验证观察模式未动态改写预算。 |

`--expect-ignored-limit` 仅用于 2.3.8 Viewer 的默认或显式关闭模式。选择保存值、显式值时确保生效预算可区分。新 Viewer 通过普通控制通道发送上限，无需开启自适应。各方向结果用 `session_report.py` 汇总。

#### 回放和恢复分析

2.3.8 的 Host 样本增加了 `initial_bps` 和 `adaptive_mode`。前者是每个自适应路径代次首次采样前的控制器上限，后者区分观察、动态和固定码率试验。旧的单次会话日志可从首个样本之前成功的 TCP/TLS 中继 `VIDEO_LIMIT` 恢复初始上限。无首段的历史 ZIP 可能缺少初始状态，检查失败时保留差异。显式 `off` 向 Host 子进程透传，默认启动无试验参数。

```sh
python3 tests/replay_video.py modes/001-03-observe.jsonl --controller "$CONTROLLER" --check-decisions --expect-mode observe > observed.csv
python3 tests/video_recovery.py host.log --drop-ms 90000 --restore-ms 135000
python3 tests/video_recovery.py host.log --drop-ms 90000 --restore-ms 135000 \
  --end-ms 225000 --compare-capture "$CONTROLLER"
```

恢复分析只用于主动降速且启用动态上限的持续运动测试。传入限速器实际降速和恢复时刻，单位为相对 Host 的 `elapsed_ms` 毫秒，示例数字需替换。每个文件只包含一次降档及恢复观察期。分别统计带宽估计达到目标、首次提速、持续恢复至目标以及首传速率和绘制帧率恢复到降速前 85% 的时间。后两项使用至少 5 秒的连续窗口。未降档、未恢复、缺测分别报告，不将空值当成零，跨路径变化及测量中断须另行分析。

`--end-ms` 排除从该时刻开始的静止或下一段测试。`first_cut_after_restore_ms` 和 `after_low_bps` 用于检查解除限速后才发生的降档。回到目标后再次跌破时，从最后一次恢复起算。`post_target_primary_bps` 只取持续恢复目标后首个完整的 5 秒或稍长的采样窗口，缺样或观察时间不足时为 `null`。与 `before_primary_bps` 比较，不能用较早的首次跨过 85% 代替。

`post_restore_motion` 汇总解除限速后的总采样数和控制器判为空闲的次数。分别列出编码和采集运动信号的有效样本数、运动样本数及最长连续毫秒数。首个跨界区间只计解除限速后的时间。缺少信号、重新建立基线或采样周期超出 500～2000 ms 都会中断累计。完全缺失的信号用 `null` 表示。未协商反馈也可能记录全零的采集运动信号，需结合反馈序号判断。

`post_restore_encoder` 在解除限速后的完整单流区间对三个累计计数作差。分别记录合并排队帧后到达编码包装器的输入 `encoder_inputs`、有更新区域的输入 `encoder_changes` 和定时重编码上一张画面的次数 `extrapolated_frames`。跨代次、计数回退、缺字段的区间不计，全部缺失时返回 `null`。输入、定时补帧和实际出包由不同回调计数，不保证在同一秒内相加相等。159 的 Linux AV1 在单流动态上限不超过 2 Mbit/s 或正在恢复预算时，定时补帧间隔至少为 250 ms。用合成标记核对真实画面变化，另验静止补帧、切换路径和显式关闭。

恢复目标取降档前上限、5.5 Mbit/s 和适用硬上限的最小值。降档但未跌破目标时标为 `stayed_at_or_above_target`，与 `no_drop` 一样不计入恢复用时。跌破后未恢复为 `not_recovered`，保留失败记录。用 `adaptive_video_test` 验证低于 2 Mbit/s 时大帧跨采样的情况。仅在此前发生拥堵降档、单流持续编码、可用带宽估计贴近上限且低延迟无重传时，才可在没有采集运动信号的情况下使用 5 秒累计值。编码与首传都需达到上限的 70%，仍受冷却期、原目标和硬上限约束。

对照需要单流、完整的编码运动和采集运动记录。用匹配版本的控制器从首条采样验证原始决策，再仅把 `capture_moving` 置零。结果中的 `open_loop_without_capture` 复用原始目标，只报告模拟上限的变化。若 `changed_before_restore` 为真，解除限速前两条轨迹已经不同。原始网络、编码和绘制采样不会响应模拟的上限，不能把差值当作实际加速。缺少反馈时绘制恢复记为未知。

#### 停滚终点与文字清晰度

仅测合成画面。每轮在源端生成独立的 24 位终点标记，停止滚动并复位文字位置后再显示。使用同一时基的秒级时间戳，先核对采样端与控制端时钟偏差。以 `trial` 为例，准备以下输入。

- `trial.log` 每行以时间戳开头，后接 `SHAPE/PAGE scroll`、`SHAPE/PAGE stop`、`STOPACK` 或 `CMD sample1000` 等事件。首见延迟从发出停止指令算起，截图从页面确认静止的 `STOPACK` 算起。
- `trial/frames.csv` 包含 `utc,stripe_hex` 两列。8×8 标记每行从高位到低位编码为一个字节，按行拼接成 16 个十六进制字符。依次写入 `aa d3`、三字节大端标记、这三字节与 `5a` 的异或值、异或值的反码、`65`。读数缺失时留空。旧探针可提供 `utc,source_ms_low24`，后者为已校验的十进制值。命令行提供源端期望值，禁止从接收记录反推。
- `trial/sample1000.ppm`、`sample3000.ppm`、`sample6000.ppm`、`sample10000.ppm` 和独立参考图均为相同物理尺寸、同一文字区域的 RGB P6 裁片。三行头依次为 `P6`、宽高、`255`。按参考图选择亮度极差至少 56 的完整 8×8 块，计算各块亮度 SSIM 的平均值。不要重新配准裁片以提高分数。

```sh
python3 -B tests/test_video_stop.py
python3 -B tests/video_stop.py trial --reference reference.ppm --marker 0xab0001
python3 -B tests/video_stop.py trial --reference reference.ppm --marker 0xab0001 --require-text
python3 -B tests/video_stop.py trial --reference reference.ppm --marker 0xab0001 \
  --host-log trial/host.log --ack-ms 30193 --require-text
```

默认采样偏差和标记最大年龄均为 100 ms，可用 `--tolerance-ms` 在试验前指定。只采用截图指令发出前最近一次有效读数。未确认终点、读数过旧、时间不符或缺样的 SSIM 为 `null`。终点未到或最终被替换时返回 1，标记提前出现等输入错误返回 2。`--require-text` 还要求第 10 秒有有效分数且至少为 0.85。跨轮首见 P95、最慢值和文字中位数另行核对。

传入同轮 `--host-log` 和校准到 Host 的 `elapsed_ms` 时基的 `--ack-ms` 后，`host_intervals` 列出截至静止确认后 12.5 秒的各区间。示例数字需替换。首个区间可能跨过确认时刻。对照编码字节、首传、重传、PLI、关键帧和可见绘制反馈，重复反馈序号不重复计数。采样跨基线、反馈缺失或尚无新报告时相应值为 `null`。对比编码和首传时要考虑采样边界与封包开销，差值不能直接当作发送队列长度。

Mac Host 在外部 H.264 码率控制下取走停滚关键帧请求时，本地视频采样会记录一对时间戳。`h264_stop_arm_ms` 是 Host 确认停滚并发出请求的时刻，`h264_stop_input_ms` 是编码包装器取走请求的时刻，两者与采样的 `elapsed_ms` 同源。只记录相对毫秒，不传给对端。请求过期、取消或编码器重置时可能缺样。取走请求并不能证明硬件已经出帧或 WebRTC 已接受。

`video_stop.py` 在有效的单流区间内将这对时间戳与同轮 `--ack-ms` 对齐。`stop_origin.arm_ms`、`input_ms` 分别从测试端的 `STOPACK` 计起，`dispatch_ms` 是两者之差。只有 `dispatch_ms` 必须小于 2,000 ms。计算第 10 秒前的剩余时间时只扣一次 `input_ms`。若缺少任一时间戳、顺序错误、跨基线或事件早于确认，则省略 `stop_origin`。旧日志中的关键帧个数与采样区间终点不能代替输入时刻。

Mac Host 开启视频工作量统计时，在缩放和强制刷新前检查源画面的更新区域。若取走请求时仍有连续的单流采集记录，本地日志附带三次采集结束的相对毫秒数。`source_previous_ms` 是最后一次变化之前的采集，`source_changed_ms` 是最后一次有更新的采集，`source_quiet_ms` 是紧接着第一次没有更新的采集。采集时钟倒退、间隔超过 250 ms、暂停或换源时清空历史。请求前必须已经看到无变化采集，变化距请求不超过 5 秒，最近一次采集距取用不超过 250 ms。任何条件不满足时仍可单独分析请求时间。

`source_stop.detection_ms` 从最后一次变化算到发出请求，`input_ms` 算到取用请求，已包含调度。用 `from_previous_ms` 和 `from_quiet_ms` 检查改用相邻采集会相差多少。仅用 `STOPACK` 校验估算，`error_ms` 等于 `source_stop.input_ms - stop_origin.input_ms`，负值表示低估了耗时。`ack_in_window` 标记确认是否落在这三次采集覆盖的时间内。动画、光标更新、采集延迟和标记绘制都可能使确认落在区间外。验收仍从实测 `STOPACK` 计时。

`refined_frames` 统计细化尝试。`h264_refine_allowed` 表示采样时是否允许可选 H.264 细化。`h264_refine_skipped`、`h264_refine_rejected`、`h264_refine_sent` 分别统计无编码输出、WebRTC 回调拒绝和接受的可选细化帧，`h264_refine_bytes` 统计被接受的编码字节。原始样本中的累计值在时间线中转换为区间增量。回调成功后仍需核查首传和 Viewer 绘制。

Intel Mac 可在无界面环境运行 `mac_host_codec_test --check-h264-stop`。测试向硬件 H.264 VEA 提交 2048×1080 合成文字，要求外部码率控制，按同一预算分别模拟正常停滚和第 5 秒再次请求关键帧。以停滚替换关键帧为零点，记录量化参数、跳帧、字节及解码后的文字亮度 SSIM。OpenH264 可能先缓存画面，`STOP_DECODE` 中的 `status=0 output=0` 表示暂未输出。结束时取出缓存帧，按输入时间戳核对并计分，所有编码帧都必须解码成功。

改用 `mac_host_codec_test --check-h264-stop-tail` 可检查 8 秒细化窗口之后的编码表现。测试先确认客户端调度已停止，再以 354 kbit/s 的预算在 8.20、8.75、9.30 和 9.85 秒直接向编码器送帧。`tail=1` 的结果单列，不计入窗口内细化。两项测试均不采集桌面或发送视频，分数只用于同机编码对照。端到端验收仍按前台 Viewer 的文字裁片和独立终点标记计分。

#### H.264 细化帧大小和发送时间

`--check-h264-stop-areas` 依次测满屏、约半屏、约四分之一屏的合成文字，`quarters` 分别为 4、2、1。三组共用同一块文字评分区域，每组分别测正常停滚和第 5 秒再次请求关键帧。可与窗口外对照一起运行。每张输出的 `ms` 是计划送入编码器的时间，`ready_us` 是测试程序取到编码结果的时间，均从本组开始计时。OpenH264 随后输出图像的时间不参与发送估算。

```sh
./mac_host_codec_test --check-h264-stop-areas --check-h264-stop-tail > stop.log
python3 -B tests/test_h264_stop_budget.py
python3 -B tests/h264_stop_budget.py stop.log --kbps 354
python3 -B tests/h264_stop_budget.py stop.log --kbps 600 --offset-ms 1500 --include-tail
```

用 `--check-h264-stop-series` 检查同一个 Mac 硬件编码器连续停滚。程序无界面生成 2048 × 1080 画面，按原有控制器选择 QP，每轮在停滚前 1.5、1 和 0.5 秒送入变化帧。六轮共用编码器与刷新状态，每轮从停滚关键帧开始独立解码。第 1、2 轮为交错文字，第 3、4 轮为密集文字，第 5、6 轮在文字旁增加彩色图案。每对第二轮将中央计分区外的内容移动 48 像素。前四轮恢复分配 215 kbit/s，最后两轮在第 5 秒再请求关键帧，恢复分配 354 kbit/s。

```sh
./mac_host_codec_test --check-h264-stop-series > series.log
python3 -B tests/h264_stop_budget.py series.log --kbps 354 --offset-ms 1000 --qp45-audit --qp46-audit
```

`STOP_BEGIN` 中的 `page` 标识同一序列中的轮次。回放要求 1～6 顺序完整。示例净载荷与起点偏移仅为假设。回放逐轮从空发送队列开始，未计入停滚前运动帧或上一轮残余的网络排队。程序使用计划时刻触发刷新逻辑，实际回调时间用于发送估算。

用 `--check-h264-stop-jitter` 另跑两组六轮，改用实际单调时钟触发刷新逻辑。停滚关键帧输入时重新计时。在每轮的 3,200、4,300、6,000、7,100 ms 各推迟 18 ms，检查下一次计划输入是否距上一次获准的尝试不足 550 ms。第一组每个时刻只送一次。第二组若调度未放行，隔 33 ms 模拟下一张内容不变的输入，最多追加两次。已获准但编码器未出包的尝试也占用间隔，不追加输入。两组都保留 8 秒窗口。下文的码控快速复查仅作用于再次请求关键帧后的预算候选，和这里因调度间隔不足而等待下一张输入的情形分开统计。

```sh
./mac_host_codec_test --check-h264-stop-series --check-h264-stop-jitter > cadence.log
python3 -B tests/h264_stop_budget.py cadence.log --kbps 354 --offset-ms 1000 --qp43-audit --send-window
```

`STOP_TICK` 记录计划时刻 `ms`、实际检查时刻 `at_ms`、是否允许后续输入 `next_frame` 和是否放行 `scheduled`。回放的 `cadence` 区分未获准的输入次数 `rejected`、靠后续输入获准的计划时刻数 `recovered` 和始终未获准的时刻数 `missed`。每个获准时刻须对应一张输出或一条 `skipped`。后者计入 `no_packet`。每条检查的 `early_ms` 表示距离下次允许尝试还差多少毫秒，到期后为 0。编码器可能缓存图像，仍按 `ready_us` 估算发送。该测试不代表真实桌面的输入频率。

`--qp43-audit` 只核对窗口内依次输出的 QP 51 关键帧、QP 51 细化帧和 QP 43 细化帧。中间换参考帧或插入其他输出均不沿用。QP 43 的 `qp43_audit` 以关键帧的 200% 作比较，`error_bytes` 为预测减实测。原队列包含首张细化帧，`queue_ms` 为 QP 43 可用后还需等待的时间，`available_bytes` 为从实际可发送时刻到截止时刻的整字节容量，`shortfall_bytes` 为实测超出该容量的字节数。`text_gain` 是这两张细化帧的解码文字分数差。该选项不改变发送队列和客户端选帧。

用 `--qp51-audit` 检查首张细化的实际收益。仅在停滚关键帧及紧随的首张窗口内细化帧均为 QP 51 时，`qp51_audit` 才有值。记录该帧字节、是否按时、相对关键帧的文字分数变化，以及下一张细化帧的时刻、QP、字节和是否按时。中途再请求关键帧或进入窗口外时，下一张的字段为 `null`。该项与 `--qp43-audit` 可合用。省略首张后，后续参考图像和码控状态都会改变。必须在编码前跳过并重跑相同输入才能比较收益，不能从日志中直接删帧。

用 `--check-h264-stop-origin` 单独检查起点延迟。满屏和半屏各测正常停滚和第 5 秒再请求。用同一个单调时钟模拟 `STOPACK` 后等待 1,000 ms 发出请求，再等 500 ms 调用客户端的一次性取用逻辑。`STOP_ORIGIN` 记录两次实际读数，相对模拟的 `STOPACK`。输入计划与 `ready_us` 仍从取走请求时计起。该等待由测试指定，不能代表真实桌面上的检测耗时分布。

```sh
./mac_host_codec_test --check-h264-stop-origin > origin.log
python3 -B tests/h264_stop_budget.py origin.log --kbps 354 --require-origin --send-window --text-floor 0.85
```

估算器自动按每组 `STOP_ORIGIN input_ms` 平移发送时间线。`--require-origin` 要求每组都有这条记录，缺失、重复、倒序和过期都会使检查失败。带实测时间戳的日志不能同时传入 `--offset-ms`。再次请求不会重置停滚起点，排队和编码回调时间照常计入。

[离线估算](../tests/h264_stop_budget.py)逐组读取完整的 `STOP_BEGIN` 至 `STOP_END`。假设视频净载荷以 `--kbps` 指定的恒定速率先入先出。每帧在编码结果可用且前帧发完后才能开始发送，关键帧也占用队列。没有起点记录时可用 `--offset-ms` 指定假设延迟，默认 0。`finish_ms` 是该帧的预计发完时刻，`last_serialized_text` 是截止时刻前发完的最后一帧的文字分数，未发完任何帧时为 `null`。截止时刻默认 10,000 ms，可用 `--deadline-ms` 修改。默认排除窗口外的帧，`--include-tail` 要求日志含扩展对照。

输入速率需单独假设，不能把编码分配直接当成实测吞吐量。该模型不含封包开销、重传、网络延迟或 Viewer 绘制。真实首传、排队及第 10 秒画面需另行验证。

**用 Host 首传计数复核单张细化预算。** [离线工具](../tests/h264_send_budget.py)接受 Host 日志、`video_samples.jsonl` 或诊断 ZIP。输入时刻和截止时刻都用 Host 的 `elapsed_ms`，需先对齐停滚起点。示例在 30,000 ms 停滚，36,550 ms 准备下一帧，40,000 ms 截止。当前编码分配 354 kbit/s 和预留 150 ms 均为试验假设。若最新采样之后还产生了视频净载荷，用 `--pending-bytes` 加入，排除正在估算的这一张。

```sh
python3 -B tests/test_h264_send_budget.py
python3 -B tests/h264_send_budget.py host.log --at-ms 36550 --deadline-ms 40000 \
    --allocation-kbps 354 --reserve-ms 150 --pending-bytes 0
```

工具只用决策前已经结束的采样。`primary_bytes` 已扣除重传。按最近最多三个连续区间逐段累计编码字节减首传字节，每段余额下限为零，得到可能尚未发出的字节。仅当最新区间首尾余额均超过 2,048 字节，才用该区间首传速率压低分配。其余情况沿用分配。剩余时间扣除预留后换算字节，再减采样末余额和新产生的字节，得到 `budget_bytes`。不会提前抵扣采样之后可能已经发掉的字节。

只比较单路 H.264，要求采样间距 500～1,500 ms，最新样本距输入不超过 1,250 ms。断档、切换路由或编码器、改变分辨率和跨自适应周期均重新计数。缺数据、过期或估计仍有积压但区间完全空闲时，预算为 `null`，与预算耗尽的 0 分开。字节差会受分包、丢弃和采样时刻影响，只作排队估算。首传不能证明对端已收到或绘制。所有阈值仅用于离线比较。

**核对已发包的等待和旧包清理。** Host 的本机 `VIDEO_SAMPLE` 可以包含同一区间内的 `rtp_packets_sent` 和 `rtp_send_delay_us`。后者是已发 RTP 包在 WebRTC 发送队列中累计等待的微秒数。两项均包含重传，不要拿首传字节当分母。任一路缺项或回退时舍弃本区间的等待统计，保留有效的字节计数。用 [回放工具](../tests/replay_video.py)读取每包平均值 `rtp_mean_delay_us`。没有发包或旧日志没有这两项时均值为空。等待只计到最近一次队列更新时间，发出最后一包后也可能读到较大的均值。

在对应 Chromium 源码根的 Linux 测试构建目录编译并运行 [video_pacer_test](../tests/video_pacer_test.cc)。下面假设 `OUT` 已指向包含测试目标的 GN 输出目录。

```sh
third_party/ninja/ninja -C "$OUT" video_pacer_test video_rate_replay_test diagnostics_test
"$OUT/video_pacer_test"
"$OUT/video_rate_replay_test"
"$OUT/diagnostics_test"
```

测试用模拟时钟驱动当前基线的 WebRTC 调度器。每 500 ms 读取一次队列，第一秒读数后再加一帧，第二秒读数后调整速率。`sent`、`delay_us`、`elapsed_us` 分别是区间发包数、WebRTC 记录的累计等待、独立逐包计时之和。`queued` 是当前包数，`oldest_ms` 是最老包的年龄，`removed` 是累计移除包数。检查累计发送、移除和剩余之和等于累计入队量。138 同测默认和开启关键帧清理的配置，159 只测默认行为。

同一程序的 `RESUME` 用例单独验证可选细化与后续增量帧的依赖。先排入 96 个视频包，1 秒后追加两个依赖包。测试队列初始上限为 385 kbit/s，若普通增量已经到达、静止帧已排队至少 350 ms 且原生发包速率始终不低于 1,300 kbit/s，允许提高至 650 kbit/s。降速后本帧不再提高。核对第一个新包之前已发送全部 96 个参考包，并比较 `wait_ms`。另测原帧结束、3 秒到期、换流和关键帧取消。混入音频和重传时先退出试验，检查 `MIXED` 记录的两个包都先于新视频出队。模拟队列中调整的是测试实例的速率，客户端没有启用此发包策略。

同一程序的 `CheckFeedback` 回放两条 480 kbit/s 轨迹。独立中继试验按媒体 SSRC、RTP 时间戳和实际发出的首传序号关联反馈，每帧重置 `H264PacingFeedback`，排除填充、音频、重传和重复报告。只比较接收跨度与发送跨度之差，两个时钟的起点可以不同。样本发送跨度至少 100 ms，最近一包距发送不超过 150 ms 才允许试探。跨度差达到 20 ms 或反馈显示首传丢包时，本帧不再放宽。缺样、过期和时间倒退不能授权提速。分别核对放宽至降档的时间、旧帧发完时间和新画面首次可见时间。

`AUDIO_TRAIN` 在 216、238 kbit/s 的模拟时钟下各排入 26 个 1,000 字节视频包，每 20 ms 加一个 467 字节音频包，205 ms 加一个 1,000 字节重传包。只在测试中切换音频计费，对比 `reference_ms` 和 `retry_ms`，检查音频准时出队、重传先于最后一个视频包、队列最终清空。客户端保持原生音频计费。

中继并发复测使用独立的 Host、Viewer 虚拟音频设备，在 Host 注入 48 kHz 双声道 997 Hz 测试音，检查 Viewer 解码播放后的同频幅度。交叉运行无干扰、仅音频、仅丢包和两者并发四组。仅在专用中继定点丢弃一个已标记帧的首传视频包，按原始 SSRC、时间戳和序号核对缺包反馈，再用 RTX 携带的原序号和时间戳匹配重传，用 RTX 自身的 SSRC 和序号核对接收反馈。WebRTC 可以根据传输反馈提前重传，不能只看 `nack_delta`。静止场景取第 10 秒文字 SSIM，恢复场景从计划变化时刻计至 Viewer 新画面可见。另记中继队列触及阈值的次数和音频连续低幅度时长。

单张预算回放同时给出 `queue_if_flushed_bytes`，便于比较新关键帧清理旧包的假设。区间里只有一帧时按其字节减首传估算，混有多帧而顺序未知时按最乐观的零余额起算。默认预算仍使用 `queue_end_bytes`。`window_expired_bytes` 单列本次三段窗口移动造成的余额减少。两项都不能证明实际丢弃或送达。

另加 `--release-on-drain` 可试算恢复到当前分配。要求连续两段首尾都有积压，首传均为正，后一段速率至少回升 15%，且该段待发量减少超过 2,048 字节。两段均排除关键帧、重传、NACK、PLI、清理假设改变余额，以及窗口移动使余额减少超过 2,048 字节的情况。仅在确实提高预算速率时输出 `reason=draining`，仍扣待发量。此开关只供离线对照。

**复核跳过的候选。** 在同一命令上追加 `--retry-ms`，输入准备再次尝试时的 Host 时刻。例中首次决策为 36,550 ms，复核为 37,100 ms，间隔至少 550 ms，复核必须早于截止时刻。单独核对原始停滚输入后 8 秒内是否仍有静止输入。工具不延长客户端的细化窗口。

```sh
python3 -B tests/h264_send_budget.py host.log --at-ms 36550 --retry-ms 37100 \
    --deadline-ms 40000 --allocation-kbps 354 --reserve-ms 150
```

原决定保留在顶层，`retry` 单列复核结果。要求首次有可信的持续积压、`--pending-bytes` 为零，复核前至少完成一个新的连续采样。出现新编码输出、丢包反馈、重传、未解释的断档或路由和编码器变化时，不沿用之前的估算。若待发量仍大于 2,048 字节却没有新的首传字节，也不推算。缺乏复核依据时 `retry.budget_bytes` 为 `null`，可用容量不足时为 0。

复核从首次余额逐段扣除实测首传，不用滑动窗口重新推算起点。若仍有明显积压且首传变慢，则进一步降低速率上限。计入等待重试花掉的时间，仍保留编码和传输余量。不能与 `--release-on-drain` 合用。只读本机日志，不发起网络请求。使用正常一秒采样日志时，两次决策之间可能没有新报告。额外查询的试验记录要先核实报告时间戳确实推进，并对齐为连续区间，不能将重叠差值直接插入原日志。

**估算还能承受多大的吞吐下降。** 追加 `--candidate-bytes` 指定本次输入按实际 QP 预测的净载荷。如果同时给出 `--retry-ms`，预测只用于重试。用 `--drop-percent` 假设从该输入到发送截止前，原有速率上限立即下降指定的整数百分比。下面以停滚后第 10 秒为采样点，给编码和送达留出 500 ms，试算 10% 降幅。

```sh
python3 -B tests/h264_send_budget.py host.log --at-ms 36550 --retry-ms 37100 \
    --deadline-ms 40000 --reserve-ms 500 --allocation-kbps 354 \
    --candidate-bytes 101799 --drop-percent 10
```

`headroom` 位于本次决策下，缺少有效采样时为 `null`。剩余时间内需要发完待发量和候选帧，所需最低速率 `minimum_bps` 向上取整。可承受的最大降幅 `margin_permille` 以千分数向下取整，负数表示原速率已不足，时间或速率为零时无比例可算。降速后先扣待发量，`budget_after_drop` 是余下字节，`fits_after_drop` 表示候选是否放得下。该试算不改变原预算。

普通日志的 `primary_bytes` 仍可能包含带载荷的填充包。仅有聚合计数时无法精确扣除，不按包长或载荷类型编号猜测。上述计算采用净载荷口径，未另计封装、中继等待和 Viewer 绘制成本，不能单独证明第 10 秒达标。

重新尝试前需再次核对刷新资格、HRD 缓冲、最终 QP 和帧大小。对照[码控测试](../tests/adaptive_video_test.cc)中的 `CheckRefinementRetry`，区分已进入编码器但未提交硬件的尝试和没有新输入的情况。两者对平滑分配的影响不同。预算增加不保证下次会产生同样大小的帧。

再次请求关键帧的组会输出 `repeat_key`，正常停滚组该项为 `null`。原有测试在第 5 秒再次请求。更改请求时刻的试验程序可在 `STOP_BEGIN` 行尾追加 `repeat_ms=6100` 等字段，以毫秒为单位。仅 `late=1` 可指定 1～8,000 的整数，第二张关键帧的输入时刻必须与声明一致。省略时仍校验第 5 秒。对照时保持净载荷速率和起点偏移一致。建议交替运行多次，单列编码器刚初始化时的首组。

| 字段 | 含义 |
| --- | --- |
| `refinement_bytes_before`、`refinement_bytes_after` | 再次请求前、后的细化帧字节总数。均不含关键帧和 8 秒窗口外的测试帧。 |
| `queue_ms`、`finish_ms` | 第二张关键帧编码完成后等待前帧发完的时间，以及它自身预计发完的时刻。等待时间来自净载荷排队模型，不能用来推断编码器缓冲区占用。 |
| `first_refinement_ms`、`first_refinement_finish_ms` | 第二张关键帧之后，首张有编码输出的细化帧的计划输入时刻和预计发完时刻。窗口内没有输出时两项均为 `null`。 |

计划输入时刻从测试开始计时，预计发完时刻计入 `--offset-ms`。即使使用 `--include-tail`，`repeat_key` 也只统计客户端调度窗口内的帧。判断文字是否改善时，另查对应帧的 `text` 与 `last_serialized_text`。

[离线估算](../tests/h264_stop_budget.py)支持分别或同时加 `--qp45-audit` 和 `--qp46-audit`。只核对 QP 51 关键帧后第一张实际输出的细化帧，要求它在 8 秒输入窗口内，且 QP 与选项一致。按紧邻关键帧字节数的 135% 或 125% 向上取整，输出 `qp45_audit` 或 `qp46_audit`。`error_bytes` 为预测减实测，负值表示低估。保留原回调和前帧队列，比较 `predicted_finish_ms`、`predicted_on_time` 与 `finish_ms`、`on_time`。预测不会改变后面的队列。

连续停滚每对的第二轮若有相同恢复分配、关键帧位置和 QP 组合，再附加 `history` 对照。用本轮关键帧字节乘以上轮首张细化与相应关键帧的大小比，向上取整。不跨页面对、首次与再次请求或不同 QP 借用记录。缺少匹配输出时省略 `history`。已跳过的帧没有实测大小，仍需另做允许该帧编码的匹配对照才能判断是否误跳。

用 `--refinement-budget-bytes` 对每组已编码的细化帧核对整轮字节数。例如按 105,000 字节检查上面的 `stop.log`。

```sh
python3 -B tests/h264_stop_budget.py stop.log --kbps 354 --refinement-budget-bytes 105000
```

`refinement_budget` 给出指定额度 `limit_bytes`、实际用量 `used_bytes`、超出量 `over_bytes` 和首次超额的帧输入时刻 `first_over_ms`。刚好用完不算超额，未超额时该时刻为 `null`。从停滚替换关键帧开始累计 8 秒内的细化帧，第二张关键帧不重置额度。两张关键帧和窗口外的测试帧不计入用量。即使预计发完时间超过采样截止时间，窗口内的编码字节也照计。

该选项仅核对日志，不会重新选 QP 或删除帧。比较候选策略时须分别采集硬编日志，核对正常停滚和再次请求两组的实际字节、文字分数和预计发完时间。改变任意一张参考帧都可能影响之后的编码结果。

用 `--send-window` 估算发送全部窗口内帧所需的最低恒定净载荷速率。可同时检查细化额度和发送余量。

```sh
python3 -B tests/h264_stop_budget.py stop.log --kbps 354 --deadline-ms 9500 --send-window
```

`send_window` 分别列出关键帧的 `key_bytes`、细化帧的 `refinement_bytes` 和合计 `total_bytes`。即使启用 `--include-tail`，这三项以及下列两项都排除窗口外的测试帧。

- `slack_ms` 是截止时刻减去最后一帧预计发完的时刻。负值表示超时。
- `min_kbps` 是发完这些帧所需的最低整数 kbit/s。对每帧，从它就绪到截止时刻须能发完它和所有后续帧。取各帧所需速率的最大值并向上取整，避免把帧就绪前的空闲时间算作可用带宽。若有帧到截止时刻才就绪或更晚，结果为 `null`。

只对按实时间隔采集的日志估算发送时间。两项都计入 `--offset-ms`。只发出关键帧的组可能有大量余量，仍须核对是否有细化输出和解码后的文字分数。

比较不同细化时机时，可用 `--text-floor` 指定 0～1 的文字 SSIM 阈值，检查末帧改善是否推迟了首次达标。以下示例用 0.85 做对照。

```sh
python3 -B tests/h264_stop_budget.py stop.log --kbps 354 --send-window --text-floor 0.85
```

`text_quality` 假设每帧从预计发完开始保留其文字分数，直到下一帧发完或截止时刻。窗口外的测试帧始终排除。首帧发完前的时间不计入达标时长。

- `first_finish_ms` 为首次达到阈值的预计发完时刻。
- `after_repeat_finish_ms` 从第二张关键帧本身起重新查找，使用相同的时间原点。没有再次请求时为 `null`。两项在各自范围内没有按时达标的帧时均为 `null`。
- `at_or_above_ms` 为达标时长之和。再次请求或后续帧使分数下降时，低于阈值的时间不计入。刚好在截止时刻达标的帧仅记录时刻，贡献时长为零。

这些结果仅描述恒定净载荷下已发完的编码图像。验证 Viewer 画质仍须按实际绘制时刻采样。

`--check-h264-stop-rates` 通过客户端编码器选择入口测试满屏文字，第 5 秒再次请求关键帧，第 6 秒起分别分配 486、600、1000 kbit/s。核对硬件 VEA 路径和外部码率控制。日志的 `recovery_kbps`（来自 `STOP_BEGIN` 的 `kbps`，旧日志按 354 读取）表示编码器输入分配。下列两次估算分别把所有组的净载荷速率固定在 486 和 600 kbit/s。码率组只采集窗口内的帧，不能对含这些组的日志使用 `--include-tail`。

```sh
./mac_host_codec_test --check-h264-stop-rates > rates.log
python3 -B tests/h264_stop_budget.py rates.log --kbps 486
python3 -B tests/h264_stop_budget.py rates.log --kbps 600 --offset-ms 1000
```

macOS 外部码率控制下，停滚后再次请求的关键帧经 WebRTC 接受、有有效 QP 和字节数时，对同一静止画面的可选细化计算预算。普通停滚只在停滚关键帧和首张已接受的细化都是 QP 51、且有可信的持续积压时，给下一张可改善画质的细化帧应用发送预算。关键帧和真实像素变化不走复核。

**先按当前输入选帧。** 起点仍为停滚替换关键帧，8 秒后停止尝试。以 9.5 秒为发完目标，为第 10 秒采样预留 500 ms。取剩余时间和 3,000 ms 中的较短者，乘平滑后的编码分配（最多 2,000 kbit/s），除以 8 得到估计字节数。以本次预测所用的关键帧大小为基准，按 350%、250%、225%、200%、150%、135%、125% 依次估算 QP 下限 36、41、42、43、44、45、46 的开销。这些比例来自 Intel Mac 合成文字试验。按当前静帧策略选择能容纳的最细一档，要求缓冲已空、QP 改善且不超过 46。

**只复核有机会放下的候选。** 用最近三个常规区间估算首传积压，要求最新区间首尾的估计余额都超过 2,048 字节，首传为正，计数连续，排除重传、NACK、PLI、关键帧清理歧义和显著的窗口过期。常规读数最多沿用 1,250 ms，其后不能有新增编码输出。以分配和实测首传中较低的速率计算容量，再扣除待发量。先尝试 QP 46 或更细的档位。若因积压放不下，且 550 ms 后排空仍有望选到这些档位，优先保留一次复核。码控丢帧、缓冲未空或无可改善的 QP 都不触发统计复核。

**接近排空时只提前一次。** 再次请求的关键帧获准后，若码控已允许编码、缓冲占用为 1%～10%，且试算排空后能容纳候选，允许用同一参考的下一张静止输入提前检查。沿用原速率上限并重新计算 QP、积压和时间。没有输入就不唤醒编码器。运动、关键帧、细化关闭或路由与编码器变化取消机会。提前检查不触发首传补查，已有首传复核也不再提前。未出帧时保留原 550 ms 调度，成功后从本次输入重新计时。

**仅在完整细化不可用时尝试小帧。** 无需补查或已取得有效复核读数时，若仍放不下 QP 46 或更细的档位，仅对再次请求的 QP 51 关键帧后的第一张细化尝试 QP 47、48。用剩余时间和 1,200 ms 中的较短者计算容量，先扣待发量，再分别按关键帧的 55%、35% 估算。码控要求更粗的 QP 时不能强行提高画质。两档都放不下就跳过。任一小帧被接受后，结束本参考的细化。比例用于估算，实际传输耗时和文字质量须在 Viewer 另验。

**一次复核最多补查一次。** 距跳过 420～500 ms 有常规查询时直接用它。若常规查询在 500～580 ms，补查提前到它前面 80 ms。其余情况目标为跳过后 500 ms。定时器触发时避开正在采样或相距不足 60 ms 的常规查询。核对 WebRTC 报告时间戳和累计计数，补查只更新本次候选，不推进常规区间、不改变自适应策略。只扣除实际增加的首传字节。保留原限速，仍积压且首传变慢时进一步收紧。

下一次获准的静止输入重新运行码控，按当时的缓冲、分配、剩余时间和实际候选 QP 重新选档。缺少新读数、参考画面变化、路由或编码器切换、重传或计数回退都不能放行旧候选。没有下一次输入就不补帧。用 `video_rate_replay_test` 检查上述分支及常规区间隔离，用 `adaptive_video_test` 检查刷新资格与间隔。

在 Intel Mac 运行无界面硬编对照。第 5 秒再次请求关键帧，第 6 秒起分配 1,000 kbit/s。在 6.55 秒注入 360 kbit/s 的合成首传积压，复核时依次模拟新增首传 35,000、26,000、21,000、15,000 字节。核对四组 `STOP_RECHECK` 的 `allowed` 依次为 1、1、1、0。前三组在 7.10 秒分别请求 QP 46、47、48 并完成解码，后面不得追加大帧。另用 `--check-h264-stop-early` 在 6.491 秒后按 33 ms 间隔输入静止画面。核对 `STOP_EARLY` 的输入时刻、速率上限和随后独立解码输出。因硬编时序波动，`STOP_EARLY_END checks=0` 只能记录为未命中，不能计为提前成功。码控、编码及解码使用实际程序，网络计数与复核时刻由测试注入。此用例依赖该平台的关键帧大小，不能证明真实中继上的到达时间。

```sh
./mac_host_codec_test --check-h264-stop-early --check-h264-stop-recheck
```

本地诊断的 `h264_recheck_requested`、`h264_recheck_polled`、`h264_recheck_allowed` 分别累计进入复核、实际补查和重新选档放行的次数。常规报告也能完成复核，放行次数可以超过补查次数。这三项不发送给对端。

`h264_budget_skipped` 统计预算检查额外跳过的可选帧，已包含在 `h264_refine_skipped` 中。`h264_budget_limited` 统计为限制大小而调高请求 QP 的次数。无界面测试按组输出 `STOP_BUDGET skipped=… limited=…`，旧日志的两项值为 `null`。这些计数均不能证明帧已发出或显示。

#### 编码前的并发预算回放

`python3 -B tests/h264_preencode_budget.py trials.jsonl` 每行回放一次替换 QP 51 关键帧后的首张可选细化。用 `python3 -B tests/test_h264_preencode_budget.py` 做独立回归。工具只比较 QP 46、47、48 和跳过。它需要独立采集的首传和音频计数，普通诊断包缺少这些字段。

- 每行 JSON 包含从停滚算起的实际输入时刻 `at_ms`、原视频上限 `allocation_kbps`、替换关键帧大小 `key_bytes`、可选 `still_qp`（默认 46）和按时间排列的 `reports`。在码控允许、缓冲已空且参考未变时使用。复核时上限取原上限与本次分配的较小值。
- 第一份报告取无旧积压的关键帧前基线，后续只允许新增这一张关键帧。每份报告给出同一单调时钟的 `request_ms` 和 `seen_ms`、报告自身的 `stamp_us`、标识路径、编码器和流集合的 `epoch` 及共享带宽估计 `available_bps`。报告自身时间只用来核对顺序。忽略输入后才返回的报告。
- 累计计数为 `encoded_bytes`、`frames`、`keys`、排除重传和填充的 `primary_bytes`、视频重传载荷 `retry_bytes` 及音频载荷加 RTP 头的 `audio_bytes`。已确认无音频时才填零。不要将包含重传的总发送字节直接填作首传。
- 同时检查 `state`、持续积压区间的 `busy_kbps`、扣除近期并发流量后的 `residual_kbps`、`queued_bytes` 和最终 `limit_kbps`。只对 `measured` 解释 `qp`，其值为 `null` 表示跳过。完整和部分改善分别最多占 3,000 和 1,200 ms，均不超过距 9.5 秒的剩余时间。检验降档时另跑固定候选对照，分别记录静止清晰度和恢复等待。

以下三组可选字段用于把输入时更新积压和历史大小预测分开复测。省略这些字段时沿用原回放。

- `progress` 给出实际输入时能读到的 `epoch`、`frame`、`at_ms` 和 `primary_bytes`。采集端先按媒体 SSRC、RTP 时间戳和实际出队包类型匹配关键帧，映射到该代次内的编码序号 `frame`（与报告中的累计 `frames` 一致）。字节为该帧从首包开始的首传载荷累计值，排除填充、重传和音频。只更新积压，保留原速率上限。报告回调前的旧值、未来样本、回退计数、超出关键帧大小 2,048 字节以上的计数或身份不符都沿用报告积压。查看 `progress_used`、`reported_queue_bytes` 和 `queued_bytes`。
- `reference` 和 `previous` 描述本轮和紧邻前一轮。两者均给出编码器实例标识 `encoder`、`width`、`height`、连续停滚序号 `wave`、`replacement`、`key_qp` 及相同抽样位置的特征计数 `busy`、`x4`、`y8`。计数分别是非纯色的 4×4 块数、跨 4 列和 8 行边界的明暗跳变数。`previous` 还要给出上轮的 `key_bytes` 和已实际输出的首张细化 `first_qp`、`first_bytes`。不能用本轮未选中的帧补历史。检查 `history_used` 和 `qp46_bytes`。用同一条记录依次不提供可选项、只提供进度、只提供两轮特征、两者都提供，比较选档。
- `consider_wait` 仅在第一次输入设为 `true`。输出 `qp` 是立即提交会选中的档位。`can_defer` 表示试验允许等待一次，需历史匹配、输入时已确认发完关键帧、按再等 550 ms 加 50 ms 抖动仍可容纳 QP 46 和 1,200 字节余量，且不越过 8 秒窗口。恢复操作、换参考或路径变化立即取消。若仍静止，用实际下一次输入重新计算，保留上次速率上限并省略 `consider_wait`。分开记录等待中和提交后恢复操作的结果。

#### H.264 输入时的只读观察

Linux 和 macOS 独立静态链接的 Release 客户端在 Host 的 `--wrd-adaptive-video=observe` 下记录首传进度。Mac 的 `on` 画质专项沿用同一观察器，可以在外部码控实际产生细化时对照预测。默认和显式 `off` 不采样。不要为了收集样本开启额外的关键帧请求、码控或提速。组件构建和 Windows 未接入逐包计数。

1. 两版分别运行 `video_rate_replay_test`、`host_video_test`、`diagnostics_test`、`tests/test_replay_video.py` 和生成检查。用隔离中继的 `--modes default off observe --h264-only` 比较首帧、发送上限和本地 `VIDEO_SAMPLE`，确认 `observe` 的 `adaptive_write` 始终为零。初始关键帧可能早于首份有效统计，若要稳定复现，可用独立测试程序在单一视频流确认后请求关键帧，再保持画面不变。
2. 以周期统计回调和下一次输入为两个采样点，比较 `h264_reported_queue_bytes` 和 `h264_input_queue_bytes`。两者均以 `h264_progress_key_bytes` 减同一关键帧已发出的首传载荷，最小为零。只认发送成功的媒体视频，排除音频、重传和填充。`h264_progress_age_ms` 最多 1,250。一个周期保留最新候选输入，若没有候选才取最新普通静止输入，分别标为 `h264_progress_candidate=1` 和 `0`。帧已发出不代表已到达 Viewer。缺少匹配的首包、流、帧或时间时不要补零。
3. 对已接受的替换 QP 51 参考，比较 `h264_history_key_bytes`、`h264_qp46_bytes` 和 `h264_history_used`。历史匹配与上节回放相同。上一轮没有可用的首张 QP 46 时回到 125% 估算。收到首张静止增量后，用同条记录里的 `h264_first_delta_qp` 和 `h264_first_delta_bytes` 复核，只将实际 QP 46 用作误差样本。预测可能先于实际值单独出现，不要重复计数。没有外部 QP 的普通会话不会生成这组值。
4. 验证换路、编码器重建、多个视频流、重新连接和拒绝发送均不能沿用旧状态。检查本地观察字段随下一次报告清空，不进入对端诊断。字段不含 SSRC、RTP 时间戳、像素及特征计数。
5. 另测已提交帧的操作恢复时，固定同一套码流和音频负载，分开记录提交前跳过、静止第 10 秒文字 SSIM、操作到旧帧尾包、新画面首包和 Viewer 首次显示。对同一参考链验证旧帧尾包先于新增量首包。只把两场都已提交同档细化的情况作配对比较。带宽突降时同时记录计划和实测变化时刻，复核时不能使用尚未返回的反馈。

#### H.264 恢复操作后的复核与退速试验

`video_pacer_test` 的 `CheckDynamicReview` 覆盖单帧复核、反馈过期、丢包、延迟增长和退速后禁止再次提速。用匹配基线的 Linux Release 目标运行。判定器 `tests/h264_pacing_probe.h` 中的 `H264ResumeProbe` 只用于试验。客户端没有这项开关，`observe` 也不会改变发包节奏。

1. 独立发包试验先确认新的运动增量排在已接受的同一条视频参考链之后。以新增量入队为零点，冻结同一路径最近 3,200 ms 的最小有效 ICE RTT（最新样本至多 1,250 ms 前）为 R。F 为最近 7 个有效传输反馈回调间隔的中位数，一批中确认多个包只计一次。间隔超过 250 ms 重新收集。RTT 不在 0～500 ms、间隔不足 7 个、F 小于 10 ms 或最后反馈距今超过 2F，都保留 385 kbit/s。换路、换流、换参考后丢弃本轮状态。
2. 最近确认的细化首传包从发送至今的年龄上限 A = R + F + 25 ms。保持原速，到达 max(100 ms, A + F) 后，在旧帧下一包出队时复核一次。上一张关键帧已确认首传的载荷速率至少 500 kbit/s，旧帧剩余至少 16,000 字节，已确认包发送跨度至少 100 ms，最新确认包的发送时间不早于恢复后 F。按同一 SSRC 和序号匹配成功发送的视频首传。速率分子扣首包，分母取发送和接收跨度中较长的一项。
3. 相对延迟增长取本帧各已确认包相对首个确认包的接收时间差减发送时间差的最大值。增长达到 20 ms、细化开始后有新丢包反馈，或年龄不在 [0, A] 内，都禁止提速。通过后只将这张旧帧后续包的速率上限从 385 放宽到 650 kbit/s。每次出队继续检查这三个风险，任一个出现就从下一段包间隔恢复 385，同帧不再放宽。共享发包器仍按原有预算计费，保留音频和重传调度。
4. 在隔离 TURN/TCP 上交叉改变链路时延与反馈周期。稳定组对比保持原速、固定等待 180 ms 且年龄上限 60 ms、动态复核。突降组另用通过同一复核但提速后保持 650 的对照。记录申请限速、中继实际生效、拥塞反馈到达、退速判定和实际包间隔。提前退速、未提速、未提交细化、不同 QP 需分开。用中继写入前的输出缓冲峰值和 Viewer 新画面等待同时评价。回放更宽的年龄阈值只能比较原轨迹上的触发时机，不能推断改变策略后的实际画面到达时间。

#### H.264 确认过期后的二次提速试验

`video_pacer_test` 的 `CheckResumeRetry` 验证 `H264ResumeRetry`。它是独立试验，上一节的退速规则和客户端行为不变。每张细化帧单独创建实例，仅在因确认包年龄超过 A 而退速的那次出队启动。后续换路、换流、换参考或旧帧结束时清除实例。延迟增长达到 20 ms、新丢包或时间异常均终止本帧试验。

1. 在 Viewer 端暂缓一次传输反馈，实测首次放行、退速、出口限速生效和下一次反馈的时间。以此前自然抖动的记录作参考。对比保持原速、收到对退速至少 F 后所发包的确认即尝试 650 kbit/s，以及按下述复核尝试 480 kbit/s。后者增设相同等待时间但省略吞吐量检查的对照。退速后继续以 385 kbit/s 为上限，保留原有共享预算、音频和 RTX 调度。
2. 按包的发送时刻分成首次提速和退速后两个区间。只使用复核前已收到的反馈，按视频 SSRC、序号和帧身份匹配已成功发出的细化首传。每段确认速率 P 为扣除首包后确认的载荷字节数乘 8，除以发送跨度和接收跨度中较长的一项。时间取毫秒，速率取 kbit/s。同期占用 B 为该段成功发出的音频与 RTX 的 RTP 字节数乘 8 除以该段总时长，向上取整。不得将重传并入首传或把旧包的迟到反馈计入新区间。
3. 只在剩余至少 16,000 字节、已确认退速后至少 F 才发送的包、退速后确认跨度达到 90 ms 时复核一次。确认须仍在 A 内，首次提速确认跨度至少 60 ms，退速后 P 至少 310 kbit/s。令 S 为复核时实际共享发包上限，试算值为 `max(0, min(P₀, min(S, P₀ + B₀) - B₁))`。下标 0 表示首次提速，1 表示退速后。试算值至少 500 才放宽到 480。再次过期、丢包或相对延迟增长达到 20 ms，立即回到 385，同帧不再重试。
4. 分开记录未提交、首次未提速、非年龄退速、复核前终止、实际二次提速和再次退速。按同档、相同限速时机和负载配对比较 Viewer 等待和中继输出缓冲峰值。对额外重复请求核对实际发送和接收的 RTX。比较预算时只用采取不同动作前历史一致的轨迹，单独列出音频、重传以及移动一个音频包对结果的影响。上述门槛只供本地试验。

#### H.264 连续确认窗口与重传突发试验

`video_pacer_test` 的 `CheckWindowRetry` 验证 `H264WindowRetry`。沿用上节的首次提速、确认过期退速、共享预算和单帧生命周期。保留 385、上节单窗口试发 480、本节双窗口试发 480 三组对照。试验程序才接入发包器。

1. 仅在确认过期是唯一退速原因时启动。按发包顺序跟踪本帧已成功发出的首传，未确认字节 U 为其中尚未收到肯定确认的载荷总和，包含退速前仍在途的首传。排除音频、填充、RTX 和仍在队列的包。反馈中出现首传序号空洞、新丢包、相对延迟增长达到 20 ms 或时间异常即终止。未放行前剩余不足 16,000 字节也终止。
2. 以退速为起点，确认的首传发送跨度达到 60 ms 且最新确认包的发送时刻距退速至少 F 时，在下一次旧帧出队记录首段累计值及 U₁。发送跨度再增加至少 60 ms，取累计载荷、发送跨度、接收跨度的差值计算第二段，同时记录 U₂。两段分别取发送和接收跨度的较大值作分母，边界包的载荷只算一次。首次取样时确认须已恢复到 A 内，此后再次过期立即终止。
3. 试验要求 P₁ 至少 300、P₂ 至少 347 kbit/s，且 P₂ 不低于 P₁ 的 97%。U₂ − U₁ 超过 1,200 字节，或超过 600 字节且吞吐下降，均不重开。两次取样都记录确认年龄，以检查反馈批次对 U 的影响。
4. 按实际发出和确认的 RTX 归类。退速后的重传须全部在第一次取样前发出，第二次取样时已逐包确认，且距末次发送至少 `max(F, 100 ms)`。满足时才从上节退速后占用 B₁ 中排除这次突发，保留全部音频、原共享上限、首次提速占用 B₀ 和其他预算检查。仍有在途、静默不足或两次取样间又有重传就终止。放行后继续逐包检查，新增 RTX 也立即退回 385，本帧不再重试。
5. 隔离中继上交叉改变实际限速时刻、反馈周期和恢复操作时间。用已收到的包触发额外重传，分别覆盖单包、连续两包、间隔两包、持续四包。核对请求、实际发出、肯定反馈三个时间，不能用请求次数推定占用。中继限速日志只在验收时对齐。对照组按方向、场景、QP 和实际退速原因配对。逐项去掉门槛的回放限于第二次取样前未提前重开的轨迹，只报告判定变化。

#### H.264 两段确认的收发跨度差试验

`video_pacer_test` 的 `CheckWindowSpan` 验证 `H264WindowRetry::SpanPolicy::kNoExpansion`。默认的 `kIgnore` 保留上一节双窗口对照。两种策略均只用于独立试验。

1. 先固定比较条件和计划，再采集独立会话。三组分别在退速后保持 385、按上节双窗口试发、额外检查收发跨度后试发。两种试发上限均为 480 kbit/s。每场用同一份首传确认、反馈和占用统计并行计算两种双窗口判定，只按该场所选方案发包。
2. 第二次取样时，对退速后连续确认的同一帧首传，取第一包、第一段末包、第二段末包。用原始反馈微秒时间戳计算 `D = (末包接收 − 首包接收) − (末包发送 − 首包发送)`。按发送顺序选端点，分别计算两段并核对和为 D。只对各自时钟作差，不能用 Host 收到反馈的时刻代替接收时间，不能先将两段跨度分别取整。
3. 主试验在原有全部门槛满足后要求 D ≤ 0，精确差值缺失或为正则本帧不再尝试。第一段增长、第二段完全恢复允许通过。放行后仍按原规则逐包退速，后续 D 不作为新的退速条件。单测覆盖两段相抵、正负边界、同毫秒内正差、缺测和再次重传。
4. 改变 RTT、反馈间隔、额外传输抖动、限速时机和 RTX 请求。按中继日志区分限速在首包前、第一段内、第二段内或末包后生效。只在实际执行原双窗口并提速的记录上，数出新条件会挡住的再次退速和维持至帧尾的次数。保持原速或被拒的轨迹仅用于比较放行判定。
5. 按方向、QP、限速计划、负载和实际退速原因匹配完整三组。报告真实重开、再次退速原因、Viewer 等待和中继缓冲峰值。另回放 1、2、5 ms 容差。将任一端点向内移一包仅用于检查符号敏感性，不能据此推断改变策略后的等待。单列未提交、首次未提速、非年龄退速和未取齐窗口。

#### H.264 首尾三包中位数与延迟余量试验

`video_pacer_test` 的 `CheckWindowMedian` 验证 `H264WindowRetry::SpanPolicy::kMedianWithReserve`。沿用前两节的确认过期退速、双窗口及逐包保护。设置三组独立试验，分别执行原双窗口、单端点 D ≤ 0、首尾中位数与余量组合。三组都记录同一条轨迹在第二次复核时的三种判定，只有指定方案实际改变发包节奏。

1. 在第二次取样时按发送顺序取退速后连续确认的同帧首传，至少 6 包。以首包为原点，对每包计算 `dᵢ = (Rᵢ − R₀) − (Sᵢ − S₀)`，R 取反馈中的包接收时间，S 取实际发送时间。原始时间戳用微秒，两个时钟各自作差。M 为末三包 d 的中位数减首三包 d 的中位数。两组三包不能重叠。缺测则不再试发。
2. 计算截至复核时已确认的整张细化帧从帧首包起的相对延迟增长峰值 G，包含退速前的包。延迟余量 H = 20 ms − G。仅当原双窗口放行、M ≤ 1 ms 且 H ≥ 5 ms + max(0, M) 时试发 480 kbit/s。正增长消耗余量，负增长不能抵销已有峰值。上述 1 和 5 ms 为预先选择的试验参数。重开后继续按原规则逐包检查，触及 20 ms、确认再次过期、丢包或新增 RTX 则回到 385。
3. 在隔离中继上改变恢复时机、RTT、反馈周期、额外路径抖动及重传。按方向、QP、计划条件、重复编号和实际退速原因匹配三组。分开列出提速、维持到帧尾、确认过期再退、延迟增长再退和 Viewer 等待。按原双窗口已实际提速的轨迹回放新增条件，统计能挡住的再退和会损失的成功提速。对未实际提速的候选只比较放行判定。
4. 分别去掉中位数限制和余量检查，另对比 0、1 ms 相同容差下单包与三包的端点敏感性。每次只将首包或末包向内移一包，冻结原 G 和其他门槛，移除后仍须有两组不重叠的样本。另查峰值在退速时是否已知，区分先前的短时增长和复核期间仍在累积的延迟。所有回放只使用当时已知信息。

#### H.264 历史峰值与动态释放余量试验

`video_pacer_test` 的 `CheckWindowRelease` 验证 `H264WindowRetry::SpanPolicy::kReleaseRecovered`。本节只在测试程序中尝试放宽二次提速条件。确认过期以外的首次退速不重开。

1. 按上节方法保留原双窗口和固定余量两组对照。动态组在第一段取齐时记录整帧相对延迟增长峰值 G₁，第二段取齐时记录 G₂。两次都只用当时已收到的肯定确认。M 仍取退速后连续首传的末三包和首三包之中位数差。另算末三包相对**整帧首包**的增长最大值 T，负值按零计。不能用退速后首包作 T 的原点。
2. 原双窗口放行且固定余量足够时沿用上节规则。仅当固定余量不足、G₂ = G₁、M ≤ 0 且 T ≤ 15 ms 时，免除这一次额外的 5 ms 预留。缺少末三包数据不能豁免。确认年龄、首传吞吐量、未确认字节、剩余载荷、音频与 RTX 条件全部保留。满足条件后从 385 试发至 480 kbit/s。
3. 逐包优先检查整帧峰值。任何复核首次看到 G ≥ 20 ms 就返回 385，本帧不再试发。末三包恢复不能清空峰值。单测检查 15,000 与 15,001 µs、19,999 与 20,000 µs、上升 1 µs、过期、未确认重传与退出后锁定。回放按发送顺序从原始反馈重算 G、M、T，核对首次触限及此后每次决策。
4. 三组独立会话按方向、实际 QP、出口、反馈计划、负载、重复编号和仅确认过期退速配对。单列固定组会拒绝而动态组会放行的候选，区分动态组实际试发、原双窗口已知结果和固定组未试发。分别报告维持到帧尾、确认再次过期、增长触限、Viewer 等待与中继队列峰值。
5. 另用专用测试中继短暂停顿，核对目标首传的时间戳、序号、实际等待和肯定反馈。按预设分组在二次提速后追加一次停顿，检查触限反馈到达后首次发包复核及同帧余下判定。分别统计未追加干扰和追加干扰的结果，不与三组对照合并推断收益。

#### H.264 短暂确认过期后的一次出队复核

`video_pacer_test` 的 `CheckDequeueReview` 验证测试专用的 `H264DequeueReview`。只观察上一节动态规则已经让旧细化帧从 385 恢复到 480 kbit/s 后的确认过期。每帧单独创建实例，紧跟每次 `H264WindowRetry::Ceiling` 调用 `Observe`。仍由原判定器控制发包，观察器不写入速率。

1. 首次进入 480 时保存累计确认和未确认字节。确认年龄超过上限 A 的当次就退回 385。仅超限 1～20 ms、仍有至少 16,000 字节，且没有丢包、确认缺口、新增或未确认 RTX、整帧增长触限等情况时，记录过期快照。20 ms 的超龄范围是试验参数，独立于整帧增长的 20 ms 硬退速条件。
2. 只在同一旧帧的**下一次出队**检查一次。两次出队时间必须递增且间隔不超过反馈周期 F。即使尚无反馈也消耗这次机会。要求确认年龄回到 A 以内，最新肯定确认的首传发送时间、累计有效载荷和发送跨度都前进。未确认首传字节较过期时减少，且至多比进入 480 时多 1,200 字节。剩余载荷较过期时减少且仍有至少 16,000 字节。
3. 复核时整帧峰值须与过期快照相等且低于 20 ms。沿用上一节的两个时间原点，末三包相对帧首最大增长 T ≤ 15 ms，退速后确认前缀的首尾三包中位数差 M ≤ 1 ms。若 M 为正，还要满足整帧峰值加 M ≤ 15 ms。任何一项缺测、保护触发、数据回退都不记录候选。
4. 从进入 480 时的累计确认前缀算起，要求新增发送跨度至少 60 ms、接收跨度为正，新增首传字节乘 8 除以两种新增跨度中较大者至少为 347 kbit/s。按原共享上限、首次提速实测吞吐和最新累计音频占用重算可用预算，至少为 500 kbit/s。仅沿用入场时已结清的 RTX 突发豁免。
5. 分开观察自然反馈、短时或较长的额外反馈暂停及中继排队。核对实际触发时间、限速发生在复核前还是复核后、确认到达和出队次序。用原始反馈按序重算，再与两版观察器逐次比对。候选当次及之后全部保持 385，单列后续再次过期或触限。不能把这些轨迹当作恢复 480 后的成败或等待收益。

#### H.264 提速阶段连续确认与包龄余量试验

`video_pacer_test` 的 `CheckBoostWindow` 验证 `H264BoostWindow::Measure` 和 `H264DequeueReview::Measurement::kBoostOnly`。对上一节的同一次出队分别回放原观察器和这个选项。保留过期原因、确认推进、峰值、末三包、中位数、剩余字节、丢包和 RTX 保护。复核时两者都只给出候选标记，实际仍按 385 kbit/s 发送。

1. 以同一帧实际成功发出的首传为准，按出队顺序列出本轮上限为 480 kbit/s 的全部视频包，包括未确认尾部。按媒体 SSRC 和 RTP 序号关联复核前的首次肯定反馈。排除填充、音频、RTX、提速前的包和过期时已退回 385 的包。至少从第一包起连续确认三包，前缀之后只允许未确认包。发送时刻须严格递增，接收时刻不可倒退，末包发送时间按毫秒计须晚于过期时已确认的最新首传。
2. 从上述连续确认的首包到末包，分别在两端时钟内算跨度。发送跨度至少 40,000 μs，接收跨度为正。有效吞吐量取去掉首包的首传载荷字节乘 8,000，除以两个微秒跨度中的较大值，向下取整后至少 347 kbit/s。以约 20 ms 的间隔发送三包，首尾相隔约 40 ms。另按首次提速实测容量、共享上限和整段并发占用核算预算，仍须至少 500 kbit/s。该选项不使用跨阶段的确认增量测速或累计 310 kbit/s 门槛。
3. 480 阶段未确认载荷最多 1,200 字节，且不得超过整张旧帧的未确认首传。后者最多 2,400 字节，仍须较过期时减少，且至多比进入 480 时增加 1,200 字节。
4. 在发送端时钟上，复核时刻为 t，末个连续确认包的发送时刻为 S，首次确认该包的反馈批次到达时刻为 B。沿用已确定的周期 F 和包龄上限 A。要求 `0 ≤ t − B < F` 且包龄 `t − S` 未超限。估算还需等待 `F − (t − B)`，从 A 扣除当前包龄和这段等待，余量至少 10 ms。重复反馈和其他流量不刷新 B。10 ms 约为半个提速包间隔，留作试验参数。
5. 复核后分开记录下一批反馈、下一次实际推进旧帧确认的反馈及各自与预计时刻的差。主指标为复核后两个 F 内是否在后续出队观察到包龄再次超过 A。另查下一次推进之前、旧帧结束前的过期及整帧增长达到 20 ms 的情况。实际反馈到达时余量为负时，若超龄期间没有出队，可能观察不到过期。未来反馈、干预时间和中继限速记录只用于统计结果。

#### H.264 按剩余包龄限包和反馈到期退速试验

`video_pacer_test` 的 `CheckBoostAllowance` 验证测试专用的 `H264BoostAllowance`。仅在上一节的 `kBoostOnly` 复核选中时，为这一张旧帧新建实例。在复核当次和后续每次旧帧视频首传出队前调用 `Ceiling`，返回值只决定该包之后的发送间隔。换路、换流、换参考或结束旧帧时销毁实例。对照组复核后保持 385 kbit/s，独立试验程序可选择以下一项，正式客户端没有此开关。

| 方案 | 每次出队的额外约束 |
| --- | --- |
| `kAgeOnly` | 依据最新已确认首传的发送时间 S 和包龄上限 A 限制能连续使用 480 kbit/s 的包数。 |
| `kFeedbackDue` | 同时检查首次确认该首传的批次到达时刻 B。到达 B + F 时仍无推进就退出。新批次恰在期限到达且确认推进时可以续用，晚到则退出。 |
| `kLookAhead` | 在上一项基础上，若预计下一个间隔会跨过 B + F，本次就恢复 385。恰好落在期限上仍允许。 |

1. 只用发送端时钟。复核时沿用冻结的反馈周期 F 和包龄上限 A。时刻 t 可用包龄为 `A − (t − S)`。当前载荷为 P 字节，估计包间隔 I 取 20 ms 和 `ceil(8 × P / 480)` ms 中的较大值。可用包龄整除 I 得到包数。没有新确认时还要取上次剩余包数与本次计算值中的较小者。每使用 480 一次就扣一包，额度为零即退速。这里的包数只限制提速次数，旧帧继续按原速发出。
2. 同一旧帧的连续首传确认推进才可重算新额度。音频、RTX、填充、重复确认不得更新 S 或 B。若在两次出队之间收到新确认，先将新批次到达时间与**上一次**的 S + A 比较，超时则退出。后两种方案另查上一次的 B + F，避免到达较晚的确认掩盖已经发生的逾期。
3. 保留整帧延迟增长 ≥ 20 ms、丢包、确认缺口、新增或待确认 RTX、时序异常的退出条件。每次重新扣除并发流量，仅沿用入场前已结清的 RTX 豁免，可用预算至少 500 kbit/s。计入当前包后整帧未确认载荷最多 6,000 字节，相当于五个 1,200 字节的包。复核入场仍按上一节更严格的字节限制。任一退出条件成立，本次及此后全部使用 385，同一张帧不再获得新机会。
4. 对照原始发包和反馈记录逐包重算。记录下批确认前的提速包数、累计提速包数、实际发包间隔、退速时刻和原因。分别统计反馈到达前超龄、退速当次超龄、两个 F 内再次过期和至帧尾触限。固定反馈做间隔扰动时，单列假设和时钟边界。实际试发后，其他方案在首个不同决策之后的观察结果不能作为其真实发包效果。

#### H.264 临近反馈期限的额外提速包试验

在上述独立试验中增加 `H264BoostAllowance::Policy::kConditional`，用 `video_pacer_test` 的 `CheckConditionalBoost` 验证边界。沿用 `kFeedbackDue` 的包数、反馈期限、并发预算和全部硬退速条件。与保持 385 及 `kLookAhead` 分组对照。这里的“一包”指继续按 480 kbit/s 安排当前包之后的一个间隔，不增加帧的载荷，也不丢弃已经入队的包。

1. 用 `H264BoostIntervals` 记录同一张旧帧成功发出的首传。仅当前一包按 480 调度时，才将这次与前一次实际发包时间差减去**前一包**的预计间隔，负值记零。取最近三次这样的已完成间隔的最大正偏差 J，单位为 ms。未满三次、时钟异常或观测无效时不采用新方案。先判定当前包，再记录成功发送的时刻。385、650 所控制的间隔、其他帧、填充、音频及 RTX 均不进入 J。
2. 计算反馈剩余时间 `W = B + F − t`，包龄余量 `L = A − (t − S)`。若 W 已用完且无按时推进的确认，立即退速。若 `0 < W ≤ I + max(10, J)`，仅在下表三项同时满足时再允许一次 480。其余时间继续按上一节的包数和到期条件判断。没有新确认时，使用这一次机会后即使提前出队也须退速。

| 检查 | 允许条件 | 含义 |
| --- | --- | --- |
| 剩余包龄 | `L ≥ I + J + 10` | 给预计间隔、已观察到的调度抖动和额外 10 ms 留出时间。 |
| 未确认量增长 | `U + P − U₀ ≤ 3,600` | U 是整帧未确认首传字节，U₀ 是本次复核入选时的 U。含本包的总量仍须 ≤ 6,000 字节。 |
| 峰值余量 | `20,000 − G > 1,000 × (J + max(0, I − W))` | 整帧相对延迟增长峰值 G 用 µs。为调度抖动及预计跨过期限的部分预留余量，恰好用尽也退速。 |

3. 新的连续首传确认按时推进后，可更新 S、B、包数及一次使用机会，U₀ 保持不变。预留值不写回 G。实测增长达到 20 ms 时立即退出。退出后锁定 385 至帧尾，不因后来收到反馈再次提速。
4. 按实际发送顺序复算每次判定。新旧方案只在此前决定与实发一致时比较首次分歧。对同一输入分别去掉 J、额外包龄余量、增长限制或峰值预留，统计哪些条件独立改变了判断。另记下一次推进确认的实际到达时间、发包间隔、退速及超龄时刻、运动首包和帧尾增长。不得把预设的反馈延后量、未来反馈或限速时刻用于判断。

#### H.264 等一次有效确认再恢复提速

`H264BoostAllowance::Policy::kWaitForFeedback` 与 `kConditional` 使用同一个 `kBoostOnly` 入选点。仅对短暂过期后已经通过一次出队复核的旧帧生效。三组在此之前的控制逻辑相同。对照组保持 385 kbit/s，立即组沿用上一节的判断，等待组多等一次确认推进。此处不改变首次放宽至 650 或此前退到 385 的条件。

1. 等待组在入选时记下 S、B、F、A 和 U₀。每次旧帧首传继续按 385 排空，不挂起队列、插入定时器或消费提速额度。等待时 `Ceiling` 返回 385，`stop() == kNone`，剩余额度为零。记录每个间隔的实际发送时间及字节数。
2. 只认同一旧帧、无缺口且 S 严格增加的连续首传确认。首次确认新 S 的批次 B′ 必须晚于上次检查，不晚于原来的 B + F 和 S + A。按批次实际到达时间检查，允许下一次出队已跨过原期限，但新确认自身仍须有效。没有推进时到期即退出。重复报告、音频、填充和重传不能续期，毫秒时钟无法排定先后的新批次保守退出。
3. 等待和放行时都检查并发预算、未确认总量、丢包、RTX、20 ms 增长及时间顺序。放行时以新 S 和 B 重算包龄、反馈期限及包数，原 U₀ 不变。此后完整沿用上一节的临界判断，不再转入等待。退出后本帧锁定 385。`video_pacer_test` 的 `CheckWaitForFeedback` 覆盖到点确认、迟到 1 ms、确认未推进、等待期原速发送、放行时风险和退出锁定。
4. 同一 Host 基线、限速和反馈干预各组三联，预先指定实发方案并打乱采集顺序。主指标从计划恢复输入到 Viewer 第一次检出合成运动标记。逐组用保持组和立即组的用时分别减去等待组用时，正值表示等待组较快。另报运动首包发出、首包确认、实际采样间隔、等待时长、期间排空量、入选与放行数、复核后两个 F 内超龄和至帧尾触限。等待时长不能直接加到操作耗时上。
5. 主比较保留所有有效三联，包括未入选及跳过细化的会话。单列同档、三场都入选及确认已覆盖限速后首传的情况。三场实际反馈各自演进，入选后的非配对中位数只描述各自场景。漏样、失败及超时单列，不以补测替换。只凭发包更快或局部试发没有超龄，不能判定 Viewer 受益。

## macOS 双角色入口

- 运行 `mac_support_test`，检查「会话」「帮助」两组菜单项与子菜单标题在初始化和中英文切换后均与当前语言一致。用实际应用检查菜单栏显示，依次打开「会话 → 连接信息」和「帮助 → 导出诊断信息」，展开预览后取消。系统可能插入搜索框，按名称定位命令。
- 构建 `wRemoteDesktop`、`mac_launch_options_test`、`mac_host_launcher_test`、`mac_viewer_disconnect_test`、`mac_conversation_panel_test`、`mac_host_permissions_test` 和 `mac_sharing_language_test`。客户端和测试都要生成时，GN 使用 `--root-target=//remote_desktop '--root-pattern=//remote_desktop/*'`。`mac_launch_options_test` 也能在 Linux 检查同一份角色解析、兼容参数和子进程选项。
- 在已登录 Mac 图形会话中，从测试程序目录运行下列命令。模拟子进程只读写管道。权限面板与 Finder 脚本要求已登录但当前不可共享的桌面，真实共享仍需本机确认。
- 可先用 `python3 -B tests/verify_mac_host_launcher.py --preflight --mac "$MAC"` 只读检查 SSH 会话。省略 `--mac` 可在 Mac 本地检查调用会话。无图形访问或当前用户占用控制台时返回 77，暂停 Finder 和权限面板检查。SSH 的结果只代表该登录会话。`--app` 在启动前重复检查，随后还要求图形进程报告 `desktop=0`。预检不申请系统授权。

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

单独构建 `mac_host_clipboard_test`。分别用 `--mode=both`、`--mode=send`、`--mode=receive`、`--mode=off` 启动新进程，检查本机轮询、写入、重复复制、回写抑制和退出后停止访问。默认使用独立命名粘贴板。退出码 77 表示系统粘贴板不可用，记录为跳过。在 SSH 会话可以加 `--in-memory` 验证适配器与计时器，系统粘贴板仍须在图形会话中复验。

检查排版时，给上面的 `WRD_TEST_UNIFIED=1` 测试同时设置 `WRD_TEST_UI_LANGUAGE=zh` 或 `en`，并用 `WRD_TEST_SNAPSHOT_DIR` 指向已有的空目录。测试只把自身窗口的首页、不可共享提示、模拟取码和模拟 Viewer 会话渲染为 PNG，不采集实际桌面。

在解压目录按[构建说明](build.md)核对版本与签名。使用 [Finder 启动测试](../tests/verify_mac_host_launcher.py) 的 `--app` 参数指向解压的 `wRemoteDesktop.app`，检查默认入口和两个固定角色。另在前台桌面检查升级后重新授权、首次拒绝和再次允许、连接时关闭主窗口及重新取码。仅使用 Viewer 时应能在未授予共享权限的情况下连接。

### macOS Viewer 聊天窗口焦点

在已解锁、允许测试窗口切到前台的 Mac 上运行以下三项。前两项分别检查 Viewer 与 Host 的消息、文件卡片和本机操作限制。最后一项主动激活测试应用，检查重复关闭聊天时原窗口和第一响应者均恢复，关闭后台聊天不抢走其他窗口的焦点，隐藏的 Viewer 保持隐藏。

```sh
./mac_conversation_panel_test
WRD_TEST_HOST=1 ./mac_conversation_panel_test
WRD_TEST_VIEWER_FOCUS=1 ./mac_conversation_panel_test
```

实连时先在 Host 测试窗口确认按键按下和抬起各一次。用 Mac Viewer 工具栏打开会话沟通，输入文字，确认远端没有收到这些按键。点击聊天窗口的关闭按钮后直接按键，不点远端画面，重复四轮。再从 Viewer 发送文件，收件待确认时关闭聊天并按键，Host 应收不到输入。重开聊天、撤回文件并关闭聊天后，第一键的按下和抬起应各到达一次。若必须点击画面才恢复，单列为未通过。

## 实机会话

1. 使用启用访客模式的测试服务，或为 Host 签发短期建房凭据。用 Viewer 连接，先在 Host 按回车验证默认取消，确认 Viewer 显示拒绝。换新码后在 Host 本机允许共享，核对首帧和滚动时的连续画面。
2. 在远程桌面检查移动、单击、右键、拖动、滚动和快捷键。切换到本机窗口后，远端不应有仍按住的键。分别在聊天窗口和画布输入同一按键，只有画布输入会转发到远端。
3. 双方各发送一条中文消息和一份文件，由接收者选定保存路径，对比发送及落盘文件的 SHA-256。分别检查拒绝和取消。Host 的文件确认及提权操作须由本机用户完成。
4. 在 Viewer 复制文本 A，再在 Host 依次复制 B 和 A，核对 Viewer 最后粘贴的内容和收发次数。使用独立的测试桌面，剪贴板用例会替换当前内容。
5. 分别从 Host 停止共享、从 Viewer 断开，检查旧码失效及原 Viewer 窗口换码重连。只允许出站 TCP 443 的网络另验中继选路，核对双方 `ICE_SELECTED`、Viewer 的 `FIRST_FRAME` 和 coturn 分配记录。

| 场景 | 运行位置与入口 |
| --- | --- |
| 一次性码、凭据、容量、协议 | Linux 运行 [信令回归](../tests/verify_linux_signaling.py)、[建房和容量回归](../tests/verify_host_admission.py)、[访客准入回归](../tests/verify_guest_admission.py)。在 Windows 可用 [TURN 会话验收](../tests/verify_turn_session.py)配合测试 coturn 和另一台 Viewer 验证实际中继。 |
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

### VP9 硬件加速定向回归

Apple Silicon 可通过 SSH 在无图形桌面的环境验证编解码。使用 `--platform mac-arm64`，同时构建下面两项测试。Linux 交叉构建的独立测试程序可能在 `strip` 后失去有效签名。对最终测试副本使用 `rcodesign sign -C /dev/null <副本路径>` 做临时签名，再核对传输前后的 SHA-256。在 Mac 上对每份副本执行 `codesign --verify --strict <副本路径>` 后运行。保留原始构建文件，结束后清理远端临时目录。

```sh
arch -arm64 ./codec_acceleration_test --require-vp9-decoder
arch -arm64 ./mac_host_codec_test --check-vpx --continuous
```

这两条命令用于已知支持 VP9 硬解的设备。连续 90 帧的实际路径以 `VERIFIED codec=VP9` 的硬解、软解和关键帧请求计数为准。无界面运行只能验证编解码和选码逻辑。

用 `--profile test --test-target codec_acceleration_test` 构建并单独运行 `codec_acceleration_test`。无须桌面、网络或共享授权。只验证 VP9 可用 `--gtest_filter=CodecAccelerationTest.Vp9*`。对已确认支持的方向，在 `CodecAccelerationTest.Vp9` 加 `--require-vp9-encoder` 或 `--require-vp9-decoder`，发生软件回退即失败。故障注入只验证恢复逻辑，不能作为硬件成功的证据。

`CODEC_SAMPLE` 使用相同的 1280×720 合成滚动图案，60 帧，30 fps 时间戳，码率请求从 4 降至 2 Mbit/s。进程 CPU 毫秒/帧包括编码与解码。延迟从提交编码到解码回调完成，不含画面生成、回读评分、网络和屏幕呈现。报告平均亮度 PSNR 和压缩载荷总字节。数据只用于同机同负载对比，不能推断实际公网响应时间。硬件路径须核实 `VIDEO_ENCODER_PATH` 和首张图像的 `VIDEO_DECODER`，硬编与硬解分开记录。

### 平台编解码回归

在 `linux_host_codec_test` 或 `mac_host_codec_test` 后加 `--continuous` 验证 AV1 和 H.264 各 90 帧。另跑一次 `--check-vpx --continuous`，通过 Host 和 Viewer 的格式列表与编解码工厂，验证 VP8、VP9 Profile 0 各 90 帧的关键帧、差分帧、RTP 时间戳、像素和中途变更目标码率。同一测试程序中的 `DecoderFormatsTest` 核对自动排序、VP9 Profile 0 优先、缺少该格式时的回退和显式 H.264 限制。上述测试不经过网络协商，不用于比较性能。单独加 `--check-encoder-retry` 模拟 H.264 硬编出错、超时和迟到回调，验证原帧重试及软件关键帧恢复。Linux 验收脚本的 `--av1`、`--h264` 可分别指定 `hardware`、`vea`、`native` 或 `software`。例如 `python3 tests/verify_linux_host_codecs.py <测试程序路径> --av1 software --h264 vea` 要求 AV1 软编、H.264 通过 VEA 硬编。

- **Windows** · `windows_h264_test.exe --require-viewer-hardware` 检查 AV1、H.264 连续解码、像素和回退。另在隐藏测试桌面运行 `windows_h264_test.exe --require-av1-hardware`。退出码 2 并提示无兼容配置时，记录当前环境无法创建 1280×720、30 fps 的 AV1 VEA，换设备再测。退出码 0 且有 `PASS strict AV1 GPU first frame and midstream fallback` 才可计入硬编首帧、注入报错与超时后的同格式软编回退及解码。真实故障后的端到端恢复另验。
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
| 编码 | 对齐 `requested_video_bps`、`adjusted_video_bps`、`encoder_request_bps` 和 `encoded_bps`。前两项来自 WebRTC 的 SetRates。后两项分别是最近编码请求和本区间的实际编码产出。VP9 软件路径的请求记录在 Chromium VPX 码率过滤之前，内部目标可能不同。检查 `encoder_path` 与 `encoder_backend`。 |
| 发网 | 本项目的两条 WebRTC 基线已把 RTX 负载合入发送字节。先减去重传得到首传。`retry_pct` 的分母为首传和重传之和，零流量时留空。RTP 负载不含音频、包头和 TURN 开销。 |
| 分段 | `baseline` 表示建立基准或样本不可比较。`idle` 表示区间内无编码帧且无 RTP 负载。其余有效区间标为 `active`。缺少 RTT 或带宽估计时留空。离线回放不改变连接上限。 |

### Windows 连接信息刷新

从对应 Chromium src 运行 `python3 -B remote_desktop/tools/build.py --src-root . --profile test --platform win-x64 --test-target win_support_test`。在隔离的 Windows 桌面运行 `win_support_test.exe --gtest_repeat=10`。测试用临时配置打开原生连接信息窗口，只观察本进程的窗口线程。模拟中继与直连切换，检查定时刷新不重写固定标签、不移动控件，收起时不写详情，展开时内容更新且保留选区和首个可见行。另核对结束后的稳定快照与语言切换。结果只反映窗口刷新行为，不能代替会话帧率或键鼠延迟实测。

### Windows Viewer 硬解和绘制

在硬解可用时，默认通过 D3D11 视频处理器直接缩放并显示 NV12 纹理。诊断中的 `decoder_backend=D3D11` 表示硬解，`renderer=D3D11` 表示 GPU 呈现。使用 `--viewer-renderer=d2d` 可对照原先的 CPU 回读和 Direct2D 上传路径，`--viewer-renderer=gdi` 可验证 GDI。设备不支持原生绘制时自动回退。比较 CPU 和 `paint_fps` 时保持 Viewer 可见。DXGI 报告窗口被遮挡时，接收帧数不能代表实际显示帧数。

### Mac Host 按 Windows Viewer 窗口编码

Mac Host 默认在 TCP/TLS 中继且 Windows Viewer 报告有效窗口尺寸时按窗口编码。直连和 UDP 默认发送原图。要让其他路径也按窗口编码，退出已运行的 Host 后执行以下命令。

```sh
open -n -a wRemoteDesktop --args --role=host --wrd-viewport-scale=auto
```

Windows Viewer 在连接时报告当前显示器可用的视频区域，显示后按实际客户区更新。Host 保持桌面分辨率，在采集线程等比缩图。接近原图一半时优先使用精确的 2:1 缩放，每边最多超过窗口 10%。同机对照可用 `fit` 精确适配窗口，或用 `native` 在同一套码率控制下发送原始像素。旧 Viewer 沿用原有行为。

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
| Viewer 的 `--wrd-video-receive-bps=N` | 向 Host 声明 1,000 至 100,000,000 bit/s 接收上限，覆盖本机偏好。协商显式选路后用选路消息，普通会话用现有的连接码率控制消息。实际限制取决于对端支持和链路预算。 |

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
