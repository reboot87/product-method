#include "framework/net/auth.hpp"

#include <string_view>

namespace fw {

BearerAuth::BearerAuth(std::string token) : token_(std::move(token)) {}

bool BearerAuth::check(const HttpRequest& request) const {
    const auto header = request.header("authorization");
    constexpr std::string_view prefix = "Bearer ";
    if (header.size() <= prefix.size()) return false;
    if (header.substr(0, prefix.size()) != prefix) return false;
    return header.substr(prefix.size()) == token_;
}

} // namespace fw
