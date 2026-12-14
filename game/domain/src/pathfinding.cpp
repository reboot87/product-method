#include "game/domain/pathfinding.hpp"

#include "game/domain/constants.hpp"

#include <algorithm>
#include <cmath>
#include <queue>
#include <unordered_map>

namespace game::domain {

namespace {

// 八方向移动偏移。
constexpr int kDirections[8][2] = {
    {1, 0}, {-1, 0}, {0, 1}, {0, -1},
    {1, 1}, {1, -1}, {-1, 1}, {-1, -1},
};

// octile 启发：允许斜走时用切比雪夫与曼哈顿的混合，避免高估。
int heuristic(int dx, int dy, bool allowDiagonal) {
    dx = std::abs(dx);
    dy = std::abs(dy);
    if (!allowDiagonal) {
        return dx + dy;
    }
    // (dx + dy) + (sqrt2 - 2) * min(dx, dy) ≈ (dx + dy) * 1414 / 1000 - 2 * min
    const int diagonal = std::min(dx, dy);
    const int straight = std::max(dx, dy);
    return straight * kPerMille + diagonal * kHeuristicDiagonalFactor;
}

} // namespace

NavGrid::NavGrid(int columns, int rows)
    : columns_(columns > 0 ? columns : 1),
      rows_(rows > 0 ? rows : 1),
      blocked_(static_cast<std::size_t>(columns > 0 ? columns : 1) *
               static_cast<std::size_t>(rows > 0 ? rows : 1), false) {}

bool NavGrid::inBounds(int x, int y) const {
    return x >= 0 && y >= 0 && x < columns_ && y < rows_;
}

bool NavGrid::setBlocked(int x, int y, bool blocked) {
    if (!inBounds(x, y)) {
        return false;
    }
    blocked_[static_cast<std::size_t>(x + y * columns_)] = blocked;
    ++version_;
    return true;
}

bool NavGrid::isBlocked(int x, int y) const {
    if (!inBounds(x, y)) {
        return true;
    }
    return blocked_[static_cast<std::size_t>(x + y * columns_)];
}

Pathfinder::Pathfinder(std::shared_ptr<NavGrid> grid, PathfindingRules rules)
    : grid_(std::move(grid)), rules_(rules) {
    if (grid_ == nullptr) {
        grid_ = std::make_shared<NavGrid>(1, 1);
    }
}

std::size_t Pathfinder::CacheKeyHash::operator()(const CacheKey& key) const {
    std::size_t hash = std::hash<int>{}(key.start.x);
    hash = hash * kHashMultiplier + std::hash<int>{}(key.start.y);
    hash = hash * kHashMultiplier + std::hash<int>{}(key.goal.x);
    hash = hash * kHashMultiplier + std::hash<int>{}(key.goal.y);
    hash = hash * kHashMultiplier + std::hash<std::uint64_t>{}(key.version);
    return hash;
}

bool Pathfinder::hasClearLine(const GridPos& start, const GridPos& goal) const {
    // Bresenham 直线检测：沿途格子必须都可通行。
    int x = start.x;
    int y = start.y;
    const int dx = std::abs(goal.x - start.x);
    const int dy = std::abs(goal.y - start.y);
    const int stepX = start.x < goal.x ? 1 : -1;
    const int stepY = start.y < goal.y ? 1 : -1;
    int error = dx - dy;

    while (true) {
        if (grid_->isBlocked(x, y)) {
            return false;
        }
        if (x == goal.x && y == goal.y) {
            return true;
        }
        const int doubleError = error * 2;
        if (doubleError > -dy) {
            error -= dy;
            x += stepX;
        }
        if (doubleError < dx) {
            error += dx;
            y += stepY;
        }
    }
}

PathResult Pathfinder::findPath(const GridPos& start, const GridPos& goal) const {
    PathResult result;

    if (!grid_->inBounds(start.x, start.y) || !grid_->inBounds(goal.x, goal.y)) {
        result.status = PathStatus::InvalidTarget;
        return result;
    }
    if (grid_->isBlocked(start.x, start.y) || grid_->isBlocked(goal.x, goal.y)) {
        result.status = PathStatus::InvalidTarget;
        return result;
    }

    // 起终点相同：无需移动。
    if (start == goal) {
        result.status = PathStatus::Found;
        result.path.push_back(start);
        return result;
    }

    // 查缓存。
    const CacheKey key{start, goal, grid_->version()};
    auto cached = cache_.find(key);
    if (cached != cache_.end()) {
        ++cacheHits_;
        result.status = PathStatus::Found;
        result.path = cached->second;
        return result;
    }
    ++cacheMisses_;

    const int width = grid_->columns();

    // 稀疏节点表：只记录实际访问过的格子。
    // 原实现为整张地图分配 4 个 dense 数组（256×256 地图每次约 850KB），
    // 500 人同屏时每次寻路都重新分配会让 tick P99 直接越界；用稀疏表后
    // 内存与"扩展节点数"成正比，与地图尺寸无关。
    struct Node {
        int g{-1};
        int f{-1};
        std::int32_t came_from{-1};
        bool closed{false};
    };
    std::unordered_map<std::size_t, Node> nodes;
    nodes.reserve(static_cast<std::size_t>(rules_.maxExpandedNodes) *
                      kPathNodeReserveMultiplier +
                  kPathNodeReserveSlack);

    const auto indexOf = [width](int x, int y) {
        return static_cast<std::size_t>(x + y * width);
    };

    // 优先队列按 fScore 排序；同 f 时用 gScore 打破平局，保证结果确定。
    using Entry = std::pair<std::pair<int, int>, std::size_t>; // (f, g), index
    std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> open;

    const std::size_t startIndex = indexOf(start.x, start.y);
    const std::size_t goalIndex = indexOf(goal.x, goal.y);
    nodes[startIndex].g = 0;
    nodes[startIndex].f = heuristic(goal.x - start.x, goal.y - start.y, rules_.allowDiagonal);
    open.push({{nodes[startIndex].f, 0}, startIndex});

    const int directionCount = rules_.allowDiagonal ? 8 : 4;
    int expanded = 0;

    while (!open.empty()) {
        const Entry current = open.top();
        open.pop();
        const std::size_t currentIndex = current.second;
        auto currentNode = nodes.find(currentIndex);
        if (currentNode == nodes.end() || currentNode->second.closed) {
            continue;
        }
        currentNode->second.closed = true;
        ++expanded;

        if (currentIndex == goalIndex) {
            // 找到路径：回溯。
            std::vector<GridPos> path;
            std::int32_t node = static_cast<std::int32_t>(goalIndex);
            while (node >= 0) {
                const int nx = node % width;
                const int ny = node / width;
                path.push_back(GridPos{nx, ny});
                const auto found = nodes.find(static_cast<std::size_t>(node));
                node = found == nodes.end() ? -1 : found->second.came_from;
            }
            std::reverse(path.begin(), path.end());

            result.status = PathStatus::Found;
            result.path = path;
            result.expandedNodes = expanded;

            // 写入缓存（FIFO 淘汰超出的条目）。
            if (cache_.size() >= rules_.cacheCapacity && !cache_.empty()) {
                cache_.erase(cache_.begin());
            }
            cache_[key] = path;
            return result;
        }

        // 超出节点预算：降级为直线移动。
        if (expanded >= rules_.maxExpandedNodes) {
            result.status = PathStatus::BudgetExceeded;
            result.expandedNodes = expanded;
            result.degraded = true;
            if (hasClearLine(start, goal)) {
                result.path.push_back(start);
                result.path.push_back(goal);
            }
            return result;
        }

        // width 为正，转换为无符号后做取模/整除，避免混合符号运算。
        const auto gridWidth = static_cast<std::size_t>(width);
        const int currentX = static_cast<int>(currentIndex % gridWidth);
        const int currentY = static_cast<int>(currentIndex / gridWidth);
        // 拷贝当前 g 值：下面的 nodes.emplace 可能触发 rehash，使迭代器失效。
        const int currentG = currentNode->second.g;

        for (int d = 0; d < directionCount; ++d) {
            const int nx = currentX + kDirections[d][0];
            const int ny = currentY + kDirections[d][1];
            if (!grid_->inBounds(nx, ny) || grid_->isBlocked(nx, ny)) {
                continue;
            }
            // 斜向移动不允许「切角」：两个正交邻格必须都可通行。
            if (kDirections[d][0] != 0 && kDirections[d][1] != 0) {
                if (grid_->isBlocked(currentX + kDirections[d][0], currentY) ||
                    grid_->isBlocked(currentX, currentY + kDirections[d][1])) {
                    continue;
                }
            }

            const std::size_t neighborIndex = indexOf(nx, ny);
            auto neighborIt = nodes.find(neighborIndex);
            if (neighborIt != nodes.end() && neighborIt->second.closed) {
                continue;
            }

            // 斜向代价 1414，直向 1000。
            const int stepCost = (kDirections[d][0] != 0 && kDirections[d][1] != 0) ? kStepCostDiagonal : kStepCostStraight;
            const int tentativeG = currentG + stepCost;

            if (neighborIt == nodes.end() || tentativeG < neighborIt->second.g) {
                const int h = heuristic(goal.x - nx, goal.y - ny, rules_.allowDiagonal);
                const int neighborF = tentativeG + h;
                if (neighborIt == nodes.end()) {
                    neighborIt = nodes.emplace(neighborIndex, Node{}).first;
                }
                neighborIt->second.g = tentativeG;
                neighborIt->second.f = neighborF;
                neighborIt->second.came_from = static_cast<std::int32_t>(currentIndex);
                open.push({{neighborF, tentativeG}, neighborIndex});
            }
        }
    }

    result.status = PathStatus::Unreachable;
    result.expandedNodes = expanded;
    return result;
}

} // namespace game::domain
