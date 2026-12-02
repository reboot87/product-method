#include "test_framework.hpp"

#include <chrono>
#include <future>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "framework/net/codec.hpp"
#include "framework/net/envelope.hpp"
#include "framework/net/transport.hpp"
#include "framework/net/transport_memory.hpp"
#include "framework/net/transport_stdio.hpp"
#include "framework/sdk/api_client.hpp"

namespace {

fw::Response echo_handler(const fw::Request& request) {
    fw::Json data;
    data["method"] = request.method;
    data["path"] = request.path;
    data["token"] = std::string(request.header("authorization"));
    return fw::Response::json(200, fw::ApiEnvelope::success(data).to_json().dump());
}

} // namespace

TEST(endpoint_parses_all_schemes) {
    auto http = fw::parse_endpoint("HTTP://127.0.0.1:8080");
    ASSERT_TRUE(http.ok());
    ASSERT_EQ(http.value().scheme, std::string("http"));
    ASSERT_EQ(http.value().host, std::string("127.0.0.1"));
    ASSERT_EQ(http.value().port, std::uint16_t(8080));

    auto tcp = fw::parse_endpoint("tcp://192.168.1.2:19090");
    ASSERT_TRUE(tcp.ok());
    ASSERT_EQ(tcp.value().scheme, std::string("tcp"));
    ASSERT_EQ(tcp.value().port, std::uint16_t(19090));

    auto pipe = fw::parse_endpoint("pipe://product-method_v1");
    ASSERT_TRUE(pipe.ok());
    ASSERT_EQ(pipe.value().name, std::string("product-method_v1"));

    auto memory = fw::parse_endpoint("memory://main");
    ASSERT_TRUE(memory.ok());
    ASSERT_EQ(memory.value().scheme, std::string("memory"));
}

TEST(endpoint_rejects_invalid_input) {
    ASSERT_TRUE(!fw::parse_endpoint("noscheme").ok());
    ASSERT_TRUE(!fw::parse_endpoint("tcp://127.0.0.1").ok());
    ASSERT_TRUE(!fw::parse_endpoint("tcp://127.0.0.1:99999").ok());
    ASSERT_TRUE(!fw::parse_endpoint("ftp://host:21").ok());
    ASSERT_TRUE(!fw::parse_endpoint("pipe://bad/name").ok());
}

TEST(length_prefixed_codec_roundtrip) {
    fw::Request request;
    request.method = "POST";
    request.path = "/api/appss";
    request.set_header("Authorization", "Bearer t");
    request.body = R"({"title":"中文"})";

    const fw::LengthPrefixedJsonCodec codec;
    const auto bytes = codec.encode_request(request);
    auto decoded = codec.decode_request(bytes);
    ASSERT_TRUE(decoded.ok());
    ASSERT_EQ(decoded.value().method, std::string("POST"));
    ASSERT_EQ(decoded.value().path, std::string("/api/appss"));
    ASSERT_EQ(std::string(decoded.value().header("authorization")), std::string("Bearer t"));
    ASSERT_EQ(decoded.value().body, request.body);

    const auto response = fw::Response::json(201, R"({"code":0})");
    const auto response_bytes = codec.encode_response(response);
    auto decoded_response = codec.decode_response(response_bytes);
    ASSERT_TRUE(decoded_response.ok());
    ASSERT_EQ(decoded_response.value().status, 201);
    ASSERT_EQ(decoded_response.value().body, std::string(R"({"code":0})"));
}

TEST(frame_reader_handles_partial_data) {
    const auto frame = fw::LengthPrefixedJsonCodec::frame("hello");
    std::string buffer(frame.begin(), frame.begin() + 2);

    const auto first = fw::LengthPrefixedJsonCodec::take_frame(buffer);
    ASSERT_TRUE(!first.complete);

    buffer.append(frame.begin() + 2, frame.end());
    const auto second = fw::LengthPrefixedJsonCodec::take_frame(buffer);
    ASSERT_TRUE(second.complete);
    ASSERT_EQ(second.payload, std::string("hello"));
    ASSERT_EQ(buffer.size(), std::size_t(0));
}

TEST(memory_transport_roundtrip) {
    fw::clear_memory_transports();
    fw::MemoryServerTransport server("test-memory", echo_handler);
    std::string error;
    ASSERT_TRUE(server.start(&error));

    fw::MemoryClientTransport client("test-memory");
    fw::Request request;
    request.method = "GET";
    request.path = "/health";
    request.set_header("Authorization", "Bearer dev-token");

    auto response = client.send(request);
    ASSERT_TRUE(response.ok());
    auto json = fw::Json::parse(response.value().body);
    ASSERT_TRUE(json.ok());
    ASSERT_EQ(json.value().at("data").at("path").as_string(), std::string("/health"));

    server.stop();
    auto after_stop = client.send(request);
    ASSERT_TRUE(!after_stop.ok());
}

TEST(sdk_works_over_memory_transport) {
    fw::clear_memory_transports();
    fw::MemoryServerTransport server("sdk-memory", echo_handler);
    std::string error;
    ASSERT_TRUE(server.start(&error));

    auto created = fw::ApiClient::from_endpoint("memory://sdk-memory", "dev-token");
    ASSERT_TRUE(created.ok());
    auto data = created.value()->get("/api/ping");
    ASSERT_TRUE(data.ok());
    ASSERT_EQ(data.value().at("method").as_string(), std::string("GET"));
    ASSERT_EQ(data.value().at("token").as_string(), std::string("Bearer dev-token"));

    server.stop();
}

TEST(tcp_transport_roundtrip) {
    auto transport = fw::make_server_transport("tcp://127.0.0.1:19091", echo_handler);
    ASSERT_TRUE(transport.ok());

    std::string error;
    ASSERT_TRUE(transport.value()->start(&error));

    auto created = fw::ApiClient::from_endpoint("tcp://127.0.0.1:19091", "dev-token");
    ASSERT_TRUE(created.ok());
    auto data = created.value()->get("/health");
    ASSERT_TRUE(data.ok());
    ASSERT_EQ(data.value().at("path").as_string(), std::string("/health"));

    transport.value()->stop();
}

TEST(pipe_transport_roundtrip) {
    auto transport = fw::make_server_transport("pipe://fw-unit-test", echo_handler);
    ASSERT_TRUE(transport.ok());

    std::string error;
    ASSERT_TRUE(transport.value()->start(&error));

    auto created = fw::ApiClient::from_endpoint("pipe://fw-unit-test", "dev-token");
    ASSERT_TRUE(created.ok());
    auto data = created.value()->get("/health");
    ASSERT_TRUE(data.ok());
    ASSERT_EQ(data.value().at("path").as_string(), std::string("/health"));

    transport.value()->stop();
}

TEST(one_handler_serves_multiple_transports) {
    fw::clear_memory_transports();
    fw::Server server(echo_handler);
    std::string error;

    ASSERT_TRUE(server.listen("memory://multi-memory", &error));
    ASSERT_TRUE(server.listen("tcp://127.0.0.1:19092", &error));
    ASSERT_TRUE(server.listen("pipe://multi-pipe", &error));
    ASSERT_EQ(server.transport_count(), std::size_t(3));

    for (const auto* uri : {"memory://multi-memory", "tcp://127.0.0.1:19092",
                            "pipe://multi-pipe"}) {
        auto created = fw::ApiClient::from_endpoint(uri, "dev-token");
        ASSERT_TRUE(created.ok());
        auto data = created.value()->get("/health");
        ASSERT_TRUE(data.ok());
        ASSERT_EQ(data.value().at("path").as_string(), std::string("/health"));
    }

    server.stop();
}


// ============ 同步/异步双模式一致性（FRAMEWORK.md 2.5）============

namespace {

fw::ApiClient make_memory_client() {
    auto transport = fw::make_client_transport("memory://async-test");
    // 测试环境保证端点合法
    return fw::ApiClient(std::move(transport.value()), "dev-token");
}

// 一个极简的内存服务端注册：直接复用 Server 机制
struct MemoryServerGuard {
    fw::Server server{[](const fw::Request&) {
        return fw::Response::json(200,
            fw::ApiEnvelope::success(fw::Json(R"({"echo":true})")).to_json().dump());
    }};
};

} // namespace

TEST(api_client_async_future_matches_sync) {
    MemoryServerGuard guard;
    ASSERT_TRUE(guard.server.listen("memory://async-test", nullptr));

    auto client = make_memory_client();

    // 同步与异步必须返回语义一致的信封
    const auto sync_result = client.call("GET", "/api/tasks");
    auto async_future = client.call_async("GET", "/api/tasks");
    const auto async_result = async_future.take();

    ASSERT_TRUE(sync_result.ok());
    ASSERT_TRUE(async_result.ok());
    ASSERT_EQ(async_result.value().code, sync_result.value().code);
}

TEST(api_client_async_concurrent_requests) {
    MemoryServerGuard guard;
    ASSERT_TRUE(guard.server.listen("memory://async-test", nullptr));

    auto client = make_memory_client();
    std::vector<fw::Pending<fw::Result<fw::ApiEnvelope>>> futures;
    for (int i = 0; i < 8; ++i) {
        futures.push_back(client.call_async("GET", "/api/tasks"));
    }
    int ok_count = 0;
    for (auto& f : futures) {
        if (f.take().ok()) ++ok_count;
    }
    ASSERT_EQ(ok_count, 8);
}

TEST(api_client_async_callback_invoked) {
    MemoryServerGuard guard;
    ASSERT_TRUE(guard.server.listen("memory://async-test", nullptr));

    auto client = make_memory_client();
    std::promise<bool> done;
    client.call_with("GET", "/api/tasks", fw::Json(nullptr),
                     [&done](const fw::Result<fw::ApiEnvelope>& result) {
                         done.set_value(result.ok());
                     });
    ASSERT_TRUE(done.get_future().get());
}

TEST(api_client_async_over_real_tcp) {
    // 真实 TCP socket 往返上的异步：证明 2.5 契约对任意传输成立
    fw::Server server([](const fw::Request&) {
        return fw::Response::json(200,
            fw::ApiEnvelope::success(fw::Json(R"({"via":"tcp"})")).to_json().dump());
    });
    ASSERT_TRUE(server.listen("tcp://127.0.0.1:19091", nullptr));

    auto client = fw::ApiClient::from_endpoint("tcp://127.0.0.1:19091", "dev-token");
    ASSERT_TRUE(client.ok());

    std::vector<fw::Pending<fw::Result<fw::ApiEnvelope>>> futures;
    for (int i = 0; i < 4; ++i) {
        futures.push_back(client.value()->call_async("GET", "/api/tasks"));
    }
    int ok_count = 0;
    for (auto& f : futures) {
        const auto result = f.take();
        if (result.ok() && result.value().code == 0) ++ok_count;
    }
    ASSERT_EQ(ok_count, 4);
    server.stop();
}

// ============ 超时与取消（FRAMEWORK.md 4.5） ============

namespace {

// 慢 handler：模拟服务端长时间不响应
fw::Response slow_handler(std::chrono::milliseconds delay, const fw::Request&) {
    std::this_thread::sleep_for(delay);
    return fw::Response::json(200,
        fw::ApiEnvelope::success(fw::Json(R"({"slow":true})")).to_json().dump());
}

} // namespace

TEST(call_timeout_over_tcp) {
    fw::Server server([](const fw::Request& r) {
        return slow_handler(std::chrono::milliseconds(5000), r);
    });
    ASSERT_TRUE(server.listen("tcp://127.0.0.1:19092", nullptr));

    auto client = fw::ApiClient::from_endpoint("tcp://127.0.0.1:19092", "dev-token");
    ASSERT_TRUE(client.ok());

    const auto start = std::chrono::steady_clock::now();
    auto result = client.value()->call("GET", "/api/tasks", fw::Json(nullptr),
                                       fw::CallContext{.timeout = std::chrono::milliseconds(250), .cancel = nullptr});
    const auto elapsed = std::chrono::steady_clock::now() - start;

    ASSERT_TRUE(!result.ok());
    ASSERT_EQ(static_cast<int>(result.error().code), static_cast<int>(fw::ErrorCode::Timeout));
    // 不早于 deadline 生效，也远早于服务端 5s 响应（余量覆盖环境调度抖动）
    ASSERT_TRUE(elapsed >= std::chrono::milliseconds(200));
    ASSERT_TRUE(elapsed < std::chrono::milliseconds(2000));
    server.stop();
}

TEST(call_timeout_over_http) {
    fw::Server server([](const fw::Request& r) {
        return slow_handler(std::chrono::milliseconds(5000), r);
    });
    ASSERT_TRUE(server.listen("http://127.0.0.1:19093", nullptr));

    auto client = fw::ApiClient::from_endpoint("http://127.0.0.1:19093", "dev-token");
    ASSERT_TRUE(client.ok());

    const auto start = std::chrono::steady_clock::now();
    auto result = client.value()->call("GET", "/api/tasks", fw::Json(nullptr),
                                       fw::CallContext{.timeout = std::chrono::milliseconds(250), .cancel = nullptr});
    const auto elapsed = std::chrono::steady_clock::now() - start;

    ASSERT_TRUE(!result.ok());
    ASSERT_EQ(static_cast<int>(result.error().code), static_cast<int>(fw::ErrorCode::Timeout));
    ASSERT_TRUE(elapsed >= std::chrono::milliseconds(200));
    ASSERT_TRUE(elapsed < std::chrono::milliseconds(2000));
    server.stop();
}

TEST(cancel_after_send_is_ignored) {
    // 阶段边界（4.5 第 9 条）：请求已送达服务端后，取消无效——
    // 调用继续等待，最终拿到服务端的正常响应，而不是 Cancelled。
    fw::Server server([](const fw::Request& r) {
        return slow_handler(std::chrono::milliseconds(2500), r);
    });
    ASSERT_TRUE(server.listen("tcp://127.0.0.1:19094", nullptr));

    auto client = fw::ApiClient::from_endpoint("tcp://127.0.0.1:19094", "dev-token");
    ASSERT_TRUE(client.ok());

    auto token = std::make_shared<fw::CancellationToken>();
    auto future = client.value()->call_async("GET", "/api/tasks", fw::Json(nullptr),
                                             fw::CallContext{.cancel = token, });
    // 等请求发出（任务在池线程立即执行，200ms 足够完成连接+发送）
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    const auto start = std::chrono::steady_clock::now();
    token->cancel();
    auto result = future.take();
    const auto elapsed = std::chrono::steady_clock::now() - start;

    // 取消被忽略：调用一直等到服务端响应（~2.5s），结果成功
    ASSERT_TRUE(result.ok());
    ASSERT_TRUE(elapsed > std::chrono::milliseconds(2000));
    server.stop();
}

TEST(cancel_before_delivery_short_circuits) {
    // 阶段边界（4.5 第 9 条）：请求送达前取消必须生效——
    // 事件驱动客户端在 reactor tick（50ms 粒度）内完成 Cancelled，
    // 请求不出门；送达后取消无效（业务停止走 4.6 协议）。
    // 使用不可达地址确保请求停在连接阶段，不会误判为"已送达"。
    auto client = fw::ApiClient::from_endpoint("tcp://127.0.0.1:19998", "dev-token");
    ASSERT_TRUE(client.ok());

    auto token = std::make_shared<fw::CancellationToken>();
    auto pending = client.value()->call_async("GET", "/api/tasks", fw::Json(nullptr),
                                               fw::CallContext{.cancel = token});
    token->cancel();

    auto result = pending.take();
    ASSERT_TRUE(!result.ok());
    ASSERT_EQ(static_cast<int>(result.error().code), static_cast<int>(fw::ErrorCode::Cancelled));
    ASSERT_TRUE(result.error().message.find("请求未发出") != std::string::npos);
}

TEST(cancelled_token_short_circuits_call) {
    fw::clear_memory_transports();
    fw::MemoryServerTransport server("cancel-memory", echo_handler);
    std::string error;
    ASSERT_TRUE(server.start(&error));

    auto client = fw::ApiClient::from_endpoint("memory://cancel-memory", "dev-token");
    ASSERT_TRUE(client.ok());

    // 已取消的令牌：同步与异步调用都立即以 Cancelled 结束
    auto token = std::make_shared<fw::CancellationToken>();
    token->cancel();
    auto sync_result = client.value()->call("GET", "/api/tasks", fw::Json(nullptr),
                                            fw::CallContext{.cancel = token, });
    ASSERT_TRUE(!sync_result.ok());
    ASSERT_EQ(static_cast<int>(sync_result.error().code), static_cast<int>(fw::ErrorCode::Cancelled));

    auto async_result = client.value()->call_async("GET", "/api/tasks", fw::Json(nullptr),
                                                   fw::CallContext{.cancel = token}).take();
    ASSERT_TRUE(!async_result.ok());
    ASSERT_EQ(static_cast<int>(async_result.error().code), static_cast<int>(fw::ErrorCode::Cancelled));

    // 回归：无约束调用（缺省 CallContext）行为不变
    auto normal = client.value()->call("GET", "/api/tasks");
    ASSERT_TRUE(normal.ok());

    server.stop();
}

// ============ 请求 ID 与业务级语义边界（FRAMEWORK.md 4.6） ============

TEST(request_id_generated_and_unique_per_call) {
    fw::clear_memory_transports();
    // handler 把请求 ID 原样放进 data，验证框架自动注入
    fw::MemoryServerTransport server("rid-memory", [](const fw::Request& request) {
        fw::Json data;
        data["rid"] = std::string(request.header("x-request-id"));
        return fw::Response::json(200, fw::ApiEnvelope::success(data).to_json().dump());
    });
    std::string error;
    ASSERT_TRUE(server.start(&error));

    auto client = fw::ApiClient::from_endpoint("memory://rid-memory", "dev-token");
    ASSERT_TRUE(client.ok());

    auto first = client.value()->get("/api/tasks");
    auto second = client.value()->get("/api/tasks");
    ASSERT_TRUE(first.ok() && second.ok());
    const auto rid1 = first.value().at("rid").as_string();
    const auto rid2 = second.value().at("rid").as_string();
    ASSERT_TRUE(!rid1.empty());
    ASSERT_TRUE(!rid2.empty());
    ASSERT_TRUE(rid1 != rid2);  // 每次调用一个新 ID

    server.stop();
}

TEST(request_id_echoed_over_tcp_and_http) {
    fw::Server tcp_server(echo_handler);
    ASSERT_TRUE(tcp_server.listen("tcp://127.0.0.1:19095", nullptr));
    fw::Server http_server(echo_handler);
    ASSERT_TRUE(http_server.listen("http://127.0.0.1:19096", nullptr));

    for (const char* uri : {"tcp://127.0.0.1:19095", "http://127.0.0.1:19096"}) {
        auto transport = fw::make_client_transport(uri);
        ASSERT_TRUE(transport.ok());
        fw::Request request;
        request.method = "GET";
        request.path = "/echo";
        request.set_header(fw::kRequestIdHeader, "trace-rid-42");
        auto response = transport.value()->send(request);
        ASSERT_TRUE(response.ok());
        const auto it = response.value().headers.find("x-request-id");
        ASSERT_TRUE(it != response.value().headers.end());
        ASSERT_EQ(it->second, std::string("trace-rid-42"));
    }

    tcp_server.stop();
    http_server.stop();
}

TEST(cancelled_error_carries_request_id) {
    // 阶段边界：取消只在请求发出前生效，结果确定（服务端未执行）——
    // 错误消息必须明确这一点并附带请求 ID。
    fw::clear_memory_transports();
    fw::MemoryServerTransport server("rid-cancel", echo_handler);
    std::string error;
    ASSERT_TRUE(server.start(&error));

    auto client = fw::ApiClient::from_endpoint("memory://rid-cancel", "dev-token");
    ASSERT_TRUE(client.ok());

    auto token = std::make_shared<fw::CancellationToken>();
    token->cancel();
    auto result = client.value()->call("GET", "/api/tasks", fw::Json(nullptr),
                                       fw::CallContext{.cancel = token});
    ASSERT_TRUE(!result.ok());
    ASSERT_EQ(static_cast<int>(result.error().code), static_cast<int>(fw::ErrorCode::Cancelled));
    ASSERT_TRUE(result.error().message.find("请求 ID") != std::string::npos);
    ASSERT_TRUE(result.error().message.find("服务端未执行") != std::string::npos);

    server.stop();
}

// ============ 进程间 RPC：stdio://（FRAMEWORK.md 2.11） ============

TEST(stdio_spawn_failure_reports_error) {
    auto spawned = fw::StdioClientTransport::spawn("nonexistent-helper-binary-xyz");
    ASSERT_TRUE(!spawned.ok());
}

TEST(stdio_spawn_rpc_roundtrip) {
    ASSERT_TRUE(!test::g_stdio_helper_path.empty());
    // 独立 helper 子进程：stdin/stdout 即长度前缀帧通道
    auto spawned = fw::StdioClientTransport::spawn(
        "\"" + test::g_stdio_helper_path + "\"", "test-child");
    ASSERT_TRUE(spawned.ok());

    // SDK 级往返：stdio 传输包装进 ApiClient，信封协议照常工作
    fw::ApiClient client(std::move(spawned.value()), "dev-token");
    auto first = client.get("/api/tasks");
    ASSERT_TRUE(first.ok());
    ASSERT_EQ(first.value().at("path").as_string(), std::string("/api/tasks"));

    // 常驻单通道复用：同一通道连续多次调用
    auto second = client.get("/api/tasks");
    ASSERT_TRUE(second.ok());
}

TEST(stdio_call_timeout) {
    ASSERT_TRUE(!test::g_stdio_helper_path.empty());
    auto spawned = fw::StdioClientTransport::spawn(
        "\"" + test::g_stdio_helper_path + "\"", "slow-child");
    ASSERT_TRUE(spawned.ok());
    fw::ApiClient client(std::move(spawned.value()), "dev-token");

    const auto start = std::chrono::steady_clock::now();
    auto result = client.get("/api/slow",
                             fw::CallContext{.timeout = std::chrono::milliseconds(300),
                                             .cancel = nullptr});
    const auto elapsed = std::chrono::steady_clock::now() - start;

    // 子进程 800ms 后才响应：300ms 到点返回 Timeout（已送达形态）
    ASSERT_TRUE(!result.ok());
    ASSERT_EQ(static_cast<int>(result.error().code), static_cast<int>(fw::ErrorCode::Timeout));
    ASSERT_TRUE(result.error().message.find("已送达") != std::string::npos);
    ASSERT_TRUE(elapsed < std::chrono::milliseconds(1500));
}

TEST(stdio_eof_graceful_shutdown) {
    ASSERT_TRUE(!test::g_stdio_helper_path.empty());
    auto spawned = fw::StdioClientTransport::spawn(
        "\"" + test::g_stdio_helper_path + "\"", "eof-child");
    ASSERT_TRUE(spawned.ok());
    auto& rpc = *spawned.value();

    fw::Request request;
    request.method = "GET";
    request.path = "/api/tasks";
    auto response = rpc.send(request);
    ASSERT_TRUE(response.ok());

    // 优雅退出协议：父端关闭通道 → 子进程读到 EOF → 自然结束
    auto& child = rpc.child();
    rpc.disconnect();
    ASSERT_TRUE(child.wait_for(5000));
}
// ============ 事件驱动并发模型（FRAMEWORK.md 2.7） ============

TEST(idle_connections_do_not_starve_workers) {
    // 旧模型（每连接占一个线程池线程）下，这批只连接不发送的空闲连接
    // 会占满 WorkerPool，后续请求被饿死直到空闲超时。
    // 事件驱动 reactor 下：空闲连接由 reactor 托管，不占任何工作线程，
    // 新请求必须立即得到服务。
    fw::Server server([](const fw::Request&) {
        return fw::Response::json(200,
            fw::ApiEnvelope::success(fw::Json(R"({"via":"tcp"})")).to_json().dump());
    });
    ASSERT_TRUE(server.listen("tcp://127.0.0.1:19097", nullptr));

#if defined(_WIN32)
    WSADATA wsa_data{};
    WSAStartup(MAKEWORD(2, 2), &wsa_data);
#endif
    // 打开一批空闲连接：只连接，不发送任何数据
    std::vector<int> idle;
    for (int i = 0; i < 16; ++i) {
#if defined(_WIN32)
        const SOCKET fd = ::socket(AF_INET, SOCK_STREAM, 0);
#else
        const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
#endif
        ASSERT_TRUE(fd != 0);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(19097);
        addr.sin_addr.s_addr = inet_addr("127.0.0.1");
        ASSERT_EQ(static_cast<int>(
                      ::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr))),
                  0);
        idle.push_back(static_cast<int>(fd));
    }

    // 空闲连接挂起期间，新请求立即完成（事件驱动：连接不占工作线程）
    auto client = fw::ApiClient::from_endpoint("tcp://127.0.0.1:19097", "dev-token");
    ASSERT_TRUE(client.ok());
    const auto start = std::chrono::steady_clock::now();
    auto result = client.value()->call("GET", "/api/tasks");
    const auto elapsed = std::chrono::steady_clock::now() - start;

    ASSERT_TRUE(result.ok());
    ASSERT_TRUE(elapsed < std::chrono::seconds(3));

    for (int fd : idle) {
#if defined(_WIN32)
        closesocket(static_cast<SOCKET>(fd));
#else
        ::close(fd);
#endif
    }
#if defined(_WIN32)
    WSACleanup();
#endif
    server.stop();
}

TEST(concurrent_requests_all_served) {
    // 12 路并发请求全部得到响应：事件驱动下连接 I/O 不再排队等线程，
    // handler 并发度只受 WorkerPool 线程数限制。
    fw::Server server([](const fw::Request&) {
        return fw::Response::json(200,
            fw::ApiEnvelope::success(fw::Json(R"({"n":1})")).to_json().dump());
    });
    ASSERT_TRUE(server.listen("tcp://127.0.0.1:19098", nullptr));

    constexpr int kParallel = 12;
    std::vector<std::future<bool>> futures;
    for (int i = 0; i < kParallel; ++i) {
        futures.push_back(std::async(std::launch::async, [] {
            auto client = fw::ApiClient::from_endpoint("tcp://127.0.0.1:19098", "dev-token");
            if (!client.ok()) return false;
            auto result = client.value()->call("GET", "/api/tasks");
            return result.ok();
        }));
    }
    int served = 0;
    for (auto& f : futures) {
        if (f.get()) ++served;
    }
    ASSERT_EQ(served, kParallel);
    server.stop();
}
