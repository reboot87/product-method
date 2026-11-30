#include "test_framework.hpp"

#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include "framework/net/envelope.hpp"
#include "framework/net/net_backend.hpp"
#include "framework/net/transport.hpp"
#include "framework/sdk/api_client.hpp"

namespace {

struct BackendGuard {
    BackendGuard() : saved(fw::configured_net_backend()) {}
    ~BackendGuard() { fw::set_net_backend(saved); }

    fw::NetBackend saved;
};

fw::Response echo_handler(const fw::Request& request) {
    fw::Json data;
    data["path"] = request.path;
    data["backend"] = std::string(fw::net_backend_name());
    return fw::Response::json(200, fw::ApiEnvelope::success(data).to_json().dump());
}

void check_roundtrip(const char* uri, const char* expected_backend) {
    auto server = fw::make_server_transport(uri, echo_handler);
    ASSERT_TRUE(server.ok());
    std::string error;
    ASSERT_TRUE(server.value()->start(&error));

    auto client = fw::ApiClient::from_endpoint(uri, "dev-token");
    ASSERT_TRUE(client.ok());
    auto result = client.value()->get("/health");
    ASSERT_TRUE(result.ok());
    ASSERT_EQ(result.value().at("path").as_string(), std::string("/health"));
    ASSERT_EQ(result.value().at("backend").as_string(), std::string(expected_backend));

    server.value()->stop();
}

} // namespace

TEST(backend_selection_is_reflected_in_api) {
    BackendGuard guard;
    fw::set_net_backend(fw::NetBackend::Native);
    ASSERT_TRUE(fw::net_backend() == fw::NetBackend::Native);
    ASSERT_EQ(std::string(fw::net_backend_name()), std::string("native"));

    fw::set_net_backend(fw::NetBackend::Asio);
    ASSERT_TRUE(fw::net_backend() == fw::NetBackend::Asio);
    ASSERT_EQ(std::string(fw::net_backend_name()), std::string("asio"));

    fw::set_net_backend(fw::NetBackend::Auto);
    ASSERT_TRUE(fw::net_backend() == fw::NetBackend::Native ||
                fw::net_backend() == fw::NetBackend::Asio);
}

TEST(both_backends_serve_tcp_roundtrip) {
    BackendGuard guard;
    fw::set_net_backend(fw::NetBackend::Native);
    check_roundtrip("tcp://127.0.0.1:19120", "native");
    fw::set_net_backend(fw::NetBackend::Asio);
    check_roundtrip("tcp://127.0.0.1:19120", "asio");
}

TEST(asio_backend_serves_http_and_pipe) {
    BackendGuard guard;
    fw::set_net_backend(fw::NetBackend::Asio);
    check_roundtrip("http://127.0.0.1:19121", "asio");
    check_roundtrip("pipe://net-backend-pipe", "asio");
}

TEST(asio_backend_timeout_keeps_delivery_semantics) {
    BackendGuard guard;
    fw::set_net_backend(fw::NetBackend::Asio);

    fw::Server server([](const fw::Request&) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5000));
        return fw::Response::json(200,
            fw::ApiEnvelope::success(fw::Json(R"({"slow":true})")).to_json().dump());
    });
    ASSERT_TRUE(server.listen("tcp://127.0.0.1:19122", nullptr));

    auto client = fw::ApiClient::from_endpoint("tcp://127.0.0.1:19122", "dev-token");
    ASSERT_TRUE(client.ok());
    const auto result = client.value()->get(
        "/slow", fw::CallContext{.timeout = std::chrono::milliseconds(250), .cancel = nullptr});
    ASSERT_TRUE(!result.ok());
    ASSERT_EQ(static_cast<int>(result.error().code),
              static_cast<int>(fw::ErrorCode::Timeout));
    ASSERT_TRUE(result.error().message.find("已送达") != std::string::npos);

    server.stop();
}

TEST(asio_backend_cancel_before_delivery) {
    BackendGuard guard;
    fw::set_net_backend(fw::NetBackend::Asio);

    // 不可达端口：请求停在连接阶段，取消必须生效且明确"请求未发出"。
    auto client = fw::ApiClient::from_endpoint("tcp://127.0.0.1:19999", "dev-token");
    ASSERT_TRUE(client.ok());
    auto token = std::make_shared<fw::CancellationToken>();
    auto pending = client.value()->call_async(
        "GET", "/tasks", fw::Json(nullptr), fw::CallContext{.cancel = token});
    token->cancel();
    auto result = pending.take();
    ASSERT_TRUE(!result.ok());
    ASSERT_EQ(static_cast<int>(result.error().code),
              static_cast<int>(fw::ErrorCode::Cancelled));
    ASSERT_TRUE(result.error().message.find("请求未发出") != std::string::npos);
}

TEST(asio_backend_concurrent_requests) {
    BackendGuard guard;
    fw::set_net_backend(fw::NetBackend::Asio);

    fw::Server server([](const fw::Request&) {
        return fw::Response::json(200,
            fw::ApiEnvelope::success(fw::Json(R"({"n":1})")).to_json().dump());
    });
    ASSERT_TRUE(server.listen("tcp://127.0.0.1:19123", nullptr));

    auto client = fw::ApiClient::from_endpoint("tcp://127.0.0.1:19123", "dev-token");
    ASSERT_TRUE(client.ok());
    std::vector<fw::Pending<fw::Result<fw::ApiEnvelope>>> futures;
    for (int i = 0; i < 12; ++i) {
        futures.push_back(client.value()->call_async("GET", "/tasks"));
    }
    int succeeded = 0;
    for (auto& future : futures) {
        if (future.take().ok()) ++succeeded;
    }
    ASSERT_EQ(succeeded, 12);

    server.stop();
}
