#include "framework/core/config.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>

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

void Config::load_environment() {
    for (const auto& [key, value] : values_) {
        (void)value;
        const auto name = env_key(key);
        if (const char* v = std::getenv(name.c_str())) values_[key] = v;
    }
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
