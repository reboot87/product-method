#include "app/infrastructure/memory_repository.hpp"

namespace app::infrastructure {

shared::Result<void> InMemoryTaskRepository::save(const app::domain::Task& task) {
    std::lock_guard<std::mutex> lock(mutex_);
    tasks_.insert_or_assign(task.id().value, task);
    return {};
}

shared::Result<app::domain::Task> InMemoryTaskRepository::find_by_id(
    app::domain::TaskId id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = tasks_.find(id.value);
    if (it == tasks_.end()) {
        return shared::make_error(shared::ErrorCode::NotFound,
                                  "任务不存在: #" + std::to_string(id.value));
    }
    return it->second;
}

std::vector<app::domain::Task> InMemoryTaskRepository::list_all() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<app::domain::Task> result;
    result.reserve(tasks_.size());
    for (const auto& [_, task] : tasks_) {
        (void)_;
        result.push_back(task);
    }
    return result;
}

std::uint64_t InMemoryTaskRepository::next_id() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return tasks_.empty() ? 1 : tasks_.rbegin()->first + 1;
}

} // namespace app::infrastructure
