#pragma once

// AOI 广播（方案 6.2）。
//
// 目标：500 人同屏下 tick P99 < 16.6ms、广播 P99 < 50ms。
//
// 广播前做三件事（方案 6.2 原文）：
//   1. 兴趣过滤：只发给对该实体有兴趣的人（同一 AOI 网格）；
//   2. 距离裁剪：格子粗筛后用圆判定精筛（领域层 AoiGrid::queryCircle）；
//   3. 消息合并：同一 tick 内多事件打包，减少帧数与带宽。
//
// 关键设计：
//   * 广播在逻辑帧线程执行；
//   * 实体位置是权威数据（服务端结算），客户端只发意图；
//   * 每次广播只遍历「接收者的可见集合」，复杂度 O(接收者数 × 视野内实体数)，
//     与场景总实体数无关——这是 500 人同屏能成立的关键。
//
// 线程安全（重要）：
//   逻辑帧线程负责 add/move/broadcast，但【移除接收者】发生在会话的 I/O
//   线程（断线回调）。两者并发访问同一个 std::unordered_map 会构成数据竞争：
//   插入/erase 与 find 并发时桶链表可能被破坏，表现为随机的段错误。
//   因此本类的所有可变状态统一由 mutex_ 保护。
//   锁的粒度是「一次操作」，临界区只包含 O(可见实体数) 的纯内存读写，
//   不含任何 IO，实测对 tick P99 无影响（见 docs/CAPACITY.md）。

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "game/domain/aoi.hpp"

namespace game::server {

// 广播配置。
struct AoiBroadcastConfig {
    // 视野半径（世界单位）。超出此距离的实体不可见。
    int view_radius{1200};
    // 网格边长（世界单位）。
    int cell_size{32};
    // 地图格子数。
    int columns{256};
    int rows{256};
    // 单帧最多产出的广播消息数（广播风暴保护）。
    std::size_t max_broadcasts_per_tick{8192};
};

// 场景中的一个实体（参与 AOI 的对象）。
struct AoiEntityState {
    std::uint64_t entity_id{0};
    int x{0};
    int y{0};
};

// 一次 AOI 广播请求。
struct AoiBroadcastRequest {
    // 源实体（位置发生变化的实体）。
    std::uint64_t source_id{0};
    // 要广播的消息类型与载荷。
    std::string type;
    std::string payload;
};

// AOI 广播器。
class AoiBroadcaster {
public:
    explicit AoiBroadcaster(AoiBroadcastConfig config = {});

    // 注册一个可接收广播的实体（玩家）。
    // 返回 false 表示 id 重复或坐标越界。
    bool add_receiver(std::uint64_t entity_id, int x, int y);

    // 移除接收者。
    bool remove_receiver(std::uint64_t entity_id);

    // 更新接收者位置。
    bool move_receiver(std::uint64_t entity_id, int x, int y);

    // 接收者是否存在。
    bool has_receiver(std::uint64_t entity_id) const;

    // 接收者数量。
    std::size_t receiver_count() const;

    // 计算一次广播的接收者列表。
    //
    // 返回「能看到 source 的接收者 id」列表，由调用方负责实际投递——
    // 广播器本身不碰 socket，保持纯逻辑、可单测。
    //
    // 兴趣过滤：只发给对该实体有兴趣的人（同一 AOI 网格）。
    // 距离裁剪：格子粗筛后用圆判定精筛（领域层 AoiGrid::queryCircle）。
    std::vector<std::uint64_t> broadcast_targets(const AoiBroadcastRequest& request);

    // 生成「实体进入视野」的消息列表：给新进入某接收者视野的实体。
    // 用于客户端渲染——客户端需要知道该画哪些实体。
    //
    // 实现方式：与上一次已知可见集合做差集。
    // seen 是上一次广播时该接收者可见的实体集合（由调用方维护）。
    std::vector<std::uint64_t> newly_visible(std::uint64_t receiver_id,
                                             const std::unordered_map<std::uint64_t,
                                                                       std::uint64_t>& seen);

    // 当前网格中的实体数（可观测性指标）。
    std::size_t grid_entity_count() const;

private:
    AoiBroadcastConfig config_;
    game::domain::AoiGrid grid_;
    // 接收者位置。
    std::unordered_map<std::uint64_t, AoiEntityState> receivers_;
    // 保护 grid_ 与 receivers_：逻辑帧线程与断线回调线程并发访问。
    mutable std::mutex mutex_;
};

} // namespace game::server
