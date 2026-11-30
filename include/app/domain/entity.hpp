#pragma once

#include <cstdint>
#include <string>
#include <utility>

#include "app/shared/result.hpp"

namespace app::domain {

using app::shared::Result;

// 值对象：强类型 ID，避免把任意整数当实体 ID 传
struct TaskId {
    std::uint64_t value{0};
    // 不用 `= default`（C++20 defaulted comparison，GCC 10+ 才支持）；
    // 手写等价实现，GCC 9 亦可编译。
    friend bool operator==(TaskId a, TaskId b) noexcept { return a.value == b.value; }
};

enum class TaskStatus { Todo, Done };

// 实体：身份 + 状态 + 不变量（标题不可为空）
class Task {
public:
    static Result<Task> create(TaskId id, std::string title);

    TaskId id() const noexcept { return id_; }
    const std::string& title() const noexcept { return title_; }
    TaskStatus status() const noexcept { return status_; }

    void mark_done() noexcept { status_ = TaskStatus::Done; }

private:
    Task(TaskId id, std::string title) : id_(id), title_(std::move(title)) {}

    TaskId id_;
    std::string title_;
    TaskStatus status_{TaskStatus::Todo};
};

const char* status_name(TaskStatus status) noexcept;

} // namespace app::domain
