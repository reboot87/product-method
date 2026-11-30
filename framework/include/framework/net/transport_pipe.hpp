#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <string>

#include "framework/net/transport.hpp"

namespace fw {
namespace detail { class IClientReactor; }

// 命名管道传输：Windows 使用 \\.\pipe\<name>，
// POSIX 使用 Unix domain socket /tmp/<name>.sock。
// 上层消息帧与 TCP 完全一致（长度前缀 JSON），业务无感知。
class PipeClientTransport final : public IClientTransport {
public:
    explicit PipeClientTransport(std::string name);
    ~PipeClientTransport() override = default;

    using IClientTransport::send;  // 暴露基类无约束兼容重载
    Result<Response> send(const Request& request, const CallContext& ctx) override;
    void send_async(const Request& request, const CallContext& ctx,
                    Done on_done) override;
    std::string scheme() const override { return "pipe"; }
    std::string endpoint() const override;

private:
    std::shared_ptr<detail::IClientReactor> reactor();

    std::string name_;
    std::mutex reactor_mutex_;
    std::shared_ptr<detail::IClientReactor> reactor_;
};

class PipeServerTransport final : public IServerTransport {
public:
    PipeServerTransport(std::string name, RequestHandler handler);
    ~PipeServerTransport() override;

    bool start(std::string* error) override;
    void stop() override;
    std::string scheme() const override { return "pipe"; }
    std::string endpoint() const override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace fw
