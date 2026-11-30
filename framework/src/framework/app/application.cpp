#include "framework/app/application.hpp"

#include <vector>

#include "framework/core/log.hpp"
#include "framework/core/platform.hpp"

namespace fw {

int Application::execute(int argc, char** argv) {
    init_console_utf8();
    const auto args = command_line_args(argc, argv);

    config_.load_file("config/app.conf");
    config_.load_environment();

    if (auto result = setup(config_); !result.ok()) {
        log_error("app", std::string(name()) + " 初始化失败: " + result.error().message);
        return 1;
    }

    log_info("app", std::string(name()) + " 启动");
    return run(args);
}

} // namespace fw
