# 构建、打包与验证

## 准备源码和工具链

本分支 `chromium-138` 用于 Electron v37.10.3 兼容验证。按目标平台的 Chromium 构建说明准备 `depot_tools`、Python 3 及编译依赖，检出与本分支匹配的 Chromium **138.0.7204.251**，按该标签的 `DEPS` 同步依赖并运行 hooks。可在对应源码的 `docs/linux/build_instructions.md`、`docs/windows_build_instructions.md` 或 `docs/mac_build_instructions.md` 查看上游步骤。

将本仓库检出为 Chromium 的 `src/remote_desktop`。在 `src` 下应同时能看到 `.gn`、`chrome/VERSION`、`remoting/` 和 `remote_desktop/tools/build.py`。本工程用 GN 从上游文件生成适配副本。下文的构建命令均在 `src` 下执行。

| 目标 | 依赖与产物 |
| --- | --- |
| `linux-x64` | Chromium 的 Linux 工具链、sysroot、GTK 3、GStreamer 核心与 Plugins Base 开发头文件。在 Debian/Ubuntu 中，两个开发包为 `libgstreamer1.0-dev`、`libgstreamer-plugins-base1.0-dev`。构建目标为 `wRemoteDesktop`。tar.gz 内只有 `wRemoteDesktop` 和 `LICENSE`，无需另附 ICU 数据。 |
| `win-x64` | 匹配该标签的 Windows 工具链和 SDK。Chromium 138 工具链的 Windows SDK 版本为 10.0.26100.0。ZIP 包内的 `wRemoteDesktop.exe` 同时提供获取协助和帮助他人两个入口。 |
| `mac-arm64`、`mac-x64` | 原生构建使用 Xcode。Linux 交叉构建需自行准备 macOS 15.4 SDK、匹配的 Darwin 链接工具和 Clang 运行库，以及 PATH 中的 `rcodesign`。每种架构各生成一个 tar.gz，内含 `wRemoteDesktop.app` 和 `LICENSE`。 |

## 复用构建目录

每个 Chromium `src` 独立维护以下目录。每个平台只在第一次使用时创建，修改版本或切换候选不新增构建根。三个用途都用 Release 参数。

| 用途 | GN 和 Ninja 输出 | 归档或报告 |
| --- | --- | --- |
| `--profile dev`（默认） | `out/wrd-dev/<平台>` | 开发包默认写入 `remote_desktop/out/dist` |
| `--profile test` | `out/wrd-test/<平台>` | 默认编译 `wrd_unittests`，用可重复的 `--test-target` 指定目标。报告另存，测试不打包 |
| `--profile release` | `out/wrd-release/<平台>` | RC 和正式构建共用缓存。用 `--dist-dir` 指定本批归档目录，拒绝覆盖同名包 |

```sh
python3 remote_desktop/tools/build.py --profile release --platform linux-x64 --dist-dir "$BATCH/packages"
python3 remote_desktop/tools/build.py --profile test --platform linux-x64 --test-target release_acceptance_test
python3 remote_desktop/tools/build.py --profile test --clean --platform linux-x64
# 核对预览后按需执行
# python3 remote_desktop/tools/build.py --profile test --clean --platform linux-x64 --apply
```

`BATCH` 是缓存之外的独立批次目录。记录本批源码、编译参数和包摘要后再复用输出。已有校验和清单或构建信息的目录视为已归档。SDK、工具链或 Chromium 主版本变化时先审查缓存，必要时只清对应平台。显式 `--build-root` 可用于独立输出，自定义目录不纳入清理。

`--clean` 默认预览所选用途，省略平台时包含该用途下全部平台。核对路径后才加 `--apply`。只识别本脚本创建且归属匹配的平台目录。脚本构建、GTest 运行器与清理共用用途锁。直接运行 GN、Ninja 或程序时，先结束这些进程再清理。归档、回退包、测试记录和 SDK 始终另存。不要把自建文件放入缓存，清理会删除整个选定平台目录。

## 构建客户端

| 构建系统 | 命令 |
| --- | --- |
| Windows PowerShell | `python remote_desktop/tools/build.py --platform win-x64` |
| Linux | `python3 remote_desktop/tools/build.py --platform linux-x64` |
| macOS | `python3 remote_desktop/tools/build.py --platform mac-arm64 mac-x64` |

在 Linux 或 WSL 批量构建前，为 Chromium 配好各目标的依赖、Windows SDK 路径及可供交叉构建使用的 Apple SDK。若 Windows 工具链通过 ciopfs 提供，先挂载该工具链的大小写兼容视图。`build.py` 使用已有工具链调用 GN 和 Ninja。以下示例一次构建四个包。

```sh
python3 remote_desktop/tools/build.py --src-root . \
  --platform win-x64 linux-x64 mac-arm64 mac-x64 \
  --profile dev -j 12
```

- 需要为交叉 Apple 工具链提供额外 GN 参数时，追加 `--mac-toolchain-args /path/to/mac-toolchain.gn`。Linux 交叉构建使用 `use_system_xcode=false`。
- GStreamer 头文件位于自备 SDK 时，可追加 `--gstreamer-include-dir /path/to/include/gstreamer-1.0`。该参数只适用于包含 `linux-x64` 的构建。
- 默认归档目录为 `remote_desktop/out/dist/`，可用 `--dist-dir` 指定。文件名包含产品版本、Chromium 主版本和目标，例如 `wRD-2.4.0-138-linux-x64.tar.gz`。统一客户端和独立信令服务共用 [VERSION](../VERSION)，均可用 `--version` 查询产品版本。

macOS 打包会对整个 `.app` 做 ad-hoc 签名，任一签名失败即停止本批归档。在 Mac 上解压后可验证签名并检查版本。面向普通用户分发时，另行完成 Developer ID 签名和公证。

```sh
codesign --verify --deep --strict --verbose=2 wRemoteDesktop.app
./wRemoteDesktop.app/Contents/MacOS/wRemoteDesktop --version
```

## 单独构建信令服务

发布共用信令时，先切换到 `master` 及其匹配的 Chromium 源码根，再为 Linux x64 构建 `wRDSignaling`。服务无需随包分发 `icudtl.dat`。

```sh
buildtools/linux64/gn gen out/wrd-signaling \
  --root-target=//remote_desktop --root-pattern=//remote_desktop:wRDSignaling \
  --args='target_os="linux" target_cpu="x64" is_debug=false is_component_build=false is_official_build=true symbol_level=0 chrome_pgo_phase=0 use_remoteexec=false'
third_party/ninja/ninja -C out/wrd-signaling wRDSignaling
out/wrd-signaling/wRDSignaling --version
```

部署所需的 systemd 单元和配置模板在 [services/signaling](../services/signaling/)。安装、签发授权及入口配置见[自建信令与 TURN](signaling-public-plan.md)。

## 验证与代码入口

在 Linux 上可对刚构建的信令运行以下回归。第一项启动临时本地实例，第二项使用临时日志检查容量告警。

```sh
python3 -B remote_desktop/tests/verify_linux_signaling.py out/wrd-signaling/wRDSignaling
python3 -B remote_desktop/tests/verify_signaling_capacity.py
```

从客户端归档解压后，在仓库根运行 `python3 tests/verify_product_version.py --bin /path/to/extracted --client-only`。Windows 使用 `python`。每包只有一个客户端程序，两个角色共用版本。信令另行构建和验收。

从同一应用首页分别发起和接收协助。参见 [Windows 统一入口](../tests/verify_windows_unified.py)、[Linux 隔离桌面](../tests/verify_linux_unified.py)、[Mac 启动器](../tests/verify_mac_host_launcher.py)和[实机会话验收](testing.md#实机会话)。真实桌面保留本机共享授权和文件接收确认。

| 代码入口 | 职责 |
| --- | --- |
| [Host 启动器](../app/host_launcher.cc)、[Viewer 启动器](../app/viewer_launcher.cc)、[Viewer 状态](../app/viewer_status.cc) | 取码、取消、断开、失败提示和原窗口重连。 |
| [host](../host/)、[viewer](../viewer/) | 三端会话、桌面采集、输入、编解码和画面显示。 |
| [shared](../shared/) | 服务配置、会话网络、剪贴板、沟通与文件收发的共享实现。 |
| [tests](../tests/) | 协议、窗口、跨平台互通及部署回归。 |
