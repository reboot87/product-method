#include "framework/core/log.hpp"

#include <chrono>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <sstream>

namespace fw {

Logger& Logger::instance() {
    static Logger logger;
    return logger;
}

void Logger::set_level(LogLevel level) {
    std::lock_guard<std::mutex> lock(mutex_);
    level_ = level;
}

namespace {
const char* level_name(LogLevel level) {
    switch (level) {
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info:  return "INFO ";
        case LogLevel::Warn:  return "WARN ";
        case LogLevel::Error: return "ERROR";
    }
    return "?????";
}

std::string timestamp() {
    const auto now = std::chrono::system_clock::now();
    const auto t = std::chrono::system_clock::to_time_t(now);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        now.time_since_epoch()) % 1000;
    std::tm tm_buf{};
#ifdef _WIN32
    localtime_s(&tm_buf, &t);
#else
    localtime_r(&t, &tm_buf);
#endif
    std::ostringstream oss;
    oss << std::put_time(&tm_buf, "%Y-%m-%d %H:%M:%S") << '.' << std::setfill('0')
        << std::setw(3) << ms.count();
    return oss.str();
}
} // namespace

void Logger::log(LogLevel level, std::string_view scope, std::string_view message) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (static_cast<int>(level) < static_cast<int>(level_)) return;
    // 所有级别统一写 stderr：stdio RPC 子进程的 stdout 是长度前缀帧通道，
    // 任何日志写进 stdout 都会插入帧流，导致父端解析错位。
    auto& out = std::cerr;
    out << '[' << timestamp() << "] [" << level_name(level) << "] ["
        << scope << "] " << message << '\n';
}

void log_info(std::string_view scope, std::string_view message) {
    Logger::instance().log(LogLevel::Info, scope, message);
}
void log_warn(std::string_view scope, std::string_view message) {
    Logger::instance().log(LogLevel::Warn, scope, message);
}
void log_error(std::string_view scope, std::string_view message) {
    Logger::instance().log(LogLevel::Error, scope, message);
}

} // namespace fw
