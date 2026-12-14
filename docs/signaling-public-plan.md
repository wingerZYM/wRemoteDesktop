# 自建信令与 TURN

wRDSignaling 负责 Host 建房、一次性协助码领取、会话信令及短期 TURN 凭据签发。画面和交互使用 WebRTC 直连或经 coturn 中继。部署一份 `master` 分支的 Linux x64 信令即可服务 Stable 和 138 兼容客户端。[构建信令程序](build.md#单独构建信令服务)

## 公网入口

以下示例使用 `assist.example.org`。部署时将 systemd 单元、HAProxy、Nginx、coturn 及探针中的服务域名统一替换为自己的域名，使用匹配的受信任证书。仓库提供的 TURN 配置示例适用于 IPv4 和一对一 NAT。

| 入口 | 转发与用途 |
| --- | --- |
| TCP 443 | HAProxy 检查 TLS 握手。域名匹配且 ALPN 为 `stun.turn` 时透传到 coturn 的回环 TLS 端口 5349，其余连接（包括未提供 ALPN 的 HTTPS）交给 Nginx。 |
| 回环 TCP 8443 → 45875 | HAProxy 向 Nginx 发送 PROXY v2。Nginx 终止 HTTPS，只转发允许的信令 POST 路径，并覆盖写入 `X-Real-IP`。信令仅监听回环 HTTP 并信任指定的代理，以真实来源计算配额。 |
| UDP/TCP 3478、UDP 中继端口范围 | coturn 提供 STUN、TURN 和中继数据通路。示例中继范围为 49160–49223。按实际映射配置 `relay-ip`、`external-ip` 和防火墙；经 NAT 时保持中继端口号。 |

使用[系统服务单元](../services/signaling/wrd-signaling.service)、[HAProxy](../services/signaling/haproxy-turn.cfg.example)、[Nginx](../services/signaling/nginx.conf.example) 和 [coturn](../services/signaling/turnserver.conf.example) 模板。Nginx 的 `listen … proxy_protocol`、`set_real_ip_from` 和 `real_ip_header proxy_protocol` 要与前置代理一致。保留 coturn 的对端地址限制、用户及总分配配额和带宽上限。信令使用 `--turn-urls` 下发地址，例如：

```text
stun:assist.example.org:3478,turn:assist.example.org:3478?transport=udp,turn:assist.example.org:3478?transport=tcp,turns:assist.example.org:443?transport=tcp
```

公网与局域网测试节点均使用发行版提供的 coturn，保留原版队列门限。在 Linux 服务端加载 `tcp_bbr`，将 `net.ipv4.tcp_congestion_control` 持久化为 `bbr`。建连后用 `ss -tin` 核对服务端对应 TCP 连接的实际算法。UDP 中继不使用 TCP 拥塞控制。

1. 创建专用系统用户和组 `wrd-signaling`，将程序安装到 `/usr/local/lib/wrd/wRDSignaling`，将改好域名的系统单元安装到 `/etc/systemd/system/wrd-signaling.service`。
2. 参照[服务端配置示例](../services/signaling/signaling.conf.example)创建 `/etc/wrd/signaling.conf`，设置 `TURN_SECRET` 为与 coturn 的 `static-auth-secret` 相同的随机密钥（至少 32 个字符）。配置文件由 root 持有、服务组只读（0640）。入口证书和密钥由 TLS 后端读取。
3. 检查 HAProxy、Nginx 和 coturn 的配置，启用各入口。执行 `systemctl daemon-reload` 和 `systemctl enable --now wrd-signaling.service`。单元会创建信令状态和日志目录。
4. Host 和 Viewer 使用 `--signaling-server=assist.example.org` 指向此服务。RDS2 通过证书链、域名和有效期验证服务。用 `POST /assist/probe` 检查 HTTPS 信令，正常返回 HTTP 200 和正文 `RD`。TURN/TLS 可通过实际分配与双向收发验证。[分项探活](public-monitoring.md)

两套 TLS 后端应在续期后使用同一张新证书。续期钩子校验域名及密钥匹配后切换证书，执行 `nginx -t` 并分别 reload Nginx 和 coturn，再用 `http/1.1` 和 `stun.turn` 核对两个入口出示的新证书。coturn 4.6.1 可使用[重载单元配置](../services/signaling/coturn-reload.conf.example)。

## 免登录访客

面向双方在场的个人远程协助，可在服务端 `signaling.conf` 中启用：

```ini
ALLOW_GUEST_HOSTS=true
GUEST_OPENS_PER_MINUTE=10
MAX_GUEST_ROOMS_PER_SOURCE=2
```

新用户直接打开 Host 获取协助码，不需要账号或 `.wrd-host-grant`。现有 138 和 Stable 客户端均支持无凭据请求，无需为此重新安装。Viewer 继续领取一次性码，共享确认和文件操作仍由 Host 本机用户决定。

以上配置按真实来源 IP 限制每分钟访客建房尝试和同时存活的访客房间数，包含待领取的协助码。共用办公或家庭出口的用户共享这个额度，可按部署规模调整。全站 `MAX_ROOMS`、`MAX_WORKERS`、建房限流、Nginx 入口限制及 coturn 配额仍然生效。访客超额返回 429，全站满容量返回 503；已有房间的续租和结束不受访客准入额度影响。正常结束立即归还访客名额，异常退出后按现有 30 秒租约回收。

自建默认仍为 `ALLOW_GUEST_HOSTS=false`。`--guest-hosts=true|false` 优先于配置；`--guest-opens-per-minute` 和 `--max-guest-rooms-per-source` 可覆盖相应额度。旧的 `--allow-anonymous-hosts` 保留为不接受凭据的匿名模式；不要与 `--guest-hosts` 同时指定。

访客模式可与受管 Host 凭据并存。有效凭据不占访客专属额度，但仍受全局容量和来源建房限流约束。主动提供的无效、过期或已撤销凭据仍返回拒绝，不自动降为访客；旧客户端若留有失效凭据，仍需更新或移走该文件。访客不是账户身份，撤销某个凭据也不等同于封禁无凭据访客。要求严格准入的部署应关闭访客模式。

修改准入配置需重启信令；先确认没有活动会话或待领取码。将 `ALLOW_GUEST_HOSTS` 改回 `false` 可恢复仅凭据准入。

## 给 Host 签发建房凭据

仅凭据模式需要本节操作，普通访客无需执行。凭据仅用于向匹配的服务建房。Viewer 领取一次性协助码后，仍需被协助方在 Host 本机确认。以能管理信令状态目录的服务账号运行授权工具，`--profile` 必须与 Host 实际使用的地址、端口及信任方式一致。以下命令从本仓库根目录执行，输出文件须是新文件。

```sh
state=/var/lib/wrd-signaling
grant_id=$(python3 tools/host_grant.py --grants-dir "$state/host-grants" issue \
  --profile 'RDS2|assist.example.org|443|pki' --ttl-seconds 86400 \
  --out "$state/host.grant")
```

将 `host.grant` 通过私有渠道交给指定的 Host 用户，作为该用户主目录的 `.wrd-host-grant` 保存，或用 `WRD_HOST_GRANT_FILE` 指定绝对路径。使用当前用户专有的文件权限或 Windows ACL。保存签发时返回的 `grant_id`，撤销时执行：

```sh
python3 tools/host_grant.py --grants-dir "$state/host-grants" revoke "$grant_id"
```

撤销或过期会阻止后续建房。现有会话可继续续租和正常结束。服务端授权记录、交付给 Host 的凭据和 TURN 共享密钥都应独立于客户端包保存。

## 独立 TLS 与指纹模式

受控网络也可直接运行 `wRDSignaling`。用 `--state-dir` 指定服务账户私有且已存在的目录，`--listen-address`、`--listen-port` 设置监听端点，`--advertise-host`、`--advertise-port` 设置客户端实际访问的地址。Linux 可使用[用户级单元](../services/signaling/remote-desktop-signaling.service)。默认直连 TCP 端口为 45873。

服务生成的客户端 `signaling.conf` 包含 RDS1 配置和叶证书指纹，须通过可信渠道交给双方。更换叶证书后需重新分发配置，并按新配置为 Host 签发凭据。`signaling.identity` 只保存在服务端。公网反代所用的 `/etc/wrd/signaling.conf` 是服务端设置，两种同名文件的用途和分发范围不同。

## 日志与容量

服务端配置每行一个 `KEY=value`，支持空行和 `#` 注释。显式启动参数优先于对应配置项。示例默认 6 个房间、32 个工作线程，每个来源每分钟最多 60 次建房尝试和 120 次失败领取。根据目标并发一起调整 `MAX_ROOMS`、`MAX_WORKERS`、入口限额和 TURN 容量。日志中的 403 表示建房凭据被拒，429 表示限流，503 表示容量不足。入口代理产生的响应另查 Nginx 日志。

`LOG_FILE` 设置绝对路径，`LOG_LEVEL` 支持 `debug`、`info`、`warning`、`error`。常规部署可用 `info`；排查请求耗时和状态码时使用 `debug`。安装[按日期轮转配置](../services/signaling/logrotate.conf.example)并按日运行 logrotate。示例保留当天及前 13 天，轮转时通过 SIGHUP 重开日志文件。更改 `LOG_FILE` 时同步调整轮转路径及监控采集路径。

## 升级和回滚

先在独立入口和状态目录验证有效、过期及已撤销的建房凭据、满房时续租，以及客户端只允许 TCP 443 时的真实会话。核对两端日志中的 `ICE_SELECTED`、`local=relay remote=relay` 和 `transport=tls`，以及 Viewer 的首帧和连续画面。单独看到 `candidate_protocol=udp` 表示 TURN 分配的中继候选类型，客户端到 TURN 的传输方式见 `transport` 字段。

切换前等活动会话结束并核对待领取的协助码。房间保存在内存中，重启会清空。保留上一版程序、配置和实例身份，以便回滚时维持原有信任与准入。用分钟容量快照、拒绝计数、TURN 分配数和带宽决定放量规模。[验收脚本](testing.md) · [监控与告警](public-monitoring.md)
