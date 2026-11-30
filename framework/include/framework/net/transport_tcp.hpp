#pragma once

#include <atomic>
#include <memory>
#include <string>

#include "framework/net/transport.hpp"

namespace fw {
namespace detail { class IClientReactor; }

// TCP 传输：裸 TCP 连接 + 长度前缀 JSON 帧（解决粘包）。
class TcpClientTransport final : public IClientTransport {
public:
    TcpClientTransport(std::string host, std::uint16_t port);
    ~TcpClientTransport() override = default;

    using IClientTransport::send;  // 暴露基类无约束兼容重载
    Result<Response> send(const Request& request, const CallContext& ctx) override;
    void send_async(const Request& request, const CallContext& ctx,
                    Done on_done) override;
    std::string scheme() const override { return "tcp"; }
    std::string endpoint() const override;

private:
    std::shared_ptr<detail::IClientReactor> reactor();

    std::string host_;
    std::uint16_t port_;
    std::mutex reactor_mutex_;
    std::shared_ptr<detail::IClientReactor> reactor_;
};

class TcpServerTransport final : public IServerTransport {
public:
    TcpServerTransport(std::string host, std::uint16_t port, RequestHandler handler);
    ~TcpServerTransport() override;

    bool start(std::string* error) override;
    void stop() override;
    std::string scheme() const override { return "tcp"; }
    std::string endpoint() const override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace fw
