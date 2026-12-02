#include <chrono>
#include <string>
#include <thread>

#include "framework/core/log.hpp"
#include "framework/net/envelope.hpp"
#include "framework/net/transport_stdio.hpp"

// 专职 stdio RPC helper 子进程：stdin/stdout 就是长度前缀 JSON 帧通道。
// 独立成可执行目标而非 self-exec 测试二进制，避免 ASan/UBSan runtime 下
// fork+exec 自身触发假阳性 SIGSEGV（最小复现程序同样崩溃）。
int main() {
    fw::StdioServerTransport server([](const fw::Request& request) {
        // 日志必须走 stderr，不能插入 stdout 的长度前缀帧流。
        fw::log_info("stdio-helper", "handling stdio request");
        if (request.path == "/api/slow") {
            std::this_thread::sleep_for(std::chrono::milliseconds(800));
        }
        fw::Json data;
        data["path"] = request.path;
        data["child"] = true;
        return fw::Response::json(
            200, fw::ApiEnvelope::success(data).to_json().dump());
    });
    std::string error;
    server.start(&error);
    server.wait();  // 父端关闭通道 → EOF → 服务循环自然退出
    return 0;
}
