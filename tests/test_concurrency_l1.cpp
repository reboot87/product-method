#include "test_framework.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#include <psapi.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "framework/net/codec.hpp"
#include "framework/net/envelope.hpp"
#include "framework/net/net_backend.hpp"
#include "framework/net/transport.hpp"
#include "framework/net/transport_stdio.hpp"
#include "framework/sdk/api_client.hpp"
// 白盒：L1 用例必须构造 req->on_complete 为空的请求，公共 API 无法做到。
#include "framework/net/net_backend_internal.hpp"

namespace {

using Clock = std::chrono::steady_clock;

template <class Predicate>
bool wait_until(Predicate pred, std::chrono::milliseconds timeout) {
    const auto deadline = Clock::now() + timeout;
    while (!pred()) {
        if (Clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

fw::Response ok_response(const fw::Request&) {
    return fw::Response::json(
        200, fw::ApiEnvelope::success(fw::Json(R"({"l1":true})")).to_json().dump());
}

std::shared_ptr<fw::detail::ClientRequest> make_raw_request(
    const char* host, std::uint16_t port, const char* path, std::chrono::milliseconds deadline) {
    auto req = std::make_shared<fw::detail::ClientRequest>();
    req->host = host;
    req->port = port;
    fw::Request wire;
    wire.method = "GET";
    wire.path = path;
    req->wire = fw::LengthPrefixedJsonCodec{}.encode_request(wire);
    req->extractor = fw::detail::make_length_prefix_extractor();
    req->deadline = fw::detail::deadline_after_ms(static_cast<long>(deadline.count()));
    return req;
}

#ifdef _WIN32
std::size_t private_bytes() {
    PROCESS_MEMORY_COUNTERS counters{};
    if (!::GetProcessMemoryInfo(::GetCurrentProcess(), &counters, sizeof(counters))) return 0;
    return static_cast<std::size_t>(counters.PagefileUsage);
}

DWORD process_handle_count() {
    DWORD count = 0;
    if (!::GetProcessHandleCount(::GetCurrentProcess(), &count)) return 0;
    return count;
}
#endif

} // namespace

// L1-5：用户回调抛异常。
// 未修时异常穿透 reactor 完成线程：POSIX std::thread 直接 terminate；
// Windows NativeThread 存异常、join() 重抛，worker 退出后无人服务后续请求。
// 验收：回退 finish() 的 try/catch → 本用例必失败。
TEST(reactor_callback_exception_does_not_kill_workers) {
    fw::Server server(ok_response);
    ASSERT_TRUE(server.listen("tcp://127.0.0.1:19140", nullptr));

    auto created = fw::ApiClient::from_endpoint("tcp://127.0.0.1:19140", "dev-token");
    ASSERT_TRUE(created.ok());

    constexpr int kThrowing = 4;  // 两个 worker 各投两次：旧代码最多完成 2 次
    std::atomic<int> invoked{0};
    for (int i = 0; i < kThrowing; ++i) {
        created.value()->call_with("GET", "/throw", fw::Json(nullptr), {},
                                   [&invoked](fw::Result<fw::ApiEnvelope>) {
                                       invoked.fetch_add(1, std::memory_order_release);
                                       throw std::runtime_error("callback boom");
                                   });
    }

    const bool all_invoked = wait_until(
        [&] { return invoked.load(std::memory_order_acquire) >= kThrowing; },
        std::chrono::seconds(3));

    bool after_ok = false;
    if (all_invoked) {
        auto after = created.value()->get(
            "/after", fw::CallContext{.timeout = std::chrono::milliseconds(2000),
                                      .cancel = nullptr});
        after_ok = after.ok();
    }

    // 清理必须在断言之前完成：旧代码在 stop()/析构时重抛 worker 异常。
    bool stop_threw = false;
    try {
        created.value().reset();
    } catch (...) {
        stop_threw = true;
    }
    server.stop();

    ASSERT_TRUE(!stop_threw);
    ASSERT_TRUE(all_invoked);
    ASSERT_TRUE(after_ok);
}

// L1-6：on_complete 为空。公共 API 的 call_with 总会包一层非空 lambda，
// 所以要直连 reactor 构造「空回调请求」才能命中 POSIX finish() 的空指针分支。
// 未修时空 std::function 抛 bad_function_call，与 L1-5 同样杀死 worker。
TEST(reactor_empty_completion_does_not_kill_workers) {
    fw::Server server(ok_response);
    ASSERT_TRUE(server.listen("tcp://127.0.0.1:19141", nullptr));

    auto reactor = fw::detail::make_client_reactor();
    ASSERT_TRUE(reactor != nullptr);

    constexpr int kEmpty = 4;
    std::vector<std::shared_ptr<fw::detail::ClientRequest>> requests;
    for (int i = 0; i < kEmpty; ++i) {
        auto req = make_raw_request("127.0.0.1", 19141, "/empty", std::chrono::seconds(5));
        req->on_complete = nullptr;  // 旧代码：直接调用 → bad_function_call
        requests.push_back(req);
        reactor->submit(req);
    }
    const bool all_done = wait_until(
        [&] {
            for (const auto& req : requests) {
                if (!req->done.load(std::memory_order_acquire)) return false;
            }
            return true;
        },
        std::chrono::seconds(3));

    bool probe_done = false;
    if (all_done) {
        std::atomic<bool> signalled{false};
        auto probe = make_raw_request("127.0.0.1", 19141, "/after", std::chrono::seconds(5));
        probe->on_complete = [&signalled](fw::Result<std::string>) {
            signalled.store(true, std::memory_order_release);
        };
        reactor->submit(probe);
        probe_done = wait_until([&] { return signalled.load(std::memory_order_acquire); },
                                std::chrono::seconds(3));
    }

    bool stop_threw = false;
    try {
        reactor->stop();
    } catch (...) {
        stop_threw = true;
    }
    server.stop();

    ASSERT_TRUE(!stop_threw);
    ASSERT_TRUE(all_done);
    ASSERT_TRUE(probe_done);
}

#ifndef _WIN32
// L1-8：父进程 fd 0/1 关闭后再 spawn。旧代码 pipe() 返回 0/1，
// dup2(0,0) 是 no-op，紧跟的 close(0) 关掉子进程 stdin → helper 读到 EOF，
// 请求写端无人接收 → RPC 必失败。回退 move_above_stdio → 本用例必失败。
TEST(spawn_stdio_with_parent_stdio_closed) {
#if defined(__SANITIZE_ADDRESS__)
    // WSL GCC9 ASan runtime 下「关闭 fd 0/1 + fork+exec」会假崩溃/挂死
    // （最小复现程序同样如此，非项目代码缺陷）。非 sanitizer 构建完整覆盖；
    // 回退 fd 重定向修复后本用例在非 sanitizer 构建下精确失败。
    return;
#endif
    ASSERT_TRUE(!test::g_stdio_helper_path.empty());

    const int saved_in = ::dup(STDIN_FILENO);
    const int saved_out = ::dup(STDOUT_FILENO);
    ASSERT_TRUE(saved_in >= 0);
    ASSERT_TRUE(saved_out >= 0);
    struct Restore {
        int in;
        int out;
        ~Restore() {
            ::dup2(in, STDIN_FILENO);
            ::dup2(out, STDOUT_FILENO);
            ::close(in);
            ::close(out);
        }
    } restore{saved_in, saved_out};

    ::signal(SIGPIPE, SIG_IGN);
    ::close(STDIN_FILENO);
    ::close(STDOUT_FILENO);

    auto spawned = fw::StdioClientTransport::spawn(
        "\"" + test::g_stdio_helper_path + "\"", "fd-reassign-child");
    ASSERT_TRUE(spawned.ok());
    fw::ApiClient client(std::move(spawned.value()), "dev-token");
    auto result = client.get("/api/tasks");
    ASSERT_TRUE(result.ok());
    ASSERT_EQ(result.value().at("path").as_string(), std::string("/api/tasks"));
}
#endif

#ifdef _WIN32
// L1-4：在途请求 + stop 的排空。旧代码先 join 再 CancelIoEx，
// CancelIoEx 产生的完成包随 IOCP 关闭被丢弃，每个请求泄漏一个 Op + 64KB 缓冲。
// 400 轮 × 64KB ≈ 25MB；阈值 16MB。回退「先关句柄再 join + 排空」→ 本用例必失败。
TEST(reactor_stop_drains_inflight_io_without_leak) {
    // 修复 4 只动了 native IOCP 的 Op 排空；asio 后端不在本次修复范围。
    if (fw::net_backend() == fw::NetBackend::Asio) return;

    fw::Server server([](const fw::Request&) {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        return ok_response(fw::Request{});
    });
    ASSERT_TRUE(server.listen("tcp://127.0.0.1:19142", nullptr));

    // 预热一轮，排除首次动态库/线程栈的一次性分配。
    {
        auto warm = fw::ApiClient::from_endpoint("tcp://127.0.0.1:19142", "dev-token");
        ASSERT_TRUE(warm.ok());
        auto pending = warm.value()->get_async("/slow");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        warm.value().reset();
    }

    const std::size_t before_bytes = private_bytes();
    const DWORD before_handles = process_handle_count();
    constexpr int kRounds = 400;

    for (int i = 0; i < kRounds; ++i) {
        auto client = fw::ApiClient::from_endpoint("tcp://127.0.0.1:19142", "dev-token");
        if (!client.ok()) break;
        auto pending = client.value()->get_async("/slow");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        client.value().reset();  // 请求仍在途：触发 stop 的完成包排空路径
    }

    const std::size_t after_bytes = private_bytes();
    const DWORD after_handles = process_handle_count();
    server.stop();

    const std::size_t growth = after_bytes > before_bytes ? after_bytes - before_bytes : 0;
    std::cerr << "[L1-4] private bytes growth=" << growth << " bytes, handles "
              << before_handles << " -> " << after_handles << '\n';
    ASSERT_TRUE(growth < 16u * 1024u * 1024u);
    ASSERT_TRUE(after_handles <= before_handles + 64);
}
#endif

#ifndef _WIN32
// L1-9（asio POSIX）：服务端写完响应后不得主动 shutdown(SHUT_WR)。
// 帧由 LengthPrefix 自定界，客户端读到完整帧即自行关闭；服务端保持读方向，
// 由对端 FIN 经 start_read 的 bytes==0 收口。若写完即发 FIN，FIN 与本端
// 仍挂着的读回调、客户端 read/close 交叉，16 线程压测出现 EOF/EPIPE。
// 验收：原始 socket 读满响应帧后保持连接，服务端不应先发 FIN
// （recv 阻塞至超时 = EAGAIN/EWOULDBLOCK，而非立即返回 0）。
TEST(asio_server_keeps_write_side_open_after_response) {
    if (fw::net_backend() != fw::NetBackend::Asio) return;

    fw::Server server(ok_response);
    ASSERT_TRUE(server.listen("tcp://127.0.0.1:19143", nullptr));

    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    ASSERT_TRUE(fd >= 0);
    struct FdGuard {
        int fd;
        ~FdGuard() { ::close(fd); }
    } guard{fd};

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(19143);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ASSERT_TRUE(::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);

    fw::Request request;
    request.method = "GET";
    request.path = "/no-fin";
    const std::string wire = fw::LengthPrefixedJsonCodec{}.encode_request(request);
    ASSERT_TRUE(::send(fd, wire.data(), wire.size(), 0) ==
                static_cast<ssize_t>(wire.size()));

    // 读满一帧响应，但不关闭客户端连接——这样才能观察服务端是否先发 FIN。
    std::string buffer;
    char chunk[4096];
    bool got_frame = false;
    const auto deadline = Clock::now() + std::chrono::seconds(3);
    while (Clock::now() < deadline) {
        const ssize_t n = ::recv(fd, chunk, sizeof(chunk), 0);
        ASSERT_TRUE(n > 0);
        buffer.append(chunk, static_cast<std::size_t>(n));
        const auto frame = fw::LengthPrefixedJsonCodec::take_frame(buffer);
        if (frame.complete) {
            ASSERT_TRUE(frame.error.empty());
            got_frame = true;
            break;
        }
    }
    ASSERT_TRUE(got_frame);

    // 500ms 收不到任何字节且无 FIN：recv 超时（-1 / EAGAIN）。
    // 修复前此刻服务端已 shutdown(SHUT_WR)，recv 立即返回 0（对端 FIN）。
    timeval timeout{0, 500000};
    ASSERT_TRUE(::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout,
                             sizeof(timeout)) == 0);
    const ssize_t probe = ::recv(fd, chunk, sizeof(chunk), 0);
    server.stop();
    ASSERT_TRUE(probe < 0);
    ASSERT_TRUE(errno == EAGAIN || errno == EWOULDBLOCK);
}
#endif
