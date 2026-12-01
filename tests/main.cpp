#include <chrono>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>

#include "framework/core/log.hpp"
#include "framework/net/envelope.hpp"
#include "framework/net/net_backend.hpp"
#include "framework/net/transport_stdio.hpp"
#include "test_framework.hpp"

// ============ 子进程模式（self-exec）============
// 测试进程被父进程（另一个测试用例）以 --stdio-rpc-child 拉起时，
// stdin/stdout 已被重定向为 RPC 通道：直接把 echo handler 挂上去，
// 循环服务到父端关闭（EOF）自然退出。
static void run_stdio_child_server() {
    fw::StdioServerTransport server([](const fw::Request& request) {
        // 回归：日志走 stderr，不能插入 stdout 的长度前缀帧流。
        fw::log_info("stdio-child", "handling stdio request");
        if (request.path == "/api/slow") {
            std::this_thread::sleep_for(std::chrono::milliseconds(800));
        }
        fw::Json data;
        data["path"] = request.path;
        data["child"] = true;
        return fw::Response::json(200, fw::ApiEnvelope::success(data).to_json().dump());
    });
    std::string error;
    server.start(&error);
    server.wait();  // 阻塞到父端关闭通道（EOF），服务循环自然退出
}

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--stdio-rpc-child") == 0) {
            run_stdio_child_server();
            return 0;
        }
    }
    if (argc >= 1) {
        test::g_self_path = argv[0];
    }

    // 同一套测试可在两种网络后端下跑：ctest 注册 native/asio 两个入口。
    const char* backend_prefix = "--net-backend=";
    const auto prefix_length = std::strlen(backend_prefix);
    for (int i = 1; i < argc; ++i) {
        if (std::strncmp(argv[i], backend_prefix, prefix_length) != 0) continue;
        const std::string value(argv[i] + prefix_length);
        if (value == "native") {
            fw::set_net_backend(fw::NetBackend::Native);
        } else if (value == "asio") {
            fw::set_net_backend(fw::NetBackend::Asio);
        } else {
            std::cerr << "未知网络后端: " << value << '\n';
            return 2;
        }
    }
    return test::run_all();
}
