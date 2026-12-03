#include "framework/core/process.hpp"

#include <algorithm>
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
#include <sys/stat.h>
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
    const DWORD create_error = ok ? ERROR_SUCCESS : GetLastError();
    // 子进程句柄已复制（继承），父端副本立即关闭
    CloseHandle(in_client);
    CloseHandle(out_client);
    if (!ok) {
        CloseHandle(in_server);
        CloseHandle(out_server);
        return make_error(ErrorCode::Internal,
                          "拉起子进程失败 (GetLastError=" +
                          std::to_string(create_error) + "): " + command_line);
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
    // kill(pid, 0) 只查询进程是否存在，不会像 waitpid(WNOHANG) 那样回收
    // 子进程；否则后续 wait_for(-1)/terminate() 会因 ECHILD 永久等待。
    return ::kill(pid_, 0) == 0 || errno == EPERM;
}

bool ChildProcess::wait_for(int ms) {
    if (pid_ <= 0) return true;
    const pid_t waiting = pid_;
    // 切片轮询 waitpid(WNOHANG)：ms==0 也至少检查一次，且不超过指定时限。
    int waited = 0;
    while (true) {
        errno = 0;  // waitpid 返回 0 时不写 errno，不能沿用上次的 ECHILD
        const pid_t result = ::waitpid(waiting, nullptr, WNOHANG);
        if (result == waiting || (result < 0 && errno == ECHILD)) {
            // 已回收（或已被其他路径回收）：清空 pid_ 避免二次 wait。
            pid_ = -1;
            return result == waiting;
        }
        if (ms >= 0 && waited >= ms) return false;
        const int slice = ms < 0 ? 100 : std::min(100, ms - waited);
        ::usleep(static_cast<useconds_t>(slice) * 1000);
        waited += slice;
    }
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

// 在 fork 之前把可执行文件解析为绝对路径并构造 argv：
// fork 之后只允许调用 async-signal-safe 的操作，不能再做 PATH 搜索/分配。
std::string resolve_executable(const std::string& name) {
    if (name.empty()) return {};
    if (name.find('/') != std::string::npos) {
        struct stat info {};
        return ::access(name.c_str(), X_OK) == 0 &&
                       ::stat(name.c_str(), &info) == 0 && !S_ISDIR(info.st_mode)
                   ? name
                   : std::string{};
    }
    const char* env = std::getenv("PATH");
    if (env == nullptr) return {};
    const std::string path(env);
    std::size_t begin = 0;
    while (begin <= path.size()) {
        const std::size_t end = path.find(':', begin);
        std::string dir = path.substr(begin, end == std::string::npos
                                                  ? std::string::npos
                                                  : end - begin);
        if (dir.empty()) dir = ".";
        const std::string candidate = dir + "/" + name;
        struct stat info {};
        if (::access(candidate.c_str(), X_OK) == 0 &&
            ::stat(candidate.c_str(), &info) == 0 && !S_ISDIR(info.st_mode)) {
            return candidate;
        }
        if (end == std::string::npos) break;
        begin = end + 1;
    }
    return {};
}

void set_cloexec(int fd) {
    const int flags = ::fcntl(fd, F_GETFD, 0);
    if (flags >= 0) ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
}

void close_pipe(int (&fds)[2]) {
    for (int& fd : fds) {
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
        }
    }
}

} // namespace

Result<ProcessIpc> spawn_stdio_process(const std::string& command_line) {
    ignore_sigpipe_once();

    int in_pipe[2] = {-1, -1};   // 父写 → 子读（stdin）
    int out_pipe[2] = {-1, -1};  // 子写 → 父读（stdout）
    int err_pipe[2] = {-1, -1};  // exec 状态：失败写 errno，成功时 CLOEXEC 关闭
    if (::pipe(in_pipe) != 0) {
        const int e = errno;
        return make_error(ErrorCode::Internal,
                          "创建子进程通道失败 (errno=" + std::to_string(e) + ")");
    }
    if (::pipe(out_pipe) != 0) {
        const int e = errno;
        close_pipe(in_pipe);
        return make_error(ErrorCode::Internal,
                          "创建子进程通道失败 (errno=" + std::to_string(e) + ")");
    }
    if (::pipe(err_pipe) != 0) {
        const int e = errno;
        close_pipe(out_pipe);
        close_pipe(in_pipe);
        return make_error(ErrorCode::Internal,
                          "创建子进程通道失败 (errno=" + std::to_string(e) + ")");
    }

    // 父端通道设 CLOEXEC，避免被后续启动的其他子进程继承，导致 EOF 永不到达。
    set_cloexec(in_pipe[1]);
    set_cloexec(out_pipe[0]);
    set_cloexec(err_pipe[0]);
    set_cloexec(err_pipe[1]);
    ::fcntl(in_pipe[0], F_SETFD, 0);  // 子端跨 exec 保留
    ::fcntl(out_pipe[1], F_SETFD, 0);

    auto args = split_command_line(command_line);
    if (args.empty()) {
        close_pipe(err_pipe);
        close_pipe(out_pipe);
        close_pipe(in_pipe);
        return make_error(ErrorCode::InvalidArgument, "命令行不能为空");
    }
    args[0] = resolve_executable(args[0]);
    if (args[0].empty()) {
        close_pipe(err_pipe);
        close_pipe(out_pipe);
        close_pipe(in_pipe);
        return make_error(ErrorCode::InvalidArgument,
                          "可执行文件不存在或不可执行: " + command_line);
    }
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (auto& arg : args) argv.push_back(arg.data());
    argv.push_back(nullptr);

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
        // 若父进程关闭了 fd 0/1/2（守护进程常见），pipe() 可能返回这些低位
        // 描述符：dup2(0,0) 是 no-op，随后的 close(0) 会关掉刚接好的 stdin；
        // dup2 还可能覆盖 err_pipe[1] 导致 exec 失败无法回传。先把所有管道端
        // 移到 >=3 再重定向，F_DUPFD_CLOEXEC 保留 err 写端的 exec 关闭语义。
        auto move_above_stdio = [](int& fd) {
            if (fd > STDERR_FILENO) return;
            const int moved = ::fcntl(fd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
            if (moved >= 0) {
                ::close(fd);
                fd = moved;
            }
        };
        move_above_stdio(in_pipe[0]);
        move_above_stdio(in_pipe[1]);
        move_above_stdio(out_pipe[0]);
        move_above_stdio(out_pipe[1]);
        move_above_stdio(err_pipe[0]);
        move_above_stdio(err_pipe[1]);

        ::dup2(in_pipe[0], STDIN_FILENO);
        ::dup2(out_pipe[1], STDOUT_FILENO);
        ::close(in_pipe[0]); ::close(in_pipe[1]);
        ::close(out_pipe[0]); ::close(out_pipe[1]);
        ::close(err_pipe[0]);

        // argv / 路径已在 fork 前构造完毕，这里只调用 async-signal-safe 操作。
        ::execv(argv[0], argv.data());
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
