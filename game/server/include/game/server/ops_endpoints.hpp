#pragma once

// 运维端点：健康检查与指标暴露（方案 2.7）。
//
//   /healthz  存活探针：进程还在跑就返回 200。
//             语义是「进程没死」，不检查依赖——依赖故障时重启进程也没用。
//   /readyz   就绪探针：服务端可以接流量了才返回 200。
//             语义是「能服务」，配置没加载、数据库打不开就不算就绪。
//             编排系统据此决定是否把流量切过来。
//   /metrics  Prometheus 指标抓取端点。
//
// 纯逻辑：只产出 HTTP 响应内容与状态码，不碰 socket。
// 传输由组合根接到 HTTP 服务上。

#include <string>

#include "framework/net/http.hpp"
#include "game/server/metrics_source.hpp"

namespace game::server {

// 运维端点处理器。
class OpsEndpoints {
public:
    // 指标来源：由组合根注入（实现 MetricsSource 接口）。
    explicit OpsEndpoints(MetricsSource* metrics) : metrics_(metrics) {}

    // 就绪状态的设置者：组合根在启动完成/停止时调用。
    void set_ready(bool ready) noexcept { ready_ = ready; }
    bool ready() const noexcept { return ready_; }

    // 处理请求：路由到对应端点。
    fw::Response handle(const fw::Request& request) const;

    // 存活探针的响应体。
    static std::string healthBody();

    // 就绪探针的响应体。
    static std::string readyBody(bool ready);

private:
    MetricsSource* metrics_{nullptr};
    bool ready_{false};
};

} // namespace game::server
