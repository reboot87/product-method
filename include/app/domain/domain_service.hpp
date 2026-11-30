#pragma once

#include <string>

#include "app/domain/entity.hpp"
#include "app/domain/repository.hpp"
#include "app/shared/result.hpp"

namespace app::domain {

using app::shared::Result;

// 领域服务：承载跨实体的业务规则（这里演示"标题去重"）。
// 不依赖任何框架，只用仓储抽象。
class TaskDomainService {
public:
    explicit TaskDomainService(const TaskRepository& repo) : repo_(repo) {}

    Result<Task> create_unique(TaskId id, const std::string& title) const;

private:
    const TaskRepository& repo_;
};

} // namespace app::domain
