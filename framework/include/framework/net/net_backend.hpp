#pragma once

// ============ 网络后端选择（FRAMEWORK.md 2.7） ============
//
// 框架对上层只暴露传输抽象（IClientTransport / IServerTransport），网络后端
// 是 net 层内部实现选择，不影响 SDK 与业务代码：
//   * Native：Windows IOCP / POSIX epoll，零第三方依赖的内置实现；
//   * Asio：vendor 的 standalone Asio，统一的 io_context 事件驱动实现；
//   * Auto：使用 CMake 配置 FW_NET_BACKEND 指定的默认值（默认 native）。
//
// 后端可在进程启动时设置一次；运行中切换只影响之后创建的 reactor 实例，
// 已在途的请求仍由原后端完成。

#include <string_view>

namespace fw {

enum class NetBackend {
    Auto,
    Native,
    Asio,
};

// 设置后端。Auto 恢复编译期默认值。
void set_net_backend(NetBackend backend) noexcept;

// 返回实际生效的后端（Auto 已解析为 Native 或 Asio）。
NetBackend net_backend() noexcept;

// 返回原始配置值（可能是 Auto）。
NetBackend configured_net_backend() noexcept;

// "native" / "asio"，用于日志与诊断。
std::string_view net_backend_name() noexcept;

} // namespace fw
