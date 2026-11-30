#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "app/application/use_case.hpp"
#include "framework/core/config.hpp"
#include "framework/sdk/api_client.hpp"

namespace app::interfaces {

// CLI 接入层：支持两种模式
//   本地模式：直接调用用例（文件存储）
//   远程模式：--remote，通过 fw::ApiClient + 可插拔传输调用服务端
//             --endpoint scheme://address 指定 HTTP / TCP / 命名管道 / 进程内直连
// 两种模式共用同一套命令解析与输出逻辑，业务行为一致。
class Cli {
public:
    Cli(app::application::TaskUseCases& use_cases, const fw::Config& config);

    int run(const std::vector<std::string>& args) const;

private:
    static void print_help();
    static void print_error(std::string_view message);

    int run_local(const std::string& command, const std::vector<std::string>& args) const;
    int run_remote(const std::string& command, const std::vector<std::string>& args,
                   const std::string& endpoint, long timeout_ms) const;
    static std::string join(const std::vector<std::string>& args, std::size_t from);

    app::application::TaskUseCases& use_cases_;
    fw::Config config_;
};

} // namespace app::interfaces
