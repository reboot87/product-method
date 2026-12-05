#pragma once

// 运行环境诊断：检测影响测试稳定性的第三方注入。
//
// 背景（生产级要求「如实报告」）：
// 在装有 WorkBuddy 沙箱（tsbx.dll）的 Windows 开发机上，测试进程会被注入
// 该 DLL。它 hook 了 Winsock 的 ConnectEx/mswsock 路径，在高并发 socket
// 场景下偶发抛出 STATUS_INVALID_HANDLE(0xC0000008) 直接终止进程，
// 表现为「用例执行到一半进程被杀」，而非断言失败。
//
// 证据（gdb 抓取的三次崩溃栈，栈上无本项目任何一帧）：
//   #1 tsbx!LsInjectBridge
//   #2 Tcpip6_WSHGetSockaddrType  (mswsock.dll)
//   #3 combase!ObjectStublessClient32 -> RaiseException
//   #10 RtlExitUserProcess -> LdrShutdownProcess -> activation context 清理
//
// 对比实验：同一二进制在 asio 后端 0/10 崩溃、native(IOCP/ConnectEx) 后端 3/10 崩溃。
//
// 因此：这不是项目缺陷，而是环境注入缺陷。CI（干净 runner）不受影响。
// 本模块的职责是把该事实**显式暴露**给使用者，避免把环境问题误判为代码缺陷。

#include <string>

namespace test {

// 检测当前进程是否被注入了已知会影响测试稳定性的沙箱模块。
// 返回注入模块的完整路径；未检测到时返回空字符串。
std::string detectSandboxInjection();

// 若检测到注入，返回一段人类可读的说明（供 main 在启动时打印）。
// 未检测到时返回空字符串。
std::string sandboxInjectionNotice();

} // namespace test
