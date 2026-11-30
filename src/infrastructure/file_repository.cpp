#include "app/infrastructure/file_repository.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>

namespace app::infrastructure {

namespace {
std::string escape(std::string_view s) {
    std::string out;
    for (char c : s) out += (c == '\t' || c == '\\') ? std::string("\\") + c : std::string(1, c);
    return out;
}

std::string unescape(std::string_view s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) out += s[++i];
        else out += s[i];
    }
    return out;
}
} // namespace

FileTaskRepository::FileTaskRepository(std::string path) : path_(std::move(path)) {}

void FileTaskRepository::load() const {
    if (loaded_) return;
    loaded_ = true;
    std::ifstream in(path_);
    if (!in.is_open()) return;

    std::string line;
    while (std::getline(in, line)) {
        std::istringstream ss(line);
        std::string id_part, title, status;
        if (!std::getline(ss, id_part, '\t')) continue;
        if (!std::getline(ss, title, '\t')) continue;
        std::getline(ss, status, '\t');
        try {
            const auto id = std::stoull(id_part);
            auto task = app::domain::Task::create(app::domain::TaskId{id}, unescape(title));
            if (!task.ok()) continue;
            if (status == "done") task.value().mark_done();
            tasks_.insert_or_assign(id, task.value());
        } catch (...) {
            continue;
        }
    }
}

void FileTaskRepository::flush() const {
    const auto parent = std::filesystem::path(path_).parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent);
    std::ofstream out(path_, std::ios::trunc);
    for (const auto& [id, task] : tasks_) {
        out << id << '\t' << escape(task.title()) << '\t'
            << app::domain::status_name(task.status()) << '\n';
    }
}

shared::Result<void> FileTaskRepository::save(const app::domain::Task& task) {
    std::lock_guard<std::mutex> lock(mutex_);
    load();
    tasks_.insert_or_assign(task.id().value, task);
    flush();
    return {};
}

shared::Result<app::domain::Task> FileTaskRepository::find_by_id(
    app::domain::TaskId id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    load();
    const auto it = tasks_.find(id.value);
    if (it == tasks_.end()) {
        return shared::make_error(shared::ErrorCode::NotFound,
                                  "任务不存在: #" + std::to_string(id.value));
    }
    return it->second;
}

std::vector<app::domain::Task> FileTaskRepository::list_all() const {
    std::lock_guard<std::mutex> lock(mutex_);
    load();
    std::vector<app::domain::Task> result;
    result.reserve(tasks_.size());
    for (const auto& [_, task] : tasks_) {
        (void)_;
        result.push_back(task);
    }
    return result;
}

std::uint64_t FileTaskRepository::next_id() const {
    std::lock_guard<std::mutex> lock(mutex_);
    load();
    return tasks_.empty() ? 1 : tasks_.rbegin()->first + 1;
}

} // namespace app::infrastructure
