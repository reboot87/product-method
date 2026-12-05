#pragma once

// AOI（Area of Interest）兴趣区域管理。
// 需求 3.3：按格子划分，只同步视野内实体。
// 方案 6.2：地图切分 32×32 格子，跨格增量更新；广播前做兴趣过滤 +
// 距离裁剪 + 消息合并。500 人同屏为硬指标，因此这里的实现必须是 O(1) 插入、
// O(格子数) 查询，而不是 O(实体数) 扫描。
//
// 纯逻辑，无 IO：格子容器与查询均为内存操作，便于确定性单测。

#include <cstdint>
#include <unordered_map>
#include <vector>

#include "game/domain/value_types.hpp"

namespace game::domain {

// 网格坐标。
struct GridPos {
    int x{0};
    int y{0};

    bool operator==(const GridPos& other) const { return x == other.x && y == other.y; }
};

// 实体在 AOI 网格中的位置记录。
struct AoiEntity {
    EntityId id{0};
    GridPos cell;
    // 实体所属的格子索引（cellX + cellY * columns）。
    std::int32_t cellIndex{0};
};

// AOI 网格。
//
// 坐标系：以 origin 为网格原点的世界坐标，cellSize 为格子边长。
// 实体位置 -> 格子索引是纯算术，不做浮点比较，避免精度导致的边界抖动。
class AoiGrid {
public:
    // cellSize：格子边长（世界单位）。
    // columns/rows：地图格子数。
    AoiGrid(int cellSize, int columns, int rows);

    int cellSize() const { return cellSize_; }
    int columns() const { return columns_; }
    int rows() const { return rows_; }

    // 世界坐标 -> 格子索引。地图外的坐标返回 -1。
    std::int32_t cellIndexAt(int worldX, int worldY) const;

    // 世界坐标 -> 格子坐标。
    GridPos cellAt(int worldX, int worldY) const;

    // 插入实体。返回 false 表示坐标越界或 id 重复。
    bool insert(EntityId id, int worldX, int worldY);

    // 移动实体。返回 false 表示未找到或新坐标越界（此时实体保持原位）。
    bool move(EntityId id, int worldX, int worldY);

    // 移除实体。返回 false 表示未找到。
    bool remove(EntityId id);

    // 查询指定格子内的实体。
    const std::vector<EntityId>& entitiesInCell(std::int32_t cellIndex) const;

    // 查询以 (worldX, worldY) 为中心、半径 radiusCells 个格子范围内的实体。
    // 只遍历范围内格子，复杂度 O(格子数)，与总实体数无关。
    std::vector<EntityId> queryRange(int worldX, int worldY, int radiusCells) const;

    // 查询圆形范围内的实体（再做一次精确距离过滤）。
    // 用于「距离裁剪」：格子范围是粗筛，圆判定是精筛。
    std::vector<EntityId> queryCircle(int worldX, int worldY, int radiusWorld) const;

    std::size_t entityCount() const { return entities_.size(); }

    // 已占用的格子数（诊断指标：格子利用率的分子）。
    std::size_t occupiedCellCount() const { return cells_.size(); }

private:
    // 查找实体当前所在格子。
    bool locate(EntityId id, std::int32_t& cellIndex) const;

    int cellSize_{32};
    int columns_{1};
    int rows_{1};
    // cellIndex -> 实体 id 列表。
    std::unordered_map<std::int32_t, std::vector<EntityId>> cells_;
    // entityId -> 位置记录。
    std::unordered_map<EntityId, AoiEntity> entities_;
};

} // namespace game::domain
