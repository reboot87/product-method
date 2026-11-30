#include "app/interfaces/cli.hpp"

#include <iostream>

namespace app::interfaces {

namespace {
bool has_flag(const std::vector<std::string>& args, std::string_view flag) {
    for (const auto& arg : args) {
        if (arg == flag) return true;
    }
    return false;
}

std::vector<std::string> without_flags(const std::vector<std::string>& args) {
    std::vector<std::string> result;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if ((args[i] == "--endpoint" || args[i] == "--timeout") && i + 1 < args.size()) {
            ++i; // 选项值不是命令参数
            continue;
        }
        if (args[i] != "--remote" && args[i] != "--local") result.push_back(args[i]);
    }
    return result;
}
} // namespace

void Cli::print_help() {
    std::cout << "任务管理 CLI\n"
              << "用法:\n"
              << "  task-cli [--remote] add <标题>      创建任务\n"
              << "  task-cli [--remote] list            列出全部任务\n"
              << "  task-cli [--remote] done <id>       完成任务\n"
              << "  task-cli help                       显示帮助\n"
              << "\n"
              << "  --remote                    通过传输层调用服务端（默认本地文件存储）\n"
              << "  --endpoint scheme://address 指定通信方式，如 tcp://127.0.0.1:9090\n"
              << "                              或 pipe://product-method、memory://main\n"
              << "  --timeout <毫秒>            限时远程调用（超时报错，不永久等待）\n";
}

void Cli::print_error(std::string_view message) {
    std::cerr << "错误: " << message << '\n';
}

std::string Cli::join(const std::vector<std::string>& args, std::size_t from) {
    std::string result;
    for (std::size_t i = from; i < args.size(); ++i) {
        if (i > from) result += ' ';
        result += args[i];
    }
    return result;
}

Cli::Cli(app::application::TaskUseCases& use_cases, const fw::Config& config)
    : use_cases_(use_cases), config_(config) {}

int Cli::run(const std::vector<std::string>& args) const {
    const auto clean = without_flags(args);
    if (clean.size() < 2) {
        print_help();
        return 1;
    }
    if (clean[1] == "help") {
        print_help();
        return 0;
    }

    auto endpoint = config_.get("client.endpoint", "http://127.0.0.1:8080");
    for (std::size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] == "--endpoint") {
            endpoint = args[i + 1];
            break;
        }
    }
    long timeout_ms = 0;  // 0 = 不限时
    for (std::size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] == "--timeout") {
            try {
                timeout_ms = std::stol(args[i + 1]);
            } catch (...) {
                print_error("--timeout 必须是毫秒数");
                return 1;
            }
            break;
        }
    }
    if (has_flag(args, "--remote")) return run_remote(clean[1], clean, endpoint, timeout_ms);
    return run_local(clean[1], clean);
}

int Cli::run_local(const std::string& command, const std::vector<std::string>& args) const {
    if (command == "add") {
        if (args.size() < 3) {
            print_error("缺少标题");
            return 1;
        }
        auto result = use_cases_.create_task({join(args, 2)});
        if (!result.ok()) {
            print_error(result.error().message);
            return 1;
        }
        std::cout << "已创建 #" << result.value().id << " " << result.value().title << '\n';
        return 0;
    }

    if (command == "list") {
        auto result = use_cases_.list_tasks();
        const auto& items = result.value().items;
        if (items.empty()) {
            std::cout << "（暂无任务）\n";
            return 0;
        }
        for (const auto& item : items) {
            std::cout << '#' << item.id << "  [" << item.status << "]  " << item.title << '\n';
        }
        return 0;
    }

    if (command == "done") {
        if (args.size() < 3) {
            print_error("缺少任务 id");
            return 1;
        }
        try {
            auto result = use_cases_.complete_task(std::stoull(args[2]));
            if (!result.ok()) {
                print_error(result.error().message);
                return 1;
            }
            std::cout << "已完成 #" << result.value().id << '\n';
            return 0;
        } catch (...) {
            print_error("id 必须是数字");
            return 1;
        }
    }

    print_error("未知命令: " + command);
    print_help();
    return 1;
}

int Cli::run_remote(const std::string& command, const std::vector<std::string>& args,
                    const std::string& endpoint, long timeout_ms) const {
    auto created = fw::ApiClient::from_endpoint(endpoint,
                                                config_.get("auth.token", "dev-token"));
    if (!created.ok()) {
        print_error(created.error().message);
        return 1;
    }
    auto& client = *created.value();

    // --timeout <毫秒>：限时调用（覆盖连接+发送+等待响应全程）
    fw::CallContext ctx;
    if (timeout_ms > 0) {
        ctx.timeout = std::chrono::milliseconds(timeout_ms);
    }

    if (command == "add") {
        if (args.size() < 3) {
            print_error("缺少标题");
            return 1;
        }
        fw::Json body;
        body["title"] = join(args, 2);
        auto result = client.post("/api/tasks", body, ctx);
        if (!result.ok()) {
            print_error(result.error().message);
            return 1;
        }
        std::cout << "已创建 #" << result.value().at("id").as_uint()
                  << " " << result.value().at("title").as_string() << '\n';
        return 0;
    }

    if (command == "list") {
        auto result = client.get("/api/tasks", ctx);
        if (!result.ok()) {
            print_error(result.error().message);
            return 1;
        }
        const auto& items = result.value().at("items").as_array();
        if (items.empty()) {
            std::cout << "（暂无任务）\n";
            return 0;
        }
        for (const auto& item : items) {
            std::cout << '#' << item.at("id").as_uint() << "  ["
                      << item.at("status").as_string() << "]  "
                      << item.at("title").as_string() << '\n';
        }
        return 0;
    }

    if (command == "done") {
        if (args.size() < 3) {
            print_error("缺少任务 id");
            return 1;
        }
        auto result = client.post("/api/tasks/" + args[2] + "/done", fw::Json(nullptr), ctx);
        if (!result.ok()) {
            print_error(result.error().message);
            return 1;
        }
        std::cout << "已完成 #" << result.value().at("id").as_uint() << '\n';
        return 0;
    }

    print_error("未知命令: " + command);
    print_help();
    return 1;
}

} // namespace app::interfaces
