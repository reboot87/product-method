#pragma once

// 服务端权威 A* 寻路（方案决策 5）。
//
// 契约：
// - 网格导航，8 方向移动，禁止斜穿阻挡角。
// - 启发函数用八方向距离（octile），保证最优且不会低估。
// - 节点扩展有上限：超时/超限时降级为「直线移动」并由调用方记录指标，
//   不返回错误、不阻塞逻辑帧（需求：寻路计算有超时与降级到直线移动的明确策略）。
// - 路径缓存按 (起点, 终点, 地图版本) 复用，减少重复计算。
//
// 纯逻辑，无 IO；地图数据由调用方以阻挡位图提供。

#include <cstdint>
#include <memory>
#include <ostream>
#include <string>
#include <unordered_map>
#include <vector>

#include "game/domain/aoi.hpp"
#include "game/domain/constants.hpp"

namespace game::domain {

// 寻路结果。
enum class PathStatus : std::uint8_t {
    Found = 0,      // 找到路径
    Unreachable,    // 目标不可达
    InvalidTarget,  // 起点或终点非法（越界/阻挡）
    BudgetExceeded, // 超出节点预算，降级为直线移动
};

// 寻路结果。
struct PathResult {
    PathStatus status{PathStatus::Unreachable};
    // 完整路径：起点 -> ... -> 终点。Found 时至少含两个点。
    std::vector<GridPos> path;
    // 扩展的节点数（性能指标）。
    int expandedNodes{0};
    // 降级为直线移动时为 true。
    bool degraded{false};

    bool ok() const { return status == PathStatus::Found; }
};

// 导航网格阻挡信息。
class NavGrid {
public:
    NavGrid(int columns, int rows);

    int columns() const { return columns_; }
    int rows() const { return rows_; }

    bool inBounds(int x, int y) const;

    // 设置阻挡。越界坐标返回 false。
    bool setBlocked(int x, int y, bool blocked);
    bool isBlocked(int x, int y) const;

    // 地图版本号：任何阻挡变化都必须递增，否则路径缓存会命中过期数据。
    void bumpVersion() { ++version_; }
    std::uint64_t version() const { return version_; }

private:
    int columns_{1};
    int rows_{1};
    std::vector<bool> blocked_;
    std::uint64_t version_{1};
};

// 单次寻路的默认节点预算定义在 constants.hpp::kDefaultPathNodeBudget。

// 寻路规则与预算。
struct PathfindingRules {
    // 单次寻路允许扩展的最大节点数。超出则降级为直线移动。
    int maxExpandedNodes{kDefaultPathNodeBudget};
    // 是否允许斜向移动。
    bool allowDiagonal{true};
    // 缓存条目上限，超过后按 FIFO 淘汰，防止无限增长。
    std::size_t cacheCapacity{2048};
};

// 寻路器：持有一份导航网格与路径缓存。
//
// 地图阻挡在运行时会变化（开门、攻城破坏地形），因此网格以共享引用持有，
// 外部修改立即对寻路生效；网格版本号随之递增，使旧路径缓存自动失效。
class Pathfinder {
public:
    explicit Pathfinder(std::shared_ptr<NavGrid> grid, PathfindingRules rules = {});

    // 导航网格的共享句柄。
    const std::shared_ptr<NavGrid>& gridHandle() const { return grid_; }

    // 临时覆盖单次寻路的节点预算（服务端按帧分配预算用）。
    // 传入 <= 0 时恢复构造时的默认值。
    void set_max_expanded_nodes(int limit) {
        rules_.maxExpandedNodes = limit > 0 ? limit : kDefaultPathNodeBudget;
    }

    // 计算路径。起点或终点非法时返回 InvalidTarget。
    // 超出节点预算时返回 BudgetExceeded 且 degraded=true，path 含起终点直线两点。
    PathResult findPath(const GridPos& start, const GridPos& goal) const;

    // 路径是否可直达（用于降级判定：中间无阻挡）。
    bool hasClearLine(const GridPos& start, const GridPos& goal) const;

    // 缓存统计（诊断指标）。
    std::size_t cacheSize() const { return cache_.size(); }
    std::size_t cacheHits() const { return cacheHits_; }
    std::size_t cacheMisses() const { return cacheMisses_; }

    const NavGrid& grid() const { return *grid_; }

private:    struct CacheKey {
        GridPos start;
        GridPos goal;
        std::uint64_t version{0};

        bool operator==(const CacheKey& other) const {
            return start == other.start && goal == other.goal && version == other.version;
        }
    };

    struct CacheKeyHash {
        std::size_t operator()(const CacheKey& key) const;
    };

    std::shared_ptr<NavGrid> grid_;
    PathfindingRules rules_;
    // 路径缓存：只缓存成功路径。
    mutable std::unordered_map<CacheKey, std::vector<GridPos>, CacheKeyHash> cache_;
    mutable std::size_t cacheHits_{0};
    mutable std::size_t cacheMisses_{0};
};

// 寻路状态的流式输出：便于日志与测试断言。
inline std::ostream& operator<<(std::ostream& out, PathStatus status) {
    return out << static_cast<int>(status);
}

} // namespace game::domain
