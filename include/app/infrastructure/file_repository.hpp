#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "app/domain/entity.hpp"
#include "app/domain/repository.hpp"

namespace app::infrastructure {

// 文件仓储：每行一条 TSV 记录（id \t title \t status），演示"换实现不改上层"。
// 生产环境把这里换成 SQLite/Postgres，上层代码一行不用动。
class FileTaskRepository final : public app::domain::TaskRepository {
public:
    explicit FileTaskRepository(std::string path);

    shared::Result<void> save(const app::domain::Task& task) override;
    shared::Result<app::domain::Task> find_by_id(app::domain::TaskId id) const override;
    std::vector<app::domain::Task> list_all() const override;
    std::uint64_t next_id() const override;

private:
    void load() const;
    void flush() const;

    std::string path_;
    mutable std::mutex mutex_;
    mutable std::map<std::uint64_t, app::domain::Task> tasks_;
    mutable bool loaded_{false};
};

} // namespace app::infrastructure
