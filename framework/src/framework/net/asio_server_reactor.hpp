#pragma once

// ============ Asio 服务端网络后端 ============
// 与 Native ServerReactor 实现同一契约（IServerReactor）：io_context 事件驱动，
// 连接 I/O 不占工作线程，handler 仍在 WorkerPool 上执行。

#include "reactor.hpp"

#include <cstddef>
#include <memory>
#include <string>

namespace fw::detail {

class AsioServerReactor final : public IServerReactor {
public:
    using FrameHandler = ServerReactor::FrameHandler;

    AsioServerReactor(std::shared_ptr<IFrameExtractor> extractor,
                      FrameHandler on_frame,
                      std::unique_ptr<WorkerPool> pool,
                      std::size_t reactor_threads = 0);
    ~AsioServerReactor() override;

    AsioServerReactor(const AsioServerReactor&) = delete;
    AsioServerReactor& operator=(const AsioServerReactor&) = delete;

    bool attach_socket_listener(socket_t listen_fd, std::string* error) override;
#ifdef _WIN32
    bool attach_pipe_listener(HANDLE first_instance, const std::wstring& pipe_path,
                              std::string* error) override;
#endif
    void start() override;
    void stop() override;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

} // namespace fw::detail
