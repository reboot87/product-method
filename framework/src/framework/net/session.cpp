#include "framework/net/session.hpp"

#include <atomic>
#include <chrono>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include "framework/core/log.hpp"
#include "framework/net/codec.hpp"
#include "framework/net/transport.hpp"
#include "socket_util.hpp"

namespace fw {

std::string SessionMessage::to_json() const {
    Json root = Json::Object{};
    root["t"] = Json(type);
    root["seq"] = Json(seq);
    root["d"] = data;
    return root.dump();
}

Result<SessionMessage> SessionMessage::from_json(std::string_view text) {
    auto parsed = Json::parse(text);
    if (!parsed.ok()) return parsed.error();
    const Json& root = parsed.value();
    if (!root.is_object() || !root.has("t") || !root.at("t").is_string()) {
        return make_error(ErrorCode::ProtocolError, "会话消息缺少字符串字段 t");
    }
    SessionMessage message;
    message.type = root.at("t").as_string();
    message.seq = root.has("seq") && root.at("seq").is_number()
                      ? root.at("seq").as_uint()
                      : 0;
    message.data = root.has("d") ? root.at("d") : Json(nullptr);
    return message;
}

namespace {

constexpr auto kIoPollMs = 20;

std::string endpoint_error(std::string_view endpoint) {
    return "会话端点无效: " + std::string(endpoint) + "（期望 tcp://host:port）";
}

class TcpSession final : public ISession {
public:
    explicit TcpSession(SessionConfig config) : config_(std::move(config)) {}

    ~TcpSession() override { close(); }

    Result<void> connect(std::string_view endpoint, PushHandler on_push,
                         CloseHandler on_close) override {
        if (connected_.load(std::memory_order_acquire)) {
            return make_error(ErrorCode::AlreadyExists, "会话已连接");
        }
        // 连接线程设置 SIGPIPE 忽略（非 I/O 热路径），向断开的服务端发送时
        // send_all 才能靠 EPIPE 走正常断线清理，而不是被信号杀死。
        detail::ensure_sigpipe_ignored();
        auto parsed = parse_endpoint(endpoint);
        if (!parsed.ok() || parsed.value().scheme != "tcp") {
            return make_error(ErrorCode::InvalidArgument, endpoint_error(endpoint));
        }
        host_ = parsed.value().host;
        port_ = parsed.value().port;

        on_push_ = std::move(on_push);
        on_close_ = std::move(on_close);
        stop_.store(false, std::memory_order_release);

        // 同步建立连接：失败则不启动线程，调用方拿到明确错误。
        std::string error;
        socket_t fd = detail::connect_socket(host_, port_, &error);
        if (fd == kInvalidSocket) {
            return make_error(ErrorCode::NetworkError, error);
        }
        fd_.store(fd, std::memory_order_release);

        {
            std::lock_guard<std::mutex> lock(out_mutex_);
            out_.clear();
        }
        rx_buffer_.clear();
        connected_.store(true, std::memory_order_release);
        io_thread_ = std::thread([this] { io_loop(); });
        return {};
    }

    Result<void> send(SessionMessage message) override {
        if (!connected_.load(std::memory_order_acquire)) {
            return make_error(ErrorCode::NetworkError, "会话未连接");
        }
        const LengthPrefixedJsonCodec codec;
        std::string wire = codec.frame(message.to_json());
        if (wire.size() > config_.max_frame_bytes) {
            return make_error(ErrorCode::InvalidArgument, "会话帧超过上限");
        }
        {
            std::lock_guard<std::mutex> lock(out_mutex_);
            if (!connected_.load(std::memory_order_acquire)) {
                return make_error(ErrorCode::NetworkError, "会话未连接");
            }
            out_.push_back(std::move(wire));
        }
        return {};
    }

    void close() override {
        if (closing_.exchange(true, std::memory_order_acq_rel)) return;
        connected_.store(false, std::memory_order_release);
        const socket_t fd = fd_.exchange(kInvalidSocket, std::memory_order_acq_rel);
        if (fd != kInvalidSocket) {
            detail::shutdown_socket(fd);  // 唤醒阻塞中的 recv/send
            detail::close_socket(fd);
        }
        if (io_thread_.joinable()) io_thread_.join();
        notify_close("本地关闭");
    }

    bool connected() const noexcept override {
        return connected_.load(std::memory_order_acquire);
    }

private:
    void notify_close(const std::string& reason) {
        if (!close_notified_.exchange(true, std::memory_order_acq_rel) && on_close_) {
            on_close_(reason);
        }
    }

    void io_loop() {
        const auto heartbeat_interval = config_.heartbeat_interval;
        const auto heartbeat_timeout = config_.heartbeat_timeout;
        auto last_rx = std::chrono::steady_clock::now();
        auto last_tx = last_rx;

        while (!stop_.load(std::memory_order_acquire)) {
            const socket_t fd = fd_.load(std::memory_order_acquire);
            if (fd == kInvalidSocket) break;

            std::deque<std::string> pending;
            {
                std::lock_guard<std::mutex> lock(out_mutex_);
                pending.swap(out_);
            }

            bool fatal = false;
            for (const auto& wire : pending) {
                if (!detail::send_all(fd, wire)) {
                    fatal = true;
                    break;
                }
                last_tx = std::chrono::steady_clock::now();
            }
            if (fatal) {
                fail("发送失败: " + std::to_string(detail::last_net_error()));
                break;
            }

            if (heartbeat_interval.count() > 0 &&
                std::chrono::steady_clock::now() - last_tx >= heartbeat_interval) {
                if (!detail::send_all(fd, LengthPrefixedJsonCodec::frame(
                                              SessionMessage{"__ping", 0, Json(nullptr)}.to_json()))) {
                    fail("心跳发送失败");
                    break;
                }
                last_tx = std::chrono::steady_clock::now();
            }

            // 只给接收设短超时以有界轮询；发送必须保持阻塞——
            // send_all 用阻塞 send，若也设 20ms 会把大帧/慢对端误判为失败。
#ifdef _WIN32
            const DWORD recv_timeout = static_cast<DWORD>(kIoPollMs);
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO,
                       reinterpret_cast<const char*>(&recv_timeout), sizeof(recv_timeout));
            const DWORD send_blocking = 0;
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO,
                       reinterpret_cast<const char*>(&send_blocking), sizeof(send_blocking));
#else
            const timeval recv_tv{0, static_cast<suseconds_t>(kIoPollMs * 1000)};
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &recv_tv, sizeof(recv_tv));
            const timeval block_tv{0, 0};
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &block_tv, sizeof(block_tv));
#endif
            char buffer[4096];
            const int received = ::recv(fd, buffer, sizeof(buffer), 0);
#ifdef _WIN32
            const int net_error = WSAGetLastError();
            const bool would_block = received == SOCKET_ERROR &&
                                     (net_error == WSAEWOULDBLOCK || net_error == WSAETIMEDOUT);
#else
            const int net_error = errno;
            const bool would_block = received < 0 &&
                                     (net_error == EAGAIN || net_error == EWOULDBLOCK ||
                                      net_error == EINTR);
#endif
            if (received > 0) {
                rx_buffer_.append(buffer, static_cast<std::size_t>(received));
                last_rx = std::chrono::steady_clock::now();
                if (!drain_frames()) {
                    fail("会话帧解析失败");
                    break;
                }
            } else if (!would_block) {
                fail("连接断开: " + std::to_string(net_error));
                break;
            }

            if (heartbeat_timeout.count() > 0 &&
                std::chrono::steady_clock::now() - last_rx >= heartbeat_timeout) {
                fail("心跳超时，判定失联");
                break;
            }
        }
    }

    bool drain_frames() {
        const LengthPrefixedJsonCodec codec;
        LengthPrefixedJsonCodec::FrameResult frame;
        while (!(frame = codec.take_frame(rx_buffer_)).complete == false) {
            if (!frame.error.empty()) return false;
            auto message = SessionMessage::from_json(frame.payload);
            if (!message.ok()) return false;
            if (message.value().type == "__ping") {
                // 收到对端心跳：直接回 pong（计入出站队列，由下一次循环写出）。
                {
                    std::lock_guard<std::mutex> lock(out_mutex_);
                    out_.push_back(codec.frame(
                        SessionMessage{"__pong", 0, Json(nullptr)}.to_json()));
                }
                continue;
            }
            if (message.value().type == "__pong") continue;
            if (on_push_) on_push_(std::move(message.value()));
        }
        return true;
    }

    void fail(const std::string& reason) {
        connected_.store(false, std::memory_order_release);
        const socket_t fd = fd_.exchange(kInvalidSocket, std::memory_order_acq_rel);
        if (fd != kInvalidSocket) detail::close_socket(fd);
        notify_close(reason);
    }

    SessionConfig config_;
    std::string host_;
    std::uint16_t port_{0};
    std::atomic<socket_t> fd_{kInvalidSocket};
    std::atomic<bool> connected_{false};
    std::atomic<bool> stop_{false};
    std::atomic<bool> closing_{false};
    std::atomic<bool> close_notified_{false};

    std::mutex out_mutex_;
    std::deque<std::string> out_;
    std::string rx_buffer_;

    PushHandler on_push_;
    CloseHandler on_close_;
    std::thread io_thread_;
};

} // namespace

std::unique_ptr<ISession> make_tcp_session(SessionConfig config) {
    return std::make_unique<TcpSession>(std::move(config));
}

} // namespace fw
