#include "reactor.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <exception>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

#include "framework/core/log.hpp"
#include "framework/core/native_thread.hpp"
#include "framework/core/sleep.hpp"
#include "framework/net/codec.hpp"

#include <cctype>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#ifdef __APPLE__
// Darwin 无 epoll：用 kqueue 实现本文件所需的 epoll API 子集。
#include "epoll_shim.hpp"
#else
#include <sys/epoll.h>
#endif
#include <unistd.h>
#endif

namespace fw::detail {

namespace {

// 单帧大小上限（与 codec/传输一致）。
constexpr std::size_t kMaxFrameSize = 16u * 1024u * 1024u;
// 服务端空闲超时：连接建立后长时间无数据则断开（4.5 资源卫生）。
constexpr long kServerIdleTimeoutMs = 60'000;
// 单次 reactor 读事件的数据块。
constexpr std::size_t kReadChunk = 64u * 1024u;

SteadyTime now() { return std::chrono::steady_clock::now(); }

bool idle_expired(SteadyTime last) {
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        now() - last).count();
    return elapsed > kServerIdleTimeoutMs;
}

// ============ 帧提取器 ============

class LengthPrefixExtractor final : public IFrameExtractor {
public:
    bool extract(std::string& buffer, std::string& frame, bool& fatal) override {
        if (buffer.size() < 4) return false;
        const auto length = LengthPrefixedJsonCodec::payload_length(buffer);
        if (length == 0 || length > kMaxFrameSize) {
            fatal = true;
            return false;
        }
        if (buffer.size() < 4 + length) return false;
        frame.assign(buffer, 0, 4 + length);
        buffer.erase(0, 4 + length);
        return true;
    }
};

class HttpExtractor final : public IFrameExtractor {
public:
    bool extract(std::string& buffer, std::string& frame, bool& fatal) override {
        const auto head_end = buffer.find("\r\n\r\n");
        if (head_end == std::string::npos) {
            // 头块本身超出上限：协议错误
            if (buffer.size() > kReadChunk) fatal = true;
            return false;
        }

        std::size_t content_length = 0;
        std::size_t line_start = 0;
        while (line_start < head_end) {
            const auto line_end = buffer.find("\r\n", line_start);
            if (line_end == std::string::npos || line_end > head_end) break;
            const auto colon = buffer.find(':', line_start);
            if (colon != std::string::npos && colon < line_end) {
                std::string name = buffer.substr(line_start, colon - line_start);
                std::string value = buffer.substr(colon + 1, line_end - colon - 1);
                lower_in_place(name);
                trim_in_place(value);
                if (name == "content-length") {
                    try {
                        content_length = std::stoull(value);
                    } catch (...) {
                        fatal = true;
                        return false;
                    }
                }
            }
            line_start = line_end + 2;
        }

        if (content_length > kMaxFrameSize) {
            fatal = true;
            return false;
        }
        const auto total = head_end + 4 + content_length;
        if (buffer.size() < total) return false;
        frame.assign(buffer, 0, total);
        buffer.erase(0, total);
        return true;
    }

private:
    static void lower_in_place(std::string& s) {
        for (auto& c : s) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
    }
    static void trim_in_place(std::string& s) {
        const auto start = s.find_first_not_of(" \t");
        if (start == std::string::npos) {
            s.clear();
            return;
        }
        const auto end = s.find_last_not_of(" \t\r");
        s = s.substr(start, end - start + 1);
    }
};

} // namespace

std::shared_ptr<IFrameExtractor> make_length_prefix_extractor() {
    return std::make_shared<LengthPrefixExtractor>();
}

std::shared_ptr<IFrameExtractor> make_http_extractor() {
    return std::make_shared<HttpExtractor>();
}

// ============ 公共派发逻辑（两种后端共用） ============
// handler 在 WorkerPool 执行（业务可阻塞），响应回投 reactor 异步写出。
// 派发逻辑与平台耦合紧密（捕获连接生命周期），由各后端内联实现。

#ifdef _WIN32
// ============================================================================
// Windows 后端：IOCP 完成端口
// ============================================================================

namespace {

constexpr ULONG_PTR kShutdownKey = 1;

struct Conn {
    HANDLE handle = INVALID_HANDLE_VALUE;  // socket（可转 HANDLE）或管道句柄
    bool is_pipe = false;
    std::string rx_buf;
    std::mutex tx_mutex;
    std::string tx_pending;
    bool tx_active = false;
    std::size_t in_flight = 0;  // 已派发未回写的帧数；tx_mutex 保护
    bool write_shutdown = false;  // 已发出写方向 FIN；tx_mutex 保护
    std::atomic<bool> closed{false};
    // 完成线程写、timer 线程读：与 asio 后端一致用原子 epoch count，
    // 避免跨线程读写 time_point 造成数据竞争。
    std::atomic<SteadyTime::rep> last_activity{now().time_since_epoch().count()};
};

// OVERLAPPED 扩展：携带连接与缓冲，完成时由完成线程释放。
struct OvCtx : OVERLAPPED {
    std::shared_ptr<Conn> conn;
    bool is_rx = false;
    std::unique_ptr<char[]> buffer;
    DWORD length = 0;
};

} // namespace

struct ServerReactor::Impl {
    std::shared_ptr<IFrameExtractor> extractor;
    FrameHandler on_frame;
    std::unique_ptr<WorkerPool> pool;
    std::size_t nthreads = 2;

    HANDLE iocp = nullptr;
    // 已投递且尚未被完成线程回收的 OvCtx 数量；停机排空用。
    std::atomic<std::size_t> outstanding_io{0};
    std::vector<fw::detail::NativeThread> workers;
    fw::detail::NativeThread acceptor;
    fw::detail::NativeThread timer;
    std::atomic<bool> running{false};

    // socket 监听（0 或 1 个）
    socket_t listen_fd = kInvalidSocket;
    // 命名管道监听（0 或 1 个）；atomic：acceptor 与 stop 跨线程访问
    std::atomic<HANDLE> pending_pipe{INVALID_HANDLE_VALUE};
    std::wstring pipe_path;

    std::mutex conns_mutex;
    std::map<HANDLE, std::shared_ptr<Conn>> conns;

    // ---------- 连接生命周期 ----------
    void close_conn(const std::shared_ptr<Conn>& conn) {
        if (conn->closed.exchange(true)) return;
        HANDLE h;
        {
            std::lock_guard<std::mutex> lock(conn->tx_mutex);
            h = conn->handle;
            conn->handle = INVALID_HANDLE_VALUE;
        }
        if (h != INVALID_HANDLE_VALUE) {
            // 先摘映射再关闭：句柄可能被系统复用给新 accept 的连接，
            // 晚 erase 会误删新连接映射，导致其完成包被当成无主连接丢弃。
            {
                std::lock_guard<std::mutex> lock(conns_mutex);
                conns.erase(h);
            }
            CancelIoEx(h, nullptr);  // 中止在途 I/O：完成包会释放 OvCtx
            CloseHandle(h);
        }
    }

    // 写方向优雅关闭：发出 FIN 后保留读方向，等对端有序断开或由
    // idle timer / stop 回收。直接 close_conn 时若仍有 pending 读，
    // Windows closesocket 会触发 abortive close，对端收到 WSAECONNRESET。
    void shutdown_write(const std::shared_ptr<Conn>& conn) {
        // 与 close_conn 共用 tx_mutex：从取句柄到发出 FIN 的整个窗口内，
        // close_conn 不能关闭并让系统把该句柄复用给新连接，否则 FIN 会
        // 落到新连接的 socket 上。
        std::lock_guard<std::mutex> lock(conn->tx_mutex);
        if (conn->closed.load(std::memory_order_acquire) ||
            conn->write_shutdown ||
            conn->handle == INVALID_HANDLE_VALUE) return;
        conn->write_shutdown = true;
        if (!conn->is_pipe) {
            shutdown_write_socket(reinterpret_cast<socket_t>(conn->handle));
        }
    }

    // ---------- I/O 投递 ----------
    void post_rx(const std::shared_ptr<Conn>& conn) {
        if (conn->closed.load(std::memory_order_acquire)) return;
        auto ctx = std::make_unique<OvCtx>();
        ctx->conn = conn;
        ctx->is_rx = true;
        ctx->length = static_cast<DWORD>(kReadChunk);
        ctx->buffer.reset(new char[kReadChunk]);
        // 必须在提交 I/O 之前计数：同步完成可能让完成线程先跑到回收路径。
        outstanding_io.fetch_add(1, std::memory_order_relaxed);

        BOOL ok = TRUE;
        DWORD err = 0;
        // 与 close_conn 共用 tx_mutex：提交 I/O 的整个窗口内句柄不会被关闭。
        {
            std::lock_guard<std::mutex> lock(conn->tx_mutex);
            if (conn->closed.load(std::memory_order_acquire) ||
                conn->handle == INVALID_HANDLE_VALUE) {
                outstanding_io.fetch_sub(1, std::memory_order_relaxed);
                return;
            }
            if (conn->is_pipe) {
                ok = ReadFile(conn->handle, ctx->buffer.get(), ctx->length,
                              nullptr, ctx.get());
                if (!ok) err = GetLastError();
            } else {
                WSABUF wsa{ctx->length, ctx->buffer.get()};
                DWORD flags = 0;
                ok = WSARecv(reinterpret_cast<socket_t>(conn->handle), &wsa, 1,
                             nullptr, &flags, ctx.get(), nullptr) == 0;
                if (!ok) err = static_cast<DWORD>(WSAGetLastError());
            }
        }
        if (!ok && err != ERROR_IO_PENDING && err != WSA_IO_PENDING) {
            outstanding_io.fetch_sub(1, std::memory_order_relaxed);
            return;  // ctx 析构 → 连接引用释放；完成线程稍后收敛
        }
        static_cast<OvCtx*>(ctx.release());  // 所有权移交完成端口
    }

    void post_tx(const std::shared_ptr<Conn>& conn) {
        std::unique_ptr<OvCtx> ctx;
        BOOL ok = TRUE;
        DWORD err = 0;
        bool failed = false;
        {
            std::lock_guard<std::mutex> lock(conn->tx_mutex);
            if (conn->tx_active || conn->closed.load(std::memory_order_acquire) ||
                conn->tx_pending.empty()) {
                return;
            }
            conn->tx_active = true;
            ctx = std::make_unique<OvCtx>();
            outstanding_io.fetch_add(1, std::memory_order_relaxed);
            ctx->conn = conn;
            ctx->is_rx = false;
            const std::size_t chunk = std::min<std::size_t>(conn->tx_pending.size(),
                                                            1024u * 1024u);
            ctx->length = static_cast<DWORD>(chunk);
            ctx->buffer.reset(new char[chunk]);
            std::memcpy(ctx->buffer.get(), conn->tx_pending.data(), chunk);
            conn->tx_pending.erase(0, chunk);
            if (conn->handle == INVALID_HANDLE_VALUE) {
                conn->tx_active = false;
                outstanding_io.fetch_sub(1, std::memory_order_relaxed);
                return;
            }
            // 提交窗口与 close_conn 互斥，避免句柄被关闭/复用后仍被写入。
            if (conn->is_pipe) {
                ok = WriteFile(conn->handle, ctx->buffer.get(), ctx->length,
                               nullptr, ctx.get());
                if (!ok) err = GetLastError();
            } else {
                WSABUF wsa{ctx->length, ctx->buffer.get()};
                ok = WSASend(reinterpret_cast<socket_t>(conn->handle), &wsa, 1,
                             nullptr, 0, ctx.get(), nullptr) == 0;
                if (!ok) err = static_cast<DWORD>(WSAGetLastError());
            }
            if (!ok && err != ERROR_IO_PENDING && err != WSA_IO_PENDING) {
                conn->tx_active = false;
                failed = true;
            } else {
                static_cast<OvCtx*>(ctx.release());
            }
        }
        if (failed) {
            outstanding_io.fetch_sub(1, std::memory_order_relaxed);
            close_conn(conn);
        }
    }

    void queue_response(const std::shared_ptr<Conn>& conn, std::string response) {
        {
            std::lock_guard<std::mutex> lock(conn->tx_mutex);
            if (conn->closed.load()) return;
            conn->tx_pending += std::move(response);
            if (conn->in_flight > 0) --conn->in_flight;
        }
        post_tx(conn);
    }

    // ---------- 完成线程 ----------
    void worker_loop(std::size_t index) {
        // 每个完成线程持有独立停机令牌，避免一个线程吞掉全部令牌后
        // 其他线程永久阻塞在 GetQueuedCompletionStatus。
        const ULONG_PTR my_shutdown_key = kShutdownKey + index + 1;
        auto release_ctx = [this](OvCtx* ctx) {
            delete ctx;
            outstanding_io.fetch_sub(1, std::memory_order_acq_rel);
        };
        auto is_shutdown_key = [this](ULONG_PTR key) {
            return key > kShutdownKey && key <= kShutdownKey + nthreads;
        };

        for (;;) {
            DWORD bytes = 0;
            ULONG_PTR key = 0;
            OVERLAPPED* pov = nullptr;
            const BOOL ok = GetQueuedCompletionStatus(impl_iocp(), &bytes, &key,
                                                      &pov, INFINITE);
            if (is_shutdown_key(key)) {
                if (key != my_shutdown_key) {
                    // 属于其他完成线程：原样投回，确保每个线程都能收到自己的令牌。
                    PostQueuedCompletionStatus(impl_iocp(), 0, key, nullptr);
                    continue;
                }
                // 自己的令牌：排空关闭连接产生的残余完成包，回收每个 OvCtx，
                // 否则 CloseHandle(iocp) 会丢弃完成包造成缓冲区与连接引用泄漏。
                while (outstanding_io.load(std::memory_order_acquire) != 0) {
                    DWORD b = 0;
                    ULONG_PTR k = 0;
                    OVERLAPPED* p = nullptr;
                    GetQueuedCompletionStatus(impl_iocp(), &b, &k, &p, 200);
                    if (p != nullptr) {
                        release_ctx(static_cast<OvCtx*>(p));
                    } else if (is_shutdown_key(k) && k != my_shutdown_key) {
                        PostQueuedCompletionStatus(impl_iocp(), 0, k, nullptr);
                    }
                }
                break;
            }
            auto* ctx = static_cast<OvCtx*>(pov);
            if (ctx == nullptr) continue;

            auto conn = ctx->conn;
            const bool good = ok && bytes > 0 && bytes <= ctx->length &&
                              !conn->closed.load();
            if (!good) {
                release_ctx(ctx);
                close_conn(conn);
                continue;
            }

            if (ctx->is_rx) {
                conn->rx_buf.append(ctx->buffer.get(), bytes);
                conn->last_activity.store(now().time_since_epoch().count(),
                                          std::memory_order_relaxed);
                release_ctx(ctx);
                dispatch_for(conn);
            } else {
                // WSASend/WriteFile 允许短写：未写出的尾部必须放回队首，
                // 否则从 tx_pending 中提前擦除的字节会永久丢失。
                std::string unwritten;
                if (bytes < ctx->length) {
                    unwritten.assign(ctx->buffer.get() + bytes,
                                     static_cast<std::size_t>(ctx->length - bytes));
                }
                release_ctx(ctx);
                bool more = false;
                {
                    std::lock_guard<std::mutex> lock(conn->tx_mutex);
                    conn->tx_active = false;
                    if (!unwritten.empty()) conn->tx_pending.insert(0, unwritten);
                    more = !conn->tx_pending.empty() && !conn->closed.load();
                    if (conn->in_flight > 0) more = true;
                }
                if (more) {
                    if (!conn->tx_pending.empty()) post_tx(conn);
                } else {
                    // 所有已派发帧写完才收尾，避免流水线响应丢失。
                    // 只半关写方向而非立即 close_conn，否则 pending 读上的
                    // abortive close 会让对端收到 WSAECONNRESET。
                    shutdown_write(conn);
                }
            }
        }
    }

    void dispatch_for(const std::shared_ptr<Conn>& conn) {
        auto closed_flag = [conn] { return conn->closed.load(); };
        auto queue_fn = [this, conn](std::string response) {
            queue_response(conn, std::move(response));
        };

        std::string frame;
        bool fatal = false;
        while (!fatal && !conn->closed.load()) {
            if (!extractor->extract(conn->rx_buf, frame, fatal)) break;
            auto task = [this, conn, closed_flag, queue_fn,
                         &on_frame = this->on_frame,
                         payload = std::move(frame)]() mutable {
                if (closed_flag()) return;
                std::string response;
                try {
                    response = on_frame(payload);
                } catch (const std::exception& e) {
                    fw::log_error("server-reactor",
                                  std::string("frame handler 抛出异常: ") + e.what());
                    close_conn(conn);
                    return;
                } catch (...) {
                    fw::log_error("server-reactor", "frame handler 抛出未知异常");
                    close_conn(conn);
                    return;
                }
                if (!closed_flag()) queue_fn(std::move(response));
            };
            {
                std::lock_guard<std::mutex> lock(conn->tx_mutex);
                ++conn->in_flight;
            }
            pool->submit(std::move(task));
            frame.clear();
        }
        if (fatal) {
            close_conn(conn);
            return;
        }
        post_rx(conn);  // 继续读；连接已关时 post 内部直接返回
    }

    HANDLE impl_iocp() const { return iocp; }

    // ---------- acceptor（socket） ----------
    // 监听 socket 非阻塞 + select 200ms 切片：停机不依赖 closesocket
    // 唤醒阻塞 accept（Windows 上 closesocket 不能保证唤醒 accept）。
    void socket_acceptor_loop() {
        unsigned long nonblock = 1;
        ioctlsocket(listen_fd, static_cast<int>(FIONBIO), &nonblock);
        while (running.load()) {
            fd_set read_set;
            FD_ZERO(&read_set);
            FD_SET(listen_fd, &read_set);
            timeval tv{0, 200000};  // 200ms 切片
            const int ready = select(0, &read_set, nullptr, nullptr, &tv);
            if (!running.load()) break;
            if (ready <= 0) continue;

            // 尽量一次收完 backlog 里的连接
            for (;;) {
                const socket_t client = accept(listen_fd, nullptr, nullptr);
                if (client == kInvalidSocket) break;  // WSAEWOULDBLOCK：收完
                int nodelay = 1;
                setsockopt(client, IPPROTO_TCP, TCP_NODELAY,
                           reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));

                if (CreateIoCompletionPort(reinterpret_cast<HANDLE>(client), iocp,
                                           0, 0) == nullptr) {
                    close_socket(client);
                    continue;
                }
                auto conn = std::make_shared<Conn>();
                conn->handle = reinterpret_cast<HANDLE>(client);
                conn->is_pipe = false;
                conn->last_activity.store(now().time_since_epoch().count(),
                                          std::memory_order_relaxed);
                {
                    std::lock_guard<std::mutex> lock(conns_mutex);
                    conns[conn->handle] = conn;
                }
                post_rx(conn);
            }
        }
    }

    // ---------- acceptor（命名管道） ----------
    void pipe_acceptor_loop() {
        // pending_pipe 由 attach 时创建的首实例开始；每连接一个实例，
        // 连接建立后立即补建下一个等待实例（客户端永远有实例可连）。
        // 注意：实例句柄为 overlapped（IOCP 要求），ConnectNamedPipe
        // 必须携带 OVERLAPPED；acceptor 线程阻塞等待完成事件属预期。
        HANDLE connect_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        while (running.load()) {
            HANDLE client = pending_pipe.exchange(INVALID_HANDLE_VALUE);
            if (client == INVALID_HANDLE_VALUE || connect_event == nullptr) break;

            OVERLAPPED cov{};
            cov.hEvent = connect_event;
            ResetEvent(connect_event);
            // ConnectNamedPipe 带 OVERLAPPED + 200ms 等待切片：停机不依赖
            // 句柄关闭唤醒（acceptor 线程自行检查 running 退出）。
            BOOL connected = ConnectNamedPipe(client, &cov);
            if (!connected && GetLastError() == ERROR_IO_PENDING) {
                while (running.load()) {
                    const DWORD wait = WaitForSingleObject(connect_event, 200);
                    if (wait == WAIT_OBJECT_0) {
                        connected = TRUE;
                        break;
                    }
                    if (wait != WAIT_TIMEOUT) break;  // 失败：外层错误处理
                }
            }
            if (!connected && GetLastError() != ERROR_PIPE_CONNECTED) {
                CancelIoEx(client, nullptr);
                CloseHandle(client);
                if (!running.load()) break;
                continue;
            }
            if (!running.load()) {
                CancelIoEx(client, nullptr);
                CloseHandle(client);
                break;
            }

            if (CreateIoCompletionPort(client, iocp, 0, 0) == nullptr) {
                CloseHandle(client);
                continue;
            }
            auto conn = std::make_shared<Conn>();
            conn->handle = client;
            conn->is_pipe = true;
            conn->last_activity.store(now().time_since_epoch().count(),
                                      std::memory_order_relaxed);
            {
                std::lock_guard<std::mutex> lock(conns_mutex);
                conns[client] = conn;
            }
            post_rx(conn);

            // 补建下一个监听实例
            pending_pipe.store(CreateNamedPipeW(
                pipe_path.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                PIPE_UNLIMITED_INSTANCES, 65536, 65536, 0, nullptr));
        }
        if (connect_event != nullptr) CloseHandle(connect_event);
    }

    // ---------- 空闲扫描（SO_RCVTIMEO 对 overlapped 无效，改为主动巡检） ----------
    void timer_loop() {
        while (running.load()) {
            // 1s 巡检间隔拆为 50ms 切片：本平台停机不依赖外部唤醒机制，
            // 切片保证 stop() 的 join 至多等待一个切片，而非整整 1s。
            for (int i = 0; i < 20 && running.load(); ++i) {
                fw::detail::sleep_ms(50);
            }
            if (!running.load()) break;
            std::vector<std::shared_ptr<Conn>> idle;
            {
                std::lock_guard<std::mutex> lock(conns_mutex);
                for (auto& [h, conn] : conns) {
                    const SteadyTime last{SteadyTime::duration(
                        conn->last_activity.load(std::memory_order_relaxed))};
                    if (idle_expired(last)) idle.push_back(conn);
                }
            }
            for (auto& conn : idle) close_conn(conn);
        }
    }
};

ServerReactor::ServerReactor(std::shared_ptr<IFrameExtractor> extractor,
                             FrameHandler on_frame, std::unique_ptr<WorkerPool> pool,
                             std::size_t reactor_threads)
    : impl_(std::make_unique<Impl>()) {
    impl_->extractor = std::move(extractor);
    impl_->on_frame = std::move(on_frame);
    impl_->pool = std::move(pool);
    impl_->nthreads = reactor_threads != 0 ? reactor_threads : 2;
}

ServerReactor::~ServerReactor() { stop(); }

bool ServerReactor::attach_socket_listener(socket_t listen_fd, std::string* error) {
    (void)error;
    impl_->listen_fd = listen_fd;
    return true;
}

bool ServerReactor::attach_pipe_listener(HANDLE first_instance,
                                         const std::wstring& pipe_path,
                                         std::string* error) {
    (void)error;
    impl_->pending_pipe.store(first_instance);
    impl_->pipe_path = pipe_path;
    return true;
}

void ServerReactor::start() {
    auto& impl = *impl_;
    if (impl.running.exchange(true)) return;

    impl.iocp = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 0);

    // socket 监听：acceptor 线程接入连接
    if (impl.listen_fd != kInvalidSocket) {
        auto* p = &impl;
        impl.acceptor = fw::detail::NativeThread([p] { p->socket_acceptor_loop(); });
    }
    // 命名管道监听
    if (impl.pending_pipe.load() != INVALID_HANDLE_VALUE) {
        auto* p = &impl;
        impl.acceptor = fw::detail::NativeThread([p] { p->pipe_acceptor_loop(); });
    }
    // IOCP 完成线程
    for (std::size_t i = 0; i < impl.nthreads; ++i) {
        auto* p = &impl;
        impl.workers.emplace_back([p, i] { p->worker_loop(i); });
    }
    // 空闲巡检线程
    impl.timer = fw::detail::NativeThread([&impl] { impl.timer_loop(); });
}

void ServerReactor::stop() {
    auto& impl = *impl_;
    if (!impl.running.exchange(false)) return;

    // 1. 停接入：关监听（唤醒阻塞中的 accept / ConnectNamedPipe）
    if (impl.listen_fd != kInvalidSocket) {
        close_socket(impl.listen_fd);
        impl.listen_fd = kInvalidSocket;
    }
    HANDLE pending = impl.pending_pipe.exchange(INVALID_HANDLE_VALUE);
    if (pending != INVALID_HANDLE_VALUE) {
        CancelIoEx(pending, nullptr);
        CloseHandle(pending);
    }
    if (impl.acceptor.joinable()) impl.acceptor.join();
    if (impl.timer.joinable()) impl.timer.join();

    // 2. 关闭全部连接：必须走 close_conn —— 它在 tx_mutex 保护下摘除句柄，
    //    与 post_rx/post_tx 的 I/O 提交窗口互斥；直接在这里 CancelIoEx/
    //    CloseHandle 会让工作线程在已关闭甚至已复用的句柄上提交 I/O。
    std::vector<std::shared_ptr<Conn>> remaining;
    {
        std::lock_guard<std::mutex> lock(impl.conns_mutex);
        for (auto& [h, conn] : impl.conns) {
            (void)h;
            remaining.push_back(conn);
        }
    }
    for (auto& conn : remaining) impl.close_conn(conn);
    {
        std::lock_guard<std::mutex> lock(impl.conns_mutex);
        impl.conns.clear();
    }

    // 3. 每个完成线程收到自己的令牌后进入排空模式，直到 outstanding_io
    //    归零才退出；避免残余完成包随 IOCP 关闭而丢失、OvCtx 泄漏。
    for (std::size_t i = 0; i < impl.nthreads; ++i) {
        PostQueuedCompletionStatus(impl.iocp, 0, kShutdownKey + i + 1, nullptr);
    }
    for (auto& t : impl.workers) {
        if (t.joinable()) t.join();
    }
    impl.workers.clear();
    if (impl.iocp != nullptr) {
        CloseHandle(impl.iocp);
        impl.iocp = nullptr;
    }

    // 4. 排空 handler（其 queue_response 已因连接关闭而安全跳过）
    impl.pool->shutdown();
}

#else
// ============================================================================
// POSIX 后端：epoll 水平触发反应器（Darwin 上由 epoll_shim.hpp 映射到 kqueue）
// ============================================================================

namespace {

struct Conn {
    std::atomic<int> fd{-1};
    std::string rx_buf;              // 仅 reactor 线程读写
    std::mutex tx_mutex;             // 同时保护 fd 的 I/O 提交窗口
    std::string tx_pending;
    std::size_t in_flight = 0;       // 已派发未回写的帧数；tx_mutex 保护
    bool want_write = false;         // 仅 reactor 线程在 tx_mutex 内改写
    std::atomic<bool> closed{false};
    SteadyTime last_activity;        // 仅 reactor 线程读写
};

void set_nonblock(int fd) {
    const int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

} // namespace

struct ServerReactor::Impl {
    std::shared_ptr<IFrameExtractor> extractor;
    FrameHandler on_frame;
    std::unique_ptr<WorkerPool> pool;
    std::size_t nthreads = 1;  // epoll 反应器单线程即可驱动全部连接

    int epfd = -1;
    int listen_fd = -1;
    int wake_fds[2] = {-1, -1};  // 自管道：stop() 唤醒 epoll_wait
    fw::detail::NativeThread reactor_thread;
    std::atomic<bool> running{false};

    std::mutex conns_mutex;
    std::map<int, std::shared_ptr<Conn>> conns;

    // ---------- 连接生命周期 ----------
    void close_conn(const std::shared_ptr<Conn>& conn) {
        int fd = -1;
        {
            std::lock_guard<std::mutex> lock(conn->tx_mutex);
            bool expected = false;
            if (!conn->closed.compare_exchange_strong(expected, true,
                                                      std::memory_order_acq_rel)) {
                return;
            }
            fd = conn->fd.exchange(-1, std::memory_order_acq_rel);
        }
        if (fd >= 0) {
            // 必须先摘映射再 close：close 后内核可能立刻把同一个 fd 号
            // 分配给新 accept 的连接，此时才 erase 会误删新连接的映射，
            // 它的 epoll 事件会被当成无主连接跳过 → 请求已送达却永不响应。
            {
                std::lock_guard<std::mutex> lock(conns_mutex);
                conns.erase(fd);
            }
            epoll_ctl(epfd, EPOLL_CTL_DEL, fd, nullptr);
            ::close(fd);
        }
    }

    // ---------- 写出 ----------
    // 尝试把 tx_pending 全部写出；写不完时挂 EPOLLOUT 交给反应器接管。
    // 全部写完即关闭（一请求一响应线路语义）。
    void try_flush(const std::shared_ptr<Conn>& conn) {
        bool failed = false;
        bool finished = false;
        {
            std::lock_guard<std::mutex> lock(conn->tx_mutex);
            if (conn->closed.load(std::memory_order_acquire)) return;
            const int fd = conn->fd.load(std::memory_order_acquire);
            if (fd < 0) return;
            while (!conn->tx_pending.empty()) {
                const auto n = ::write(fd, conn->tx_pending.data(),
                                       conn->tx_pending.size());
                if (n > 0) {
                    conn->tx_pending.erase(0, static_cast<std::size_t>(n));
                    continue;
                }
                if (n < 0 && errno == EINTR) continue;
                if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                    arm_write(conn, true);
                    return;
                }
                failed = true;
                break;
            }
            if (!failed) {
                arm_write(conn, false);
                finished = conn->tx_pending.empty() && conn->in_flight == 0;
            }
        }
        if (failed || finished) close_conn(conn);
    }

    void arm_write(const std::shared_ptr<Conn>& conn, bool enable) {
        if (enable == conn->want_write) return;
        epoll_event ev{};
        ev.events = EPOLLIN | (enable ? static_cast<std::uint32_t>(EPOLLOUT) : 0u);
        ev.data.fd = conn->fd;
        if (epoll_ctl(epfd, EPOLL_CTL_MOD, conn->fd, &ev) == 0) {
            conn->want_write = enable;
        }
    }

    void queue_response(const std::shared_ptr<Conn>& conn, std::string response) {
        {
            std::lock_guard<std::mutex> lock(conn->tx_mutex);
            if (conn->closed.load(std::memory_order_acquire)) return;
            conn->tx_pending += std::move(response);
            if (conn->in_flight > 0) --conn->in_flight;
        }
        try_flush(conn);  // 立即尝试；阻塞则由反应器 EPOLLOUT 接管
    }

    // ---------- 读入与派发 ----------
    void handle_readable(const std::shared_ptr<Conn>& conn) {
        char buffer[kReadChunk];
        // 持续数据流下必须同时看停机标志，否则 stop() 写完唤醒令牌后
        // reactor 线程会一直卡在这里，join 永远无法收敛。
        while (running.load(std::memory_order_acquire) &&
               !conn->closed.load(std::memory_order_acquire)) {
            ssize_t n;
            {
                // 与 close_conn 互斥：read 调用期间 fd 不会被关闭或复用。
                std::lock_guard<std::mutex> lock(conn->tx_mutex);
                if (conn->closed.load(std::memory_order_acquire)) return;
                const int fd = conn->fd.load(std::memory_order_acquire);
                if (fd < 0) return;
                n = ::read(fd, buffer, sizeof(buffer));
            }
            if (n > 0) {
                conn->rx_buf.append(buffer, static_cast<std::size_t>(n));
                continue;
            }
            if (n == 0) {  // 对端关闭
                close_conn(conn);
                return;
            }
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            close_conn(conn);
            return;
        }
        if (conn->closed.load(std::memory_order_acquire)) return;
        conn->last_activity = now();

        std::string frame;
        bool fatal = false;
        while (!fatal && !conn->closed) {
            if (!extractor->extract(conn->rx_buf, frame, fatal)) break;
            auto task = [this, conn, payload = std::move(frame)]() mutable {
                if (conn->closed) return;
                std::string response;
                try {
                    response = on_frame(payload);
                } catch (const std::exception& e) {
                    fw::log_error("server-reactor",
                                  std::string("frame handler 抛出异常: ") + e.what());
                    close_conn(conn);
                    return;
                } catch (...) {
                    fw::log_error("server-reactor", "frame handler 抛出未知异常");
                    close_conn(conn);
                    return;
                }
                if (!conn->closed.load(std::memory_order_acquire)) {
                    queue_response(conn, std::move(response));
                }
            };
            {
                std::lock_guard<std::mutex> lock(conn->tx_mutex);
                ++conn->in_flight;
            }
            pool->submit(std::move(task));
            frame.clear();
        }
        if (fatal) close_conn(conn);
    }

    // ---------- 反应器主循环 ----------
    void reactor_loop() {
        epoll_event events[128];
        while (running.load()) {
            const int n = epoll_wait(epfd, events, 128, 1000);  // 1s tick 兼做空闲巡检
            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            for (int i = 0; i < n; ++i) {
                const int fd = events[i].data.fd;
                if (fd == wake_fds[0]) {
                    // 唤醒令牌：排空后由外层 running 判断退出
                    char drain[64];
                    while (::read(wake_fds[0], drain, sizeof(drain)) > 0) {}
                    continue;
                }
                if (fd == listen_fd) {
                    accept_new();
                    continue;
                }

                std::shared_ptr<Conn> conn;
                {
                    std::lock_guard<std::mutex> lock(conns_mutex);
                    const auto it = conns.find(fd);
                    if (it != conns.end()) conn = it->second;
                }
                if (!conn || conn->closed) continue;

                const auto ev = events[i].events;
                if (ev & (EPOLLIN | EPOLLHUP | EPOLLERR)) {
                    handle_readable(conn);
                    if (conn->closed) continue;
                }
                if (ev & EPOLLOUT) {
                    try_flush(conn);
                }
            }

            // 空闲巡检
            std::vector<std::shared_ptr<Conn>> idle;
            {
                std::lock_guard<std::mutex> lock(conns_mutex);
                for (auto& [fd, conn] : conns) {
                    if (idle_expired(conn->last_activity)) idle.push_back(conn);
                }
            }
            for (auto& conn : idle) close_conn(conn);
        }
    }

    void accept_new() {
        for (;;) {
            const int client = accept(listen_fd, nullptr, nullptr);
            if (client < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) return;
                if (errno == EINTR) continue;
                return;
            }
            set_nonblock(client);
            // TCP 才有 Nagle；Unix socket 设置失败属预期，忽略返回值。
            int nodelay = 1;
            setsockopt(client, IPPROTO_TCP, TCP_NODELAY,
                       reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));

            auto conn = std::make_shared<Conn>();
            conn->fd = client;
            conn->last_activity = now();
            {
                std::lock_guard<std::mutex> lock(conns_mutex);
                conns[client] = conn;
            }
            epoll_event ev{};
            ev.events = EPOLLIN;
            ev.data.fd = client;
            epoll_ctl(epfd, EPOLL_CTL_ADD, client, &ev);
        }
    }
};

ServerReactor::ServerReactor(std::shared_ptr<IFrameExtractor> extractor,
                             FrameHandler on_frame, std::unique_ptr<WorkerPool> pool,
                             std::size_t reactor_threads)
    : impl_(std::make_unique<Impl>()) {
    impl_->extractor = std::move(extractor);
    impl_->on_frame = std::move(on_frame);
    impl_->pool = std::move(pool);
    impl_->nthreads = reactor_threads != 0 ? reactor_threads : 1;
}

ServerReactor::~ServerReactor() { stop(); }

bool ServerReactor::attach_socket_listener(socket_t listen_fd, std::string* error) {
    auto& impl = *impl_;
    // 监听 fd 必须非阻塞：accept_new() 循环 accept 到 EAGAIN 为止，
    // 阻塞 fd 会让第一个连接之后永久卡在 accept()，整个 reactor 停摆。
    set_nonblock(listen_fd);
    impl.epfd = epoll_create1(0);
    if (impl.epfd < 0) {
        if (error) *error = "epoll 创建失败";
        return false;
    }
    if (pipe(impl.wake_fds) != 0) {
        if (error) *error = "唤醒管道创建失败";
        return false;
    }
    set_nonblock(impl.wake_fds[0]);
    set_nonblock(impl.wake_fds[1]);

    epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.fd = listen_fd;
    if (epoll_ctl(impl.epfd, EPOLL_CTL_ADD, listen_fd, &ev) != 0) {
        if (error) *error = "监听 socket 注册失败";
        return false;
    }
    ev.data.fd = impl.wake_fds[0];
    epoll_ctl(impl.epfd, EPOLL_CTL_ADD, impl.wake_fds[0], &ev);

    impl.listen_fd = listen_fd;
    return true;
}

void ServerReactor::start() {
    auto& impl = *impl_;
    if (impl.running.exchange(true)) return;
    // 在启动线程（而非 I/O 热路径）设置 SIGPIPE 忽略，避免与 close()/join 竞争。
    ensure_sigpipe_ignored();
    auto* p = &impl;
    impl.reactor_thread = fw::detail::NativeThread([p] { p->reactor_loop(); });
}

void ServerReactor::stop() {
    auto& impl = *impl_;
    if (!impl.running.exchange(false)) return;

    // 唤醒反应器（自管道），等待其退出
    if (impl.wake_fds[1] >= 0) {
        const char token = 'x';
        ssize_t ignored = ::write(impl.wake_fds[1], &token, 1);
        (void)ignored;
    }
    if (impl.reactor_thread.joinable()) impl.reactor_thread.join();

    // 关闭全部连接与监听：经 close_conn 统一走 tx_mutex，避免与仍在
    // 收尾的 handler 写操作竞态。
    std::vector<std::shared_ptr<Conn>> remaining;
    {
        std::lock_guard<std::mutex> lock(impl.conns_mutex);
        for (auto& [fd, conn] : impl.conns) {
            (void)fd;
            remaining.push_back(conn);
        }
    }
    for (auto& conn : remaining) impl.close_conn(conn);
    if (impl.listen_fd >= 0) {
        ::close(impl.listen_fd);
        impl.listen_fd = -1;
    }
    for (int fd : impl.wake_fds) {
        if (fd >= 0) ::close(fd);
        fd = -1;
    }
    if (impl.epfd >= 0) {
        ::close(impl.epfd);
        impl.epfd = -1;
    }

    // 排空 handler（其 queue_response 已因连接关闭而安全跳过）
    impl.pool->shutdown();
}

#endif // _WIN32

} // namespace fw::detail
