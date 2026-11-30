#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <vector>

#include "app/domain/entity.hpp"
#include "app/domain/repository.hpp"

namespace app::infrastructure {

class InMemoryTaskRepository final : public app::domain::TaskRepository {
public:
    shared::Result<void> save(const app::domain::Task& task) override;
    shared::Result<app::domain::Task> find_by_id(app::domain::TaskId id) const override;
    std::vector<app::domain::Task> list_all() const override;
    std::uint64_t next_id() const override;

private:
    mutable std::mutex mutex_;
    std::map<std::uint64_t, app::domain::Task> tasks_;
};

} // namespace app::infrastructure
