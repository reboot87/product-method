#include "framework/net/transport.hpp"

#include <algorithm>
#include <cctype>
#include <utility>

#include "framework/core/sleep.hpp"
#include "framework/net/http.hpp"
#include "framework/net/transport_memory.hpp"
#include "framework/net/transport_pipe.hpp"
#include "framework/net/transport_stdio.hpp"
#include "framework/net/transport_tcp.hpp"

namespace fw {
namespace {

std::string to_lower(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

bool valid_channel_name(std::string_view name) {
    if (name.empty()) return false;
    return std::all_of(name.begin(), name.end(), [](unsigned char c) {
        return std::isalnum(c) != 0 || c == '.' || c == '_' || c == '-';
    });
}

} // namespace

Result<Endpoint> parse_endpoint(std::string_view uri) {
    const auto separator = uri.find("://");
    if (separator == std::string_view::npos || separator == 0) {
        return make_error(ErrorCode::InvalidArgument,
                          "端点格式错误，应为 scheme://address: " + std::string(uri));
    }

    Endpoint endpoint;
    endpoint.scheme = to_lower(uri.substr(0, separator));
    endpoint.raw = std::string(uri);

    const auto address = uri.substr(separator + 3);
    if (address.empty() && endpoint.scheme != "stdio") {
        // stdio:// 允许无地址（通道随子进程而生）；其余 scheme 必须带地址
        return make_error(ErrorCode::InvalidArgument, "端点缺少地址: " + endpoint.raw);
    }

    if (endpoint.scheme == "stdio") {
        if (!address.empty() && !valid_channel_name(address)) {
            return make_error(ErrorCode::InvalidArgument,
                              "stdio 通道名只能包含字母、数字、点、下划线和连字符: "
                              + endpoint.raw);
        }
        endpoint.name = std::string(address);
        return endpoint;
    }

    if (endpoint.scheme == "http" || endpoint.scheme == "tcp") {
        const auto colon = address.find(':');
        if (colon == std::string_view::npos || colon == 0) {
            return make_error(ErrorCode::InvalidArgument,
                              "端点缺少端口: " + endpoint.raw);
        }
        endpoint.host = std::string(address.substr(0, colon));
        const auto port_text = std::string(address.substr(colon + 1));
        try {
            std::size_t consumed = 0;
            const auto port = std::stoi(port_text, &consumed);
            if (consumed != port_text.size() || port < 1 || port > 65535) {
                return make_error(ErrorCode::InvalidArgument,
                                  "端口必须是 1-65535 的整数: " + endpoint.raw);
            }
            endpoint.port = static_cast<std::uint16_t>(port);
        } catch (...) {
            return make_error(ErrorCode::InvalidArgument,
                              "端口必须是 1-65535 的整数: " + endpoint.raw);
        }
        return endpoint;
    }

    if (endpoint.scheme == "pipe" || endpoint.scheme == "memory") {
        if (!valid_channel_name(address)) {
            return make_error(ErrorCode::InvalidArgument,
                              "通道名只能包含字母、数字、点、下划线和连字符: " + endpoint.raw);
        }
        endpoint.name = std::string(address);
        return endpoint;
    }

    return make_error(ErrorCode::InvalidArgument,
                      "不支持的传输方式: " + endpoint.scheme);
}

Result<std::unique_ptr<IClientTransport>> make_client_transport(std::string_view uri) {
    auto parsed = parse_endpoint(uri);
    if (!parsed.ok()) return parsed.error();

    const auto& endpoint = parsed.value();
    if (endpoint.scheme == "http") {
        return std::unique_ptr<IClientTransport>{
            std::make_unique<HttpClient>(endpoint.host, endpoint.port)};
    }
    if (endpoint.scheme == "tcp") {
        return std::unique_ptr<IClientTransport>{
            std::make_unique<TcpClientTransport>(endpoint.host, endpoint.port)};
    }
    if (endpoint.scheme == "pipe") {
        return std::unique_ptr<IClientTransport>{
            std::make_unique<PipeClientTransport>(endpoint.name)};
    }
    if (endpoint.scheme == "stdio") {
        // stdio 客户端通道随子进程而生，URI 无法携带命令行——
        // 必须经 StdioClientTransport::spawn 创建（FRAMEWORK.md 2.11）。
        return make_error(ErrorCode::InvalidArgument,
                          "stdio 客户端传输请用 StdioClientTransport::spawn 创建: "
                          + endpoint.raw);
    }
    return std::unique_ptr<IClientTransport>{
        std::make_unique<MemoryClientTransport>(endpoint.name)};
}

Result<std::unique_ptr<IServerTransport>> make_server_transport(std::string_view uri,
                                                               RequestHandler handler) {
    auto parsed = parse_endpoint(uri);
    if (!parsed.ok()) return parsed.error();

    const auto& endpoint = parsed.value();
    if (endpoint.scheme == "http") {
        return std::unique_ptr<IServerTransport>{
            std::make_unique<HttpServer>(endpoint.host, endpoint.port, std::move(handler))};
    }
    if (endpoint.scheme == "tcp") {
        return std::unique_ptr<IServerTransport>{
            std::make_unique<TcpServerTransport>(endpoint.host, endpoint.port,
                                                 std::move(handler))};
    }
    if (endpoint.scheme == "pipe") {
        return std::unique_ptr<IServerTransport>{
            std::make_unique<PipeServerTransport>(endpoint.name, std::move(handler))};
    }
    if (endpoint.scheme == "stdio") {
        return std::unique_ptr<IServerTransport>{
            std::make_unique<StdioServerTransport>(std::move(handler), endpoint.name)};
    }
    return std::unique_ptr<IServerTransport>{
        std::make_unique<MemoryServerTransport>(endpoint.name, std::move(handler))};
}

Server::Server(RequestHandler handler) : handler_(std::move(handler)) {}

Server::~Server() { stop(); }

bool Server::listen(std::string_view uri, std::string* error) {
    auto transport = make_server_transport(uri, handler_);
    if (!transport.ok()) {
        if (error) *error = transport.error().message;
        return false;
    }

    std::string start_error;
    if (!transport.value()->start(&start_error)) {
        if (error) *error = start_error;
        return false;
    }
    transports_.push_back(std::move(transport.value()));
    return true;
}

void Server::stop() {
    for (auto& transport : transports_) {
        transport->stop();
    }
    stopped_.store(true, std::memory_order_release);
}

void Server::wait() {
    // 本平台契约：阻塞等待不用条件变量（winpthread 全局锁竞态，见
    // worker_pool.hpp 说明），以确定性轮询收敛，延迟上限 = 轮询周期。
    while (!stopped_.load(std::memory_order_acquire)) {
        fw::detail::sleep_ms(10);
    }
}

} // namespace fw
