# Axle 部署指南

[English](DEPLOYMENT.md) | **中文**

如何在监管者（systemd 参考）下构建、配置、运行 Axle 服务。目标：**glibc Linux**。TLS/mTLS 可选
（`AXLE_WITH_TLS`）。

## 部署定位：域内 / 跨域控制面与数据面

```mermaid
flowchart TB
  subgraph VEH["车内可信网络"]
    subgraph D1["本域（域控 Linux + systemd）"]
      AH["axle_host + 业务插件 .so<br/>控制面+数据面服务: Type=notify · WatchdogSec · CPUQuota"]
      ECU["域内节点<br/>状态查询 · 任务派发"]
      TOOL["诊断/工装工具"]
    end
    subgraph D2["相邻域"]
      PEER["对端域控制面+数据面服务"]
    end
  end
  ECU -->|"域内: HTTP 请求/应答"| AH
  TOOL -->|"localhost / Unix socket"| AH
  PEER <-->|"跨域: 服务调用 · 状态同步<br/>SSE 回推 · 文件下载(Range/206)"| AH
```

要点：控制面与数据面流量只发生在**域内或跨域**的可信车内网络，`allow_cidr` 圈定网段；一个域起一个服务，与域内其它软件栈解耦——被服务对象降级时，控制面仍可观测与恢复。

---

## 1. 生产构建

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=g++
cmake --build build
```

产物：
- `libaxle.a` — 静态库（库模式：链入业务 bin）。
- `libaxle_shared.so` — 共享库（插件模式：host + 插件链接它）。
- `axle_host` — 通用插件宿主。
- `lamps_plugin.so` — 接口定义文件 demo。

按平台需要 strip/打包。cpp-httplib、nlohmann/json、fmt 已 vendored（运行期无需联网拉取）；客户端传输
**libcurl** 是构建*兼运行期*依赖——链系统包（`libcurl4-openssl-dev`，下限 **7.68**；理由见
`docs/adr/0001-libcurl-dependency.md`），Windows 上用 `tools/build_curl_zig.sh` 编静态版。**目标 rootfs
必须带 libcurl**（≥7.68，用 https 则需 TLS 后端）；静态链接则把它打进二进制。

## 2. 配置（`axle.json`）

```jsonc
{
  "schema_version": 1,
  "transports": [
    { "id": "svc", "type": "http1", "bind": "10.0.0.12", "port": 18080,
      "workers": 32, "backlog": 64, "keep_alive_timeout_s": 5,
      "read_timeout_ms": 15000, "write_timeout_ms": 10000, "max_body_bytes": 8388608 }
  ],
  "admin": { "enabled": true, "bind": "127.0.0.1", "port": 18081, "workers": 4 },
  "security": { "allow_cidr": ["10.0.0.0/24", "127.0.0.1/32"] },
  "rate_limit_per_sec": 100,
  "lifecycle": { "stall_threshold_ms": 5000, "shutdown": { "drain_timeout_ms": 8000 } },
  "slow_request_ms": 3000,
  // 插件模式：每项为路径字符串，或 {path, config_file}（独立业务配置 json，相对 axle.json 加载）/ {path, config}（内联）
  "plugins": [{ "path": "/opt/myapp/lib/my_plugin.so", "config_file": "myapp.config.json" }]
}
```

标定要点：
- `workers` 是**在途连接硬上限**（含空闲 keep-alive + SSE 流）。按画像标定（<64 并发默认 32），
  参照 cgroup CPU 预算调。
- `keep_alive_timeout_s` 封顶空闲连接占用——空闲客户端堆积时调低。
- `allow_cidr` 是网络过滤，**不是认证**。服务口绑可信网络；admin 留回环。
- 配置**快速失败、无热加载**——改 = 重启。

## 3. systemd unit（参考）

`deploy/systemd/axle.service`：

```ini
[Unit]
Description=Axle control-plane service
After=network-online.target
Wants=network-online.target

[Service]
Type=notify
ExecStart=/opt/myapp/bin/axle_host --config /etc/myapp/axle.json
WatchdogSec=10
TimeoutStopSec=12          # 必须大于 drain_timeout + unload 预算（§5）
Restart=on-failure
RestartSec=5
CPUQuota=100%              # cgroup 限额在这里，不在 axle.json
MemoryMax=64M
NoNewPrivileges=true       # 加固（可选，按平台调）
ProtectSystem=full

[Install]
WantedBy=multi-user.target
```

- `Type=notify` + `WatchdogSec`：**`axle_host` 在 `NOTIFY_SOCKET` 非空时自动接 systemd agent**——
  无需额外代码即发 `READY=1`/`WATCHDOG=1`/`STOPPING=1`。库模式用户自己接（`srv.platform(&agent)`）。
  卡死时 watchdog 停喂 → systemd 重启（`Restart=on-failure`）。
- **cgroup CPU/内存、重启策略、watchdog 宽限归监管者**（本 unit），不在 `axle.json`。

## 4. 插件部署

- 通用 `axle_host` + `libaxle_shared.so` 部署一次（框架包）。
- 每个业务插件编成 `.so`，用**同一工具链/共享 libaxle**（C++ ABI）。
- config `plugins` 列出插件（路径字符串，或 `{path, config}` / `{path, config_file}`）；host `dlopen` 每个并调 `axle_register(srv, config)`，把每插件的业务配置原样透传。
- host 不 `dlclose`——插件 handler 代码进程生命周期内常驻。
- 升级插件：替换 `.so`，重启 host（无热加载）。
- **`--config`**：`axle_host --config <path>`（等价位置参 `<path>`）。未知 flag 或配置不可读 →
  干净退出 2（不会未捕获异常崩溃循环）。
- **`strict_plugins`（默认 true）**：任一插件加载/符号失败 → 退出 3（监管者下 fail-fast）；设
  `false` 宽松跳过。半残启动比重启更危险。

## 5. 优雅停机 / 升级

`SIGTERM` 触发六步排空：
1. healthz 置红、watchdog 停喂；
2. 停 accept；
3. `on_drain` 钩子（SSE 仍合法——推 final event）；
4. 关全部 SSE 流；
5. 等在途请求至 `drain_timeout_ms`；
6. `on_unload` 钩子 → 退出。

### 进程生命周期：六步有界排空 + watchdog

```mermaid
stateDiagram-v2
  [*] --> Starting: axle_host 启动
  Starting --> Running: sd_notify READY=1<br/>(systemd Type=notify)
  Running --> Running: 喂 WATCHDOG<br/>executor stall → 停喂 → systemd 重启
  Running --> Draining: SIGTERM
  Draining --> [*]: 六步完成，有界退出
  note right of Draining
    1 healthz 置红 + watchdog 停喂
    2 停止接新连接
    3 on_drain:SSE 仍合法，推终止事件
    4 关闭全部流
    5 等在途请求收尾（drain_timeout）
    6 on_unload:资源释放
      超预算即放弃收尾退出
      （永远比 TimeoutStop 先体面结束）
  end note
```

**预算不等式：** `drain_timeout_ms` + unload 钩子耗时须小于 `TimeoutStopSec`（启动不校验，自行定容）；
systemd `SIGKILL` 为最后兜底。据此设 `TimeoutStopSec`（如 drain 8s + unload 2s → TimeoutStopSec 12s）。

滚动升级：停旧实例（排空在途）→ 起新。客户端经 `Last-Event-ID` + 快照对账重连 SSE。

## 6. 生产观测

- 抓 `http://127.0.0.1:18081/metrics`（Prometheus）：按路由/状态请求计数、时延直方图、in-flight 与各 executor pending/stalled gauge、超时/取消/限流/拒绝计数、SSE 丢弃。
- `http://127.0.0.1:18081/healthz` 探活/就绪（running/draining）。
- `http://127.0.0.1:18081/threadz` 线程账单 + 执行组队列水位（排障第一入口）。
- 结构化 access-log（rid/reason/cancel）+ 慢请求 WARN → stdout → journald。

## 7. 安全检查清单

- 已有 TLS/mTLS（`AXLE_WITH_TLS`，OpenSSL ≥3.0，§9）；控制面跨信任边界时，在 sidecar/代理终结 TLS。
- `allow_cidr` ≠ 认证；业务鉴权经 `srv.use(...)`。
- admin 口绑回环；示例绑回环。
- 包签名/防降级/安全安装归业务责任。

## 8. 验证脚本（在 Linux / systemd 主机跑）

- **soak / 泄漏测试** — `tools/soak.sh [时长秒] [svc端口] [admin端口]`：跑负载，检查请求成功、
  healthz 持续 running、**线程数稳定（无线程泄漏）**、**RSS 稳定（无内存泄漏）**，打印 `/threadz` 账单。
  快速：`tools/soak.sh 60`；24h：`tools/soak.sh 86400`。用 `/proc`（Linux）。
- **systemd 集成** — `tools/systemd_test.sh [BIN] [PLUGIN.so]`：host 模式，默认 `axle_host` +
  `stall_plugin` fixture（提供 `/stall`）。需 systemd 用户会话（Ubuntu/VM/WSL2）；
  设 `AXLE_SYSTEMD_SYSTEM=1` 走 sudo 系统级（CI）。验证 READY→active、喂狗、卡死→**重启（NRestarts ≥ 1）**。
- **SDK 消费** — `tools/ci/sdk_consume.sh`：打包→解压→demo 编译 + host curl→脚手架
  生成/构建/ctest/curl/零维护。
- **裸进程 respawn** — `tools/respawn.sh`：无 systemd 时的退避崩溃重启包装。
- **Sanitizer** — CI 跑 ASan/UBSan/TSan（`-DAXLE_SANITIZER=address|undefined|thread`）；本地
  `cmake -DAXLE_SANITIZER=thread ... && ctest` 抓数据竞争。

**步骤（Ubuntu 20.04+ x86_64，最好带 systemd）：**

```sh
sudo apt update && sudo apt install -y g++ cmake ninja-build git curl libcurl4-openssl-dev
git clone https://github.com/AnAn0409/axle.git && cd axle
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build
(cd build && ctest --output-on-failure)                 # 全部测试
# sanitizer（address / undefined 各重复一遍）：
cmake -S . -B build-tsan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DAXLE_SANITIZER=thread
cmake --build build-tsan && (cd build-tsan && ctest --output-on-failure)
bash tools/soak.sh 60                                    # 线程/RSS 稳定
bash tools/systemd_test.sh                               # watchdog 重启（NRestarts >= 1）
bash tools/ci/sdk_consume.sh                             # SDK 端到端
```

重点：sanitizer race、soak 线程/内存泄漏、systemd `NRestarts`、SDK 可跑性。
**WSL2：** `/etc/wsl.conf` 开 systemd（`[boot] systemd=true`），再 `wsl --shutdown`。

## 9. TLS / mTLS（量产信道安全）

用 `-DAXLE_WITH_TLS=ON` 构建（链 OpenSSL）。配置：

```jsonc
{ "tls": { "cert": "/etc/axle/server.crt", "key": "/etc/axle/server.key",
           "client_ca": "/etc/axle/ca.crt" } }   // client_ca => mTLS（验证客户端证书）
```

- 服务端出示 `cert`/`key`；`client_ca` 启用客户端证书验证（mTLS）。
- 客户端证书 CN 经 `req.peer_cert_subject` 暴露给鉴权中间件。
- 客户端：`cli.set_tls("/etc/axle/ca.crt")` → https + 服务端证书验证。
- **两道独立 TLS 门槛：** *服务端* TLS 需 `-DAXLE_WITH_TLS=ON`（OpenSSL）；*客户端* TLS 走 libcurl
  自带的后端（OpenSSL、Schannel 等）。端到端 https 两者都要开——只给服务端开 TLS 不会让客户端有 https，反之亦然。
- **网络注意：** 设备网 ≠ 可信网。安装/切换类操作需信道级身份 + 防重放（mTLS 一次给全）。证书生命
  周期（初始置备、续期重签、密钥销毁）与校时门控（时钟有效前拒绝 TLS）是平台配套工程。
- 未开 `AXLE_WITH_TLS` 时 `tls` 配置被忽略，服务明文（仅可信网络）。
- CI：`tls` job 用 OpenSSL 构建 + 跑 `tools/ci/tls_smoke.sh`（临时 CA，mTLS 握手）。

## 10. 平台加固

- **aarch64 交叉编译**：CI 用 `aarch64-linux-gnu-g++`（`CMAKE_SYSTEM_NAME=Linux`、
  `CMAKE_SYSTEM_PROCESSOR=aarch64`）。libcurl 必需，CI 先交叉编一个最小静态 aarch64 libcurl
  （HTTP-only）并用 `CMAKE_PREFIX_PATH` 指向它——你也照此提供 arm64 libcurl。在目标板验证；
  vendored httplib 警告 32 位不支持——先确认目标位宽。
- **资源定容**：每连接一线程 + 请求响应体全量进内存（默认 8MB 上限）。按设备 RAM 红线定 `workers`；
  用 `tools/soak.sh` 测 RSS。file sink 磁盘预算 = `rotate_mb × keep`（默认 16MB×4）。
- **respawn**：systemd 用 `Restart=on-failure`；裸进程用 `tools/respawn.sh <bin>`（退避）。
- **掉电一致性**：在途任务落盘/恢复归业务责任（框架只管 HTTP 生命周期）。在服务里定义任务状态
  预写/恢复策略。
