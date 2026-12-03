#include "asio_server_reactor.hpp"

#include <asio.hpp>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#ifdef _WIN32
#include <asio/windows/stream_handle.hpp>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "framework/core/log.hpp"
#include "framework/core/native_thread.hpp"
#include "framework/core/worker_pool.hpp"

namespace fw::detail {

// 监听器接口与嵌套监听器类同属具名命名空间，避免内部链接基类导致的转换问题。
struct AsioListener {
    virtual ~AsioListener() = default;
    virtual void start() = 0;
    virtual void close() = 0;
};

namespace {

constexpr std::size_t kMaxFrameSize = 16u * 1024u * 1024u;
constexpr std::size_t kReadChunk = 64u * 1024u;
constexpr std::size_t kWriteChunk = 64u * 1024u;
constexpr long kServerIdleTimeoutMs = 60'000;

using ReadHandler = std::function<void(const asio::error_code&, std::size_t)>;
using WriteHandler = std::function<void(const asio::error_code&, std::size_t)>;

SteadyTime now() { return std::chrono::steady_clock::now(); }

bool idle_expired(SteadyTime last) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(now() - last).count() >
           kServerIdleTimeoutMs;
}

// Asio 流抽象：TCP / Unix socket / Windows 命名管道共用同一套连接逻辑。
struct IStream {
    virtual ~IStream() = default;
    virtual void async_read_some(asio::mutable_buffer buffer, ReadHandler handler) = 0;
    virtual void async_write_some(asio::const_buffer buffer, WriteHandler handler) = 0;
    virtual void shutdown_write() = 0;
    virtual void close() = 0;
};

struct TcpStream final : IStream {
    explicit TcpStream(asio::io_context& io) : socket(io) {}

    void async_read_some(asio::mutable_buffer buffer, ReadHandler handler) override {
        socket.async_read_some(buffer, std::move(handler));
    }
    void async_write_some(asio::const_buffer buffer, WriteHandler handler) override {
        socket.async_write_some(buffer, std::move(handler));
    }
    void shutdown_write() override {
        asio::error_code ignored;
        socket.shutdown(asio::ip::tcp::socket::shutdown_send, ignored);
    }
    void close() override {
        asio::error_code ignored;
        socket.close(ignored);
    }

    asio::ip::tcp::socket socket;
};

#ifndef _WIN32
struct LocalStream final : IStream {
    explicit LocalStream(asio::io_context& io) : socket(io) {}

    void async_read_some(asio::mutable_buffer buffer, ReadHandler handler) override {
        socket.async_read_some(buffer, std::move(handler));
    }
    void async_write_some(asio::const_buffer buffer, WriteHandler handler) override {
        socket.async_write_some(buffer, std::move(handler));
    }
    void shutdown_write() override {
        asio::error_code ignored;
        socket.shutdown(asio::local::stream_protocol::socket::shutdown_send, ignored);
    }
    void close() override {
        asio::error_code ignored;
        socket.close(ignored);
    }

    asio::local::stream_protocol::socket socket;
};
#endif

#ifdef _WIN32
struct PipeStream final : IStream {
    PipeStream(asio::io_context& io, HANDLE handle) : stream(io, handle) {}

    void async_read_some(asio::mutable_buffer buffer, ReadHandler handler) override {
        stream.async_read_some(buffer, std::move(handler));
    }
    void async_write_some(asio::const_buffer buffer, WriteHandler handler) override {
        stream.async_write_some(buffer, std::move(handler));
    }
    void shutdown_write() override {
        // 命名管道无 TCP 半关闭语义；保持连接，等对端关闭。
    }
    void close() override {
        asio::error_code ignored;
        stream.close(ignored);
    }

    asio::windows::stream_handle stream;
};
#endif

struct Conn {
    // 本连接所有 I/O 回调的串行化执行域：io_context 运行在多线程上，
    // 同一连接的读/写/关闭回调若不加 strand 会跨线程交叉，连接状态
    // （rx_buf / tx_pending / writing）存在数据竞争（实测 64 并发连接
    // 突发下客户端收到 RST，单 io 线程复现消失）。
    asio::strand<asio::io_context::executor_type> strand;
    std::unique_ptr<IStream> stream;
    std::string rx_buf;
    std::string tx_pending;
    bool writing{false};
    std::size_t in_flight{0};  // 已派发但未回写的帧数；仅 strand 内访问
    std::atomic<bool> closed{false};
    // 读回调在 strand 内更新，空闲巡检在 io 线程上读取，必须原子化。
    std::atomic<SteadyTime::rep> last_activity{now().time_since_epoch().count()};

    explicit Conn(asio::io_context& io) : strand(asio::make_strand(io)) {}
};

} // namespace


struct AsioServerReactor::Impl : public std::enable_shared_from_this<Impl> {
    struct TcpListener;
#ifndef _WIN32
    struct LocalListener;
#endif
#ifdef _WIN32
    struct PipeListener;
#endif

    Impl(std::shared_ptr<IFrameExtractor> extractor,
         FrameHandler on_frame,
         std::unique_ptr<WorkerPool> pool,
         std::size_t reactor_threads)
        : extractor_(std::move(extractor)),
          on_frame_(std::move(on_frame)),
          pool_(std::move(pool)),
          nthreads_(reactor_threads != 0 ? reactor_threads : 2) {}

    ~Impl() { stop(); }

    std::shared_ptr<IFrameExtractor> extractor_;
    FrameHandler on_frame_;
    std::unique_ptr<WorkerPool> pool_;
    std::size_t nthreads_;

    asio::io_context io_;
    std::optional<asio::executor_work_guard<asio::io_context::executor_type>> work_;
    std::vector<fw::detail::NativeThread> workers_;
    std::atomic<bool> running_{false};
    std::shared_ptr<AsioListener> listener_;
    std::shared_ptr<asio::steady_timer> idle_timer_;

    std::mutex conns_mutex_;
    std::map<const void*, std::shared_ptr<Conn>> conns_;


    void accept_stream(std::unique_ptr<IStream> stream) {
        if (auto* tcp = dynamic_cast<TcpStream*>(stream.get())) {
            asio::error_code ignored;
            tcp->socket.set_option(asio::ip::tcp::no_delay(true), ignored);
        }
        auto conn = std::make_shared<Conn>(io_);
        conn->stream = std::move(stream);
        {
            std::lock_guard<std::mutex> lock(conns_mutex_);
            conns_[conn.get()] = conn;
        }
        start_read(conn);
    }

    void close_conn(const std::shared_ptr<Conn>& conn) {
        if (conn->closed.exchange(true)) return;
        conn->stream->close();
        std::lock_guard<std::mutex> lock(conns_mutex_);
        conns_.erase(conn.get());
    }

    void start_read(const std::shared_ptr<Conn>& conn) {
        if (conn->closed.load()) return;
        auto buffer = std::make_shared<std::array<char, kReadChunk>>();
        auto weak = weak_from_this();
        conn->stream->async_read_some(
            asio::buffer(*buffer),
            asio::bind_executor(conn->strand,
                [weak, conn, buffer](const asio::error_code& ec, std::size_t bytes) {
                auto self = weak.lock();
                if (!self) return;
                if (ec || bytes == 0) {
                    self->close_conn(conn);
                    return;
                }
                conn->last_activity.store(now().time_since_epoch().count(),
                                          std::memory_order_relaxed);
                conn->rx_buf.append(buffer->data(), bytes);
                self->dispatch(conn);
            }));
    }

    void dispatch(const std::shared_ptr<Conn>& conn) {
        std::string frame;
        bool fatal = false;
        while (!fatal && !conn->closed.load()) {
            if (!extractor_->extract(conn->rx_buf, frame, fatal)) break;
            auto weak = weak_from_this();
            auto payload = std::move(frame);
            auto task = [weak, conn, payload = std::move(payload)]() mutable {
                auto self = weak.lock();
                if (!self || conn->closed.load()) return;
                std::string response;
                try {
                    response = self->on_frame_(payload);
                } catch (const std::exception& e) {
                    log_error("asio-server", std::string("frame handler 抛出异常: ") + e.what());
                    asio::post(conn->strand, [weak, conn] {
                        if (auto owner = weak.lock()) owner->close_conn(conn);
                    });
                    return;
                } catch (...) {
                    log_error("asio-server", "frame handler 抛出未知异常");
                    asio::post(conn->strand, [weak, conn] {
                        if (auto owner = weak.lock()) owner->close_conn(conn);
                    });
                    return;
                }
                self->queue_response(conn, std::move(response));
            };
            ++conn->in_flight;
            pool_->submit(std::move(task));
            frame.clear();
        }
        if (fatal) {
            close_conn(conn);
            return;
        }
        start_read(conn);
    }

    void queue_response(const std::shared_ptr<Conn>& conn, std::string response) {
        auto weak = weak_from_this();
        // 投递到本连接的 strand：与读回调串行，杜绝跨线程改写连接状态。
        asio::post(conn->strand, [weak, conn, response = std::move(response)]() mutable {
            auto self = weak.lock();
            if (!self || conn->closed.load()) return;
            conn->tx_pending += std::move(response);
            if (conn->in_flight > 0) --conn->in_flight;
            self->flush(conn);
        });
    }

    void flush(const std::shared_ptr<Conn>& conn) {
        if (conn->writing || conn->closed.load() || conn->tx_pending.empty()) return;
        conn->writing = true;
        const auto chunk = std::min(kWriteChunk, conn->tx_pending.size());
        auto buffer = std::make_shared<std::string>(conn->tx_pending.data(), chunk);
        conn->tx_pending.erase(0, chunk);
        auto weak = weak_from_this();
        conn->stream->async_write_some(
            asio::buffer(*buffer),
            asio::bind_executor(conn->strand,
                [weak, conn, buffer, chunk](const asio::error_code& ec, std::size_t bytes) {
                auto self = weak.lock();
                if (!self) return;
                conn->writing = false;
                if (ec || bytes == 0 || bytes > chunk || conn->closed.load()) {
                    self->close_conn(conn);
                    return;
                }
                // async_write_some 允许短写：未写出的字节必须放回队首，
                // 否则后续字节被永久丢弃，客户端收到截断的响应帧。
                if (bytes < chunk) {
                    conn->tx_pending.insert(0, buffer->data() + bytes, chunk - bytes);
                }
                // 全部写完即可；不主动 shutdown(SHUT_WR) 也不 close_conn()。
                // 帧由 LengthPrefix 自定界，客户端读到完整帧就自行关闭，
                // 本端 start_read 收到 bytes==0（对端 FIN）时由 close_conn
                // 经 strand 单一入口收敛，idle timer / stop() 兜底。
                //
                // 此前写完即 shutdown_write()：FIN 与本端仍挂着的读回调、
                // 客户端 read/close 交叉，strace 实测 shutdown(SHUT_WR) 后
                // fd 复用窗口内出现 sendto EPIPE / 对端 EOF（16 线程稳定复现）。
                // 改为写完立即 close_conn() 也不行：idle timer / stop() 在
                // strand 外关闭 socket，与 strand 内 start_read 的读回调链
                // 竞态；asio 对已关闭 socket 发起 async_read_some 是 UB，
                // ASan 实测 epoll_reactor::start_op 访问 null descriptor_state
                // 而 SEGV。故把连接收敛完全交给「对端 FIN → 读回调 → close」，
                // 不在写完路径引入任何 socket 状态变更。
                if (!conn->tx_pending.empty()) {
                    self->flush(conn);
                }
            }));
    }

    void start_idle_timer() {
        idle_timer_ = std::make_shared<asio::steady_timer>(io_);
        arm_idle_timer();
    }

    void arm_idle_timer() {
        if (!idle_timer_) return;
        idle_timer_->expires_after(std::chrono::seconds(1));
        auto weak = weak_from_this();
        idle_timer_->async_wait([weak](const asio::error_code& ec) {
            auto self = weak.lock();
            if (!self || ec || !self->running_.load()) return;
            std::vector<std::shared_ptr<Conn>> idle;
            {
                std::lock_guard<std::mutex> lock(self->conns_mutex_);
                for (auto& [key, conn] : self->conns_) {
                    (void)key;
                    const SteadyTime last{SteadyTime::duration(
                        conn->last_activity.load(std::memory_order_relaxed))};
                    if (idle_expired(last)) idle.push_back(conn);
                }
            }
            for (auto& conn : idle) self->close_conn(conn);
            self->arm_idle_timer();
        });
    }

    // 定义放在监听器类之后：此处 TcpListener/LocalListener/PipeListener
    // 仍是前向声明，shared_ptr 的基类转换需要完整类型。
    bool attach_socket_listener(socket_t listen_fd, std::string* error);
#ifdef _WIN32
    bool attach_pipe_listener(HANDLE first_instance, const std::wstring& pipe_path,
                              std::string* error);
#endif

    void start() {
        if (running_.exchange(true)) return;
        work_.emplace(asio::make_work_guard(io_));
        start_idle_timer();
        if (listener_) listener_->start();
        for (std::size_t i = 0; i < nthreads_; ++i) {
            workers_.emplace_back([self = shared_from_this()] { self->io_.run(); });
        }
    }

    void stop() {
        if (!running_.exchange(false)) return;
        // 先停接入并排空已投递的接入回调，再停事件循环——
        // 否则管道接入线程投递的句柄会在 io.stop() 后无人回收。
        if (listener_) listener_->close();
        io_.poll();
        if (work_) work_->reset();
        io_.stop();
        for (auto& worker : workers_) {
            if (worker.joinable()) worker.join();
        }
        workers_.clear();
        if (idle_timer_) idle_timer_->cancel();
        {
            std::lock_guard<std::mutex> lock(conns_mutex_);
            for (auto& [key, conn] : conns_) {
                (void)key;
                conn->closed.store(true);
                conn->stream->close();
            }
            conns_.clear();
        }
        pool_->shutdown();
    }
};

#ifndef _WIN32

struct AsioServerReactor::Impl::LocalListener final
    : AsioListener, public std::enable_shared_from_this<AsioServerReactor::Impl::LocalListener> {
    LocalListener(std::weak_ptr<Impl> owner, asio::io_context& io, socket_t fd,
                  asio::error_code& ec)
        : owner_(std::move(owner)), io_(io), acceptor_(io) {
        acceptor_.assign(asio::local::stream_protocol(), fd, ec);
        if (!ec) {
            acceptor_.non_blocking(true, ec);
        }
    }

    void start() override { start_accept(); }

    void close() override {
        asio::error_code ignored;
        acceptor_.close(ignored);
    }

    void start_accept() {
        auto keep = shared_from_this();
        auto stream = std::make_unique<LocalStream>(io_);
        // 先取 socket 引用再移动 unique_ptr：函数实参求值顺序未指定，
        // 同一表达式里 move 会让 stream->socket 变成空指针解引用。
        auto& peer = stream->socket;
        acceptor_.async_accept(peer,
                               [owner = owner_, keep, stream = std::move(stream)](
                                   const asio::error_code& ec) mutable {
                                   auto self = owner.lock();
                                   if (!self || !self->running_.load()) return;
                                   if (ec) {
                                       // 单次 accept 失败只丢弃这一连接，监听必须重启。
                                       asio::post(self->io_, [keep] { keep->start_accept(); });
                                       return;
                                   }
                                   self->accept_stream(std::move(stream));
                                   asio::post(self->io_, [keep] { keep->start_accept(); });
                               });
    }

    std::weak_ptr<Impl> owner_;
    asio::io_context& io_;
    asio::local::stream_protocol::acceptor acceptor_;
};

#endif

struct AsioServerReactor::Impl::TcpListener final
    : AsioListener, public std::enable_shared_from_this<AsioServerReactor::Impl::TcpListener> {
    TcpListener(std::weak_ptr<Impl> owner, asio::io_context& io, socket_t fd,
                asio::error_code& ec)
        : owner_(std::move(owner)), io_(io), acceptor_(io) {
        acceptor_.assign(asio::ip::tcp::v4(), fd, ec);
        if (!ec) {
            acceptor_.non_blocking(true, ec);
        }
    }

    void start() override { start_accept(); }

    void close() override {
        asio::error_code ignored;
        acceptor_.close(ignored);
    }

    void start_accept() {
        auto keep = shared_from_this();
        auto stream = std::make_unique<TcpStream>(io_);
        auto& peer = stream->socket;
        acceptor_.async_accept(peer,
                               [owner = owner_, keep, stream = std::move(stream)](
                                   const asio::error_code& ec) mutable {
                                   auto self = owner.lock();
                                   if (!self || !self->running_.load()) return;
                                   if (ec) {
                                       // 停机之外的单次 accept 失败（如连接在完成前
                                       // 被对端重置）只丢弃这一连接，监听必须重启，
                                       // 否则后续所有客户端永远无法接入。
                                       asio::post(self->io_, [keep] { keep->start_accept(); });
                                       return;
                                   }
                                   self->accept_stream(std::move(stream));
                                   asio::post(self->io_, [keep] { keep->start_accept(); });
                               });
    }

    std::weak_ptr<Impl> owner_;
    asio::io_context& io_;
    asio::ip::tcp::acceptor acceptor_;
};

#ifdef _WIN32

struct AsioServerReactor::Impl::PipeListener final
    : AsioListener, public std::enable_shared_from_this<AsioServerReactor::Impl::PipeListener> {
    PipeListener(std::weak_ptr<Impl> owner, asio::io_context& io, HANDLE first,
                 std::wstring path)
        : owner_(std::move(owner)), io_(io), pending_(first), path_(std::move(path)) {}

    // ConnectNamedPipe 不在 Asio 的可等待原语内：沿用 native 后端的接入线程，
    // 连接建立后把句柄投递回 io_context，连接 I/O 仍全部事件驱动。
    void start() override {
        accepting_.store(true);
        acceptor_ = fw::detail::NativeThread([self = shared_from_this()] { self->loop(); });
    }

    void close() override {
        accepting_.store(false);
        HANDLE pending = pending_.exchange(INVALID_HANDLE_VALUE);
        if (pending != INVALID_HANDLE_VALUE) {
            CancelIoEx(pending, nullptr);
            CloseHandle(pending);
        }
        if (acceptor_.joinable()) acceptor_.join();
    }

    HANDLE create_instance() const {
        return CreateNamedPipeW(path_.c_str(),
                                PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                                PIPE_UNLIMITED_INSTANCES, 65536, 65536, 0, nullptr);
    }

    void loop() {
        HANDLE connect_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        while (accepting_.load()) {
            HANDLE handle = pending_.exchange(INVALID_HANDLE_VALUE);
            if (handle == INVALID_HANDLE_VALUE || connect_event == nullptr) break;

            OVERLAPPED overlapped{};
            overlapped.hEvent = connect_event;
            ResetEvent(connect_event);
            BOOL connected = ConnectNamedPipe(handle, &overlapped);
            DWORD error = GetLastError();
            if (!connected && error == ERROR_IO_PENDING) {
                while (accepting_.load()) {
                    const DWORD wait = WaitForSingleObject(connect_event, 200);
                    if (wait == WAIT_OBJECT_0) {
                        connected = TRUE;
                        error = ERROR_SUCCESS;
                        break;
                    }
                    if (wait != WAIT_TIMEOUT) break;
                }
            }
            if (!connected && error != ERROR_PIPE_CONNECTED) {
                CancelIoEx(handle, nullptr);
                CloseHandle(handle);
                if (!accepting_.load()) break;
                pending_.store(create_instance());
                continue;
            }
            if (!accepting_.load()) {
                CancelIoEx(handle, nullptr);
                CloseHandle(handle);
                break;
            }

            asio::post(io_, [owner = owner_, handle] {
                auto self = owner.lock();
                if (!self || !self->running_.load()) {
                    CancelIoEx(handle, nullptr);
                    CloseHandle(handle);
                    return;
                }
                self->accept_stream(std::make_unique<PipeStream>(self->io_, handle));
            });
            pending_.store(create_instance());
        }
        if (connect_event != nullptr) CloseHandle(connect_event);
    }

    std::weak_ptr<Impl> owner_;
    asio::io_context& io_;
    std::atomic<HANDLE> pending_{INVALID_HANDLE_VALUE};
    std::wstring path_;
    std::atomic<bool> accepting_{false};
    fw::detail::NativeThread acceptor_;
};

#endif

bool AsioServerReactor::Impl::attach_socket_listener(socket_t listen_fd,
                                                     std::string* error) {
    asio::error_code ec;
#ifndef _WIN32
    // 同一个入口承载 TCP 与 Unix socket（native epoll 不区分协议），
    // Asio 需要按地址族选择对应的 acceptor 类型。
    sockaddr_storage storage{};
    socklen_t length = sizeof(storage);
    const bool is_tcp = getsockname(listen_fd, reinterpret_cast<sockaddr*>(&storage),
                                    &length) == 0 &&
                        (storage.ss_family == AF_INET || storage.ss_family == AF_INET6);
    if (is_tcp) {
        listener_ = std::make_shared<TcpListener>(weak_from_this(), io_, listen_fd, ec);
    } else {
        listener_ = std::make_shared<LocalListener>(weak_from_this(), io_, listen_fd, ec);
    }
#else
    listener_ = std::make_shared<TcpListener>(weak_from_this(), io_, listen_fd, ec);
#endif
    if (ec || !listener_) {
        if (error) {
            *error = "Asio 监听绑定失败: " +
                     (ec ? ec.message() : std::string("未知错误"));
        }
        return false;
    }
    return true;
}

#ifdef _WIN32
bool AsioServerReactor::Impl::attach_pipe_listener(HANDLE first_instance,
                                                   const std::wstring& pipe_path,
                                                   std::string* error) {
    (void)error;
    listener_ = std::make_shared<PipeListener>(weak_from_this(), io_, first_instance,
                                               pipe_path);
    return true;
}
#endif

AsioServerReactor::AsioServerReactor(std::shared_ptr<IFrameExtractor> extractor,
                                     FrameHandler on_frame,
                                     std::unique_ptr<WorkerPool> pool,
                                     std::size_t reactor_threads)
    : impl_(std::make_shared<Impl>(std::move(extractor), std::move(on_frame),
                                   std::move(pool), reactor_threads)) {}

AsioServerReactor::~AsioServerReactor() { stop(); }

bool AsioServerReactor::attach_socket_listener(socket_t listen_fd, std::string* error) {
    return impl_->attach_socket_listener(listen_fd, error);
}

#ifdef _WIN32
bool AsioServerReactor::attach_pipe_listener(HANDLE first_instance,
                                             const std::wstring& pipe_path,
                                             std::string* error) {
    return impl_->attach_pipe_listener(first_instance, pipe_path, error);
}
#endif

void AsioServerReactor::start() { impl_->start(); }

void AsioServerReactor::stop() { impl_->stop(); }

} // namespace fw::detail
