#pragma once

// 视口跟随：世界坐标 -> 屏幕坐标的单一换算入口。
// 客户端不做服务端权威判断，只负责把当前渲染实体放到视口中心。

#include "game_client/constants.hpp"

namespace game::client {

class Camera {
public:
    void follow(double world_x, double world_y) {
        x_ = world_x;
        y_ = world_y;
    }

    double x() const noexcept { return x_; }
    double y() const noexcept { return y_; }

    double world_to_screen_x(double world_x, int viewport_width) const {
        return (world_x - x_) * kDefaultTilePixels + viewport_width / 2.0;
    }

    double world_to_screen_y(double world_y, int viewport_height) const {
        return (world_y - y_) * kDefaultTilePixels + viewport_height / 2.0;
    }

    double screen_to_world_x(double screen_x, int viewport_width) const {
        return x_ + (screen_x - viewport_width / 2.0) / kDefaultTilePixels;
    }

    double screen_to_world_y(double screen_y, int viewport_height) const {
        return y_ + (screen_y - viewport_height / 2.0) / kDefaultTilePixels;
    }

private:
    double x_{0.0};
    double y_{0.0};
};

} // namespace game::client
