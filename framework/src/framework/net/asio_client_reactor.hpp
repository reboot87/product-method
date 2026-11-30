#pragma once

// ============ Asio 客户端网络后端 ============
// 与 Native ClientReactor 实现同一契约（IClientReactor）：所有连接、发送、
// 接收、超时与送达前取消都由 io_context 驱动，调用线程不执行 I/O 等待。

#include "client_reactor.hpp"

#include <memory>

namespace fw::detail {

class AsioClientReactor final : public IClientReactor,
                                public std::enable_shared_from_this<AsioClientReactor> {
public:
    AsioClientReactor();
    ~AsioClientReactor() override;

    AsioClientReactor(const AsioClientReactor&) = delete;
    AsioClientReactor& operator=(const AsioClientReactor&) = delete;

    void submit(std::shared_ptr<ClientRequest> request) override;
    void stop() override;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

} // namespace fw::detail
