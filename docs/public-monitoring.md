# 公网信令和 TURN 探活

以下命令从本仓库根目录执行，示例域名 `assist.example.org` 需替换为自己的入口域名。

在独立公网 Linux 节点使用 Python 3.11 或更高版本运行探针。双栈节点默认分别解析 A、AAAA，并分别检查 HTTPS 信令（HTTP/1.1 ALPN 和不带 ALPN）、TURN/TLS 443、STUN TCP/UDP 3478 和两个 TLS 后端的证书有效期。HTTPS 检查要求 `POST /assist/probe` 返回 `200 RD`，三个 STUN 检查要求收到与本次随机事务号匹配的 Binding 成功响应。

```sh
python3 tools/probe_public.py --host assist.example.org --json
python3 tools/probe_public.py --host assist.example.org --family 4 --system-dns --json
```

第二条适用于只有 IPv4 的网络。它先执行操作系统的双地址族查询，再使用返回的 IPv4 地址，能反映 AAAA 慢答复对取码耗时的影响。每个地址族测试解析器返回的第一个同族地址。结果给出 DNS、TCP、TLS、协议请求以及包含 DNS 的总耗时。默认总时限 10 秒，HTTPS 虽成功但超过产品的 6 秒时限时返回告警。DNS 失败单独报告，依赖它的检查记为 unknown。证书按两个协议后端分别取样。剩余不足 14 天为提醒，不足 3 天为严重。使用 `--cert-warn-days` 可以调整提醒阈值。

## 定时与通知

将 [tools](../tools/) 中的 `probe_public.py` 和 `monitor_alerts.py` 放在外部探测机的 `/usr/local/lib/wrd/`，将 `wrd-public-probe.service`、`wrd-public-probe.timer` 放入 `/etc/systemd/system/`。自建部署需在该 service 的 `ExecStart` 命令中追加 `--host assist.example.org`，填写自己的入口域名，然后启用定时器。

```sh
systemctl daemon-reload
systemctl enable --now wrd-public-probe.timer
journalctl -u wrd-public-probe.service
```

默认每分钟采样一次，状态保存在 `/var/lib/wrd-public-probe/state.json`。按节点、目标和端口独立保存状态。每个地址族和协议单独计数，连续两次异常才通知，后续持续异常静默，首次恢复通知一次。证书提醒立即发送、持续到期风险每 24 小时提醒，升为严重时立即更新。依赖项不可测时保留已发告警，等取得有效样本才恢复。

默认把事件写入 journal。要推送通知，在探测机的私有 `/etc/wrd/public-probe.env` 中设置 `WRD_MONITOR_WEBHOOK`，指向接收通用 JSON POST 的 HTTPS 适配器。事件包括组件、等级、事件类型及稳定的 `event_id`。接收端返回 2xx 后才移除待发送事件；若接收端收到了通知但确认丢失，可按 `Idempotency-Key` 去重。探针的单次退出码 0 表示各项正常，3 表示本轮有异常，其他非零为执行或通知故障。测试用回环 HTTP 接收器可以直接接收事件。

如有集中告警平台，可保留 journal 采集，由中心按事件 ID 做持久去重和通知投递。使用这种方式时，将外部探针设为只写 journal，以免同一事件由两处分别推送。

## 信令容量

在 info 或 debug 等级下，信令服务每分钟写一行 `SIGNALING_STATS`，空闲时也会写，正常退出时再写一行。计数随服务进程重启归零，SIGHUP 轮转保留累计值。

| 字段 | 含义 |
|---|---|
| rooms / active_rooms / max_rooms | 占用容量的房间、尚未撤销的房间、房间上限 |
| workers / max_workers | 正在占用的工作线程、线程上限 |
| opened / claimed | 成功建房、成功领取一次性码的累计次数 |
| denied_403 / limited_429 / capacity_503 | 信令建房拒绝、所有信令 429、所有信令 503 的累计次数 |
| dropped_workers | 到达线程上限后，接入线程直接关闭连接的累计次数 |

核对公网 429 时还要查看 Nginx 的入口限流记录。每分钟的 Binding 探针与下文低频的鉴权、分配和收发探针分别运行。

公网节点的 `wrd-signaling-capacity.timer` 每分钟读取上述快照。默认告警规则如下。

| journal 组件 | 触发条件 | 等级 |
|---|---|---|
| `rooms`、`workers` | 分别连续两份快照占用达到 80%，分别按配置的房间和线程上限计算 | warning |
| `denied_403` | 一分钟建房拒绝新增至少 20 次（包括凭据失效或撤销） | warning |
| `limited_429` | 一分钟新增至少 20 个信令 429 | warning |
| `capacity_503` | 新增至少一个信令 503 | critical |
| `dropped_workers` | 信令因线程已满关闭至少一个新连接 | critical |
| `snapshot` | 信令停止、读取失败或 180 秒没有新快照。新进程有 180 秒等待首份快照 | critical |

每个组件首次达到条件时通知一次，持续异常保持静默，首次恢复写一条 info。轮询重复读到同一份快照不会推进计数。403、429、503 和线程丢弃按增量计算，journal 中保留实际区间秒数；若中间缺少快照，403 和 429 阈值按跨过的分钟数折算。信令重启后按 systemd 的 InvocationID 重建基准。历史累计数不会触发告警，新进程首分钟的拒绝仍会被计入。日志轮转时采集器也读取最近一天未压缩的归档。

将 `tools/signaling_capacity.py` 和同版本的 `tools/monitor_alerts.py` 安装到 `/usr/local/lib/wrd/`，将 `services/signaling/wrd-signaling-capacity.{service,timer}` 安装到 `/etc/systemd/system/`。采集器以信令账号只读访问日志，在自己的状态目录保存读到的快照和告警状态。可通过采集器的 `--log`、`--warn-percent`、`--warn-403`、`--warn-429` 调整路径和阈值。

```sh
systemctl daemon-reload
systemctl enable --now wrd-signaling-capacity.timer
journalctl -u wrd-signaling-capacity.service -p warning --since today -o cat
# 查看告警和恢复（包含 info 级别的恢复事件）
journalctl -u wrd-signaling-capacity.service --since today -o cat --grep='"event":'
```

## 隔离回归

`tests/verify_public_monitor.py` 启动专用的回环 HAProxy、coturn 和被测信令，用两张测试证书分别验证 HTTPS 和 TURN/TLS。在隔离 HAProxy 禁用 TURN/TLS 后端，跨多次独立探针进程检查 Webhook 的告警和恢复次数。默认使用临时端口，独立网络命名空间内也可指定 `--port 443`。测试机需要 Python 3.11+、HAProxy、coturn 和 openssl。

```sh
python3 tests/verify_public_monitor.py /path/to/wRDSignaling
python3 tests/verify_signaling_logging.py /path/to/wRDSignaling --wait-idle
python3 tests/verify_signaling_capacity.py
```

## TURN 分配与真实中继

部署模板在 [turn-monitor](../services/signaling/turn-monitor/)。启用后，公网服务端每分钟把本机 coturn 的活跃分配数、配额和出口流量写入 `wrd-turn-stats.service` 的 journal。采集器读取鉴权后 `pu` 返回的总数，用户名列表只在内存中处理。对未编译 Prometheus 的 coturn 4.6.1，可在确认没有活动会话后移除 `no-cli`，显式设置 `cli-ip=127.0.0.1`、`cli-port=5766` 和随机 `cli-password`，重启后核对监听地址。该端口具有管理权限。密码由 root 保存在 `/etc/wrd/turn-cli-password`（0600），采集服务通过 systemd LoadCredential 读取。

将 `egress.nft.example` 安装为 `/etc/wrd/turn-egress.nft`。匹配服务用户及实际监听、中继端口，使用独立的 inet 表只计数。`peer_bytes` 是从中继端口发往对端的 IP 字节；`client_bytes` 是发往客户端的字节，包含 3478 的 STUN 和 5349 发往本机 TLS 前置代理的流量。HTTPS 和 CLI 不计入。两项增量之和乘以 8，再除以采样秒数和一百万，即区间平均出口 Mbps。计数器新建、重置或重启后，首轮只记录基准。短时分配可能落在两次采样之间。

在 `/etc/wrd/turn-stats.env` 写入与 coturn `total-quota` 一致的 `TURN_QUOTA` 和 `WARN_EGRESS_MBPS`。出口预警值按实际可用带宽设置，0 表示仅计量。分配占用达到 80%、采集失败或达到已配置的带宽阈值，连续两轮异常产生一次 journal 告警，首次恢复再写一次。

外部节点每隔 15 分钟做一次真实分配。IPv4 在每小时 00、30 分，IPv6 在 15、45 分。探针通过经证书验证的 TURN/TLS 443 分配一个 UDP 中继并创建对本机公网地址的许可。独立的 UDP 套接字向中继发 32 个随机字节，客户端收到后，向观测到的对端地址和端口发回另外 32 个随机字节。两个方向分别比对内容。成功或数据路径出错均尝试 `Refresh(lifetime=0)`，成功须收到通过完整性校验的零租期回执。探针记录服务器实际授予的租期，以零租期响应单独确认释放。每个地址族独立去抖，告警写该实例的 journal。

部署时在外部节点本地生成 RSA-3072 私钥 `/etc/wrd/turn-probe-private.pem`（0600），只将公钥安装到服务端 `/etc/wrd/turn-probe-public.pem`。服务端每分钟签发有效期 180 秒的 TURN REST 凭据，使用 RSA-OAEP/SHA-256 加密后，原子替换 `/run/wrd-turn-credential/envelope`。在 HTTPS 虚拟主机中包含 `nginx-location.conf.example`，将两个示例地址替换为探针的真实公网出口，仅允许它读取密文。沿用 HAProxy 的可信 PROXY 地址配置。探针内存中解密，日志仅记录阶段、耗时和收发结果。取凭据时无需领取协助码。

服务端安装 `turn_stats.py`、`monitor_alerts.py`、`turn_credential.py`，外部节点安装 `probe_turn_relay.py`、`probe_public.py`、`monitor_alerts.py`、`turn_credential.py` 到 `/usr/local/lib/wrd/`。外部节点分别在 `/etc/wrd/turn-relay-4.env` 和 `turn-relay-6.env` 填写 `PEER_IP=<该族公网出口>`。该探针要求返回的中继 IP 与同族入口 IP 相同。在 `wrd-turn-relay@.service` 的 `ExecStart` 中也追加 `--host assist.example.org` 并替换为目标域名。将对应的 service 和 timer 安装到 `/etc/systemd/system/`，运行 `systemctl daemon-reload`，并分别启用：

```sh
# coturn 节点
systemctl enable --now wrd-turn-stats.timer wrd-turn-credential.timer
journalctl -u wrd-turn-stats.service -o cat
# 外部节点
systemctl enable --now wrd-turn-relay-4.timer wrd-turn-relay-6.timer
journalctl -u 'wrd-turn-relay@*.service' -o cat
```

本地运行 `python3 tests/verify_turn_relay_monitor.py --turnserver /path/to/turnserver` 可验证真实分配计数、双向收发、数据路径失败后的主动释放和计数器重置。
