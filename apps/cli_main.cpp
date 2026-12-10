#include <string>
#include <vector>

#include "app/application/use_case.hpp"
#include "app/infrastructure/file_repository.hpp"
#include "app/interfaces/cli.hpp"
#include "app/shared/config.hpp"
#include "app/shared/log.hpp"
#include "app/shared/platform.hpp"
#include "framework/core/signals.hpp"

// 组合根：选择具体实现（文件仓储），装配依赖，交给接入层。
// CLI 现在同时支持本地模式与 --remote 远程模式（后者走 fw::ApiClient）。
int main(int argc, char** argv) {
    using namespace app;

    // --remote 模式走 fw::ApiClient（原生 TCP/pipe 后端），需防 SIGPIPE。
    fw::ignore_sigpipe();

    shared::init_console_utf8();
    shared::Logger::instance().set_level(shared::LogLevel::Warn);

    shared::Config config;
    config.load_file("config/app.conf");
    config.load_environment();

    infrastructure::FileTaskRepository repo("data/tasks.tsv");
    application::TaskUseCases use_cases(repo);
    interfaces::Cli cli(use_cases, config);

    return cli.run(shared::command_line_args(argc, argv));
}
