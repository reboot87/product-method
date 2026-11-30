#pragma once

// net 层内部后端工厂：传输实现只依赖抽象接口，具体后端由当前配置决定。

#include "client_reactor.hpp"
#include "reactor.hpp"

namespace fw::detail {

using ServerFrameHandler = ServerReactor::FrameHandler;

std::unique_ptr<IServerReactor> make_server_reactor(
    std::shared_ptr<IFrameExtractor> extractor,
    ServerFrameHandler on_frame,
    std::unique_ptr<WorkerPool> pool,
    std::size_t reactor_threads = 0);

std::shared_ptr<IClientReactor> make_client_reactor();

} // namespace fw::detail
