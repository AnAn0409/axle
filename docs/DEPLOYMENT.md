# Axle Deployment Guide

**English** | [中文](DEPLOYMENT.zh.md)

How to build, configure, and run Axle services under a supervisor (systemd reference). Target:
**glibc Linux**. TLS/mTLS optional (`AXLE_WITH_TLS`).

## Deployment: intra-domain / cross-domain control-plane and data-plane

```mermaid
flowchart TB
  subgraph VEH["Trusted in-vehicle network"]
    subgraph D1["This domain (domain controller Linux + systemd)"]
      AH["axle_host + business plugin .so<br/>Control + data-plane service: Type=notify · WatchdogSec · CPUQuota"]
      ECU["Intra-domain nodes<br/>Status queries · task dispatch"]
      TOOL["Diagnostic / tooling tools"]
    end
    subgraph D2["Adjacent domain"]
      PEER["Peer domain control + data-plane service"]
    end
  end
  ECU -->|"Intra-domain: HTTP request/response"| AH
  TOOL -->|"localhost / Unix socket"| AH
  PEER <-->|"Cross-domain: service calls · state sync<br/>SSE push · file download (Range/206)"| AH
```

Key point: control-plane and data-plane traffic stays on the trusted in-vehicle network,
**intra-domain or cross-domain**, with `allow_cidr` scoping the allowed subnets. One service per
domain, decoupled from the other software stacks in the domain — when the target it serves
degrades, the control plane can still observe and recover.

---

## 1. Build for production

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=g++
cmake --build build
```

Artifacts:
- `libaxle.a` — static lib (library mode: link into your business binary).
- `libaxle_shared.so` — shared lib (plugin mode: host + plugins link it).
- `axle_host` — generic plugin host.
- `lamps_plugin.so` — interface definition demo.

Strip / package as your platform requires. cpp-httplib, nlohmann/json and fmt are vendored (no
runtime fetch); the client transport **libcurl** is a build *and runtime* dependency — link the
system package (`libcurl4-openssl-dev`, floor **7.68**; rationale in
`docs/adr/0001-libcurl-dependency.md`), or on Windows build a static copy with
`tools/build_curl_zig.sh`. **The target rootfs must ship libcurl** (≥7.68, with a TLS backend if you
use https); a static link folds it into the binary instead.

## 2. Configuration (`axle.json`)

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
  // plugin mode: each entry is a path string, or {path, config_file} (a separate
  // business-config json, loaded relative to axle.json) / {path, config} (inline)
  "plugins": [{ "path": "/opt/myapp/lib/my_plugin.so", "config_file": "myapp.config.json" }]
}
```

Calibration notes:
- `workers` is the **hard in-flight connection cap** (includes idle keep-alive + SSE streams).
  Size it to the profile (default 32 for <64 concurrency); tune against the cgroup CPU budget.
- `keep_alive_timeout_s` bounds idle-connection occupancy — lower it if idle clients pile up.
- `allow_cidr` is network filtering, **not authentication**. Bind the service interface to the
  trusted network; keep `admin` on loopback.
- Config is **fail-fast, no hot reload** — change = restart.

## 3. systemd unit (reference)

`deploy/systemd/axle.service`:

```ini
[Unit]
Description=Axle control-plane service
After=network-online.target
Wants=network-online.target

[Service]
Type=notify
ExecStart=/opt/myapp/bin/axle_host --config /etc/myapp/axle.json
WatchdogSec=10
TimeoutStopSec=12          # MUST exceed drain_timeout + unload budget (§5)
Restart=on-failure
RestartSec=5
CPUQuota=100%              # cgroup limits live HERE, not in axle.json
MemoryMax=64M
NoNewPrivileges=true       # hardening (optional, tune to platform)
ProtectSystem=full

[Install]
WantedBy=multi-user.target
```

- `Type=notify` + `WatchdogSec`: **`axle_host` auto-wires the systemd agent** when `NOTIFY_SOCKET`
  is set — it sends `READY=1` / `WATCHDOG=1` / `STOPPING=1` with no extra code. Library-mode users
  wire it themselves (`srv.platform(&agent)`). On stall the watchdog stops feeding → systemd
  restarts (`Restart=on-failure`).
- **cgroup CPU/memory, restart policy, watchdog grace are the supervisor's job** (this unit), not
  `axle.json`.

## 4. Plugin deployment

- Deploy the generic `axle_host` + `libaxle_shared.so` once (framework package).
- Ship each business plugin as a `.so` built against the **same toolchain / shared libaxle** (C++ ABI).
- List plugins in config `plugins` (a path string, or `{path, config}` / `{path, config_file}`); the host `dlopen`s each and calls `axle_register(srv, config)`, passing the per-plugin business config through opaque.
- The host never `dlclose`s — plugin handler code stays resident for the process lifetime.
- Upgrade a plugin: replace the `.so`, restart the host (no hot reload).
- **`--config`:** `axle_host --config <path>` (equivalent to positional `<path>`). Unknown flag or
  unreadable config → clean exit 2 (no uncaught-exception crash-loop).
- **`strict_plugins` (default true):** any plugin load/symbol failure → exit 3 (fail-fast under the
  supervisor); set `false` for lenient skip. A half-started host is worse than a restart.

## 5. Graceful shutdown / upgrade

On `SIGTERM` the host runs the six-step drain:
1. healthz red, watchdog stops feeding;
2. stop accepting;
3. `on_drain` hooks (SSE still legal — push final events);
4. close all SSE streams;
5. wait in-flight requests up to `drain_timeout_ms`;
6. `on_unload` hooks → exit.

### Process lifecycle: six-step bounded drain + watchdog

```mermaid
stateDiagram-v2
  [*] --> Starting: axle_host starts
  Starting --> Running: sd_notify READY=1<br/>(systemd Type=notify)
  Running --> Running: feed WATCHDOG<br/>executor stall → stop feeding → systemd restart
  Running --> Draining: SIGTERM
  Draining --> [*]: six steps done, bounded exit
  note right of Draining
    1 healthz red + watchdog stops feeding
    2 stop accepting new connections
    3 on_drain: SSE still legal, push final events
    4 close all streams
    5 wait for in-flight requests (drain_timeout)
    6 on_unload: release resources
      over budget → abandon cleanup and exit
      (always finish gracefully before TimeoutStop)
  end note
```

**Budget inequality:** keep `drain_timeout_ms` + unload-hook time below `TimeoutStopSec` (not
validated at startup — size it yourself); systemd `SIGKILL` is the last resort. Set
`TimeoutStopSec` accordingly (e.g. drain 8s + unload 2s → TimeoutStopSec 12s).

Rolling upgrade: stop old instance (drains in-flight), start new. Clients reconnect SSE via
`Last-Event-ID` + snapshot reconciliation.

## 6. Observability in production

- Scrape `http://127.0.0.1:18081/metrics` (Prometheus): request counts by route/status, latency histogram, in-flight + per-executor pending/stalled gauges, timeout / cancel / rate-limit / reject counters, SSE drops.
- `http://127.0.0.1:18081/healthz` for liveness/readiness (running/draining).
- `http://127.0.0.1:18081/threadz` for thread budget + executor queue watermarks (first debug stop).
- Structured access-log (rid, reason, cancel) + slow-request WARN to stdout → journald.

## 7. Security checklist

- TLS/mTLS available (`AXLE_WITH_TLS`, OpenSSL ≥3.0, §9); if the control plane crosses a trust
  boundary, terminate TLS in a sidecar/proxy.
- `allow_cidr` ≠ auth; business auth via `srv.use(...)`.
- Admin transport on loopback; examples bind loopback.
- Package signing / anti-rollback / secure install are the business's responsibility.

## 8. Validation scripts (run on a Linux / systemd host)

- **Soak / leak test** — `tools/soak.sh [duration_sec] [svc_port] [admin_port]`: runs load,
  checks request success, healthz stays running, **thread-count stability (no thread leak)** and
  **RSS stability (no memory leak)**, prints the `/threadz` budget. Quick: `tools/soak.sh 60`;
  24h: `tools/soak.sh 86400`. Uses `/proc` (Linux).
- **systemd integration** — `tools/systemd_test.sh [BIN] [PLUGIN.so]`: host mode, defaults to
  `axle_host` + the `stall_plugin` fixture (provides `/stall`). Needs a systemd user session
  (Ubuntu/VM/WSL2); set `AXLE_SYSTEMD_SYSTEM=1` for system scope via sudo (CI). Verifies READY →
  active, watchdog feed, stall → **restart (NRestarts ≥ 1)**.
- **SDK consume** — `tools/ci/sdk_consume.sh`: package → extract → demo compile + host curl →
  scaffold generate/build/ctest/curl/zero-maintenance.
- **Bare-process respawn** — `tools/respawn.sh`: backoff crash-respawn wrapper when no systemd.
- **Sanitizers** — CI runs ASan / UBSan / TSan (`-DAXLE_SANITIZER=address|undefined|thread`); locally
  `cmake -DAXLE_SANITIZER=thread ... && ctest` to catch data races.

**Procedure (Ubuntu 20.04+ x86_64, ideally with systemd):**

```sh
sudo apt update && sudo apt install -y g++ cmake ninja-build git curl libcurl4-openssl-dev
git clone https://github.com/AnAn0409/axle.git && cd axle
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build
(cd build && ctest --output-on-failure)                 # all tests
# sanitizers (repeat for address / undefined):
cmake -S . -B build-tsan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DAXLE_SANITIZER=thread
cmake --build build-tsan && (cd build-tsan && ctest --output-on-failure)
bash tools/soak.sh 60                                    # thread/RSS stability
bash tools/systemd_test.sh                               # watchdog restart (NRestarts >= 1)
bash tools/ci/sdk_consume.sh                             # SDK end-to-end
```

Focus: sanitizer races, soak thread/memory leaks, systemd `NRestarts`, SDK runnability.
**WSL2:** enable systemd in `/etc/wsl.conf` (`[boot] systemd=true`), then `wsl --shutdown`.

## 9. TLS / mTLS (production channel security)

Build with `-DAXLE_WITH_TLS=ON` (links OpenSSL). Config:

```jsonc
{ "tls": { "cert": "/etc/axle/server.crt", "key": "/etc/axle/server.key",
           "client_ca": "/etc/axle/ca.crt" } }   // client_ca => mTLS (client cert verified)
```

- Server presents `cert`/`key`; `client_ca` enables client-certificate verification (mTLS).
- Client cert CN is exposed as `req.peer_cert_subject` for auth middleware.
- Client: `cli.set_tls("/etc/axle/ca.crt")` → https + server-cert verification.
- **Two independent TLS gates:** *server* TLS needs `-DAXLE_WITH_TLS=ON` (OpenSSL); *client* TLS rides
  on libcurl's own backend (OpenSSL, Schannel, ...). End-to-end https needs both — building the server
  with TLS does not give the client https, or vice versa.
- **Network note:** a device network ≠ trusted network. Installation/switching operations need
  channel-level identity + anti-replay (mTLS gives both). Certificate lifecycle (provisioning,
  renewal/re-sign, key destruction) and time-sync gating (reject TLS before the clock is valid)
  are platform engineering tasks.
- Without `AXLE_WITH_TLS`, `tls` config is ignored and the server is plaintext (trusted-network only).
- CI: `tls` job builds with OpenSSL + runs `tools/ci/tls_smoke.sh` (throwaway CA, mTLS handshake).

## 10. Platform hardening

- **aarch64 cross-compile**: CI builds with `aarch64-linux-gnu-g++` (`CMAKE_SYSTEM_NAME=Linux`,
  `CMAKE_SYSTEM_PROCESSOR=aarch64`). libcurl is required, so CI first cross-builds a minimal static
  aarch64 libcurl (HTTP-only) and points `CMAKE_PREFIX_PATH` at it — supply your own arm64 libcurl the
  same way. Verify on the target board; vendored httplib warns 32-bit is unsupported — confirm target
  bitness first.
- **Resource budgeting**: thread-per-connection + full request/response body in memory (default 8MB
  cap). Size `workers` to the device RAM red line; measure RSS via `tools/soak.sh`. file sink disk
  budget = `rotate_mb × keep` (default 16MB×4).
- **Respawn**: under systemd use `Restart=on-failure`; bare process use `tools/respawn.sh <bin>` (backoff).
- **Power-loss consistency**: in-flight job persistence/recovery is the business's responsibility
  (framework manages HTTP lifecycle only). Define job-state write-ahead/recovery in the service.
