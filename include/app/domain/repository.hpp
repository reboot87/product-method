#pragma once

#include <cstdint>
#include <vector>

#include "app/domain/entity.hpp"
#include "app/shared/result.hpp"

namespace app::domain {

using app::shared::Result;

// 仓储接口定义在领域层，实现放基础设施层 —— 依赖倒置的关键。
// 领域与应用层只认这个抽象，不关心数据存在内存、文件还是数据库。
class TaskRepository {
public:
    virtual ~TaskRepository() = default;

    virtual Result<void> save(const Task& task) = 0;
    virtual Result<Task> find_by_id(TaskId id) const = 0;
    virtual std::vector<Task> list_all() const = 0;
    virtual std::uint64_t next_id() const = 0;
};

} // namespace app::domain
