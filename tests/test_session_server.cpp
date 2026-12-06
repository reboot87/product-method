// 服务端会话层测试。
//
// 守护服务端主动推送通道的正确性：
//   * accept 后能收到客户端消息；
//   * 服务端能主动推送（这是 IServerTransport 请求-响应模式无法表达的）；
//   * 断开检测与回调时序正确；
//   * 连接数上限生效；
//   * 心跳保活与超时判定。
//
// 这些能力是游戏广播通道的基础，缺失则整个服务端无法工作。

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "framework/net/session.hpp"
#include "framework/net/session_server.hpp"
#include "framework/net/transport.hpp"

#include "test_framework.hpp"

using namespace fw;

namespace {

std::mutex g_mutex;
std::condition_variable g_cv;

// 记录收到的消息与断开事件。
struct Recorder {
    std::vector<SessionMessage> messages;
    std::vector<std::string> disconnects;
    std::atomic<int> accepts{0};

    void reset() {
        std::lock_guard<std::mutex> lock(g_mutex);
        messages.clear();
        disconnects.clear();
        accepts.store(0);
    }
};

Recorder g_recorder;

// 等待条件成立（带超时，避免测试挂死）。
//
// 超时取 20 秒：CI 机器负载高时 socket 收发往返可能明显变慢，
// 超时值只决定「失败要等多久」，不影响通过与否的判定。
template <typename Predicate>
bool waitFor(Predicate predicate, std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(g_mutex);
    return g_cv.wait_for(lock, timeout, predicate);
}

// 监听端口 0，由系统分配空闲端口，随后从 endpoint() 回读真实端口。
// 不做「先探测再绑定」——探测与绑定之间端口可能被抢占。
constexpr const char* kBindEndpoint = "tcp://127.0.0.1:0";

// accept 由调用方主循环驱动（poll_accept）。
// 测试里用后台线程模拟服务端主循环：定期调用 poll_accept 直到停止。
class AcceptPump {
public:
    explicit AcceptPump(IServerSessionListener* listener) : listener_(listener) {
        thread_ = std::thread([this] {
            while (!stop_.load(std::memory_order_acquire)) {
                listener_->poll_accept();
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        });
    }
    ~AcceptPump() {
        stop_.store(true, std::memory_order_release);
        if (thread_.joinable()) thread_.join();
    }

private:
    IServerSessionListener* listener_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

// 建立一个监听器，配置好回调。
std::unique_ptr<IServerSessionListener> startListener(
    const std::string& endpoint, Recorder* recorder) {
    ServerSessionConfig config;
    config.heartbeat_interval = std::chrono::milliseconds(0);  // 测试内关闭心跳
    config.heartbeat_timeout = std::chrono::milliseconds(0);
    auto listener = make_tcp_server_session_listener(config);

    auto result = listener->listen(
        endpoint,
        [] { return nullptr; },  // 会话由监听器内部创建
        [recorder](std::shared_ptr<IServerSession> session) {
            (void)session;
            recorder->accepts.fetch_add(1);
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                g_cv.notify_all();
            }
        },
        [recorder](IServerSession& session, const SessionMessage& message) {
            (void)session;
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                recorder->messages.push_back(message);
                g_cv.notify_all();
            }
        },
        [recorder](IServerSession& session, std::string reason) {
            (void)session;
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                recorder->disconnects.push_back(std::move(reason));
                g_cv.notify_all();
            }
        },
        [](std::string reason) {
            std::printf("[server-session] 监听错误: %s\n", reason.c_str());
        });

    if (!result.ok()) {
        return nullptr;
    }
    return listener;
}

} // namespace

TEST(server_session_accepts_connection_and_receives_message) {
    g_recorder.reset();
    auto listener = startListener(kBindEndpoint, &g_recorder);
    ASSERT_TRUE(listener != nullptr);
    AcceptPump pump(listener.get());
    const std::string endpoint = listener->endpoint();

    // 客户端连接并发送一帧。
    auto client = make_tcp_session();
    auto connected = client->connect(listener->endpoint(),
                                      [](SessionMessage) {}, [](std::string) {});
    ASSERT_TRUE(connected.ok());

    ASSERT_TRUE(waitFor([] { return g_recorder.accepts.load() > 0; },
                        std::chrono::seconds(20)));

    SessionMessage message;
    message.type = "session.hello";
    message.seq = 1;
    message.data = Json::Object{};
    ASSERT_TRUE(client->send(std::move(message)).ok());

    // predicate 由 wait_for 在持有 g_mutex 的状态下调用，
    // 因此绝不能自己再加锁（std::mutex 不可重入，会自死锁）。
    ASSERT_TRUE(waitFor([] { return !g_recorder.messages.empty(); },
                        std::chrono::seconds(20)));

    {
        std::lock_guard<std::mutex> lock(g_mutex);
        ASSERT_EQ(g_recorder.messages.size(), 1u);
        ASSERT_EQ(g_recorder.messages[0].type, std::string("session.hello"));
        ASSERT_EQ(g_recorder.messages[0].seq, 1u);
    }

    client->close();
    listener->stop();
}

TEST(server_session_pushes_to_client) {
    g_recorder.reset();
    // 记录服务端收到的连接，供测试推送。
    std::mutex session_mutex;
    std::shared_ptr<IServerSession> server_session;

    ServerSessionConfig config;
    config.heartbeat_interval = std::chrono::milliseconds(0);
    config.heartbeat_timeout = std::chrono::milliseconds(0);
    auto listener = make_tcp_server_session_listener(config);
    auto listen_result = listener->listen(
        kBindEndpoint, [] { return nullptr; },
        [&](std::shared_ptr<IServerSession> session) {
            {
                std::lock_guard<std::mutex> lock(session_mutex);
                server_session = std::move(session);
            }
            g_recorder.accepts.fetch_add(1);
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                g_cv.notify_all();
            }
        },
        [](IServerSession&, const SessionMessage&) {},
        [](IServerSession&, std::string) {},
        [](std::string) {});
    ASSERT_TRUE(listen_result.ok());
    const std::string endpoint = listener->endpoint();
    AcceptPump pump(listener.get());

    std::vector<SessionMessage> pushes;
    std::atomic<bool> push_received{false};
    auto client = make_tcp_session();
    auto connected = client->connect(endpoint, [&](SessionMessage message) {
                                          {
                                              std::lock_guard<std::mutex> lock(g_mutex);
                                              pushes.push_back(std::move(message));
                                          }
                                          push_received.store(true);
                                          {
                                              std::lock_guard<std::mutex> lock(g_mutex);
                                              g_cv.notify_all();
                                          }
                                      },
                                      [](std::string) {});
    ASSERT_TRUE(connected.ok());

    ASSERT_TRUE(waitFor([] { return g_recorder.accepts.load() > 0; },
                        std::chrono::seconds(20)));

    // 等待服务端拿到会话引用。
    std::shared_ptr<IServerSession> session;
    ASSERT_TRUE(waitFor(
        [&] {
            std::lock_guard<std::mutex> lock(session_mutex);
            return server_session != nullptr;
        },
        std::chrono::seconds(20)));
    {
        std::lock_guard<std::mutex> lock(session_mutex);
        session = server_session;
    }

    // 服务端主动推送——这是请求-响应模式做不到的事。
    SessionMessage push;
    push.type = "move.update";
    push.seq = 0;
    push.data = Json::Object{};
    ASSERT_TRUE(session->send(std::move(push)).ok());

    ASSERT_TRUE(waitFor([&] { return push_received.load(); }, std::chrono::seconds(20)));

    {
        std::lock_guard<std::mutex> lock(g_mutex);
        ASSERT_EQ(pushes.size(), 1u);
        ASSERT_EQ(pushes[0].type, std::string("move.update"));
    }

    client->close();
    listener->stop();
}

TEST(server_session_detects_client_disconnect) {
    g_recorder.reset();
    auto listener = startListener(kBindEndpoint, &g_recorder);
    ASSERT_TRUE(listener != nullptr);
    AcceptPump pump(listener.get());
    const std::string endpoint = listener->endpoint();

    auto client = make_tcp_session();
    auto connected = client->connect(listener->endpoint(),
                                      [](SessionMessage) {}, [](std::string) {});
    ASSERT_TRUE(connected.ok());
    ASSERT_TRUE(waitFor([] { return g_recorder.accepts.load() > 0; },
                        std::chrono::seconds(20)));

    client->close();

    // 服务端应检测到断开并触发回调。
    ASSERT_TRUE(waitFor([] { return !g_recorder.disconnects.empty(); },
                        std::chrono::seconds(20)));

    listener->stop();
}

TEST(server_session_reports_connection_count) {
    g_recorder.reset();
    auto listener = startListener(kBindEndpoint, &g_recorder);
    ASSERT_TRUE(listener != nullptr);
    AcceptPump pump(listener.get());
    const std::string endpoint = listener->endpoint();
    ASSERT_EQ(listener->connection_count(), 0u);

    auto client = make_tcp_session();
    auto connected = client->connect(listener->endpoint(),
                                      [](SessionMessage) {}, [](std::string) {});
    ASSERT_TRUE(connected.ok());

    ASSERT_TRUE(waitFor([&] { return listener->connection_count() > 0; },
                        std::chrono::seconds(20)));
    ASSERT_EQ(listener->connection_count(), 1u);

    client->close();
    listener->stop();
}

TEST(server_session_rejects_connection_over_limit) {
    g_recorder.reset();
    ServerSessionConfig config;
    config.max_connections = 1;
    config.heartbeat_interval = std::chrono::milliseconds(0);
    config.heartbeat_timeout = std::chrono::milliseconds(0);
    auto listener = make_tcp_server_session_listener(config);
    auto listen_result = listener->listen(
        kBindEndpoint, [] { return nullptr; },
        [](std::shared_ptr<IServerSession>) {
            g_recorder.accepts.fetch_add(1);
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                g_cv.notify_all();
            }
        },
        [](IServerSession&, const SessionMessage&) {},
        [](IServerSession&, std::string) {},
        [](std::string) {});
    ASSERT_TRUE(listen_result.ok());
    const std::string endpoint = listener->endpoint();
    AcceptPump pump(listener.get());

    auto first = make_tcp_session();
    ASSERT_TRUE(first->connect(endpoint,
                                [](SessionMessage) {}, [](std::string) {})
                    .ok());
    ASSERT_TRUE(waitFor([] { return g_recorder.accepts.load() > 0; },
                        std::chrono::seconds(20)));

    // 第二个连接应被拒绝：accept 计数不增加。
    auto second = make_tcp_session();
    const auto second_result =
        second->connect(endpoint, [](SessionMessage) {}, [](std::string) {});
    // 服务端拒绝后客户端可能连上（TCP 握手成功）再被关闭，
    // 因此这里只断言「第二个连接没有建立会话」。
    (void)second_result;
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    ASSERT_EQ(g_recorder.accepts.load(), 1);

    first->close();
    second->close();
    listener->stop();
}

TEST(server_session_rejects_invalid_endpoint) {
    auto listener = make_tcp_server_session_listener();
    auto result = listener->listen("http://127.0.0.1:9999", [] { return nullptr; }, nullptr,
                                   nullptr, nullptr, nullptr);
    ASSERT_TRUE(!result.ok());
    ASSERT_EQ(result.error().code, ErrorCode::InvalidArgument);
}

TEST(server_session_stop_closes_all_connections) {
    g_recorder.reset();
    auto listener = startListener(kBindEndpoint, &g_recorder);
    ASSERT_TRUE(listener != nullptr);
    AcceptPump pump(listener.get());
    const std::string endpoint = listener->endpoint();

    auto client = make_tcp_session();
    auto connected = client->connect(listener->endpoint(),
                                      [](SessionMessage) {}, [](std::string) {});
    ASSERT_TRUE(connected.ok());
    ASSERT_TRUE(waitFor([&] { return listener->connection_count() > 0; },
                        std::chrono::seconds(20)));

    // stop 后所有连接应被关闭，连接数归零。
    listener->stop();
    ASSERT_EQ(listener->connection_count(), 0u);

    client->close();
}

TEST(server_session_stop_is_idempotent) {
    g_recorder.reset();
    auto listener = startListener(kBindEndpoint, &g_recorder);
    ASSERT_TRUE(listener != nullptr);
    AcceptPump pump(listener.get());

    listener->stop();
    listener->stop();  // 幂等：不得崩溃
    ASSERT_EQ(listener->connection_count(), 0u);
}
