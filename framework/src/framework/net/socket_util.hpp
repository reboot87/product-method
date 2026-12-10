#pragma once

// 内部实现细节：跨平台 socket 工具。不对外暴露。
#include "framework/core/signals.hpp"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using socket_t = SOCKET;
constexpr socket_t kInvalidSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
using socket_t = int;
constexpr socket_t kInvalidSocket = -1;
#endif

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <mutex>
#include <string>
#include <string_view>

namespace fw::detail {

// 库级 SIGPIPE 防护：这两个函数只依赖 framework/core，不引入网络层其他依赖。
// 调用方即便忘记在入口 ignore_sigpipe()：
//   * Linux：send() 带 MSG_NOSIGNAL，单次写不会发 SIGPIPE；
//   * macOS/BSD：无 MSG_NOSIGNAL，靠 ensure_sigpipe_ignored() 的进程级 SIG_IGN 兜底。
// Windows 无此信号，全部为空操作。
inline void ensure_sigpipe_ignored() noexcept {
#ifndef _WIN32
    fw::ignore_sigpipe();
#endif
}

inline int sigpipe_safe_send_flags() noexcept {
#if defined(__linux__) && defined(MSG_NOSIGNAL)
    return MSG_NOSIGNAL;
#else
    return 0;
#endif
}

inline void close_socket(socket_t fd) noexcept {
#ifdef _WIN32
    closesocket(fd);
#else
    close(fd);
#endif
}

// 半关闭/双向中断：唤醒阻塞中的 recv/send/connect，不释放句柄。
inline void shutdown_socket(socket_t fd) noexcept {
#ifdef _WIN32
    shutdown(fd, SD_BOTH);
#else
    shutdown(fd, SHUT_RDWR);
#endif
}

// 只关闭写方向：发出有序 FIN，读方向保持开放等对端收尾。
// Windows 上直接 closesocket 且有 pending 读会触发 abortive close，
// 对端会收到 WSAECONNRESET 而不是正常 EOF。
inline void shutdown_write_socket(socket_t fd) noexcept {
#ifdef _WIN32
    shutdown(fd, SD_SEND);
#else
    shutdown(fd, SHUT_WR);
#endif
}

// 最近一次网络系统调用的错误码，用于失败信息定位
inline int last_net_error() noexcept {
#ifdef _WIN32
    return WSAGetLastError();
#else
    return errno;
#endif
}

// Winsock 需要显式初始化；POSIX 下是空操作。
// 用 RAII 保证每个初始化都配对 cleanup。
class WsaGuard {
public:
    WsaGuard() noexcept {
#ifdef _WIN32
        WSADATA wsa{};
        ok_ = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
#endif
    }
    ~WsaGuard() {
#ifdef _WIN32
        if (ok_) WSACleanup();
#endif
    }
    WsaGuard(const WsaGuard&) = delete;
    WsaGuard& operator=(const WsaGuard&) = delete;

    bool ok() const noexcept { return ok_; }

private:
    bool ok_{true};
};

// ============ 截止时间工具（FRAMEWORK.md 4.5） ============
using SteadyTime = std::chrono::steady_clock::time_point;

// 单次系统调用等待的毫秒上限：wait 系统调用不接受无限值，
// 到达上限后循环会重新计算剩余时间并继续，语义仍由 deadline 决定。
constexpr long kMaxWaitMs = 86'400'000L;  // 24h

inline SteadyTime deadline_after_ms(long milliseconds) {
    return std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
}

inline bool expired(SteadyTime deadline) noexcept {
    return std::chrono::steady_clock::now() >= deadline;
}

inline long remaining_ms(SteadyTime deadline) noexcept {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline -
                                                                            std::chrono::steady_clock::now());
    const long ms = left.count() <= 0 ? 0 : static_cast<long>(left.count());
    return ms < kMaxWaitMs ? ms : kMaxWaitMs;
}

// SO_RCVTIMEO / SO_SNDTIMEO（毫秒）。0 表示恢复纯阻塞。
inline void set_socket_timeout(socket_t fd, long ms) noexcept {
    if (ms < 0) ms = 0;
#ifdef _WIN32
    const DWORD timeout = static_cast<DWORD>(ms);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO,
               reinterpret_cast<const char*>(&timeout), sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO,
               reinterpret_cast<const char*>(&timeout), sizeof(timeout));
#else
    const timeval tv{ms / 1000, static_cast<suseconds_t>((ms % 1000) * 1000)};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
}

// 非阻塞 connect + 可中断等待：总耗时受 deadline 约束，poll 周期唤醒检查取消。
// 返回 false 时 timed_out 区分“超时”与“连接被拒/网络不可达”；
// should_abort() 为 true 时同样返回 false，由调用方映射为取消。
template <typename ShouldAbort>
inline bool connect_until(socket_t fd, const sockaddr* addr, socklen_t addr_len,
                          SteadyTime deadline, bool& timed_out, ShouldAbort&& should_abort) {
    timed_out = false;

#ifdef _WIN32
    unsigned long nonblock = 1;
    ioctlsocket(fd, static_cast<int>(FIONBIO), &nonblock);
    const int connect_rc = connect(fd, addr, addr_len);
    if (connect_rc == 0) {
        nonblock = 0;
        ioctlsocket(fd, static_cast<int>(FIONBIO), &nonblock);
        return true;
    }
    if (last_net_error() != WSAEWOULDBLOCK) return false;
    const int select_width = 0;  // Windows 忽略该参数
#else
    const int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    const int connect_rc = connect(fd, addr, addr_len);
    if (connect_rc == 0) {
        fcntl(fd, F_SETFL, flags);
        return true;
    }
    if (errno != EINPROGRESS) return false;
    const int select_width = static_cast<int>(fd) + 1;
#endif

    while (!expired(deadline)) {
        if (should_abort()) return false;
        fd_set write_set;
        fd_set error_set;
        FD_ZERO(&write_set);
        FD_ZERO(&error_set);
        FD_SET(fd, &write_set);
        FD_SET(fd, &error_set);
        // 单次等待不超过 200ms：保证取消请求的低延迟感知。
        const long ms = std::min<long>(remaining_ms(deadline), 200);
        const long usec = (ms % 1000) * 1000;
        // timeval::tv_usec 在 macOS 为 int、Linux 为 long；用 decltype
        // 显式窄化，避免初始化列表的 -Wc++11-narrowing（Clang 视为 error）。
        timeval tv{static_cast<decltype(tv.tv_sec)>(ms / 1000),
                   static_cast<decltype(tv.tv_usec)>(usec)};
        const int ready = select(select_width, nullptr, &write_set, &error_set, &tv);
        if (ready == 0) continue;
        if (ready < 0) {
#ifdef _WIN32
            return false;
#else
            if (errno == EINTR) continue;
            return false;
#endif
        }
        int so_error = 0;
        socklen_t so_len = sizeof(so_error);
        getsockopt(fd, SOL_SOCKET, SO_ERROR,
                   reinterpret_cast<char*>(&so_error), &so_len);
#ifdef _WIN32
        unsigned long block = 0;
        ioctlsocket(fd, static_cast<int>(FIONBIO), &block);
#else
        fcntl(fd, F_SETFL, flags);
#endif
        return so_error == 0;
    }
    timed_out = true;
    return false;
}

// 长连接会话用：按 host:port 同步建连，超时上界固定。
// 失败时关闭句柄并返回 false，错误信息写入 error。
inline socket_t connect_socket(const std::string& host, std::uint16_t port,
                               std::string* error) {
    const socket_t fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == kInvalidSocket) {
        if (error) *error = "socket 创建失败 (errno=" + std::to_string(last_net_error()) + ")";
        return kInvalidSocket;
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
        if (error) *error = "无法解析地址: " + host;
        close_socket(fd);
        return kInvalidSocket;
    }
    bool timed_out = false;
    const bool ok = connect_until(fd, reinterpret_cast<const sockaddr*>(&addr),
                                  sizeof(addr), deadline_after_ms(3000), timed_out,
                                  [] { return false; });
    if (!ok) {
        if (error) {
            *error = timed_out ? "连接超时: " + host + ":" + std::to_string(port)
                               : "连接失败: " + host + ":" + std::to_string(port);
        }
        close_socket(fd);
        return kInvalidSocket;
    }
    return fd;
}

// ============ 客户端 I/O：完成/就绪驱动（FRAMEWORK.md 2.7 并发模型标准） ============
//   Windows：overlapped WSARecv/WSASend + 事件等待——数据到达内核主动
//     完成并唤醒，deadline 到点 CancelIoEx 中止在途请求；
//     取消回调（GuardedSocket::interrupt 的 CancelIoEx）可立即唤醒等待。
//   POSIX：非阻塞 + poll(fd, 1)——阻塞至该 fd 就绪才发起 recv/send；
//     单请求单 fd 没有"多路"可复用，故不用 epoll；200ms 切片仅是
//     deadline/取消响应上限，不是每 200ms 探测一次的忙等。
// 两者都不再使用 SO_RCVTIMEO 轮询阻塞读。
//
// 语义契约（与 4.5 一致）：
//   * deadline 覆盖整个收/发过程，到点 timed_out=true；
//   * should_abort() 为 true 时立即返回 false（调用方映射为取消）。

#ifdef _WIN32
namespace overlapped_detail {

// RAII 事件句柄
struct EventGuard {
    HANDLE handle{nullptr};
    EventGuard() { handle = CreateEventW(nullptr, TRUE, FALSE, nullptr); }
    ~EventGuard() {
        if (handle != nullptr) CloseHandle(handle);
    }
    EventGuard(const EventGuard&) = delete;
    EventGuard& operator=(const EventGuard&) = delete;
};

// 等待单个 overlapped 完成；到点 CancelIoEx 中止。false = 失败/超时。
inline bool wait_overlapped(socket_t fd, OVERLAPPED& ov, SteadyTime deadline,
                            bool& timed_out) {
    while (!expired(deadline)) {
        const DWORD wait = WaitForSingleObject(
            ov.hEvent, static_cast<DWORD>(remaining_ms(deadline)));
        if (wait == WAIT_OBJECT_0) return true;
        if (wait == WAIT_FAILED) return false;
        // WAIT_TIMEOUT：继续等待，总时长由 deadline 控制
    }
    CancelIoEx(reinterpret_cast<HANDLE>(fd), &ov);
    WaitForSingleObject(ov.hEvent, 1000);  // 等中止收敛，防句柄竞态
    timed_out = true;
    return false;
}

} // namespace overlapped_detail
#endif

// 截止时间内的精确读。false 时 timed_out 区分“超时”与“对端关闭/错误”；
// should_abort() 为 true 时立即返回 false（调用方映射为取消）。
//
// received_out（可选）报告已接收的字节数。
// 为什么需要它：返回 false 时，已经从内核搬到用户缓冲区的那些字节
// **不会自动退回 socket 缓冲区**——不报告出来就等于丢数据。
// 调用方若要重试，必须知道自己已经收到了多少，才能接着往后读。
template <typename ShouldAbort>
inline bool recv_exact_until(socket_t fd, char* buffer, std::size_t length,
                             SteadyTime deadline, bool& timed_out,
                             ShouldAbort&& should_abort,
                             std::size_t* received_out = nullptr) {
    timed_out = false;
    std::size_t received = 0;
    // 任何返回路径都要报告已收字节数。
    struct ReceivedGuard {
        std::size_t& value;
        std::size_t* out;
        ~ReceivedGuard() {
            if (out != nullptr) *out = value;
        }
    } received_guard{received, received_out};

#ifdef _WIN32
    overlapped_detail::EventGuard event;
    if (event.handle == nullptr) return false;
    while (received < length) {
        if (expired(deadline)) {
            timed_out = true;
            return false;
        }
        if (should_abort()) return false;

        OVERLAPPED ov{};
        ov.hEvent = event.handle;
        ResetEvent(event.handle);
        WSABUF wsa{static_cast<ULONG>(length - received), buffer + received};
        DWORD flags = 0;
        const int rc = WSARecv(fd, &wsa, 1, nullptr, &flags, &ov, nullptr);
        if (rc == 0) {
            // 同步完成：数据已落在缓冲区，完成事件**不会**被置信号。
            // 不能去等事件——MinGW 的 ws2_32 在这点上与 MSVC 不同，
            // 等事件会白等满整个 deadline，表现为「消息永远收不到」。
            // 直接取已传输字节数。
            DWORD bytes = 0;
            if (!GetOverlappedResult(reinterpret_cast<HANDLE>(fd), &ov, &bytes, FALSE)) {
                return false;
            }
            if (bytes == 0) return false;  // 对端关闭
            received += bytes;
            continue;
        }
        if (WSAGetLastError() != WSA_IO_PENDING) {
            return false;
        }
        if (!overlapped_detail::wait_overlapped(fd, ov, deadline, timed_out)) {
            return false;
        }
        DWORD bytes = 0;
        if (!GetOverlappedResult(reinterpret_cast<HANDLE>(fd), &ov, &bytes, FALSE)) {
            return false;  // 对端关闭/错误/被取消唤醒
        }
        if (bytes == 0) return false;  // 对端关闭
        received += bytes;
    }
    return true;
#else
    // 非阻塞 + poll：数据就绪才 recv（就绪驱动）。socket 每次调用独立
    // 创建，保持非阻塞态直至关闭即可。
    const int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    while (received < length) {
        if (expired(deadline)) {
            timed_out = true;
            return false;
        }
        if (should_abort()) return false;

        pollfd pfd{fd, POLLIN, 0};
        const long ms = std::min<long>(remaining_ms(deadline), 200);
        const int ready = ::poll(&pfd, 1, static_cast<int>(ms));
        if (ready == 0) continue;  // 未就绪，deadline 到点由循环头判定
        if (ready < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (pfd.revents & (POLLERR | POLLNVAL)) return false;
        if (!(pfd.revents & (POLLIN | POLLHUP))) continue;

        const auto n = recv(fd, buffer + received, length - received, 0);
        if (n > 0) {
            received += static_cast<std::size_t>(n);
            continue;
        }
        if (n == 0) return false;  // 对端关闭
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
        return false;
    }
    return true;
#endif
}

// 截止时间内的全量写。false 时 timed_out 区分“超时”与“错误”。
template <typename ShouldAbort>
inline bool send_all_until(socket_t fd, std::string_view data,
                           SteadyTime deadline, bool& timed_out,
                           ShouldAbort&& should_abort) {
    ensure_sigpipe_ignored();
    timed_out = false;
    std::size_t sent = 0;

#ifdef _WIN32
    overlapped_detail::EventGuard event;
    if (event.handle == nullptr) return false;
    while (sent < data.size()) {
        if (expired(deadline)) {
            timed_out = true;
            return false;
        }
        if (should_abort()) return false;

        OVERLAPPED ov{};
        ov.hEvent = event.handle;
        ResetEvent(event.handle);
        WSABUF wsa{static_cast<ULONG>(data.size() - sent),
                   const_cast<char*>(data.data() + sent)};
        if (WSASend(fd, &wsa, 1, nullptr, 0, &ov, nullptr) != 0 &&
            WSAGetLastError() != WSA_IO_PENDING) {
            return false;
        }
        if (!overlapped_detail::wait_overlapped(fd, ov, deadline, timed_out)) {
            return false;
        }
        DWORD bytes = 0;
        if (!GetOverlappedResult(reinterpret_cast<HANDLE>(fd), &ov, &bytes, FALSE)) {
            return false;
        }
        if (bytes == 0) return false;
        sent += bytes;
    }
    return true;
#else
    const int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    while (sent < data.size()) {
        if (expired(deadline)) {
            timed_out = true;
            return false;
        }
        if (should_abort()) return false;

        pollfd pfd{fd, POLLOUT, 0};
        const long ms = std::min<long>(remaining_ms(deadline), 200);
        const int ready = ::poll(&pfd, 1, static_cast<int>(ms));
        if (ready == 0) continue;
        if (ready < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (pfd.revents & (POLLERR | POLLNVAL)) return false;
        if (!(pfd.revents & POLLOUT)) continue;

        const auto n = send(fd, data.data() + sent, data.size() - sent,
                            sigpipe_safe_send_flags());
        if (n > 0) {
            sent += static_cast<std::size_t>(n);
            continue;
        }
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
        return false;
    }
    return true;
#endif
}

inline bool send_all(socket_t fd, std::string_view data) noexcept {
    ensure_sigpipe_ignored();
    std::size_t sent = 0;
    while (sent < data.size()) {
#ifdef _WIN32
        const int n = send(fd, data.data() + sent,
                           static_cast<int>(data.size() - sent), 0);
#else
        const auto n = send(fd, data.data() + sent, data.size() - sent,
                            sigpipe_safe_send_flags());
#endif
        if (n <= 0) return false;
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

inline bool recv_exact(socket_t fd, char* buffer, std::size_t length) noexcept {
    std::size_t received = 0;
    while (received < length) {
#ifdef _WIN32
        const int n = recv(fd, buffer + received,
                           static_cast<int>(length - received), 0);
#else
        const auto n = recv(fd, buffer + received, length - received, 0);
#endif
        if (n <= 0) return false;
        received += static_cast<std::size_t>(n);
    }
    return true;
}

// 一次recv可能只拿到部分数据，循环读到对端关闭为止。
inline bool recv_until_close(socket_t fd, std::string& out) noexcept {
    char buffer[4096];
    while (true) {
#ifdef _WIN32
        const int n = recv(fd, buffer, sizeof(buffer), 0);
#else
        const auto n = recv(fd, buffer, sizeof(buffer), 0);
#endif
        if (n <= 0) return true;
        out.append(buffer, static_cast<std::size_t>(n));
    }
}

// ============ 跨线程可中断的 socket 所有权 ============
//   * I/O 线程独占 close()；fd() 供 I/O 线程使用；
//   * 其他线程调用 interrupt() 唤醒阻塞中的 recv/send/connect（shutdown），
//     绝不会误关句柄（close 与 interrupt 互斥，杜绝 fd 复用竞态）。
class GuardedSocket {
public:
    GuardedSocket() = default;
    explicit GuardedSocket(socket_t fd) : fd_(fd) {}
    ~GuardedSocket() { close(); }

    GuardedSocket(const GuardedSocket&) = delete;
    GuardedSocket& operator=(const GuardedSocket&) = delete;

    socket_t fd() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return fd_;
    }

    bool valid() const { return fd() != kInvalidSocket; }

    // 任意线程调用：唤醒阻塞 I/O，句柄仍由 I/O 线程关闭。
    // Windows 用 CancelIoEx 中止在途的阻塞读写（shutdown 在本机实测
    // 无法唤醒另一线程阻塞中的 recv）；POSIX 用 shutdown 唤醒。
    void interrupt() const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (fd_ != kInvalidSocket) {
#ifdef _WIN32
            CancelIoEx(reinterpret_cast<HANDLE>(fd_), nullptr);
#endif
            shutdown_socket(fd_);
        }
    }

    void close() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (fd_ != kInvalidSocket) {
            close_socket(fd_);
            fd_ = kInvalidSocket;
        }
    }

private:
    mutable std::mutex mutex_;
    socket_t fd_{kInvalidSocket};
};

} // namespace fw::detail
