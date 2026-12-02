#include "framework/net/transport_tcp.hpp"

#include <mutex>

#include "framework/core/log.hpp"
#include "framework/core/worker_pool.hpp"
#include "framework/net/codec.hpp"
#include "framework/net/envelope.hpp"
#include "net_backend_internal.hpp"
#include "socket_util.hpp"

namespace fw {

namespace {
// 服务端帧处理：完整长度前缀帧 → 完整长度前缀响应帧。
// 在 WorkerPool 线程执行（业务可阻塞），连接 I/O 由 reactor 驱动（2.7）。
Response serve_tcp_frame(const RequestHandler& handler, const std::string& frame) {
    const LengthPrefixedJsonCodec codec;
    auto request = codec.decode_request(frame);
    if (!request.ok()) {
        return Response::json(
            400, ApiEnvelope::failure(ErrorCode::ProtocolError,
                                      request.error().message).to_json().dump());
    }
    Response response;
    try {
        response = handler(request.value());
    } catch (...) {
        response = Response::json(
            500, ApiEnvelope::failure(ErrorCode::Internal,
                                      "handler 抛出异常").to_json().dump());
    }
    // 回显请求追踪 ID：客户端超时/取消后凭此对账（4.6 节）。
    const auto rid = request.value().header("x-request-id");
    if (!rid.empty()) {
        response.headers["x-request-id"] = std::string(rid);
    }
    return response;
}
} // namespace

TcpClientTransport::TcpClientTransport(std::string host, std::uint16_t port)
    : host_(std::move(host)), port_(port) {}

TcpClientTransport::~TcpClientTransport() {
    detail::shutdown_client_reactor(reactor_mutex_, reactor_);
}

std::string TcpClientTransport::endpoint() const {
    return "tcp://" + host_ + ":" + std::to_string(port_);
}

std::shared_ptr<detail::IClientReactor> TcpClientTransport::reactor() {
    std::lock_guard<std::mutex> lock(reactor_mutex_);
    if (!reactor_) reactor_ = detail::make_client_reactor();
    return reactor_;
}

namespace {

std::shared_ptr<detail::ClientRequest> make_tcp_request(const std::string& host,
                                                         std::uint16_t port,
                                                         const Request& request,
                                                         const CallContext& ctx) {
    const LengthPrefixedJsonCodec codec;
    auto req = std::make_shared<detail::ClientRequest>();
    req->host = host;
    req->port = port;
    req->wire = codec.encode_request(request);
    req->extractor = detail::make_length_prefix_extractor();
    req->deadline = ctx.timeout.count() > 0
                        ? detail::deadline_after_ms(static_cast<long>(ctx.timeout.count()))
                        : detail::deadline_after_ms(detail::kMaxWaitMs);
    req->cancel = ctx.cancel;
    return req;
}

Result<Response> decode_tcp_response(Result<std::string> raw) {
    if (!raw.ok()) return raw.error();
    const LengthPrefixedJsonCodec codec;
    return codec.decode_response(raw.value());
}

} // namespace

Result<Response> TcpClientTransport::send(const Request& request, const CallContext& ctx) {
    if (ctx.cancel && ctx.cancel->is_cancelled()) {
        return make_error(ErrorCode::Cancelled, "调用已取消（请求未发出，服务端未执行）");
    }
    auto raw = detail::submit_and_wait(reactor(), make_tcp_request(host_, port_, request, ctx));
    return decode_tcp_response(std::move(raw));
}

void TcpClientTransport::send_async(const Request& request, const CallContext& ctx,
                                    Done on_done) {
    if (ctx.cancel && ctx.cancel->is_cancelled()) {
        on_done(make_error(ErrorCode::Cancelled, "调用已取消（请求未发出，服务端未执行）"));
        return;
    }
    auto req = make_tcp_request(host_, port_, request, ctx);
    auto target = reactor();
    auto submitter = target;
    req->on_complete = [target = std::move(target), on_done = std::move(on_done)](
                           Result<std::string> raw) mutable {
        on_done(decode_tcp_response(std::move(raw)));
    };
    submitter->submit(std::move(req));
}

struct TcpServerTransport::Impl {
    std::string host;
    std::uint16_t port;
    RequestHandler handler;
    std::unique_ptr<detail::IServerReactor> reactor;
    std::unique_ptr<detail::WsaGuard> wsa;
};

TcpServerTransport::TcpServerTransport(std::string host, std::uint16_t port,
                                       RequestHandler handler)
    : impl_(std::make_unique<Impl>()) {
    impl_->host = std::move(host);
    impl_->port = port;
    impl_->handler = std::move(handler);
}

TcpServerTransport::~TcpServerTransport() { stop(); }

bool TcpServerTransport::start(std::string* error) {
    auto wsa = std::make_unique<detail::WsaGuard>();
    if (!wsa->ok()) {
        if (error) *error = "网络初始化失败";
        return false;
    }

    const socket_t fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == kInvalidSocket) {
        if (error) *error = "TCP socket 创建失败 (errno=" +
                            std::to_string(detail::last_net_error()) + ")";
        return false;
    }

    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR,
               reinterpret_cast<const char*>(&yes), sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(impl_->port);
    // 空 host 表示监听所有地址；非空时必须解析成功，否则会静默退化为 0.0.0.0。
    if (!impl_->host.empty() &&
        inet_pton(AF_INET, impl_->host.c_str(), &addr.sin_addr) != 1) {
        if (error) *error = "TCP 监听地址非法: " + impl_->host;
        detail::close_socket(fd);
        return false;
    }

    if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        if (error) *error = "TCP 端口绑定失败: " + std::to_string(impl_->port) +
                            " (errno=" + std::to_string(detail::last_net_error()) + ")";
        detail::close_socket(fd);
        return false;
    }
    if (listen(fd, SOMAXCONN) < 0) {
        if (error) *error = "TCP 监听失败 (errno=" +
                            std::to_string(detail::last_net_error()) + ")";
        detail::close_socket(fd);
        return false;
    }

    // 事件驱动 reactor（2.7 并发模型标准）：
    //   acceptor 线程只做 accept；连接 I/O 由 IOCP/epoll 完成事件驱动；
    //   空闲连接由 reactor 巡检回收，不占用任何工作线程。
    auto handler = impl_->handler;
    impl_->reactor = detail::make_server_reactor(
        detail::make_length_prefix_extractor(),
        [handler](const std::string& frame) {
            const LengthPrefixedJsonCodec codec;
            return codec.encode_response(serve_tcp_frame(handler, frame));
        },
        std::make_unique<WorkerPool>());

    std::string reactor_error;
    if (!impl_->reactor->attach_socket_listener(fd, &reactor_error)) {
        detail::close_socket(fd);
        if (error) *error = reactor_error;
        return false;
    }
    impl_->reactor->start();

    impl_->wsa = std::move(wsa);
    log_info("tcp.server", "监听 " + endpoint() + "（事件驱动 reactor）");
    return true;
}

void TcpServerTransport::stop() {
    if (impl_->reactor) {
        impl_->reactor->stop();
        impl_->reactor.reset();
    }
    impl_->wsa.reset();
}

std::string TcpServerTransport::endpoint() const {
    return "tcp://" + impl_->host + ":" + std::to_string(impl_->port);
}

} // namespace fw
