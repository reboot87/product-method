#include "client_reactor.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <map>
#include <utility>
#include <vector>

#include "framework/core/native_thread.hpp"
#include "framework/core/sleep.hpp"
#include "framework/core/spin_lock.hpp"

#ifdef _WIN32
#include <mswsock.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#ifdef __APPLE__
// Darwin 无 epoll：用 kqueue 实现本文件所需的 epoll API 子集。
#include "epoll_shim.hpp"
#else
#include <sys/epoll.h>
#endif
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace fw::detail {

namespace {

constexpr std::size_t kReadChunk = 64u * 1024u;
constexpr std::size_t kWriteChunk = 64u * 1024u;
constexpr long kTickMs = 50;  // 超时/取消巡检周期

SteadyTime default_deadline() {
    return deadline_after_ms(kMaxWaitMs);
}

// 停机时统一收口：即使请求从未进入 I/O 状态也必须回调一次，
// 否则 submit_and_wait 的 Pending::take() 会永久阻塞。
void complete_stopped(const std::shared_ptr<ClientRequest>& req) {
    if (!req || req->done.exchange(true)) return;
    try {
        if (req->on_complete) {
            req->on_complete(make_error(ErrorCode::NetworkError, "客户端 reactor 已停止"));
        }
    } catch (...) {
        // stop() 中逐个收口：一个回调抛异常不得阻断后续请求完成。
    }
    // reactor_keepalive 由 Impl 释放请求后在 stop() 的调用线程自然解除，
    // 不能在 reactor 线程清空——那会让 ClientReactor 析构并 join 当前线程。
}

// 取消/超时在请求进入 I/O 前必须生效：之前 tick() 已完成请求，
// drain 线程不能再把同一请求真正发出去（服务端会执行已取消的操作）。
bool rejected_before_io(const std::shared_ptr<ClientRequest>& req) {
    const bool cancelled = req->cancel && req->cancel->is_cancelled() &&
                           !req->delivered.load(std::memory_order_acquire);
    return req->done.load(std::memory_order_acquire) || cancelled ||
           detail::expired(req->deadline);
}

// reactor 线程内完成请求时，request 的 reactor_keepalive 与 on_complete 捕获
// 的 reactor 强引用不能在该线程析构——否则最后一个引用释放会触发
// ~ClientReactor()->stop()->join(当前线程)，Windows 上死锁、POSIX 上抛异常。
// 先把这两个引用移到 reactor 自己持有的容器，待 stop() 回到调用线程后释放。
struct ReactorRefs {
    void add(const std::shared_ptr<ClientRequest>& req) {
        auto keepalive = std::move(req->reactor_keepalive);
        auto callback = std::make_shared<ClientRequest::Complete>(std::move(req->on_complete));
        std::lock_guard<fw::SpinLock> lock(mu);
        if (keepalive) refs.push_back(std::move(keepalive));
        if (*callback) refs.push_back(std::move(callback));
    }

    void clear() {
        std::lock_guard<fw::SpinLock> lock(mu);
        refs.clear();
    }

    fw::SpinLock mu;
    std::vector<std::shared_ptr<void>> refs;
};

} // namespace

#ifdef _WIN32

// ============================================================================
// Windows 后端：IOCP 完成端口
// ============================================================================

namespace {

constexpr ULONG_PTR kWakeKey = 3;
// 停机令牌基数：实际令牌为 kShutdownKey+1 .. +N，每个 worker 一个。
constexpr ULONG_PTR kShutdownKey = 4;

bool is_shutdown_key(ULONG_PTR key, std::size_t count) {
    return key > kShutdownKey && key <= kShutdownKey + count;
}

std::wstring pipe_path(const std::string& name) {
    if (name.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, name.data(),
                                         static_cast<int>(name.size()), nullptr, 0);
    if (size <= 0) return {};
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, name.data(), static_cast<int>(name.size()),
                        wide.data(), size);
    return L"\\\\.\\pipe\\" + wide;
}

struct Op : OVERLAPPED {
    std::weak_ptr<ClientRequest> req;  // 弱引用：请求完成后到达的完成包安全忽略
    std::unique_ptr<char[]> buffer;
    DWORD length{0};
    bool is_read{false};
};

void close_handle(HANDLE& handle, bool is_pipe) {
    if (handle == INVALID_HANDLE_VALUE) return;
    CancelIoEx(handle, nullptr);
    // SOCKET 必须用 closesocket 释放；只有命名管道是普通文件句柄。
    if (is_pipe) {
        CloseHandle(handle);
    } else {
        closesocket(reinterpret_cast<SOCKET>(handle));
    }
    handle = INVALID_HANDLE_VALUE;
}

} // namespace

struct ClientReactor::Impl {
    HANDLE iocp{nullptr};
    LPFN_CONNECTEX connect_ex{nullptr};
    std::vector<fw::detail::NativeThread> workers;
    std::atomic<bool> running{false};
    // 已提交且尚未被完成线程回收的 Op 数量；停机排空用。
    std::atomic<std::size_t> outstanding_io{0};

    void release_op(Op* op) {
        delete op;
        outstanding_io.fetch_sub(1, std::memory_order_release);
    }

    fw::SpinLock queue_lock;
    std::vector<std::shared_ptr<ClientRequest>> submissions;

    fw::SpinLock requests_lock;
    std::map<std::uint64_t, std::shared_ptr<ClientRequest>> requests;
    ReactorRefs deferred;

    Impl() {
        iocp = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 0);
        GUID guid = WSAID_CONNECTEX;
        DWORD bytes = 0;
        const SOCKET probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (probe != INVALID_SOCKET) {
            WSAIoctl(probe, SIO_GET_EXTENSION_FUNCTION_POINTER,
                     &guid, sizeof(guid), &connect_ex, sizeof(connect_ex),
                     &bytes, nullptr, nullptr);
            closesocket(probe);
        }
    }

    ~Impl() { stop(); }

    void stop() {
        if (!running.exchange(false)) return;

        // 1. 先关闭全部在途请求的句柄：CancelIoEx 触发的完成包必须在 worker
        //    进入排空模式前生成，否则会随 IOCP 关闭被丢弃、泄漏 Op/缓冲区。
        //    通过 io_mutex 与 I/O 提交窗口互斥。
        std::vector<std::shared_ptr<ClientRequest>> outstanding;
        {
            std::lock_guard<fw::SpinLock> lock(requests_lock);
            for (auto& [id, req] : requests) {
                (void)id;
                outstanding.push_back(req);
            }
            requests.clear();
        }
        {
            std::lock_guard<fw::SpinLock> lock(queue_lock);
            for (auto& req : submissions) outstanding.push_back(req);
            submissions.clear();
        }
        for (auto& req : outstanding) {
            std::lock_guard<std::mutex> lock(req->io_mutex);
            HANDLE handle = req->handle.exchange(INVALID_HANDLE_VALUE,
                                                 std::memory_order_acq_rel);
            if (handle != INVALID_HANDLE_VALUE) close_handle(handle, req->is_pipe);
        }

        // 2. 每个完成线程各投递一个独立的令牌：IOCP 不保证哪个线程取到哪个包。
        for (std::size_t i = 0; i < workers.size(); ++i) {
            PostQueuedCompletionStatus(iocp, 0, kShutdownKey + i + 1, nullptr);
        }
        for (auto& worker : workers) {
            if (worker.joinable()) worker.join();
        }
        workers.clear();

        // 3. join 之后不再有线程改动请求状态：统一失败所有请求。
        for (auto& req : outstanding) complete_stopped(req);
        // 已回到调用线程：此时释放 reactor 自引用不会 self-join
        deferred.clear();
        if (iocp != nullptr) {
            CloseHandle(iocp);
            iocp = nullptr;
        }
    }

    void start() {
        if (running.exchange(true)) return;
        constexpr std::size_t count = 2;
        for (std::size_t i = 0; i < count; ++i) {
            auto* self = this;
            workers.emplace_back(fw::detail::NativeThread([self, i] {
                self->worker_loop(i);
            }));
        }
    }

    void submit(const std::shared_ptr<ClientRequest>& req) {
        bool rejected = false;
        {
            std::lock_guard<fw::SpinLock> lock(queue_lock);
            rejected = !running.load(std::memory_order_acquire);
            if (!rejected) submissions.push_back(req);
        }
        if (rejected) {
            complete_stopped(req);
            return;
        }
        PostQueuedCompletionStatus(iocp, 0, kWakeKey, nullptr);
    }

    void drain_submissions() {
        for (;;) {
            std::shared_ptr<ClientRequest> req;
            {
                std::lock_guard<fw::SpinLock> lock(queue_lock);
                if (submissions.empty()) return;
                req = std::move(submissions.back());
                submissions.pop_back();
            }
            if (rejected_before_io(req)) {
                const bool cancelled = req->cancel && req->cancel->is_cancelled() &&
                                       !req->delivered.load(std::memory_order_acquire);
                finish(req, fail_client_result(req,
                           cancelled ? "调用已取消" : "请求超时"));
                continue;
            }
            {
                std::lock_guard<fw::SpinLock> lock(requests_lock);
                requests[req->id] = req;
            }
            begin_request(req);
        }
    }

    void begin_request(const std::shared_ptr<ClientRequest>& req) {
        HANDLE handle = INVALID_HANDLE_VALUE;
        if (req->is_pipe) {
            const std::wstring path = pipe_path(req->path);
            handle = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                 OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
            if (handle == INVALID_HANDLE_VALUE) {
                finish(req, fail_client_result(req, "命名管道连接失败"));
                return;
            }
        } else {
            const SOCKET fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (fd == INVALID_SOCKET) {
                finish(req, fail_client_result(req, "TCP socket 创建失败"));
                return;
            }
            sockaddr_in local{};
            local.sin_family = AF_INET;
            local.sin_addr.s_addr = htonl(INADDR_ANY);
            local.sin_port = 0;
            if (bind(fd, reinterpret_cast<sockaddr*>(&local), sizeof(local)) < 0 ||
                CreateIoCompletionPort(reinterpret_cast<HANDLE>(fd), iocp,
                                       static_cast<ULONG_PTR>(req->id), 0) == nullptr) {
                closesocket(fd);
                finish(req, fail_client_result(req, "TCP 完成端口绑定失败"));
                return;
            }
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_port = htons(req->port);
            if (inet_pton(AF_INET, req->host.c_str(), &addr.sin_addr) != 1) {
                closesocket(fd);
                finish(req, fail_client_result(req, "非法的服务端地址: " + req->host));
                return;
            }
            handle = reinterpret_cast<HANDLE>(fd);
            auto* op = new Op();
            op->req = req;
            bool abandon = false;
            {
                std::lock_guard<std::mutex> lock(req->io_mutex);
                if (req->done.load(std::memory_order_acquire)) {
                    // tick/stop 已在提交前收口：fd 尚未交给请求，自行回收。
                    abandon = true;
                } else {
                    req->handle.store(handle, std::memory_order_release);
                    // 必须在提交 I/O 之前计数：同步完成可能让完成线程先跑到回收路径。
                    outstanding_io.fetch_add(1, std::memory_order_relaxed);
                    if (connect_ex == nullptr ||
                        !connect_ex(fd, reinterpret_cast<sockaddr*>(&addr),
                                    sizeof(addr), nullptr, 0, nullptr, op)) {
                        const int err = WSAGetLastError();
                        if (connect_ex == nullptr || err != ERROR_IO_PENDING) {
                            outstanding_io.fetch_sub(1, std::memory_order_relaxed);
                            req->handle.store(INVALID_HANDLE_VALUE,
                                              std::memory_order_release);
                            abandon = true;
                        }
                    }
                }
            }
            if (abandon) {
                delete op;
                closesocket(fd);
                finish(req, fail_client_result(req, "TCP 连接失败"));
                return;
            }
            return;  // 连接完成后由完成线程继续
        }

        // 命名管道：CreateFileW 返回即已连接（本机同期语义）。
        if (CreateIoCompletionPort(handle, iocp,
                                   static_cast<ULONG_PTR>(req->id), 0) == nullptr) {
            close_handle(handle, true);
            finish(req, fail_client_result(req, "命名管道完成端口绑定失败"));
            return;
        }
        bool abandon = false;
        {
            std::lock_guard<std::mutex> lock(req->io_mutex);
            if (req->done.load(std::memory_order_acquire)) {
                abandon = true;
            } else {
                req->handle.store(handle, std::memory_order_release);
                req->connected.store(true, std::memory_order_release);
            }
        }
        if (abandon) {
            close_handle(handle, true);
            finish(req, fail_client_result(req, "命名管道连接已停止"));
            return;
        }
        post_write(req);
    }

    static std::wstring to_wide(const std::string& text) {
        if (text.empty()) return {};
        const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(),
                                             static_cast<int>(text.size()), nullptr, 0);
        if (size <= 0) return {};
        std::wstring out(static_cast<std::size_t>(size), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                            out.data(), size);
        return out;
    }

    void post_write(const std::shared_ptr<ClientRequest>& req) {
        // 整个「取句柄 → 提交 WSASend/WriteFile」窗口与 finish 的关闭窗口互斥：
        // 否则另一个 worker 的 tick 可在两次 load 之间关闭并让系统复用句柄，
        // I/O 就会落到新连接上。
        std::unique_ptr<Op> op;
        bool switch_to_read = false;
        bool failed = false;
        {
            std::lock_guard<std::mutex> lock(req->io_mutex);
            const HANDLE handle = req->handle.load(std::memory_order_relaxed);
            if (handle == INVALID_HANDLE_VALUE ||
                req->done.load(std::memory_order_acquire)) return;
            if (req->sent >= req->wire.size()) {
                req->delivered.store(true, std::memory_order_release);
                switch_to_read = true;
            } else {
                const std::size_t chunk = std::min(kWriteChunk, req->wire.size() - req->sent);
                op.reset(new Op());
                op->req = req;
                op->length = static_cast<DWORD>(chunk);
                op->buffer.reset(new char[chunk]);
                std::memcpy(op->buffer.get(), req->wire.data() + req->sent, chunk);
                outstanding_io.fetch_add(1, std::memory_order_relaxed);

                BOOL ok = TRUE;
                DWORD err = 0;
                if (req->is_pipe) {
                    ok = WriteFile(handle, op->buffer.get(), op->length,
                                   nullptr, op.get());
                    if (!ok) err = GetLastError();
                } else {
                    WSABUF wsa{op->length, op->buffer.get()};
                    ok = WSASend(reinterpret_cast<SOCKET>(handle), &wsa, 1,
                                 nullptr, 0, op.get(), nullptr) == 0;
                    if (!ok) err = static_cast<DWORD>(WSAGetLastError());
                }
                if (!ok && err != ERROR_IO_PENDING && err != WSA_IO_PENDING) {
                    outstanding_io.fetch_sub(1, std::memory_order_relaxed);
                    failed = true;
                } else {
                    op.release();  // 所有权交给 IOCP，完成时由完成线程回收
                }
            }
        }
        // finish / post_read 都在锁外调用，避免重入 io_mutex。
        if (switch_to_read) {
            post_read(req);
        } else if (failed) {
            finish(req, fail_client_result(
                            req, req->is_pipe ? "管道发送请求失败" : "TCP 发送请求失败"));
        }
    }

    void post_read(const std::shared_ptr<ClientRequest>& req) {
        std::unique_ptr<Op> op;
        bool failed = false;
        {
            std::lock_guard<std::mutex> lock(req->io_mutex);
            const HANDLE handle = req->handle.load(std::memory_order_relaxed);
            if (handle == INVALID_HANDLE_VALUE ||
                req->done.load(std::memory_order_acquire)) return;
            op.reset(new Op());
            op->req = req;
            op->is_read = true;
            op->length = static_cast<DWORD>(kReadChunk);
            op->buffer.reset(new char[kReadChunk]);
            outstanding_io.fetch_add(1, std::memory_order_relaxed);

            BOOL ok = TRUE;
            DWORD err = 0;
            if (req->is_pipe) {
                ok = ReadFile(handle, op->buffer.get(), op->length,
                              nullptr, op.get());
                if (!ok) err = GetLastError();
            } else {
                WSABUF wsa{op->length, op->buffer.get()};
                DWORD flags = 0;
                ok = WSARecv(reinterpret_cast<SOCKET>(handle), &wsa, 1,
                             nullptr, &flags, op.get(), nullptr) == 0;
                if (!ok) err = static_cast<DWORD>(WSAGetLastError());
            }
            if (!ok && err != ERROR_IO_PENDING && err != WSA_IO_PENDING) {
                outstanding_io.fetch_sub(1, std::memory_order_relaxed);
                failed = true;
            } else {
                op.release();
            }
        }
        if (failed) {
            finish(req, fail_client_result(req, "等待响应失败"));
        }
    }

    void on_completion(const std::shared_ptr<ClientRequest>& req, Op* op,
                       const char* data, DWORD bytes, BOOL ok) {
        const bool is_read = op->is_read;
        const bool was_connected = req->connected.load(std::memory_order_acquire);
        std::string chunk;
        if (is_read && bytes > 0) chunk.assign(data, bytes);
        release_op(op);
        if (req->done.load(std::memory_order_acquire) || !ok) {
            finish(req, fail_client_result(req, "请求 I/O 失败"));
            return;
        }
        if (!was_connected) {
            // ConnectEx 完成：setsockopt 也必须在同一关闭窗口内完成，
            // 否则 fd 可能已被另一个 worker 关闭并复用。
            {
                std::lock_guard<std::mutex> lock(req->io_mutex);
                const HANDLE h = req->handle.load(std::memory_order_relaxed);
                if (h == INVALID_HANDLE_VALUE ||
                    req->done.load(std::memory_order_acquire)) return;
                const SOCKET fd = reinterpret_cast<SOCKET>(h);
                // ConnectEx 契约：成功后必须用 SO_UPDATE_CONNECT_CONTEXT 更新
                // socket 上下文，否则 shutdown/getpeername 等后续操作会失败。
                setsockopt(fd, SOL_SOCKET, SO_UPDATE_CONNECT_CONTEXT, nullptr, 0);
                int nodelay = 1;
                setsockopt(fd, IPPROTO_TCP, TCP_NODELAY,
                           reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
                req->connected.store(true, std::memory_order_release);
            }
            post_write(req);
            return;
        }
        if (!is_read) {
            if (bytes == 0) {
                finish(req, fail_client_result(req, "发送请求失败"));
                return;
            }
            req->sent += bytes;
            post_write(req);
            return;
        }
        if (bytes == 0) {
            finish(req, fail_client_result(req, "等待响应失败（对端关闭）"));
            return;
        }
        req->rx_buf.append(chunk);
        drain_frames(req);
    }

    void drain_frames(const std::shared_ptr<ClientRequest>& req) {
        std::string frame;
        bool fatal = false;
        while (!fatal) {
            if (!req->extractor->extract(req->rx_buf, frame, fatal)) break;
            finish(req, Result<std::string>(frame));
            return;
        }
        if (fatal) {
            finish(req, make_error(ErrorCode::ProtocolError, "响应帧格式错误"));
            return;
        }
        post_read(req);
    }

    void tick() {
        std::vector<std::shared_ptr<ClientRequest>> expired;
        {
            std::lock_guard<fw::SpinLock> lock(requests_lock);
            for (auto& [id, req] : requests) {
                (void)id;
                if (req->done.load(std::memory_order_acquire)) continue;
                const bool cancelled = req->cancel && req->cancel->is_cancelled() &&
                                       !req->delivered.load(std::memory_order_acquire);
                if (cancelled || detail::expired(req->deadline)) {
                    expired.push_back(req);
                }
            }
        }
        for (auto& req : expired) {
            {
                // 与 I/O 提交、finish 的关闭共用窗口：不对已复用句柄调用 CancelIoEx。
                std::lock_guard<std::mutex> lock(req->io_mutex);
                const HANDLE handle = req->handle.load(std::memory_order_relaxed);
                if (handle != INVALID_HANDLE_VALUE) CancelIoEx(handle, nullptr);
            }
            const bool is_cancelled = req->cancel && req->cancel->is_cancelled() &&
                                      !req->delivered.load(std::memory_order_acquire);
            finish(req, fail_client_result(req, is_cancelled ? "调用已取消" : "请求超时"));
        }
    }

    void finish(const std::shared_ptr<ClientRequest>& req, Result<std::string> result) {
        if (!req->done.exchange(true)) {
            // 用户回调异常不得穿透 reactor 线程或中断下面的句柄关闭与
            // deferred 摘除（后者缺失会导致 stop() 在 reactor 线程 self-join）。
            try {
                if (req->on_complete) req->on_complete(std::move(result));
            } catch (...) {
            }
        }
        // exchange 保证多线程并发进入 finish 时只有一个线程拿到句柄并关闭；
        // io_mutex 与 I/O 提交窗口互斥，避免关闭/复用与 WSASend/WSARecv 交错。
        HANDLE handle = INVALID_HANDLE_VALUE;
        {
            std::lock_guard<std::mutex> lock(req->io_mutex);
            handle = req->handle.exchange(INVALID_HANDLE_VALUE,
                                          std::memory_order_acq_rel);
            if (handle != INVALID_HANDLE_VALUE) close_handle(handle, req->is_pipe);
        }
        // reactor 线程内不能释放 last reactor 引用，推迟到 stop() 调用线程
        deferred.add(req);
        std::lock_guard<fw::SpinLock> lock(requests_lock);
        requests.erase(req->id);
    }

    void worker_loop(std::size_t index) {
        const ULONG_PTR my_shutdown_key = kShutdownKey + index + 1;
        for (;;) {
            DWORD bytes = 0;
            ULONG_PTR key = 0;
            OVERLAPPED* pov = nullptr;
            const BOOL ok = GetQueuedCompletionStatus(iocp, &bytes, &key, &pov, kTickMs);
            if (is_shutdown_key(key, workers.size())) {
                if (key != my_shutdown_key) {
                    // 属于其他完成线程：原样投回，确保每个线程都能收到自己的令牌。
                    PostQueuedCompletionStatus(iocp, 0, key, nullptr);
                    continue;
                }
                // 自己的令牌：排空残余完成包（含 CancelIoEx 产生的取消包），
                // 回收每个 Op，否则 CloseHandle(iocp) 会丢弃完成包造成泄漏。
                while (outstanding_io.load(std::memory_order_acquire) != 0) {
                    DWORD b = 0;
                    ULONG_PTR k = 0;
                    OVERLAPPED* p = nullptr;
                    GetQueuedCompletionStatus(iocp, &b, &k, &p, 200);
                    if (p != nullptr) {
                        release_op(static_cast<Op*>(p));
                    } else if (is_shutdown_key(k, workers.size()) && k != my_shutdown_key) {
                        PostQueuedCompletionStatus(iocp, 0, k, nullptr);
                    }
                }
                break;
            }
            if (!ok && pov == nullptr) {
                tick();
                continue;
            }
            if (key == kWakeKey) {
                drain_submissions();
                continue;
            }
            auto* op = static_cast<Op*>(pov);
            if (op == nullptr) continue;
            auto req = op->req.lock();
            if (!req) { release_op(op); continue; }  // 请求已完成：迟到完成包仅回收 Op
            on_completion(req, op, op->buffer.get(), bytes, ok);
        }
        tick();
    }
};

#endif // _WIN32

#ifndef _WIN32

// ============================================================================
// POSIX 后端：epoll 水平触发反应器（Darwin 上由 epoll_shim.hpp 映射到 kqueue）
// ============================================================================

namespace {

std::string unix_socket_path(const std::string& name) {
    return "/tmp/" + name + ".sock";
}


} // namespace

struct Conn {
    std::shared_ptr<ClientRequest> req;
    socket_t fd{kInvalidSocket};
};

struct ClientReactor::Impl {
    int epfd{-1};
    int wake_fds[2]{-1, -1};
    fw::detail::NativeThread reactor_thread;
    std::atomic<bool> running{false};

    fw::SpinLock queue_lock;
    std::vector<std::shared_ptr<ClientRequest>> submissions;

    fw::SpinLock conns_lock;
    std::map<socket_t, std::shared_ptr<Conn>> conns;
    ReactorRefs deferred;

    Impl() {
        epfd = epoll_create1(0);
        if (::pipe(wake_fds) == 0) {
            const int flags = fcntl(wake_fds[0], F_GETFL, 0);
            fcntl(wake_fds[0], F_SETFL, flags | O_NONBLOCK);
            // 关键：wake 管道读端必须注册进 epoll，否则 reactor_loop 收不到
            // 提交通知，submissions 永远不被 drain —— 同步调用会永久卡死。
            epoll_event ev{};
            ev.events = EPOLLIN;
            ev.data.fd = wake_fds[0];
            epoll_ctl(epfd, EPOLL_CTL_ADD, wake_fds[0], &ev);
        }
    }

    ~Impl() { stop(); }

    void stop() {
        if (!running.exchange(false)) return;
        const char token = 'x';
        if (wake_fds[1] >= 0) {
            const ssize_t ignored = ::write(wake_fds[1], &token, 1);
            (void)ignored;
        }
        if (reactor_thread.joinable()) reactor_thread.join();
        // join 之后统一收口：排队中未发出的与已建立连接的请求都不能悬空。
        std::vector<std::shared_ptr<ClientRequest>> outstanding;
        {
            std::lock_guard<fw::SpinLock> lock(queue_lock);
            for (auto& req : submissions) outstanding.push_back(req);
            submissions.clear();
        }
        {
            std::lock_guard<fw::SpinLock> lock(conns_lock);
            for (auto& [fd, conn] : conns) {
                (void)fd;
                outstanding.push_back(conn->req);
            }
            conns.clear();
        }
        for (auto& req : outstanding) {
            const socket_t fd = req->fd.exchange(kInvalidSocket, std::memory_order_acq_rel);
            if (fd != kInvalidSocket) close_socket(fd);
            complete_stopped(req);
        }
        // 已回到调用线程：此时释放 reactor 自引用不会 self-join
        deferred.clear();
        if (epfd >= 0) ::close(epfd);
        for (int fd : wake_fds) {
            if (fd >= 0) ::close(fd);
        }
    }

    void start() {
        if (running.exchange(true)) return;
        // 在启动线程（而非 I/O 热路径）设置 SIGPIPE 忽略，避免与 close()/join 竞争。
        ensure_sigpipe_ignored();
        auto* self = this;
        reactor_thread = fw::detail::NativeThread([self] { self->reactor_loop(); });
    }

    void submit(const std::shared_ptr<ClientRequest>& request) {
        bool rejected = false;
        {
            std::lock_guard<fw::SpinLock> lock(queue_lock);
            rejected = !running.load(std::memory_order_acquire);
            if (!rejected) submissions.push_back(request);
        }
        if (rejected) {
            complete_stopped(request);
            return;
        }
        const char token = 'x';
        if (wake_fds[1] >= 0) {
            const ssize_t ignored = ::write(wake_fds[1], &token, 1);
            (void)ignored;
        }
    }

    void drain_submissions() {
        for (;;) {
            if (!running.load(std::memory_order_acquire)) return;
            std::shared_ptr<ClientRequest> req;
            {
                std::lock_guard<fw::SpinLock> lock(queue_lock);
                if (submissions.empty()) return;
                req = std::move(submissions.back());
                submissions.pop_back();
            }
            if (rejected_before_io(req)) {
                const bool cancelled = req->cancel && req->cancel->is_cancelled() &&
                                       !req->delivered.load(std::memory_order_acquire);
                finish(req, fail_client_result(req,
                           cancelled ? "调用已取消" : "请求超时"));
                continue;
            }
            begin_request(req);
        }
    }

    void begin_request(const std::shared_ptr<ClientRequest>& req) {
        const socket_t fd = socket(req->is_pipe ? AF_UNIX : AF_INET, SOCK_STREAM, 0);
        if (fd == kInvalidSocket) {
            finish(req, fail_client_result(req, "socket 创建失败"));
            return;
        }
        const int flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);

        int rc = -1;
        if (req->is_pipe) {
            sockaddr_un addr{};
            addr.sun_family = AF_UNIX;
            const auto path = unix_socket_path(req->path);
            const auto copy_len = std::min(path.size() + 1, sizeof(addr.sun_path));
            std::memcpy(addr.sun_path, path.c_str(), copy_len);
            rc = connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        } else {
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_port = htons(req->port);
            if (inet_pton(AF_INET, req->host.c_str(), &addr.sin_addr) != 1) {
                close_socket(fd);
                finish(req, fail_client_result(req, "非法的服务端地址: " + req->host));
                return;
            }
            rc = connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        }
        if (rc < 0 && errno != EINPROGRESS && errno != EALREADY) {
            close_socket(fd);
            finish(req, fail_client_result(req, "连接服务端失败"));
            return;
        }
        auto conn = std::make_shared<Conn>();
        conn->req = req;
        conn->fd = fd;
        req->fd.store(fd, std::memory_order_release);
        {
            std::lock_guard<fw::SpinLock> lock(conns_lock);
            conns[fd] = conn;
        }
        epoll_event ev{};
        ev.events = EPOLLOUT | EPOLLIN | EPOLLRDHUP;
        ev.data.fd = fd;
        epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev);
        if (rc == 0) {
            req->connected.store(true, std::memory_order_release);
        }
    }

    void finish(const std::shared_ptr<ClientRequest>& req, Result<std::string> result) {
        if (!req->done.exchange(true)) {
            // on_complete 可为空，且用户回调异常不得穿透 reactor 线程或
            // 中断下面的 deferred 摘除（否则 self-join）。
            try {
                if (req->on_complete) req->on_complete(std::move(result));
            } catch (...) {
            }
        }
        // 必须在 conns.erase 销毁 request 之前摘除 reactor 自引用
        deferred.add(req);
        const socket_t fd = req->fd.exchange(kInvalidSocket, std::memory_order_acq_rel);
        if (fd != kInvalidSocket) {
            // 先摘映射再 close：fd 可能被复用给下一个请求的 socket，
            // 晚 erase 会误删新连接映射 → 新请求的 epoll 事件被忽略直到超时。
            {
                std::lock_guard<fw::SpinLock> lock(conns_lock);
                conns.erase(fd);
            }
            epoll_ctl(epfd, EPOLL_CTL_DEL, fd, nullptr);
            close_socket(fd);
        }
    }

    void tick() {
        // 兜底：即使 wake 管道事件因内核调度时序丢失，也定期排空提交队列，
        // 避免请求永远停在 submissions 而无人处理（同步调用永久卡死）。
        drain_submissions();
        std::vector<std::shared_ptr<ClientRequest>> expired;
        {
            std::lock_guard<fw::SpinLock> lock(conns_lock);
            for (auto& [fd, conn] : conns) {
                (void)fd;
                const auto& req = conn->req;
                if (req->done.load(std::memory_order_acquire)) continue;
                const bool cancelled = req->cancel && req->cancel->is_cancelled() &&
                                       !req->delivered.load(std::memory_order_acquire);
                if (cancelled || detail::expired(req->deadline)) expired.push_back(req);
            }
        }
        for (auto& req : expired) {
            const bool is_cancelled = req->cancel && req->cancel->is_cancelled() &&
                                      !req->delivered.load(std::memory_order_acquire);
            finish(req, fail_client_result(req, is_cancelled ? "调用已取消" : "请求超时"));
        }
    }

    void flush_write(const std::shared_ptr<Conn>& conn) {
        const auto& req = conn->req;
        while (req->sent < req->wire.size()) {
            const auto n = ::send(conn->fd, req->wire.data() + req->sent,
                                  req->wire.size() - req->sent,
                                  sigpipe_safe_send_flags());
            if (n > 0) {
                req->sent += static_cast<std::size_t>(n);
                continue;
            }
            if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) return;
            finish(req, fail_client_result(req, "发送请求失败"));
            return;
        }
        req->delivered.store(true, std::memory_order_release);
        epoll_event ev{};
        ev.events = EPOLLIN | EPOLLRDHUP;
        ev.data.fd = conn->fd;
        epoll_ctl(epfd, EPOLL_CTL_MOD, conn->fd, &ev);
    }

    void drain_frames(const std::shared_ptr<Conn>& conn) {
        const auto& req = conn->req;
        char buffer[kReadChunk];
        for (;;) {
            const auto n = ::recv(conn->fd, buffer, sizeof(buffer), 0);
            if (n > 0) {
                req->rx_buf.append(buffer, static_cast<std::size_t>(n));
                continue;
            }
            if (n == 0) break;
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return;
            finish(req, fail_client_result(req, "读取响应失败"));
            return;
        }
        std::string frame;
        bool fatal = false;
        while (!fatal) {
            if (!req->extractor->extract(req->rx_buf, frame, fatal)) break;
            finish(req, Result<std::string>(frame));
            return;
        }
        if (fatal) {
            finish(req, make_error(ErrorCode::ProtocolError, "响应帧格式错误"));
            return;
        }
        finish(req, fail_client_result(req, "等待响应失败（对端关闭）"));
    }

    void reactor_loop() {
        epoll_event events[128];
        while (running.load(std::memory_order_acquire)) {
            const int n = epoll_wait(epfd, events, 128, kTickMs);
            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            for (int i = 0; i < n; ++i) {
                const socket_t fd = events[i].data.fd;
                if (fd == wake_fds[0]) {
                    char drain[64];
                    while (::read(wake_fds[0], drain, sizeof(drain)) > 0) {}
                    drain_submissions();
                    continue;
                }
                std::shared_ptr<Conn> conn;
                {
                    std::lock_guard<fw::SpinLock> lock(conns_lock);
                    const auto it = conns.find(fd);
                    if (it != conns.end()) conn = it->second;
                }
                if (!conn || conn->req->done.load(std::memory_order_acquire)) continue;
                const auto& req = conn->req;
                if (!req->connected.load(std::memory_order_acquire)) {
                    int so_error = 0;
                    socklen_t len = sizeof(so_error);
                    getsockopt(fd, SOL_SOCKET, SO_ERROR,
                               reinterpret_cast<char*>(&so_error), &len);
                    if (so_error != 0) {
                        finish(req, fail_client_result(req, "连接服务端失败"));
                        continue;
                    }
                    req->connected.store(true, std::memory_order_release);
                    if (!req->is_pipe) {
                        int nodelay = 1;
                        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY,
                                   reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
                    }
                }
                if (events[i].events & EPOLLOUT) {
                    flush_write(conn);
                    if (req->done.load(std::memory_order_acquire)) continue;
                }
                if (events[i].events & (EPOLLIN | EPOLLHUP | EPOLLERR)) {
                    drain_frames(conn);
                }
            }
            tick();
        }
        tick();
    }
};

#endif // !_WIN32

// ClientReactor 的构造/析构/submit/stop 依赖平台 Impl；三个平台各有自己的
// WsaGuard/Impl 定义（Windows IOCP / Linux epoll / Darwin kqueue shim），故无条件编译。
ClientReactor::ClientReactor()
    : wsa_(std::make_unique<WsaGuard>()),
      impl_(std::make_unique<Impl>()) {
    impl_->start();
}

ClientReactor::~ClientReactor() { stop(); }

void ClientReactor::submit(std::shared_ptr<ClientRequest> request) {
    if (!request) return;
    if (request->id == 0) request->id = next_request_id();
    if (request->deadline == SteadyTime{}) request->deadline = default_deadline();
    request->reactor_keepalive = shared_from_this();
    impl_->submit(std::move(request));
}

void ClientReactor::stop() { impl_->stop(); }

Result<std::string> submit_and_wait(const std::shared_ptr<IClientReactor>& reactor,
                                    std::shared_ptr<ClientRequest> request) {
    auto pending = std::make_shared<Pending<Result<std::string>>>();
    auto target = pending->fork();
    request->on_complete = [target = std::make_shared<Pending<Result<std::string>>>(
                                std::move(target))](Result<std::string> result) mutable {
        target->set_value(std::move(result));
    };
    reactor->submit(std::move(request));
    return pending->take();
}

} // namespace fw::detail
