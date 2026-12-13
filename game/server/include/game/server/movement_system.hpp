#pragma once

// 服务端权威移动推进（方案 6.1 逻辑帧 + 方案 5 权威 A*）。
//
// 设计要点：
//   * 客户端只提交「意图目标点」，服务端保存运行时坐标与当前目标；
//   * set_target 用于单点直线移动（兼容既有测试与传送场景）；
//   * set_path 接收 A* 输出的 waypoint 序列，逐点推进：到达一个 waypoint
//     后自动切到下一个，只有走完整条路径才标记 arrived 并落库；
//   * 每个逻辑帧按 速度/tick率 的步长朝当前 waypoint 推进，逐帧产生中间位置，
//     绝不在收到请求时一步到位——这是"看得到走路过程"的权威保证；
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

// 一个实体的运行时移动状态。保持为纯标量：find() 返回副本很廉价。
struct MovementState {
    double x{0.0};
    double y{0.0};
    double target_x{0.0};
    double target_y{0.0};
    bool moving{false};
};

// 路径 waypoint（世界坐标）。由领域层 A* 的 GridPos 转换而来。
struct Waypoint {
    double x{0.0};
    double y{0.0};
};

// 单帧推进结果：位置发生变化的实体。
struct MovementStep {
    std::uint64_t entity_id{0};
    double x{0.0};
    double y{0.0};
    bool arrived{false};  // 本帧走完整条路径（或单点目标）。
};

// 移动推进器。
//
// 逻辑帧线程负责推进与设置目标，断线回调线程负责移除实体——所有访问都持锁。
class MovementSystem {
public:
    // speed_per_second: 世界单位/秒；ticks_per_second: 逻辑帧率。
    explicit MovementSystem(double speed_per_second = kDefaultMoveSpeedPerSecond,
                            std::uint32_t ticks_per_second = kDefaultMoveTicksPerSecond);

    // 设置实体当前位置（登录、读档、传送）。会清空在途目标与路径。
    void place(std::uint64_t entity_id, double x, double y);

    // 提交单点移动意图：设置目标并启动推进。
    // 目标与当前位置重合时不产生移动。
    bool set_target(std::uint64_t entity_id, double target_x, double target_y);

    // 提交权威寻路结果：逐 waypoint 推进。
    // 返回 false 表示实体不存在或路径为空；路径中的起点会被跳过。
    bool set_path(std::uint64_t entity_id, const std::vector<Waypoint>& waypoints);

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
    struct PathProgress {
        std::vector<Waypoint> points;
        std::size_t index{0};
    };

    double step_distance() const noexcept;
    // 在持锁状态下把实体推进到下一个 waypoint。
    void advance_to_waypoint(std::uint64_t entity_id, MovementState& state,
                             PathProgress* path, double step);

    double speed_per_second_;
    std::uint32_t ticks_per_second_;
    std::unordered_map<std::uint64_t, MovementState> states_;
    // 在途路径按实体 ID 单独存放：find() 不会复制整条 waypoint 序列。
    std::unordered_map<std::uint64_t, PathProgress> paths_;
    mutable std::mutex mutex_;
};

} // namespace game::server
