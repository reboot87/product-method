# Framework 内核使用指南

这份文档说明如何把 `product-method` 当作**通用产品框架**来用——任何新产品都能沿用，不用从零造轮子。

## 一、框架提供了什么

```
framework/                          产品无关的可复用内核（namespace fw）
├── core/
│   ├── result.hpp    Result<T> 显式错误返回，含 void 特化
│   ├── cancellation.hpp 协作式取消令牌 + RAII 回调注册（4.5 节）
│   ├── log.hpp       分级线程安全日志（Debug/Info/Warn/Error）
│   ├── config.hpp    配置文件 + 环境变量覆盖（APP_ 前缀）
│   ├── platform.hpp  跨平台命令行参数（Windows UTF-8 适配）
│   └── worker_pool.hpp 固定线程池：并发模型标准（2.7 节）的承载体
├── serial/
│   └── json.hpp      零依赖 JSON：6 种类型、递归下降解析、转义/Unicode、序列化
├── net/
│   ├── message.hpp   传输无关消息模型 Request / Response
│   ├── codec.hpp     消息↔字节流编解码（长度前缀 JSON 帧）
│   ├── transport.hpp 传输抽象接口 + 端点工厂 + Server 装配器
│   ├── net_backend.hpp 网络后端选择（native IOCP/epoll | asio io_context）
│   ├── http.hpp      HTTP 传输（原生 socket，Windows/POSIX 通吃）
│   ├── transport_tcp.hpp   TCP 传输（裸连接 + 长度前缀帧）
│   ├── transport_pipe.hpp  命名管道传输（Windows NamedPipe / POSIX Unix socket）
│   ├── transport_memory.hpp 进程内直连传输（零网络开销）
│   ├── router.hpp    路由匹配，支持 /tasks/{id} 路径参数
│   ├── auth.hpp      Bearer token 鉴权中间件
│   └── envelope.hpp  统一 API 信封 {code, message, data}
├── sdk/
│   └── api_client.hpp  通用 APIClient：请求→解包→错误映射，只依赖传输抽象
└── app/
    └── application.hpp  应用启动器：配置→装配→运行的流程固化

third_party/asio/                vendor 的 standalone Asio 1.34.2（header-only，许可证随附）
```

示例业务在 `examples/task/`（Task 产品），它演示了完整用法：CLI 双模式、多传输服务端、SDK 客户端、三层测试。

---

## 二、传输可插拔方法论（核心方法）

C/S 通信方式**永远不写死**。HTTP、TCP、命名管道、进程内直连……都只是可替换的实现。这一章把方法定死，所有传输相关的设计决策都从这五条铁律推导。

### 2.1 五条铁律

1. **业务只认消息，不认管道。** 任何通信方式最终都归结为 `Request{method, path, headers, body}` 和 `Response{status, body}` 四样东西。业务代码和 SDK 永远只操作消息模型，`#include` 里不许出现任何具体传输头文件。
2. **格式与搬运分离。** "消息怎么编码成字节"（`IMessageCodec`）和"字节怎么送到对端"（`ITransport`）是两个独立维度。一种格式可被多种传输复用（长度前缀 JSON 帧同时服务 TCP 和管道），一种传输也可换格式。
3. **寻址统一为端点字符串，工厂按 scheme 分发。** 选通信方式 = 换一个字符串（配置或 `--endpoint` 参数），不改一行代码。
4. **服务端一个 handler 挂 N 种传输。** `Server::listen()` 可调用多次，多种通道**并行监听**，不是二选一。
5. **新增通信方式的固定成本 = 实现 4 个虚函数 + 工厂注册一行 + 一个往返测试。** 业务、SDK、路由、鉴权全部不动。

### 2.2 三层职责边界与"三个不可见"

应用层对通信的感知被压缩到最小——**三个不可见**是抽象质量的硬指标：

1. **传输不可见**：业务不知道自己跑在 HTTP、TCP 还是管道上。
2. **字节格式不可见**：消息怎么编码成字节（HTTP 报文格式、长度前缀帧）是 **codec 的私有知识**。应用层看不到"TCP 语义"、"HTTP 语义"这种概念——只有 codec 知道如何处理格式。
3. **同步异步不可见**：调用模式（2.5 节）与传输方式正交，业务代码在两种模式下逻辑相同。

| 层 | 接口 | 职责 | 绝不碰 |
|---|---|---|---|
| 消息层 | `Request` / `Response` | 定义"一次调用"包含什么 | 不关心字节、格式、线程、平台 |
| 编解码层 | `IMessageCodec` | 消息 ↔ 字节流（含粘包处理、**全部格式映射**） | 不关心字节走什么通道 |
| 传输层 | `IClientTransport` / `IServerTransport` | 字节搬运 + 生命周期 | 不解析业务语义 |

**codec 映射约定（仅 codec 实现可见，应用层不感知）：**

| 消息字段 | HTTP codec 如何映射 | 长度前缀帧 codec 如何映射 |
|---|---|---|
| `method` | 请求行动词 | 原样写入 JSON，路由按字符串匹配 |
| `path` | URL 路径 | 原样写入 JSON |
| `headers` | HTTP 头 | JSON 对象 |
| `body` | 报文体 | 帧体 |
| `status` | HTTP 状态码 | JSON 整数（HTTP 的 4xx/5xx 只是 HTTP codec 的私有映射产物） |

这张表描述的是 **codec 层内部的翻译规则**。应用层（业务、用例、SDK 调用方）只认左列的消息模型，右列的一切对它们不存在。换 codec、换传输，应用层零改动——这正是抽象的验收标准。

### 2.3 端点寻址规范

```
scheme://address
  http://127.0.0.1:8080     HTTP
  tcp://127.0.0.1:9090      TCP 裸连接（长度前缀 JSON 帧）
  pipe://name               Windows: \\.\pipe\name；POSIX: /tmp/name.sock
  stdio://                  子进程 stdin/stdout（父子进程 RPC，见 2.11）
  memory://name             同进程直连（注册表查找 handler）
```

规则：
- scheme 大小写不敏感，解析后统一小写。
- `pipe`/`memory` 的通道名只允许 `[A-Za-z0-9._-]`——防止路径注入，保证跨平台合法。
- `stdio://` 地址可选；它**不进客户端工厂**（通道随子进程而生，URI 无法携带命令行），必须经 `StdioClientTransport::spawn` 创建。
- 端口必须 1–65535；非法端点在**工厂入口就报错**，不允许带病运行。

### 2.4 错误语义统一

**信封 `code` 是应用层唯一的业务判据。** HTTP 的 4xx/5xx 是 HTTP codec 的私有映射产物（2.2 节），应用层永远不读它；TCP 和管道根本没有状态码。这保证了：

- `ApiClient::call()` 对所有传输行为完全一致：发送 → 解析信封 → 返回。
- 换传输方式，客户端的错误处理代码一个字都不用改。
- 业务错误码全表在 `ErrorCode`：Ok / InvalidArgument / NotFound / AlreadyExists / Unauthorized / Forbidden / Timeout / NetworkError / ProtocolError / Internal / Cancelled。

### 2.5 同步/异步双模式契约

**调用模式与传输方式是两个正交维度**：任何传输都必须同时支持同步与异步，二者组合成 2N 矩阵，业务按需选用。

| 维度 | 契约 | 实现 |
|---|---|---|
| 同步 | `call()/get()/post()/del()`：调用线程阻塞到拿到 `Result` | 直接在调用线程执行 |
| 异步（Pending） | `call_async()` 等 `_async` 系列返回 `fw::Pending<Result>` | 提交到共享 `ClientReactor`，立即返回（2.7） |
| 异步（回调） | `call_with()`：完成后在 reactor 线程回调 | 同上，回调在 reactor 完成线程执行（受 4.4 契约约束，不得阻塞） |
| 超时/取消 | 所有入口都接受 `CallContext`（超时 + 取消令牌），三种模式语义一致 | 传输实现执行 4.5 契约；缺省 = 不限时、不可取消 |

规则：

1. **异步是接口承诺，不是实现细节**：`Pending<T>`（原 `std::future`，本平台契约见 2.7）与回调两种形态都在 `ApiClient` 公共接口上，业务可以随时切换而不改传输。
2. **同步与异步共享同一条请求-解包-错误映射管线**——区别只在"哪个线程执行"，语义完全一致（同一信封、同一 `ErrorCode`）。
3. **I/O 是事件驱动的，不是"并发型异步"**：服务端与客户端都由 reactor（IOCP/epoll，2.7）驱动，客户端异步任务不再占池线程；线程池只承载业务 handler。线程数与连接/请求数完全解耦——不存在"更高量级时再替换"的阶段。
4. **生命周期规则**：异步任务持有传输与参数的共享拷贝，`ApiClient` 析构不影响在途请求完成；回调中不得再阻塞等待其他异步任务（避免线程饥饿）。
5. **超时与取消跟随调用，不跟随客户端**：同一个 `ApiClient` 可以并发发出"限时的、可取消的、无约束的"多种调用，互不影响。

### 2.6 生命周期与线程规则

- **`IServerTransport::start()` 一律非阻塞**：完成资源创建（bind/listen/管道实例创建）后立即返回，accept 循环在后台线程。这保证了 `start()` 返回 = 客户端已可连接（无竞态）。
- `Server::wait()` 阻塞主线程直到 `stop()`——服务端 main 的标准结尾。
- `stop()` 幂等，可重复调用；析构函数自动 stop。
- **全生命周期零 detached 线程**：acceptor 线程与 reactor 线程均可 join，业务 handler 统一在 `fw::WorkerPool`（固定线程数，默认 = 硬件并发数）执行；`stop()` 顺序 = 关监听 → 关全部连接 → 排空 reactor → 排空并回收线程池（2.6/2.7）。进程退出时不存在悬空执行流。

### 2.7 并发模型标准（非可选，所有传输必须遵守）

**服务器连接 I/O 必须是事件驱动**——这是现状契约，不是演进方向：

| 规则 | 内容 | 为什么 |
|---|---|---|
| 事件驱动 I/O | Native 后端：Windows IOCP 完成端口（overlapped WSARecv/WSASend/ReadFile/WriteFile）、POSIX epoll 水平触发反应器（非阻塞 + 自管道唤醒）；Asio 后端：`asio::io_context` 统一事件循环 | 线程数与连接数完全解耦：万级空闲连接不占用任何工作线程；内核事件唤醒代替轮询 syscall |
| 事件驱动的客户端 | 共享 `IClientReactor`：Native（Windows ConnectEx + overlapped I/O；POSIX 非阻塞 connect + EPOLLIN/EPOLLOUT）或 Asio（async_connect / async_read / async_write + steady_timer）；`Pending<T>` 完成点在 reactor 线程 | 客户端与服务端同构：一个 reactor 管理全部在途请求，调用线程不执行任何 I/O 等待；线程数与在途请求数解耦 |
| 可插拔网络后端 | `IServerReactor` / `IClientReactor` 抽象 + 工厂：Native 与 Asio 两套实现同语义；`fw::set_net_backend()` 或 CMake `-DFW_NET_BACKEND=asio` 选择 | 传输层与 SDK 只依赖抽象；切换后端不改业务代码，同一套 ctest 在两端各跑一遍 |
| 业务与 I/O 分离 | handler 在 `fw::WorkerPool` 执行（业务可以阻塞）；连接 I/O 永远在 reactor 内完成 | 业务阻塞不影响其他连接的网络收发；线程数仍 = O(核数) |
| accept 与处理分离 | acceptor 线程只做接入（accept / ConnectNamedPipe），连接接入后归 reactor | 接入不被慢连接阻塞，背压由内核 backlog（SOMAXCONN）承担 |
| 低延迟开关 | 所有 TCP socket（客户端与服务端）启用 `TCP_NODELAY` | 一请求一响应的小帧交互禁用 Nagle，避免 ACK 延迟合并 |
| 空闲回收 | reactor 周期巡检（POSIX 随 epoll tick；Windows 独立巡检线程），空闲超过 60s 的连接关闭 | 挂死客户端不消耗任何资源（4.5 资源卫生） |
| 优雅停机 | `stop()`：关监听 → 关全部连接 → 排空 reactor 线程 → 排空 handler 池，全程 join | 不留下在途连接处理半途而废，无 detached 线程 |
| 可观测 | `WorkerPool::pending()` 暴露排队+执行中任务数 | 背压监控与压测标定的入口 |

**客户端与服务端同构事件驱动（现状契约）**：两端都是"内核通知就绪/完成后才发起 I/O"，都是一个 reactor 持有一组连接，只是方向相反（服务端读请求/写响应，客户端写请求/读响应）。`IClientReactor` 是进程内共享的完成内核：`ApiClient` 的异步入口把请求提交给它，完成回调在 reactor 线程解析并写入 `Pending<T>`；同步入口复用同一管线，只是调用线程等结果。不再有"每请求一个池线程等 I/O"的模型——这是与服务端 2.7 完全一致的架构，不是"更高量级再换"的演进路径。

两种后端都遵守同一份契约：Native 直接操作 IOCP/epoll；Asio 把同样的帧提取、handler 线程池、超时/取消阶段边界映射到 `io_context`。Asio 不是第二套协议栈，只是事件循环的另一种实现——启动方式、帧格式、错误码、生命周期全部相同。

**POSIX epoll 的三条硬约束（Linux 实机固化，勿回退）**：① 监听 fd 必须设为非阻塞——`accept_new()` 循环 accept 至 `EAGAIN`，阻塞 fd 会在首个连接后卡死整个 reactor（IOCP 走 AcceptEx，无此问题）；② 客户端 wake 管道读端必须注册进 epoll，且 `tick()` 兜底排空 `submissions`——否则提交通知丢失会让同步调用永久等待；③ `SpinLock` 用显式初始化为 false 的 `std::atomic<bool>`，`std::atomic_flag` 的"默认构造即清零"要到 GCC 10 才实现，GCC 9 上初始状态未定义会让全部 worker 卡在取锁。`tools/verify_linux.sh` 覆盖 native/asio 两种编译期默认 × 双后端 ctest。

选择方式（二选一，编译期默认值 + 运行期覆盖）：

```cpp
// 进程启动时（创建任何传输之前）：
fw::set_net_backend(fw::NetBackend::Asio);   // 或 NetBackend::Native / Auto
```

```bash
cmake --preset release -DFW_NET_BACKEND=asio  # 编译期默认改为 Asio，业务代码零改动
```

`fw::net_backend_name()` 返回 `"native"` / `"asio"`，可用于日志与诊断；运行期切换只影响之后创建的 reactor，已在途请求由原后端完成。

客户端取消仍守 4.5 阶段边界：reactor tick（50ms，Asio 为 `steady_timer` 50ms 周期）检查令牌，只在请求帧未完整写出（送达前）时完成 `Cancelled`；送达后取消无效，只能等响应或超时。Native IOCP 完成包用弱引用持有请求，避免迟到完成包访问已释放对象；Asio 后端由定时器与异步回调的 `weak_ptr` 保证同一安全性。

**平台同步原语契约（Windows/MinGW，必须用框架封装）**：本工具链（GCC 13.2 + winpthread，posix 线程模型）的 `std::thread` / `std::condition_variable` / `std::future` / `std::this_thread::sleep_for` 内部共享 winpthread 全局调度锁；经 gdb 多次取证，高并发 + 高频线程生命周期交叉下会出现**等待者永久卡死**（新线程卡在 `pthread_create_wrapper` 全局锁入口、worker 卡在 `pthread_cond_wait`、停机 join 永不返回）。这不是框架逻辑问题而是工具链库缺陷，故所有同步路径强制使用框架封装，禁止自行"换回标准库"：

| 禁止直接用 | 必须使用 | 位置 |
|---|---|---|
| `std::condition_variable` | 平台原生阻塞唤醒（`core/native_sync.hpp`：Windows SRWLOCK/CONDITION_VARIABLE、POSIX NPTL pthread_cond），配合 `fw::SpinLock` / `fw::detail::sleep_ms` 用于轮询场景 | `core/worker_pool.hpp/.cpp`（队列/唤醒）、`net/transport.cpp` 的 `Server::wait()`、`net/http.cpp` 的 `HttpServer::wait()`（轮询等待） |
| `std::promise` / `std::future` | `fw::Pending<T>`（共享状态 + 2ms 轮询 take） | `sdk/pending.hpp`、`sdk/api_client.*` |
| `std::thread` | `fw::detail::NativeThread`（Windows：`_beginthreadex` + 内核句柄 join；POSIX：std::thread 别名） | `core/native_thread.hpp`，线程池/reactor/stdio 全部线程 |
| `std::this_thread::sleep_for` / `yield`（Windows 侧） | `fw::detail::sleep_ms` / `yield_thread`（Windows：Sleep / SwitchToThread） | `core/sleep.hpp` |

**WorkerPool 阻塞唤醒契约（2026-12-01，已启用）**：`core/native_sync.hpp`（Windows kernel32 `SRWLOCK`+`CONDITION_VARIABLE`、POSIX NPTL `pthread_cond`，与 winpthread 零关联）是 `WorkerPool` 的正式队列/唤醒原语，空闲 worker 阻塞等待、任务到达即唤醒。早期曾暂缓接入：阻塞唤醒使派发从"2ms 量化"变为"微秒级即时"后，暴露了 asio 服务端写完响应即在仍有 pending 读的 socket 上 `close_conn()` 的缺陷——Windows `closesocket` 触发 abortive close，客户端 `async_read` 收到 `WSAECONNRESET(10054)`（2ms 轮询相位此前掩盖了它）。根因修复为**优雅关闭**（`asio_server_reactor.cpp` 的 `IStream::shutdown_write()`：先 `shutdown(SHUT_WR)` 发 FIN、保留读方向等客户端有序断开，由对端 FIN / idle timer / stop 收敛物理关闭）。修复后同条件 A/B：轮询池与阻塞池均 3200/3200 零失败；派发延迟轮询 avg≈11ms、阻塞 avg≈5µs（约 2000×）。故启用阻塞唤醒池；`native_sync.hpp` 不再是"仅基础设施"。

**asio 服务端 per-connection strand 契约（2026-12-01 固化）**：`io_context` 运行在多线程上，同一连接的读/写/关闭回调必须经 `Conn::strand`（`asio::make_strand`）串行化，`queue_response` 一律 `asio::post(conn->strand)`，读/写完成回调一律 `asio::bind_executor(conn->strand, …)`。单 io 线程实验（20/20 过）与双线程实验（频繁失败）证实了该竞态真实存在。监听器 accept 单次失败（非停机）必须重启 accept，否则一次突发错误即永久拒绝服务。

**优雅关闭契约（2026-12-01，RST 根治）**：asio 服务端全部响应写完（`tx_pending` 空且 `in_flight==0`）后必须调 `IStream::shutdown_write()` 正常发 FIN（TCP `shutdown(SHUT_WR)` / Unix socket 同理），**不得**直接 `close_conn()`。在仍有 pending 读的 socket 上直接 `closesocket()` 会触发 abortive close，对端收到 `WSAECONNRESET(10054)` 而非正常 EOF；该竞态在微秒级任务派发下高频复现、在 2ms 轮询下被掩盖。物理关闭由对端 FIN（`start_read` 的 `bytes==0`）、idle timer 或 reactor `stop()` 收敛。命名管道无半关闭语义，`shutdown_write()` 为 no-op、保持连接等对端关闭。

**Windows 进程生命周期契约（POSIX fork+exec 对齐 CreateProcess 语义）**：`spawn_stdio_process` 的 POSIX 分支必须带 `FD_CLOEXEC` errno 回传管道（exec 失败同步报错），且 `ChildProcess::wait_for` 在 waitpid 成功后必须清空 `pid_`——否则析构二次回收失败误入 `terminate() → wait_for(-1)` 无限等待，进程不退出（曾致 ctest 永久超时的真凶）。

验证基线：4 路并发 `call_async` × 40 轮 × 6 实例 × 15 批（3600 轮，约 14400 次请求）= 全部通过、零挂起；此前未采用本契约时约 1/6 概率挂起（gdb 现场见上文）。

**实测基线**（Windows MinGW，i5 级桌面，TCP 传输，`GET /health` 小帧往返）：顺序调用 ≈ 2200 req/s（0.46 ms/req）；20 线程并发 ≈ 8800 req/s（0.11 ms/req）。压测脚本见验证记录。

> 并发调用的业务方义务（handler 线程安全契约）见 4.4 节。

**评审判定：任何"先用阻塞 I/O + 每连接线程、量级上来再换事件驱动"的说法都不成立**——线程/连接耦合会在连接数超过线程池容量时直接饿死服务（回归测试 `idle_connections_do_not_starve_workers` 验证）。新传输实现必须一开始就接入 `ServerReactor`（2.9 流程第 7 步）。

组合根标准写法：

```cpp
fw::Server server([&router](const fw::Request& request) {
    return router.dispatch(request);
});

// 配置决定挂几种、挂哪种——业务代码不感知
for (const auto& endpoint : split_list(config.get("server.endpoints", ""))) {
    std::string error;
    if (!server.listen(endpoint, &error)) return 1;   // 任何一个端点失败即退出
}
server.wait();
```

客户端标准写法：

```cpp
auto created = fw::ApiClient::from_endpoint("tcp://127.0.0.1:9090", "dev-token");
if (!created.ok()) { /* 端点非法/连接参数错误 */ }
auto data = created.value()->get("/api/tasks");       // 与 HTTP 模式代码完全相同
```

组合根标准写法：

```cpp
fw::Server server([&router](const fw::Request& request) {
    return router.dispatch(request);
});

// 配置决定挂几种、挂哪种——业务代码不感知
for (const auto& endpoint : split_list(config.get("server.endpoints", ""))) {
    std::string error;
    if (!server.listen(endpoint, &error)) return 1;   // 任何一个端点失败即退出
}
server.wait();
```

客户端标准写法：

```cpp
auto created = fw::ApiClient::from_endpoint("tcp://127.0.0.1:9090", "dev-token");
if (!created.ok()) { /* 端点非法/连接参数错误 */ }
auto data = created.value()->get("/api/tasks");       // 与 HTTP 模式代码完全相同
```

### 2.8 传输选型决策指南

| 场景 | 推荐 | 理由 |
|---|---|---|
| 对外公开 API、调试友好 | `http://` | 通用工具（curl/浏览器）可直接访问 |
| 内网跨主机、低延迟高吞吐 | `tcp://` | 无 HTTP 解析开销，帧协议极简 |
| 同机独立进程间通信、免端口占用 | `pipe://` | 内核级通道，不占端口，权限可控 |
| 父子进程嵌入式 RPC（helper 子进程） | `stdio://` | 零端口零命名零配置，随进程生灭（2.11） |
| 单元测试、插件同进程调用 | `memory://` | 零 I/O，测试无端口冲突 |
| 不确定 | 全挂上 | `Server` 支持多传输并行，客户端各取所需 |

### 2.9 新增一种传输方式的标准流程

以"未来要加 WebSocket / 共享内存 / QUIC"为例，成本固定为六步：

1. 新建 `framework/include/framework/net/transport_<name>.hpp` + `src/` 实现：
   - 客户端类继承 `IClientTransport`，实现 `send(request, ctx) / scheme / endpoint`；
   - 服务端类继承 `IServerTransport`，实现 `start / stop / scheme / endpoint`；
   - `start()` 必须在返回前完成资源创建（见 2.6，禁止竞态）。
2. 能复用 `LengthPrefixedJsonCodec` 就复用（流式通道都适用）；不能复用就新写一个 `IMessageCodec` 实现。
3. 在 `transport.cpp` 的两个工厂里各加一个 scheme 分支（一行）。
4. `parse_endpoint()` 加地址格式校验（一行 + 校验函数）。
5. `tests/test_transport.cpp` 加一个往返测试 + 加入"一 handler 挂多传输"测试的端点列表。
6. 本节 2.3 的端点表和 2.8 的选型表补一行。
7. **执行 4.5 超时与取消契约**：`send` 实现全程共享 `ctx` 的截止时间；`ctx.cancel` 触发后能唤醒阻塞 I/O；配套"慢服务端限时/取消"两个测试。
8. **接入事件驱动 reactor（2.7）**：流式服务端把连接 I/O 交给 `detail::IServerReactor`（由 `make_server_reactor` 按当前后端选 Native 或 Asio）；客户端实现 `IClientTransport::send_async`，把请求（编码后的线路字节 + 响应帧提取器 + 截止时间）提交给 `detail::make_client_reactor()` 返回的共享 reactor，在完成回调里解码。两端都是事件驱动（IOCP/epoll 或 Asio io_context），禁止 SO_RCVTIMEO 轮询阻塞读。

**验证标准：换用新传输时，既有测试和示例程序零改动全部通过——否则说明抽象泄漏了，先修抽象再加功能。**

### 2.10 测试策略

- 每种传输一个**真实往返测试**（真实 socket/管道，不用 mock）。
- 一个**一致性测试**：同一个 handler 同时挂 memory + tcp + pipe，断言三种端点返回完全相同——这是"业务与传输解耦"的直接证据。
- 编解码器独立测试：往返、分帧累积、非法输入拒绝。
- **超时/取消行为测试**（4.5 节判定标准）：慢服务端 + 限时 → `Timeout`；慢服务端 + 取消 → 快速 `Cancelled`；缺省 `CallContext` 回归不变。
- **并发模型测试**（2.7 节判定标准）：一批只连接不发送的空闲连接挂起期间，新请求必须立即被服务（`idle_connections_do_not_starve_workers`——旧模型下会饿死）；多路并发请求全部得到响应。
- **网络后端双跑**：`ctest` 注册 `unit_transport_native/asio` 与 `unit_session_native/asio`（`--net-backend=asio`），同一套验收在 Native 与 Asio 下各跑一遍；另有 `test_net_backend.cpp` 专测后端切换、超时/取消语义一致性。
- **测试按用例组拆分为独立二进制**（`tests/CMakeLists.txt`）：`unit_core`（框架内核 + 业务分层）、`unit_transport`（五传输 + 后端切换）、`unit_session`（长连接会话层）、`unit_concurrency`（WorkerPool + L1 并发回归）、`unit_game_domain`（游戏领域模型）、`unit_game_config`（配置表加载与引用完整性）、`unit_integration`（端到端集成）。拆分带来三项收益：① 故障隔离——任一组崩溃不影响其他组的结论，ctest 能精确定位失败组；② 可并行执行，各组是独立进程；③ 进程状态隔离——长驻 socket/线程资源不跨组累积，杜绝「第 N 组因前 N-1 组的资源残留而失败」的串扰。
- **测试进程不得被环境因素误伤**：所有测试经 `cmake/run_tests.cmake` 包装执行。该包装器通过结果文件（`--result-file=`）区分两种失败：结果文件显示 `failed>0` 属**真实断言失败**，立即失败、绝不重试；进程被外部终止（无结果文件或 `failed=0`）则重试确认。**真实失败永不被掩盖**，CI 干净环境不会触发重试路径，信号与直接执行完全一致。
- 传输测试是全框架测试金字塔（6.1 节）的 integration 层组成部分。

### 2.11 进程间 RPC（IPC）方法论

进程间通信在本框架中**不是新机制，而是传输选型 + 进程生命周期管理**：信封协议、帧编解码、超时/取消契约（4.5）、请求 ID 对账（4.6）对所有 IPC 形态完全一致，业务代码零改动。

**三种 IPC 形态与选型**：

| 形态 | 传输 | 适用 | 关键特征 |
|---|---|---|---|
| 同机独立进程 | `pipe://` | 常驻服务 ↔ 多客户端 | 通道独立于进程生命周期，可多连接并发 |
| 跨机进程 | `tcp://` | 分布式部署 | 跨网络，需考虑安全认证 |
| 父子进程嵌入式 | `stdio://` | 主程序拉起 helper 子进程 | 零端口零命名，通道随进程生灭，LSP 模式 |

**父子进程 RPC 标准流程**（`stdio://`，LSP 模式）：

1. **拉起**：父进程 `StdioClientTransport::spawn("helper.exe --worker")`——框架重定向子进程 stdin/stdout 为 RPC 通道（Windows：唯一命名的双向管道对 + 标准流句柄继承；POSIX：pipe + dup2 + exec），父端通道端为 overlapped/非阻塞，满足 4.5 的 deadline + 取消契约。
2. **子进程侧**：`server.listen("stdio://")`（或直接 `StdioServerTransport`），主线程 `wait()` 把控制权交给服务循环。
3. **握手**：首个业务调用（或专用 echo/version 接口）确认通道与协议可用，再进入正式业务。
4. **调用**：父端拿到的是标准 `IClientTransport`——可直接包进 `ApiClient`，信封语义与其他传输完全一致。
5. **优雅退出协议 = EOF**：父端关闭通道（`disconnect()` 或析构）→ 子进程读到 EOF → 服务循环退出 → 子进程自然结束。**框架不发明 shutdown 帧**——管道断开本身就是最可靠的退出信号，崩溃场景同样适用。
6. **兜底**：`ChildProcess` 析构时等 5 秒，超时 `terminate`——任何路径不留下孤儿/僵尸进程。

**单通道串行化契约（stdio 特有，必须遵守）**：

stdio 是**常驻单通道**：同一时刻只允许一个在途请求（`send` 内部互斥）。多个并发请求的帧会交错，破坏长度前缀帧边界。需要并发的父子通信用多个通道实例，或改用 `pipe://` 的多连接模型。选 stdio 的收益（零配置、随进程生灭）正是以串行为代价的——这是明码标价的取舍，不是缺陷。

**崩溃检测 = 通道错误**：子进程崩溃 → 父端写得到 `EPIPE`/`ERROR_BROKEN_PIPE` → `NetworkError`（消息注明"子进程通道已断开"）。重启策略（重新 spawn）由业务层决定，框架不自动重试——与 4.6 的幂等原则一致：崩溃前已送达的请求结果未知。

**POSIX 专项**：必须 `SIGPIPE = SIG_IGN`（框架已处理），否则"子进程已死 + 父端写"会直接杀死父进程而不是返回错误。统一入口是 `framework/core/signals.hpp` 的 `fw::ignore_sigpipe()`（幂等，Windows 空操作）；各可执行入口在 `main` 开头调用一次，框架内部的 RPC 子进程、原生 reactor 写路径、socket 工具与 stdio pipe 写也会自行兜底。库级另用 `MSG_NOSIGNAL` 做单次 send 防护（仅 Linux 支持；macOS/BSD 无此标志，靠进程级 SIG_IGN）。`fork+exec` 还需两条硬约束：① exec 状态用 `FD_CLOEXEC` 管道回传（读到 errno = 启动失败，EOF = 成功），否则命令不存在时 `spawn` 会误报成功；② `waitpid` 成功回收后必须清空 `pid_`，否则析构时二次 wait 失败会误入 `terminate() → wait_for(-1)` 无限等待，进程无法退出（Windows 的 `WaitForSingleObject` 对已结束句柄仍返回信号，不会暴露此问题）。

### 2.12 桌面 GUI 的接入边界

`apps/gui_main.cpp`（Windows 原生 Win32，目标 `task-gui`）是一个**界面层示例**，用来说明"换界面不换业务"如何落地：

- 界面只做三件事：读输入控件、显示结果、驱动消息泵。请求一律经 `fw::ApiClient::from_endpoint(endpoint, token)` 发出，与 CLI / SDK 共用信封、鉴权和可插拔传输；端点框改成 `tcp://` 或 `pipe://` 即切换传输，业务与界面代码都不用改。
- **网络调用不得在 UI 线程执行**：按钮点击后把端点/令牌/标题复制进 `JobContext`，工作线程同步调用 `ApiClient`，结果用 `PostMessage(WM_APP+1)` 回投；UI 线程只处理 `JobResult`，避免阻塞消息循环产生"假死"。
- 控件文本统一 UTF-8/WCHAR 显式转换（`MultiByteToWideChar` / `WideCharToMultiByte`），避免中文标题在 Win32 控件与 JSON 之间乱码；字体显式设为 9pt Microsoft YaHei UI，否则 `DEFAULT_GUI_FONT` 的位图行高会让中文列表项上下重叠。
- 面板的「功能」下拉框是**架构验收清单**：每一项都直接调用本章各节的真实 API——五种传输（含 stdio 的 EOF/超时/启动失败）、双后端切换、三种调用模式、超时/取消/RequestId、WorkerPool 并发、协议编解码、仓储切换与领域校验、鉴权。演示代码与 `tests/` 的断言使用同一套公开接口，不通过测试专用后门。
- 需要服务端的演示项（HTTP/TCP/管道/调用语义/鉴权）**不依赖外部进程**：先连配置端点，失败则在 GUI 进程内起一个 `fw::Server`，装配同一套 `Router` + `HttpController` + `BearerAuth` + `TaskUseCases`（与 `task-server` 的组合根同构），在独立端点重跑；日志标明走的是外部还是内置服务端。这样"演示能跑通"与"外部进程是否已启动"解耦，同时仍然走真实传输代码。
- 业务演示链接 `app_lib` 并直接实例化 `TaskUseCases` + 内存/文件仓储，验证"换仓储不改用例"；其余演示只依赖 `framework`，界面层不穿透到领域细节。
- 该目标仅在 `WIN32` 下加入构建，Linux/macOS 不编译；CI 三平台不需要引入 Qt/wxWidgets 等第三方依赖。其他平台若要做桌面客户端，替换本节第一层壳即可，下面 `ApiClient` 契约完全不变。

---

## 三、架构分层方法论

分层不是目录习惯，是**依赖方向的法律**。每条规则都有对应的判定方法，违反即编译期或评审期打回。

### 3.1 分层与依赖方向

```
interfaces → application → domain ← infrastructure
                  ↑
              framework（所有层可用）
```

| 层 | 职责 | 允许依赖 | 禁止依赖 |
|---|---|---|---|
| domain | 实体、值对象、领域服务、仓储**接口** | `core/result.hpp` + 标准库 | net / serial / 存储实现 / 任何具体技术 |
| application | 用例编排（一个方法 = 一个用户动作）、DTO | domain + core | 具体传输、具体存储 |
| infrastructure | 仓储实现、传输实现、鉴权 | domain 接口 + framework 全部 | application（避免环形依赖） |
| interfaces | CLI 解析、HTTP 控制器（信封编码） | application + framework | 直接操作实体（一律经 DTO） |
| apps（组合根） | **唯一装配点** | 全部 | —— |

**判定方法**：domain 的头文件编译时不需要任何网络/存储头——拿掉整个 `net/` 和仓储实现，domain 依然编译通过，分层就是干净的。

### 3.2 四条结构铁律

1. **不变量由实体守卫。** 构造函数私有 + 静态工厂（如 `Task::create` 校验标题非空、长度上限），非法状态不可表示——外部无法构造出坏数据。
2. **用例 = 用户动作。** application 每个方法对应一个用户动词（add/list/done），不写"工具函数堆"。判断标准：这个方法能不能被产品经理听懂。
3. **仓储接口在 domain、实现放 infrastructure。** 这是"换数据库不改业务"的结构保证，不是文档口号。
4. **组合根唯一。** 装配只发生在 `apps/` 入口；其余任何代码不允许 new 仓储/传输/客户端。禁止携带业务状态的全局单例（Logger/Config 这类无状态设施除外）。

### 3.3 C/S 交互流程（传输无关）

```
客户端                              服务端
ApiClient.call(method, path, json)  Server（N 种传输并行监听）
  → IClientTransport.send()           → 传输层收字节 → codec 还原消息
  → 解析 {code,message,data}          → Router.dispatch(request)
  → 错误码映射为 fw::Error            → Controller (鉴权) → UseCases (业务)
                                      → ApiEnvelope → codec 编码 → 回传
```

业务层不知道 HTTP、TCP 或管道的存在。客户端拿到的是 `fw::Json` 或 `fw::Error`。

---

## 四、横切关注点方法论

### 4.1 错误处理

1. **业务失败一律 `Result<T>` 显式返回，不用异常控流程。** 调用方必须处理错误分支才能拿到值——编译器强迫你面对失败。
2. **异常只允许出现在框架兜底边界**：传输实现调用 handler 处统一 `try/catch` 转信封 500（三个传输都如此实现）。业务代码内禁止 `try/catch`，除非在转换第三方/系统调用边界。
3. **错误码归属唯一**：`ErrorCode` 全表定义在 framework（Ok/InvalidArgument/NotFound/AlreadyExists/Unauthorized/Forbidden/Timeout/NetworkError/ProtocolError/Internal/Cancelled）。业务不得发明私有错误码；新语义先扩 `ErrorCode`，保证跨传输语义一致。`Timeout`/`Cancelled` 只出现在客户端调用路径（4.5 节），服务端 handler 永远不产生它们。

### 4.2 配置

1. **三级优先，已实现并测试**：环境变量（`APP_` 前缀）> 配置文件（KEY=VALUE）> 代码默认值。
2. **什么该配置**：随部署变化的量——地址、端口、token、数据路径、端点列表。**什么不该**：业务规则（归 domain，写死在领域服务里）。
3. **端点即配置**：`server.endpoints=http://...,tcp://...,pipe://...`，逗号分隔列表决定服务端挂哪种传输——这是铁律 3 的落地形式。

### 4.3 日志

| 级别 | 语义 | 例子 |
|---|---|---|
| Debug | 开发期细节，默认关闭 | 帧内容、解析过程 |
| Info | 生命周期事件 | "监听 tcp://..."、启停 |
| Warn | 可自动恢复的异常 | 重试、降级 |
| Error | 需要人介入的失败 | 绑定失败、handler 崩溃 |

- tag 规范 `组件.角色`（`http.server` / `tcp.server`），保证 grep 可过滤。
- **禁止记录敏感信息**：token、个人数据、密钥。日志会进文件和聚合系统。

### 4.4 线程安全契约（业务方义务，非可选）

`WorkerPool` 意味着 **handler 会被多个线程并发调用**。写进契约：

1. 组合根装配进 handler 路径的所有共享状态必须线程安全（示例：`MemoryTaskRepository` 内部 `std::mutex` 保护全部读写）。
2. 传输实现之间不共享可变状态；`WorkerPool` 是唯一并发入口，不另起线程。
3. handler 代码禁止依赖 `thread_local` / 调用线程身份。
4. 评审判定：任何新增共享可变状态，必须当场指出锁保护方案或改为无共享设计。

### 4.5 超时与取消契约（非可选）

**任何阻塞调用都必须可以限时、可以取消**——这是高标准 C/S 框架的底线：网络对端不可信（可能慢、可能死、可能永远不来），客户端不能被一次调用永久挂死。实现为 `CallContext`（`framework/net/transport.hpp`），贯穿全部传输与 SDK 入口：

```cpp
struct CallContext {
    std::chrono::milliseconds timeout{0};   // 0 = 不限时
    CancelToken cancel;                     // 空 = 不可取消
};

// 同步限时
client.call("GET", "/api/tasks", {}, {.timeout = std::chrono::seconds(3)});
// 异步可取消（任意线程触发）——取消只在请求送达服务端之前生效：
// 排队中/发送中取消 → 短路返回 Cancelled（请求未发出）；
// 请求已送达后取消 → 无效，调用等到服务端响应或超时为止。
auto token = std::make_shared<fw::CancellationToken>();
auto future = client.call_async("GET", "/api/tasks", {}, {.cancel = token});
token->cancel();
```

契约条款（新增传输实现必须逐条满足）：

1. **总时长契约（超时定义）**：`timeout` 非零时，从进入 `send` 到返回的总耗时不得超过它——连接、发送、等待响应各阶段共享**同一个截止时间**（`steady_clock` deadline），不是每阶段各算一个超时。**超时 = 任务未在规定时间内完成**，返回 `ErrorCode::Timeout`；错误消息必须区分两种形态：
   - **未送达超时**（连接/发送阶段到点）：请求根本没到服务端，**可安全重试**；
   - **已送达超时**（等待响应阶段到点）：请求已到、任务未完成，服务端可能仍在处理甚至已生效，**切勿盲目重试**（结果未知，4.6 节）。
2. **取消的生效窗口 = 请求送达前**（阶段边界，见第 9 条）：窗口内 `cancel()` 触发后，传输实现必须把阻塞中的 connect/send 尽快唤醒并返回 `ErrorCode::Cancelled`，不得等待自然超时。socket 用 `shutdown` + `CancelIoEx`（Windows 上 `shutdown` 实测无法唤醒另一线程阻塞中的 I/O，必须用 `CancelIoEx`）；管道 Windows 端用 overlapped I/O + `CancelIoEx`。I/O 循环在每次重试前检查令牌（`should_abort`），防止中断后的 `EINTR` 误重试。**等待响应阶段不得注册取消回调**（`should_abort` 恒 false），只受 deadline 约束。
3. **句柄安全**：跨线程唤醒只允许 `shutdown`/`CancelIoEx`（不结束句柄生命周期）；`close` 永远由 I/O 线程独占完成。取消回调注册用 RAII（`CancelRegistration`），且**在请求帧发送完成后立即 `reset()` 注销**——保证取消窗口精确闭合。
4. **错误归属唯一**：取消窗口内被唤醒 → `Cancelled`（无论底层报什么网络错误，由传输层在窗口内判定，SDK 不做事后归一化）；deadline 到点 → `Timeout`（按送达与否区分消息，见第 1 条）。业务只需判断这两个码。
5. **取消是协作式，不抢占业务**：服务端 handler 一旦执行不可被框架抢占（进程内 `memory://` 传输同理——只做派发前检查）。超过框架边界的长任务应由业务自行接受取消令牌。
6. **服务端资源卫生**：已接受连接必须设置空闲超时（本框架 60s）——对端连上不发数据时断开，防止挂死连接长期占用线程池线程。此为资源保护优化，不是调用契约的一部分。
7. **缺省零开销**：`CallContext` 缺省 = 不限时、不可取消，路径上不引入任何额外轮询/线程。

判定标准：对任意传输实现，"慢服务端 + 客户端限时" 必须在 deadline 附近返回 `Timeout`（送达与否在消息中可区分）；"排队中取消" 必须短路返回 `Cancelled` 且请求不出门；"请求送达后取消" 必须被忽略，调用等到服务端响应。三者都有传输级测试（`test_transport.cpp`）。

8. **语义边界（最重要的一条）**：`Timeout` / `Cancelled` 只是**客户端等待结束**，不是业务事实。超时后服务端可能没收到、可能正在处理、可能已入库；框架层绝不假设服务端结果——结果语义归业务层处理（4.6 节）。取消按第 9 条的阶段边界执行后，`Cancelled` 的结果是确定的（服务端未收到请求）。

9. **取消的阶段边界（不可逾越）**：取消是**分阶段的**，不是任何时刻都能取消：

   | 阶段 | 请求状态 | 取消行为 | 结果 |
   |---|---|---|---|
   | 排队（ApiClient 线程池队列中） | 未出门 | 短路，请求不发 | `Cancelled`，**请求未发出** |
   | 发送前（连接 + 发送请求帧） | 未送达 | 唤醒阻塞 I/O，中止 | `Cancelled`，**请求未送达** |
   | 已发送（等待响应） | 已送达，可能处理中 | **取消无效** | 等到响应（成功/业务错误）或 `Timeout` |

   理由：请求一旦送达服务端，服务端可能已在处理甚至已入库——撤回是不可能的，"取消"一个已送达的请求在语义上是撒谎。调用方若确需停止服务端处理，走业务级取消协议（4.6 节：task_id + cancel 接口），框架不代劳。

10. **超时与取消的语义互补**：`Cancelled`（窗口内）= 结果确定，什么都没发生；`Timeout`（未送达）= 结果确定，什么都没发生，可安全重试；`Timeout`（已送达）= 结果未知，对账后再决定。三者覆盖了"等待失败"的全部形态，不允许出现语义含糊的第四种。

### 4.6 业务级超时与取消：幂等、对账与补偿

4.5 的等待控制原语**有意不假设业务结果**，因为框架无从知道 handler 做了什么。把"超时 = 失败"写进框架就是错误抽象。按 4.5 的阶段边界，等待失败的结果语义已经分好了层，业务层在此基础上构建：

1. **结果确定的两类，可放心处理**：排队中/发送前被取消（`Cancelled`）、未送达超时——请求根本没到服务端，**确定未执行**，可以直接重试（配合幂等保护更稳）。
2. **结果未知的一类，谨慎处理**：已送达超时——服务端结果三态（未处理 / 处理中 / 已生效）不可区分。业务代码不得把它直接当"操作失败"处理。
3. **重试必须有幂等保护**：非幂等操作（创建、扣款、计数）在已送达超时后自动重试 = 可能重复入库。要么操作设计为幂等（服务端按业务键去重/唯一约束），要么禁止自动重试，改为人工/对账决策。
4. **想知道"服务端到底做没做成"→ 凭请求 ID 对账**：框架为每次调用自动注入 `X-Request-Id` 头（`fw::kRequestIdHeader`），所有传输在响应中回显；`Timeout` 错误消息附带该 ID。拿它查服务端日志/入库记录即可区分三态。业务自己的幂等键放业务字段，不复用这个头。
5. **要"真正取消服务端任务"→ 业务级取消协议**：框架取消令牌只在请求送达前生效（4.5 第 9 条）；请求送达后想停止服务端处理是业务接口——异步任务模式（`POST` 提交返回 task_id → `GET` 查状态 → 业务 cancel 接口），服务端在安全点响应取消；已生效的部分用**补偿操作**回滚（业务事务/Saga 由 domain 层设计，框架不代劳）。
6. **超时取值原则**：交互式操作取短超时（快失败 + 查询确认）；长任务一律走异步任务模式，不用"越来越长的超时"去等一个注定慢的操作。

---

## 五、依赖管理方法论

1. **默认零第三方依赖**：只用标准库 + 操作系统 API。收益：离线可编译、零供应链风险、零学习成本。
2. **引入依赖的三道门槛（同时满足才允许）**：
   - 标准库无法合理实现（如 TLS、数据库驱动、压缩）；
   - 单向引入——只有 infrastructure / net 层的实现文件能 include，domain、application、interfaces 禁止；
   - 锁定版本，CI 上验证编译与测试。
3. **唯一例外：Asio 网络后端**。按用户要求引入 standalone Asio 1.34.2（Boost 不需要），vendor 到 `third_party/asio/include` 并随附 Boost Software License 1.0，固定版本、离线可编译；只在 `net/asio_*_reactor.cpp` 内 include，且不进入任何公共头。Native 后端仍是零依赖默认实现。CMake 用 `SYSTEM PRIVATE` 引入，避免第三方头的告警污染本项目零警告基线。
4. **平台 API 必须经过适配层**（`platform.hpp` / `socket_util.hpp`），`#ifdef _WIN32` 不允许散落在业务代码里。

---

## 六、质量方法：测试与验收（DoD）

### 6.1 测试金字塔

| 层级 | 测什么 | 怎么测 |
|---|---|---|
| domain 单测 | 纯业务规则 | 无 I/O，毫秒级，随手跑 |
| application 用例测试 | 用例编排 + 真实内存仓储 | 不 mock 被测对象 |
| integration 端到端 | 真实传输往返 | 真实 socket/管道，不用 mock |
| 一致性测试 | 同一 handler 挂 N 种传输，断言结果相同 | 解耦质量的直接证据 |

### 6.2 Definition of Done——五条全满足才叫"完成"

1. **编译零警告**（dev + release 双配置）。
2. **全部测试通过**，且为新功能补了对应层级的测试。
3. **端到端真实验证**：启动服务端 → 真实客户端（CLI/SDK/curl）调通，不是只跑了单测。
4. **文档同步**：FRAMEWORK.md / README 中涉及的概念、表格、示例已更新。
5. **工作区日志记录**：做了什么、排掉了什么问题、验证结果。

未验证的"应该没问题"等于没完成；验证失败的如实上报，不粉饰。

### 6.3 性能基线

关键路径必须有实测数字（当前基线：TCP 传输 health 小帧，顺序 ≈ 2200 req/s / 0.46ms，20 线程并发 ≈ 8800 req/s / 0.11ms）。凡改动并发模型、序列化、帧协议，必须重测对比基线，退化超过 20% 需说明原因。

---

## 七、接口演进规则

1. **fw:: 公共接口的兼容承诺**：可以新增能力，破坏性签名变更必须同步修改框架内所有实现——编译器会强制找全，这是把"漏改"变成"编译错误"的结构手段。
2. **抽象泄漏判定**（与 2.8 一致）：换一种实现导致既有测试要改——先修抽象，再加功能。
3. **弃用流程**：先保留旧名（别名/转发头）并标注，文档同步说明替代方案，确认无使用后再删。

---

## 八、三种复用方式

### 方式 1：脚手架生成新产品（推荐）

```bash
python tools/scaffold.py order F:/projects/order-system
```

生成的项目包含完整 framework 内核、编译脚本、Docker、CI、测试，以及按产品名填充的模板代码。生成后即可：

```bash
cd F:/projects/order-system
toolchain/scripts/build.sh release
```

产物 `order-server.exe` 已经能跑（带 `/health` 接口）。接下来照 `templates/README.md` 填业务即可。

### 方式 2：在当前项目里加新产品

1. 在 `include/<product>/` 和 `src/<product>/` 下按分层建目录。
2. 复制 `templates/` 下的三个模板，替换占位符。
3. 在 `CMakeLists.txt` 添加一个业务库，链接 `framework`。
4. 组合根（`apps/`）里装配你的仓储、用例、控制器。

### 方式 3：只复用某个内核组件

framework 各头文件相互独立，可以单独使用。比如只要 JSON：

```cpp
#include "framework/serial/json.hpp"
auto parsed = fw::Json::parse(R"({"name":"订单"})");
if (parsed.ok()) {
    std::cout << parsed.value().at("name").as_string() << '\n';
}
```

---

## 九、编译环境

| 方式 | 命令 |
|---|---|
| 一键（bash） | `toolchain/scripts/build.sh [dev\|release\|linux\|macos\|mingw-cross]`；CMake < 3.21（如 WSL 20.04 自带 3.16）自动降级为直接配置，产物在 `build/wsl-<预设>-<后端>/bin/` |
| 一键（PowerShell） | `toolchain/scripts/build.ps1 -Preset release` |
| 环境探测 | `toolchain/scripts/detect-env.sh` 或 `.ps1` |
| 跨平台预设 | `cmake --preset linux` / `macos` / `mingw-cross` |
| 手动 | `cmake --preset dev && cmake --build --preset dev && ctest --preset dev` |

工具链文件在 `toolchain/cmake/`，CI 矩阵在 `.github/workflows/ci.yml`（Ubuntu/macOS/Windows 三平台）。
若本机缺 ASan/UBSan 运行库，`Sanitizers.cmake` 会自动探测并降级，不会编译失败。

---

## 十、扩展点

- **换存储**：实现 `domain` 定义的仓储接口，在组合根替换。
- **加通信方式**：按第 2.9 节六步流程，固定成本，业务零改动。
- **换消息格式**：新增 `IMessageCodec` 实现，在传输实现里替换即可。
- **加认证方式**：在 `framework/net/auth.hpp` 旁新增中间件，控制器入口调用。
- **换序列化**：替换 `framework/serial/json.hpp` 的实现，保持 `parse/dump` 接口即可。
