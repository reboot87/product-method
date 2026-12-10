#include "framework/net/transport_stdio.hpp"

#include <algorithm>
#include <functional>

#include "framework/core/log.hpp"
#include "framework/net/codec.hpp"
#include "framework/net/envelope.hpp"
#include "socket_util.hpp"

#ifdef _WIN32
#else
#include <cerrno>
#include <poll.h>
#include <unistd.h>
#endif

namespace fw {
namespace {

constexpr std::size_t kMaxFrameSize = 16u * 1024u * 1024u;

detail::SteadyTime deadline_from_context(const CallContext& ctx) {
    return ctx.timeout.count() > 0
               ? detail::deadline_after_ms(static_cast<long>(ctx.timeout.count()))
               : detail::deadline_after_ms(detail::kMaxWaitMs);
}

#ifdef _WIN32

// ---- Windows：父端 overlapped I/O（deadline + CancelIoEx 取消）----

enum class IoOutcome { Moved, Eof, Error };

// 单块 overlapped 传输；返回 moved 字节数，EOF（管道断开）单独标识。
IoOutcome overlapped_chunk(HANDLE handle, HANDLE event, char* buffer, DWORD size,
                           bool is_write, detail::SteadyTime deadline,
                           bool& timed_out, DWORD& moved) {
    OVERLAPPED ov{};
    ov.hEvent = event;
    ResetEvent(event);
    const BOOL ok = is_write
                        ? WriteFile(handle, buffer, size, nullptr, &ov)
                        : ReadFile(handle, buffer, size, nullptr, &ov);
    if (!ok && GetLastError() != ERROR_IO_PENDING) {
        return GetLastError() == ERROR_BROKEN_PIPE ? IoOutcome::Eof : IoOutcome::Error;
    }
    while (!detail::expired(deadline)) {
        const DWORD wait = WaitForSingleObject(
            ov.hEvent, static_cast<DWORD>(detail::remaining_ms(deadline)));
        if (wait == WAIT_OBJECT_0) {
            if (!GetOverlappedResult(handle, &ov, &moved, FALSE)) {
                return GetLastError() == ERROR_BROKEN_PIPE
                           ? IoOutcome::Eof
                           : IoOutcome::Error;
            }
            return IoOutcome::Moved;
        }
        if (wait == WAIT_FAILED) return IoOutcome::Error;
        // WAIT_TIMEOUT：继续等到 deadline（取消由 CancelIoEx 回调唤醒）。
    }
    CancelIoEx(handle, &ov);
    // CancelIoEx 只是请求取消：event 被置位不代表 I/O 已真正收口，
    // 内核仍可能写栈上 ov 的 Internal/InternalHigh。必须等
    // GetOverlappedResult 不再返回 ERROR_IO_PENDING，ov 才能安全出栈。
    DWORD ignored = 0;
    while (!GetOverlappedResult(handle, &ov, &ignored, FALSE) &&
           GetLastError() == ERROR_IO_PENDING) {
        WaitForSingleObject(ov.hEvent, 10);
    }
    timed_out = true;
    return IoOutcome::Error;
}

class WinStdioChannel {
public:
    WinStdioChannel(HANDLE read_handle, HANDLE write_handle)
        : read_(read_handle), write_(write_handle) {
        event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    }
    ~WinStdioChannel() { if (event_ != nullptr) CloseHandle(event_); }

    bool write_all(std::string_view data, detail::SteadyTime deadline,
                   bool& timed_out) {
        std::size_t sent = 0;
        while (sent < data.size()) {
            DWORD moved = 0;
            const auto outcome = overlapped_chunk(
                write_, event_,
                const_cast<char*>(data.data() + sent),
                static_cast<DWORD>(data.size() - sent), true, deadline,
                timed_out, moved);
            if (outcome != IoOutcome::Moved || moved == 0) return false;
            sent += moved;
        }
        return true;
    }

    bool read_exact(char* buffer, std::size_t length, detail::SteadyTime deadline,
                    bool& timed_out, bool& eof) {
        std::size_t received = 0;
        while (received < length) {
            DWORD moved = 0;
            const auto outcome = overlapped_chunk(
                read_, event_, buffer + received,
                static_cast<DWORD>(length - received), false, deadline,
                timed_out, moved);
            if (outcome == IoOutcome::Eof) {
                eof = received == 0;  // 半途 EOF 视作传输错误
                return false;
            }
            if (outcome != IoOutcome::Moved || moved == 0) return false;
            received += moved;
        }
        return true;
    }

    void interrupt() const {
        if (read_ != INVALID_HANDLE_VALUE) CancelIoEx(read_, nullptr);
        if (write_ != INVALID_HANDLE_VALUE) CancelIoEx(write_, nullptr);
        if (event_ != nullptr) SetEvent(event_);
    }

    HANDLE read_handle() const { return read_; }
    HANDLE write_handle() const { return write_; }

private:
    HANDLE read_;
    HANDLE write_;
    HANDLE event_{nullptr};
};

void close_stdio_handle(StdioHandle& handle) noexcept {
    if (handle != kInvalidStdioHandle) {
        CancelIoEx(handle, nullptr);
        CloseHandle(handle);
        handle = kInvalidStdioHandle;
    }
}

// ---- 子进程侧：同步标准流，父端关闭即 EOF 唤醒 ----

bool sync_read_exact(HANDLE handle, char* buffer, DWORD length) {
    DWORD got = 0;
    while (got < length) {
        DWORD read = 0;
        if (!ReadFile(handle, buffer + got, length - got, &read, nullptr) ||
            read == 0) {
            return false;  // EOF / 管道断开
        }
        got += read;
    }
    return true;
}

bool sync_write_all(HANDLE handle, std::string_view data) {
    DWORD sent = 0;
    while (sent < data.size()) {
        DWORD written = 0;
        if (!WriteFile(handle, data.data() + sent,
                       static_cast<DWORD>(data.size() - sent), &written,
                       nullptr) || written == 0) {
            return false;
        }
        sent += written;
    }
    return true;
}

#else // POSIX

// ---- POSIX：poll 切片轮询，deadline 与取消低延迟感知 ----

// poll 单次等待 ≤200ms：保证取消令牌的低延迟感知（同 connect_until 风格）。
bool poll_fd(int fd, short events, detail::SteadyTime deadline,
             const std::function<bool()>& should_abort) {
    while (!detail::expired(deadline)) {
        if (should_abort && should_abort()) return false;
        pollfd pfd{fd, events, 0};
        const long slice = std::min<long>(200, detail::remaining_ms(deadline));
        const int ready = ::poll(&pfd, 1, static_cast<int>(slice));
        if (ready < 0) {
            if (errno == EINTR) continue;  // 信号中断不是就绪：继续等待
            return false;
        }
        if (ready > 0) return true;
        // 到点继续，直到 deadline
    }
    return false;
}

bool posix_write_all(int fd, std::string_view data, detail::SteadyTime deadline,
                     bool& timed_out, const std::function<bool()>& should_abort) {
    // 写 pipe 无法使用 socket 的 MSG_NOSIGNAL 标志，只能靠进程级 SIG_IGN 保证
    // “子进程已死 + 父端写”返回 EPIPE 而不是杀掉父进程。framework/core/signals.hpp
    // 的 ignore_sigpipe() 是这里及 process.cpp 共用的幂等入口。
    detail::ensure_sigpipe_ignored();
    std::size_t sent = 0;
    while (sent < data.size()) {
        if (detail::expired(deadline)) {
            timed_out = true;
            return false;
        }
        if (!poll_fd(fd, POLLOUT, deadline, should_abort)) {
            timed_out = detail::expired(deadline);
            return false;
        }
        const auto n = ::write(fd, data.data() + sent, data.size() - sent);
        if (n <= 0) {
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            return false;  // 子进程已死：SIGPIPE 已被忽略，这里收到 EPIPE 错误码
        }
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

bool posix_read_exact(int fd, char* buffer, std::size_t length,
                      detail::SteadyTime deadline, bool& timed_out, bool& eof,
                      const std::function<bool()>& should_abort) {
    std::size_t received = 0;
    while (received < length) {
        if (detail::expired(deadline)) {
            timed_out = true;
            return false;
        }
        if (!poll_fd(fd, POLLIN, deadline, should_abort)) {
            timed_out = detail::expired(deadline);
            return false;
        }
        const auto n = ::read(fd, buffer + received, length - received);
        if (n == 0) {
            eof = received == 0;  // 半途 EOF 视作传输错误
            return false;
        }
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            return false;
        }
        received += static_cast<std::size_t>(n);
    }
    return true;
}

void close_stdio_handle(StdioHandle& handle) noexcept {
    if (handle != kInvalidStdioHandle) {
        ::close(handle);
        handle = kInvalidStdioHandle;
    }
}

#endif // !_WIN32

} // namespace

// ============ StdioClientTransport ============

StdioClientTransport::StdioClientTransport(StdioHandle stdout_read,
                                           StdioHandle stdin_write,
                                           std::string name)
    : StdioClientTransport(stdout_read, stdin_write, std::move(name), nullptr) {}

StdioClientTransport::StdioClientTransport(StdioHandle stdout_read,
                                           StdioHandle stdin_write,
                                           std::string name,
                                           std::unique_ptr<ChildProcess> process)
    : read_(stdout_read), write_(stdin_write),
      process_(std::move(process)), name_(std::move(name)) {}

StdioClientTransport::~StdioClientTransport() {
    close_channel();
    // process_ 析构：等 5 秒 EOF 退出，兜底 terminate——不留孤儿进程。
}

Result<std::unique_ptr<StdioClientTransport>> StdioClientTransport::spawn(
    const std::string& command_line, std::string name) {
    auto ipc = spawn_stdio_process(command_line);
    if (!ipc.ok()) return ipc.error();
    auto& value = ipc.value();
    // make_unique 无法访问私有构造函数，此处直接 new（静态成员有权访问）
    return std::unique_ptr<StdioClientTransport>(
        new StdioClientTransport(value.stdout_read, value.stdin_write,
                                 std::move(name), std::move(value.process)));
}

void StdioClientTransport::disconnect() { close_channel(); }

void StdioClientTransport::close_channel() noexcept {
    close_stdio_handle(read_);
    close_stdio_handle(write_);
}

Result<Response> StdioClientTransport::send(const Request& request,
                                            const CallContext& ctx) {
    if (ctx.cancel && ctx.cancel->is_cancelled()) {
        return make_error(ErrorCode::Cancelled, "调用已取消（请求未发出，服务端未执行）");
    }

    // 常驻单通道：同一时刻一个在途请求（FRAMEWORK.md 2.11 串行化契约）。
    std::lock_guard<std::mutex> lock(mutex_);
    if (read_ == kInvalidStdioHandle || write_ == kInvalidStdioHandle) {
        return make_error(ErrorCode::NetworkError, "stdio 通道已断开");
    }

    const auto deadline = deadline_from_context(ctx);
    bool timed_out = false;
    bool delivered = false;
    const auto should_abort =
        [cancel = ctx.cancel.get()] { return cancel != nullptr && cancel->is_cancelled(); };
    auto fail = [&](std::string what) {
        if (timed_out) {
            return make_error(ErrorCode::Timeout,
                              delivered ? what + "（超时：任务未在规定时间内完成，"
                                          "请求已送达服务端，结果未知，切勿盲目重试）"
                                        : what + "（超时：请求未送达服务端，可安全重试）");
        }
        if (should_abort()) {
            return make_error(ErrorCode::Cancelled, what + "（已取消，请求未送达服务端）");
        }
        return make_error(ErrorCode::NetworkError, what);
    };

    const LengthPrefixedJsonCodec codec;
    const auto payload = codec.encode_request(request);

#ifdef _WIN32
    WinStdioChannel channel(read_, write_);
    // 取消回调：写请求阶段（送达前）允许 CancelIoEx 中止。
    CancelRegistration hook(
        ctx.cancel, ctx.cancel ? ctx.cancel->on_cancel([&channel] { channel.interrupt(); }) : 0);

    if (!channel.write_all(payload, deadline, timed_out)) {
        return fail("stdio 发送请求失败");
    }
    delivered = true;
    hook.reset();

    char header[4]{};
    bool eof = false;
    if (!channel.read_exact(header, sizeof(header), deadline, timed_out, eof)) {
        if (eof) return make_error(ErrorCode::NetworkError, "子进程通道已断开（子进程可能已退出）");
        return fail("stdio 等待响应失败");
    }
    const auto length =
        LengthPrefixedJsonCodec::payload_length(std::string_view(header, 4));
    if (length == 0 || length > kMaxFrameSize) {
        return make_error(ErrorCode::ProtocolError, "stdio 响应帧长度非法");
    }
    std::string payload_data(length, '\0');
    if (!channel.read_exact(payload_data.data(), length, deadline, timed_out, eof)) {
        if (eof) return make_error(ErrorCode::NetworkError, "子进程通道已断开");
        return fail("stdio 读取响应体失败");
    }
    std::string raw(header, sizeof(header));
    raw.append(payload_data);
    return codec.decode_response(raw);
#else
    constexpr auto never_abort = [] { return false; };  // 等待响应阶段取消无效
    if (!posix_write_all(write_, payload, deadline, timed_out, should_abort)) {
        return fail("stdio 发送请求失败");
    }
    delivered = true;

    char header[4]{};
    bool eof = false;
    if (!posix_read_exact(read_, header, sizeof(header), deadline, timed_out,
                          eof, never_abort)) {
        if (eof) return make_error(ErrorCode::NetworkError, "子进程通道已断开（子进程可能已退出）");
        return fail("stdio 等待响应失败");
    }
    const auto length =
        LengthPrefixedJsonCodec::payload_length(std::string_view(header, 4));
    if (length == 0 || length > kMaxFrameSize) {
        return make_error(ErrorCode::ProtocolError, "stdio 响应帧长度非法");
    }
    std::string payload_data(length, '\0');
    if (!posix_read_exact(read_, payload_data.data(), length, deadline, timed_out,
                          eof, never_abort)) {
        if (eof) return make_error(ErrorCode::NetworkError, "子进程通道已断开");
        return fail("stdio 读取响应体失败");
    }
    std::string raw(header, sizeof(header));
    raw.append(payload_data);
    return codec.decode_response(raw);
#endif
}

// ============ StdioServerTransport ============

StdioServerTransport::StdioServerTransport(RequestHandler handler, std::string name)
    : handler_(std::move(handler)), name_(std::move(name)) {}

StdioServerTransport::~StdioServerTransport() { stop(); }

bool StdioServerTransport::start(std::string* error) {
    (void)error;
    if (running_.exchange(true)) return true;
    auto* self = this;
    loop_ = fw::detail::NativeThread([self] {
        const LengthPrefixedJsonCodec codec;

#ifdef _WIN32
        const HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
        const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
        if (in == INVALID_HANDLE_VALUE || out == INVALID_HANDLE_VALUE) return;
        while (self->running_.load()) {
            char header[4]{};
            if (!sync_read_exact(in, header, sizeof(header))) return;  // EOF 退出
            const auto length = LengthPrefixedJsonCodec::payload_length(
                std::string_view(header, 4));
            if (length == 0 || length > kMaxFrameSize) return;
            std::string payload(length, '\0');
            if (!sync_read_exact(in, payload.data(), length)) return;
            std::string raw(header, sizeof(header));
            raw.append(payload);

            auto request = codec.decode_request(raw);
            Response response = request.ok()
                                    ? [&] {
                                          try {
                                              return self->handler_(request.value());
                                          } catch (...) {
                                              return Response::json(
                                                  500, ApiEnvelope::failure(
                                                           ErrorCode::Internal,
                                                           "handler 抛出异常")
                                                           .to_json()
                                                           .dump());
                                          }
                                      }()
                                    : Response::json(400,
                                                     ApiEnvelope::failure(
                                                         ErrorCode::ProtocolError,
                                                         request.error().message)
                                                         .to_json()
                                                         .dump());
            if (request.ok()) {
                const auto rid = request.value().header("x-request-id");
                if (!rid.empty()) response.headers["x-request-id"] = std::string(rid);
            }
            if (!sync_write_all(out, codec.encode_response(response))) return;
        }
#else
        // poll 切片保证 stop() 响应性；EOF（父端关闭）即退出。
        while (self->running_.load()) {
            char header[4]{};
            // 读帧头：200ms 切片轮询，stop() 后自然退出；EOF 优雅退出
            {
                std::size_t received = 0;
                while (self->running_.load() && received < sizeof(header)) {
                    pollfd pfd{STDIN_FILENO, POLLIN, 0};
                    const int ready = ::poll(&pfd, 1, 200);
                    if (ready == 0) continue;
                    if (ready < 0) {
                        if (errno == EINTR) continue;
                        return;
                    }
                    const auto n = ::read(STDIN_FILENO, header + received,
                                          sizeof(header) - received);
                    if (n == 0) return;  // EOF：父端关闭通道，优雅退出
                    if (n < 0) {
                        if (errno == EINTR) continue;
                        return;
                    }
                    received += static_cast<std::size_t>(n);
                }
                if (received < sizeof(header)) return;
            }
            const auto length = LengthPrefixedJsonCodec::payload_length(
                std::string_view(header, 4));
            if (length == 0 || length > kMaxFrameSize) return;

            // 读帧体
            std::string payload(length, '\0');
            {
                std::size_t received = 0;
                while (self->running_.load() && received < length) {
                    pollfd pfd{STDIN_FILENO, POLLIN, 0};
                    const int ready = ::poll(&pfd, 1, 200);
                    if (ready == 0) continue;
                    if (ready < 0) {
                        if (errno == EINTR) continue;
                        return;
                    }
                    const auto n = ::read(STDIN_FILENO, payload.data() + received,
                                          length - received);
                    if (n == 0) return;
                    if (n < 0) {
                        if (errno == EINTR) continue;
                        return;
                    }
                    received += static_cast<std::size_t>(n);
                }
            }
            if (!self->running_.load()) return;  // 停机时丢弃半帧，不继续解析
            std::string raw(header, sizeof(header));
            raw.append(payload);

            auto request = codec.decode_request(raw);
            Response response;
            if (!request.ok()) {
                response = Response::json(400,
                    ApiEnvelope::failure(ErrorCode::ProtocolError,
                                         request.error().message).to_json().dump());
            } else {
                try {
                    response = self->handler_(request.value());
                } catch (...) {
                    response = Response::json(500,
                        ApiEnvelope::failure(ErrorCode::Internal,
                                             "handler 抛出异常").to_json().dump());
                }
                const auto rid = request.value().header("x-request-id");
                if (!rid.empty()) response.headers["x-request-id"] = std::string(rid);
            }

            // 写响应：阻塞写（小帧），父端断开返回错误退出。
            const auto encoded = codec.encode_response(response);
            std::size_t sent = 0;
            bool write_failed = false;
            while (sent < encoded.size()) {
                const auto n = ::write(STDOUT_FILENO, encoded.data() + sent,
                                       encoded.size() - sent);
                if (n <= 0) {
                    if (n < 0 && errno == EINTR) continue;
                    write_failed = true;
                    break;
                }
                sent += static_cast<std::size_t>(n);
            }
            if (write_failed) return;
        }
#endif
    });
    return true;
}

void StdioServerTransport::stop() {
    if (!running_.exchange(false)) return;
    if (loop_.joinable()) loop_.join();
}

void StdioServerTransport::wait() {
    if (loop_.joinable()) loop_.join();
}

} // namespace fw
