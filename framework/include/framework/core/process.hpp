#pragma once

// 子进程拉起基建（FRAMEWORK.md 2.11 进程间 RPC）。
//
// 定位：把"拉起一个 helper 子进程并把它的 stdin/stdout 接成 RPC 通道"
// 这件事做成可复用的框架能力（LSP 模式）。进程的生命周期管理归业务，
// 框架只负责：通道建立、句柄所有权、退出等待与兜底终止。
//
// 平台实现：
//   * Windows：两条匿名语义的命名管道（唯一名字），父端持有 overlapped
//     端（transport_stdio 用它实现 deadline + CancelIoEx），子端以同步
//     句柄经 STARTUPINFO 标准流继承给子进程。
//   * POSIX：两条 pipe()，fork + dup2(0/1) + exec。
//
// 通道方向（父端视角）：
//   stdin_write  父端写 → 子进程 stdin（子进程读请求）
//   stdout_read  子进程 stdout → 父端读（子进程写响应）

#include <memory>
#include <string>

#include "framework/core/result.hpp"

#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#else
#include <sys/types.h>
#endif

namespace fw {

#ifdef _WIN32
using StdioHandle = void*;  // HANDLE（父端为 overlapped 模式）
inline const StdioHandle kInvalidStdioHandle = nullptr;
#else
using StdioHandle = int;    // fd
inline constexpr StdioHandle kInvalidStdioHandle = -1;
#endif

// 前置声明：friend 引用
struct ProcessIpc;
Result<ProcessIpc> spawn_stdio_process(const std::string& command_line);

// 子进程句柄：等待退出与兜底终止。析构时若仍在运行，最多等 5 秒，
// 超时则终止——保证任何路径下都不留下孤儿/僵尸进程。
class ChildProcess {
public:
    ChildProcess();
    ~ChildProcess();

    ChildProcess(const ChildProcess&) = delete;
    ChildProcess& operator=(const ChildProcess&) = delete;

    bool running() const;
    // 等待退出；ms<0 表示无限等。返回 true 表示已退出。
    bool wait_for(int ms);
    void terminate();

#ifdef _WIN32
    void* native() const noexcept { return handle_; }
#else
    int native() const noexcept { return pid_; }
#endif

private:
    friend Result<ProcessIpc> spawn_stdio_process(const std::string& command_line);
#ifdef _WIN32
    void* handle_{nullptr};
#else
    int pid_{-1};
#endif
};

// spawn 结果：子进程 + 通道两端。两端的所有权由调用方（通常是
// StdioClientTransport）接管，process 交由 transport 持有。
struct ProcessIpc {
    StdioHandle stdin_write{kInvalidStdioHandle};   // 父端写 → 子进程 stdin
    StdioHandle stdout_read{kInvalidStdioHandle};   // 子进程 stdout → 父端读
    std::unique_ptr<ChildProcess> process;
};

// 拉起子进程，其 stdin/stdout 被重定向为返回的两端。
// command_line 按平台惯例解析（Windows 原生命令行；POSIX 支持双引号分词）。
// 失败时返回错误，所有资源已回收，不留半拉起的子进程。
Result<ProcessIpc> spawn_stdio_process(const std::string& command_line);

} // namespace fw
