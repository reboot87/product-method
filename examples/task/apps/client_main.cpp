#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "framework/app/application.hpp"
#include "framework/core/config.hpp"
#include "framework/core/platform.hpp"
#include "framework/core/signals.hpp"
#include "framework/sdk/api_client.hpp"

// 独立客户端：演示如何用 fw::ApiClient 在几十行内做出一个产品客户端。
// 传输方式由 --endpoint 或配置决定，业务代码与 HTTP/TCP/管道完全解耦。
class TaskClientApp final : public fw::Application {
public:
    explicit TaskClientApp(std::string endpoint_override = {})
        : endpoint_override_(std::move(endpoint_override)) {}

    std::string_view name() const override { return "task-client"; }

protected:
    fw::Result<void> setup(const fw::Config& config) override {
        const auto endpoint = endpoint_override_.empty()
                                  ? config.get("client.endpoint", "http://127.0.0.1:8080")
                                  : endpoint_override_;
        auto client = fw::ApiClient::from_endpoint(endpoint, config.get("auth.token", "dev-token"));
        if (!client.ok()) return client.error();
        client_ = std::move(client.value());
        return {};
    }

    int run(const std::vector<std::string>& raw_args) override {
        std::vector<std::string> args;
        for (std::size_t i = 0; i < raw_args.size(); ++i) {
            if (raw_args[i] == "--endpoint" && i + 1 < raw_args.size()) {
                ++i; // 跳过端点值
                continue;
            }
            args.push_back(raw_args[i]);
        }

        if (args.size() < 2) {
            print_help();
            return 1;
        }

        const auto& command = args[1];
        if (command == "ping") {
            auto result = client_->get("/health");
            if (!result.ok()) {
                std::cerr << "连接失败: " << result.error().message << '\n';
                return 1;
            }
            std::cout << "服务端正常 [" << client_->endpoint() << "]: "
                      << result.value().at("status").as_string() << '\n';
            return 0;
        }

        if (command == "add" && args.size() >= 3) {
            fw::Json body;
            body["title"] = args[2];
            auto result = client_->post("/api/tasks", body);
            if (!result.ok()) {
                std::cerr << "创建失败: " << result.error().message << '\n';
                return 1;
            }
            std::cout << "已创建 #" << result.value().at("id").as_uint() << '\n';
            return 0;
        }

        if (command == "list") {
            auto result = client_->get("/api/tasks");
            if (!result.ok()) {
                std::cerr << "查询失败: " << result.error().message << '\n';
                return 1;
            }
            for (const auto& item : result.value().at("items").as_array()) {
                std::cout << '#' << item.at("id").as_uint() << "  ["
                          << item.at("status").as_string() << "]  "
                          << item.at("title").as_string() << '\n';
            }
            return 0;
        }

        print_help();
        return 1;
    }

private:
    static void print_help() {
        std::cout << "task-client - 基于 fw::ApiClient 的独立客户端\n"
                  << "用法:\n"
                  << "  task-client [--endpoint scheme://address] ping\n"
                  << "  task-client [--endpoint scheme://address] add <标题>\n"
                  << "  task-client [--endpoint scheme://address] list\n"
                  << "端点示例: http://127.0.0.1:8080  tcp://127.0.0.1:9090\n"
                  << "          pipe://product-method  memory://main\n";
    }

    std::string endpoint_override_;
    std::unique_ptr<fw::ApiClient> client_;
};

int main(int argc, char** argv) {
    fw::ignore_sigpipe();

    std::string endpoint_override;
    for (int i = 0; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--endpoint" && i + 1 < argc) {
            endpoint_override = argv[++i];
        }
    }
    TaskClientApp app(endpoint_override);
    return app.execute(argc, argv);
}
