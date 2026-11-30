#pragma once

#include <string>

#include "framework/net/transport.hpp"

namespace fw {

// 进程内直连传输：不经过任何网络/系统通道，直接把 Request 交给 handler。
// 用途：同进程多模块、单元测试、插件架构 —— 也证明传输抽象确实与协议无关。
class MemoryClientTransport final : public IClientTransport {
public:
    explicit MemoryClientTransport(std::string name);
    ~MemoryClientTransport() override = default;

    using IClientTransport::send;  // 暴露基类无约束兼容重载
    Result<Response> send(const Request& request, const CallContext& ctx) override;
    std::string scheme() const override { return "memory"; }
    std::string endpoint() const override;

private:
    std::string name_;
};

class MemoryServerTransport final : public IServerTransport {
public:
    MemoryServerTransport(std::string name, RequestHandler handler);
    ~MemoryServerTransport() override;

    bool start(std::string* error) override;
    void stop() override;
    std::string scheme() const override { return "memory"; }
    std::string endpoint() const override;

private:
    std::string name_;
    RequestHandler handler_;
    bool running_{false};
};

// 测试用：清空所有进程内通道注册
void clear_memory_transports();

} // namespace fw
