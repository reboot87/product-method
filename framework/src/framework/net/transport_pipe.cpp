#include "framework/net/transport_pipe.hpp"

#include <algorithm>
#include <thread>

#include "framework/core/log.hpp"
#include "framework/core/worker_pool.hpp"
#include "framework/net/codec.hpp"
#include "framework/net/envelope.hpp"
#include "net_backend_internal.hpp"
#include "socket_util.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <cstring>
#endif

namespace fw {
namespace {

constexpr std::size_t kMaxFrameSize = 16u * 1024u * 1024u;

// 服务端帧处理：完整长度前缀帧 → 完整长度前缀响应帧。
// 在 WorkerPool 线程执行（业务可阻塞），通道 I/O 由 reactor 驱动（2.7）。
Response serve_pipe_frame(const RequestHandler& handler, const std::string& frame) {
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

PipeClientTransport::PipeClientTransport(std::string name) : name_(std::move(name)) {}

PipeClientTransport::~PipeClientTransport() {
    detail::shutdown_client_reactor(reactor_mutex_, reactor_);
}

std::string PipeClientTransport::endpoint() const { return "pipe://" + name_; }

std::shared_ptr<detail::IClientReactor> PipeClientTransport::reactor() {
    std::lock_guard<std::mutex> lock(reactor_mutex_);
    if (!reactor_) reactor_ = detail::make_client_reactor();
    return reactor_;
}

namespace {
std::shared_ptr<detail::ClientRequest> make_pipe_request(const std::string& name,
                                                         const Request& request,
                                                         const CallContext& ctx) {
    const LengthPrefixedJsonCodec codec;
    auto req = std::make_shared<detail::ClientRequest>();
    req->path = name;
    req->is_pipe = true;
    req->wire = codec.encode_request(request);
    req->extractor = detail::make_length_prefix_extractor();
    req->deadline = ctx.timeout.count() > 0
                        ? detail::deadline_after_ms(static_cast<long>(ctx.timeout.count()))
                        : detail::deadline_after_ms(detail::kMaxWaitMs);
    req->cancel = ctx.cancel;
    return req;
}

Result<Response> decode_pipe_response(Result<std::string> raw) {
    if (!raw.ok()) return raw.error();
    const LengthPrefixedJsonCodec codec;
    return codec.decode_response(raw.value());
}

} // namespace

Result<Response> PipeClientTransport::send(const Request& request, const CallContext& ctx) {
    if (ctx.cancel && ctx.cancel->is_cancelled()) {
        return make_error(ErrorCode::Cancelled, "调用已取消（请求未发出，服务端未执行）");
    }
    auto raw = detail::submit_and_wait(reactor(), make_pipe_request(name_, request, ctx));
    return decode_pipe_response(std::move(raw));
}

void PipeClientTransport::send_async(const Request& request, const CallContext& ctx,
                                     Done on_done) {
    if (ctx.cancel && ctx.cancel->is_cancelled()) {
        on_done(make_error(ErrorCode::Cancelled, "调用已取消（请求未发出，服务端未执行）"));
        return;
    }
    auto req = make_pipe_request(name_, request, ctx);
    auto target = reactor();
    auto submitter = target;
    req->on_complete = [target = std::move(target), on_done = std::move(on_done)](
                           Result<std::string> raw) mutable {
        on_done(decode_pipe_response(std::move(raw)));
    };
    submitter->submit(std::move(req));
}

#ifdef _WIN32

std::wstring to_wide(std::string_view text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(),
                                         static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) return {};
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        out.data(), size);
    return out;
}

std::wstring pipe_path(std::string_view name) {
    return L"\\\\.\\pipe\\" + to_wide(name);
}

#else

std::string socket_path(std::string_view name) {
    return "/tmp/" + std::string(name) + ".sock";
}

#endif

struct PipeServerTransport::Impl {
    std::string name;
    RequestHandler handler;
    std::unique_ptr<detail::IServerReactor> reactor;
#ifdef _WIN32
    std::wstring path;
#else
    int listen_fd{-1};
#endif
};

PipeServerTransport::PipeServerTransport(std::string name, RequestHandler handler)
    : impl_(std::make_unique<Impl>()) {
    impl_->name = std::move(name);
    impl_->handler = std::move(handler);
#ifdef _WIN32
    impl_->path = pipe_path(impl_->name);
#endif
}

PipeServerTransport::~PipeServerTransport() { stop(); }

bool PipeServerTransport::start(std::string* error) {
    auto handler = impl_->handler;

#ifdef _WIN32
    // 先探测同名管道是否已存在，避免连到僵死实例
    HANDLE probe = CreateFileW(impl_->path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                               OPEN_EXISTING, 0, nullptr);
    if (probe != INVALID_HANDLE_VALUE) {
        CloseHandle(probe);
        if (error) *error = "命名管道已存在: " + impl_->name;
        return false;
    }

    // 事件驱动 reactor（2.7）：管道实例为 overlapped 句柄，连接后注册进
    // IOCP；acceptor 线程只做 ConnectNamedPipe 接入与补建实例。
    // 同步创建第一个实例：start() 返回后客户端立即可连接。
    const HANDLE first = CreateNamedPipeW(
        impl_->path.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
        PIPE_UNLIMITED_INSTANCES, 65536, 65536, 0, nullptr);
    if (first == INVALID_HANDLE_VALUE) {
        if (error) *error = "命名管道创建失败: " + impl_->name;
        return false;
    }

    impl_->reactor = detail::make_server_reactor(
        detail::make_length_prefix_extractor(),
        [handler](const std::string& frame) {
            const LengthPrefixedJsonCodec codec;
            return codec.encode_response(serve_pipe_frame(handler, frame));
        },
        std::make_unique<WorkerPool>());
    std::string reactor_error;
    if (!impl_->reactor->attach_pipe_listener(first, impl_->path, &reactor_error)) {
        CloseHandle(first);
        if (error) *error = reactor_error;
        return false;
    }
    impl_->reactor->start();
#else
    const auto path = socket_path(impl_->name);
    ::unlink(path.c_str());
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        if (error) *error = "Unix socket 创建失败";
        return false;
    }
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    const auto copy_len = std::min(path.size() + 1, sizeof(addr.sun_path));
    std::memcpy(addr.sun_path, path.c_str(), copy_len);
    if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        if (error) *error = "Unix socket 绑定失败: " + path;
        ::close(fd);
        return false;
    }
    if (listen(fd, SOMAXCONN) < 0) {
        if (error) *error = "Unix socket 监听失败";
        ::close(fd);
        return false;
    }

    // 事件驱动 reactor（2.7）：epoll 反应器驱动全部连接。
    impl_->reactor = detail::make_server_reactor(
        detail::make_length_prefix_extractor(),
        [handler](const std::string& frame) {
            const LengthPrefixedJsonCodec codec;
            return codec.encode_response(serve_pipe_frame(handler, frame));
        },
        std::make_unique<WorkerPool>());
    std::string reactor_error;
    if (!impl_->reactor->attach_socket_listener(fd, &reactor_error)) {
        ::close(fd);
        if (error) *error = reactor_error;
        return false;
    }
    impl_->reactor->start();
    impl_->listen_fd = fd;
#endif

    log_info("pipe.server", "监听 " + endpoint() + "（事件驱动 reactor）");
    return true;
}

void PipeServerTransport::stop() {
#ifdef _WIN32
    // 先唤醒可能阻塞在 ConnectNamedPipe 等待中的 acceptor（打开一次管道
    // 触发连接完成），再停 reactor——否则 reactor::stop 会因 acceptor
    // 无法退出而死锁。POSIX 无此问题（acceptor 在 epoll 内，自管道唤醒）。
    HANDLE wake = CreateFileW(impl_->path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                              OPEN_EXISTING, 0, nullptr);
    if (wake != INVALID_HANDLE_VALUE) CloseHandle(wake);
#endif
    if (impl_->reactor) {
        impl_->reactor->stop();  // 关监听 + 关全部连接（幂等）
        impl_->reactor.reset();
    }
#ifdef _WIN32
    // 兜底：再次唤醒（reactor 停机过程中 acceptor 可能又补建了新实例）
    HANDLE wake2 = CreateFileW(impl_->path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                               OPEN_EXISTING, 0, nullptr);
    if (wake2 != INVALID_HANDLE_VALUE) CloseHandle(wake2);
#else
    ::unlink(socket_path(impl_->name).c_str());
#endif
}

std::string PipeServerTransport::endpoint() const { return "pipe://" + impl_->name; }

} // namespace fw
