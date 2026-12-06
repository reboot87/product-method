#pragma once

// 指标来源接口。
//
// 运维端点只依赖这个抽象，不依赖具体实现：
//   * 便于测试时注入 mock；
//   * 避免运维层与指标实现相互耦合。

#include <string>

namespace game::server {

class MetricsSource {
public:
    virtual ~MetricsSource() = default;

    // 渲染为 Prometheus 文本格式。
    virtual std::string render_metrics() const = 0;
};

} // namespace game::server
