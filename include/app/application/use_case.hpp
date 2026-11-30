#pragma once

#include "app/application/dto.hpp"
#include "app/domain/domain_service.hpp"
#include "app/domain/repository.hpp"
#include "app/shared/log.hpp"
#include "app/shared/result.hpp"

namespace app::application {

using app::shared::Result;

// 用例编排：一个 public 方法 = 一个用户动作。
// 职责：取数据 -> 调领域规则 -> 存数据 -> 转成 DTO。不含 HTTP/CLI 细节。
class TaskUseCases {
public:
    explicit TaskUseCases(app::domain::TaskRepository& repo)
        : repo_(repo), domain_(repo) {}

    Result<TaskResponse> create_task(const CreateTaskRequest& request);
    Result<TaskListResponse> list_tasks() const;
    Result<CompleteTaskResponse> complete_task(std::uint64_t raw_id);

private:
    static TaskResponse to_response(const app::domain::Task& task);

    app::domain::TaskRepository& repo_;
    app::domain::TaskDomainService domain_;
};

} // namespace app::application
