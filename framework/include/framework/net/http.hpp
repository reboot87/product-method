#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <memory>
#include <string>
#include <string_view>

#include "framework/core/result.hpp"
#include "framework/net/message.hpp"
#include "framework/net/transport.hpp"

namespace fw {
namespace detail { class IClientReactor; struct ClientRequest; }

// 兼容别名：消息模型已抽象到 message.hpp，保留 HTTP 命名以兼容既有代码。
using HttpRequest = Request;
using HttpResponse = Response;
using HttpHandler = std::function<Response(const Request&)>;

// HTTP 服务端：既是 HTTP 服务器，也是一种服务端传输实现。
// start() 非阻塞（其他传输也如此），wait() 阻塞直到 stop()。
class HttpServer : public IServerTransport {
public:
    HttpServer(std::string_view host, std::uint16_t port, HttpHandler handler);
    ~HttpServer() override;

    bool start(std::string* error) override;
    void stop() override;
    void wait();

    std::string scheme() const override { return "http"; }
    std::string endpoint() const override;

    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// HTTP 客户端：同时是 IClientTransport 的一种实现。
class HttpClient : public IClientTransport {
public:
    HttpClient(std::string host, std::uint16_t port);
    ~HttpClient() override = default;

    Result<Response> request(const Request& request) const;
    Result<Response> request(const Request& request, const CallContext& ctx) const;

    using IClientTransport::send;  // 暴露基类无约束兼容重载
    Result<Response> send(const Request& request, const CallContext& ctx) override {
        return this->request(request, ctx);
    }
    void send_async(const Request& request, const CallContext& ctx,
                    Done on_done) override;
    std::string scheme() const override { return "http"; }
    std::string endpoint() const override;

    HttpClient(const HttpClient&) = delete;
    HttpClient& operator=(const HttpClient&) = delete;

private:
    std::shared_ptr<detail::IClientReactor> reactor();
    static std::shared_ptr<detail::ClientRequest> make_request(
        const std::string& host, std::uint16_t port,
        const Request& request, const CallContext& ctx);
    static Result<Response> decode_response(Result<std::string> raw);

    std::string host_;
    std::uint16_t port_;
    std::mutex reactor_mutex_;
    std::shared_ptr<detail::IClientReactor> reactor_;
};

} // namespace fw
