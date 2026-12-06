#pragma once

// SDL 输入层：键盘、鼠标、手柄事件 -> 与渲染帧对齐的输入快照。
//
// 输入层只产生“意图”：移动方向、点地目标、技能槽、界面开关。
// 具体坐标是否合法由服务端校验，客户端不自行决定权威位置。

#include <SDL.h>

#include <string>

#include "game_client/scene/camera.hpp"

namespace game::client {

struct InputSnapshot {
    double move_x{0.0};
    double move_y{0.0};
    bool has_world_target{false};
    double target_x{0.0};
    double target_y{0.0};
    int skill_slot{-1};
    bool toggle_inventory{false};
    bool toggle_quest_tracker{false};
    bool quit{false};
    bool send_chat{false};
    std::string chat_text;
};

class InputState {
public:
    InputState() = default;
    ~InputState();

    InputState(const InputState&) = delete;
    InputState& operator=(const InputState&) = delete;

    void on_event(const SDL_Event& event);
    InputSnapshot snapshot(const Camera& camera, int viewport_width,
                           int viewport_height) const;

    // 清空一次性动作（技能、界面开关、退出、聊天提交）。
    void clear_frame_actions();

    bool chat_active() const noexcept { return chat_active_; }
    const std::string& chat_buffer() const noexcept { return chat_buffer_; }

private:
    void on_key_down(const SDL_KeyboardEvent& event);
    void on_key_up(const SDL_KeyboardEvent& event);
    void on_mouse_button(const SDL_MouseButtonEvent& event);
    void on_controller_axis(const SDL_ControllerAxisEvent& event);
    void on_controller_button(const SDL_ControllerButtonEvent& event);
    void open_controller(std::int32_t index);
    void close_controller();

    bool key_up_{false};
    bool key_down_{false};
    bool key_left_{false};
    bool key_right_{false};
    double gamepad_axis_x_{0.0};
    double gamepad_axis_y_{0.0};
    bool pending_world_target_{false};
    std::int32_t target_pixel_x_{0};
    std::int32_t target_pixel_y_{0};
    int pending_skill_slot_{-1};
    bool pending_toggle_inventory_{false};
    bool pending_toggle_quest_{false};
    bool pending_quit_{false};
    bool pending_send_chat_{false};
    bool chat_active_{false};
    std::string chat_buffer_;
    SDL_GameController* controller_{nullptr};
};

} // namespace game::client
