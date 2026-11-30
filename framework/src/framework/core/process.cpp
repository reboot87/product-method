#include "framework/core/process.hpp"

#include <atomic>
#include <chrono>
#include <cctype>
#include <csignal>
#include <cstring>
#include <mutex>
#include <vector>

#ifdef _WIN32
#include <sstream>
#else
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cstdlib>
#include <memory>
#endif

namespace fw {
namespace {

std::atomic<unsigned> g_spawn_counter{0};

// SIGPIPE 会让"子进程已死 + 父端写"直接杀掉父进程——RPC 框架里
// 必须转为 EPIPE 错误返回（FRAMEWORK.md 2.11）。
void ignore_sigpipe_once() {
#ifndef _WIN32
    static std::once_flag flag;
    std::call_once(flag, [] { std::signal(SIGPIPE, SIG_IGN); });
#endif
}

} // namespace

#ifdef _WIN32

ChildProcess::ChildProcess() = default;

ChildProcess::~ChildProcess() {
    if (handle_ != nullptr) {
        if (!wait_for(5000)) terminate();
        CloseHandle(handle_);
    }
}

bool ChildProcess::running() const {
    if (handle_ == nullptr) return false;
    return WaitForSingleObject(handle_, 0) == WAIT_TIMEOUT;
}

bool ChildProcess::wait_for(int ms) {
    if (handle_ == nullptr) return true;
    const DWORD wait = WaitForSingleObject(
        handle_, ms < 0 ? INFINITE : static_cast<DWORD>(ms));
    return wait == WAIT_OBJECT_0;
}

void ChildProcess::terminate() {
    if (handle_ != nullptr && running()) {
        TerminateProcess(handle_, 1);
        WaitForSingleObject(handle_, INFINITE);
    }
}

Result<ProcessIpc> spawn_stdio_process(const std::string& command_line) {
    ignore_sigpipe_once();
    const unsigned seq = g_spawn_counter.fetch_add(1);
    const auto unique = [&seq](const wchar_t* tag) {
        return L"\\\\.\\pipe\\fw-stdio-" + std::to_wstring(GetCurrentProcessId()) +
               L"-" + std::to_wstring(seq) + tag;
    };

    // 两条管道：父端 overlapped（deadline + CancelIoEx 用），
    // 子端同步句柄（子进程用普通 ReadFile/WriteFile 即可）。
    const HANDLE in_server = CreateNamedPipeW(
        unique(L"-in").c_str(), PIPE_ACCESS_OUTBOUND | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE, 1, 64 * 1024, 64 * 1024, 0, nullptr);
    if (in_server == INVALID_HANDLE_VALUE) {
        return make_error(ErrorCode::Internal, "创建子进程输入管道失败");
    }
    const HANDLE out_server = CreateNamedPipeW(
        unique(L"-out").c_str(), PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE, 1, 64 * 1024, 64 * 1024, 0, nullptr);
    if (out_server == INVALID_HANDLE_VALUE) {
        CloseHandle(in_server);
        return make_error(ErrorCode::Internal, "创建子进程输出管道失败");
    }

    SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    const HANDLE in_client = CreateFileW(
        unique(L"-in").c_str(), GENERIC_READ, 0, &inheritable,
        OPEN_EXISTING, 0, nullptr);
    if (in_client == INVALID_HANDLE_VALUE) {
        CloseHandle(in_server);
        CloseHandle(out_server);
        return make_error(ErrorCode::Internal, "连接子进程输入管道失败");
    }
    const HANDLE out_client = CreateFileW(
        unique(L"-out").c_str(), GENERIC_WRITE, 0, &inheritable,
        OPEN_EXISTING, 0, nullptr);
    if (out_client == INVALID_HANDLE_VALUE) {
        CloseHandle(in_server);
        CloseHandle(out_server);
        CloseHandle(in_client);
        return make_error(ErrorCode::Internal, "连接子进程输出管道失败");
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in_client;
    si.hStdOutput = out_client;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);

    const int wide_len = MultiByteToWideChar(
        CP_UTF8, 0, command_line.c_str(), -1, nullptr, 0);
    if (wide_len <= 0) {
        CloseHandle(in_server);
        CloseHandle(out_server);
        CloseHandle(in_client);
        CloseHandle(out_client);
        return make_error(ErrorCode::InvalidArgument, "命令行编码错误");
    }
    std::wstring cmdline(static_cast<std::size_t>(wide_len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, command_line.c_str(), -1, cmdline.data(), wide_len);

    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(nullptr, cmdline.data(), nullptr, nullptr, TRUE,
                                   0, nullptr, nullptr, &si, &pi);
    // 子进程句柄已复制（继承），父端副本立即关闭
    CloseHandle(in_client);
    CloseHandle(out_client);
    if (!ok) {
        CloseHandle(in_server);
        CloseHandle(out_server);
        return make_error(ErrorCode::Internal,
                          "拉起子进程失败 (GetLastError=" +
                          std::to_string(GetLastError()) + "): " + command_line);
    }
    CloseHandle(pi.hThread);

    ProcessIpc ipc;
    ipc.stdin_write = in_server;
    ipc.stdout_read = out_server;
    ipc.process = std::make_unique<ChildProcess>();
    ipc.process->handle_ = pi.hProcess;
    return ipc;
}

#else // POSIX

ChildProcess::ChildProcess() = default;

ChildProcess::~ChildProcess() {
    if (pid_ > 0) {
        if (!wait_for(5000)) terminate();
    }
}

bool ChildProcess::running() const {
    if (pid_ <= 0) return false;
    return ::waitpid(pid_, nullptr, WNOHANG) == 0;
}

bool ChildProcess::wait_for(int ms) {
    if (pid_ <= 0) return true;
    // poll 切片轮询 waitpid(WNOHANG)，支持带时限等待且不阻塞过久。
    const int slices = ms < 0 ? -1 : (ms + 99) / 100;
    for (int i = 0; i < slices || ms < 0; ++i) {
        if (::waitpid(pid_, nullptr, WNOHANG) == pid_) {
            // 已回收：必须清空 pid_，否则析构时会二次 wait 失败，
            // 误入 terminate() → wait_for(-1) 永久等待（进程无法退出）。
            pid_ = -1;
            return true;
        }
        if (ms >= 0 && i == slices - 1) return false;
        ::usleep(100 * 1000);
    }
    return false;
}

void ChildProcess::terminate() {
    if (pid_ > 0) {
        ::kill(pid_, SIGTERM);
        wait_for(-1);
    }
}

namespace {

std::vector<std::string> split_command_line(const std::string& line) {
    std::vector<std::string> args;
    std::string current;
    bool in_quotes = false;
    bool has_token = false;
    for (const char c : line) {
        if (c == '"') {
            in_quotes = !in_quotes;
            has_token = true;
            continue;
        }
        if (!in_quotes && std::isspace(static_cast<unsigned char>(c))) {
            if (has_token) {
                args.push_back(std::move(current));
                current.clear();
                has_token = false;
            }
            continue;
        }
        current.push_back(c);
        has_token = true;
    }
    if (has_token) args.push_back(std::move(current));
    return args;
}

} // namespace

Result<ProcessIpc> spawn_stdio_process(const std::string& command_line) {
    ignore_sigpipe_once();

    int in_pipe[2];   // 父写 → 子读（stdin）
    int out_pipe[2];  // 子写 → 父读（stdout）
    int err_pipe[2];  // exec 状态：子进程 exec 失败时写 errno，成功时 CLOEXEC 关闭
    if (::pipe(in_pipe) != 0 || ::pipe(out_pipe) != 0 || ::pipe(err_pipe) != 0) {
        return make_error(ErrorCode::Internal, "创建子进程通道失败 (errno=" +
                          std::to_string(errno) + ")");
    }

    const int stdin_fd = in_pipe[0];
    const int stdout_fd = out_pipe[1];
    ::fcntl(stdin_fd, F_SETFD, 0);  // 跨 exec 保留
    ::fcntl(stdout_fd, F_SETFD, 0);
    // exec 成功时自动关闭写端 → 父进程读到 EOF；失败时子进程主动写 errno。
    ::fcntl(err_pipe[1], F_SETFD, FD_CLOEXEC);

    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(in_pipe[0]); ::close(in_pipe[1]);
        ::close(out_pipe[0]); ::close(out_pipe[1]);
        ::close(err_pipe[0]); ::close(err_pipe[1]);
        return make_error(ErrorCode::Internal, "fork 失败 (errno=" +
                          std::to_string(errno) + ")");
    }
    if (pid == 0) {
        // 子进程：标准流接通道，其余全部关闭后 exec。
        ::dup2(in_pipe[0], STDIN_FILENO);
        ::dup2(out_pipe[1], STDOUT_FILENO);
        ::close(in_pipe[0]); ::close(in_pipe[1]);
        ::close(out_pipe[0]); ::close(out_pipe[1]);
        ::close(err_pipe[0]);

        auto args = split_command_line(command_line);  // execvp 要 char*，不能 const
        if (args.empty()) {
            const int e = ENOENT;
            const ssize_t ignored = ::write(err_pipe[1], &e, sizeof(e));
            (void)ignored;
            ::_exit(127);
        }
        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (auto& a : args) argv.push_back(a.data());
        argv.push_back(nullptr);
        ::execvp(argv[0], argv.data());
        const int e = errno;  // exec 失败：把 errno 回传父进程
        const ssize_t ignored = ::write(err_pipe[1], &e, sizeof(e));
        (void)ignored;
        ::_exit(127);
    }

    // 父进程：关闭子进程端的副本，保留父端两个方向。
    ::close(in_pipe[0]);
    ::close(out_pipe[1]);
    ::close(err_pipe[1]);

    // 同步等待 exec 结果：读到 errno 表示 exec 失败，EOF 表示成功
    //（CLOEXEC 在 exec 成功瞬间关闭写端）。与 Windows CreateProcess 的
    // 同步失败语义对齐。用 poll + 非阻塞，超时按成功处理——绝不因
    // 写端被第三方意外持有而无限阻塞父进程。
    const int flags = ::fcntl(err_pipe[0], F_GETFL, 0);
    ::fcntl(err_pipe[0], F_SETFL, flags | O_NONBLOCK);
    int exec_errno = 0;
    ssize_t got = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (got < static_cast<ssize_t>(sizeof(exec_errno)) &&
           std::chrono::steady_clock::now() < deadline) {
        pollfd pfd{err_pipe[0], POLLIN, 0};
        const int ready = ::poll(&pfd, 1, 50);
        if (ready == 0) continue;
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        const ssize_t n = ::read(err_pipe[0],
                                 reinterpret_cast<char*>(&exec_errno) + got,
                                 sizeof(exec_errno) - static_cast<std::size_t>(got));
        if (n == 0) break;
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            break;
        }
        got += n;
    }
    ::close(err_pipe[0]);
    if (got > 0) {
        // exec 失败：回收子进程，关闭已创建的通道，映射为失败
        ::close(in_pipe[1]);
        ::close(out_pipe[0]);
        int status = 0;
        ::waitpid(pid, &status, 0);
        return make_error(ErrorCode::Internal,
                          "启动子进程失败 (errno=" + std::to_string(exec_errno) + ")");
    }

    ProcessIpc ipc;
    ipc.stdin_write = in_pipe[1];
    ipc.stdout_read = out_pipe[0];
    ipc.process = std::make_unique<ChildProcess>();
    ipc.process->pid_ = pid;
    return ipc;
}

#endif // !_WIN32

} // namespace fw
