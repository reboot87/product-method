#include "app/application/use_case.hpp"

namespace app::application {

using app::shared::ErrorCode;
using app::shared::make_error;

Result<TaskResponse> TaskUseCases::create_task(const CreateTaskRequest& request) {
    const auto id = app::domain::TaskId{repo_.next_id()};
    auto created = domain_.create_unique(id, request.title);
    if (!created.ok()) return created.error();

    if (auto saved = repo_.save(created.value()); !saved.ok()) return saved.error();

    shared::log_info("usecase", "创建任务 #" + std::to_string(id.value));
    return to_response(created.value());
}

Result<TaskListResponse> TaskUseCases::list_tasks() const {
    TaskListResponse response;
    for (const auto& task : repo_.list_all()) {
        response.items.push_back(to_response(task));
    }
    return response;
}

Result<CompleteTaskResponse> TaskUseCases::complete_task(std::uint64_t raw_id) {
    auto found = repo_.find_by_id(app::domain::TaskId{raw_id});
    if (!found.ok()) return found.error();

    found.value().mark_done();
    if (auto saved = repo_.save(found.value()); !saved.ok()) return saved.error();

    shared::log_info("usecase", "完成任务 #" + std::to_string(raw_id));
    return CompleteTaskResponse{raw_id, app::domain::status_name(found.value().status())};
}

TaskResponse TaskUseCases::to_response(const app::domain::Task& task) {
    return TaskResponse{task.id().value, task.title(),
                        app::domain::status_name(task.status())};
}

} // namespace app::application
