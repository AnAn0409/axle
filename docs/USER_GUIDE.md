# Axle User Guide

**English** | [中文](USER_GUIDE.zh.md)

Axle is a C++17 HTTP framework for **embedded device services** on trusted device networks,
separating a **control plane** (small, bounded-concurrency JSON commands) from a **data plane**
(bulk / streaming transfer: server file download with Range/206, and client streaming / resumable
download / SSE). One libcurl client spans both planes; metrics — the server's Prometheus `/metrics`
latency histogram and the client's per-call `elapsed_ms` — are cross-cutting, not data-plane-specific.
This guide covers building, the API, configuration, examples, and limits.

> TLS/mTLS available (`AXLE_WITH_TLS`, OpenSSL ≥3.0); business auth via `use()`.
> `allow_cidr` is network filtering, not authentication.

## Architecture: prebuilt SDK + generation + fill-in bodies

```mermaid
flowchart TB
  subgraph BIZW["Business side (only two things)"]
    Y["Interface definition lamps.openapi.yaml<br/>endpoints + data structures"]
    FILL["*_processor.cpp method bodies<br/>+ extend hook"]
    CONFJSON["axle.json (ports / plugin list)"]
  end
  subgraph TOOLCH["Toolchain (platform-maintained)"]
    GEN["axle-gen<br/>routes.gen + dto.gen + skeleton"]
    CMAKE["cmake → lamps_plugin.so"]
  end
  subgraph SDK["Axle SDK (prebuilt; business never compiles the framework)"]
    HOST["axle_host fixed binary"]
    SHARED["libaxle_shared.so"]
  end
  Y --> GEN
  GEN --> FILL
  FILL --> CMAKE
  CMAKE -->|"dlopen + axle_register"| HOST
  SHARED --> HOST
  CONFJSON --> HOST
```

main / threads / lifecycle / protocol handling all live in the SDK; the business deliverable is
one `.so` + one config line.

---

## 1. When to use / when NOT to use

**Use** for: low concurrency (tens of connections), small control messages, request/response,
accepted long jobs with SSE progress, resumable file download, supervised processes (systemd),
same-host IPC (Unix sockets).

**Do NOT use** for: public-internet services, high concurrency/throughput, streaming/multipart
**upload**, HTTP/2 or WebSocket, or a full web framework (templating/ORM/sessions).
(Data-plane **download** / Range / streaming receive is supported.)

---

## 2. Build

Target: **glibc Linux, C++17** (GCC ≥9 / Clang ≥9, CMake ≥3.16). cpp-httplib, nlohmann/json and fmt are
vendored at pinned commits. The client transport is **libcurl** (required): on Linux install
`libcurl4-openssl-dev`. TLS/mTLS optional via `-DAXLE_WITH_TLS=ON` (OpenSSL ≥3.0).

### Linux / CI

```sh
cmake -S . -B build -G Ninja -DCMAKE_CXX_COMPILER=g++    # or clang++
cmake --build build
(cd build && ctest --output-on-failure)                  # all tests
```

### Bootstrap on a host without a toolchain (e.g. Windows)

```sh
python -m pip install ziglang cmake ninja
# libcurl is required; build a static Schannel copy with the same zig toolchain
# (same compiler => no ABI/header conflict, static => no DLL hell, Schannel => no OpenSSL):
bash tools/build_curl_zig.sh                       # -> third_party/curl-prefix
python -m cmake -S . -B build -G Ninja \
  -DCMAKE_CXX_COMPILER=cmake/zig-cxx.bat \
  -DCMAKE_AR=cmake/zig-ar.bat -DCMAKE_RANLIB=cmake/zig-ranlib.bat \
  -DCMAKE_PREFIX_PATH=third_party/curl-prefix \
  -DCMAKE_MAKE_PROGRAM=<path-to-ninja>
python -m cmake --build build
```

`cmake/zig-*.bat` wrap `python -m ziglang`. On Linux use a native compiler or a shell wrapper.

### Link Axle in your project

Axle builds a static library `libaxle`. With CMake FetchContent or a subdirectory:

```cmake
add_subdirectory(axle)
target_link_libraries(your_app PRIVATE axle)   # PUBLIC headers: include/axle
```

---

## 3. Quickstart

The generator-first flow (full walkthrough in the [README](../README.md)):

```sh
# prerequisite: build the framework (§2) or install the SDK — axle_host comes from there
bash tools/new_service.sh mysvc 18080 . && cd mysvc
# edit mysvc.openapi.yaml (paths, x-axle-kind, schemas), then generate:
python3 ../tools/axle_gen.py mysvc.openapi.yaml --name mysvc --out . --init
# fill src/*_processor.cpp bodies + include/mysvc_store.h state, then build + run:
cmake -S . -B build -G Ninja -Daxle_DIR=<sdk>/lib/cmake/axle && cmake --build build
../build/axle_host --config axle.json
```

`axle::Config::load("axle.json")` reads a config file (fail-fast on invalid input).

---

## 4. API reference

### Request pipeline

```mermaid
flowchart LR
  A["HTTP request"] --> B{"CIDR allow-list"}
  B -- no --> R1["403"]
  B -- yes --> C{"Token-bucket rate limit"}
  C -- over --> R2["429"]
  C -- pass --> D["Middleware chain srv.use()<br/>auth / business gates"]
  D -- reject --> R3["401 / custom"]
  D -- pass --> E{"Route match"}
  E -- no path --> R4["404"]
  E -- method mismatch --> R5["405 + Allow"]
  E -- hit --> F{"JSON codec guard"}
  F -- bad body --> R6["400 (business never sees bad packets)"]
  F -- pass --> G{Execution mode}
  G -- sync --> H1["Bounded worker pool<br/>incl. idle keep-alive / SSE"]
  G -- async --> H2["Executor group<br/>first-Finish-wins · 504 on timeout"]
  G -- sse --> H3["Per-stream bounded queue<br/>tiered overflow"]
  H1 --> I["Handler body"]
  H2 --> I
  H3 --> I
  I --> J["Status → HTTP mapping<br/>handler throw → 500, stays alive"]
```

### SSE backpressure: tiered overflow, no silent drop

```mermaid
flowchart TB
  P["Producer (executor thread)"] -->|"send(class, event, data)"| Q{"Per-stream queue full?"}
  Q -- no --> EN["Enqueue, auto incrementing id"]
  Q -- yes --> CL{Event class}
  CL -- progress --> D1["Evict oldest progress<br/>new value delivered · dropped++"]
  CL -- snapshot --> D2["Drop the new snapshot<br/>old snapshot still represents state"]
  CL -- "state_changed / result" --> D3{"Can evict a progress?"}
  D3 -- yes --> EN
  D3 -- "no · result" --> D4["Close stream explicitly<br/>force reconnect reconcile, no fake delivery"]
  D3 -- "no · state_changed" --> D5["Return Full<br/>caller handles immediately"]
  EN --> W["Engine write loop"] --> NET["Network"]
  D1 --> EN
  D2 --> M["Drop counter → /metrics"]
```

Overload policy (block / reject / drop) must be **visible and owned**; drops are always explicit
(counter + cursor reconcile) — the framework never pretends nothing was dropped.

### Server

```cpp
axle::Server srv(cfg);
srv.get(path, handler);  srv.post(path, handler);
srv.put(path, handler);  srv.del(path, handler);  srv.patch(path, handler);
srv.route("GET", path, handler);     // generic
srv.use(middleware);                  // pre-handler middleware (auth / custom)
srv.sse(path, stream_handler);        // SSE stream route
srv.async_route("GET", path, async_handler, deadline_ms);  // async: pending + Completion
srv.executor("jobs");                 // bounded background group (.post(fn))
srv.platform(&agent);                 // optional supervisor agent (watchdog/notify)
srv.on_start(fn); srv.on_drain(fn); srv.on_unload(fn);     // lifecycle hooks
srv.run();                            // blocks
srv.stop();                           // request stop
srv.is_running();
```

In the generator-first flow the **generated route table calls these registration methods**; you write
handler bodies (`void(const Request&, Response&)`, plus SSE/async variants) and the `extend` hook.
The API above is reference for filling bodies and the hook — not a hand-registration tutorial.

### Request

| Accessor | Meaning |
|---|---|
| `req.method`, `req.path` | method; path (service prefix stripped) |
| `req.param("id")` | path parameter from `{id}` |
| `req.query("key")` | query-string value |
| `req.header("X-Foo")` | header (case-insensitive) |
| `req.body` | request body (string) |
| `req.content_type` | Content-Type |
| `req.last_event_id` | SSE `Last-Event-ID` (passthrough) |
| `req.ctx` | request context (request-id, cancellation) |

### Response

```cpp
res.status(202);                       // HTTP status
res.header("Location", "/jobs/42");
res.json({{"id", 42}});                // application/json
res.text("hello");                     // text/plain
res.body(data, "application/octet-stream");
res.file(path, "text/plain");          // data plane: stream a file (Range/206, see below)
res.error(axle::Status(axle::Code::kNotFound));   // maps Code -> HTTP + error body
```

**Data plane — `res.file(path, content_type="")`** streams a file from disk: the engine mmap's and
serves it in chunks (flat memory regardless of size) and handles `Range`/206 (resumable download),
`Content-Range`, 404 (missing file) and 416 (unsatisfiable range) automatically. An empty
content-type auto-detects MIME from the extension. Always guard the path against traversal (reject
`..` and separators) before serving a caller-supplied name.

### Routing & errors

- Path parameters: `/ops/{id}`, `/entities/{e}/areas/{a}` (multiple params supported).
- No route → **404**. Path hit but method mismatch → **405 + `Allow`**.
- JSON body parse failure → **400**. Unregistered Content-Type → **415**. Body over limit → **413**.
- Handler exceptions are caught → **500** (never cross the framework boundary).
- Default error body: `{"code", "message", "request_id"}`.

### Middleware / filter

`srv.use(mw)` registers a pre-handler middleware; `mw` is `Status(const Request&, Response&)`,
non-Ok short-circuits. Built in:
- **CIDR filter**: config `security.allow_cidr` (e.g. `["10.0.0.0/8"]`); non-allowed peer → **403**.
- **Rate limit**: config `rate_limit_per_sec` (token bucket); over limit → **429 + Retry-After**.
- **Auth**: business registers via `use()` (check header, return `kUnauthenticated` → 401).

### Outbound client (libcurl)

```cpp
axle::Client cli("127.0.0.1", 18080);
cli.set_idempotency_key("op-42");          // Idempotency-Key header
auto r = cli.post("/jobs", "{}", "application/json", /*retries=*/2);  // retry + timeout
double ms = r.elapsed_ms;                  // per-call latency (CURLINFO_TOTAL_TIME_T)

// data plane: stream a body chunk by chunk (constant memory; return false to abort)
cli.get_stream("/jobs/42/log", [](std::string_view c, uint64_t got, uint64_t total){ return true; });
// data plane: download to a file; opts.resume continues a partial file via Range/206
axle::CallOpts opts; opts.resume = true;
cli.download("/jobs/42/artifact", "/tmp/artifact.bin", opts);

// push every call's latency/size to a metrics sink
cli.set_metrics_callback([](const axle::Client::Metric& m){
  /* m.method, m.path, m.status, m.elapsed_ms, m.bytes, m.ok */ });

axle::EventSource es("127.0.0.1", 18080, "/jobs/42/events");
es.on_event([](const std::string& ev, const std::string& data, const std::string& id){ /*...*/ });
es.start();   // SSE parse + auto-reconnect + Last-Event-ID
```
`Result` carries `status` (0 = transport failure), `body`, `elapsed_ms`, `bytes` and `error`.
Unary `get`/`post` retry only on transport failure / 5xx (4xx not retried); `get_stream`/`download`
are not retried — the caller owns replay, and `download` with `resume` covers restarts. Snapshot
reconciliation on reconnect is the business's job. **Trace:** `cli.set_request_id(rid)` sends
`X-Request-ID`; the server adopts an incoming `X-Request-ID` as the request rid, linking the chain.

Quick reference:

| API | Notes |
|---|---|
| `get(path, retries=0)` / `post(path, body, content_type="application/json", retries=0)` | unary; retry on transport failure / 5xx |
| `get_stream(path, Receiver, CallOpts={})` / `download(path, dest_path, CallOpts={})` | data plane; not retried |
| `CallOpts` | `timeout_ms` (0 => client default, 5000 ms), `headers` (extra `"Name: Value"` request headers), `resume` + `if_range` (resumable download; `if_range` carries a saved ETag), `follow` + `max_redirects` (follow 3xx; Authorization drops cross-host) |
| `Result` | `status` / `body` / `elapsed_ms` / `bytes` / `error` / `ok()` (2xx) |
| `Metric.ok` | got an HTTP response (`status != 0`) — not necessarily 2xx |
| Settings | `set_idempotency_key(key)`, `set_request_id(rid)`, `set_default_headers({"Name: Value", ...})` (sent on every call, e.g. Authorization), `set_tls(ca_cert_path)`, `set_timeout_ms(ms)`, `set_metrics_callback(fn)` |
| `EventSource(host, port, path)` | `on_event(fn)`, `set_tls(ca)`, `start()`, `stop()` |

**Download contract:** `download` is not retried; on failure the partial file stays at `dest_path`
(resume continues it, or delete it). With `resume=true` it sends `Range` and appends the 206
remainder — but a 206 whose `Content-Range` start mismatches the offset, or a 416 (the file shrank),
discards the partial and re-fetches in full. Resume assumes the file is unchanged; pass `if_range`
(a saved ETag) so a changed file yields a 200 (full restart) instead of a corrupting splice.
Data-plane calls (`download`/`get_stream`) use no fixed total deadline: connect 5s, abort if stalled
(< ~1 KiB/s for 30s), 30-min cap (`CallOpts.timeout_ms` overrides).

### Plugin delivery

The scaffold's `plugin_entry.cpp` exports `axle_register(srv, config)`, which calls the generated
route table (then your `extend` hook). Build it as a MODULE linking `axle_shared`, list the `.so` in
config `plugins`, run `./axle_host --config axle.json`. Each `plugins` entry is a path string,
`{"path", "config"}` (inline), or `{"path", "config_file"}` (a separate json loaded relative to
axle.json); the host hands that opaque config straight to `axle_register`, so a service reads its own
settings (e.g. `config.get<MyCfg>()` into its store) and the framework never interprets it. Plugins share the host's toolchain / shared libaxle (C++ ABI); the host never
dlcloses. See `examples/lamps_service`.

### Logging

Pluggable `ILogSink` (stdout/file/null), separate from the platform agent. Framework logs
(access/slow/lifecycle) go through `Logger` (fmt-formatted, rid-correlated). access-log carries
`reason` attribution + `cancel` field; requests over `slow_request_ms` → WARN.

---

## 5. Writing a business service

Axle is a framework, not an application scaffold: it provides transport, routing,
bounded execution, SSE, and lifecycle. **How you organize business code is a convention,
not a framework layer.** This chapter is the conventions you must follow so the framework's
guarantees hold. Copy [`examples/lamps_service`](../examples/lamps_service) as your
starting point (see the [README](../README.md)).

### 5.1 Concurrency: handlers run in parallel

Sync handlers execute **concurrently** on a bounded thread pool (one pool serves all
routes). The framework does NOT serialize calls for you. Therefore:

- Any business class held by handlers **must be thread-safe**: guard mutable state with
  a mutex, or make it stateless. `LampsStore` in the example guards its state with `std::mutex`.
- Do not assume "one request at a time". A stateful class without locking is a data race —
  and the bug is in your code, not the framework.

### 5.2 Capture: value-capture `shared_ptr`, never reference

A handler may outlive the registration scope (async tasks, SSE pushed from executor
threads). Capture long-lived objects **by value as `shared_ptr`**:

```cpp
auto store = std::make_shared<LampsStore>();
exec.post([store]{ /* use store safely on an executor thread, after the handler returns */ });
```

**Never reference-capture** a local object (`[&]`) into a task the pool or an executor
runs later — it dangles. `Executor` and `SseStream` are copyable owned handles; value-capture
them too.

### 5.3 Organization: class-per-module + thin handlers

Convention (the framework imposes no Controller/Service split):

- One processor class per command (path), with a handler per HTTP method; all share a
  constructor-injected `<Name>Store` for shared state.
- Handlers stay **thin**: parse request → call the service → write response.
- The **generated route table** registers every interface definition operation. Your only hand-written
  registration point is the `extend(Server&)` hook (auth middleware / special endpoints).

### 5.4 Cancellation & deadlines

- `async_route(method, path, handler, deadline_ms)`: the handler posts work and returns
  `kOk` (pending). The first `Completion::Finish` wins; later Finish calls are no-ops.
- If no Finish within `deadline_ms`, the engine returns **504**. Write the Response **before**
  calling `Finish` — the engine reads it only after Finish; on timeout it finalizes from a separate
  Response and ignores the task's, so a late write is race-free (and shared-owned, no use-after-free).
- **Client disconnect does NOT cancel an already-accepted task.** The job keeps running;
  poll `Request::client_disconnected()` / `SseStream::alive()` for cooperative checkpoints.

#### Accepted job + SSE progress (the control-plane shape)

```mermaid
sequenceDiagram
  participant C as Caller (upper node / peer domain)
  participant H as axle_host
  participant X as executor + business task
  C->>H: POST /jobs
  H-->>C: 202 + Location: /jobs/42
  Note over H,X: Task decoupled from connection<br/>client disconnect does not cancel accepted task
  C->>H: GET /jobs/42 (poll reconcile)
  H-->>C: 200 {pct: 60}
  C->>H: SSE /jobs/42/events (Last-Event-ID: 57)
  X-->>H: progress event 58...
  H-->>C: progress (with incrementing id)
  X-->>H: final event
  H-->>C: result + close stream
  Note over C: After disconnect: auto-reconnect with cursor<br/>business pulls snapshot to reconcile (framework guarantees<br/>ordered ids, visible drops, definite outcome)
```

This is the accept + poll + SSE business shape (sync handler returns 202, executor runs the task);
`x-axle-kind: async` is another convenience (accept → Completion → 200 within deadline / 504 on timeout).

#### Cancellation propagation: Ctx tree (cooperative, one-way cascade)

```mermaid
flowchart TD
  ROOT["Request Ctx (root)<br/>rid=op-42 · deadline=30s"] -->|"child_with_timeout(5s)<br/>deadline = min(parent remaining, 5s)"| C1["Child Ctx: outbound call to domain B"]
  ROOT -->|child| C2["Child Ctx: internal parallel step"]
  T["Timeout / client disconnect / explicit cancel()"] -.->|"cascade down"| ROOT
  C1 -.->|"child cancel does not affect parent"| T
  ROOT -->|"after response sent end()<br/>generation++"| GEN["All later access / late writes<br/>get cancelled — no zombie writes"]
```

Cancellation is **cooperative** (the framework raises the flag, business exits at safe checkpoints);
accepted tasks use a separate JobCtx — "request lifetime ≠ task lifetime".

### 5.5 Errors

- A sync handler that **throws** is caught by the engine → **500**, and the server stays
  alive (proven by `tests/unit/test_boundary.cpp`). The framework contains exceptions.
- Unimplemented skeleton methods return **501** (`Code::kNotImplemented`) by convention.
  (codegen emits 501 stubs; the real gate is compile error + `--check`, not the stub.)
- Use `Response::error(Status)` for typed errors; `Status::message` is logged, never leaked
  to the wire by default.

### 5.6 Delivery form: host mode

The product is **host mode**: the fixed `axle_host` binary loads your generated `.so`; you fill
processor bodies, write no `main()` and no route registration. `axle_host --config …` auto-wires
systemd notify/watchdog.

A library mode (your own `main()`, link `axle::axle`, wire `SystemdAgent` yourself) remains in the
code for embedding in an existing process, custom lifecycle, or multiple Servers — not the product path.

## 6. Code generation (axle-gen)

`tools/axle_gen.py` generates code from an **OpenAPI 3** interface definition: **one processor class per command
(path)**, in its own file, with a handler per HTTP method it supports (`get` / `post` / `del` / `put` /
`patch`). All processors share a user-owned `<Name>Store` (shared state), constructor-injected.
Headers go in `include/`, sources in `src/`. You fill handler bodies + context state + the `extend`
hook — no hand-written route registration. JSON interface definitions need no dependencies; YAML needs
`pip install pyyaml`. The generator only writes `*.gen.*` — your skeleton, entry, and CMake are never
overwritten.

### Interface-definition-first flow

```mermaid
flowchart LR
  Y["OpenAPI interface definition<br/>single source of truth"] -->|"--init first time only"| SK["Skeleton: context /<br/>processor / extend"]
  Y -->|"regenerate every time"| GF["gen files: routes.gen<br/>dto.gen (do not hand-edit)"]
  SK -->|"fill method bodies"| SRC["Business code"]
  GF --> BUILD["cmake build"]
  SRC --> BUILD
  BUILD -->|"new endpoint unfilled → compile error"| BUILD
  RUN["axle_host + axle.json"] --- CI
  BUILD --> RUN
  Y -.->|"definition changed, forgot regen<br/>--check → CI red"| CI["CI gate"]
```

Clear ownership boundary (gen files freely refreshed, user files never overwritten); drift is caught
by **compiler + CI**; the 501 stub is only a runtime fallback.

Generated shape (commands `/lamps/open`, `/lamps/close`, `/lamps/brightness`, …):

```cpp
// include/lamps_store.h
struct LampsStore { std::mutex mu; std::map<int, Lamp> lamps; };   // you fill
// include/lamps_open_processor.h  (one file per command)
class LampsOpenProcessor {
 public:
  explicit LampsOpenProcessor(std::shared_ptr<LampsStore> store) : store_(store) {}
  void post(const Request&, Response&);    // fill the body in src/lamps_open_processor.cpp
 private:
  std::shared_ptr<LampsStore> store_;
};
// src/lamps_routes.gen.cpp: register_lamps_routes_gen(srv) makes one Store, injects it into each
// processor, wires routes, then calls your lamps_extend(srv, store) hook.
```

### Interface definition

Tag each operation with `x-axle-kind: sync|sse|async` (default sync), `x-axle-deadline-ms` (async),
and `x-axle-in` / `x-axle-out` (DTO binding). JSON or YAML (YAML needs PyYAML):

```json
{ "openapi": "3.0.3", "x-axle-executor": "lamps", "paths": {
  "/lamps/open":     { "post": { "x-axle-kind": "sync", "x-axle-in": "LampIds", "x-axle-out": "LampList" } },
  "/lamps/close":    { "post": { "x-axle-kind": "sync", "x-axle-in": "LampIds", "x-axle-out": "LampList" } },
  "/lamps/selfTest": { "post": { "x-axle-kind": "async", "x-axle-deadline-ms": 20000 } },
  "/lamps/events":   { "get":  { "x-axle-kind": "sse" } } },
  "components": { "schemas": { "LampIds": { "type": "object",
    "properties": { "ids": {"type":"array","items":{"type":"integer"}} } } } } }
```

Each path is a command → one processor (`LampsOpenProcessor`, …). `x-axle-kind: async` adds a
deadline (`x-axle-deadline-ms`); `sse` (GET only) streams. `x-axle-in`/`x-axle-out` bind DTO types
(validated against `components.schemas`); handlers use `req.json_as<In>()` / `res.json(out)`.
Add a command = add a path + regenerate. See `examples/lamps_service` for a full YAML demo.

**What drives generation:** `paths` (path → processor, method → handler), `x-axle-kind` /
`x-axle-deadline-ms`, `x-axle-executor`, and `components.schemas` (DTOs, `$ref` resolved). Standard
OpenAPI fields (`info`, `operationId`, `responses`) are **optional and ignored** — omit them. The
`openapi` version is kept only for tool compatibility; full OpenAPI documents still work.

### Workflow

```sh
# 1. first generation: include/ headers + src/ 501-stub skeletons (written only if absent)
python3 tools/axle_gen.py mysvc.openapi.yaml --name mysvc --out . --init
# 2. fill src/*_processor.cpp bodies + include/mysvc_store.h state (yours; gen files regenerate)
# 3. build: GLOB src/*.cpp + include/ (the scaffold CMake does this; or the wrapper below)
# 4. CI gate: fail if gen files are stale vs the interface definition, or on duplicate path patterns
python3 tools/axle_gen.py mysvc.openapi.yaml --name mysvc --out . --check
# list interface definition commands missing from your skeleton
python3 tools/axle_gen.py mysvc.openapi.yaml --name mysvc --out . --emit-missing
```

CMake integration:

```cmake
include(cmake/axle_gen.cmake)
axle_generate(TARGET my_svc CONTRACT mysvc.openapi.yaml OUT ${CMAKE_CURRENT_BINARY_DIR}/gen NAME mysvc)
```

### Ownership & drift

| File | Owner | Regenerated |
|---|---|---|
| `include/<name>_store.h`, `include/*_processor.h`, `src/*_processor.cpp`, `src/<name>_extend.cpp`, entry, CMake | you | no |
| `include/<name>_routes.gen.h`, `include/<name>_dto.gen.h`, `src/<name>_routes.gen.cpp` | generator | yes |

The generated entry registers the interface definition routes, then calls your `extend` hook. Drift is caught
two ways: an interface definition change makes the gen table call a method your skeleton lacks (**compile error**),
and `--check` fails if you forgot to regenerate. The 501 stub is only a runtime fallback.

## 7. Configuration (`axle.json`)

JSON, fail-fast, **no hot reload** (change = restart). Comments allowed. Minimal:

```jsonc
{ "transports": [ { "id": "svc", "type": "http1", "bind": "127.0.0.1", "port": 18080 } ] }
```

Per-transport fields (defaults shown):

| Field | Default | Meaning |
|---|---|---|
| `type` | `http1` | `http1` (TCP) or `unix` (UDS, uses `path`) |
| `bind` / `port` | `127.0.0.1` / `18080` | TCP listen address |
| `path` | — | UDS socket path (`type: unix`) |
| `workers` | `32` | connection worker cap (hard in-flight limit) |
| `backlog` | `64` | listen backlog / bounded queue |
| `keep_alive_timeout_s` | `5` | idle keep-alive timeout (idle connections occupy a worker) |
| `read_timeout_ms` / `write_timeout_ms` | `15000` / `10000` | socket timeouts |
| `max_body_bytes` | `8388608` | request body limit (413 over) |

**Two-layer ownership:** Axle reads `axle.json` (workers/queues/timeouts/limits). **cgroup CPU/memory,
restart policy, and watchdog grace live in the supervisor** (systemd unit: `CPUQuota=`, `MemoryMax=`,
`WatchdogSec=`, `TimeoutStopSec=`), not in `axle.json`.

Other config:

| Field | Default | Meaning |
|---|---|---|
| `admin.enabled` / `admin.bind` / `admin.port` / `admin.workers` | true / 127.0.0.1 / 18081 / 4 | separate admin transport (healthz/metrics/threadz), exempt from main admission |
| `security.allow_cidr` | `[]` (allow all) | CIDR allow-list |
| `rate_limit_per_sec` | `0` (disabled) | global rate limit |
| `plugins` | `[]` | plugin entries (plugin mode): a path string, or `{"path", "config"}` / `{"path", "config_file"}` — opaque business json (inline, or a file loaded relative to axle.json) passed through to the plugin |
| `route_overrides` | `[]` | per-route tighten-only `{match:"METHOD /pat", timeout_ms}`; widening rejected at startup |
| `lifecycle.shutdown.drain_timeout_ms` | `8000` | bounded drain budget |
| `lifecycle.stall_threshold_ms` | `5000` | watchdog stall threshold |
| `slow_request_ms` | `3000` | slow-request WARN threshold |
| `access_log` | `true` | structured access log |

---

## 8. Examples

- `examples/lamps_service` — complete demo (interface definition → generate → fill → `.so`):
  seven command processors sharing a store, extend hook (auth + `/health` + a Range/206 file
  download), tests.
- `examples/lamps_client` — runnable `axle::Client` demo against that service: unary get/post,
  streaming, resumable download (Range/206 + If-Range), SSE, and latency metrics.

All examples bind loopback.

---

## 9. Limitations

1. **TLS/auth available.** TLS/mTLS (`AXLE_WITH_TLS`); business auth via `use()`.
   `allow_cidr` is filtering, not authentication.
2. **Bounded concurrency is a hard cap.** `workers` caps in-flight connections *including idle
   keep-alive and live SSE streams*. Beyond the profile, new connections are refused.
3. **Cooperative cancellation + watchdog restart.** A handler blocked in a non-interruptible call
   occupies its worker until it returns; if workers exhaust, the service degrades until the watchdog
   stops feeding and the supervisor restarts it. **Business I/O must be timeout-bounded.**
4. **SSE delivery is not guaranteed** (no application ACK). The invariant is *no silent discard* of
   terminal events (overflow → explicit stream close); authoritative state lives in your service.
5. **Data plane: download in, upload out.** Server file download (Range/206, resumable) and client
   streaming / resumable download are supported. There is no streaming/multipart **upload** — request
   body ≤ 8 MB.
6. **No HTTP/2 / WebSocket.** No config hot reload. Single process, static topology.
7. **Not production-validated yet.**

---

## 10. Security

- Targets ECU intra-domain / cross-domain control-plane commands and data-plane file transfer.
- Examples bind loopback; set `bind` explicitly for your deployment.
- TLS/mTLS via `AXLE_WITH_TLS` (OpenSSL ≥3.0): server cert/key + client-CA verify. If your control
  plane crosses a trust boundary, you may also terminate TLS in a sidecar/proxy.
- Package signing, anti-rollback, secure install are **your service's responsibility**, not Axle's.

---

## 11. FAQ / first-use gotchas

| Symptom | Cause / fix |
|---|---|
| New connections refused under load | worker pool full (idle keep-alive + SSE count). Lower `keep_alive_timeout_s`, raise `workers`, or close idle clients. |
| Service stalls then restarts | a sync handler blocked too long → watchdog stall → supervisor restart. Move long work to executor/async; bound business I/O timeouts. |
| `415` on POST | Content-Type not registered (only `application/json` by default). Set the header or register a codec. |
| `413` on POST | body over `max_body_bytes`. Raise it; large **upload** is out of scope (download/streaming is supported via `res.file` / `get_stream`). |
| `400` on POST | invalid JSON body. |
| `429` | rate limit (`rate_limit_per_sec`). Back off / retry. |
| Config exit at startup | fail-fast: invalid schema/value. Read the precise error; fix config. |
| Plugin won't load | toolchain/ABI mismatch with host, or missing `axle_register`. Build against the same shared libaxle. |
| Port already in use | change `port`/`admin_port` for multiple instances. |
| No systemd on Windows | use `NullAgent`; systemd adapter is Linux-only. Core HTTP works on Windows. |
| Exposed to internet? | TLS/mTLS available (`AXLE_WITH_TLS`, OpenSSL ≥3.0); business auth via `use()`. You may terminate TLS in a proxy. |
| Gen file stale / compile error after interface definition edit | regenerate (`axle_gen.py … --init`); `--check` is the CI gate. A missing handler is a compile error by design. |

## 12. License

Apache-2.0. Independent implementation; vendored third-party components (cpp-httplib MIT,
nlohmann/json MIT, fmt MIT) follow their original licenses — see [third_party/VENDOR.md](../third_party/VENDOR.md).
