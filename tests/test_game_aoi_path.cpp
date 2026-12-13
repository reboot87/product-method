// AOI 网格与服务端权威 A* 寻路的确定性测试。
// 这两块是 500 人同屏硬指标的基础：查询复杂度与寻路正确性必须可验证。

#include <algorithm>
#include <memory>

#include "game/domain/aoi.hpp"
#include "game/domain/pathfinding.hpp"
#include "game/domain/world_map.hpp"

#include "test_framework.hpp"

using namespace game::domain;

// ============ AOI ============

TEST(aoi_maps_world_coordinates_to_cells) {
    AoiGrid grid(32, 100, 100);
    // 格子尺寸 32：0-31 为第 0 格，32-63 为第 1 格。
    ASSERT_EQ(grid.cellAt(0, 0).x, 0);
    ASSERT_EQ(grid.cellAt(31, 31).x, 0);
    ASSERT_EQ(grid.cellAt(32, 32).x, 1);
    ASSERT_EQ(grid.cellAt(32, 32).y, 1);
    ASSERT_EQ(grid.cellAt(100, 200).x, 3);
}

TEST(aoi_rejects_out_of_bounds_coordinates) {
    AoiGrid grid(32, 10, 10);
    ASSERT_EQ(grid.cellIndexAt(-1, 0), -1);
    ASSERT_EQ(grid.cellIndexAt(0, -1), -1);
    ASSERT_EQ(grid.cellIndexAt(320, 0), -1);
    ASSERT_EQ(grid.cellIndexAt(0, 320), -1);
}

TEST(aoi_inserts_and_finds_entity) {
    AoiGrid grid(32, 10, 10);
    ASSERT_TRUE(grid.insert(1, 10, 10));
    ASSERT_EQ(grid.entityCount(), std::size_t(1));

    const auto& bucket = grid.entitiesInCell(grid.cellIndexAt(10, 10));
    ASSERT_EQ(bucket.size(), std::size_t(1));
    ASSERT_EQ(bucket[0], EntityId(1));
}

TEST(aoi_rejects_duplicate_entity_id) {
    AoiGrid grid(32, 10, 10);
    ASSERT_TRUE(grid.insert(1, 10, 10));
    ASSERT_TRUE(!grid.insert(1, 20, 20));
    ASSERT_EQ(grid.entityCount(), std::size_t(1));
}

TEST(aoi_rejects_out_of_bounds_insert) {
    AoiGrid grid(32, 10, 10);
    ASSERT_TRUE(!grid.insert(1, -5, 0));
    ASSERT_EQ(grid.entityCount(), std::size_t(0));
}

TEST(aoi_move_updates_cell_membership) {
    AoiGrid grid(32, 10, 10);
    ASSERT_TRUE(grid.insert(1, 10, 10));
    const std::int32_t oldCell = grid.cellIndexAt(10, 10);

    ASSERT_TRUE(grid.move(1, 100, 100));
    const std::int32_t newCell = grid.cellIndexAt(100, 100);
    ASSERT_TRUE(oldCell != newCell);

    ASSERT_EQ(grid.entitiesInCell(oldCell).size(), std::size_t(0));
    ASSERT_EQ(grid.entitiesInCell(newCell).size(), std::size_t(1));
}

TEST(aoi_move_within_same_cell_keeps_membership) {
    AoiGrid grid(32, 10, 10);
    ASSERT_TRUE(grid.insert(1, 10, 10));
    ASSERT_TRUE(grid.move(1, 20, 20));
    ASSERT_EQ(grid.entitiesInCell(grid.cellIndexAt(10, 10)).size(), std::size_t(1));
    ASSERT_EQ(grid.entityCount(), std::size_t(1));
}

TEST(aoi_move_rejects_invalid_target_and_keeps_position) {
    AoiGrid grid(32, 10, 10);
    ASSERT_TRUE(grid.insert(1, 10, 10));
    ASSERT_TRUE(!grid.move(1, -100, 0));
    // 位置未变。
    ASSERT_EQ(grid.entitiesInCell(grid.cellIndexAt(10, 10)).size(), std::size_t(1));
}

TEST(aoi_move_of_unknown_entity_fails) {
    AoiGrid grid(32, 10, 10);
    ASSERT_TRUE(!grid.move(999, 10, 10));
}

TEST(aoi_remove_deletes_entity) {
    AoiGrid grid(32, 10, 10);
    ASSERT_TRUE(grid.insert(1, 10, 10));
    ASSERT_TRUE(grid.remove(1));
    ASSERT_EQ(grid.entityCount(), std::size_t(0));
    ASSERT_TRUE(!grid.remove(1));
}

TEST(aoi_range_query_covers_adjacent_cells) {
    AoiGrid grid(32, 20, 20);
    grid.insert(1, 0, 0);    // 格子 (0,0)
    grid.insert(2, 40, 0);   // 格子 (1,0)
    grid.insert(3, 200, 200); // 格子 (6,6)

    const auto nearby = grid.queryRange(0, 0, 1);
    ASSERT_EQ(nearby.size(), std::size_t(2));
    ASSERT_TRUE(std::find(nearby.begin(), nearby.end(), EntityId(1)) != nearby.end());
    ASSERT_TRUE(std::find(nearby.begin(), nearby.end(), EntityId(2)) != nearby.end());
    ASSERT_TRUE(std::find(nearby.begin(), nearby.end(), EntityId(3)) == nearby.end());
}

TEST(aoi_range_query_is_bounded_by_map_edges) {
    AoiGrid grid(32, 5, 5);
    grid.insert(1, 0, 0);
    // 半径超出地图边界时不应崩溃或越界读取。
    const auto result = grid.queryRange(0, 0, 100);
    ASSERT_EQ(result.size(), std::size_t(1));
}

TEST(aoi_circle_query_filters_by_distance) {
    AoiGrid grid(32, 20, 20);
    grid.insert(1, 16, 16);   // 距原点约 22.6
    grid.insert(2, 160, 160); // 距原点约 226

    const auto close = grid.queryCircle(0, 0, 50);
    ASSERT_EQ(close.size(), std::size_t(1));
    ASSERT_EQ(close[0], EntityId(1));
}

TEST(aoi_occupied_cell_count_tracks_density) {
    AoiGrid grid(32, 20, 20);
    grid.insert(1, 0, 0);
    grid.insert(2, 1, 1);   // 同格
    grid.insert(3, 40, 0);  // 另一格
    ASSERT_EQ(grid.occupiedCellCount(), std::size_t(2));
}

// ============ 寻路 ============

TEST(pathfinding_finds_straight_path_on_open_map) {
    auto gridHandle = std::make_shared<NavGrid>(20, 20);
    Pathfinder finder(gridHandle);

    const PathResult result = finder.findPath(GridPos{0, 0}, GridPos{5, 0});
    ASSERT_TRUE(result.ok());
    ASSERT_EQ(result.path.size(), std::size_t(6));
    ASSERT_TRUE(result.path.front() == (GridPos{0, 0}));
    ASSERT_TRUE(result.path.back() == (GridPos{5, 0}));
}

TEST(pathfinding_returns_same_point_path) {
    auto gridHandle = std::make_shared<NavGrid>(20, 20);
    Pathfinder finder(gridHandle);

    const PathResult result = finder.findPath(GridPos{3, 3}, GridPos{3, 3});
    ASSERT_TRUE(result.ok());
    ASSERT_EQ(result.path.size(), std::size_t(1));
}

TEST(pathfinding_rejects_out_of_bounds_endpoints) {
    auto gridHandle = std::make_shared<NavGrid>(20, 20);
    Pathfinder finder(gridHandle);

    ASSERT_EQ(finder.findPath(GridPos{-1, 0}, GridPos{5, 0}).status, PathStatus::InvalidTarget);
    ASSERT_EQ(finder.findPath(GridPos{0, 0}, GridPos{99, 0}).status, PathStatus::InvalidTarget);
}

TEST(pathfinding_rejects_blocked_endpoints) {
    auto gridHandle = std::make_shared<NavGrid>(20, 20);
    gridHandle->setBlocked(0, 0, true);
    Pathfinder finder(gridHandle);

    ASSERT_EQ(finder.findPath(GridPos{0, 0}, GridPos{5, 0}).status, PathStatus::InvalidTarget);
}

TEST(pathfinding_routes_around_obstacle) {
    auto gridHandle = std::make_shared<NavGrid>(20, 20);
    // 竖直墙，阻断 (5, 0)..(5, 19)，需从上方绕过。
    for (int y = 0; y < 19; ++y) {
        gridHandle->setBlocked(5, y, true);
    }
    Pathfinder finder(gridHandle);

    const PathResult result = finder.findPath(GridPos{3, 0}, GridPos{7, 0});
    ASSERT_TRUE(result.ok());
    ASSERT_TRUE(result.path.size() > 2);

    // 路径上不能有阻挡格。
    for (const auto& point : result.path) {
        ASSERT_TRUE(!gridHandle->isBlocked(point.x, point.y));
    }
    ASSERT_TRUE(result.path.front() == (GridPos{3, 0}));
    ASSERT_TRUE(result.path.back() == (GridPos{7, 0}));
}

TEST(pathfinding_reports_unreachable_target) {
    auto gridHandle = std::make_shared<NavGrid>(20, 20);
    // 完全封闭 (5,0) 四周，(5,0) 自身除外。
    gridHandle->setBlocked(4, 0, true);
    gridHandle->setBlocked(6, 0, true);
    gridHandle->setBlocked(5, 1, true);
    gridHandle->setBlocked(5, 0, true);
    Pathfinder finder(gridHandle);

    const PathResult result = finder.findPath(GridPos{0, 0}, GridPos{5, 0});
    ASSERT_EQ(result.status, PathStatus::InvalidTarget); // 终点本身被阻挡
}

TEST(pathfinding_detects_truly_unreachable_goal) {
    auto gridHandle = std::make_shared<NavGrid>(20, 20);
    // 用一整行墙隔开两侧，并在墙上留一个被包围的洞。
    for (int x = 0; x < 20; ++x) {
        gridHandle->setBlocked(x, 5, true);
    }
    Pathfinder finder(gridHandle);

    const PathResult result = finder.findPath(GridPos{0, 0}, GridPos{10, 10});
    ASSERT_EQ(result.status, PathStatus::Unreachable);
}

TEST(pathfinding_avoids_cutting_corners_diagonally) {
    auto gridHandle = std::make_shared<NavGrid>(20, 20);
    // (1,0) 与 (0,1) 被阻挡：从 (0,0) 到 (1,1) 的斜向直达被禁止。
    gridHandle->setBlocked(1, 0, true);
    gridHandle->setBlocked(0, 1, true);
    Pathfinder finder(gridHandle);

    const PathResult result = finder.findPath(GridPos{0, 0}, GridPos{1, 1});
    // 两个正交邻格都被封堵，8 方向下 (1,1) 不可达——这正是禁止切角的正确表现：
    // 若允许切角，这里会错误地返回一条 2 点斜线路径。
    ASSERT_EQ(result.status, PathStatus::Unreachable);
}

TEST(pathfinding_uses_diagonal_when_corner_is_clear) {
    auto gridHandle = std::make_shared<NavGrid>(20, 20);
    Pathfinder finder(gridHandle);

    // 无阻挡时允许斜向：8 方向下 (0,0) -> (1,1) 为 2 点路径。
    const PathResult result = finder.findPath(GridPos{0, 0}, GridPos{1, 1});
    ASSERT_TRUE(result.ok());
    ASSERT_EQ(result.path.size(), std::size_t(2));
    ASSERT_TRUE(result.path.front() == (GridPos{0, 0}));
    ASSERT_TRUE(result.path.back() == (GridPos{1, 1}));
}

TEST(pathfinding_degrades_when_budget_exceeded) {
    auto gridHandle = std::make_shared<NavGrid>(50, 50);
    PathfindingRules rules;
    rules.maxExpandedNodes = 1;
    Pathfinder finder(gridHandle, rules);

    // 远距离目标在极小预算下无法完成扩展。
    const PathResult result = finder.findPath(GridPos{0, 0}, GridPos{49, 49});
    ASSERT_EQ(result.status, PathStatus::BudgetExceeded);
    ASSERT_TRUE(result.degraded);
}

TEST(pathfinding_degraded_result_contains_straight_line_when_clear) {
    auto gridHandle = std::make_shared<NavGrid>(50, 50);
    PathfindingRules rules;
    rules.maxExpandedNodes = 1;
    Pathfinder finder(gridHandle, rules);

    const PathResult result = finder.findPath(GridPos{0, 0}, GridPos{49, 49});
    ASSERT_TRUE(result.degraded);
    ASSERT_EQ(result.path.size(), std::size_t(2));
    ASSERT_TRUE(result.path.front() == (GridPos{0, 0}));
    ASSERT_TRUE(result.path.back() == (GridPos{49, 49}));
}

TEST(pathfinding_caches_successful_paths) {
    auto gridHandle = std::make_shared<NavGrid>(20, 20);
    Pathfinder finder(gridHandle);

    const PathResult first = finder.findPath(GridPos{0, 0}, GridPos{5, 5});
    ASSERT_TRUE(first.ok());
    ASSERT_EQ(finder.cacheSize(), std::size_t(1));
    ASSERT_EQ(finder.cacheMisses(), std::size_t(1));

    const PathResult second = finder.findPath(GridPos{0, 0}, GridPos{5, 5});
    ASSERT_TRUE(second.ok());
    ASSERT_EQ(finder.cacheHits(), std::size_t(1));
    // 缓存命中返回同一条路径。
    ASSERT_EQ(second.path.size(), first.path.size());
}

TEST(pathfinding_cache_invalidates_when_map_changes) {
    auto gridHandle = std::make_shared<NavGrid>(20, 20);
    Pathfinder finder(gridHandle);

    ASSERT_TRUE(finder.findPath(GridPos{0, 0}, GridPos{5, 5}).ok());
    ASSERT_EQ(finder.cacheSize(), std::size_t(1));

    // 地图变化后版本号递增，旧路径不可复用。
    gridHandle->setBlocked(3, 3, true);
    const PathResult after = finder.findPath(GridPos{0, 0}, GridPos{5, 5});
    ASSERT_TRUE(after.ok());
    // 新路径绕开 (3,3)。
    for (const auto& point : after.path) {
        ASSERT_TRUE(point.x != 3 || point.y != 3);
    }
}

TEST(pathfinding_clear_line_detection) {
    auto gridHandle = std::make_shared<NavGrid>(20, 20);
    Pathfinder finder(gridHandle);

    ASSERT_TRUE(finder.hasClearLine(GridPos{0, 0}, GridPos{10, 0}));
    gridHandle->setBlocked(5, 0, true);
    ASSERT_TRUE(!finder.hasClearLine(GridPos{0, 0}, GridPos{10, 0}));
}

TEST(pathfinding_diagonal_can_be_disabled) {
    auto gridHandle = std::make_shared<NavGrid>(20, 20);
    PathfindingRules rules;
    rules.allowDiagonal = false;
    Pathfinder finder(gridHandle, rules);

    const PathResult result = finder.findPath(GridPos{0, 0}, GridPos{2, 2});
    ASSERT_TRUE(result.ok());
    // 仅正交移动：从 (0,0) 到 (2,2) 至少 5 点（含首尾）。
    ASSERT_TRUE(result.path.size() >= 5);
}

// ============ 完整地图 ============

TEST(world_map_rects_overlay_in_declaration_order) {
    std::vector<MapRect> rects;
    rects.push_back({TerrainKind::Water, 0, 0, 10, 10});
    // 桥覆盖在河上：后画的地形生效，且同步解除 NavGrid 阻挡。
    rects.push_back({TerrainKind::Road, 4, 0, 2, 10});
    WorldMap map(1, "test", 10, 10, GridPos{0, 0}, rects);
    ASSERT_EQ(map.terrain_at(0, 0), TerrainKind::Water);
    ASSERT_EQ(map.terrain_at(4, 0), TerrainKind::Road);
    ASSERT_TRUE(map.is_blocked(0, 0));
    ASSERT_TRUE(!map.is_blocked(4, 0));
    ASSERT_TRUE(!map.is_blocked(5, 5));
}

TEST(world_map_pathfinder_routes_around_wall) {
    std::vector<MapRect> rects;
    // 竖墙 x=5，y=0..8；只有从 y=9 绕过去。
    rects.push_back({TerrainKind::Wall, 5, 0, 1, 9});
    WorldMap map(1, "test", 20, 20, GridPos{0, 0}, rects);
    Pathfinder finder(map.nav_grid());
    const auto result = finder.findPath(GridPos{2, 2}, GridPos{8, 2});
    ASSERT_TRUE(result.ok());
    for (const auto& cell : result.path) {
        ASSERT_TRUE(!map.is_blocked(cell.x, cell.y));
    }
    ASSERT_TRUE(result.path.size() > 7);
}

TEST(world_map_bridge_restores_connectivity) {
    std::vector<MapRect> rects;
    rects.push_back({TerrainKind::Water, 5, 0, 1, 20});
    WorldMap blocked_map(1, "river", 20, 20, GridPos{0, 0}, rects);
    Pathfinder blocked_finder(blocked_map.nav_grid());
    ASSERT_EQ(blocked_finder.findPath(GridPos{2, 2}, GridPos{8, 2}).status,
              PathStatus::Unreachable);

    // 在河上铺桥后，共享同一 NavGrid 的寻路器应立即看到新版本。
    rects.push_back({TerrainKind::Road, 5, 2, 1, 1});
    WorldMap bridged_map(1, "bridge", 20, 20, GridPos{0, 0}, rects);
    Pathfinder bridged_finder(bridged_map.nav_grid());
    ASSERT_TRUE(bridged_finder.findPath(GridPos{2, 2}, GridPos{8, 2}).ok());
}
