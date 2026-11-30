#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace app::application {

// DTO：跨层传递的数据形状，隔离领域对象与外界
struct CreateTaskRequest {
    std::string title;
};

struct TaskResponse {
    std::uint64_t id{0};
    std::string title;
    std::string status;
};

struct TaskListResponse {
    std::vector<TaskResponse> items;
};

struct CompleteTaskResponse {
    std::uint64_t id{0};
    std::string status;
};

} // namespace app::application
