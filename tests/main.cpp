#include <cstring>
#include <iostream>
#include <string>

#include "framework/net/net_backend.hpp"
#include "test_framework.hpp"

int main(int argc, char** argv) {
    // 独立 stdio helper 路径由 CMake 通过 --stdio-helper=<path> 注入。
    // 测试二进制不再 self-exec —— ASan/UBSan runtime 下 fork+exec 自身会
    // 触发假阳性 SIGSEGV（最小复现程序同样崩溃），helper 改为独立目标。
    const char* helper_prefix = "--stdio-helper=";
    const auto helper_prefix_length = std::strlen(helper_prefix);
    for (int i = 1; i < argc; ++i) {
        if (std::strncmp(argv[i], helper_prefix, helper_prefix_length) == 0) {
            test::g_stdio_helper_path = argv[i] + helper_prefix_length;
        }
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
