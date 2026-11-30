#pragma once

#include <string>
#include <string_view>
#include <unordered_map>

namespace fw {

// 配置读取：环境变量优先（APP_ 前缀），其次配置文件（KEY=VALUE），最后默认值。
class Config {
public:
    void load_file(std::string_view path);
    void load_environment();

    std::string get(std::string_view key, std::string_view fallback = "") const;
    int get_int(std::string_view key, int fallback) const;
    bool get_bool(std::string_view key, bool fallback) const;

private:
    std::unordered_map<std::string, std::string> values_;
};

} // namespace fw
