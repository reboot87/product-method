#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "framework/core/config.hpp"
#include "framework/core/result.hpp"

namespace fw {

// 应用启动器基类：把"配置 -> 装配 -> 运行"的标准流程固化下来。
// 具体产品的 main() 只需继承并覆盖 setup()/run()。
class Application {
public:
    virtual ~Application() = default;

    int execute(int argc, char** argv);

protected:
    virtual Result<void> setup(const Config& config) = 0;
    virtual int run(const std::vector<std::string>& args) = 0;
    virtual std::string_view name() const = 0;

    Config config_;
};

} // namespace fw
