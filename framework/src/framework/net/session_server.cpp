#include "framework/net/session_server.hpp"

#include <atomic>
#include <chrono>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#include "framework/net/codec.hpp"
#include "socket_util.hpp"

namespace fw {

namespace {

// 接收轮询间隔：用于检测对端关闭与心跳超时。
constexpr auto kIoPollMs = 20;

std::string endpoint_error(std::string_view endpoint) {
    return "服务端会话端点无效: " + std::string(endpoint) + "（期望 tcp://host:port）";
}

// 解析服务端监听端点。
//
// 不复用 transport.hpp 的 parse_endpoint：那个函数面向「客户端要连的地址」，
// 拒绝端口 0（要求 1..65535）；而服务端监听用 0 表示「由系统分配空闲端口」，
// 监听后再回读真实端口。两者语义不同，强行复用会让「系统分配端口」无法表达。
bool parse_listen_endpoint(std::string_view uri, std::string* host, std::uint16_t* port) {
    constexpr std::string_view kPrefix = "tcp://";
    if (uri.substr(0, kPrefix.size()) != kPrefix) return false;
    const std::string_view address = uri.substr(kPrefix.size());
    const auto colon = address.rfind(':');
    if (colon == std::string_view::npos || colon == 0) return false;

    *host = std::string(address.substr(0, colon));

    const std::string port_text(address.substr(colon + 1));
    if (port_text.empty()) return false;
    std::size_t consumed = 0;
    int parsed = 0;
    try {
        parsed = std::stoi(port_text, &consumed);
    } catch (...) {
        return false;
    }
    if (consumed != port_text.size() || parsed < 0 || parsed > 65535) return false;
    *port = static_cast<std::uint16_t>(parsed);
    return true;
}

// 把 socket 设为非阻塞：accept 由调用方主循环驱动。
inline void make_nonblocking(socket_t fd) {
#ifdef _WIN32
    unsigned long nonblock = 1;
    ioctlsocket(fd, static_cast<int>(FIONBIO), &nonblock);
#else
    const int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
#endif
}

// 为服务端 socket 设置「有界接收、阻塞发送」的超时语义。
//
// 只给接收设短超时以有界轮询；发送必须保持阻塞——
// 阻塞 send 配 20ms 超时会把大帧/慢对端误判为失败。
inline void configure_socket_timeouts(socket_t fd) {
#ifdef _WIN32
    const DWORD recv_timeout = static_cast<DWORD>(kIoPollMs);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&recv_timeout),
               sizeof(recv_timeout));
    const DWORD send_blocking = 0;
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&send_blocking),
               sizeof(send_blocking));
#else
    const timeval recv_tv{0, static_cast<long>(kIoPollMs * 1000)};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &recv_tv, sizeof(recv_tv));
    const timeval block_tv{0, 0};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &block_tv, sizeof(block_tv));
#endif
}

// 单条连接的服务端会话。
class TcpServerSession final : public IServerSession {
public:
    TcpServerSession(std::uint64_t id, socket_t fd, std::string peer,
                     const ServerSessionConfig& config,
                     IServerSession::MessageHandler on_message,
                     IServerSession::DisconnectHandler on_disconnect)
        : id_(id),
          peer_(std::move(peer)),
          config_(config),
          on_message_(std::move(on_message)),
          on_disconnect_(std::move(on_disconnect)),
          socket_(fd) {
        configure_socket_timeouts(fd);
    }

    ~TcpServerSession() override { close(); }

    Result<void> send(SessionMessage message) override {
        if (!connected_.load(std::memory_order_acquire)) {
            return make_error(ErrorCode::NetworkError, "会话已关闭");
        }
        const LengthPrefixedJsonCodec codec;
        std::string wire = codec.frame(message.to_json());
        if (wire.size() > config_.max_frame_bytes) {
            return make_error(ErrorCode::InvalidArgument, "会话帧超过上限");
        }
        {
            std::lock_guard<std::mutex> lock(out_mutex_);
            if (!connected_.load(std::memory_order_acquire)) {
                return make_error(ErrorCode::NetworkError, "会话已关闭");
            }
            out_.push_back(std::move(wire));
        }
        return {};
    }

    void close() override {
        if (closing_.exchange(true, std::memory_order_acq_rel)) return;
        connected_.store(false, std::memory_order_release);
        // interrupt 只唤醒 I/O，不释放句柄：句柄由 I/O 线程关闭，
        // 避免 fd 复用竞态（见 GuardedSocket 注释）。
        socket_.interrupt();
        // 自 join 保护：断开回调可能发生在 I/O 线程自身，
        // 此时若析构并 join 自己会死锁（MinGW 报 Resource deadlock avoided）。
        // 线程即将自行退出，无需 join。
        if (io_thread_.joinable() && std::this_thread::get_id() != io_thread_.get_id()) {
            io_thread_.join();
        }
        notify_disconnect("服务端关闭");
    }

    bool connected() const noexcept override {
        return connected_.load(std::memory_order_acquire);
    }

    std::uint64_t id() const noexcept override { return id_; }
    std::string peer_address() const override { return peer_; }

    // 由监听器在 accept 后启动 I/O 线程。
    void start() {
        connected_.store(true, std::memory_order_release);
        io_thread_ = std::thread([this] { io_loop(); });
    }

    // I/O 线程是否已退出。回收方据此判断能否安全析构。
    bool finished() const noexcept {
        return io_finished_.load(std::memory_order_acquire);
    }

private:
    void notify_disconnect(std::string reason) {
        if (disconnect_notified_.exchange(true, std::memory_order_acq_rel)) return;
        if (on_disconnect_) on_disconnect_(*this, std::move(reason));
    }

    void fail(const std::string& reason) {
        connected_.store(false, std::memory_order_release);
        notify_disconnect(reason);
    }

    void io_loop() {
        const LengthPrefixedJsonCodec codec;
        auto last_rx = std::chrono::steady_clock::now();
        auto last_tx = last_rx;

        // 无论从哪条路径退出，都要标记 I/O 已结束：
        // 回收方据此判断能否安全析构（析构会 join 本线程）。
        struct FinishGuard {
            std::atomic<bool>& flag;
            ~FinishGuard() { flag.store(true, std::memory_order_release); }
        } finish_guard{io_finished_};

        while (!closing_.load(std::memory_order_acquire)) {
            const socket_t fd = socket_.fd();
            if (fd == kInvalidSocket) break;

            // 1) 写出待发队列。
            std::deque<std::string> pending;
            {
                std::lock_guard<std::mutex> lock(out_mutex_);
                pending.swap(out_);
            }
            for (const auto& wire : pending) {
                if (!detail::send_all(fd, wire)) {
                    fail("发送失败: " + std::to_string(detail::last_net_error()));
                    return;
                }
                last_tx = std::chrono::steady_clock::now();
            }

            // 2) 心跳：服务端主动发 ping，客户端回 pong。
            if (config_.heartbeat_interval.count() > 0 &&
                std::chrono::steady_clock::now() - last_tx >= config_.heartbeat_interval) {
                const std::string wire =
                    codec.frame(SessionMessage{"__ping", 0, Json(nullptr)}.to_json());
                if (!detail::send_all(fd, wire)) {
                    fail("心跳发送失败");
                    return;
                }
                last_tx = std::chrono::steady_clock::now();
            }

            // 3) 接收。
            //
            // 用 select 等可读 + 阻塞 recv，而不是框架的 recv_exact_until：
            //   * recv_exact_until 走 overlapped，在超时会**丢弃已收到的部分数据**，
            //     且依赖 overlapped 事件在同步完成时被置信号——MinGW 的 ws2_32
            //     在这点上与 MSVC 不同，会导致读帧错位、消息永远收不到；
            //   * select + 阻塞 recv 在各平台语义一致：select 报告可读后
            //     recv 立即返回，不会阻塞；
            //   * interrupt 时 shutdown socket 会让 select 立刻返回错误，
            //     线程因此能被可靠唤醒退出。
            if (!read_available(codec, fd, last_rx)) {
                if (closing_.load(std::memory_order_acquire)) {
                    return;
                }
                fail("连接断开或读取失败");
                return;
            }

            // 4) 心跳超时判定。
            if (config_.heartbeat_timeout.count() > 0 &&
                std::chrono::steady_clock::now() - last_rx >= config_.heartbeat_timeout) {
                fail("心跳超时，判定失联");
                return;
            }
        }

        connected_.store(false, std::memory_order_release);
        socket_.close();
    }

    // 等可读并取走数据。返回 false 表示连接已断开或出错。
    // last_rx 在收到数据时更新（用于心跳超时判定）。
    bool read_available(const LengthPrefixedJsonCodec& codec, socket_t fd,
                        std::chrono::steady_clock::time_point& last_rx) {
        // 有界等待：既让线程能定期检查心跳与关闭，也保证及时取走数据。
        fd_set read_set;
        FD_ZERO(&read_set);
        FD_SET(fd, &read_set);
        timeval timeout{0, static_cast<long>(kIoPollMs * 1000)};
        const int ready = ::select(static_cast<int>(fd) + 1, &read_set, nullptr, nullptr,
                                   &timeout);
        if (ready < 0) {
#ifdef _WIN32
            const int net_error = WSAGetLastError();
#else
            const int net_error = errno;
#endif
            // EINTR 之类可恢复错误：继续等待。
            if (net_error == EINTR) return true;
            return false;
        }
        if (ready == 0) {
            // 超时：没有数据，继续循环。
            return true;
        }

        char buffer[4096];
        const int received = ::recv(fd, buffer, sizeof(buffer), 0);
        if (received > 0) {
            rx_buffer_.append(buffer, static_cast<std::size_t>(received));
            last_rx = std::chrono::steady_clock::now();
            return drain_frames(codec);
        }
        if (received == 0) {
            // 对端有序关闭。
            return false;
        }
#ifdef _WIN32
        const int net_error = WSAGetLastError();
        const bool would_block = net_error == WSAEWOULDBLOCK || net_error == WSAETIMEDOUT;
#else
        const int net_error = errno;
        const bool would_block = net_error == EAGAIN || net_error == EWOULDBLOCK;
#endif
        if (would_block) return true;
        (void)net_error;
        return false;
    }

    // 从接收缓冲区取帧并分发。
    bool drain_frames(const LengthPrefixedJsonCodec& codec) {
        LengthPrefixedJsonCodec::FrameResult frame;
        while (true) {
            frame = codec.take_frame(rx_buffer_);
            if (!frame.complete) break;
            if (!frame.error.empty()) return false;
            auto message = SessionMessage::from_json(frame.payload);
            if (!message.ok()) return false;
            if (message.value().type == "__ping") {
                {
                    std::lock_guard<std::mutex> lock(out_mutex_);
                    out_.push_back(codec.frame(
                        SessionMessage{"__pong", 0, Json(nullptr)}.to_json()));
                }
                continue;
            }
            if (message.value().type == "__pong") continue;
            if (on_message_) on_message_(*this, message.value());
        }
        return true;
    }


    std::uint64_t id_{0};
    std::string peer_;
    ServerSessionConfig config_;
    IServerSession::MessageHandler on_message_;
    IServerSession::DisconnectHandler on_disconnect_;

    detail::GuardedSocket socket_;
    std::thread io_thread_;

    std::mutex out_mutex_;
    std::deque<std::string> out_;
    std::string rx_buffer_;

    std::atomic<bool> connected_{false};
    std::atomic<bool> closing_{false};
    std::atomic<bool> disconnect_notified_{false};
    std::atomic<bool> io_finished_{false};
};

// TCP 服务端监听器。
class TcpServerSessionListener final : public IServerSessionListener {
public:
    explicit TcpServerSessionListener(const ServerSessionConfig& config) : config_(config) {}

    ~TcpServerSessionListener() override { stop(); }

    Result<void> listen(std::string_view endpoint, SessionFactory factory,
                        AcceptHandler on_accept, MessageHandler on_message,
                        DisconnectHandler on_disconnect, ErrorHandler on_error) override {
        if (listening_.load(std::memory_order_acquire)) {
            return make_error(ErrorCode::AlreadyExists, "监听器已在运行");
        }
        // 在启动线程设置 SIGPIPE 忽略（非 I/O 热路径）：向已断开会话 push 时
        // send_all 依赖 SIG_IGN 才能返回 EPIPE 而不是杀进程。
        detail::ensure_sigpipe_ignored();
        if (!parse_listen_endpoint(endpoint, &host_, &port_)) {
            return make_error(ErrorCode::InvalidArgument, endpoint_error(endpoint));
        }

        factory_ = std::move(factory);
        on_accept_ = std::move(on_accept);
        on_message_ = std::move(on_message);
        on_disconnect_ = std::move(on_disconnect);
        on_error_ = std::move(on_error);

        std::string error;
        listen_fd_ = open_listener(host_, port_, config_.listen_backlog, &error);
        if (listen_fd_ == kInvalidSocket) {
            return make_error(ErrorCode::NetworkError, error);
        }
        // 端口 0 由系统分配：回读真实端口供调用方连接。
        port_ = resolve_bound_port(listen_fd_, port_);

        // 监听 socket 设为非阻塞：accept 由调用方主循环驱动。
        make_nonblocking(listen_fd_);

        stopping_.store(false, std::memory_order_release);
        listening_.store(true, std::memory_order_release);
        return {};
    }

    std::size_t poll_accept() override {
        // 回收已退出的会话（此时不在它们的 I/O 线程里，安全）。
        collect_retired();

        if (stopping_.load(std::memory_order_acquire)) return 0;
        if (listen_fd_ == kInvalidSocket) return 0;

        std::size_t accepted = 0;
        // 非阻塞 accept：一次排空当前积压的连接。
        // 单次上限防止连接风暴下长时间占用调用方线程。
        constexpr std::size_t kMaxAcceptPerPoll = 64;
        while (accepted < kMaxAcceptPerPoll) {
            sockaddr_in peer_addr{};
            socklen_t peer_len = sizeof(peer_addr);
            const socket_t fd =
                ::accept(listen_fd_, reinterpret_cast<sockaddr*>(&peer_addr), &peer_len);
            if (fd == kInvalidSocket) {
                break;
            }
            {
                std::lock_guard<std::mutex> lock(sessions_mutex_);
                if (sessions_.size() >= config_.max_connections) {
                    detail::close_socket(fd);
                    if (on_error_) on_error_("连接数已达上限，拒绝新连接");
                    break;
                }
            }

            char ip[INET_ADDRSTRLEN] = {0};
            inet_ntop(AF_INET, &peer_addr.sin_addr, ip, sizeof(ip));
            const std::string peer =
                std::string(ip) + ":" + std::to_string(ntohs(peer_addr.sin_port));

            const std::uint64_t session_id = next_id_.fetch_add(1, std::memory_order_relaxed);
            auto session = std::make_shared<TcpServerSession>(
                session_id, fd, peer, config_,
                [this](IServerSession& s, const SessionMessage& m) {
                    if (on_message_) on_message_(s, m);
                },
                [this](IServerSession& s, std::string reason) {
                    remove_session(s.id());
                    if (on_disconnect_) on_disconnect_(s, std::move(reason));
                });

            {
                std::lock_guard<std::mutex> lock(sessions_mutex_);
                sessions_.push_back(session);
            }
            session->start();
            ++accepted;

            // 共享所有权交付：监听器保活（stop() 可统一关闭），
            // 业务侧同时持有引用以便随时主动推送。
            if (on_accept_) {
                on_accept_(std::static_pointer_cast<IServerSession>(session));
            } else {
            }
        }
        return accepted;
    }

    void stop() override {
        if (stopping_.exchange(true, std::memory_order_acq_rel)) return;
        listening_.store(false, std::memory_order_release);

        if (listen_fd_ != kInvalidSocket) {
            detail::close_socket(listen_fd_);
            listen_fd_ = kInvalidSocket;
        }

        // 关闭全部连接：会话对象在 I/O 线程结束时通过回调回收。
        std::vector<std::shared_ptr<TcpServerSession>> sessions;
        {
            std::lock_guard<std::mutex> lock(sessions_mutex_);
            sessions.swap(sessions_);
        }
        for (const auto& session : sessions) {
            session->close();
        }
        // 已断开的会话：确保其 I/O 线程退出后一并回收。
        std::vector<std::shared_ptr<TcpServerSession>> retired;
        {
            std::lock_guard<std::mutex> lock(sessions_mutex_);
            retired.swap(retired_);
        }
        for (const auto& session : retired) {
            session->close();
        }
    }

    std::string endpoint() const override {
        return "tcp://" + host_ + ":" + std::to_string(port_);
    }

    std::size_t connection_count() const noexcept override {
        std::lock_guard<std::mutex> lock(sessions_mutex_);
        return sessions_.size();
    }

private:
    // 绑定后回读实际端口。
    // 端口 0 表示由系统分配空闲端口：调用方随后可用 endpoint() 取得真实端口，
    // 避免「先探测再绑定」这种有竞态的做法（探测与绑定之间端口可能被占）。
    static std::uint16_t resolve_bound_port(socket_t fd, std::uint16_t fallback) {
        sockaddr_in bound{};
        socklen_t len = sizeof(bound);
        if (getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &len) != 0) {
            return fallback;
        }
        return ntohs(bound.sin_port);
    }

    static socket_t open_listener(const std::string& host, std::uint16_t port,
                                  std::size_t backlog, std::string* error) {
        const socket_t fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd == kInvalidSocket) {
            if (error) *error = "监听 socket 创建失败";
            return kInvalidSocket;
        }
        int reuse = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse),
                   sizeof(reuse));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        if (inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
            // 绑定通配地址，兼容 0.0.0.0 语义。
            addr.sin_addr.s_addr = INADDR_ANY;
        }
        if (::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
            if (error) *error = "绑定端口失败: " + host + ":" + std::to_string(port);
            detail::close_socket(fd);
            return kInvalidSocket;
        }
        if (::listen(fd, static_cast<int>(backlog)) != 0) {
            if (error) *error = "listen 失败: " + host + ":" + std::to_string(port);
            detail::close_socket(fd);
            return kInvalidSocket;
        }
        return fd;
    }

    void remove_session(std::uint64_t id) {
        std::lock_guard<std::mutex> lock(sessions_mutex_);
        for (auto it = sessions_.begin(); it != sessions_.end(); ++it) {
            if ((*it)->id() == id) {
                // 移入待回收队列而不是直接销毁。
                //
                // 断开回调发生在会话的 I/O 线程里：此时若直接释放最后一个
                // shared_ptr，会在该线程上析构 session 并 join 自己，
                // 导致死锁（MinGW 报 Resource deadlock avoided）。
                // 回收推迟到 poll_accept —— 那时 I/O 线程已经退出。
                retired_.push_back(*it);
                sessions_.erase(it);
                return;
            }
        }
    }

    // 回收已断开且 I/O 线程已退出的会话。
    void collect_retired() {
        std::vector<std::shared_ptr<TcpServerSession>> ready;
        {
            std::lock_guard<std::mutex> lock(sessions_mutex_);
            for (auto it = retired_.begin(); it != retired_.end();) {
                if ((*it)->finished()) {
                    ready.push_back(*it);
                    it = retired_.erase(it);
                } else {
                    ++it;
                }
            }
        }
        // 在锁外析构：析构会 join I/O 线程，耗时不应阻塞其他连接。
        ready.clear();
    }

    ServerSessionConfig config_;
    std::string host_;
    std::uint16_t port_{0};

    SessionFactory factory_;
    AcceptHandler on_accept_;
    MessageHandler on_message_;
    DisconnectHandler on_disconnect_;
    ErrorHandler on_error_;

    socket_t listen_fd_{kInvalidSocket};

    mutable std::mutex sessions_mutex_;
    std::vector<std::shared_ptr<TcpServerSession>> sessions_;
    // 已断开、等待 I/O 线程退出后回收的会话。
    std::vector<std::shared_ptr<TcpServerSession>> retired_;

    std::atomic<std::uint64_t> next_id_{1};
    std::atomic<bool> listening_{false};
    std::atomic<bool> stopping_{false};
};

} // namespace

std::unique_ptr<IServerSessionListener> make_tcp_server_session_listener(
    const ServerSessionConfig& config) {
    return std::make_unique<TcpServerSessionListener>(config);
}

} // namespace fw
