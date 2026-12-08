#include "framework/core/config.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <functional>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
extern char** environ;
#endif

namespace fw {

namespace {
std::string trim(std::string s) {
    const auto not_space = [](unsigned char c) { return !std::isspace(c); };
    const auto first = std::find_if(s.begin(), s.end(), not_space);
    const auto last = std::find_if(s.rbegin(), s.rend(), not_space).base();
    if (first >= last) return {};
    return std::string(first, last);
}

std::string env_key(std::string_view key) {
    std::string out = "APP_";
    for (char c : key) {
        out += c == '.' ? '_' : static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return out;
}
} // namespace

void Config::load_file(std::string_view path) {
    std::ifstream in{std::string(path)};
    if (!in.is_open()) return;
    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        values_[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
    }
}

namespace {

// APP_FOO_BAR -> foo.bar：env_key 的逆向约定，用于引入配置文件中不存在的键。
std::string config_key_from_env(std::string_view name) {
    std::string key;
    key.reserve(name.size());
    for (char c : name) {
        key += c == '_' ? '.' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return key;
}

void for_each_env(const std::function<void(std::string_view)>& visit) {
#ifdef _WIN32
    LPSTR block = ::GetEnvironmentStringsA();
    if (block == nullptr) return;
    for (LPSTR entry = block; *entry != '\0';) {
        const std::string_view item(entry);
        entry += item.size() + 1;
        visit(item);
    }
    ::FreeEnvironmentStringsA(block);
#else
    for (char** entry = environ; entry != nullptr && *entry != nullptr; ++entry) {
        visit(*entry);
    }
#endif
}

} // namespace

void Config::load_environment() { load_environment({}); }

void Config::load_environment(std::initializer_list<std::string_view> explicit_keys) {
    auto apply = [this](std::string_view key) {
        const auto name = env_key(key);
        if (const char* v = std::getenv(name.c_str())) values_[std::string(key)] = v;
    };

    for (const auto& [key, value] : values_) {
        (void)value;
        apply(key);
    }
    for (const auto key : explicit_keys) apply(key);

    // 仅遍历已有键会让配置文件中不存在、但通过 APP_* 提供的键被静默忽略。
    for_each_env([this](std::string_view item) {
        constexpr std::string_view prefix = "APP_";
        if (item.substr(0, prefix.size()) != prefix) return;
        const auto eq = item.find('=');
        if (eq == std::string_view::npos || eq == prefix.size()) return;
        const auto name = item.substr(prefix.size(), eq - prefix.size());
        values_[config_key_from_env(name)] = std::string(item.substr(eq + 1));
    });
}

std::string Config::get(std::string_view key, std::string_view fallback) const {
    const auto it = values_.find(std::string(key));
    return it == values_.end() ? std::string(fallback) : it->second;
}

int Config::get_int(std::string_view key, int fallback) const {
    const auto it = values_.find(std::string(key));
    if (it == values_.end()) return fallback;
    try {
        std::size_t consumed = 0;
        const int value = std::stoi(it->second, &consumed);
        if (consumed != it->second.size()) return fallback;
        return value;
    } catch (...) {
        return fallback;
    }
}

bool Config::get_bool(std::string_view key, bool fallback) const {
    const auto it = values_.find(std::string(key));
    if (it == values_.end()) return fallback;
    std::string v = it->second;
    std::transform(v.begin(), v.end(), v.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (v == "1" || v == "true" || v == "yes" || v == "on") return true;
    if (v == "0" || v == "false" || v == "no" || v == "off") return false;
    return fallback;
}

} // namespace fw
