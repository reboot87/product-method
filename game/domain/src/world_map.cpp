#include "game/domain/world_map.hpp"

#include <algorithm>
#include <string>
#include <utility>

namespace game::domain {

bool terrain_blocks(TerrainKind kind) {
    switch (kind) {
    case TerrainKind::Water:
    case TerrainKind::Wall:
    case TerrainKind::Forest:
        return true;
    case TerrainKind::Grass:
    case TerrainKind::Road:
    case TerrainKind::Plaza:
    default:
        return false;
    }
}

WorldMap::WorldMap(std::uint64_t id, std::string name, int columns, int rows,
                   GridPos spawn, std::vector<MapRect> rects)
    : id_(id),
      name_(std::move(name)),
      columns_(columns),
      rows_(rows),
      spawn_(spawn),
      rects_(std::move(rects)) {
    rebuild();
}

void WorldMap::rebuild() {
    const std::size_t count = static_cast<std::size_t>(columns_) *
                              static_cast<std::size_t>(rows_);
    cells_.assign(count, kDefaultTerrain);
    grid_ = std::make_shared<NavGrid>(columns_, rows_);

    // 矩形按声明顺序覆盖：后画的地形覆盖先画的，支持「河道上铺桥」。
    for (const MapRect& rect : rects_) {
        const int x0 = std::max(0, rect.x);
        const int y0 = std::max(0, rect.y);
        const int x1 = std::min(columns_, rect.x + rect.w);
        const int y1 = std::min(rows_, rect.y + rect.h);
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                cells_[static_cast<std::size_t>(x + y * columns_)] = rect.kind;
            }
        }
    }

    // 同步导航网格的阻挡位图。逐格 setBlocked 会递增版本号很多次，
    // 但地图只在启动时构建一次；寻路器持有共享句柄，版本号正确即可。
    for (int y = 0; y < rows_; ++y) {
        for (int x = 0; x < columns_; ++x) {
            const TerrainKind kind = cells_[static_cast<std::size_t>(x + y * columns_)];
            if (terrain_blocks(kind)) {
                grid_->setBlocked(x, y, true);
            }
        }
    }
}

bool WorldMap::in_bounds(int x, int y) const {
    return x >= 0 && y >= 0 && x < columns_ && y < rows_;
}

TerrainKind WorldMap::terrain_at(int x, int y) const {
    if (!in_bounds(x, y)) return kDefaultTerrain;
    return cells_[static_cast<std::size_t>(x + y * columns_)];
}

bool WorldMap::is_blocked(int x, int y) const {
    if (!in_bounds(x, y)) return true;
    return terrain_blocks(terrain_at(x, y));
}

} // namespace game::domain
