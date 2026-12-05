#include "game/domain/aoi.hpp"

#include <algorithm>
#include <cmath>

namespace game::domain {

namespace {

const std::vector<EntityId>& emptyBucket() {
    static const std::vector<EntityId> kEmpty;
    return kEmpty;
}

} // namespace

AoiGrid::AoiGrid(int cellSize, int columns, int rows)
    : cellSize_(cellSize > 0 ? cellSize : 1),
      columns_(columns > 0 ? columns : 1),
      rows_(rows > 0 ? rows : 1) {}

std::int32_t AoiGrid::cellIndexAt(int worldX, int worldY) const {
    // 用除法取整：负坐标向零截断会导致格子边界不一致，故显式向下取整。
    const int cellX = static_cast<int>(std::floor(static_cast<double>(worldX) / cellSize_));
    const int cellY = static_cast<int>(std::floor(static_cast<double>(worldY) / cellSize_));
    if (cellX < 0 || cellY < 0 || cellX >= columns_ || cellY >= rows_) {
        return -1;
    }
    return static_cast<std::int32_t>(cellX + cellY * columns_);
}

GridPos AoiGrid::cellAt(int worldX, int worldY) const {
    const int cellX = static_cast<int>(std::floor(static_cast<double>(worldX) / cellSize_));
    const int cellY = static_cast<int>(std::floor(static_cast<double>(worldY) / cellSize_));
    GridPos pos;
    pos.x = cellX;
    pos.y = cellY;
    return pos;
}

bool AoiGrid::insert(EntityId id, int worldX, int worldY) {
    if (entities_.find(id) != entities_.end()) {
        return false;
    }
    const std::int32_t cellIndex = cellIndexAt(worldX, worldY);
    if (cellIndex < 0) {
        return false;
    }

    AoiEntity entity;
    entity.id = id;
    entity.cell = cellAt(worldX, worldY);
    entity.cellIndex = cellIndex;
    entities_.emplace(id, entity);
    cells_[cellIndex].push_back(id);
    return true;
}

bool AoiGrid::move(EntityId id, int worldX, int worldY) {
    auto it = entities_.find(id);
    if (it == entities_.end()) {
        return false;
    }
    const std::int32_t newCell = cellIndexAt(worldX, worldY);
    if (newCell < 0) {
        return false;
    }
    if (newCell == it->second.cellIndex) {
        // 同格移动：不改动格子容器，仅更新记录。
        it->second.cell = cellAt(worldX, worldY);
        return true;
    }

    // 跨格：从旧格移除，加入新格。
    auto oldBucket = cells_.find(it->second.cellIndex);
    if (oldBucket != cells_.end()) {
        auto& bucket = oldBucket->second;
        bucket.erase(std::remove(bucket.begin(), bucket.end(), id), bucket.end());
        if (bucket.empty()) {
            cells_.erase(oldBucket);
        }
    }
    cells_[newCell].push_back(id);
    it->second.cell = cellAt(worldX, worldY);
    it->second.cellIndex = newCell;
    return true;
}

bool AoiGrid::remove(EntityId id) {
    auto it = entities_.find(id);
    if (it == entities_.end()) {
        return false;
    }
    auto bucket = cells_.find(it->second.cellIndex);
    if (bucket != cells_.end()) {
        auto& ids = bucket->second;
        ids.erase(std::remove(ids.begin(), ids.end(), id), ids.end());
        if (ids.empty()) {
            cells_.erase(bucket);
        }
    }
    entities_.erase(it);
    return true;
}

bool AoiGrid::locate(EntityId id, std::int32_t& cellIndex) const {
    auto it = entities_.find(id);
    if (it == entities_.end()) {
        return false;
    }
    cellIndex = it->second.cellIndex;
    return true;
}

const std::vector<EntityId>& AoiGrid::entitiesInCell(std::int32_t cellIndex) const {
    auto it = cells_.find(cellIndex);
    if (it == cells_.end()) {
        return emptyBucket();
    }
    return it->second;
}

std::vector<EntityId> AoiGrid::queryRange(int worldX, int worldY, int radiusCells) const {
    std::vector<EntityId> result;
    if (radiusCells < 0) {
        return result;
    }

    const GridPos center = cellAt(worldX, worldY);
    const int minX = std::max(0, center.x - radiusCells);
    const int maxX = std::min(columns_ - 1, center.x + radiusCells);
    const int minY = std::max(0, center.y - radiusCells);
    const int maxY = std::min(rows_ - 1, center.y + radiusCells);

    for (int cellY = minY; cellY <= maxY; ++cellY) {
        for (int cellX = minX; cellX <= maxX; ++cellX) {
            const std::int32_t index = static_cast<std::int32_t>(cellX + cellY * columns_);
            auto it = cells_.find(index);
            if (it == cells_.end()) {
                continue;
            }
            result.insert(result.end(), it->second.begin(), it->second.end());
        }
    }
    return result;
}

std::vector<EntityId> AoiGrid::queryCircle(int worldX, int worldY, int radiusWorld) const {
    std::vector<EntityId> result;
    if (radiusWorld < 0) {
        return result;
    }

    // 粗筛：格子范围需覆盖整个圆，取外接方框。
    const int radiusCells = (radiusWorld + cellSize_ - 1) / cellSize_;
    const GridPos center = cellAt(worldX, worldY);
    const int minX = std::max(0, center.x - radiusCells);
    const int maxX = std::min(columns_ - 1, center.x + radiusCells);
    const int minY = std::max(0, center.y - radiusCells);
    const int maxY = std::min(rows_ - 1, center.y + radiusCells);

    const long long radiusSquared = static_cast<long long>(radiusWorld) * radiusWorld;

    for (int cellY = minY; cellY <= maxY; ++cellY) {
        for (int cellX = minX; cellX <= maxX; ++cellX) {
            const std::int32_t index = static_cast<std::int32_t>(cellX + cellY * columns_);
            auto it = cells_.find(index);
            if (it == cells_.end()) {
                continue;
            }
            for (const EntityId id : it->second) {
                auto entity = entities_.find(id);
                if (entity == entities_.end()) {
                    continue;
                }
                // 精筛：格子中心到实体的近似距离。
                const int entityWorldX = entity->second.cell.x * cellSize_ + cellSize_ / 2;
                const int entityWorldY = entity->second.cell.y * cellSize_ + cellSize_ / 2;
                const long long dx = static_cast<long long>(entityWorldX) - worldX;
                const long long dy = static_cast<long long>(entityWorldY) - worldY;
                if (dx * dx + dy * dy <= radiusSquared) {
                    result.push_back(id);
                }
            }
        }
    }
    return result;
}

} // namespace game::domain
