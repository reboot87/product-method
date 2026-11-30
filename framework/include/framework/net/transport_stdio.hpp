#pragma once

// stdio:// 传输：父子进程嵌入式 RPC（LSP 模式，FRAMEWORK.md 2.11）。
//
// 形态：父进程拉起 helper 子进程，子进程的 stdin/stdout 就是 RPC 通道
// （长度前缀 JSON 帧 + 统一信封，与其他传输完全一致）。
//   * 零端口、零名字、零配置——通道随子进程而生、随父端关闭而灭；
//   * 常驻单通道契约：同一时刻只能有一个在途请求（send 互斥串行），
//     需要并发时用 pipe:// 或 tcp:// 的多连接传输；
//   * 取消/超时契约与 4.5 一致：写请求 = 发送阶段（取消窗口内），
//     读响应 = 等待阶段（取消无效，deadline 约束）；
//   * 优雅退出协议：父端关闭通道 → 子进程读到 EOF → 服务循环退出 →
//     子进程自然结束。框架不发明 shutdown 帧。
//
// 子进程侧直接把 handler 挂到 StdioServerTransport（或经 Server 装配器
// listen("stdio://")），主线程让出后由服务循环驱动，EOF 即退出。

#include "framework/core/native_thread.hpp"
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "framework/core/process.hpp"
#include "framework/net/transport.hpp"

namespace fw {

class StdioClientTransport final : public IClientTransport {
public:
    // 拉起子进程并挂接其 stdin/stdout 为 RPC 通道。
    // transport 持有 ChildProcess：析构先关通道（子进程收到 EOF），
    // 再兜底等待/终止子进程，任何路径不留孤儿进程。
    static Result<std::unique_ptr<StdioClientTransport>> spawn(
        const std::string& command_line, std::string name = "child");

    // 包装已有通道端（接管所有权）。Windows 端必须为 overlapped 句柄。
    StdioClientTransport(StdioHandle stdout_read, StdioHandle stdin_write,
                         std::string name = "child");
    ~StdioClientTransport() override;

    // 关闭通道（子进程随即收到 EOF）。之后 send 返回网络错误。
    void disconnect();

    Result<Response> send(const Request& request, const CallContext& ctx) override;
    using IClientTransport::send;

    std::string scheme() const override { return "stdio"; }
    std::string endpoint() const override { return "stdio://" + name_; }

    ChildProcess& child() noexcept { return *process_; }

private:
    StdioClientTransport(StdioHandle stdout_read, StdioHandle stdin_write,
                         std::string name, std::unique_ptr<ChildProcess> process);
    void close_channel() noexcept;

    StdioHandle read_{kInvalidStdioHandle};   // 子进程 stdout → 父端读
    StdioHandle write_{kInvalidStdioHandle};  // 父端写 → 子进程 stdin
    std::unique_ptr<ChildProcess> process_;
    std::string name_;
    std::mutex mutex_;  // 常驻单通道：send 串行化
};

// 子进程侧服务传输：stdin 读请求帧 → handler → stdout 写响应帧。
// 循环读到 EOF 为止；stop() 在 EOF 或当前帧处理后生效。
class StdioServerTransport final : public IServerTransport {
public:
    explicit StdioServerTransport(RequestHandler handler, std::string name = "");
    ~StdioServerTransport() override;

    bool start(std::string* error) override;
    void stop() override;

    // 阻塞直到服务循环自然结束（EOF/写失败/stop()）。
    // 子进程主线程调用它把控制权交给服务循环，直到父端关闭通道。
    void wait();

    std::string scheme() const override { return "stdio"; }
    std::string endpoint() const override { return "stdio://" + name_; }

private:
    RequestHandler handler_;
    std::string name_;
    std::atomic<bool> running_{false};
    fw::detail::NativeThread loop_;
};

} // namespace fw
