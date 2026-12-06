// 配置导出与协议 schema 导出工具。
//
// 用法：
//   game-config-tool export   --config <配置目录> --out <产物路径>
//   game-config-tool verify   --config <配置目录> --artifact <产物路径>
//   game-config-tool protocol --out <schema 路径>
//
// export：加载并校验全部配置表，产出服务端与客户端共用的规范化产物。
//        产物含 content_hash（tables 部分的 SHA-256），用于检测版本错配。
// verify：重新计算当前配置的指纹并与产物比对，不一致即失败（CI 门禁）。
// protocol：导出协议消息 schema，作为契约黄金文件供契约测试比对。
//
// 退出码：0 成功，非 0 失败（错误信息输出到 stderr）。

#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "framework/serial/json.hpp"
#include "game/infrastructure/config_exporter.hpp"
#include "game/protocol/message_schema.hpp"

namespace {

struct Options {
    std::string command;
    std::string configDirectory;
    std::string outputPath;
    std::string artifactPath;
};

void printUsage() {
    std::cerr << "用法:\n"
              << "  game-config-tool export   --config <目录> --out <文件>\n"
              << "  game-config-tool verify   --config <目录> --artifact <文件>\n"
              << "  game-config-tool protocol --out <文件>\n";
}

bool parseOptions(int argc, char** argv, Options* options) {
    if (argc < 2) {
        return false;
    }
    options->command = argv[1];
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        const bool hasValue = (i + 1) < argc;
        if (arg == "--config" && hasValue) {
            options->configDirectory = argv[++i];
        } else if (arg == "--out" && hasValue) {
            options->outputPath = argv[++i];
        } else if (arg == "--artifact" && hasValue) {
            options->artifactPath = argv[++i];
        } else {
            std::cerr << "无法识别的参数: " << arg << "\n";
            return false;
        }
    }
    return true;
}

bool writeFile(const std::string& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        std::cerr << "无法写入文件: " << path << "\n";
        return false;
    }
    out << content;
    out.close();
    if (!out) {
        std::cerr << "写入文件失败: " << path << "\n";
        return false;
    }
    return true;
}

int runExport(const Options& options) {
    if (options.configDirectory.empty() || options.outputPath.empty()) {
        printUsage();
        return 2;
    }
    auto exported = game::infrastructure::exportGameConfig(options.configDirectory);
    if (!exported.ok()) {
        std::cerr << "配置导出失败: " << exported.error().message << "\n";
        return 1;
    }
    if (!writeFile(options.outputPath, exported.value().document)) {
        return 1;
    }
    std::cout << "配置导出成功: " << options.outputPath << "\n"
              << "  content_hash: " << exported.value().content_hash << "\n";
    return 0;
}

int runVerify(const Options& options) {
    if (options.configDirectory.empty() || options.artifactPath.empty()) {
        printUsage();
        return 2;
    }
    auto verified = game::infrastructure::verifyGameConfigExport(
        options.configDirectory, options.artifactPath);
    if (!verified.ok()) {
        std::cerr << "配置产物校验失败: " << verified.error().message << "\n";
        return 1;
    }
    std::cout << "配置产物与源配置一致: " << options.artifactPath << "\n";
    return 0;
}

int runProtocol(const Options& options) {
    if (options.outputPath.empty()) {
        printUsage();
        return 2;
    }
    // 行式契约格式：字段变更在 git diff 中一目了然。
    if (!writeFile(options.outputPath, game::protocol::messageSchemaContract())) {
        return 1;
    }
    std::cout << "协议契约导出成功: " << options.outputPath << "\n";
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    Options options;
    if (!parseOptions(argc, argv, &options)) {
        printUsage();
        return 2;
    }

    if (options.command == "export") {
        return runExport(options);
    }
    if (options.command == "verify") {
        return runVerify(options);
    }
    if (options.command == "protocol") {
        return runProtocol(options);
    }

    std::cerr << "未知命令: " << options.command << "\n";
    printUsage();
    return 2;
}
