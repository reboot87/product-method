#include "framework/net/http.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstring>
#include <sstream>
#include <thread>

#include "framework/core/log.hpp"
#include "framework/core/sleep.hpp"
#include "framework/core/worker_pool.hpp"
#include "net_backend_internal.hpp"
#include "socket_util.hpp"

namespace fw {

namespace {
std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

// 服务端已接受连接的空闲超时由 reactor 统一巡检（FRAMEWORK.md 4.5）。

// 读到对端关闭为止（HTTP Connection: close），受 deadline 约束；
// should_abort() 为 true 时立即返回 false（调用方映射为取消）。
// Windows：overlapped WSARecv（完成驱动）；POSIX：非阻塞 + poll（就绪驱动）。
template <typename ShouldAbort>
bool recv_until_close_until(socket_t fd, std::string& out,
                            detail::SteadyTime deadline, bool& timed_out,
                            ShouldAbort&& should_abort) {
    timed_out = false;
    std::size_t total = 0;
    out.clear();

#ifdef _WIN32
    detail::overlapped_detail::EventGuard event;
    if (event.handle == nullptr) return false;
    while (true) {
        if (detail::expired(deadline)) {
            timed_out = true;
            return false;
        }
        if (should_abort()) return false;

        char buffer[4096];
        OVERLAPPED ov{};
        ov.hEvent = event.handle;
        ResetEvent(event.handle);
        WSABUF wsa{static_cast<ULONG>(sizeof(buffer)), buffer};
        DWORD flags = 0;
        if (WSARecv(fd, &wsa, 1, nullptr, &flags, &ov, nullptr) != 0 &&
            WSAGetLastError() != WSA_IO_PENDING) {
            return false;
        }
        if (!detail::overlapped_detail::wait_overlapped(fd, ov, deadline, timed_out)) {
            return false;
        }
        DWORD bytes = 0;
        if (!GetOverlappedResult(reinterpret_cast<HANDLE>(fd), &ov, &bytes, FALSE)) {
            return false;
        }
        if (bytes == 0) return true;  // 对端关闭：Connection: close 的正常结尾
        out.append(buffer, bytes);
        total += bytes;
        if (total > 64u * 1024u * 1024u) return false;  // 响应体积防御上限
    }
#else
    const int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    char buffer[4096];
    while (true) {
        if (detail::expired(deadline)) {
            timed_out = true;
            return false;
        }
        if (should_abort()) return false;

        pollfd pfd{fd, POLLIN, 0};
        const long ms = std::min<long>(detail::remaining_ms(deadline), 200);
        const int ready = ::poll(&pfd, 1, static_cast<int>(ms));
        if (ready == 0) continue;
        if (ready < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (pfd.revents & (POLLERR | POLLNVAL)) return false;
        if (!(pfd.revents & (POLLIN | POLLHUP))) continue;

        const auto n = recv(fd, buffer, sizeof(buffer), 0);
        if (n > 0) {
            out.append(buffer, static_cast<std::size_t>(n));
            total += static_cast<std::size_t>(n);
            if (total > 64u * 1024u * 1024u) return false;  // 响应体积防御上限
            continue;
        }
        if (n == 0) return true;  // 对端关闭：正常结尾
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
        return false;
    }
#endif
}

std::string reason_phrase(int status) {
    switch (status) {
        case 200: return "OK";
        case 201: return "Created";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 409: return "Conflict";
        case 500: return "Internal Server Error";
        default:  return "Unknown";
    }
}

// 内存版请求解析：输入是 reactor 切好的完整 HTTP 请求字节。
// 阻塞 BufferedReader 已被事件驱动 reactor 取代（2.7 并发模型标准）。
class MemoryReader {
public:
    explicit MemoryReader(const std::string& data) : data_(data) {}

    bool read_line(std::string& out) {
        out.clear();
        if (pos_ >= data_.size()) return false;
        const auto nl = data_.find('\n', pos_);
        const auto line_end = nl == std::string::npos ? data_.size() : nl;
        for (std::size_t i = pos_; i < line_end; ++i) {
            if (data_[i] != '\r') out += data_[i];
        }
        pos_ = nl == std::string::npos ? data_.size() : nl + 1;
        return true;
    }

    bool read_exact(char* dest, std::size_t length) {
        if (data_.size() - pos_ < length) return false;
        std::memcpy(dest, data_.data() + pos_, length);
        pos_ += length;
        return true;
    }

private:
    const std::string& data_;
    std::size_t pos_{0};
};

bool parse_request(MemoryReader& reader, HttpRequest& request) {
    std::string line;
    if (!reader.read_line(line) || line.empty()) return false;
    std::istringstream first(line);
    std::string version;
    if (!(first >> request.method >> request.path >> version)) return false;

    std::size_t content_length = 0;
    while (reader.read_line(line) && !line.empty()) {
        const auto colon = line.find(':');
        if (colon == std::string::npos) continue;
        const auto name = lower(line.substr(0, colon));
        auto value = line.substr(colon + 1);
        const auto start = value.find_first_not_of(" \t");
        value = start == std::string::npos ? "" : value.substr(start);
        request.headers[name] = value;
        if (name == "content-length") {
            try {
                content_length = std::stoull(value);
            } catch (...) {
                content_length = 0;
            }
        }
    }

    request.body.resize(content_length);
    if (content_length > 0 && !reader.read_exact(request.body.data(), content_length)) {
        return false;
    }
    return true;
}

// 把响应编码为线路字节（reactor 写出后关闭连接）。
std::string build_response_bytes(const HttpResponse& response) {
    std::ostringstream oss;
    oss << "HTTP/1.1 " << response.status << ' ' << reason_phrase(response.status) << "\r\n"
        << "Content-Type: application/json; charset=utf-8\r\n";
    for (const auto& [key, value] : response.headers) {
        oss << key << ": " << value << "\r\n";
    }
    oss << "Content-Length: " << response.body.size() << "\r\n"
        << "Connection: close\r\n\r\n"
        << response.body;
    return oss.str();
}

// 服务端回显请求追踪 ID：客户端超时/取消后凭此对账（FRAMEWORK.md 4.6）。
void echo_request_id(const Request& request, Response& response) {
    const auto id = request.header("x-request-id");
    if (!id.empty()) {
        response.headers["x-request-id"] = std::string(id);
    }
}

// 服务端帧处理：完整 HTTP 请求字节 → 完整 HTTP 响应字节。
// 在 WorkerPool 线程执行（业务可阻塞），连接 I/O 由 reactor 驱动（2.7）。
std::string serve_http_frame(const HttpHandler& handler, const std::string& frame) {
    HttpRequest request;
    HttpResponse response =
        HttpResponse::json(400, R"({"code":400,"message":"bad request","data":null})");
    {
        MemoryReader reader(frame);
        if (parse_request(reader, request)) {
            try {
                response = handler(request);
            } catch (...) {
                response = HttpResponse::json(
                    500, R"({"code":500,"message":"handler 抛出异常","data":null})");
            }
            echo_request_id(request, response);
        }
    }
    return build_response_bytes(response);
}
} // namespace

std::string_view Request::header(std::string_view name) const {
    const auto it = headers.find(lower(std::string(name)));
    return it == headers.end() ? std::string_view{} : std::string_view(it->second);
}

void Request::set_header(std::string_view name, std::string value) {
    headers[lower(std::string(name))] = std::move(value);
}

Response Response::json(int status, std::string body) {
    return Response{status, std::move(body), {}};
}

Response Response::text(int status, std::string body) {
    return Response{status, std::move(body), {}};
}

struct HttpServer::Impl {
    std::string host;
    std::uint16_t port;
    HttpHandler handler;
    std::unique_ptr<detail::IServerReactor> reactor;
    std::unique_ptr<detail::WsaGuard> wsa;
    std::atomic<bool> running{false};
};

HttpServer::HttpServer(std::string_view host, std::uint16_t port, HttpHandler handler)
    : impl_(std::make_unique<Impl>()) {
    impl_->host = std::string(host);
    impl_->port = port;
    impl_->handler = std::move(handler);
}

HttpServer::~HttpServer() { stop(); }

bool HttpServer::start(std::string* error) {
    auto wsa = std::make_unique<detail::WsaGuard>();
    if (!wsa->ok()) {
        if (error) *error = "网络初始化失败";
        return false;
    }

    socket_t listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd == kInvalidSocket) {
        if (error) *error = "socket 创建失败 (errno=" +
                            std::to_string(detail::last_net_error()) + ")";
        return false;
    }

    int yes = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR,
               reinterpret_cast<const char*>(&yes), sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(impl_->port);
    // 空 host 表示监听所有地址；非空时必须解析成功，否则会静默退化为 0.0.0.0。
    if (!impl_->host.empty() &&
        inet_pton(AF_INET, impl_->host.c_str(), &addr.sin_addr) != 1) {
        if (error) *error = "HTTP 监听地址非法: " + impl_->host;
        detail::close_socket(listen_fd);
        return false;
    }

    if (bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        if (error) *error = "端口绑定失败: " + std::to_string(impl_->port) +
                            " (errno=" + std::to_string(detail::last_net_error()) + ")";
        detail::close_socket(listen_fd);
        return false;
    }
    if (listen(listen_fd, SOMAXCONN) < 0) {
        if (error) *error = "监听失败 (errno=" +
                            std::to_string(detail::last_net_error()) + ")";
        detail::close_socket(listen_fd);
        return false;
    }

    // 事件驱动 reactor（2.7 并发模型标准）：
    //   acceptor 线程只做接入；连接 I/O 由 IOCP/epoll 驱动；
    //   handler 在 WorkerPool 执行；线程数与连接数完全解耦。
    auto handler = impl_->handler;
    impl_->reactor = detail::make_server_reactor(
        detail::make_http_extractor(),
        [handler](const std::string& frame) { return serve_http_frame(handler, frame); },
        std::make_unique<WorkerPool>());

    std::string reactor_error;
    if (!impl_->reactor->attach_socket_listener(listen_fd, &reactor_error)) {
        detail::close_socket(listen_fd);
        if (error) *error = reactor_error;
        return false;
    }
    impl_->reactor->start();

    impl_->wsa = std::move(wsa);
    impl_->running = true;
    log_info("http.server", "监听 " + endpoint() + "（事件驱动 reactor）");
    return true;
}

void HttpServer::wait() {
    // 本平台契约：阻塞等待不用条件变量（winpthread 全局锁竞态，见
    // worker_pool.hpp 说明），以确定性轮询收敛，延迟上限 = 轮询周期。
    while (impl_->running.load(std::memory_order_acquire)) {
        fw::detail::sleep_ms(10);
    }
}

void HttpServer::stop() {
    if (!impl_->running.exchange(false)) return;
    // reactor::stop 幂等：关监听 → 关连接 → 排空完成线程 → 排空 handler 池
    if (impl_->reactor) {
        impl_->reactor->stop();
        impl_->reactor.reset();
    }
    impl_->wsa.reset();
}

std::string HttpServer::endpoint() const {
    return "http://" + impl_->host + ":" + std::to_string(impl_->port);
}

HttpClient::HttpClient(std::string host, std::uint16_t port)
    : host_(std::move(host)), port_(port) {}

HttpClient::~HttpClient() {
    detail::shutdown_client_reactor(reactor_mutex_, reactor_);
}

std::string HttpClient::endpoint() const {
    return "http://" + host_ + ":" + std::to_string(port_);
}

std::shared_ptr<detail::IClientReactor> HttpClient::reactor() {
    std::lock_guard<std::mutex> lock(reactor_mutex_);
    if (!reactor_) reactor_ = detail::make_client_reactor();
    return reactor_;
}

std::shared_ptr<detail::ClientRequest> HttpClient::make_request(
    const std::string& host, std::uint16_t port,
    const Request& request, const CallContext& ctx) {
    std::ostringstream oss;
    oss << request.method << ' ' << request.path << " HTTP/1.1\r\n"
        << "Host: " << host << ':' << port << "\r\n";
    for (const auto& [key, value] : request.headers) {
        oss << key << ": " << value << "\r\n";
    }
    oss << "Content-Length: " << request.body.size() << "\r\n"
        << "Connection: close\r\n\r\n"
        << request.body;

    auto req = std::make_shared<detail::ClientRequest>();
    req->host = host;
    req->port = port;
    req->wire = oss.str();
    req->extractor = detail::make_http_extractor();
    req->deadline = ctx.timeout.count() > 0
                        ? detail::deadline_after_ms(static_cast<long>(ctx.timeout.count()))
                        : detail::deadline_after_ms(detail::kMaxWaitMs);
    req->cancel = ctx.cancel;
    return req;
}

Result<HttpResponse> HttpClient::decode_response(Result<std::string> raw) {
    if (!raw.ok()) return raw.error();
    const auto& text = raw.value();
    const auto header_end = text.find("\r\n\r\n");
    if (header_end == std::string::npos) {
        return make_error(ErrorCode::ProtocolError, "HTTP 响应格式错误");
    }

    std::istringstream status_line(text.substr(0, text.find("\r\n")));
    std::string version;
    int status = 0;
    status_line >> version >> status;

    HttpResponse response;
    response.status = status;
    response.body = text.substr(header_end + 4);

    std::istringstream header_stream(text.substr(text.find("\r\n") + 2,
                                                 header_end - text.find("\r\n") - 2));
    std::string header_line;
    while (std::getline(header_stream, header_line) && !header_line.empty() &&
           header_line != "\r") {
        const auto colon = header_line.find(':');
        if (colon == std::string::npos) continue;
        auto value = header_line.substr(colon + 1);
        const auto start = value.find_first_not_of(" \t");
        const auto end = value.find_last_not_of(" \t\r");
        if (start == std::string::npos) continue;
        response.headers[lower(header_line.substr(0, colon))] =
            value.substr(start, end - start + 1);
    }
    return response;
}

Result<HttpResponse> HttpClient::request(const HttpRequest& request) const {
    return this->request(request, CallContext{});
}

Result<HttpResponse> HttpClient::request(const HttpRequest& request,
                                         const CallContext& ctx) const {
    if (ctx.cancel && ctx.cancel->is_cancelled()) {
        return make_error(ErrorCode::Cancelled, "调用已取消（请求未发出，服务端未执行）");
    }
    // 客户端对象非 const 语义的 reactor 通过可变成员延迟构造。
    auto& self = const_cast<HttpClient&>(*this);
    auto raw = detail::submit_and_wait(self.reactor(), make_request(host_, port_, request, ctx));
    return decode_response(std::move(raw));
}

void HttpClient::send_async(const Request& request, const CallContext& ctx,
                            Done on_done) {
    if (ctx.cancel && ctx.cancel->is_cancelled()) {
        on_done(make_error(ErrorCode::Cancelled, "调用已取消（请求未发出，服务端未执行）"));
        return;
    }
    auto req = make_request(host_, port_, request, ctx);
    auto target = reactor();
    auto submitter = target;
    req->on_complete = [target = std::move(target), on_done = std::move(on_done)](
                           Result<std::string> raw) mutable {
        on_done(decode_response(std::move(raw)));
    };
    submitter->submit(std::move(req));
}

} // namespace fw
