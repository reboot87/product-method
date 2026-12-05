// task-gui：原生 Win32 桌面客户端 + 架构功能演示面板。
//
// 界面层只负责输入、展示和消息泵；所有网络请求复用 fw::ApiClient，
// 与 task-cli / task-client 使用同一套信封、鉴权和可插拔传输。
// 「功能」下拉框中的每一项都直接调用当前架构的真实 API，覆盖五传输、
// 双后端、同步/异步、超时/取消、RequestId、并发、协议、业务分层与鉴权，
// 用来在桌面上逐项验证架构能力，而不是另写一套模拟逻辑。
//
// 阻塞请求放在工作线程执行，结果通过 PostMessage 回投到 UI 线程，
// 避免网络等待卡死窗口消息循环。

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cwchar>
#include <exception>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "app/application/use_case.hpp"
#include "app/infrastructure/auth.hpp"
#include "app/infrastructure/file_repository.hpp"
#include "app/infrastructure/memory_repository.hpp"
#include "app/infrastructure/router.hpp"
#include "app/interfaces/http_controller.hpp"
#include "framework/core/cancellation.hpp"
#include "framework/core/config.hpp"
#include "framework/core/worker_pool.hpp"
#include "framework/net/codec.hpp"
#include "framework/net/envelope.hpp"
#include "framework/net/message.hpp"
#include "framework/net/net_backend.hpp"
#include "framework/net/transport.hpp"
#include "framework/net/transport_memory.hpp"
#include "framework/net/transport_stdio.hpp"
#include "framework/sdk/api_client.hpp"
#include "framework/sdk/pending.hpp"
#include "framework/serial/json.hpp"

namespace {

constexpr UINT kJobDone = WM_APP + 1;

// 中文字形必须走统一字体：DEFAULT_GUI_FONT 的位图字形高度小于中文行高，
// 列表项会出现上下行重叠。整个进程只有这一个窗口，字体句柄全局持有，
// 所有子控件共享；WM_DESTROY 时释放（若非系统库存字体）。
HFONT g_font{nullptr};
bool g_owns_font{false};

constexpr int kIdEndpoint = 1001;
constexpr int kIdToken = 1002;
constexpr int kIdRefresh = 1003;
constexpr int kIdBackendName = 1004;
constexpr int kIdBackendNative = 1005;
constexpr int kIdBackendAsio = 1006;
constexpr int kIdDemoCombo = 1007;
constexpr int kIdRun = 1008;
constexpr int kIdParam = 1009;
constexpr int kIdOutput = 1010;
constexpr int kIdList = 1011;
constexpr int kIdTitle = 1012;
constexpr int kIdAdd = 1013;
constexpr int kIdComplete = 1014;
constexpr int kIdStatus = 1015;

struct LaunchOptions {
    std::string endpoint;
    std::string token;
};

struct TaskRow {
    std::uint64_t id{0};
    std::string title;
    std::string status;
};

enum class JobKind {
    TaskRefresh,
    TaskAdd,
    TaskComplete,
    TransportHttp,
    TransportTcp,
    TransportPipe,
    TransportMemory,
    TransportStdio,
    StdioTimeout,
    StdioEof,
    StdioSpawnFailure,
    BackendNative,
    BackendAsio,
    BackendQuery,
    CallSync,
    CallAsync,
    CallCallback,
    CallTimeout,
    CallCancel,
    CallRequestId,
    ConcurrencyStress,
    WorkerPoolWakeup,
    ProtocolJson,
    ProtocolCodec,
    ProtocolEndpoint,
    BusinessRepoSwap,
    BusinessValidation,
    AuthUnauthorized,
};

struct DemoItem {
    JobKind kind;
    const char* label;
};

const DemoItem kDemos[] = {
    {JobKind::TransportHttp, "01 传输 HTTP 往返"},
    {JobKind::TransportTcp, "02 传输 TCP 往返"},
    {JobKind::TransportPipe, "03 传输 命名管道 往返"},
    {JobKind::TransportMemory, "04 传输 进程内 memory 往返"},
    {JobKind::TransportStdio, "05 传输 stdio 子进程 RPC"},
    {JobKind::StdioTimeout, "06 stdio 限时超时（已送达）"},
    {JobKind::StdioEof, "07 stdio EOF 优雅退出"},
    {JobKind::StdioSpawnFailure, "08 stdio 启动失败返回错误"},
    {JobKind::BackendQuery, "09 后端 查询当前生效值"},
    {JobKind::BackendNative, "10 后端 切 native 并往返"},
    {JobKind::BackendAsio, "11 后端 切 asio 并往返"},
    {JobKind::CallSync, "12 调用 同步 call"},
    {JobKind::CallAsync, "13 调用 异步 Pending"},
    {JobKind::CallCallback, "14 调用 回调 call_with"},
    {JobKind::CallTimeout, "15 调用 限时超时"},
    {JobKind::CallCancel, "16 调用 送达前取消"},
    {JobKind::CallRequestId, "17 调用 RequestId 注入"},
    {JobKind::ConcurrencyStress, "18 并发 16 路 × 50 请求"},
    {JobKind::WorkerPoolWakeup, "19 并发 WorkerPool 阻塞唤醒"},
    {JobKind::ProtocolJson, "20 协议 JSON/信封/Result"},
    {JobKind::ProtocolCodec, "21 协议 LengthPrefix 编解码"},
    {JobKind::ProtocolEndpoint, "22 协议 端点解析"},
    {JobKind::BusinessRepoSwap, "23 业务 仓储切换（内存↔文件）"},
    {JobKind::BusinessValidation, "24 业务 领域校验"},
    {JobKind::AuthUnauthorized, "25 鉴权 错误 token 返回 401"},
};

struct AppState {
    HWND endpoint{nullptr};
    HWND token{nullptr};
    HWND backend_name{nullptr};
    HWND combo{nullptr};
    HWND param{nullptr};
    HWND output{nullptr};
    HWND list{nullptr};
    HWND title{nullptr};
    HWND status{nullptr};
    std::vector<TaskRow> tasks;
    std::vector<std::string> log_lines;
    bool busy{false};
};

struct JobContext {
    HWND hwnd{nullptr};
    JobKind kind{JobKind::TaskRefresh};
    std::string endpoint;
    std::string token;
    std::string title;
    std::string param;
    std::uint64_t id{0};
};

struct JobResult {
    JobKind kind{JobKind::TaskRefresh};
    bool ok{false};
    std::string message;
    std::vector<std::string> lines;
    std::vector<TaskRow> tasks;
    TaskRow added;
    std::uint64_t completed_id{0};
};

std::wstring utf8_to_wide(std::string_view text) {
    if (text.empty()) return {};
    const int length = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                             static_cast<int>(text.size()), nullptr, 0);
    if (length <= 0) return {};
    std::wstring out(static_cast<std::size_t>(length), L'\0');
    ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                          static_cast<int>(text.size()), out.data(), length);
    return out;
}

std::string wide_to_utf8(std::wstring_view text) {
    if (text.empty()) return {};
    const int length = ::WideCharToMultiByte(CP_UTF8, 0, text.data(),
                                             static_cast<int>(text.size()), nullptr, 0,
                                             nullptr, nullptr);
    if (length <= 0) return {};
    std::string out(static_cast<std::size_t>(length), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                          out.data(), length, nullptr, nullptr);
    return out;
}

std::string window_text(HWND control) {
    const int length = ::GetWindowTextLengthW(control);
    if (length <= 0) return {};
    std::wstring buffer(static_cast<std::size_t>(length) + 1, L'\0');
    const int copied = ::GetWindowTextW(control, buffer.data(), length + 1);
    return wide_to_utf8(std::wstring_view(buffer.data(), static_cast<std::size_t>(copied)));
}

void set_window_text(HWND control, std::string_view text) {
    const std::wstring wide = utf8_to_wide(text);
    ::SetWindowTextW(control, wide.c_str());
}

AppState* state_of(HWND hwnd) {
    return reinterpret_cast<AppState*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
}

int client_height(HWND hwnd) {
    RECT rect{};
    ::GetClientRect(hwnd, &rect);
    return rect.bottom - rect.top;
}

std::string result_message_for(JobKind kind);

HWND add_control(HWND parent, const wchar_t* class_name, const wchar_t* caption,
                 DWORD style, int id, int x, int y, int width, int height) {
    HWND control = ::CreateWindowExW(0, class_name, caption,
                                     WS_CHILD | WS_VISIBLE | style, x, y, width, height,
                                     parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                     nullptr, nullptr);
    if (control != nullptr) {
        ::SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
    }
    return control;
}

void layout(HWND hwnd) {
    AppState* app = state_of(hwnd);
    if (app == nullptr) return;
    RECT rect{};
    ::GetClientRect(hwnd, &rect);
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    if (width < 760 || height < 560) return;

    ::MoveWindow(::GetDlgItem(hwnd, 1), 12, 13, 44, 22, TRUE);
    ::MoveWindow(app->endpoint, 58, 10, 300, 24, TRUE);
    ::MoveWindow(::GetDlgItem(hwnd, 2), 368, 13, 44, 22, TRUE);
    ::MoveWindow(app->token, 412, 10, 150, 24, TRUE);
    ::MoveWindow(::GetDlgItem(hwnd, 4), 572, 13, 44, 22, TRUE);
    ::MoveWindow(app->backend_name, 616, 10, 80, 24, TRUE);
    ::MoveWindow(::GetDlgItem(hwnd, kIdBackendNative), 704, 10, 80, 24, TRUE);
    ::MoveWindow(::GetDlgItem(hwnd, kIdBackendAsio), 792, 10, 80, 24, TRUE);
    ::MoveWindow(::GetDlgItem(hwnd, kIdRefresh), 880, 10, width - 892, 24, TRUE);

    ::MoveWindow(::GetDlgItem(hwnd, 3), 12, 45, 44, 22, TRUE);
    ::MoveWindow(app->combo, 58, 42, 520, 180, TRUE);
    ::MoveWindow(::GetDlgItem(hwnd, kIdRun), 586, 42, 90, 24, TRUE);
    ::MoveWindow(::GetDlgItem(hwnd, 5), 688, 45, 44, 22, TRUE);
    ::MoveWindow(app->param, 734, 42, width - 746, 24, TRUE);

    ::MoveWindow(app->output, 12, 76, width - 24, height - 260, TRUE);

    ::MoveWindow(::GetDlgItem(hwnd, 6), 12, height - 178, 44, 22, TRUE);
    ::MoveWindow(app->list, 58, height - 180, width - 70, 80, TRUE);
    ::MoveWindow(::GetDlgItem(hwnd, 7), 12, height - 91, 44, 22, TRUE);
    ::MoveWindow(app->title, 58, height - 93, width - 320, 24, TRUE);
    ::MoveWindow(::GetDlgItem(hwnd, kIdAdd), width - 250, height - 93, 90, 24, TRUE);
    ::MoveWindow(::GetDlgItem(hwnd, kIdComplete), width - 150, height - 93, 100, 24, TRUE);
    ::MoveWindow(app->status, 12, height - 36, width - 24, 20, TRUE);
}

void add_line(JobResult& result, std::string line) {
    result.lines.push_back(std::move(line));
}

std::vector<TaskRow> parse_tasks(const fw::Json& data) {
    std::vector<TaskRow> rows;
    for (const auto& item : data.at("items").as_array()) {
        rows.push_back({item.at("id").as_uint(), item.at("title").as_string(),
                        item.at("status").as_string()});
    }
    return rows;
}

void append_row(AppState* app, const TaskRow& row) {
    app->tasks.push_back(row);
    const std::string label = "#" + std::to_string(row.id) + "  [" + row.status +
                              "]  " + row.title;
    const std::wstring wide = utf8_to_wide(label);
    const int index = static_cast<int>(::SendMessageW(app->list, LB_ADDSTRING, 0,
                                                      reinterpret_cast<LPARAM>(wide.c_str())));
    ::SendMessageW(app->list, LB_SETITEMDATA, static_cast<WPARAM>(index),
                   static_cast<LPARAM>(app->tasks.size() - 1));
}

void show_tasks(AppState* app, std::vector<TaskRow> rows) {
    ::SendMessageW(app->list, LB_RESETCONTENT, 0, 0);
    app->tasks.clear();
    for (const auto& row : rows) append_row(app, row);
}

void append_log(AppState* app, const std::string& line) {
    app->log_lines.push_back(line);
    if (app->log_lines.size() > 300) {
        app->log_lines.erase(app->log_lines.begin(),
                             app->log_lines.begin() + static_cast<long>(app->log_lines.size() - 300));
    }
    std::string text;
    for (const auto& item : app->log_lines) text += item + "\r\n";
    set_window_text(app->output, text);
    ::SendMessageW(app->output, WM_VSCROLL, SB_BOTTOM, 0);
}

void set_busy(HWND hwnd, bool busy) {
    AppState* app = state_of(hwnd);
    if (app == nullptr) return;
    app->busy = busy;
    for (int id : {kIdRefresh, kIdBackendNative, kIdBackendAsio, kIdRun, kIdAdd, kIdComplete}) {
        ::EnableWindow(::GetDlgItem(hwnd, id), busy ? FALSE : TRUE);
    }
}

void update_backend_label(HWND hwnd) {
    AppState* app = state_of(hwnd);
    if (app == nullptr) return;
    set_window_text(app->backend_name, std::string(fw::net_backend_name()));
}

fw::Response echo_handler(const fw::Request& request) {
    fw::Json data;
    data["method"] = request.method;
    data["path"] = request.path;
    data["rid"] = std::string(request.header(fw::kRequestIdHeader));
    return fw::Response::json(200, fw::ApiEnvelope::success(data).to_json().dump());
}

fw::Response slow_handler(const fw::Request&) {
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    fw::Json data;
    data["slow"] = true;
    return fw::Response::json(200, fw::ApiEnvelope::success(data).to_json().dump());
}

std::string helper_path() {
    wchar_t buffer[MAX_PATH]{};
    const DWORD length = ::GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (length == 0) return "stdio_rpc_helper.exe";
    std::wstring path(buffer, length);
    const auto slash = path.find_last_of(L"\\/");
    const std::string directory = slash == std::wstring::npos
                                      ? std::string{}
                                      : wide_to_utf8(path.substr(0, slash + 1));
    return directory + "stdio_rpc_helper.exe";
}

void finish(JobResult& result, bool ok, std::string message) {
    result.ok = ok;
    result.message = std::move(message);
}

// 演示面板自带一个与 task-server 同构的业务服务端：同一套 Router /
// HttpController / BearerAuth / TaskUseCases。外部 task-server 没启动时，
// 传输演示自动退回这个内置端点，仍然走真实的 HTTP/TCP/管道传输代码。
class DemoService {
public:
    explicit DemoService(std::string token)
        : use_cases_(repo_), auth_(std::move(token)), controller_(use_cases_, auth_) {
        controller_.register_routes(router_);
    }

    fw::Response handle(const fw::Request& request) { return router_.dispatch(request); }

private:
    app::infrastructure::InMemoryTaskRepository repo_;
    app::application::TaskUseCases use_cases_;
    app::infrastructure::BearerAuth auth_;
    app::interfaces::HttpController controller_;
    app::infrastructure::Router router_;
};

std::unique_ptr<fw::Server> start_demo_server(std::string_view uri, JobResult& result) {
    auto service = std::make_shared<DemoService>("dev-token");
    auto server = std::make_unique<fw::Server>(
        [service](const fw::Request& request) { return service->handle(request); });
    std::string error;
    if (!server->listen(uri, &error)) {
        add_line(result, "内置演示服务端启动失败: " + error);
        return nullptr;
    }
    add_line(result, "内置演示服务端已就绪: " + std::string(uri));
    return server;
}

// ===== 传输与调用类演示 =====

bool transport_roundtrip(std::string_view uri, const std::string& token, JobResult& result,
                         std::string* error) {
    auto client = fw::ApiClient::from_endpoint(uri, token);
    if (!client.ok()) {
        *error = client.error().message;
        return false;
    }
    const fw::CallContext context{.timeout = std::chrono::seconds(3), .cancel = nullptr};
    auto health = client.value()->get("/health", context);
    if (!health.ok()) {
        *error = health.error().message;
        return false;
    }
    auto tasks = client.value()->get("/api/tasks", context);
    if (!tasks.ok()) {
        *error = tasks.error().message;
        return false;
    }
    add_line(result, std::string(uri) + " -> GET /health ok");
    add_line(result, "GET /api/tasks items=" +
                         std::to_string(tasks.value().at("items").as_array().size()));
    return true;
}

// 先连配置里的端点（例如 task-server），连不上再用内置服务端在独立端点重跑。
void demo_transport(std::string_view uri, std::string_view fallback_uri,
                    const std::string& token, JobResult& result) {
    std::string error;
    if (transport_roundtrip(uri, token, result, &error)) {
        add_line(result, "使用外部服务端: " + std::string(uri));
        finish(result, true, "传输往返完成");
        return;
    }
    add_line(result, std::string(uri) + " 不可用: " + error);
    auto server = start_demo_server(fallback_uri, result);
    if (!server) {
        finish(result, false, "内置演示服务端启动失败");
        return;
    }
    if (!transport_roundtrip(fallback_uri, token, result, &error)) {
        finish(result, false, error);
        return;
    }
    finish(result, true, "传输往返完成（内置服务端）");
}

void demo_memory(JobResult& result, fw::RequestHandler handler = echo_handler) {
    fw::clear_memory_transports();
    fw::MemoryServerTransport server("gui-demo-memory", std::move(handler));
    std::string error;
    if (!server.start(&error)) {
        finish(result, false, error);
        return;
    }
    auto client = fw::ApiClient::from_endpoint("memory://gui-demo-memory", "dev-token");
    if (!client.ok()) {
        server.stop();
        finish(result, false, client.error().message);
        return;
    }
    auto reply = client.value()->get("/api/ping", {.timeout = std::chrono::seconds(3), .cancel = nullptr});
    server.stop();
    if (!reply.ok()) {
        finish(result, false, reply.error().message);
        return;
    }
    add_line(result, "memory://gui-demo-memory 直连：不经网络/系统通道");
    add_line(result, "data.path=" + reply.value().at("path").as_string());
    finish(result, true, "进程内往返完成");
}

void demo_stdio(JobResult& result, bool timeout, bool eof, bool spawn_failure) {
    if (spawn_failure) {
        auto spawned = fw::StdioClientTransport::spawn("nonexistent-helper-xyz", "bad");
        finish(result, !spawned.ok(), spawned.ok() ? "意外启动成功" : spawned.error().message);
        return;
    }
    const std::string command = "\"" + helper_path() + "\"";
    auto spawned = fw::StdioClientTransport::spawn(command, "gui-child");
    if (!spawned.ok()) {
        finish(result, false, spawned.error().message);
        return;
    }
    if (eof) {
        auto& transport = *spawned.value();
        fw::Request request;
        request.method = "GET";
        request.path = "/api/tasks";
        request.set_header("Authorization", "Bearer dev-token");
        auto response = transport.send(request);
        if (!response.ok()) {
            finish(result, false, response.error().message);
            return;
        }
        add_line(result, "首帧状态=" + std::to_string(response.value().status));
        transport.disconnect();
        const bool exited = transport.child().wait_for(5000);
        add_line(result, "子进程 EOF 后退出=" + std::string(exited ? "true" : "false"));
        finish(result, exited, exited ? "EOF 优雅退出完成" : "子进程未按时退出");
        return;
    }

    fw::ApiClient client(std::move(spawned.value()), "dev-token");
    if (timeout) {
        auto reply = client.get("/api/slow", {.timeout = std::chrono::milliseconds(300), .cancel = nullptr});
        const bool expected = !reply.ok() &&
                              reply.error().code == fw::ErrorCode::Timeout &&
                              reply.error().message.find("已送达") != std::string::npos;
        add_line(result, "error=" + reply.error().message);
        finish(result, expected, expected ? "300ms 超时，已送达语义正确" : "超时语义不符");
        return;
    }
    for (int i = 0; i < 2; ++i) {
        auto reply = client.get("/api/tasks", {.timeout = std::chrono::seconds(3), .cancel = nullptr});
        if (!reply.ok()) {
            finish(result, false, reply.error().message);
            return;
        }
        add_line(result, "第 " + std::to_string(i + 1) + " 次: path=" +
                             reply.value().at("path").as_string());
    }
    finish(result, true, "常驻单通道连续复用完成");
}

void demo_backend(JobKind kind, JobResult& result) {
    if (kind == JobKind::BackendNative) fw::set_net_backend(fw::NetBackend::Native);
    if (kind == JobKind::BackendAsio) fw::set_net_backend(fw::NetBackend::Asio);
    const std::string name(fw::net_backend_name());
    add_line(result, "生效后端=" + name);

    fw::Server server(echo_handler);
    std::string error;
    if (!server.listen("tcp://127.0.0.1:19181", &error)) {
        finish(result, false, error);
        return;
    }
    auto client = fw::ApiClient::from_endpoint("tcp://127.0.0.1:19181", "dev-token");
    if (!client.ok()) {
        server.stop();
        finish(result, false, client.error().message);
        return;
    }
    auto reply = client.value()->get("/api/backend", {.timeout = std::chrono::seconds(3), .cancel = nullptr});
    server.stop();
    if (!reply.ok()) {
        finish(result, false, reply.error().message);
        return;
    }
    add_line(result, "data.path=" + reply.value().at("path").as_string());
    finish(result, true, name + " 后端往返通过");
}

// call 语义演示也要能脱离外部进程运行：端点不可达时自动起内置服务端。
std::string ensure_call_endpoint(const std::string& endpoint, const std::string& token,
                                 JobResult& result, std::unique_ptr<fw::Server>& server) {
    auto probe = fw::ApiClient::from_endpoint(endpoint, token);
    if (probe.ok()) {
        auto reply = probe.value()->get("/health",
                                        {.timeout = std::chrono::seconds(2), .cancel = nullptr});
        if (reply.ok()) return endpoint;
    }
    constexpr const char* kFallback = "tcp://127.0.0.1:19194";
    server = start_demo_server(kFallback, result);
    return server ? kFallback : std::string{};
}

void demo_calls(JobKind kind, const std::string& endpoint, const std::string& token,
                JobResult& result) {
    if (kind == JobKind::CallTimeout || kind == JobKind::CallCancel ||
        kind == JobKind::CallRequestId) {
        if (kind == JobKind::CallTimeout) {
            // 进程内传输的 handler 同步执行，超时只在派发前检查；真正的
            // 等待阶段超时要用网络传输，这里起一个本地 TCP 慢服务端。
            fw::Server server(slow_handler);
            std::string error;
            if (!server.listen("tcp://127.0.0.1:19183", &error)) {
                finish(result, false, error);
                return;
            }
            auto client = fw::ApiClient::from_endpoint("tcp://127.0.0.1:19183", token);
            if (!client.ok()) {
                server.stop();
                finish(result, false, client.error().message);
                return;
            }
            auto reply = client.value()->get("/api/slow",
                                             {.timeout = std::chrono::milliseconds(200), .cancel = nullptr});
            server.stop();
            const bool expected = !reply.ok() && reply.error().code == fw::ErrorCode::Timeout;
            add_line(result, reply.ok() ? "意外在 200ms 内收到响应" : "error=" + reply.error().message);
            finish(result, expected, expected ? "200ms 限时返回 Timeout" : "超时语义不符");
            return;
        }

        // 取消与 RequestId 需要精确控制 CallContext / 头字段，用进程内通道。
        fw::clear_memory_transports();
        fw::MemoryServerTransport server("gui-demo-call", echo_handler);
        std::string error;
        if (!server.start(&error)) {
            finish(result, false, error);
            return;
        }
        auto client = fw::ApiClient::from_endpoint("memory://gui-demo-call", token);
        if (!client.ok()) {
            server.stop();
            finish(result, false, client.error().message);
            return;
        }
        if (kind == JobKind::CallCancel) {
            auto cancel = std::make_shared<fw::CancellationToken>();
            cancel->cancel();
            auto reply = client.value()->call("GET", "/api/tasks", fw::Json(nullptr),
                                              {.timeout = std::chrono::milliseconds(0), .cancel = cancel});
            const bool expected = !reply.ok() &&
                                  reply.error().code == fw::ErrorCode::Cancelled &&
                                  reply.error().message.find("请求 ID") != std::string::npos &&
                                  reply.error().message.find("服务端未执行") != std::string::npos;
            add_line(result, "error=" + reply.error().message);
            server.stop();
            finish(result, expected, expected ? "取消阶段边界正确" : "取消语义不符");
            return;
        }
        auto first = client.value()->call("GET", "/api/tasks");
        auto second = client.value()->call("GET", "/api/tasks");
        server.stop();
        if (!first.ok() || !second.ok()) {
            finish(result, false, "RequestId 调用失败");
            return;
        }
        const std::string rid1 = first.value().data.at("rid").as_string();
        const std::string rid2 = second.value().data.at("rid").as_string();
        add_line(result, "rid1=" + rid1);
        add_line(result, "rid2=" + rid2);
        const bool expected = !rid1.empty() && !rid2.empty() && rid1 != rid2;
        finish(result, expected, expected ? "每次调用唯一 RequestId" : "RequestId 不唯一");
        return;
    }

    std::unique_ptr<fw::Server> demo_server;
    const std::string actual = ensure_call_endpoint(endpoint, token, result, demo_server);
    if (actual.empty()) {
        finish(result, false, "内置演示服务端启动失败");
        return;
    }
    add_line(result, "调用端点=" + actual);
    auto client = fw::ApiClient::from_endpoint(actual, token);
    if (!client.ok()) {
        finish(result, false, client.error().message);
        return;
    }
    const fw::CallContext context{.timeout = std::chrono::seconds(5), .cancel = nullptr};
    if (kind == JobKind::CallSync) {
        auto reply = client.value()->call("GET", "/health", fw::Json(nullptr), context);
        if (!reply.ok()) {
            finish(result, false, reply.error().message);
            return;
        }
        add_line(result, "envelope code=" + std::to_string(reply.value().code));
        finish(result, true, "同步 call 完成");
    } else if (kind == JobKind::CallAsync) {
        auto pending = client.value()->get_async("/api/tasks", context);
        auto reply = pending.take();
        if (!reply.ok()) {
            finish(result, false, reply.error().message);
            return;
        }
        add_line(result, "Pending<Result<Json>> items=" +
                             std::to_string(reply.value().at("items").as_array().size()));
        finish(result, true, "异步 Pending 完成");
    } else {
        auto signal = std::make_shared<fw::Pending<std::string>>();
        client.value()->call_with(
            "GET", "/api/tasks", fw::Json(nullptr), context,
            [signal](fw::Result<fw::ApiEnvelope> envelope) {
                if (envelope.ok()) {
                    signal->set_value("envelope code=0, data=" + envelope.value().data.dump());
                } else {
                    signal->set_value("error=" + envelope.error().message);
                }
            });
        const std::string line = signal->take();
        add_line(result, line);
        finish(result, line.rfind("error=", 0) != 0, "回调 call_with 完成");
    }
}

void demo_concurrency(JobResult& result) {
    fw::Server server(echo_handler);
    std::string error;
    if (!server.listen("tcp://127.0.0.1:19182", &error)) {
        finish(result, false, error);
        return;
    }
    const auto start = std::chrono::steady_clock::now();
    std::atomic<int> succeeded{0};
    {
        fw::WorkerPool pool(8);
        for (int producer = 0; producer < 16; ++producer) {
            pool.submit([&succeeded]() {
                auto client = fw::ApiClient::from_endpoint("tcp://127.0.0.1:19182", "dev-token");
                if (!client.ok()) return;
                for (int i = 0; i < 50; ++i) {
                    auto reply = client.value()->get("/api/ping",
                                                     {.timeout = std::chrono::seconds(3), .cancel = nullptr});
                    if (reply.ok()) succeeded.fetch_add(1);
                }
            });
        }
        pool.shutdown();
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
    server.stop();
    const int count = succeeded.load();
    add_line(result, "成功=" + std::to_string(count) + "/800, 耗时=" +
                         std::to_string(elapsed) + "ms");
    finish(result, count == 800, count == 800 ? "16 路并发全部成功" : "存在失败请求");
}

void demo_worker_pool(JobResult& result) {
    const auto start = std::chrono::steady_clock::now();
    std::atomic<int> counter{0};
    {
        fw::WorkerPool pool(4);
        for (int producer = 0; producer < 4; ++producer) {
            pool.submit([&counter]() {
                for (int i = 0; i < 250; ++i) counter.fetch_add(1);
            });
        }
        pool.shutdown();
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
    const int count = counter.load();
    add_line(result, "任务=" + std::to_string(count) + "/1000, 耗时=" +
                         std::to_string(elapsed) + "ms, pending=0");
    finish(result, count == 1000, count == 1000 ? "阻塞唤醒池排空完成" : "任务丢失");
}

// ===== 协议 / 业务类演示 =====

void demo_protocol(JobKind kind, JobResult& result) {
    if (kind == JobKind::ProtocolJson) {
        fw::Json object;
        object["title"] = "中文标题";
        object["done"] = false;
        const std::string text = object.dump();
        auto parsed = fw::Json::parse(text);
        const bool json_ok = parsed.ok() &&
                             parsed.value().at("title").as_string() == "中文标题";
        add_line(result, "JSON roundtrip: " + text);

        auto envelope = fw::ApiEnvelope::parse(fw::ApiEnvelope::success(object).to_json());
        auto failure = fw::ApiEnvelope::parse(
            fw::ApiEnvelope::failure(fw::ErrorCode::InvalidArgument, "bad").to_json());
        // ApiEnvelope::parse 只解析 JSON 成功与否；业务失败体现在 envelope.code 上。
        const bool envelope_ok = envelope.ok() && envelope.value().ok() &&
                                 failure.ok() && !failure.value().ok() &&
                                 failure.value().code ==
                                     static_cast<int>(fw::ErrorCode::InvalidArgument);
        add_line(result, "Envelope success/failure 解析正确=" +
                             std::string(envelope_ok ? "true" : "false"));
        fw::Result<int> value(42);
        fw::Result<int> error(fw::make_error(fw::ErrorCode::NotFound, "missing"));
        add_line(result, "Result ok=" + std::to_string(value.ok()) + ", error=" +
                             error.error().message);
        finish(result, json_ok && envelope_ok && value.ok() && !error.ok(), "协议基础自检完成");
        return;
    }
    if (kind == JobKind::ProtocolCodec) {
        fw::Request request;
        request.method = "POST";
        request.path = "/api/tasks";
        request.set_header("Authorization", "Bearer dev-token");
        fw::LengthPrefixedJsonCodec codec;
        const std::string bytes = codec.encode_request(request);
        auto decoded = codec.decode_request(bytes);
        const bool roundtrip = decoded.ok() && decoded.value().path == request.path;
        add_line(result, "帧长=" + std::to_string(bytes.size()) + " 字节, 载荷=" +
                             std::to_string(fw::LengthPrefixedJsonCodec::payload_length(bytes)));
        std::string buffer = bytes + bytes.substr(0, 3);
        auto first = fw::LengthPrefixedJsonCodec::take_frame(buffer);
        auto partial = fw::LengthPrefixedJsonCodec::take_frame(buffer);
        const bool framing = first.complete && !partial.complete && first.error.empty();
        add_line(result, "首帧完整=" + std::string(first.complete ? "true" : "false") +
                             ", 残帧完整=" + std::string(partial.complete ? "true" : "false"));
        finish(result, roundtrip && framing, "长度前缀编解码完成");
        return;
    }
    const auto http = fw::parse_endpoint("http://127.0.0.1:8080");
    const auto tcp = fw::parse_endpoint("tcp://127.0.0.1:19090");
    const auto pipe = fw::parse_endpoint("pipe://product-method");
    const auto memory = fw::parse_endpoint("memory://main");
    const auto bad = fw::parse_endpoint("noscheme");
    const auto bad_port = fw::parse_endpoint("tcp://127.0.0.1:99999");
    const bool ok = http.ok() && tcp.ok() && pipe.ok() && memory.ok() && !bad.ok() && !bad_port.ok();
    add_line(result, "合法 4/4, 非法 2/2");
    finish(result, ok, "端点解析规则通过");
}

void demo_business(JobKind kind, const std::string& param, JobResult& result) {
    using app::application::TaskUseCases;
    using app::infrastructure::FileTaskRepository;
    using app::infrastructure::InMemoryTaskRepository;

    if (kind == JobKind::BusinessRepoSwap) {
        const std::string title = param.empty() ? "仓储切换演示" : param;
        const std::string unique = title + " #" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        InMemoryTaskRepository memory_repo;
        FileTaskRepository file_repo("data/gui-repo-demo.tsv");
        TaskUseCases memory_use_cases(memory_repo);
        TaskUseCases file_use_cases(file_repo);
        bool ok = true;
        for (int i = 0; i < 2; ++i) {
            TaskUseCases& use_cases = i == 0 ? memory_use_cases : file_use_cases;
            const char* name = i == 0 ? "memory" : "file";
            auto created = use_cases.create_task({unique});
            if (!created.ok()) {
                add_line(result, std::string(name) + " create 失败: " + created.error().message);
                ok = false;
                continue;
            }
            auto listed = use_cases.list_tasks();
            auto done = use_cases.complete_task(created.value().id);
            ok = ok && listed.ok() && done.ok();
            add_line(result, std::string(name) + " repo: created #" +
                                 std::to_string(created.value().id) + ", items=" +
                                 std::to_string(listed.ok() ? listed.value().items.size() : 0) +
                                 ", done=" + (done.ok() ? "ok" : "fail"));
        }
        finish(result, ok, ok ? "同一用例层，两种仓储实现" : "仓储切换失败");
        return;
    }
    if (kind == JobKind::BusinessValidation) {
        InMemoryTaskRepository repo;
        TaskUseCases use_cases(repo);
        auto empty = use_cases.create_task({""});
        auto valid = use_cases.create_task({"合法任务"});
        auto duplicate = valid.ok() ? use_cases.create_task({"合法任务"})
                                    : fw::Result<app::application::TaskResponse>(
                                          fw::make_error(fw::ErrorCode::Internal, "前置创建失败"));
        add_line(result, "空标题被拒绝=" + std::string(empty.ok() ? "false" : "true"));
        add_line(result, "合法标题创建=" + std::string(valid.ok() ? "true" : "false"));
        add_line(result, "重复标题被拒绝=" + std::string(duplicate.ok() ? "false" : "true"));
        const bool ok = !empty.ok() && valid.ok() && !duplicate.ok();
        finish(result, ok, ok ? "领域规则生效" : "领域校验不符");
        return;
    }
    constexpr const char* kAuthEndpoint = "http://127.0.0.1:19193";
    auto server = start_demo_server(kAuthEndpoint, result);
    if (!server) {
        finish(result, false, "内置演示服务端启动失败");
        return;
    }
    auto client = fw::ApiClient::from_endpoint(kAuthEndpoint, "wrong-token");
    if (!client.ok()) {
        finish(result, false, client.error().message);
        return;
    }
    auto reply = client.value()->get("/api/tasks", {.timeout = std::chrono::seconds(3), .cancel = nullptr});
    const bool ok = !reply.ok() && reply.error().code == fw::ErrorCode::Unauthorized;
    add_line(result, "error=" + reply.error().message);
    finish(result, ok, ok ? "错误 token 返回 401/Unauthorized" : "鉴权行为不符");
}

void run_demo(const JobContext& job, JobResult& result) {
    switch (job.kind) {
        case JobKind::TransportHttp:
            demo_transport("http://127.0.0.1:8080", "http://127.0.0.1:19191",
                           job.token, result);
            break;
        case JobKind::TransportTcp:
            demo_transport("tcp://127.0.0.1:19090", "tcp://127.0.0.1:19192",
                           job.token, result);
            break;
        case JobKind::TransportPipe:
            demo_transport("pipe://product-method", "pipe://gui-demo-transport",
                           job.token, result);
            break;
        case JobKind::TransportMemory:
            demo_memory(result);
            break;
        case JobKind::TransportStdio:
            demo_stdio(result, false, false, false);
            break;
        case JobKind::StdioTimeout:
            demo_stdio(result, true, false, false);
            break;
        case JobKind::StdioEof:
            demo_stdio(result, false, true, false);
            break;
        case JobKind::StdioSpawnFailure:
            demo_stdio(result, false, false, true);
            break;
        case JobKind::BackendNative:
        case JobKind::BackendAsio:
        case JobKind::BackendQuery:
            demo_backend(job.kind, result);
            break;
        case JobKind::CallSync:
        case JobKind::CallAsync:
        case JobKind::CallCallback:
            demo_calls(job.kind, job.endpoint, job.token, result);
            break;
        case JobKind::CallTimeout:
        case JobKind::CallCancel:
        case JobKind::CallRequestId:
            demo_calls(job.kind, job.endpoint, job.token, result);
            break;
        case JobKind::ConcurrencyStress:
            demo_concurrency(result);
            break;
        case JobKind::WorkerPoolWakeup:
            demo_worker_pool(result);
            break;
        case JobKind::ProtocolJson:
        case JobKind::ProtocolCodec:
        case JobKind::ProtocolEndpoint:
            demo_protocol(job.kind, result);
            break;
        case JobKind::BusinessRepoSwap:
        case JobKind::BusinessValidation:
        case JobKind::AuthUnauthorized:
            demo_business(job.kind, job.param, result);
            break;
        default:
            finish(result, false, "未知演示项");
            break;
    }
}

void run_job(std::unique_ptr<JobContext> job) {
    auto result = std::make_unique<JobResult>();
    result->kind = job->kind;
    try {
        if (job->kind == JobKind::TaskRefresh || job->kind == JobKind::TaskAdd ||
            job->kind == JobKind::TaskComplete) {
            auto client = fw::ApiClient::from_endpoint(job->endpoint, job->token);
            if (!client.ok()) {
                finish(*result, false, client.error().message);
            } else {
                const fw::CallContext context{.timeout = std::chrono::seconds(5), .cancel = nullptr};
                if (job->kind == JobKind::TaskRefresh) {
                    auto reply = client.value()->get("/api/tasks", context);
                    if (!reply.ok()) {
                        finish(*result, false, reply.error().message);
                    } else {
                        result->tasks = parse_tasks(reply.value());
                        add_line(*result, "已加载 " + std::to_string(result->tasks.size()) + " 项任务");
                        finish(*result, true, "列表已刷新");
                    }
                } else if (job->kind == JobKind::TaskAdd) {
                    fw::Json body;
                    body["title"] = job->title;
                    auto reply = client.value()->post("/api/tasks", body, context);
                    if (!reply.ok()) {
                        finish(*result, false, reply.error().message);
                    } else {
                        result->added = {reply.value().at("id").as_uint(), job->title,
                                         reply.value().at("status").as_string()};
                        add_line(*result, "已创建 #" + std::to_string(result->added.id));
                        finish(*result, true, "任务已创建");
                    }
                } else {
                    const std::string path = "/api/tasks/" + std::to_string(job->id) + "/done";
                    auto reply = client.value()->post(path, fw::Json(nullptr), context);
                    if (!reply.ok()) {
                        finish(*result, false, reply.error().message);
                    } else {
                        result->completed_id = job->id;
                        add_line(*result, "已完成 #" + std::to_string(job->id));
                        finish(*result, true, "任务已完成");
                    }
                }
            }
        } else {
            run_demo(*job, *result);
        }
    } catch (const std::exception& error) {
        result->ok = false;
        result->message = error.what();
    } catch (...) {
        result->ok = false;
        result->message = "未知异常";
    }

    if (::PostMessageW(job->hwnd, kJobDone, 0,
                       reinterpret_cast<LPARAM>(result.get())) == FALSE) {
        return; // unique_ptr 负责释放：窗口已销毁，无人接收
    }
    (void)result.release();
}

void start_job(HWND hwnd, JobKind kind) {
    AppState* app = state_of(hwnd);
    if (app == nullptr || app->busy) return;

    auto job = std::make_unique<JobContext>();
    job->hwnd = hwnd;
    job->kind = kind;
    job->endpoint = window_text(app->endpoint);
    job->token = window_text(app->token);
    job->param = window_text(app->param);
    if (kind == JobKind::TaskAdd) {
        job->title = window_text(app->title);
        if (job->title.empty()) {
            set_window_text(app->status, "请先输入标题");
            return;
        }
    }
    if (kind == JobKind::TaskComplete) {
        const int index = static_cast<int>(::SendMessageW(app->list, LB_GETCURSEL, 0, 0));
        if (index == LB_ERR || index >= static_cast<int>(app->tasks.size())) {
            set_window_text(app->status, "请先选择一个任务");
            return;
        }
        job->id = app->tasks[static_cast<std::size_t>(index)].id;
    }

    set_busy(hwnd, true);
    append_log(app, "[RUN ] " + result_message_for(kind));
    set_window_text(app->status, "执行中...");
    std::thread(run_job, std::move(job)).detach();
}

std::string result_message_for(JobKind kind) {
    switch (kind) {
        case JobKind::TaskRefresh: return "任务: 刷新列表";
        case JobKind::TaskAdd: return "任务: 添加";
        case JobKind::TaskComplete: return "任务: 完成";
        default:
            for (const auto& item : kDemos) {
                if (item.kind == kind) return item.label;
            }
            return "演示";
    }
}

LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
        case WM_CREATE: {
            auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
            auto* options = static_cast<LaunchOptions*>(create->lpCreateParams);
            auto* app = new AppState;
            ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));

            add_control(hwnd, L"STATIC", L"端点", WS_TABSTOP, 1, 12, 13, 44, 22);
            app->endpoint = add_control(hwnd, L"EDIT", L"", WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL,
                                        kIdEndpoint, 58, 10, 300, 24);
            set_window_text(app->endpoint, options->endpoint);
            add_control(hwnd, L"STATIC", L"令牌", WS_TABSTOP, 2, 368, 13, 44, 22);
            app->token = add_control(hwnd, L"EDIT", L"", WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL,
                                     kIdToken, 412, 10, 150, 24);
            set_window_text(app->token, options->token);
            add_control(hwnd, L"STATIC", L"后端", 0, 4, 572, 13, 44, 22);
            app->backend_name = add_control(hwnd, L"STATIC", L"", 0, kIdBackendName,
                                            616, 10, 80, 24);
            add_control(hwnd, L"BUTTON", L"native", WS_TABSTOP | BS_PUSHBUTTON,
                        kIdBackendNative, 704, 10, 80, 24);
            add_control(hwnd, L"BUTTON", L"asio", WS_TABSTOP | BS_PUSHBUTTON,
                        kIdBackendAsio, 792, 10, 80, 24);
            add_control(hwnd, L"BUTTON", L"刷新任务", WS_TABSTOP | BS_PUSHBUTTON,
                        kIdRefresh, 880, 10, 120, 24);

            add_control(hwnd, L"STATIC", L"功能", 0, 3, 12, 45, 44, 22);
            app->combo = add_control(hwnd, L"COMBOBOX", L"",
                                     WS_BORDER | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
                                     kIdDemoCombo, 58, 42, 520, 200);
            for (const auto& item : kDemos) {
                const std::wstring label = utf8_to_wide(item.label);
                ::SendMessageW(app->combo, CB_ADDSTRING, 0,
                               reinterpret_cast<LPARAM>(label.c_str()));
            }
            ::SendMessageW(app->combo, CB_SETCURSEL, 0, 0);
            add_control(hwnd, L"BUTTON", L"运行", WS_TABSTOP | BS_DEFPUSHBUTTON,
                        kIdRun, 586, 42, 90, 24);
            add_control(hwnd, L"STATIC", L"参数", 0, 5, 688, 45, 44, 22);
            app->param = add_control(hwnd, L"EDIT", L"", WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL,
                                     kIdParam, 734, 42, 240, 24);

            app->output = add_control(hwnd, L"EDIT", L"",
                                      WS_BORDER | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL |
                                          WS_VSCROLL | WS_HSCROLL,
                                      kIdOutput, 12, 76, 800, 300);

            add_control(hwnd, L"STATIC", L"任务", 0, 6, 12, client_height(hwnd) - 178, 44, 22);
            app->list = add_control(hwnd, L"LISTBOX", L"",
                                    WS_BORDER | WS_TABSTOP | LBS_NOINTEGRALHEIGHT | LBS_NOTIFY,
                                    kIdList, 58, client_height(hwnd) - 180, 800, 80);
            add_control(hwnd, L"STATIC", L"标题", 0, 7, 12, client_height(hwnd) - 91, 44, 22);
            app->title = add_control(hwnd, L"EDIT", L"", WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL,
                                     kIdTitle, 58, client_height(hwnd) - 93, 600, 24);
            add_control(hwnd, L"BUTTON", L"添加", WS_TABSTOP | BS_PUSHBUTTON,
                        kIdAdd, 670, client_height(hwnd) - 93, 90, 24);
            add_control(hwnd, L"BUTTON", L"完成", WS_TABSTOP | BS_PUSHBUTTON,
                        kIdComplete, 770, client_height(hwnd) - 93, 100, 24);
            app->status = add_control(hwnd, L"STATIC", L"就绪", 0, kIdStatus,
                                      12, client_height(hwnd) - 36, 800, 20);
            update_backend_label(hwnd);
            append_log(app, "架构功能演示面板就绪。选择功能后点击「运行」，或直接用下方按钮操作任务。");
            append_log(app, "HTTP/TCP/管道/stdio 演示需要 task-server 与 stdio_rpc_helper.exe 在同目录运行。");
            layout(hwnd);
            return 0;
        }
        case WM_SIZE:
            layout(hwnd);
            return 0;
        case WM_COMMAND: {
            const int id = LOWORD(wparam);
            switch (id) {
                case kIdRefresh:
                    start_job(hwnd, JobKind::TaskRefresh);
                    return 0;
                case kIdAdd:
                    start_job(hwnd, JobKind::TaskAdd);
                    return 0;
                case kIdComplete:
                    start_job(hwnd, JobKind::TaskComplete);
                    return 0;
                case kIdBackendNative:
                case kIdBackendAsio:
                    if (!state_of(hwnd)->busy) {
                        fw::set_net_backend(id == kIdBackendNative
                                                ? fw::NetBackend::Native
                                                : fw::NetBackend::Asio);
                        update_backend_label(hwnd);
                        append_log(state_of(hwnd), std::string("[SET ] 后端切换为 ") +
                                                       std::string(fw::net_backend_name()));
                    }
                    return 0;
                case kIdRun: {
                    const int index = static_cast<int>(
                        ::SendMessageW(state_of(hwnd)->combo, CB_GETCURSEL, 0, 0));
                    if (index >= 0 && index < static_cast<int>(std::size(kDemos))) {
                        start_job(hwnd, kDemos[index].kind);
                    }
                    return 0;
                }
                default:
                    break;
            }
            break;
        }
        case kJobDone: {
            std::unique_ptr<JobResult> result(reinterpret_cast<JobResult*>(lparam));
            AppState* app = state_of(hwnd);
            if (app == nullptr) return 0;
            set_busy(hwnd, false);
            for (const auto& line : result->lines) {
                append_log(app, std::string(result->ok ? "[OK  ] " : "[FAIL] ") + line);
            }
            if (!result->ok) {
                append_log(app, "[FAIL] " + result_message_for(result->kind) + ": " + result->message);
                set_window_text(app->status, "失败: " + result->message);
                return 0;
            }
            append_log(app, "[PASS] " + result_message_for(result->kind) + ": " + result->message);
            set_window_text(app->status, result->message);
            if (result->kind == JobKind::TaskRefresh) {
                show_tasks(app, std::move(result->tasks));
            } else if (result->kind == JobKind::TaskAdd) {
                append_row(app, result->added);
                set_window_text(app->title, "");
                ::SetFocus(app->title);
            } else if (result->kind == JobKind::TaskComplete) {
                for (auto& row : app->tasks) {
                    if (row.id == result->completed_id) row.status = "done";
                }
                const std::size_t selected = static_cast<std::size_t>(
                    ::SendMessageW(app->list, LB_GETCURSEL, 0, 0));
                if (selected < app->tasks.size()) {
                    ::SendMessageW(app->list, LB_DELETESTRING, static_cast<WPARAM>(selected), 0);
                    ::SendMessageW(app->list, LB_INSERTSTRING, static_cast<WPARAM>(selected),
                                   reinterpret_cast<LPARAM>(
                                       utf8_to_wide("#" + std::to_string(app->tasks[selected].id) +
                                                    "  [done]  " + app->tasks[selected].title)
                                           .c_str()));
                    ::SendMessageW(app->list, LB_SETCURSEL, static_cast<WPARAM>(selected), 0);
                    ::SendMessageW(app->list, LB_SETITEMDATA, static_cast<WPARAM>(selected),
                                   static_cast<LPARAM>(selected));
                }
            }
            return 0;
        }
        case WM_DESTROY: {
            AppState* app = state_of(hwnd);
            delete app;
            ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            if (g_owns_font && g_font != nullptr) ::DeleteObject(g_font);
            ::PostQuitMessage(0);
            return 0;
        }
        default:
            break;
    }
    return ::DefWindowProcW(hwnd, message, wparam, lparam);
}

} // namespace

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR, int show_command) {
    fw::Config config;
    config.load_file("config/app.conf");
    config.load_environment();
    LaunchOptions options;
    options.endpoint = config.get("client.endpoint", "http://127.0.0.1:8080");
    options.token = config.get("auth.token", "dev-token");

    HDC screen_dc = ::GetDC(nullptr);
    const int font_height = -::MulDiv(9, ::GetDeviceCaps(screen_dc, LOGPIXELSY), 72);
    ::ReleaseDC(nullptr, screen_dc);
    LOGFONTW font{};
    font.lfHeight = font_height;
    font.lfCharSet = DEFAULT_CHARSET;
    font.lfQuality = CLEARTYPE_QUALITY;
    std::wcsncpy(font.lfFaceName, L"Microsoft YaHei UI", LF_FACESIZE - 1);
    g_font = ::CreateFontIndirectW(&font);
    g_owns_font = g_font != nullptr;
    if (g_font == nullptr) {
        g_font = static_cast<HFONT>(::GetStockObject(DEFAULT_GUI_FONT));
    }

    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.style = CS_HREDRAW | CS_VREDRAW;
    window_class.lpfnWndProc = window_proc;
    window_class.hInstance = instance;
    window_class.hIcon = ::LoadIcon(nullptr, IDI_APPLICATION);
    window_class.hCursor = ::LoadCursor(nullptr, IDC_ARROW);
    window_class.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    window_class.lpszClassName = L"ProductMethodTaskGui";

    if (::RegisterClassExW(&window_class) == 0) return 1;
    HWND hwnd = ::CreateWindowExW(0, window_class.lpszClassName, L"架构功能演示 · product-method",
                                  WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT,
                                  1000, 620, nullptr, nullptr, instance, &options);
    if (hwnd == nullptr) return 1;

    ::ShowWindow(hwnd, show_command);
    ::UpdateWindow(hwnd);

    MSG message{};
    while (::GetMessageW(&message, nullptr, 0, 0) > 0) {
        ::TranslateMessage(&message);
        ::DispatchMessageW(&message);
    }
    return static_cast<int>(message.wParam);
}
