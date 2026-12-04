#include "framework/net/net_backend.hpp"

#include "asio_client_reactor.hpp"
#include "asio_server_reactor.hpp"
#include "net_backend_internal.hpp"

#include <atomic>
#include <utility>

namespace fw {
namespace {

#ifdef FW_DEFAULT_NET_BACKEND_ASIO
constexpr NetBackend kCompiledDefault = NetBackend::Asio;
#else
constexpr NetBackend kCompiledDefault = NetBackend::Native;
#endif

std::atomic<NetBackend> g_backend{NetBackend::Auto};

} // namespace

void set_net_backend(NetBackend backend) noexcept {
    g_backend.store(backend, std::memory_order_release);
}

NetBackend configured_net_backend() noexcept {
    return g_backend.load(std::memory_order_acquire);
}

NetBackend net_backend() noexcept {
    const auto configured = configured_net_backend();
    return configured == NetBackend::Auto ? kCompiledDefault : configured;
}

std::string_view net_backend_name() noexcept {
    return net_backend() == NetBackend::Asio ? "asio" : "native";
}

namespace detail {

std::unique_ptr<IServerReactor> make_server_reactor(
    std::shared_ptr<IFrameExtractor> extractor,
    ServerFrameHandler on_frame,
    std::unique_ptr<WorkerPool> pool,
    std::size_t reactor_threads) {
#ifdef __APPLE__
    // macOS 无 epoll，native POSIX 后端不可用；工厂恒返回 asio（kqueue）。
    return std::make_unique<AsioServerReactor>(
        std::move(extractor), std::move(on_frame), std::move(pool), reactor_threads);
#else
    if (fw::net_backend() == NetBackend::Asio) {
        return std::make_unique<AsioServerReactor>(
            std::move(extractor), std::move(on_frame), std::move(pool), reactor_threads);
    }
    return std::make_unique<ServerReactor>(
        std::move(extractor), std::move(on_frame), std::move(pool), reactor_threads);
#endif
}

std::shared_ptr<IClientReactor> make_client_reactor() {
#ifdef __APPLE__
    return std::make_shared<AsioClientReactor>();
#else
    if (fw::net_backend() == NetBackend::Asio) {
        return std::make_shared<AsioClientReactor>();
    }
    return std::make_shared<ClientReactor>();
#endif
}

} // namespace detail

} // namespace fw
