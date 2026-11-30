#include "app/domain/domain_service.hpp"

#include <algorithm>

#include "app/shared/error.hpp"

namespace app::domain {

Result<Task> Task::create(TaskId id, std::string title) {
    if (title.empty()) {
        return shared::make_error(shared::ErrorCode::InvalidArgument,
                                  "任务标题不能为空");
    }
    return Task(id, std::move(title));
}

const char* status_name(TaskStatus status) noexcept {
    return status == TaskStatus::Done ? "done" : "todo";
}

Result<Task> TaskDomainService::create_unique(TaskId id,
                                              const std::string& title) const {
    const auto tasks = repo_.list_all();
    const auto exists = std::any_of(
        tasks.begin(), tasks.end(),
        [&](const Task& t) { return t.title() == title; });
    if (exists) {
        return shared::make_error(shared::ErrorCode::AlreadyExists,
                                  "同名任务已存在: " + title);
    }
    return Task::create(id, title);
}

} // namespace app::domain
