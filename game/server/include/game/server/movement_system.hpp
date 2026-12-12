#pragma once

// 服务端权威移动推进（方案 6.1 逻辑帧）。
//
// 设计要点：
//   * 客户端只提交「意图目标点」，服务端保存运行时坐标与当前目标；
//   * 每个逻辑帧按 速度/tick率 的步长朝目标推进，逐帧产生中间位置，
//     绝不在收到请求时一步到位——这是"看得到走路过程"的权威保证；
//   * 到达目标后停止推进并标记 arrived，调用方据此落库一次（避免每帧写库）；
//   * 纯逻辑：无 socket、无 SQLite，可确定性单测。
//
// 线程安全（重要）：
//   推进/设置目标在逻辑帧线程执行，但【移除实体】发生在会话的 I/O 线程
//   （断线回调）。两者并发操作同一个 std::unordered_map 会构成数据竞争：
//   advance() 遍历时并发 erase 会破坏桶链表，表现为随机的段错误。
//   因此本类的可变状态统一由 mutex_ 保护。

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

#include "game/server/constants.hpp"

namespace game::server {

// 一个实体的运行时移动状态。
struct MovementState {
    double x{0.0};
    double y{0.0};
    double target_x{0.0};
    double target_y{0.0};
    bool moving{false};
};

// 单帧推进结果：位置发生变化的实体。
struct MovementStep {
    std::uint64_t entity_id{0};
    double x{0.0};
    double y{0.0};
    bool arrived{false};  // 本帧恰好到达目标。
};

// 移动推进器。
//
// 逻辑帧线程负责推进与设置目标，断线回调线程负责移除实体——所有访问都持锁。
class MovementSystem {
public:
    // speed_per_second: 世界单位/秒；ticks_per_second: 逻辑帧率。
    explicit MovementSystem(double speed_per_second = kDefaultMoveSpeedPerSecond,
                            std::uint32_t ticks_per_second = kDefaultMoveTicksPerSecond);

    // 设置实体当前位置（登录、读档、传送）。会清空在途目标。
    void place(std::uint64_t entity_id, double x, double y);

    // 提交移动意图：设置目标并启动推进。
    // 目标与当前位置重合时不产生移动。
    bool set_target(std::uint64_t entity_id, double target_x, double target_y);

    // 推进一帧，返回本帧发生位移的实体（顺序稳定：按 entity_id 升序）。
    std::vector<MovementStep> advance();

    // 移除实体（断线）。
    void remove(std::uint64_t entity_id);

    // 查询实体状态。
    //
    // 返回【副本】而不是指针：断线线程可能在本调用之后立刻移除该实体，
    // 返回的指针会悬垂。MovementState 只有几个标量，复制成本可忽略。
    std::optional<MovementState> find(std::uint64_t entity_id) const;
    std::size_t size() const noexcept;
    double speed_per_second() const noexcept { return speed_per_second_; }

private:
    double step_distance() const noexcept;

    double speed_per_second_;
    std::uint32_t ticks_per_second_;
    std::unordered_map<std::uint64_t, MovementState> states_;
    mutable std::mutex mutex_;
};

} // namespace game::server
