#pragma once

// 完整世界地图（方案 5「服务端权威 A*」的地图数据模型）。
//
// 契约：
// - 地图是 columns × rows 的瓦片网格，瓦片坐标即世界坐标（整数单位）。
// - 地形由【有序矩形区域】定义：后面的区域覆盖前面的区域，因此可以用
//   "河道 + 桥" 这类叠加表达；默认地形为草地。
// - 从同一份矩形表同时构建 NavGrid（服务端寻路）与客户端地图快照，
//   保证服务端阻挡判定与客户端绘制的是同一张地图（不会出现"看得见走得过"）。
//
// 纯逻辑，无 IO：JSON 解析由 infrastructure 层完成。

#include <cstdint>
#include <memory>
#include <ostream>
#include <vector>

#include "game/domain/pathfinding.hpp"

namespace game::domain {

// 地形种类。数值是协议 map.snapshot 的 rect_kinds 取值，追加新种类只能往后加。
enum class TerrainKind : std::uint8_t {
    Grass = 0,
    Road = 1,
    Plaza = 2,
    Water = 3,
    Wall = 4,
    Forest = 5,
};

inline std::ostream& operator<<(std::ostream& out, TerrainKind kind) {
    return out << static_cast<int>(kind);
}

// 矩形地形区域：覆盖 [x, x+w) × [y, y+h)。
struct MapRect {
    TerrainKind kind{TerrainKind::Grass};
    int x{0};
    int y{0};
    int w{0};
    int h{0};

    bool operator==(const MapRect& other) const {
        return kind == other.kind && x == other.x && y == other.y &&
               w == other.w && h == other.h;
    }
};

// 地形是否阻挡移动。水域、墙体、密林不可通行；草地/道路/广场可通行。
bool terrain_blocks(TerrainKind kind);

// 世界地图。
class WorldMap {
public:
    WorldMap() = default;
    WorldMap(std::uint64_t id, std::string name, int columns, int rows,
             GridPos spawn, std::vector<MapRect> rects);

    // 用矩形表（重新）生成地形与导航网格。
    void rebuild();

    std::uint64_t id() const noexcept { return id_; }
    const std::string& name() const noexcept { return name_; }
    int columns() const noexcept { return columns_; }
    int rows() const noexcept { return rows_; }
    GridPos spawn() const noexcept { return spawn_; }
    const std::vector<MapRect>& rects() const noexcept { return rects_; }
    const std::vector<TerrainKind>& cells() const noexcept { return cells_; }
    const std::shared_ptr<NavGrid>& nav_grid() const noexcept { return grid_; }

    bool in_bounds(int x, int y) const;
    TerrainKind terrain_at(int x, int y) const;
    bool is_blocked(int x, int y) const;

    static constexpr TerrainKind kDefaultTerrain = TerrainKind::Grass;

private:
    std::uint64_t id_{0};
    std::string name_;
    int columns_{0};
    int rows_{0};
    GridPos spawn_{};
    std::vector<MapRect> rects_;
    std::vector<TerrainKind> cells_;
    std::shared_ptr<NavGrid> grid_;
};

} // namespace game::domain
