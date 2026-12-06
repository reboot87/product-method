#include "game_client/input/input_state.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "game_client/constants.hpp"

namespace game::client {

namespace {

double axis_with_deadzone(std::int16_t value) {
    const int raw = static_cast<int>(value);
    if (std::abs(raw) < kGamepadDeadzone) return 0.0;
    const double normalized = static_cast<double>(raw) / 32767.0;
    return std::clamp(normalized, -1.0, 1.0);
}

} // namespace

InputState::~InputState() { close_controller(); }

void InputState::on_event(const SDL_Event& event) {
    switch (event.type) {
    case SDL_QUIT:
        pending_quit_ = true;
        break;
    case SDL_KEYDOWN:
        on_key_down(event.key);
        break;
    case SDL_KEYUP:
        on_key_up(event.key);
        break;
    case SDL_MOUSEBUTTONDOWN:
        on_mouse_button(event.button);
        break;
    case SDL_TEXTINPUT:
        if (chat_active_) {
            chat_buffer_ += event.text.text;
        }
        break;
    case SDL_CONTROLLERDEVICEADDED:
        open_controller(event.cdevice.which);
        break;
    case SDL_CONTROLLERDEVICEREMOVED:
        close_controller();
        break;
    case SDL_CONTROLLERAXISMOTION:
        on_controller_axis(event.caxis);
        break;
    case SDL_CONTROLLERBUTTONDOWN:
        on_controller_button(event.cbutton);
        break;
    default:
        break;
    }
}

InputSnapshot InputState::snapshot(const Camera& camera, int viewport_width,
                                   int viewport_height) const {
    InputSnapshot result;
    double move_x = (key_right_ ? 1.0 : 0.0) - (key_left_ ? 1.0 : 0.0) + gamepad_axis_x_;
    double move_y = (key_down_ ? 1.0 : 0.0) - (key_up_ ? 1.0 : 0.0) + gamepad_axis_y_;
    const double length = std::hypot(move_x, move_y);
    if (length > 1.0) {
        move_x /= length;
        move_y /= length;
    }
    result.move_x = move_x;
    result.move_y = move_y;
    result.skill_slot = pending_skill_slot_;
    result.toggle_inventory = pending_toggle_inventory_;
    result.toggle_quest_tracker = pending_toggle_quest_;
    result.quit = pending_quit_;
    result.send_chat = pending_send_chat_ && !chat_buffer_.empty();
    result.chat_text = pending_send_chat_ ? chat_buffer_ : std::string();
    if (pending_world_target_) {
        result.has_world_target = true;
        result.target_x = camera.screen_to_world_x(target_pixel_x_, viewport_width);
        result.target_y = camera.screen_to_world_y(target_pixel_y_, viewport_height);
    }
    return result;
}

void InputState::clear_frame_actions() {
    pending_world_target_ = false;
    pending_skill_slot_ = -1;
    pending_toggle_inventory_ = false;
    pending_toggle_quest_ = false;
    pending_quit_ = false;
    pending_send_chat_ = false;
}

void InputState::on_key_down(const SDL_KeyboardEvent& event) {
    if (chat_active_) {
        switch (event.keysym.sym) {
        case SDLK_RETURN:
            pending_send_chat_ = true;
            chat_active_ = false;
            SDL_StopTextInput();
            break;
        case SDLK_ESCAPE:
            chat_active_ = false;
            chat_buffer_.clear();
            SDL_StopTextInput();
            break;
        case SDLK_BACKSPACE:
            if (!chat_buffer_.empty()) chat_buffer_.pop_back();
            break;
        default:
            break;
        }
        return;
    }

    switch (event.keysym.sym) {
    case SDLK_w:
        key_up_ = true;
        break;
    case SDLK_s:
        key_down_ = true;
        break;
    case SDLK_a:
        key_left_ = true;
        break;
    case SDLK_d:
        key_right_ = true;
        break;
    case SDLK_i:
    case SDLK_TAB:
        pending_toggle_inventory_ = true;
        break;
    case SDLK_q:
        pending_toggle_quest_ = true;
        break;
    case SDLK_y:
        chat_active_ = true;
        chat_buffer_.clear();
        SDL_StartTextInput();
        break;
    case SDLK_ESCAPE:
        pending_quit_ = true;
        break;
    default:
        if (event.keysym.sym >= SDLK_1 &&
            event.keysym.sym < SDLK_1 + kSkillSlotCount) {
            pending_skill_slot_ = event.keysym.sym - SDLK_1;
        }
        break;
    }
}

void InputState::on_key_up(const SDL_KeyboardEvent& event) {
    switch (event.keysym.sym) {
    case SDLK_w:
        key_up_ = false;
        break;
    case SDLK_s:
        key_down_ = false;
        break;
    case SDLK_a:
        key_left_ = false;
        break;
    case SDLK_d:
        key_right_ = false;
        break;
    default:
        break;
    }
}

void InputState::on_mouse_button(const SDL_MouseButtonEvent& event) {
    if (chat_active_) return;
    if (event.button == SDL_BUTTON_LEFT && event.state == SDL_PRESSED) {
        pending_world_target_ = true;
        target_pixel_x_ = event.x;
        target_pixel_y_ = event.y;
    }
}

void InputState::on_controller_axis(const SDL_ControllerAxisEvent& event) {
    if (event.axis == SDL_CONTROLLER_AXIS_LEFTX) {
        gamepad_axis_x_ = axis_with_deadzone(event.value);
    } else if (event.axis == SDL_CONTROLLER_AXIS_LEFTY) {
        gamepad_axis_y_ = axis_with_deadzone(event.value);
    }
}

void InputState::on_controller_button(const SDL_ControllerButtonEvent& event) {
    if (chat_active_) return;
    if (event.button == SDL_CONTROLLER_BUTTON_A) {
        pending_skill_slot_ = 0;
    } else if (event.button == SDL_CONTROLLER_BUTTON_X) {
        pending_skill_slot_ = 1;
    } else if (event.button == SDL_CONTROLLER_BUTTON_Y) {
        pending_toggle_inventory_ = true;
    }
}

void InputState::open_controller(std::int32_t index) {
    if (controller_ != nullptr) return;
    controller_ = SDL_GameControllerOpen(index);
}

void InputState::close_controller() {
    if (controller_ == nullptr) return;
    SDL_GameControllerClose(controller_);
    controller_ = nullptr;
}

} // namespace game::client
