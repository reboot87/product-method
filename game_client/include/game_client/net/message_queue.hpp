#pragma once

// 网络线程与渲染线程之间的单向消息邮箱。
//
// 规则：回调只做入队，渲染帧统一 drain；绝不在网络回调里直接修改场景状态。
// 队列有上限，超限丢弃最旧消息，避免长时间卡帧后一次性消费陈旧快照。

#include <cstddef>
#include <deque>
#include <mutex>
#include <utility>
#include <vector>

#include "framework/net/session.hpp"

namespace game::client {

class MessageQueue {
public:
    explicit MessageQueue(std::size_t capacity) : capacity_(capacity == 0 ? 1 : capacity) {}

    void push(fw::SessionMessage message) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (messages_.size() >= capacity_) {
            messages_.pop_front();
        }
        messages_.push_back(std::move(message));
    }

    bool drain(std::vector<fw::SessionMessage>* out) {
        if (out == nullptr) return false;
        std::deque<fw::SessionMessage> pending;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pending.swap(messages_);
        }
        if (pending.empty()) return false;
        out->insert(out->end(), std::make_move_iterator(pending.begin()),
                    std::make_move_iterator(pending.end()));
        return true;
    }

    std::size_t size() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return messages_.size();
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        messages_.clear();
    }

private:
    const std::size_t capacity_;
    mutable std::mutex mutex_;
    std::deque<fw::SessionMessage> messages_;
};

} // namespace game::client
