#pragma once

// 进程级信号策略。网络服务必须忽略 SIGPIPE：向已断开的 peer 写数据时，
// 默认动作是直接杀死进程，而不是让 send()/write() 返回 EPIPE 错误。
// 这里做成公共头，供各可执行入口与框架内部统一调用。

#include <csignal>
#include <mutex>

namespace fw {

// 忽略 SIGPIPE，幂等（多次调用只有第一次生效）。Windows 无此信号，为空操作。
// 注意：这是进程级设置，一次调用保护进程内所有 socket / pipe 写操作。
inline void ignore_sigpipe() noexcept {
#ifndef _WIN32
    static std::once_flag flag;
    std::call_once(flag, [] { std::signal(SIGPIPE, SIG_IGN); });
#endif
}

} // namespace fw
