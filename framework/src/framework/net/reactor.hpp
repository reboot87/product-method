#pragma once

// ============ 事件驱动服务端 reactor（FRAMEWORK.md 2.7 并发模型标准） ============
//
//   * Windows：IOCP 完成端口——连接 I/O 全部为 overlapped 请求，
//     少量完成线程处理所有连接的读/写完成事件；
//   * POSIX：epoll 水平触发反应器——单个反应器线程驱动全部连接；
//   * acceptor 线程只做连接接入，接入后连接即归 reactor 管理；
//   * 完整请求帧交给 handler（WorkerPool 线程执行，业务可以阻塞），
//     响应字节回投 reactor 异步写出，写完后半关写方向，读方向由对端
//     FIN / 空闲巡检 / stop 收敛，避免 pending 读上的 abortive close；
//   * 线程数与连接数完全解耦：大量空闲连接不占用任何工作线程。
//
// 本头文件属于 src 内部实现细节，不对外暴露。

#include "socket_util.hpp"
#include "framework/core/worker_pool.hpp"

#include <functional>
#include <memory>
#include <string>

#ifdef _WIN32
#include <windows.h>
#endif

namespace fw::detail {

// 帧提取器：把字节流切成一条条完整请求（线路字节，含帧头）。
// extract 返回 true 时从 buffer 头部移出一条完整请求放入 frame；
// 返回 false 表示数据不足；fatal 置 true 表示协议错误（断开连接）。
// 实现必须无状态（多连接共享）。
class IFrameExtractor {
public:
    virtual ~IFrameExtractor() = default;
    virtual bool extract(std::string& buffer, std::string& frame, bool& fatal) = 0;
};

// 长度前缀 JSON 帧（tcp:// 与 pipe:// 共用线路格式）：4 字节大端长度 + payload。
std::shared_ptr<IFrameExtractor> make_length_prefix_extractor();

// HTTP 报文：头块 + Content-Length 体。请求帧 = 完整 HTTP 请求字节。
std::shared_ptr<IFrameExtractor> make_http_extractor();

// 服务端网络后端契约。Native（IOCP/epoll）与 Asio（io_context）都实现它，
// 传输层只依赖此接口，切换后端不改 SDK 与业务代码。
class IServerReactor {
public:
    virtual ~IServerReactor() = default;

    // 注册监听 socket（接管所有权）。start() 之后开始 accept。
    virtual bool attach_socket_listener(socket_t listen_fd, std::string* error) = 0;

#ifdef _WIN32
    // 注册命名管道监听（接管 first_instance 所有权；按 path 继续创建后续实例）。
    virtual bool attach_pipe_listener(HANDLE first_instance,
                                      const std::wstring& pipe_path,
                                      std::string* error) = 0;
#endif

    // 启动 reactor 线程。attach 之后、对外可服务之前调用（start() 返回即就绪）。
    virtual void start() = 0;

    // 幂等停机：关监听 → 关闭全部连接 → 排空 reactor → 排空 handler 池。
    virtual void stop() = 0;
};

class ServerReactor final : public IServerReactor {
public:
    // on_frame 在 WorkerPool 线程执行（业务可能阻塞），入参为完整请求帧，
    // 返回完整响应帧（由帧格式决定编码，reactor 只搬运字节）。
    using FrameHandler = std::function<std::string(const std::string& frame)>;

    ServerReactor(std::shared_ptr<IFrameExtractor> extractor,
                  FrameHandler on_frame,
                  std::unique_ptr<WorkerPool> pool,
                  std::size_t reactor_threads = 0);  // 0 = 平台默认
    ~ServerReactor() override;

    ServerReactor(const ServerReactor&) = delete;
    ServerReactor& operator=(const ServerReactor&) = delete;

    bool attach_socket_listener(socket_t listen_fd, std::string* error) override;

#ifdef _WIN32
    bool attach_pipe_listener(HANDLE first_instance, const std::wstring& pipe_path,
                              std::string* error) override;
#endif

    void start() override;
    void stop() override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace fw::detail
