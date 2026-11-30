#pragma once

#include <mutex>
#include <string_view>

namespace fw {

enum class LogLevel { Debug = 0, Info = 1, Warn = 2, Error = 3 };

class Logger {
public:
    static Logger& instance();

    void set_level(LogLevel level);
    void log(LogLevel level, std::string_view scope, std::string_view message);

    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;

private:
    Logger() = default;
    LogLevel level_{LogLevel::Info};
    std::mutex mutex_;
};

void log_info(std::string_view scope, std::string_view message);
void log_warn(std::string_view scope, std::string_view message);
void log_error(std::string_view scope, std::string_view message);

} // namespace fw
