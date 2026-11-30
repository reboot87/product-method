#include "framework/net/transport_memory.hpp"

#include <chrono>
#include <map>
#include <mutex>
#include <utility>

#include "socket_util.hpp"

namespace fw {
namespace {

std::mutex& registry_mutex() {
    static std::mutex mutex;
    return mutex;
}

std::map<std::string, RequestHandler>& registry() {
    static std::map<std::string, RequestHandler> channels;
    return channels;
}

} // namespace

MemoryClientTransport::MemoryClientTransport(std::string name) : name_(std::move(name)) {}

std::string MemoryClientTransport::endpoint() const { return "memory://" + name_; }

// 进程内直连：没有可中断的阻塞 I/O，取消是协作式的——
// 派发前检查令牌/截止时间；handler 一旦执行不可抢占，
// 长任务应在业务层自行感知取消令牌（FRAMEWORK.md 4.5）。
Result<Response> MemoryClientTransport::send(const Request& request, const CallContext& ctx) {
    if (ctx.cancel && ctx.cancel->is_cancelled()) {
        return make_error(ErrorCode::Cancelled, "调用已取消");
    }
    if (ctx.timeout.count() > 0 &&
        detail::expired(detail::deadline_after_ms(static_cast<long>(ctx.timeout.count())))) {
        return make_error(ErrorCode::Timeout, "调用已超过截止时间");
    }

    RequestHandler handler;
    {
        std::lock_guard<std::mutex> lock(registry_mutex());
        const auto it = registry().find(name_);
        if (it == registry().end()) {
            return make_error(ErrorCode::NetworkError,
                              "进程内通道不存在: " + name_);
        }
        handler = it->second;
    }
    try {
        return handler(request);
    } catch (...) {
        return make_error(ErrorCode::Internal, "handler 抛出异常");
    }
}

MemoryServerTransport::MemoryServerTransport(std::string name, RequestHandler handler)
    : name_(std::move(name)), handler_(std::move(handler)) {}

MemoryServerTransport::~MemoryServerTransport() { stop(); }

bool MemoryServerTransport::start(std::string* error) {
    std::lock_guard<std::mutex> lock(registry_mutex());
    if (registry().count(name_) != 0) {
        if (error) *error = "进程内通道已存在: " + name_;
        return false;
    }
    registry()[name_] = handler_;
    running_ = true;
    return true;
}

void MemoryServerTransport::stop() {
    if (!running_) return;
    running_ = false;
    std::lock_guard<std::mutex> lock(registry_mutex());
    registry().erase(name_);
}

std::string MemoryServerTransport::endpoint() const { return "memory://" + name_; }

void clear_memory_transports() {
    std::lock_guard<std::mutex> lock(registry_mutex());
    registry().clear();
}

} // namespace fw
