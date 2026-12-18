# Axle

[English](README.md) | **中文 README** | [中文用户手册](docs/USER_GUIDE.zh.md)

一个小巧、并发有界的 **C++17 HTTP 框架，面向嵌入式设备服务**，运行于可信设备网络（ECU 同域与跨域），
将**控制面**与**数据面**分离：

- **控制面**——小并发 JSON 命令：路由、编解码、有界执行、取消、受理式长任务 + SSE 进度、优雅生命周期。
- **数据面**——大流量/流式传输：服务端文件下载（Range/206 断点续传），客户端流式 / 断点续传下载 / SSE。

一个 libcurl 客户端横跨两个面（一元 · 流式 · 下载 · SSE）。metric 是横切能力、不是数据面专属：服务端
暴露 Prometheus `/metrics`（按路由计数 + `axl_request_duration_ms` 延迟直方图），客户端上报每次调用
耗时（`Result.elapsed_ms` + 可选回调）——控制面调用同样上报。

只提供机制——业务语义归你。

> 依赖 **libcurl**（客户端传输）。TLS/mTLS 经 `AXLE_WITH_TLS`（OpenSSL ≥3.0）；业务鉴权经 `srv.use(...)`。
> `allow_cidr` 是网络过滤，不是认证。测试覆盖见[部署指南](docs/DEPLOYMENT.zh.md)。

**它不是高吞吐 Web 服务器。** 适用于低并发（几十）、小控制消息、受理式长任务 + SSE 进度、
断点续传文件传输、受监管（systemd）进程。

## 快速上手（接口定义文件 → 生成 → 填体 → 运行）

产品入口是生成器：把服务描述成 OpenAPI 3 接口定义文件，生成路由表 + DTO + 501 桩骨架，填方法体，编成 `.so`
在通用宿主下运行。**不手写路由注册。**

```sh
# 0. 先构建框架（见「构建」）或安装 SDK——宿主二进制来自那里
# 1. 脚手架（起始接口定义文件 + 骨架 + extend 钩子 + CMake + 单元测试）
bash tools/new_service.sh mysvc 18080 .
cd mysvc
# 2. 改 mysvc.openapi.yaml：path、x-axle-kind（sync|sse|async）、schema
# 3. 生成（gen 文件刷新；你的骨架/extend 永不被覆盖）
python3 ../tools/axle_gen.py mysvc.openapi.yaml --name mysvc --out . --init
# 4. 填 src/*_processor.cpp 方法体 + include/mysvc_store.h 状态（线程安全；值捕获 shared_ptr）
# 5. 构建运行（axle_DIR 指向 SDK 安装；宿主用框架构建或 <sdk>/bin）
cmake -S . -B build -G Ninja -Daxle_DIR=<sdk>/lib/cmake/axle && cmake --build build
echo '{"plugins":["./build/mysvc_plugin.so"],"transports":[{"bind":"127.0.0.1","port":18080}]}' > axle.json
../build/axle_host --config axle.json
```

[`examples/lamps_service`](examples/lamps_service) 是完整接口定义文件 demo。[用户手册](docs/USER_GUIDE.zh.md)
讲接口定义文件格式与并发约定。

## 用法

**交付。** 通用宿主 `axle_host` 加载你的业务 `.so`（由生成路由 + 你填的骨架构成）；业务不写 `main()`、
不写路由注册。库模式（自写 `main()`、链 `libaxle`）仍保留，供嵌入已有进程、自定义生命周期、多 Server。

### 构建服务

```cmake
# 脚手架生成；GLOB 自动纳入骨架 + *.gen.cpp + extend 钩子
cmake -S . -B build -G Ninja -Daxle_DIR=<sdk>/lib/cmake/axle   # SDK，或 add_subdirectory(axle)
cmake --build build
```

### 控制面形状（受理 + 后台工作 + SSE）

经典控制面模式——受理长任务、在有界执行组里跑、SSE 推进度——对应接口定义文件 kind：`async` 操作
（受理 + `Completion`，期限 → 504）与 `sse` 操作（进度流）。生成器接线路由；你填 processor 方法体
（`exec.post(...)` 跑后台、`s.send(...)` 推进度）。**断连不会取消已受理任务**。见[用户手册 §5–6](docs/USER_GUIDE.zh.md)。

### 数据面（服务端）：文件下载 + Range/206

handler 用 `Response::file(path, content_type)` 从磁盘流式发送文件——引擎 mmap 并分块（内存恒定），
自动处理 `Range`/206（断点续传）、`Content-Range`、404（文件缺失）、416（区间无效）。
路径须由 handler 自行防穿越：

```cpp
srv.get("/logs/{name}/content", [](const axle::Request& req, axle::Response& res) {
  auto name = req.param("name");
  if (name.find("..") != std::string_view::npos ||
      name.find_first_of("/\\") != std::string_view::npos) {   // 拒绝路径穿越
    res.error(axle::Status(axle::Code::kInvalidArgument)); return;
  }
  res.file("/var/log/axle/" + std::string(name), "text/plain");
});
```

### 出站客户端（libcurl）

```cpp
axle::Client cli("127.0.0.1", 18080);
cli.set_idempotency_key("op-42");
auto r = cli.post("/jobs", "{}", "application/json", /*retries=*/2);
double ms = r.elapsed_ms;                          // 每次调用的耗时 metric

// 数据面：逐块流式接收（内存恒定）
cli.get_stream("/jobs/42/log", [](std::string_view c, uint64_t got, uint64_t total) {
  return true;                                     // 返回 false 中止
});
// 数据面：下载到文件，经 Range/206 断点续传
axle::CallOpts opts; opts.resume = true;
cli.download("/jobs/42/artifact", "/tmp/artifact.bin", opts);

axle::EventSource es("127.0.0.1", 18080, "/jobs/42/events");
es.on_event([](const std::string& ev, const std::string& data, const std::string& id) { /* ... */ });
es.start();   // 自动重连 + Last-Event-ID
```

### 中间件（鉴权 / CIDR / 限流）

在你的 `extend` 钩子里（唯一手写注册点）：

```cpp
srv.use([](const axle::Request& req, axle::Response&) -> axle::Status {
  if (req.header("Authorization") != "Bearer secret")
    return axle::Status(axle::Code::kUnauthenticated);    // 401 短路
  return axle::Status();
});
```

CIDR 允许列表与限流通过配置内置（`security.allow_cidr`、`rate_limit_per_sec`）。

### TLS / mTLS

用 `-DAXLE_WITH_TLS=ON` 构建（OpenSSL ≥3.0）。配置服务端证书/密钥，mTLS 再加客户端 CA：

```jsonc
{ "tls": { "cert": "server.pem", "key": "server.key", "client_ca": "ca.pem" } }
```

出站：`client.set_tls("ca.pem")` 启用 https + 服务端证书校验；mTLS 对端身份见 `req.peer_cert_subject`。
详见[部署指南](docs/DEPLOYMENT.zh.md)。

### 插件交付

脚手架的 `plugin_entry.cpp` 导出 `axle_register`，调用生成的路由表（再调你的 `extend` 钩子）——
无需 `main()`、不手写路由注册。编成链接 `axle_shared` 的模块，配置里列出 `.so`，运行通用宿主：

```jsonc
{ "plugins": ["./build/mysvc_plugin.so"], "transports": [ { "bind": "127.0.0.1", "port": 18080 } ] }
```
```sh
./axle_host --config axle.json   # 加载插件，调用 axle_register，运行
```

插件与宿主链接**同一份共享 `libaxle` 和工具链**（C++ ABI）；宿主不 `dlclose`（handler 代码常驻）。

**起一个真实服务：** 复制 [`examples/lamps_service`](examples/lamps_service)，或运行
`bash tools/new_service.sh mysvc 18080 .`（见快速上手）。业务代码约定（并发、捕获、错误映射）见
[用户手册 §5](docs/USER_GUIDE.zh.md#5-编写业务服务)。

完整 API、配置与限制：[用户手册](docs/USER_GUIDE.zh.md)。

## 构建

目标：**glibc Linux，C++17**（GCC ≥9 / Clang ≥9，CMake ≥3.16）。cpp-httplib、nlohmann/json、fmt 按钉版
commit vendored（[third_party/VENDOR.md](third_party/VENDOR.md)）；**libcurl 是唯一必需的系统依赖**——
Linux 装 `libcurl4-openssl-dev`；Windows 用 `tools/build_curl_zig.sh` 编静态版后配
`-DCMAKE_PREFIX_PATH=third_party/curl-prefix`。TLS/mTLS 可选 `-DAXLE_WITH_TLS=ON`（OpenSSL ≥3.0）。

```sh
cmake -S . -B build -G Ninja -DCMAKE_CXX_COMPILER=g++   # 或 clang++
cmake --build build
(cd build && ctest --output-on-failure)                  # 全部测试
```

无工具链的主机（如 Windows）可经 pip 自举——见[用户手册](docs/USER_GUIDE.zh.md#2-构建)。
核心功能在 Windows 上也可运行（开发实测），但生产目标是 Linux；systemd 监管为 Linux 专属。

## 部署

在监管者下运行（systemd 参考）：`Type=notify` + `WatchdogSec`、cgroup 限额在 unit、SIGTERM 有界排空、
插件部署、观测端点。完整指南：**[部署指南](docs/DEPLOYMENT.zh.md)** · [English](docs/DEPLOYMENT.md)。

## 文档

- **[lamps_service 示例](examples/lamps_service)** — 完整接口定义文件 demo + `tools/new_service.sh` 脚手架。
- **[lamps_client 示例](examples/lamps_client)** — 可运行的 `axle::Client` demo（一元、流式、断点续传下载、SSE）。
- **[用户手册](docs/USER_GUIDE.zh.md)** — API 参考、业务约定、代码生成、配置、FAQ。
- **[部署指南](docs/DEPLOYMENT.zh.md)** — 生产构建、systemd、观测、TLS、验证。
- **[升级指南](UPGRADING.md)** — 生成代码契约的破坏性变更 + 迁移步骤。
- [English README](README.md) · [English User Guide](docs/USER_GUIDE.md) · [Deployment](docs/DEPLOYMENT.md)

## 致谢

Axle 借鉴公开开源项目的**设计思想**（独立实现，不复制其代码）。**感谢这些项目的作者与社区**的开源贡献：

- **腾讯 [spp](https://github.com/Tencent/spp)** — 小内核正交分层、引擎/协议分离。
- **腾讯 [tRPC-C++](https://github.com/trpc-group/trpc-cpp)** — 服务/协议解耦、横切能力插件化、io/业务线程分离。
- **[gRPC](https://github.com/grpc/grpc)** — Context（deadline/取消传播）、Interceptor 链、统一 Status、codec 注册表。

vendored 第三方代码（cpp-httplib、nlohmann/json、fmt，均 MIT）单独遵循其许可；见
[third_party/VENDOR.md](third_party/VENDOR.md)。

## 许可

Apache-2.0。独立实现；第三方组件遵循其原始许可证。
