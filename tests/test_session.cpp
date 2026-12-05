#include "test_framework.hpp"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <thread>

#include "framework/net/codec.hpp"
#include "framework/net/session.hpp"
#include "framework/net/socket_util.hpp"

namespace {

using namespace std::chrono_literals;

// 会话协议的服务端对端：接受一个连接，收帧后按类型回推。
// 用框架内部 socket_util，与被测代码共用同一套分帧，不另造协议。
class SessionPeer {
public:
    explicit SessionPeer(std::uint16_t port) : port_(port) {}

    ~SessionPeer() { stop(); }

    bool start(std::string* error) {
        wsa_ = std::make_unique<fw::detail::WsaGuard>();
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (listen_fd_ == kInvalidSocket) {
            if (error) *error = "peer socket failed";
            return false;
        }
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port_);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int reuse = 1;
        setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR,
                   reinterpret_cast<const char*>(&reuse), sizeof(reuse));
        if (::bind(listen_fd_, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0 ||
            ::listen(listen_fd_, 1) != 0) {
            if (error) *error = "peer bind/listen failed";
            fw::detail::close_socket(listen_fd_);
            listen_fd_ = kInvalidSocket;
            return false;
        }
        thread_ = std::thread([this] { loop(); });
        return true;
    }

    void stop() {
        stop_.store(true, std::memory_order_release);
        if (listen_fd_ != kInvalidSocket) {
            fw::detail::close_socket(listen_fd_);
            listen_fd_ = kInvalidSocket;
        }
        if (thread_.joinable()) thread_.join();
    }

    int pushed() const { return pushed_.load(std::memory_order_acquire); }

private:
    void loop() {
        const fw::LengthPrefixedJsonCodec codec;
        while (!stop_.load(std::memory_order_acquire)) {
            fw::detail::set_socket_timeout(listen_fd_, 50);
            const socket_t client = ::accept(listen_fd_, nullptr, nullptr);
#ifdef _WIN32
            if (client == INVALID_SOCKET) continue;
#else
            if (client < 0) continue;
#endif
            std::string buffer;
            while (!stop_.load(std::memory_order_acquire)) {
                fw::detail::set_socket_timeout(client, 50);
                char chunk[1024];
                const int n = ::recv(client, chunk, sizeof(chunk), 0);
                if (n <= 0) break;
                buffer.append(chunk, static_cast<std::size_t>(n));
                auto frame = codec.take_frame(buffer);
                while (frame.complete) {
                    auto msg = fw::SessionMessage::from_json(frame.payload);
                    if (msg.ok() && msg.value().type == "echo") {
                        fw::SessionMessage push{"echo_back", 0, msg.value().data};
                        if (!fw::detail::send_all(client, codec.frame(push.to_json()))) break;
                        pushed_.fetch_add(1, std::memory_order_release);
                    }
                    frame = codec.take_frame(buffer);
                }
            }
            fw::detail::close_socket(client);
        }
    }

    std::uint16_t port_;
    std::atomic<bool> stop_{false};
    std::atomic<int> pushed_{0};
    socket_t listen_fd_{kInvalidSocket};
    std::unique_ptr<fw::detail::WsaGuard> wsa_;
    std::thread thread_;
};

void wait_for(const std::function<bool()>& predicate, int timeout_ms = 3000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) return;
        std::this_thread::sleep_for(5ms);
    }
}

} // namespace

TEST(session_message_json_roundtrip) {
    fw::SessionMessage message{"move", 42, fw::Json::Object{{"x", fw::Json(1)}, {"y", fw::Json(2)}}};
    const auto parsed = fw::SessionMessage::from_json(message.to_json());
    ASSERT_TRUE(parsed.ok());
    ASSERT_EQ(parsed.value().type, std::string("move"));
    ASSERT_EQ(parsed.value().seq, static_cast<std::uint64_t>(42));
    ASSERT_EQ(parsed.value().data.at("x").as_int(), 1);
}

TEST(session_message_rejects_missing_type) {
    auto parsed = fw::SessionMessage::from_json(R"({"seq":1,"d":{}})");
    ASSERT_TRUE(!parsed.ok());
}

TEST(session_connect_push_and_close) {
    SessionPeer peer(19301);
    ASSERT_TRUE(peer.start(nullptr));

    auto session = fw::make_tcp_session();
    std::atomic<int> pushes{0};
    std::atomic<bool> closed{false};
    fw::SessionMessage last{"", 0, fw::Json(nullptr)};

    auto connected = session->connect("tcp://127.0.0.1:19301",
        [&](fw::SessionMessage message) {
            last = std::move(message);
            pushes.fetch_add(1, std::memory_order_release);
        },
        [&](const std::string&) { closed.store(true, std::memory_order_release); });
    ASSERT_TRUE(connected.ok());
    ASSERT_TRUE(session->connected());

    fw::Json payload = fw::Json::Object{{"v", fw::Json(7)}};
    ASSERT_TRUE(session->send({"echo", 0, payload}).ok());

    wait_for([&] { return pushes.load(std::memory_order_acquire) > 0; });
    ASSERT_EQ(pushes.load(std::memory_order_acquire), 1);
    ASSERT_EQ(last.type, std::string("echo_back"));
    ASSERT_EQ(last.data.at("v").as_int(), 7);
    ASSERT_EQ(peer.pushed(), 1);

    session->close();
    ASSERT_TRUE(!session->connected());
    ASSERT_TRUE(closed.load(std::memory_order_acquire));
    session->close();  // 幂等
}

TEST(session_send_before_connect_fails) {
    auto session = fw::make_tcp_session();
    auto sent = session->send({"x", 0, fw::Json(nullptr)});
    ASSERT_TRUE(!sent.ok());
}

TEST(session_connect_bad_endpoint_fails) {
    auto session = fw::make_tcp_session();
    auto connected = session->connect("noscheme", nullptr, nullptr);
    ASSERT_TRUE(!connected.ok());
    ASSERT_TRUE(!session->connected());
}
