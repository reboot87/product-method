#pragma once

#include <string>
#include <string_view>

#include "framework/net/http.hpp"

namespace fw {

// 鉴权中间件：横切关注点，独立于业务。校验 Authorization: Bearer <token>。
class BearerAuth {
public:
    explicit BearerAuth(std::string token);

    bool check(const HttpRequest& request) const;

private:
    std::string token_;
};

} // namespace fw
