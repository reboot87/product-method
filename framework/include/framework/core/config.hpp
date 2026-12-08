#pragma once

#include <initializer_list>
#include <string>
#include <string_view>
#include <unordered_map>

namespace fw {

// 配置读取：环境变量优先（APP_ 前缀），其次配置文件（KEY=VALUE），最后默认值。
class Config {
public:
    void load_file(std::string_view path);
    void load_environment();

    // explicit_keys 用于配置文件里不存在、但键名自带下划线的项。
    // env_key 只把 '.' 转成 '_'，因此反推时 '_' 无法区分原本的 '.' 与 '_'；
    // 显式注册这些键才能正确读取 APP_ 环境变量。
    void load_environment(std::initializer_list<std::string_view> explicit_keys);

    std::string get(std::string_view key, std::string_view fallback = "") const;
    int get_int(std::string_view key, int fallback) const;
    bool get_bool(std::string_view key, bool fallback) const;

private:
    std::unordered_map<std::string, std::string> values_;
};

} // namespace fw
