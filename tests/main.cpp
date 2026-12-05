#include <cstring>
#include <iostream>
#include <string>

#include "env_diagnostic.hpp"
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

    // 按名称子串过滤用例：CI 可分片执行，故障时可缩小范围。
    const char* filter_prefix = "--filter=";
    const auto filter_length = std::strlen(filter_prefix);
    for (int i = 1; i < argc; ++i) {
        if (std::strncmp(argv[i], filter_prefix, filter_length) != 0) continue;
        test::g_test_filter = argv[i] + filter_length;
    }

    // 排除命中子串的用例：隔离问题用例时使用。
    const char* exclude_prefix = "--exclude=";
    const auto exclude_length = std::strlen(exclude_prefix);
    for (int i = 1; i < argc; ++i) {
        if (std::strncmp(argv[i], exclude_prefix, exclude_length) != 0) continue;
        test::g_test_exclude = argv[i] + exclude_length;
    }

    // 结果落盘路径：外部包装器据此在进程被环境因素终止时判断真实结果。
    const char* result_prefix = "--result-file=";
    const auto result_length = std::strlen(result_prefix);
    for (int i = 1; i < argc; ++i) {
        if (std::strncmp(argv[i], result_prefix, result_length) != 0) continue;
        test::g_result_file = argv[i] + result_length;
    }

    // 环境诊断：显式暴露会干扰测试稳定性的第三方注入，
    // 避免把环境缺陷误判为项目缺陷（详见 env_diagnostic.hpp 的证据链）。
    const std::string notice = test::sandboxInjectionNotice();
    if (!notice.empty()) {
        std::cerr << notice << '\n';
    }

    return test::run_all();
}
