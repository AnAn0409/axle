# Axle 用户手册

[English](USER_GUIDE.md) | **中文**

Axle 是面向**可信设备网络**上**嵌入式设备服务**的 C++17 HTTP 框架，将**控制面**（小并发 JSON 命令）
与**数据面**（大流量/流式传输：服务端文件下载 Range/206，客户端流式 / 断点续传下载 / SSE）分离。
一个 libcurl 客户端横跨两面；metric——服务端 Prometheus `/metrics` 延迟直方图与客户端每次调用
`elapsed_ms`——是横切能力，并非数据面专属。本手册覆盖构建、API、配置、示例与限制。

> 已有 TLS/mTLS（`AXLE_WITH_TLS`，OpenSSL ≥3.0）；业务鉴权经 `use()`。
> `allow_cidr` 是网络过滤，不是认证。

## 总体架构：SDK 预置 + 接口定义文件生成 + 业务只填体

```mermaid
flowchart TB
  subgraph BIZW["业务侧书写（仅两处）"]
    Y["接口定义文件 lamps.openapi.yaml<br/>端点 + 数据结构"]
    FILL["*_processor.cpp 方法体<br/>+ extend 钩子"]
    CONFJSON["axle.json（端口/插件列表）"]
  end
  subgraph TOOLCH["工具链（平台方维护）"]
    GEN["axle-gen<br/>routes.gen + dto.gen + 骨架"]
    CMAKE["cmake → lamps_plugin.so"]
  end
  subgraph SDK["Axle SDK（预置，业务永不编译框架）"]
    HOST["axle_host 固定二进制"]
    SHARED["libaxle_shared.so"]
  end
  Y --> GEN
  GEN --> FILL
  FILL --> CMAKE
  CMAKE -->|"dlopen + axle_register"| HOST
  SHARED --> HOST
  CONFJSON --> HOST
```

main / 线程 / 生命周期 / 协议处理全部在 SDK 侧，业务交付物 = 一个 .so + 一行配置。

---

## 1. 何时用 / 何时不该用

**适用**：低并发（几十连接）、小控制消息、请求/应答、受理式长任务 + SSE 进度、断点续传文件下载、
受监管进程（systemd）、同机 IPC（Unix socket）。

**不适用**：公网服务、高并发/高吞吐、流式/分块**上传**、HTTP/2 或 WebSocket、完整 Web 框架
（模板/ORM/会话）。（数据面**下载**/Range/流式接收已支持。）

---

## 2. 构建

目标：**glibc Linux，C++17**（GCC ≥9 / Clang ≥9，CMake ≥3.16）。cpp-httplib、nlohmann/json、fmt 已按钉版
commit vendored。客户端传输为 **libcurl**（必需）：Linux 装 `libcurl4-openssl-dev`；TLS/mTLS 可选
`-DAXLE_WITH_TLS=ON`（OpenSSL ≥3.0）。

### Linux / CI

```sh
cmake -S . -B build -G Ninja -DCMAKE_CXX_COMPILER=g++    # 或 clang++
cmake --build build
(cd build && ctest --output-on-failure)                  # 全部测试
```

### 无工具链的主机（如 Windows）自举

```sh
python -m pip install ziglang cmake ninja
# libcurl 必需；用同一套 zig 工具链编一个静态 Schannel 版
# （同编译器→无 ABI/头冲突，静态→无 DLL 地狱，Schannel→免 OpenSSL）：
bash tools/build_curl_zig.sh                       # -> third_party/curl-prefix
python -m cmake -S . -B build -G Ninja \
  -DCMAKE_CXX_COMPILER=cmake/zig-cxx.bat \
  -DCMAKE_AR=cmake/zig-ar.bat -DCMAKE_RANLIB=cmake/zig-ranlib.bat \
  -DCMAKE_PREFIX_PATH=third_party/curl-prefix \
  -DCMAKE_MAKE_PROGRAM=<ninja 路径>
python -m cmake --build build
```

`cmake/zig-*.bat` 封装 `python -m ziglang`。Linux 上用原生编译器或 shell wrapper。

### 在你的项目里链接 Axle

Axle 编出静态库 `libaxle`。用 CMake FetchContent 或子目录：

```cmake
add_subdirectory(axle)
target_link_libraries(your_app PRIVATE axle)   # 公开头：include/axle
```

---

## 3. 快速上手

生成流（完整走查见 [README](../README.zh.md)）：

```sh
# 前提：先构建框架（§2）或安装 SDK——axle_host 来自那里
bash tools/new_service.sh mysvc 18080 . && cd mysvc
# 改 mysvc.openapi.yaml（path、x-axle-kind、schema），生成：
python3 ../tools/axle_gen.py mysvc.openapi.yaml --name mysvc --out . --init
# 填 src/*_processor.cpp 方法体 + include/mysvc_store.h 状态，构建运行：
cmake -S . -B build -G Ninja -Daxle_DIR=<sdk>/lib/cmake/axle && cmake --build build
../build/axle_host --config axle.json
```

`axle::Config::load("axle.json")` 读配置文件（非法输入快速失败）。

---

## 4. API 参考

### 请求处理管线

```mermaid
flowchart LR
  A["HTTP 请求"] --> B{"CIDR 白名单"}
  B -- 否 --> R1["403"]
  B -- 是 --> C{"令牌桶限流"}
  C -- 超限 --> R2["429"]
  C -- 通过 --> D["中间件链 srv.use()<br/>鉴权等业务关卡"]
  D -- 拒绝 --> R3["401/自定义"]
  D -- 通过 --> E{"路由匹配"}
  E -- 无此路径 --> R4["404"]
  E -- 路径有方法错 --> R5["405 + Allow"]
  E -- 命中 --> F{"JSON codec 守卫"}
  F -- 非法 body --> R6["400 业务代码根本不见坏包"]
  F -- 通过 --> G{执行模式}
  G -- sync --> H1["worker 有界池<br/>含空闲 keep-alive/SSE"]
  G -- async --> H2["executor 组<br/>first-Finish-wins · 超时 504"]
  G -- sse --> H3["每流有界队列<br/>分级溢出"]
  H1 --> I["handler 方法体"]
  H2 --> I
  H3 --> I
  I --> J["Status → HTTP 统一映射<br/>handler throw → 500 且存活"]
```

### SSE 背压：零静默丢弃的分级溢出

```mermaid
flowchart TB
  P["生产者（executor 线程）"] -->|"send(class, event, data)"| Q{"每流有界队列已满?"}
  Q -- 否 --> EN["入队，自动分配递增 id"]
  Q -- 是 --> CL{事件等级}
  CL -- progress --> D1["挤掉最旧 progress<br/>新值必达 · dropped++"]
  CL -- snapshot --> D2["丢新快照本身<br/>旧快照仍可代表现状"]
  CL -- "state_changed / result" --> D3{"能挤掉一条 progress?"}
  D3 -- 能 --> EN
  D3 -- "不能 · result" --> D4["立即明确关流<br/>逼重连对账，不装送达"]
  D3 -- "不能 · state_changed" --> D5["返回 Full<br/>调用方当场处理"]
  EN --> W["引擎写循环"] --> NET["网络"]
  D1 --> EN
  D2 --> M["丢弃计数 → /metrics"]
```

过载策略（挡/拒/丢）必须**可见且有主**；"丢"永远是明丢（计数 + 游标对账），框架绝不假装没丢。

### Server

```cpp
axle::Server srv(cfg);
srv.get(path, handler);  srv.post(path, handler);
srv.put(path, handler);  srv.del(path, handler);  srv.patch(path, handler);
srv.route("GET", path, handler);     // 通用
srv.use(middleware);                  // 前置中间件（鉴权/自定义）
srv.sse(path, stream_handler);        // SSE 流路由
srv.async_route("GET", path, async_handler, deadline_ms);  // 异步：pending + Completion
srv.executor("jobs");                 // 有界后台执行组（.post(fn)）
srv.platform(&agent);                 // 可选监管 agent（watchdog/notify）
srv.on_start(fn); srv.on_drain(fn); srv.on_unload(fn);     // 生命周期钩子
srv.run();                            // 阻塞
srv.stop();                           // 请求停止
srv.is_running();
```

生成流下，**生成的路由表调用这些注册方法**；你写 handler 方法体（`void(const Request&, Response&)`
及 SSE/async 变体）与 `extend` 钩子。上面是填体/写钩子的参考，不是手写注册教程。

### Request

| 访问器 | 含义 |
|---|---|
| `req.method`、`req.path` | 方法；路径（已剥服务前缀） |
| `req.param("id")` | `{id}` 路径参数 |
| `req.query("key")` | query 值 |
| `req.header("X-Foo")` | header（大小写不敏感） |
| `req.body` | 请求体（字符串） |
| `req.content_type` | Content-Type |
| `req.last_event_id` | SSE `Last-Event-ID`（透传） |
| `req.ctx` | 请求上下文（request-id、取消） |

### Response

```cpp
res.status(202);                       // HTTP 状态
res.header("Location", "/jobs/42");
res.json({{"id", 42}});                // application/json
res.text("hello");                     // text/plain
res.body(data, "application/octet-stream");
res.file(path, "text/plain");          // 数据面：流式发送文件（Range/206，见下）
res.error(axle::Status(axle::Code::kNotFound));   // Code -> HTTP + 错误体
```

**数据面 —— `res.file(path, content_type="")`** 从磁盘流式发送文件：引擎 mmap 并分块（内存与文件大小
无关），自动处理 `Range`/206（断点续传）、`Content-Range`、404（文件缺失）、416（区间无效）。
content_type 留空则按扩展名自动探测 MIME。按名取文件时务必先防路径穿越（拒 `..` 与分隔符）。

### 路由与错误

- 路径参数：`/ops/{id}`、`/entities/{e}/areas/{a}`（支持多参数）。
- 无路由 → **404**；path 命中但 method 不符 → **405 + `Allow`**。
- JSON 解析失败 → **400**；未注册 Content-Type → **415**；body 超限 → **413**。
- handler 异常被捕获 → **500**（绝不越框架边界）。
- 默认错误体：`{"code", "message", "request_id"}`。

### 中间件 / filter

`srv.use(mw)` 注册前置中间件，`mw` 为 `Status(const Request&, Response&)`，非 Ok 短路。内置：
- **CIDR 过滤**：config `security.allow_cidr`（如 `["10.0.0.0/8"]`），非允许网段 → **403**。
- **限流**：config `rate_limit_per_sec`（令牌桶），超限 → **429 + Retry-After**。
- **鉴权**：业务经 `use()` 挂（检查 header，返回 `kUnauthenticated` → 401）。

### 出站客户端（libcurl）

```cpp
axle::Client cli("127.0.0.1", 18080);
cli.set_idempotency_key("op-42");          // Idempotency-Key 头
auto r = cli.post("/jobs", "{}", "application/json", /*retries=*/2);  // 重试 + 超时
double ms = r.elapsed_ms;                  // 每次调用的耗时（CURLINFO_TOTAL_TIME_T）

// 数据面：逐块流式接收（内存恒定；返回 false 中止）
cli.get_stream("/jobs/42/log", [](std::string_view c, uint64_t got, uint64_t total){ return true; });
// 数据面：下载到文件；opts.resume 经 Range/206 续传已有部分
axle::CallOpts opts; opts.resume = true;
cli.download("/jobs/42/artifact", "/tmp/artifact.bin", opts);

// 把每次调用的耗时/字节数推给 metric 汇
cli.set_metrics_callback([](const axle::Client::Metric& m){
  /* m.method, m.path, m.status, m.elapsed_ms, m.bytes, m.ok */ });

axle::EventSource es("127.0.0.1", 18080, "/jobs/42/events");
es.on_event([](const std::string& ev, const std::string& data, const std::string& id){ /*...*/ });
es.start();   // SSE 解析 + 自动重连 + Last-Event-ID
```
`Result` 含 `status`（0=传输失败）、`body`、`elapsed_ms`、`bytes`、`error`。一元 `get`/`post` 只对
传输失败/5xx 重试（4xx 不重试）；`get_stream`/`download` 不重试——重放归调用方，`download` 的
`resume` 负责续传。重连后的快照对账策略归业务。**链路追踪：** `cli.set_request_id(rid)`
发 `X-Request-ID`；服务端把入站 `X-Request-ID` 采纳为请求 rid，串联调用链。

速查：

| API | 说明 |
|---|---|
| `get(path, retries=0)` / `post(path, body, content_type="application/json", retries=0)` | 一元；传输失败/5xx 重试 |
| `get_stream(path, Receiver, CallOpts={})` / `download(path, dest_path, CallOpts={})` | 数据面；不重试 |
| `CallOpts` | `timeout_ms`（0 => 客户端默认 5000 ms）、`headers`（额外 `"Name: Value"` 请求头）、`resume` + `if_range`（断点续传；`if_range` 带回保存的 ETag）、`follow` + `max_redirects`（跟随 3xx；跨 host 自动剥 Authorization） |
| `Result` | `status` / `body` / `elapsed_ms` / `bytes` / `error` / `ok()`（2xx） |
| `Metric.ok` | 拿到了 HTTP 响应（`status != 0`）——不一定 2xx |
| 设置 | `set_idempotency_key(key)`、`set_request_id(rid)`、`set_default_headers({"Name: Value", ...})`（每次调用都带，如 Authorization）、`set_tls(ca_cert_path)`、`set_timeout_ms(ms)`、`set_metrics_callback(fn)` |
| `EventSource(host, port, path)` | `on_event(fn)`、`set_tls(ca)`、`start()`、`stop()` |

**下载契约：** `download` 不重试；失败时半截文件留在 `dest_path`（resume 可续，或自行删除）。
`resume=true` 时发 `Range` 追加 206 余量——但 206 的 `Content-Range` 起点与 offset 不符、或 416
（文件变小）时，丢弃半截并整包重下。续传假设文件未变；传 `if_range`（保存的 ETag）可让文件变更时
返回 200（整包重下）而非拼坏。数据面调用（`download`/`get_stream`）不用固定总超时：连接 5s、停滞
（< ~1 KiB/s 持续 30s）中止、30 分钟兜底（`CallOpts.timeout_ms` 可覆盖）。

### 插件交付

脚手架的 `plugin_entry.cpp` 导出 `axle_register(srv, config)`，调用生成的路由表（再调你的 `extend`
钩子）。编成链接 `axle_shared` 的 MODULE，config `plugins` 列出 `.so`，`./axle_host --config axle.json`
运行。`plugins` 每项可为路径字符串、`{"path", "config"}`（内联）或 `{"path", "config_file"}`（相对
axle.json 加载的独立 json）；host 把这段不透明配置原样交给 `axle_register`，服务据此读自己的配置
（如 `config.get<MyCfg>()` 存进 store），框架不解释它。插件与
宿主同一工具链/共享 libaxle（C++ ABI）；宿主不 dlclose。见 `examples/lamps_service`。

### 日志

可插拔 `ILogSink`（stdout/file/null），与平台 agent 分离。框架日志（access/slow/lifecycle）经
`Logger`（fmt 格式化、rid 关联）。access-log 含 `reason` 归因 + `cancel` 字段；慢请求超
`slow_request_ms` → WARN。

---

## 5. 编写业务服务

Axle 是框架，不是应用脚手架：它提供传输、路由、有界执行、SSE 与生命周期。**业务代码如何
组织是使用约定，不是框架分层。** 本章是你必须遵守的约定，框架的保证才能成立。建议直接复制
[`examples/lamps_service`](../examples/lamps_service) 作为起点（见 [README](../README.zh.md)）。

### 5.1 并发：handler 并行执行

sync handler 在有界线程池上**并发执行**（一个池服务所有路由）。框架**不会**替你串行化调用。因此：

- handler 持有的业务类**必须线程安全**：可变状态加锁，或做成无状态。示例的 `LampsStore` 用
  `std::mutex` 保护状态。
- 不要假设"一次只处理一个请求"。带状态却不加锁的类就是数据竞争——账算在你的代码上，不是框架。

### 5.2 捕获：值捕获 `shared_ptr`，禁止引用捕获

handler 可能比注册作用域活得更久（async 任务、从 executor 线程推送的 SSE）。长期持有的对象
要**以 `shared_ptr` 值捕获**：

```cpp
auto store = std::make_shared<LampsStore>();
exec.post([store]{ /* handler 返回后，在 executor 线程上安全使用 store */ });
```

**禁止引用捕获**局部对象（`[&]`）进稍后由池或 executor 执行的任务——会悬空。`Executor`、
`SseStream` 是可拷贝的持有句柄，同样值捕获。

### 5.3 组织：class-per-module + 薄 handler

约定（框架不强加 Controller/Service 分层）：

- 每个命令（path）一个 processor 类，按 HTTP 方法各一个 handler；共享构造注入的 `<Name>Store` 状态。
- handler 保持**薄**：解析请求 → 调服务 → 写响应。
- **生成的路由表**注册每个接口定义文件的操作。你唯一的手写注册点是 `extend(Server&)` 钩子（鉴权中间件/特殊端点）。

### 5.4 取消与期限

- `async_route(method, path, handler, deadline_ms)`：handler 投递任务后返回 `kOk`（pending）。
  第一个 `Completion::Finish` 生效，之后的 Finish 是 no-op。
- 超过 `deadline_ms` 未 Finish，引擎返回 **504**。写 Response 须在调 `Finish` **之前**——引擎只在
  Finish 后读它；超时则用独立 Response 终结、忽略任务的 Response，故迟到写入无竞争（且共享持有，无 UAF）。
- **客户端断连不会取消已受理的任务。** 任务继续运行；用 `Request::client_disconnected()` /
  `SseStream::alive()` 做协作式检查点。

#### 受理式长任务 + SSE 进度（控制面核心形状）

```mermaid
sequenceDiagram
  participant C as 调用方（上位节点 / 对端域）
  participant H as axle_host
  participant X as executor+业务任务
  C->>H: POST /jobs
  H-->>C: 202 + Location: /jobs/42
  Note over H,X: 任务与连接解耦<br/>客户端断连不取消已受理任务
  C->>H: GET /jobs/42（轮询对账）
  H-->>C: 200 {pct: 60}
  C->>H: SSE /jobs/42/events（Last-Event-ID: 57）
  X-->>H: 进度事件 58...
  H-->>C: progress（带自增 id）
  X-->>H: 终态事件
  H-->>C: result + 关闭流
  Note over C: 断流后:自动重连带游标<br/>业务拉快照对账（框架保证 id 有序、<br/>丢弃可见、结局必明确）
```

此为受理 + 轮询 + SSE 的业务形状（sync handler 返回 202，executor 跑任务）；
`x-axle-kind: async` 是另一种便利（受理 → Completion → 期限内 200 / 超时 504）。

#### 取消传播：Ctx 树（协作式，单向级联）

```mermaid
flowchart TD
  ROOT["请求 Ctx（root）<br/>rid=op-42 · deadline=30s"] -->|"child_with_timeout(5s)<br/>deadline = min(父剩余, 5s)"| C1["子 Ctx:出站调域控B"]
  ROOT -->|child| C2["子 Ctx:内部并行步骤"]
  T["超时 / 客户端断连 / 主动 cancel()"] -.->|"级联向下"| ROOT
  C1 -.->|"子取消不影响父"| T
  ROOT -->|"响应发出后 end()<br/>generation++"| GEN["之后一切取用/迟到写<br/>都得到 cancelled —— 无僵尸写"]
```

取消是**协作式**的（框架递旗，业务在安全检查点自退）；受理式任务用独立 JobCtx——"请求的生死 ≠ 任务的生死"。

### 5.5 错误约定

- sync handler **抛异常**会被引擎捕获 → **500**，服务存活（`tests/unit/test_boundary.cpp` 为证）。
  框架兜住异常。
- 未实现的骨架方法按约定返回 **501**（`Code::kNotImplemented`）。（代码生成出 501 桩；
  真门禁是编译错误 + `--check`，不是桩本身。）
- 用 `Response::error(Status)` 返回类型化错误；`Status::message` 只记日志，默认不上 wire。

### 5.6 交付形态：host 模式

产品是 **host 模式**：固定 `axle_host` bin 加载你生成的 `.so`；你填 processor 方法体，不写 `main()`、
不写路由注册。`axle_host --config …` 自动接 systemd notify/watchdog。

库模式（自写 `main()`、链 `axle::axle`、自己接 `SystemdAgent`）代码仍保留，供嵌入已有进程、自定义
生命周期、多 Server——非产品路径。

## 6. 代码生成（axle-gen）

`tools/axle_gen.py` 从 **OpenAPI 3** 接口定义文件生成代码：**每个命令（path）一个 processor 类**，各自一个
文件，类里按它支持的 HTTP 方法各一个 handler（`get` / `post` / `del` / `put` / `patch`）。所有
processor 共享用户拥有的 `<Name>Store`（共享状态），构造注入。头文件放 `include/`，源文件放 `src/`。
你只填 handler 方法体 + context 状态 + `extend` 钩子——不手写路由注册。JSON 接口定义文件零依赖；YAML 需
`pip install pyyaml`。生成器只写 `*.gen.*`——你的骨架、入口、CMake 永不被覆盖。

### 接口定义文件优先开发流

```mermaid
flowchart LR
  Y["openapi 接口定义文件<br/>唯一真源"] -->|"--init 仅首次"| SK["骨架: context /<br/>processor / extend"]
  Y -->|"每次重生成"| GF["gen 文件: routes.gen<br/>dto.gen（禁手改）"]
  SK -->|"填方法体"| SRC["业务代码"]
  GF --> BUILD["cmake 构建"]
  SRC --> BUILD
  BUILD -->|"新端点没填体 → 编译错误"| BUILD
  RUN["axle_host + axle.json"] --- CI
  BUILD --> RUN
  Y -.->|"接口定义文件改了忘重生成<br/>--check → CI 红"| CI["CI 门禁"]
```

所有权边界清晰（gen 文件随便重刷，用户文件永不覆盖），漂移被**编译器 + CI** 双重捕获，501 桩只是运行时兜底。

生成形态（命令 `/lamps/open`、`/lamps/close`、`/lamps/brightness`…）：

```cpp
// include/lamps_store.h
struct LampsStore { std::mutex mu; std::map<int, Lamp> lamps; };   // 你填
// include/lamps_open_processor.h（每命令一个文件）
class LampsOpenProcessor {
 public:
  explicit LampsOpenProcessor(std::shared_ptr<LampsStore> store) : store_(store) {}
  void post(const Request&, Response&);    // 在 src/lamps_open_processor.cpp 填方法体
 private:
  std::shared_ptr<LampsStore> store_;
};
// src/lamps_routes.gen.cpp：register_lamps_routes_gen(srv) 建一个 Store，注入各 processor，
// 接线路由，再调你的 lamps_extend(srv, store)。
```

### 接口定义文件

每个操作标 `x-axle-kind: sync|sse|async`（默认 sync）、`x-axle-deadline-ms`（async）、
`x-axle-in` / `x-axle-out`（DTO 绑定）。JSON 或 YAML（YAML 需 PyYAML）：

```json
{ "openapi": "3.0.3", "x-axle-executor": "lamps", "paths": {
  "/lamps/open":     { "post": { "x-axle-kind": "sync", "x-axle-in": "LampIds", "x-axle-out": "LampList" } },
  "/lamps/close":    { "post": { "x-axle-kind": "sync", "x-axle-in": "LampIds", "x-axle-out": "LampList" } },
  "/lamps/selfTest": { "post": { "x-axle-kind": "async", "x-axle-deadline-ms": 20000 } },
  "/lamps/events":   { "get":  { "x-axle-kind": "sse" } } },
  "components": { "schemas": { "LampIds": { "type": "object",
    "properties": { "ids": {"type":"array","items":{"type":"integer"}} } } } } }
```

每个 path 是一个命令 → 一个 processor（`LampsOpenProcessor`…）。`x-axle-kind: async` 加期限
（`x-axle-deadline-ms`）；`sse`（仅 GET）流式。`x-axle-in`/`x-axle-out` 绑定 DTO 类型（对照
`components.schemas` 校验）；handler 用 `req.json_as<In>()` / `res.json(out)`。新增命令 = 加 path +
重生成。完整 YAML demo 见 `examples/lamps_service`。

**驱动生成的字段**：`paths`（path→processor、method→handler）、`x-axle-kind` / `x-axle-deadline-ms`、
`x-axle-executor`、`components.schemas`（DTO，`$ref` 解析）。标准 OpenAPI 字段（`info`、`operationId`、
`responses`）**可选且被忽略**——可省略。`openapi` 版本仅为工具兼容保留；完整 OpenAPI 文档仍可用。

### 工作流

```sh
# 1. 首次生成：include/ 头 + src/ 501 桩骨架（仅在不存在时写）
python3 tools/axle_gen.py mysvc.openapi.yaml --name mysvc --out . --init
# 2. 填 src/*_processor.cpp 方法体 + include/mysvc_store.h 状态（归你；gen 文件可重生成）
# 3. 构建：GLOB src/*.cpp + include/（脚手架 CMake 已做；或用下方封装）
# 4. CI 门禁：gen 文件相对接口定义文件过期、或重复路径模式 → 失败
python3 tools/axle_gen.py mysvc.openapi.yaml --name mysvc --out . --check
# 列出接口定义文件里有、骨架里缺的命令
python3 tools/axle_gen.py mysvc.openapi.yaml --name mysvc --out . --emit-missing
```

CMake 集成：

```cmake
include(cmake/axle_gen.cmake)
axle_generate(TARGET my_svc CONTRACT mysvc.openapi.yaml OUT ${CMAKE_CURRENT_BINARY_DIR}/gen NAME mysvc)
```

### 所有权与漂移

| 文件 | 拥有者 | 重生成 |
|---|---|---|
| `include/<name>_store.h`、`include/*_processor.h`、`src/*_processor.cpp`、`src/<name>_extend.cpp`、入口、CMake | 你 | 否 |
| `include/<name>_routes.gen.h`、`include/<name>_dto.gen.h`、`src/<name>_routes.gen.cpp` | 生成器 | 是 |

生成入口注册接口定义文件路由后，调你的 `extend` 钩子。漂移双重兜底：接口定义文件变更使 gen 表调用骨架缺失的方法
（**编译错误**）；忘重生成则 `--check` 失败。501 桩只是运行时兜底。

## 7. 配置（`axle.json`）

JSON，快速失败，**无热加载**（改 = 重启）。允许注释。最小：

```jsonc
{ "transports": [ { "id": "svc", "type": "http1", "bind": "127.0.0.1", "port": 18080 } ] }
```

每 transport 字段（默认值）：

| 字段 | 默认 | 含义 |
|---|---|---|
| `type` | `http1` | `http1`（TCP）或 `unix`（UDS，用 `path`） |
| `bind` / `port` | `127.0.0.1` / `18080` | TCP 监听地址 |
| `path` | — | UDS socket 路径（`type: unix`） |
| `workers` | `32` | 连接 worker 上限（在途连接硬上限） |
| `backlog` | `64` | listen backlog / 有界队列 |
| `keep_alive_timeout_s` | `5` | 空闲 keep-alive 超时（空闲连接占 worker） |
| `read_timeout_ms` / `write_timeout_ms` | `15000` / `10000` | socket 超时 |
| `max_body_bytes` | `8388608` | 请求体上限（超 → 413） |

**两层归属：** Axle 读 `axle.json`（workers/队列/超时/限额）。**cgroup CPU/内存、重启策略、watchdog
宽限在监管者**（systemd unit：`CPUQuota=`、`MemoryMax=`、`WatchdogSec=`、`TimeoutStopSec=`），不在
`axle.json`。

其他配置：

| 字段 | 默认 | 含义 |
|---|---|---|
| `admin.enabled` / `admin.bind` / `admin.port` / `admin.workers` | true / 127.0.0.1 / 18081 / 4 | 独立诊断口（healthz/metrics/threadz），豁免主池准入 |
| `security.allow_cidr` | `[]`（全允许） | CIDR 允许列表 |
| `rate_limit_per_sec` | `0`（禁用） | 全局限流 |
| `plugins` | `[]` | 插件项（插件模式）：路径字符串，或 `{"path", "config"}` / `{"path", "config_file"}`——透传给插件的不透明业务 json（内联，或相对 axle.json 加载的文件）|
| `route_overrides` | `[]` | 逐路由只收紧 `{match:"METHOD /pat", timeout_ms}`；放宽启动拒绝 |
| `lifecycle.shutdown.drain_timeout_ms` | `8000` | 有界排空预算 |
| `lifecycle.stall_threshold_ms` | `5000` | watchdog 卡死阈值 |
| `slow_request_ms` | `3000` | 慢请求 WARN 阈值 |
| `access_log` | `true` | 结构化访问日志 |

---

## 8. 示例

- `examples/lamps_service` —— 完整 demo（接口定义文件 → 生成 → 填体 → `.so`）：七命令 processor
  共享 store、extend 钩子（鉴权 + `/health` + Range/206 文件下载）、测试。
- `examples/lamps_client` —— 可运行的 `axle::Client` demo（打该服务）：一元 get/post、流式、
  断点续传下载（Range/206 + If-Range）、SSE、耗时 metric。

所有示例绑回环。

---

## 9. 限制

1. **TLS/鉴权可用。** 已有 TLS/mTLS（`AXLE_WITH_TLS`）；业务鉴权经 `use()`。`allow_cidr` 是过滤，不是认证。
2. **有界并发是硬上限。** `workers` 封顶在途连接，*含空闲 keep-alive 与活 SSE 流*。超画像新连接被拒。
3. **协作式取消 + watchdog 重启。** 卡在不可中断调用的 handler 占用 worker 直至返回；worker 耗尽则
   服务降级直至 watchdog 停喂、监管者重启。**业务 I/O 必须带超时。**
4. **SSE 送达不保证**（无应用层 ACK）。不变式是终态事件*不得静默丢弃*（溢出 → 显式断流）；权威状态
   在你的服务里。
5. **数据面：下载已支持，上传不做。** 服务端文件下载（Range/206 断点续传）与客户端流式/断点续传下载
   已支持；无流式/分块**上传**——请求体 ≤ 8 MB。
6. **无 HTTP/2 / WebSocket。** 无配置热加载。单进程、静态拓扑。
7. **尚未经生产验证。**

---

## 10. 安全

- 面向 ECU 同域/跨域控制面命令与数据面文件传输。
- 示例绑回环；按部署显式设置 `bind`。
- TLS/mTLS 经 `AXLE_WITH_TLS`（OpenSSL ≥3.0）：服务端证书/密钥 + 客户端 CA 校验。控制面跨信任边界时，
  也可在 sidecar/代理终结 TLS。
- 包签名、防降级、安全安装是**你的服务的责任**，不是 Axle 的。

---

## 11. FAQ / 初次使用易踩坑

| 现象 | 原因 / 处理 |
|---|---|
| 负载下新连接被拒 | worker 池满（空闲 keep-alive + SSE 计入）。调低 `keep_alive_timeout_s`、调高 `workers`、或关空闲客户端。 |
| 服务卡死后重启 | sync handler 阻塞过久 → watchdog 卡死 → 监管者重启。长工作移到 executor/async；业务 I/O 带超时。 |
| POST 收 `415` | Content-Type 未注册（默认仅 `application/json`）。设对头或注册 codec。 |
| POST 收 `413` | body 超 `max_body_bytes`。调高；大**上传**不在范围（下载/流式经 `res.file` / `get_stream` 支持）。 |
| POST 收 `400` | JSON body 非法。 |
| 收 `429` | 限流（`rate_limit_per_sec`）。退避重试。 |
| 启动即退出 | fail-fast：schema/值非法。看精确错误改配置。 |
| 插件加载失败 | 与宿主工具链/ABI 不符，或缺 `axle_register`。用同一共享 libaxle 编。 |
| 端口被占 | 多实例改 `port`/`admin_port`。 |
| Windows 无 systemd | 用 `NullAgent`；systemd 适配 Linux 专属。核心 HTTP 在 Windows 可用。 |
| 想暴露公网？ | 已有 TLS/mTLS（`AXLE_WITH_TLS`，OpenSSL ≥3.0）；业务鉴权用 `use()`。也可在代理终结 TLS。 |
| 改接口定义文件后 gen 过期/编译错误 | 重生成（`axle_gen.py … --init`）；`--check` 是 CI 门禁。缺 handler 按设计就是编译错误。 |

## 12. 许可

Apache-2.0。独立实现；vendored 第三方件（cpp-httplib MIT、nlohmann/json MIT、fmt MIT）遵循原始许可——见
[third_party/VENDOR.md](../third_party/VENDOR.md)。
