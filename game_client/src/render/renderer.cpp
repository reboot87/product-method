#include "game_client/render/renderer.hpp"

#include <SDL.h>
#include <SDL_ttf.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "game_client/constants.hpp"

namespace game::client {

namespace {

constexpr double kPi = 3.14159265358979323846;

SDL_Color color(const unsigned char rgba[4]) {
    return SDL_Color{rgba[0], rgba[1], rgba[2], rgba[3]};
}

SDL_Color shade(SDL_Color value, double factor) {
    const auto scale = [factor](unsigned char channel) {
        return static_cast<unsigned char>(std::clamp(
            static_cast<int>(std::lround(channel * factor)), 0, 255));
    };
    return SDL_Color{scale(value.r), scale(value.g), scale(value.b), value.a};
}

std::string color_key(SDL_Color value) {
    return std::to_string(value.r) + "_" + std::to_string(value.g) + "_" +
           std::to_string(value.b) + "_" + std::to_string(value.a);
}

SDL_Color class_color(std::uint32_t class_id, bool local) {
    static const std::array<std::array<unsigned char, 4>, 5> palette{{
        {{220, 90, 80, 255}},
        {{130, 110, 235, 255}},
        {{110, 210, 120, 255}},
        {{235, 210, 110, 255}},
        {{230, 130, 210, 255}},
    }};
    const auto& entry = palette[class_id % palette.size()];
    if (local) return color(kColorLocal);
    return SDL_Color{entry[0], entry[1], entry[2], entry[3]};
}

const char* class_name(std::uint32_t class_id) {
    static const std::array<const char*, 5> names{{"战士", "法师", "游侠", "牧师", "工匠"}};
    return names[class_id % names.size()];
}

// 确定性哈希：同一世界坐标永远得到同一地形与装饰，不依赖随机数状态。
std::uint32_t tile_hash(int x, int y, std::uint32_t salt) {
    std::uint32_t value = static_cast<std::uint32_t>(x) * kTerrainHashScale ^
                          static_cast<std::uint32_t>(y) * 0x9e3779b9u ^ salt;
    value ^= value >> kTerrainHashShift;
    value *= 0x85ebca6bu;
    value ^= value >> kTerrainHashShift;
    return value;
}

enum class Terrain { Grass, GrassDeep, Road, Plaza, Water, Bank, Wall };

// 河流中心线：随 x 正弦弯曲，避免第一版的水平直线水带。
double river_center_y(int tx) {
    return kRiverBaseY + kRiverAmplitude * std::sin(tx * kRiverFrequency);
}

Terrain terrain_at(int tx, int ty) {
    const double river_y = river_center_y(tx);
    const double river_distance = std::abs(static_cast<double>(ty) - river_y);
    if (river_distance <= kRiverHalfWidth) return Terrain::Water;
    if (river_distance <= kRiverHalfWidth + 1.0) return Terrain::Bank;

    // 城镇广场与十字主路：中心区域用石板，向外延伸成道路。
    if (std::abs(tx) <= kPlazaRadius && std::abs(ty) <= kPlazaRadius) return Terrain::Plaza;
    if (std::abs(tx) <= kRoadHalfWidth && std::abs(ty) <= kRoadLength) return Terrain::Road;
    if (std::abs(ty) <= kRoadHalfWidth && std::abs(tx) <= kRoadLength) return Terrain::Road;

    // 外围按到城镇的距离划分密林与草地。
    const double dist = std::hypot(static_cast<double>(tx), static_cast<double>(ty));
    if (dist > kForestStartRadius) return Terrain::GrassDeep;
    return Terrain::Grass;
}

void put_pixel(Uint32* pixels, int w, int h, int x, int y, SDL_Color c,
               const SDL_PixelFormat* format) {
    if (x < 0 || y < 0 || x >= w || y >= h) return;
    pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
           static_cast<std::size_t>(x)] =
        SDL_MapRGBA(format, c.r, c.g, c.b, c.a);
}

void rect_px(Uint32* pixels, int w, int h, int x, int y, int rw, int rh, SDL_Color c,
             const SDL_PixelFormat* format) {
    for (int row = y; row < y + rh; ++row) {
        for (int col = x; col < x + rw; ++col) {
            put_pixel(pixels, w, h, col, row, c, format);
        }
    }
}

void circle_px(Uint32* pixels, int w, int h, int cx, int cy, int radius, SDL_Color c,
               const SDL_PixelFormat* format, bool filled) {
    for (int y = -radius; y <= radius; ++y) {
        const int span = static_cast<int>(std::lround(
            std::sqrt(std::max(0, radius * radius - y * y))));
        if (filled) {
            for (int x = -span; x <= span; ++x) {
                put_pixel(pixels, w, h, cx + x, cy + y, c, format);
            }
        } else {
            put_pixel(pixels, w, h, cx - span, cy + y, c, format);
            put_pixel(pixels, w, h, cx + span, cy + y, c, format);
        }
    }
}

struct DrawItem {
    SDL_Texture* texture{nullptr};
    double x{0.0};
    double y{0.0};
    int width{0};
    int height{0};
    double sort_y{0.0};
};

// 建筑锚点（世界瓦片坐标）+ 外观样式。程序化生成，非网络实体。
struct BuildingAnchor {
    int tx{0};
    int ty{0};
    int style{0};
};

// 城镇建筑布局：环绕广场，留出主路与玩家出生点。
const std::array<BuildingAnchor, kBuiltStructureCount>& building_layout() {
    static const std::array<BuildingAnchor, kBuiltStructureCount> layout{{
        {-8, -7, 0}, {-3, -9, 1}, {3, -9, 2}, {8, -7, 0},
        {-10, -1, 1}, {10, -1, 2},
        {-9, 6, 2}, {-4, 9, 0}, {3, 9, 1}, {9, 6, 0},
        {0, 13, 2},
    }};
    return layout;
}

} // namespace

fw::Result<void> NullRenderer::init(const RendererConfig& config) {
    config_ = config;
    ready_ = true;
    return {};
}

void NullRenderer::shutdown() { ready_ = false; }

bool NullRenderer::ready() const { return ready_; }

fw::Result<void> NullRenderer::render(const WorldState&, const Camera&, const UiState&) {
    if (!ready_) return fw::make_error(fw::ErrorCode::Internal, "NullRenderer 未初始化");
    ++frame_count_;
    return {};
}

int NullRenderer::width() const { return config_.width; }

int NullRenderer::height() const { return config_.height; }

struct SdlRenderer::Impl {
    SDL_Window* window{nullptr};
    SDL_Renderer* renderer{nullptr};
    TTF_Font* font{nullptr};
    TTF_Font* small_font{nullptr};
    TTF_Font* title_font{nullptr};
    TTF_Font* huge_font{nullptr};
    std::map<std::string, SDL_Texture*> textures;
    int width{0};
    int height{0};
    bool ready{false};
    // 结算动画时钟覆盖：非空时用该时刻计算动画进度（离线逐帧导出用）。
    bool has_animation_override{false};
    std::chrono::steady_clock::time_point animation_override{};

    ~Impl() { shutdown(); }

    void shutdown() {
        for (auto& entry : textures) {
            if (entry.second != nullptr) SDL_DestroyTexture(entry.second);
        }
        textures.clear();
        if (font != nullptr) TTF_CloseFont(font);
        if (small_font != nullptr) TTF_CloseFont(small_font);
        if (title_font != nullptr) TTF_CloseFont(title_font);
        if (huge_font != nullptr) TTF_CloseFont(huge_font);
        font = nullptr;
        small_font = nullptr;
        title_font = nullptr;
        huge_font = nullptr;
        if (renderer != nullptr) SDL_DestroyRenderer(renderer);
        if (window != nullptr) SDL_DestroyWindow(window);
        renderer = nullptr;
        window = nullptr;
        ready = false;
    }

    using Painter = std::function<void(Uint32*, int, int, const SDL_PixelFormat*)>;

    SDL_Texture* build_texture(const std::string& key, int w, int h, Painter painter) {
        const auto found = textures.find(key);
        if (found != textures.end()) return found->second;
        SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormat(
            0, w, h, 32, SDL_PIXELFORMAT_RGBA8888);
        if (surface == nullptr) return nullptr;
        if (SDL_LockSurface(surface) == 0) {
            painter(static_cast<Uint32*>(surface->pixels), w, h, surface->format);
            SDL_UnlockSurface(surface);
        }
        SDL_Texture* texture = SDL_CreateTextureFromSurface(renderer, surface);
        SDL_FreeSurface(surface);
        textures[key] = texture;
        return texture;
    }

    SDL_Texture* terrain_texture(Terrain kind, int variant) {
        const std::string key = "terrain_" + std::to_string(static_cast<int>(kind)) + "_" +
                                std::to_string(variant);
        return build_texture(key, kDefaultTilePixels, kDefaultTilePixels,
                             [kind, variant](Uint32* px, int w, int h, const SDL_PixelFormat* fmt) {
            const bool alternate = (variant % 2) == 1;
            if (kind == Terrain::Water) {
                rect_px(px, w, h, 0, 0, w, h, alternate ? color(kColorWaterAlt)
                                                        : color(kColorWater), fmt);
                for (int y = 2; y < h; y += 6) {
                    const int offset = (variant * 3 + y) % 5;
                    for (int x = 0; x < w - 4; ++x) {
                        if ((x + offset) % 8 < 3) {
                            put_pixel(px, w, h, x, y, color(kColorWaterFoam), fmt);
                        }
                    }
                }
                return;
            }
            if (kind == Terrain::Bank) {
                rect_px(px, w, h, 0, 0, w, h, color(kColorBank), fmt);
                std::uint32_t seed = 0x51u + static_cast<std::uint32_t>(variant) * 104729u;
                for (int i = 0; i < 12; ++i) {
                    seed = seed * 1664525u + 1013904223u;
                    const int x = static_cast<int>(seed >> 16) % w;
                    seed = seed * 1664525u + 1013904223u;
                    const int y = static_cast<int>(seed >> 16) % h;
                    circle_px(px, w, h, x, y, 1, color(kColorStone), fmt, true);
                }
                return;
            }
            if (kind == Terrain::Wall) {
                // 砖墙：深灰底 + 错缝砖块 + 亮边，和道路明显区分。
                rect_px(px, w, h, 0, 0, w, h, color(kColorWallBrick), fmt);
                const int brick_w = 10;
                const int brick_h = 8;
                for (int y = 0; y < h; y += brick_h) {
                    rect_px(px, w, h, 0, y, w, 1, color(kColorWallShade), fmt);
                    const int shift = ((y / brick_h) % 2) * (brick_w / 2);
                    for (int x = shift; x < w; x += brick_w) {
                        rect_px(px, w, h, x, y, 1, brick_h, color(kColorWallShade), fmt);
                        rect_px(px, w, h, x + 1, y + 1, brick_w - 2, 1, color(kColorWall), fmt);
                    }
                }
                return;
            }
            if (kind == Terrain::Plaza || kind == Terrain::Road) {
                const SDL_Color base = kind == Terrain::Plaza
                                           ? color(kColorPlazaBase)
                                           : (alternate ? color(kColorStoneAlt)
                                                        : color(kColorStone));
                rect_px(px, w, h, 0, 0, w, h, base, fmt);
                // 石板缝：错缝铺装，明显区别于第一版的纯色竖条。
                const int cell = kind == Terrain::Plaza ? 16 : 10;
                for (int y = 0; y < h; y += cell) {
                    rect_px(px, w, h, 0, y, w, 1, color(kColorStoneSeam), fmt);
                    const int shift = ((y / cell) % 2) * (cell / 2);
                    for (int x = shift; x < w; x += cell) {
                        rect_px(px, w, h, x, y, 1, cell, color(kColorStoneSeam), fmt);
                    }
                }
                return;
            }
            // 草地 / 密林：密林底色更深、草叶更密，形成区域层次。
            const bool deep = kind == Terrain::GrassDeep;
            rect_px(px, w, h, 0, 0, w, h, deep ? color(kColorGrassDeep)
                                               : (alternate ? color(kColorGrassAlt)
                                                            : color(kColorGrass)), fmt);
            std::uint32_t seed = 0x1234u + static_cast<std::uint32_t>(variant) * 7919u;
            const int blades = deep ? 40 : 22;
            for (int i = 0; i < blades; ++i) {
                seed = seed * 1664525u + 1013904223u;
                const int x = static_cast<int>(seed >> 16) % w;
                seed = seed * 1664525u + 1013904223u;
                const int y = static_cast<int>(seed >> 16) % h;
                const SDL_Color blade = deep ? shade(color(kColorGrassBlade), 0.8)
                                             : color(kColorGrassBlade);
                put_pixel(px, w, h, x, y, blade, fmt);
                put_pixel(px, w, h, x, y - 1, blade, fmt);
            }
        });
    }

    SDL_Texture* decoration_texture(const std::string& kind) {
        const std::string key = "decor_" + kind;
        if (kind == "tree") {
            return build_texture(key, kTreePixels, kTreePixels,
                                 [](Uint32* px, int w, int h, const SDL_PixelFormat* fmt) {
                circle_px(px, w, h, w / 2, h - 11, 11, color(kColorShadow), fmt, true);
                rect_px(px, w, h, w / 2 - 3, h - 20, 6, 18, color(kColorTrunk), fmt);
                circle_px(px, w, h, w / 2, 15, 13, color(kColorLeaves), fmt, true);
                circle_px(px, w, h, w / 2 - 5, 11, 8, color(kColorLeavesLight), fmt, true);
                circle_px(px, w, h, w / 2 + 6, 17, 7, color(kColorLeaves), fmt, true);
            });
        }
        if (kind == "rock") {
            return build_texture(key, kRockPixels, kRockPixels,
                                 [](Uint32* px, int w, int h, const SDL_PixelFormat* fmt) {
                circle_px(px, w, h, w / 2, h - 8, 9, color(kColorShadow), fmt, true);
                circle_px(px, w, h, w / 2, h / 2, 9, color(kColorRock), fmt, true);
                circle_px(px, w, h, w / 2 - 3, h / 2 - 3, 4, color(kColorRockLight), fmt, true);
            });
        }
        return build_texture(key, 14, 14,
                             [](Uint32* px, int w, int h, const SDL_PixelFormat* fmt) {
            rect_px(px, w, h, w / 2, 6, 1, 7, color(kColorGrassBlade), fmt);
            circle_px(px, w, h, w / 2, 4, 3, color(kColorFlower), fmt, true);
            put_pixel(px, w, h, w / 2, 4, color(kColorFlowerGold), fmt);
        });
    }

    // 权威怪物：红色兽体 + 耳朵 + 亮眼，和玩家/装饰一眼可区分。
    SDL_Texture* monster_texture(std::uint32_t template_id) {
        const std::string key = "monster_" + std::to_string(template_id);
        return build_texture(key, kDefaultTilePixels, kCharacterPixels,
                             [template_id](Uint32* px, int w, int h,
                                           const SDL_PixelFormat* fmt) {
            circle_px(px, w, h, w / 2, h - 8, 11, color(kColorShadow), fmt, true);
            const int body_r = 10 + static_cast<int>(template_id % 4) * 2;
            circle_px(px, w, h, w / 2, h / 2, body_r, color(kColorMonsterDark), fmt, true);
            circle_px(px, w, h, w / 2, h / 2 - 2, body_r - 3,
                      color(kColorMonsterBody), fmt, true);
            // 双耳。
            rect_px(px, w, h, w / 2 - 9, h / 2 - body_r - 4, 4, 8,
                    color(kColorMonsterDark), fmt);
            rect_px(px, w, h, w / 2 + 6, h / 2 - body_r - 4, 4, 8,
                    color(kColorMonsterDark), fmt);
            // 双眼。
            circle_px(px, w, h, w / 2 - 5, h / 2 - 4, 2, color(kColorMonsterEye), fmt, true);
            circle_px(px, w, h, w / 2 + 5, h / 2 - 4, 2, color(kColorMonsterEye), fmt, true);
        });
    }

    // 权威掉落物：金色光晕 + 高亮核心。
    SDL_Texture* drop_texture() {
        const std::string key = "drop_loot";
        return build_texture(key, 18, 18,
                             [](Uint32* px, int w, int h, const SDL_PixelFormat* fmt) {
            circle_px(px, w, h, w / 2, h / 2, 8, color(kColorDropGlow), fmt, true);
            circle_px(px, w, h, w / 2, h / 2, 4, color(kColorGold), fmt, true);
            circle_px(px, w, h, w / 2 - 1, h / 2 - 1, 2, color(kColorDropCore), fmt, true);
        });
    }

    // 程序化建筑：地基阴影、砖墙、斜屋顶（带瓦缝）、门窗与烟囱。
    // 三种 style 对应不同屋顶配色；同一 style 永远得到同一像素。
    SDL_Texture* building_texture(int style) {
        const std::string key = "building_" + std::to_string(style);
        const int w = kDefaultTilePixels * kBuildingTileWidthMax;
        const int h = kDefaultTilePixels * kBuildingTileHeightMax + 12;
        return build_texture(key, w, h, [style](Uint32* px, int pw, int ph,
                                                const SDL_PixelFormat* fmt) {
            const SDL_Color roof = style == 0 ? color(kColorRoofRed)
                                              : (style == 1 ? color(kColorRoofBlue)
                                                            : color(kColorRoofBrown));
            // 地面投影。
            circle_px(px, pw, ph, pw / 2, ph - 8, pw / 2 - 6, color(kColorShadow), fmt, true);
            // 墙体：留出左右屋檐。
            const int wall_left = 10;
            const int wall_right = pw - 10;
            const int wall_top = 26;
            const int wall_bottom = ph - 8;
            rect_px(px, pw, ph, wall_left, wall_top, wall_right - wall_left,
                    wall_bottom - wall_top, color(kColorWall), fmt);
            // 砖缝纹理。
            for (int y = wall_top + 6; y < wall_bottom; y += 7) {
                rect_px(px, pw, ph, wall_left, y, wall_right - wall_left, 1,
                        color(kColorWallBrick), fmt);
            }
            for (int x = wall_left + 8; x < wall_right; x += 14) {
                rect_px(px, pw, ph, x, wall_top, 1, wall_bottom - wall_top,
                        shade(color(kColorWallShade), 1.0), fmt);
            }
            // 屋顶：梯形两坡，顶边收窄。
            for (int y = 4; y <= wall_top; ++y) {
                const double t = static_cast<double>(y - 4) / (wall_top - 4);
                const int half = static_cast<int>(std::lround(10 + t * (pw / 2 - 12)));
                const int left = pw / 2 - half;
                const int right = pw / 2 + half;
                rect_px(px, pw, ph, left, y, right - left, 1, roof, fmt);
                // 瓦缝：沿坡面交错亮点。
                if ((y - 4) % 4 == 0) {
                    for (int x = left + 3; x < right - 2; x += 7) {
                        put_pixel(px, pw, ph, x, y, color(kColorRoofTile), fmt);
                    }
                }
            }
            // 屋脊线。
            rect_px(px, pw, ph, pw / 2 - 12, 3, 24, 2, shade(roof, 0.75), fmt);
            // 门。
            const int door_w = 16;
            const int door_h = 22;
            const int door_x = pw / 2 - door_w / 2;
            rect_px(px, pw, ph, door_x, wall_bottom - door_h, door_w, door_h,
                    color(kColorDoor), fmt);
            rect_px(px, pw, ph, door_x - 1, wall_bottom - door_h - 1, door_w + 2, 1,
                    color(kColorWindowFrame), fmt);
            // 两扇窗，暖光。
            for (int wx : {wall_left + 12, wall_right - 26}) {
                rect_px(px, pw, ph, wx, wall_top + 12, 14, 12, color(kColorWindowFrame), fmt);
                rect_px(px, pw, ph, wx + 2, wall_top + 14, 10, 8, color(kColorWindow), fmt);
                rect_px(px, pw, ph, wx + 6, wall_top + 14, 2, 8,
                        color(kColorWindowFrame), fmt);
            }
            // 烟囱。
            rect_px(px, pw, ph, pw / 2 + 16, 8, 8, 16, shade(color(kColorWallShade), 0.9), fmt);
            rect_px(px, pw, ph, pw / 2 + 15, 7, 10, 2, color(kColorWindowFrame), fmt);
        });
    }

    // 中心喷泉：石砌圆池 + 水柱，作为广场视觉焦点。
    SDL_Texture* fountain_texture() {
        return build_texture("fountain", 64, 56,
                             [](Uint32* px, int w, int h, const SDL_PixelFormat* fmt) {
            circle_px(px, w, h, w / 2, h - 10, 26, color(kColorShadow), fmt, true);
            circle_px(px, w, h, w / 2, h - 14, 24, color(kColorFountainStone), fmt, true);
            circle_px(px, w, h, w / 2, h - 14, 19, color(kColorFountain), fmt, true);
            for (int a = 0; a < 12; ++a) {
                const double angle = a * kPi / 6.0;
                const int sx = w / 2 + static_cast<int>(std::lround(std::cos(angle) * 15));
                const int sy = h - 14 + static_cast<int>(std::lround(std::sin(angle) * 15));
                put_pixel(px, w, h, sx, sy, color(kColorWaterFoam), fmt);
            }
            rect_px(px, w, h, w / 2 - 3, 12, 6, h - 28, color(kColorFountainStone), fmt);
            circle_px(px, w, h, w / 2, 12, 6, color(kColorFountainStone), fmt, true);
            circle_px(px, w, h, w / 2, 20, 4, color(kColorWaterFoam), fmt, true);
        });
    }

    // 程序化角色：头、身、四肢、武器与职业配色，按职业和本地标记缓存。
    SDL_Texture* character_texture(std::uint32_t class_id, bool local) {
        const std::string key = "char_" + std::to_string(class_id) + (local ? "_local" : "");
        return build_texture(key, kDefaultTilePixels, kCharacterPixels,
                             [class_id, local](Uint32* px, int w, int h, const SDL_PixelFormat* fmt) {
            const SDL_Color main = class_color(class_id, local);
            const SDL_Color outline = color(kColorOutline);
            const int center = w / 2;
            circle_px(px, w, h, center, h - 3, 10, color(kColorShadow), fmt, true);
            rect_px(px, w, h, center - 7, h - 14, 5, 13, shade(main, 0.55), fmt);
            rect_px(px, w, h, center + 2, h - 14, 5, 13, shade(main, 0.55), fmt);
            rect_px(px, w, h, center - 8, h - 2, 6, 2, outline, fmt);
            rect_px(px, w, h, center + 2, h - 2, 6, 2, outline, fmt);
            rect_px(px, w, h, center - 9, 16, 18, 16, main, fmt);
            rect_px(px, w, h, center - 10, 16, 2, 16, outline, fmt);
            rect_px(px, w, h, center + 8, 16, 2, 16, outline, fmt);
            rect_px(px, w, h, center - 9, 29, 18, 3, color(kColorGold), fmt);
            rect_px(px, w, h, center - 12, 18, 3, 12, shade(main, 0.75), fmt);
            rect_px(px, w, h, center + 9, 18, 3, 12, shade(main, 0.75), fmt);
            circle_px(px, w, h, center, 9, 7, color(kColorSkin), fmt, true);
            circle_px(px, w, h, center, 9, 7, outline, fmt, false);
            rect_px(px, w, h, center - 6, 3, 12, 5, shade(main, 0.65), fmt);
            put_pixel(px, w, h, center - 3, 10, outline, fmt);
            put_pixel(px, w, h, center + 3, 10, outline, fmt);
            rect_px(px, w, h, center + 12, 12, 2, 18, color(kColorWeapon), fmt);
            rect_px(px, w, h, center + 10, 11, 6, 2, color(kColorGold), fmt);
            if (local) circle_px(px, w, h, center, h - 3, 12, color(kColorGlowLocal), fmt, false);
        });
    }

    // 装饰性镇民 / 野兽：视觉上用低饱和配色且不带血条与 ID，
    // 明确区别于服务端权威实体。纯本地生成，不进入 WorldState。
    SDL_Texture* ambient_texture(bool critter, int variant) {
        const std::string key = std::string("ambient_") + (critter ? "critter_" : "villager_") +
                                std::to_string(variant);
        return build_texture(key, kDefaultTilePixels, kCharacterPixels,
                             [critter, variant](Uint32* px, int w, int h,
                                                const SDL_PixelFormat* fmt) {
            const SDL_Color outline = color(kColorOutline);
            const int center = w / 2;
            circle_px(px, w, h, center, h - 3, critter ? 8 : 9, color(kColorShadow), fmt, true);
            if (critter) {
                // 野兽：低矮身体 + 头 + 尾巴，四足。
                const SDL_Color fur = shade(color(kColorAmbientTint), variant % 2 ? 0.8 : 1.0);
                rect_px(px, w, h, center - 11, h - 18, 20, 10, fur, fmt);
                circle_px(px, w, h, center + 10, h - 19, 6, fur, fmt, true);
                rect_px(px, w, h, center - 9, h - 8, 3, 6, shade(fur, 0.7), fmt);
                rect_px(px, w, h, center + 7, h - 8, 3, 6, shade(fur, 0.7), fmt);
                rect_px(px, w, h, center - 13, h - 22, 5, 3, shade(fur, 0.7), fmt);
                put_pixel(px, w, h, center + 12, h - 20, outline, fmt);
            } else {
                // 镇民：朴素长袍 + 头巾，暗淡配色。
                const SDL_Color robe = shade(color(kColorAmbientTint), 0.7 + (variant % 3) * 0.1);
                rect_px(px, w, h, center - 8, 18, 16, h - 24, robe, fmt);
                rect_px(px, w, h, center - 9, 18, 2, h - 24, outline, fmt);
                rect_px(px, w, h, center + 7, 18, 2, h - 24, outline, fmt);
                circle_px(px, w, h, center, 10, 6, color(kColorSkin), fmt, true);
                rect_px(px, w, h, center - 6, 4, 12, 4, shade(robe, 0.8), fmt);
            }
        });
    }

    SDL_Texture* text_texture(const std::string& value, SDL_Color fg, int size,
                              bool outline = false) {
        // alpha 不进缓存 key：动画逐帧改变透明度时复用同一张纹理，
        // 真正的 alpha 由 draw_text 通过 SDL_SetTextureAlphaMod 施加。
        const SDL_Color opaque_fg{fg.r, fg.g, fg.b, 255};
        const std::string key = "text_" + std::to_string(size) + "_" +
                                (outline ? "o_" : "") + color_key(opaque_fg) + "_" + value;
        const auto found = textures.find(key);
        if (found != textures.end()) return found->second;
        TTF_Font* selected = size <= kSmallFontPointSize
                                 ? small_font
                                 : (size >= kHugeFontPointSize
                                        ? huge_font
                                        : (size >= kTitleFontPointSize ? title_font : font));
        if (selected == nullptr) return nullptr;
        SDL_Surface* surface = nullptr;
        if (outline) {
            SDL_Surface* base = TTF_RenderUTF8_Blended(selected, value.c_str(), opaque_fg);
            if (base == nullptr) return nullptr;
            SDL_Surface* backing = TTF_RenderUTF8_Blended(
                selected, value.c_str(), SDL_Color{color(kColorOutline).r,
                                                  color(kColorOutline).g,
                                                  color(kColorOutline).b, 255});
            if (backing != nullptr) {
                SDL_Rect dst{1, 1, base->w, base->h};
                SDL_BlitSurface(backing, nullptr, base, &dst);
                SDL_FreeSurface(backing);
            }
            surface = base;
        } else {
            surface = TTF_RenderUTF8_Blended(selected, value.c_str(), opaque_fg);
        }
        if (surface == nullptr) return nullptr;
        SDL_Texture* texture = SDL_CreateTextureFromSurface(renderer, surface);
        SDL_FreeSurface(surface);
        textures[key] = texture;
        return texture;
    }

    // 用 fg.a 作为纹理 alpha 调制绘制，画完恢复为不透明，避免影响其他文字。
    void draw_text_texture(SDL_Texture* texture, int x, int y, Uint8 alpha) {
        if (texture == nullptr) return;
        (void)SDL_SetTextureAlphaMod(texture, alpha);
        int tw = 0;
        int th = 0;
        if (SDL_QueryTexture(texture, nullptr, nullptr, &tw, &th) == 0) {
            const SDL_Rect target{x, y, tw, th};
            (void)SDL_RenderCopy(renderer, texture, nullptr, &target);
        }
        (void)SDL_SetTextureAlphaMod(texture, 255);
    }

    void draw_text(int x, int y, const std::string& value,
                   SDL_Color fg = color(kColorText), int size = kDefaultFontPointSize,
                   bool outline = false) {
        draw_text_texture(text_texture(value, fg, size, outline), x, y, fg.a);
    }

    // 以 center_x 为水平中心绘制文字（结算面板的大标题用）。
    void draw_text_centered(int center_x, int y, const std::string& value,
                            SDL_Color fg, int size, bool outline = false) {
        SDL_Texture* texture = text_texture(value, fg, size, outline);
        if (texture == nullptr) return;
        int tw = 0;
        int th = 0;
        if (SDL_QueryTexture(texture, nullptr, nullptr, &tw, &th) != 0) return;
        draw_text_texture(texture, center_x - tw / 2, y, fg.a);
    }

    void fill_rect(SDL_Rect rect, SDL_Color fg) {
        SDL_SetRenderDrawColor(renderer, fg.r, fg.g, fg.b, fg.a);
        SDL_RenderFillRect(renderer, &rect);
    }

    void outline_rect(SDL_Rect rect, SDL_Color fg) {
        SDL_SetRenderDrawColor(renderer, fg.r, fg.g, fg.b, fg.a);
        SDL_RenderDrawRect(renderer, &rect);
    }

    void fill_circle(int cx, int cy, int radius, SDL_Color fg) {
        SDL_SetRenderDrawColor(renderer, fg.r, fg.g, fg.b, fg.a);
        for (int y = -radius; y <= radius; ++y) {
            const int span = static_cast<int>(std::lround(
                std::sqrt(std::max(0, radius * radius - y * y))));
            const SDL_Rect line{cx - span, cy + y, span * 2 + 1, 1};
            SDL_RenderFillRect(renderer, &line);
        }
    }

    void round_panel(SDL_Rect rect, SDL_Color fg, SDL_Color border) {
        const int r = std::min(kPanelCornerRadius, std::min(rect.w, rect.h) / 2);
        fill_circle(rect.x + r, rect.y + r, r, fg);
        fill_circle(rect.x + rect.w - r - 1, rect.y + r, r, fg);
        fill_circle(rect.x + r, rect.y + rect.h - r - 1, r, fg);
        fill_circle(rect.x + rect.w - r - 1, rect.y + rect.h - r - 1, r, fg);
        fill_rect(SDL_Rect{rect.x + r, rect.y, rect.w - r * 2, rect.h}, fg);
        fill_rect(SDL_Rect{rect.x, rect.y + r, rect.w, rect.h - r * 2}, fg);

        SDL_SetRenderDrawColor(renderer, border.r, border.g, border.b, border.a);
        for (int y = -r; y <= 0; ++y) {
            const int span = static_cast<int>(std::lround(
                std::sqrt(std::max(0, r * r - y * y))));
            const int cx = rect.x + r;
            SDL_RenderDrawPoint(renderer, cx - span, rect.y + r + y);
            SDL_RenderDrawPoint(renderer, rect.x + rect.w - r - 1 + span, rect.y + r + y);
            SDL_RenderDrawPoint(renderer, cx - span, rect.y + rect.h - r - 1 - y);
            SDL_RenderDrawPoint(renderer, rect.x + rect.w - r - 1 + span,
                                rect.y + rect.h - r - 1 - y);
        }
        outline_rect(SDL_Rect{rect.x + r, rect.y, rect.w - r * 2, rect.h}, border);
        outline_rect(SDL_Rect{rect.x, rect.y + r, rect.w, rect.h - r * 2}, border);
    }

    void panel_title(SDL_Rect rect, const std::string& title) {
        const SDL_Rect header{rect.x, rect.y, rect.w, kPanelTitleHeight};
        fill_rect(header, color(kColorPanelHeader));
        fill_rect(SDL_Rect{rect.x, rect.y + kPanelTitleHeight, rect.w, 1},
                  color(kColorPanelBorder));
        draw_text(rect.x + 9, rect.y + 3, title, color(kColorGold), kSmallFontPointSize, true);
    }

    void bar(SDL_Rect rect, double ratio, SDL_Color background, SDL_Color foreground,
             const std::string& label) {
        fill_rect(rect, background);
        const int filled = static_cast<int>(std::lround(
            std::clamp(ratio, 0.0, 1.0) * static_cast<double>(rect.w)));
        if (filled > 0) {
            fill_rect(SDL_Rect{rect.x, rect.y, filled, rect.h}, foreground);
            fill_rect(SDL_Rect{rect.x, rect.y, filled, 2}, shade(foreground, 1.3));
        }
        outline_rect(rect, color(kColorPanelBorder));
        if (!label.empty()) {
            const int label_w = static_cast<int>(label.size()) * 6;
            draw_text(rect.x + (rect.w - label_w) / 2, rect.y - 1, label,
                      color(kColorText), kSmallFontPointSize, true);
        }
    }

    // 服务端地图的地形编号 -> 本地绘制种类。与 world_map.hpp 的 TerrainKind 对齐。
    Terrain terrain_of(int kind) {
        switch (kind) {
        case 1: return Terrain::Road;
        case 2: return Terrain::Plaza;
        case 3: return Terrain::Water;
        case 4: return Terrain::Wall;
        case 5: return Terrain::GrassDeep;
        default: return Terrain::Grass;
        }
    }

    void draw_terrain(const WorldState& world, const Camera& camera) {
        const int tile = kDefaultTilePixels;
        const double origin_x = width / 2.0 - camera.x() * tile;
        const double origin_y = height / 2.0 - camera.y() * tile;
        const int first_x = static_cast<int>(std::floor(-origin_x / tile)) - 1;
        const int first_y = static_cast<int>(std::floor(-origin_y / tile)) - 1;
        const int last_x = first_x + static_cast<int>(std::ceil(width / tile)) + 3;
        const int last_y = first_y + static_cast<int>(std::ceil(height / tile)) + 3;
        for (int ty = first_y; ty <= last_y; ++ty) {
            for (int tx = first_x; tx <= last_x; ++tx) {
                // 优先用服务端权威地图；未收到 map.snapshot 时回退到本地
                // 程序化地形（兼容旧测试与无地图配置的轻量场景）。
                Terrain kind;
                if (world.has_map()) {
                    const int value = world.map().terrain_at(tx, ty);
                    if (value < 0) continue;  // 地图外：留背景色，不画假地形。
                    kind = terrain_of(value);
                } else {
                    kind = terrain_at(tx, ty);
                }
                const int variant = static_cast<int>(tile_hash(tx, ty, 0x77u) %
                                                     kTerrainTileVariants);
                SDL_Texture* texture = terrain_texture(kind, variant);
                if (texture == nullptr) continue;
                const SDL_Rect dst{static_cast<int>(origin_x + tx * tile),
                                   static_cast<int>(origin_y + ty * tile), tile, tile};
                SDL_RenderCopy(renderer, texture, nullptr, &dst);
            }
        }
    }

    void collect_buildings(const Camera& camera, std::vector<DrawItem>& items) {
        const int tile = kDefaultTilePixels;
        const double origin_x = width / 2.0 - camera.x() * tile;
        const double origin_y = height / 2.0 - camera.y() * tile;
        for (const BuildingAnchor& anchor : building_layout()) {
            SDL_Texture* texture = building_texture(anchor.style);
            if (texture == nullptr) continue;
            const int tw = tile * kBuildingTileWidthMax;
            const int th = tile * kBuildingTileHeightMax + 12;
            const double sx = origin_x + static_cast<double>(anchor.tx) * tile;
            const double sy = origin_y + (static_cast<double>(anchor.ty) + 1.0) * tile;
            items.push_back(DrawItem{texture, sx - tw / 2.0, sy - th, tw, th,
                                     static_cast<double>(anchor.ty) + 1.0});
        }
        SDL_Texture* fountain = fountain_texture();
        if (fountain != nullptr) {
            // 喷泉偏离出生点，避免与主角重叠。
            const double sx = origin_x + (kFountainOffsetX + 0.5) * tile;
            const double sy = origin_y + (kFountainOffsetY + 1.0) * tile;
            items.push_back(DrawItem{fountain, sx - 32.0, sy - 56.0, 64, 56,
                                     kFountainOffsetY + 1.0});
        }
    }

    void collect_decorations(const Camera& camera, std::vector<DrawItem>& items) {
        const int tile = kDefaultTilePixels;
        const double origin_x = width / 2.0 - camera.x() * tile;
        const double origin_y = height / 2.0 - camera.y() * tile;
        const int first_x = static_cast<int>(std::floor(-origin_x / tile)) - 1;
        const int first_y = static_cast<int>(std::floor(-origin_y / tile)) - 1;
        const int last_x = first_x + static_cast<int>(std::ceil(width / tile)) + 3;
        const int last_y = first_y + static_cast<int>(std::ceil(height / tile)) + 3;
        for (int ty = first_y; ty <= last_y; ++ty) {
            for (int tx = first_x; tx <= last_x; ++tx) {
                const Terrain kind = terrain_at(tx, ty);
                if (kind != Terrain::Grass && kind != Terrain::GrassDeep) continue;
                const std::uint32_t roll = tile_hash(tx, ty, 0x9e3779b9u);
                const char* kind_name = nullptr;
                if (roll % kTreeDensityDivisor == 0) kind_name = "tree";
                else if (roll % kRockDensityDivisor == 0) kind_name = "rock";
                else if (roll % kFlowerDensityDivisor == 0) kind_name = "flower";
                if (kind_name == nullptr) continue;
                SDL_Texture* texture = decoration_texture(kind_name);
                if (texture == nullptr) continue;
                const int size = std::string(kind_name) == "tree"
                                     ? kTreePixels
                                     : (std::string(kind_name) == "rock" ? kRockPixels : 14);
                const double sx = origin_x + (static_cast<double>(tx) + 0.5) * tile;
                const double sy = origin_y + (static_cast<double>(ty) + 0.9) * tile;
                items.push_back(DrawItem{texture, sx - size / 2.0, sy - size, size, size,
                                         static_cast<double>(ty) + 0.9});
            }
        }
    }

    // 装饰性镇民与野兽：固定锚点 + 时间驱动的微小摆动。
    // 只在广场与城镇周边活动，避开道路中心。纯视觉，不是服务端实体。
    void collect_ambient(const Camera& camera, std::chrono::steady_clock::time_point now,
                         std::vector<DrawItem>& items) {
        const int tile = kDefaultTilePixels;
        const double origin_x = width / 2.0 - camera.x() * tile;
        const double origin_y = height / 2.0 - camera.y() * tile;
        const double seconds = std::chrono::duration<double>(
            now.time_since_epoch()).count();

        // 环形分布：围绕广场但避开出生点，主角不再被装饰小人围住。
        for (int i = 0; i < kAmbientVillagerCount; ++i) {
            const double angle = i * kPi * 2.0 / static_cast<double>(kAmbientVillagerCount) +
                                 kPi / static_cast<double>(kAmbientVillagerCount);
            const double anchor_x = std::cos(angle) * kAmbientVillagerRing;
            const double anchor_y = std::sin(angle) * kAmbientVillagerRing * 0.6;
            const double phase = seconds * kAmbientBobSpeed + i * kPi / 3.0;
            const double bob = std::sin(phase) * kAmbientBobAmplitude / tile;
            SDL_Texture* texture = ambient_texture(false, i);
            if (texture == nullptr) continue;
            const double sx = origin_x + (anchor_x + 0.5 + bob) * tile;
            const double sy = origin_y + (anchor_y + 0.9) * tile;
            items.push_back(DrawItem{texture, sx - kDefaultTilePixels / 2.0,
                                     sy - kCharacterPixels + 4, kDefaultTilePixels,
                                     kCharacterPixels, anchor_y + 0.9});
        }
        for (int i = 0; i < kAmbientCritterCount; ++i) {
            const double angle = i * kPi * 2.0 / static_cast<double>(kAmbientCritterCount) +
                                 kPi / 5.0;
            const double anchor_x = std::cos(angle) * kAmbientCritterRing;
            const double anchor_y = std::sin(angle) * kAmbientCritterRing * 0.55;
            const double phase = seconds * kAmbientBobSpeed * 1.4 + i;
            const double bob = std::sin(phase) * kAmbientBobAmplitude / tile;
            SDL_Texture* texture = ambient_texture(true, i);
            if (texture == nullptr) continue;
            const double sx = origin_x + (anchor_x + 0.5 + bob) * tile;
            const double sy = origin_y + (anchor_y + 0.9) * tile;
            items.push_back(DrawItem{texture, sx - kDefaultTilePixels / 2.0,
                                     sy - kCharacterPixels + 10, kDefaultTilePixels,
                                     kCharacterPixels, anchor_y + 0.9});
        }
    }

    void collect_entities(const WorldState& world, const Camera& camera,
                          std::vector<DrawItem>& items) {
        for (const EntityState& entity : world.entities()) {
            // 本地主角单独画在最上层（放大 + 光环 + 标签），不进 y 排序队列。
            if (entity.local) continue;
            if (world.visible_ids().count(entity.id) == 0) continue;
            SDL_Texture* texture = character_texture(entity.class_id, false);
            if (texture == nullptr) continue;
            const double sx = camera.world_to_screen_x(entity.render_x, width);
            const double sy = camera.world_to_screen_y(entity.render_y, height);
            items.push_back(DrawItem{texture, sx - kDefaultTilePixels / 2.0,
                                     sy - kCharacterPixels + 4, kDefaultTilePixels,
                                     kCharacterPixels, entity.render_y});
        }
    }

    // 权威世界实体（怪物/掉落）：由服务端 entity.snapshot 驱动，
    // 与本地程序化装饰严格区分——只有这里绘制的才是真实可交互目标。
    void collect_world_entities(const WorldState& world, const Camera& camera,
                                std::vector<DrawItem>& items) {
        for (const WorldEntity& entity : world.world_entities()) {
            SDL_Texture* texture = entity.kind == 1 ? monster_texture(entity.template_id)
                                                    : drop_texture();
            if (texture == nullptr) continue;
            const double sx = camera.world_to_screen_x(entity.render_x, width);
            const double sy = camera.world_to_screen_y(entity.render_y, height);
            const int size = entity.kind == 1 ? kCharacterPixels : 18;
            items.push_back(DrawItem{texture, sx - size / 2.0, sy - size + 4,
                                     size, size, entity.render_y});
        }
    }

    // 本地主角：2 倍尺寸 + 脚下光环 + 头顶"你"标签，单独绘制在全部实体之上，
    // 保证任何场景里都是视觉焦点。这里只做渲染，不触碰任何权威状态。
    // 绘制服务端 A* 规划的路线：青绿虚线 + 路点标记 + 终点旗帜。
    // 这是"权威寻路"的可视证据：玩家能看到角色确实沿折线绕过墙体。
    void draw_path(const WorldState& world, const Camera& camera) {
        const PathView& path = world.path();
        if (path.waypoints.size() < 2) return;
        const SDL_Color line = path.degraded ? color(kColorHit) : color(kColorTarget);
        SDL_SetRenderDrawColor(renderer, line.r, line.g, line.b, 200);
        for (std::size_t i = 1; i < path.waypoints.size(); ++i) {
            const double ax = camera.world_to_screen_x(path.waypoints[i - 1].first, width);
            const double ay = camera.world_to_screen_y(path.waypoints[i - 1].second, height);
            const double bx = camera.world_to_screen_x(path.waypoints[i].first, width);
            const double by = camera.world_to_screen_y(path.waypoints[i].second, height);
            // 手绘虚线：避免平台 SDL_RenderDrawLine 的线型 API 差异。
            const double dx = bx - ax;
            const double dy = by - ay;
            const double length = std::hypot(dx, dy);
            const int dashes = std::max(1, static_cast<int>(length / 12.0));
            for (int d = 0; d < dashes; ++d) {
                if (d % 2 != 0) continue;
                const double t0 = static_cast<double>(d) / dashes;
                const double t1 = static_cast<double>(d + 1) / dashes;
                SDL_RenderDrawLine(renderer, static_cast<int>(ax + dx * t0),
                                   static_cast<int>(ay + dy * t0),
                                   static_cast<int>(ax + dx * t1),
                                   static_cast<int>(ay + dy * t1));
            }
        }
        for (const auto& point : path.waypoints) {
            const int px = static_cast<int>(camera.world_to_screen_x(point.first, width));
            const int py = static_cast<int>(camera.world_to_screen_y(point.second, height));
            if (px < -8 || py < -8 || px > width + 8 || py > height + 8) continue;
            circle_px_draw(px, py, 3, color(kColorText));
        }
    }

    void draw_local_player(const WorldState& world, const Camera& camera) {
        const EntityState* local = world.find_entity(world.local_player_id());
        if (local == nullptr) return;
        const int dw = kDefaultTilePixels * kLocalPlayerScale;
        const int dh = kCharacterPixels * kLocalPlayerScale;
        const double cx = camera.world_to_screen_x(local->render_x, width);
        const double foot_y = camera.world_to_screen_y(local->render_y, height);
        const int ix = static_cast<int>(cx);
        const int iy = static_cast<int>(foot_y);

        // 脚下光环：先填充半透明圆盘，再描外圈。
        fill_circle(ix, iy - 2, kLocalHaloRadius, color(kColorGlowLocal));
        circle_px_draw(ix, iy - 2, kLocalHaloRadius, color(kColorLocal));
        circle_px_draw(ix, iy - 2, kLocalHaloRadius - 3, color(kColorGlowLocal));

        SDL_Texture* texture = character_texture(local->class_id, true);
        if (texture != nullptr) {
            const SDL_Rect dst{ix - dw / 2, iy - dh + kLocalPlayerScale * 4, dw, dh};
            SDL_RenderCopy(renderer, texture, nullptr, &dst);
        }
        // 头顶标签：明确标识这是"你"。
        const int label_w = 44;
        const SDL_Rect label{ix - label_w / 2, iy - dh - 16, label_w, 15};
        round_panel(label, SDL_Color{10, 22, 34, 220}, color(kColorLocal));
        draw_text(label.x + 6, label.y + 1, "你 · Lv" +
                  std::to_string(world.ui().level), color(kColorGold),
                  kSmallFontPointSize, true);
        // 主角血条单独画，放大以匹配体型。
        const SDL_Rect bar{ix - 20, label.y + label.h + 1, 40, 5};
        fill_rect(bar, color(kColorHpBackground));
        fill_rect(SDL_Rect{bar.x, bar.y, static_cast<int>(bar.w * 0.85), bar.h},
                  color(kColorHpForeground));
        outline_rect(bar, color(kColorOutline));
    }

    void draw_sorted_items(std::vector<DrawItem>& items) {
        std::stable_sort(items.begin(), items.end(),
                         [](const DrawItem& left, const DrawItem& right) {
            return left.sort_y < right.sort_y;
        });
        for (const DrawItem& item : items) {
            const SDL_Rect dst{static_cast<int>(item.x), static_cast<int>(item.y),
                               item.width, item.height};
            SDL_RenderCopy(renderer, item.texture, nullptr, &dst);
        }
    }

    void draw_entity_labels(const WorldState& world, const Camera& camera) {
        // 只有服务端权威的远程实体显示血条与 ID；本地主角由 draw_local_player 单独绘制，
        // 装饰实体刻意不在此列。
        for (const EntityState& entity : world.entities()) {
            if (entity.local) continue;
            if (world.visible_ids().count(entity.id) == 0) continue;
            const double sx = camera.world_to_screen_x(entity.render_x, width);
            const double sy = camera.world_to_screen_y(entity.render_y, height);
            const SDL_Rect bar{static_cast<int>(sx) - 14,
                               static_cast<int>(sy) - kCharacterPixels, 28, 4};
            fill_rect(bar, color(kColorHpBackground));
            fill_rect(SDL_Rect{bar.x, bar.y, static_cast<int>(bar.w * 0.85), bar.h},
                      color(kColorHpForeground));
            outline_rect(bar, color(kColorOutline));
            draw_text(static_cast<int>(sx) - 12, bar.y - 14,
                      std::to_string(entity.id), color(kColorDim), kSmallFontPointSize);
        }
    }

    // 权威怪物血条：按 entity.snapshot 的 hp/max_hp 绘制，掉血即时可见。
    void draw_world_entity_labels(const WorldState& world, const Camera& camera) {
        for (const WorldEntity& entity : world.world_entities()) {
            if (entity.kind != 1 || entity.max_hp <= 0) continue;  // 只给怪物画血条。
            const double sx = camera.world_to_screen_x(entity.render_x, width);
            const double sy = camera.world_to_screen_y(entity.render_y, height);
            const SDL_Rect bar{static_cast<int>(sx) - 16,
                               static_cast<int>(sy) - kCharacterPixels - 2, 32, 5};
            fill_rect(bar, color(kColorHpBackground));
            const double ratio = std::max(0.0, std::min(1.0,
                static_cast<double>(entity.hp) / static_cast<double>(entity.max_hp)));
            fill_rect(SDL_Rect{bar.x, bar.y, static_cast<int>(bar.w * ratio), bar.h},
                      color(kColorHpForeground));
            outline_rect(bar, color(kColorOutline));
            draw_text(static_cast<int>(sx) - 14, bar.y - 14,
                      "怪物 #" + std::to_string(entity.id),
                      color(kColorHit), kSmallFontPointSize);
        }
    }

    void draw_fireflies(const Camera& camera, std::chrono::steady_clock::time_point now) {
        const double seconds = std::chrono::duration<double>(now.time_since_epoch()).count();
        const int tile = kDefaultTilePixels;
        const double origin_x = width / 2.0 - camera.x() * tile;
        const double origin_y = height / 2.0 - camera.y() * tile;
        for (int i = 0; i < kFireflyCount; ++i) {
            const double base_angle = i * kPi * 2.0 / static_cast<double>(kFireflyCount);
            const double radius = kFireflyRadius * (0.4 + (i % 5) * 0.14);
            const double angle = base_angle + seconds * kFireflyDriftSpeed * (i % 2 ? 1 : -1);
            const double wx = std::cos(angle) * radius;
            const double wy = std::sin(angle) * radius * 0.6;
            const double blink = 0.5 + 0.5 * std::sin(seconds * 2.0 + i);
            if (blink < 0.35) continue;
            const int px = static_cast<int>(origin_x + (wx + 3.0) * tile);
            const int py = static_cast<int>(origin_y + (wy - 1.0) * tile +
                                            std::sin(seconds + i) * 6.0);
            fill_circle(px, py, 2, color(kColorFirefly));
        }
    }

    void draw_effects(const WorldState& world, const Camera& camera,
                      std::chrono::steady_clock::time_point now) {
        const EntityState* local = world.find_entity(world.local_player_id());
        if (local != nullptr) {
            const double tx = camera.world_to_screen_x(local->target_x, width);
            const double ty = camera.world_to_screen_y(local->target_y, height);
            const double phase = std::fmod(
                static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                        now.time_since_epoch()).count()),
                800.0) / 800.0;
            const int radius = 6 + static_cast<int>(phase * 8.0);
            circle_px_draw(static_cast<int>(tx), static_cast<int>(ty), radius,
                           color(kColorTarget));
            circle_px_draw(static_cast<int>(tx), static_cast<int>(ty), 3,
                           color(kColorTarget));
            const double sx = camera.world_to_screen_x(local->render_x, width);
            const double sy = camera.world_to_screen_y(local->render_y, height);
            const double dx = tx - sx;
            const double dy = ty - sy;
            const double length = std::hypot(dx, dy);
            if (length > 12.0) {
                for (int step = 1; step <= 6; ++step) {
                    const double ratio = static_cast<double>(step) / 7.0;
                    fill_circle(static_cast<int>(sx + dx * ratio),
                                static_cast<int>(sy + dy * ratio), 2,
                                color(kColorGlowLocal));
                }
            }
        }
        const SDL_Color text_color = color(kColorText);
        for (const FloatingText& entry : world.floating_texts()) {
            const auto age = std::chrono::duration_cast<std::chrono::milliseconds>(
                now - entry.created_at).count();
            const double sx = camera.world_to_screen_x(entry.x, width);
            const double sy = camera.world_to_screen_y(entry.y, height) - kCharacterPixels;
            if (age >= 0 && age < 500) {
                const int radius = 4 + static_cast<int>(age / 40);
                circle_px_draw(static_cast<int>(sx), static_cast<int>(sy) + 10, radius,
                               color(kColorHit));
            }
            draw_text(static_cast<int>(sx) - 8, static_cast<int>(sy) - 6, entry.text,
                      text_color, kSmallFontPointSize, true);
        }
    }

    void circle_px_draw(int cx, int cy, int radius, SDL_Color fg) {
        SDL_SetRenderDrawColor(renderer, fg.r, fg.g, fg.b, fg.a);
        for (int y = -radius; y <= radius; ++y) {
            const int span = static_cast<int>(std::lround(
                std::sqrt(std::max(0, radius * radius - y * y))));
            SDL_RenderDrawPoint(renderer, cx - span, cy + y);
            SDL_RenderDrawPoint(renderer, cx + span, cy + y);
        }
    }

    void draw_minimap(const WorldState& world, const Camera& camera) {
        const SDL_Rect panel{width - kQuestPanelWidth - kHudPadding, kHudPadding + 160,
                             kQuestPanelWidth, kMinimapPanelHeight};
        round_panel(panel, color(kColorPanel), color(kColorPanelBorder));
        panel_title(panel, "小地图 / 曙光镇");
        const int size = kMinimapSize;
        const SDL_Rect map{panel.x + (panel.w - size) / 2, panel.y + kPanelTitleHeight + 8,
                           size, size};
        fill_rect(map, SDL_Color{10, 18, 24, 255});
        const int cells = kMinimapWorldRadius * 2 + 1;
        const int cell_size = size / cells;
        const int center_tile_x = static_cast<int>(std::floor(camera.x()));
        const int center_tile_y = static_cast<int>(std::floor(camera.y()));
        for (int row = 0; row < cells; ++row) {
            for (int col = 0; col < cells; ++col) {
                const int tx = center_tile_x + col - kMinimapWorldRadius;
                const int ty = center_tile_y + row - kMinimapWorldRadius;
                const Terrain kind = world.has_map()
                                         ? terrain_of(world.map().terrain_at(tx, ty))
                                         : terrain_at(tx, ty);
                SDL_Color tile = color(kColorGrass);
                if (kind == Terrain::Road || kind == Terrain::Plaza) tile = color(kColorStone);
                if (kind == Terrain::Water) tile = color(kColorWater);
                if (kind == Terrain::Bank) tile = color(kColorBank);
                if (kind == Terrain::GrassDeep) tile = color(kColorGrassDeep);
                if (kind == Terrain::Wall) tile = color(kColorWallBrick);
                fill_rect(SDL_Rect{map.x + col * cell_size, map.y + row * cell_size,
                                   cell_size, cell_size}, tile);
            }
        }
        // 小地图上的建筑用暖色方块标出。
        for (const BuildingAnchor& anchor : building_layout()) {
            const int dx = anchor.tx - center_tile_x + kMinimapWorldRadius;
            const int dy = anchor.ty - center_tile_y + kMinimapWorldRadius;
            if (dx < 0 || dy < 0 || dx >= cells || dy >= cells) continue;
            fill_rect(SDL_Rect{map.x + dx * cell_size, map.y + dy * cell_size,
                               cell_size, cell_size}, color(kColorWall));
        }
        for (const EntityState& entity : world.entities()) {
            if (!entity.local && world.visible_ids().count(entity.id) == 0) continue;
            const double dx = (entity.render_x - camera.x()) / kMinimapWorldRadius;
            const double dy = (entity.render_y - camera.y()) / kMinimapWorldRadius;
            if (std::abs(dx) > 1.0 || std::abs(dy) > 1.0) continue;
            const int px = map.x + map.w / 2 + static_cast<int>(dx * map.w / 2.0);
            const int py = map.y + map.h / 2 + static_cast<int>(dy * map.h / 2.0);
            fill_circle(px, py, entity.local ? 4 : 3,
                        entity.local ? color(kColorGold) : class_color(entity.class_id, false));
        }
        outline_rect(map, color(kColorPanelBorder));
        draw_text(map.x + map.w / 2 - 4, map.y - 13, "N", color(kColorGold),
                  kSmallFontPointSize, true);
        draw_text(panel.x + 9, panel.y + panel.h - 18,
                  "坐标 " + std::to_string(static_cast<std::int64_t>(camera.x())) + "," +
                      std::to_string(static_cast<std::int64_t>(camera.y())),
                  color(kColorDim), kSmallFontPointSize);
    }

    void draw_hud(const WorldState& world, const Camera& camera, const UiState& ui) {
        const SDL_Color panel = color(kColorPanel);
        const SDL_Color border = color(kColorPanelBorder);
        const SDL_Color text_color = color(kColorText);

        // 角色面板：头像 + 名字 + 等级/职业 + 双条。
        const SDL_Rect player{kHudPadding, kHudPadding, 320, kPlayerPanelHeight};
        round_panel(player, panel, border);
        panel_title(player, "角色状态");
        const SDL_Rect portrait{kHudPadding + 10, kHudPadding + kPanelTitleHeight + 8,
                                kPortraitSize, kPortraitSize};
        fill_rect(portrait, SDL_Color{24, 40, 56, 255});
        outline_rect(portrait, border);
        SDL_Texture* avatar = character_texture(ui.class_id, true);
        if (avatar != nullptr) {
            const SDL_Rect dst{portrait.x + 8, portrait.y + 6, portrait.w - 16, portrait.h - 6};
            SDL_RenderCopy(renderer, avatar, nullptr, &dst);
        }
        const int info_x = portrait.x + portrait.w + 12;
        draw_text(info_x, player.y + kPanelTitleHeight + 8,
                  "玩家 " + std::to_string(ui.player_id) + "  Lv." +
                      std::to_string(ui.level),
                  text_color, kDefaultFontPointSize, true);
        draw_text(info_x, player.y + kPanelTitleHeight + 32,
                  class_name(ui.class_id), color(kColorGold), kSmallFontPointSize);
        bar(SDL_Rect{info_x, player.y + kPanelTitleHeight + 52, 210, kBarHeight},
            0.85, color(kColorHpBackground), color(kColorHpForeground), "生命");
        bar(SDL_Rect{info_x, player.y + kPanelTitleHeight + 74, 210, kBarHeight},
            ui.level > 0 ? 0.4 : 0.0, SDL_Color{30, 40, 70, 255}, color(kColorExp), "经验");
        draw_text(kHudPadding + 10, player.y + player.h - 16,
                  "银两 " + std::to_string(ui.silver) + "   EXP " +
                      std::to_string(ui.experience),
                  color(kColorDim), kSmallFontPointSize);
        const bool online = ui.connection_text.find("ONLINE") != std::string::npos;
        fill_circle(player.x + player.w - 16, player.y + player.h - 14, 5,
                    online ? color(kColorHpForeground) : color(kColorHit));

        // 顶部地区横幅：给画面一个明确的"地点"与氛围。
        // 位置放在任务面板右侧，避免与任务/角色面板重叠。
        const SDL_Rect banner{kHudPadding + 320 + 12 + kQuestPanelWidth + 12,
                              kHudPadding, 300, 34};
        round_panel(banner, SDL_Color{10, 22, 34, 205}, border);
        draw_text(banner.x + banner.w / 2 - 42, banner.y + 8,
                  "曙 光 镇 · 安 全区", color(kColorGold), kDefaultFontPointSize, true);
        draw_text(banner.x + banner.w / 2 - 26, banner.y + 8 + 18,
                  "晴  白昼", color(kColorDim), kSmallFontPointSize);

        // 任务追踪：没有服务端任务时显示引导提示，避免空白面板。
        if (ui.quest_tracker_open) {
            const SDL_Rect quest{kHudPadding + 320 + 12, kHudPadding,
                                 kQuestPanelWidth, 148};
            round_panel(quest, panel, border);
            panel_title(quest, "任务追踪");
            int y = quest.y + kPanelTitleHeight + 10;
            if (ui.quests.empty()) {
                draw_text(quest.x + 10, y, "新手引导", color(kColorGold),
                          kDefaultFontPointSize, true);
                y += 22;
                draw_text(quest.x + 10, y, "· WASD 或点击地面移动", text_color,
                          kSmallFontPointSize);
                y += 18;
                draw_text(quest.x + 10, y, "· 数字键 1-8 释放技能", text_color,
                          kSmallFontPointSize);
                y += 18;
                draw_text(quest.x + 10, y, "· 探索城镇与周边森林", text_color,
                          kSmallFontPointSize);
            } else {
                for (const QuestTrackerEntry& entry : ui.quests) {
                    if (y + 34 > quest.y + quest.h - 8) break;
                    const double ratio = entry.required > 0
                                             ? static_cast<double>(entry.current) /
                                                   static_cast<double>(entry.required)
                                             : 0.0;
                    draw_text(quest.x + 10, y,
                              "任务 " + std::to_string(entry.quest_id) + "  " +
                                  std::to_string(entry.current) + "/" +
                                  std::to_string(entry.required),
                              text_color, kSmallFontPointSize);
                    bar(SDL_Rect{quest.x + 10, y + 17, quest.w - 20, 6}, ratio,
                        SDL_Color{30, 40, 52, 255}, color(kColorAccent), "");
                    y += 38;
                }
            }
        }

        draw_minimap(world, camera);

        // 技能栏：带图标与快捷键。
        const int slot_total = kSkillSlotCount * kSkillSlotSize +
                               (kSkillSlotCount + 1) * kSkillSlotGap;
        const int bar_x = width / 2 - slot_total / 2;
        const int bar_y = height - kSkillSlotSize - kHudPadding - 30;
        const SDL_Rect skill_bg{bar_x - 10, bar_y - 24, slot_total + 20,
                                kSkillSlotSize + 34};
        round_panel(skill_bg, SDL_Color{10, 16, 24, 190}, border);
        draw_text(bar_x, bar_y - 18, "技能栏 [1-8]", color(kColorGold),
                  kSmallFontPointSize, true);
        for (int slot = 0; slot < kSkillSlotCount; ++slot) {
            const SDL_Rect cell{bar_x + kSkillSlotGap +
                                    slot * (kSkillSlotSize + kSkillSlotGap),
                                bar_y, kSkillSlotSize, kSkillSlotSize};
            fill_rect(cell, SDL_Color{22, 32, 44, 240});
            outline_rect(cell, slot == 0 ? color(kColorGold) : border);
            const int cx = cell.x + cell.w / 2;
            const int cy = cell.y + cell.h / 2;
            switch (slot % 4) {
            case 0:
                rect_px_draw(cx - 1, cy - 10, 3, 13, color(kColorWeapon));
                rect_px_draw(cx - 5, cy - 10, 11, 2, color(kColorGold));
                break;
            case 1:
                fill_circle(cx, cy, 8, color(kColorAccent));
                fill_circle(cx, cy, 3, color(kColorCast));
                break;
            case 2:
                outline_rect(SDL_Rect{cx - 7, cy - 8, 14, 16}, color(kColorHpForeground));
                rect_px_draw(cx - 5, cy - 2, 10, 3, color(kColorHpForeground));
                break;
            default:
                fill_circle(cx, cy, 7, color(kColorLeaves));
                rect_px_draw(cx - 1, cy - 10, 2, 6, color(kColorGrassBlade));
                break;
            }
            draw_text(cell.x + 3, cell.y + cell.h - 14, std::to_string(slot + 1),
                      color(kColorDim), kSmallFontPointSize, true);
        }

        // 聊天面板：无服务端消息时显示引导，避免空白。
        const SDL_Rect chat{kHudPadding,
                            height - kChatPanelHeight - kSkillSlotSize - kHudPadding * 3,
                            kChatPanelWidth, kChatPanelHeight};
        round_panel(chat, panel, border);
        panel_title(chat, "世界频道 [Y 输入]");
        int y = chat.y + kPanelTitleHeight + 8;
        if (ui.chat.empty()) {
            draw_text(chat.x + 9, y, "[系统] 欢迎来到曙光镇，这里是你的起点。",
                      color(kColorAccent), kSmallFontPointSize);
            y += 17;
            draw_text(chat.x + 9, y, "[提示] 与其他玩家同屏时可看到他们的走动。",
                      color(kColorDim), kSmallFontPointSize);
        } else {
            for (const ChatLine& line : ui.chat) {
                if (y + 16 > chat.y + chat.h - 6) break;
                draw_text(chat.x + 9, y, "[" + line.channel + "] ", color(kColorAccent),
                          kSmallFontPointSize);
                draw_text(chat.x + 62, y, line.sender + ": " + line.text, text_color,
                          kSmallFontPointSize);
                y += 17;
            }
        }

        // 事件日志。
        int log_y = kHudPadding + kPlayerPanelHeight + 18;
        for (std::size_t i = 0; i < ui.event_log.size(); ++i) {
            if (log_y > height / 2) break;
            const SDL_Color tone = i == 0 ? color(kColorText) : color(kColorDim);
            fill_circle(kHudPadding + 4, log_y + 6, 2, color(kColorAccent));
            draw_text(kHudPadding + 12, log_y, ui.event_log[i], tone, kSmallFontPointSize);
            log_y += 17;
        }

        if (!ui.error_text.empty()) {
            const int text_w = static_cast<int>(ui.error_text.size()) * 14 + 24;
            const SDL_Rect box{width / 2 - text_w / 2, kHudPadding + 44, text_w, 28};
            round_panel(box, SDL_Color{70, 20, 24, 230}, color(kColorHit));
            draw_text(box.x + 12, box.y + 6, ui.error_text,
                      SDL_Color{255, 190, 190, 255}, kSmallFontPointSize, true);
        }

        if (ui.inventory_open) {
            const int cell = kInventoryCellSize;
            const SDL_Rect inventory{width / 2 - (kInventoryColumns * cell) / 2 - 18,
                                     height / 2 - (kInventoryRows * cell) / 2 - 34,
                                     kInventoryColumns * cell + 36,
                                     kInventoryRows * cell + 62};
            round_panel(inventory, panel, border);
            panel_title(inventory, "背包  " + std::to_string(ui.inventory_count) + "/" +
                                       std::to_string(ui.inventory_capacity));
            for (std::size_t i = 0; i < ui.inventory_items.size(); ++i) {
                const int col = static_cast<int>(i % kInventoryColumns);
                const int row = static_cast<int>(i / kInventoryColumns);
                if (row >= kInventoryRows) break;
                const SDL_Rect slot{inventory.x + 18 + col * cell,
                                    inventory.y + kPanelTitleHeight + 12 + row * cell,
                                    cell - 4, cell - 4};
                fill_rect(slot, SDL_Color{20, 30, 42, 240});
                outline_rect(slot, border);
                fill_circle(slot.x + slot.w / 2, slot.y + slot.h / 2, 9,
                            class_color(static_cast<std::uint32_t>(ui.inventory_items[i]), false));
                draw_text(slot.x + 4, slot.y + slot.h - 13,
                          "#" + std::to_string(ui.inventory_items[i]), text_color,
                          kSmallFontPointSize, true);
            }
        }
    }

    // 缓动函数：区间 [0,1] -> 缓动系数，全部钳制在 [0,1]。
    static double ease_out_cubic(double t) {
        const double x = std::clamp(t, 0.0, 1.0);
        return 1.0 - std::pow(1.0 - x, 3.0);
    }
    // easeOutBack：先冲过 1 再回落，产生「弹出」的回弹手感；返回值可能 >1。
    static double ease_out_back(double t) {
        constexpr double c1 = 1.70158;
        constexpr double c3 = c1 + 1.0;
        const double x = std::clamp(t, 0.0, 1.0);
        return 1.0 + c3 * std::pow(x - 1.0, 3.0) + c1 * std::pow(x - 1.0, 2.0);
    }
    static Uint8 alpha_u8(double a) {
        return static_cast<Uint8>(std::clamp(a, 0.0, 1.0) * 255.0);
    }

    // 国战结算面板：由服务端 war.result 驱动，自动播放动画。
    // 时间轴：0..popIn 弹出回弹+内容错峰淡入；随后 hold 停留+描边呼吸；
    //         最后 fadeOut 淡出上移，动画结束后不再绘制（面板自动消失）。
    void draw_war_result(const UiState& ui,
                         std::chrono::steady_clock::time_point now) {
        if (!ui.war_result.received) return;
        const auto& result = ui.war_result;

        const double elapsed_ms = std::chrono::duration<double, std::milli>(
            now - result.received_at).count();
        if (elapsed_ms < 0.0) return;  // 覆盖时钟早于收到时刻：尚未开始。

        const double pop_ms = kWarResultPopInMs;
        const double hold_end = pop_ms + kWarResultHoldMs;
        const double total = hold_end + kWarResultFadeOutMs;
        if (elapsed_ms >= total) return;  // 动画播完，面板自动消失。

        // ---- 分阶段求整体缩放与透明度 ----
        double scale = 1.0;
        double overall_alpha = 1.0;
        int shift_y = 0;  // 淡出时上移的像素。
        if (elapsed_ms < pop_ms) {
            scale = ease_out_back(elapsed_ms / pop_ms);      // 0 -> 1 且回弹。
            overall_alpha = ease_out_cubic(elapsed_ms / (pop_ms * 0.55));
        } else if (elapsed_ms < hold_end) {
            scale = 1.0;
            overall_alpha = 1.0;
        } else {
            const double t = (elapsed_ms - hold_end) / kWarResultFadeOutMs;
            overall_alpha = 1.0 - ease_out_cubic(t);
            shift_y = -static_cast<int>(std::lround(t * 26.0));
        }

        // 半透明遮罩：跟随整体透明度。
        fill_rect(SDL_Rect{0, 0, width, height},
                  SDL_Color{6, 10, 18, alpha_u8(0.70 * overall_alpha)});

        // 面板按 scale 缩放，中心保持在视口中央；淡出时整体上移。
        const int base_w = 560;
        const int base_h = 300;
        const int panel_w = std::max(1, static_cast<int>(std::lround(base_w * scale)));
        const int panel_h = std::max(1, static_cast<int>(std::lround(base_h * scale)));
        const SDL_Rect box{width / 2 - panel_w / 2,
                           height / 2 - panel_h / 2 + shift_y, panel_w, panel_h};

        // 描边呼吸：hold 阶段金色亮度在 0.75~1.0 间缓慢起伏。
        double breathe = 1.0;
        if (elapsed_ms >= pop_ms && elapsed_ms < hold_end) {
            const double phase = (elapsed_ms - pop_ms) / 420.0;
            breathe = 0.78 + 0.22 * (0.5 + 0.5 * std::sin(phase));
        }
        const SDL_Color gold = color(kColorGold);

        // 外发光边框 + 主体（透明度叠加整体 alpha）。
        round_panel(SDL_Rect{box.x - 4, box.y - 4, box.w + 8, box.h + 8},
                    SDL_Color{90, 62, 16, alpha_u8(0.85 * overall_alpha)},
                    SDL_Color{gold.r, gold.g, gold.b,
                              alpha_u8(breathe * 0.9 * overall_alpha)});
        round_panel(box,
                    SDL_Color{16, 22, 34, alpha_u8(0.97 * overall_alpha)},
                    SDL_Color{gold.r, gold.g, gold.b,
                              alpha_u8(breathe * overall_alpha)});

        // 标题条用普通 panel_title（全不透明），弹出早期用局部纹理 alpha 代替：
        // 这里在缩放后的框上直接画一条标题带，避免整块标题突兀出现。
        {
            const SDL_Rect header{box.x, box.y, box.w, kPanelTitleHeight};
            fill_rect(header, SDL_Color{color(kColorPanelHeader).r,
                                        color(kColorPanelHeader).g,
                                        color(kColorPanelHeader).b,
                                        alpha_u8(overall_alpha)});
            fill_rect(SDL_Rect{box.x, box.y + kPanelTitleHeight, box.w, 2},
                      SDL_Color{gold.r, gold.g, gold.b, alpha_u8(overall_alpha)});
        }

        const int cx = width / 2;
        // 内容从面板顶部往下排，随缩放同比例收缩行距。
        const double content_scale = std::clamp(scale, 0.35, 1.0);
        int y = box.y + static_cast<int>(std::lround(
                            (kPanelTitleHeight + 20) * content_scale));

        // 各行错峰淡入：越靠下的内容出现越晚。
        const auto line_alpha = [&](int index) {
            const double start = pop_ms * 0.20 + index * kWarResultEntryStaggerMs;
            return ease_out_cubic((elapsed_ms - start) / (pop_ms * 0.45)) *
                   overall_alpha;
        };
        const auto scaled_font = [&](int base) {
            return std::max(kSmallFontPointSize,
                            static_cast<int>(std::lround(base * content_scale)));
        };
        const auto tinted = [&](SDL_Color c, double a) {
            return SDL_Color{c.r, c.g, c.b, alpha_u8(a)};
        };

        // 胜方文案：魏/蜀/吴/平局。
        std::string winner_cn;
        if (result.winner == "wei") winner_cn = "魏 国 胜 利";
        else if (result.winner == "shu") winner_cn = "蜀 国 胜 利";
        else if (result.winner == "wu") winner_cn = "吴 国 胜 利";
        else winner_cn = "平 局";
        const SDL_Color winner_base = result.winner == "draw"
                                          ? color(kColorDim) : gold;
        draw_text_centered(cx, y, winner_cn,
                           tinted(winner_base, line_alpha(0)),
                           scaled_font(kHugeFontPointSize), true);
        y += static_cast<int>(std::lround(48 * content_scale));

        // 分隔线。
        const int divider_w = static_cast<int>(std::lround((box.w - 80) * 1.0));
        fill_rect(SDL_Rect{box.x + 40, y, std::max(1, divider_w), 2},
                  tinted(color(kColorPanelBorder), line_alpha(1)));
        y += static_cast<int>(std::lround(18 * content_scale));

        draw_text_centered(
            cx, y, "个人贡献  " + std::to_string(result.personal_contribution),
            tinted(color(kColorText), line_alpha(2)),
            scaled_font(kTitleFontPointSize), true);
        y += static_cast<int>(std::lround(36 * content_scale));

        const double seconds = static_cast<double>(result.duration_ms) / 1000.0;
        char sec_buf[32] = {0};
        std::snprintf(sec_buf, sizeof(sec_buf), "战斗时长  %.2f 秒", seconds);
        draw_text_centered(cx, y, std::string(sec_buf),
                           tinted(color(kColorText), line_alpha(3)),
                           scaled_font(kDefaultFontPointSize), true);
        y += static_cast<int>(std::lround(30 * content_scale));

        draw_text_centered(cx, y, "奖励已发放 · 结果已同步存档",
                           tinted(color(kColorHpForeground), line_alpha(4)),
                           scaled_font(kSmallFontPointSize), true);
    }

    void rect_px_draw(int x, int y, int w, int h, SDL_Color fg) {
        fill_rect(SDL_Rect{x, y, w, h}, fg);
    }
};

SdlRenderer::SdlRenderer() : impl_(std::make_unique<Impl>()) {}

SdlRenderer::~SdlRenderer() = default;

fw::Result<void> SdlRenderer::init(const RendererConfig& config) {
    impl_->shutdown();
    if (config.width <= 0 || config.height <= 0) {
        return fw::make_error(fw::ErrorCode::InvalidArgument, "渲染窗口尺寸无效");
    }
    if (config.font_path.empty() || !std::filesystem::exists(config.font_path)) {
        return fw::make_error(fw::ErrorCode::NotFound,
                              "字体文件不存在: " + config.font_path +
                                  "（SDL_ttf 是必需依赖，缺失即启动失败）");
    }
    if (SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) != 0) {
        return fw::make_error(fw::ErrorCode::Internal,
                              std::string("SDL 视频初始化失败: ") + SDL_GetError());
    }
    if (TTF_Init() != 0) {
        return fw::make_error(fw::ErrorCode::Internal,
                              std::string("SDL_ttf 初始化失败: ") + TTF_GetError());
    }

    const Uint32 window_flags = config.offscreen ? SDL_WINDOW_HIDDEN : SDL_WINDOW_SHOWN;
    impl_->window = SDL_CreateWindow("War Realm Client", SDL_WINDOWPOS_CENTERED,
                                     SDL_WINDOWPOS_CENTERED, config.width, config.height,
                                     window_flags);
    if (impl_->window == nullptr) {
        return fw::make_error(fw::ErrorCode::Internal,
                              std::string("SDL 窗口创建失败: ") + SDL_GetError());
    }
    // 离屏模式强制软件渲染，保证 RenderReadPixels 在任何环境都能拿到像素。
    Uint32 renderer_flags = config.offscreen ? SDL_RENDERER_SOFTWARE
                                             : SDL_RENDERER_ACCELERATED;
    if (config.vsync && !config.offscreen) renderer_flags |= SDL_RENDERER_PRESENTVSYNC;
    impl_->renderer = SDL_CreateRenderer(impl_->window, -1, renderer_flags);
    if (impl_->renderer == nullptr && !config.offscreen) {
        impl_->renderer = SDL_CreateRenderer(impl_->window, -1, SDL_RENDERER_SOFTWARE);
    }
    if (impl_->renderer == nullptr) {
        return fw::make_error(fw::ErrorCode::Internal,
                              std::string("SDL 渲染器创建失败: ") + SDL_GetError());
    }
    (void)SDL_SetRenderDrawBlendMode(impl_->renderer, SDL_BLENDMODE_BLEND);
    (void)SDL_RenderSetLogicalSize(impl_->renderer, config.width, config.height);

    impl_->font = TTF_OpenFont(config.font_path.c_str(), kDefaultFontPointSize);
    impl_->small_font = TTF_OpenFont(config.font_path.c_str(), kSmallFontPointSize);
    impl_->title_font = TTF_OpenFont(config.font_path.c_str(), kTitleFontPointSize);
    impl_->huge_font = TTF_OpenFont(config.font_path.c_str(), kHugeFontPointSize);
    if (impl_->font == nullptr || impl_->small_font == nullptr || impl_->title_font == nullptr ||
        impl_->huge_font == nullptr) {
        return fw::make_error(fw::ErrorCode::Internal,
                              std::string("字体加载失败: ") + TTF_GetError());
    }
    impl_->width = config.width;
    impl_->height = config.height;
    impl_->ready = true;
    return {};
}

void SdlRenderer::shutdown() { impl_->shutdown(); }

bool SdlRenderer::ready() const { return impl_->ready; }

fw::Result<void> SdlRenderer::render(const WorldState& world, const Camera& camera,
                                     const UiState& ui) {
    if (!impl_->ready) return fw::make_error(fw::ErrorCode::Internal, "SDL 渲染器未初始化");
    const SDL_Color background = color(kColorBackground);
    SDL_SetRenderDrawColor(impl_->renderer, background.r, background.g, background.b,
                           background.a);
    SDL_RenderClear(impl_->renderer);
    impl_->draw_terrain(world, camera);

    const auto now = impl_->has_animation_override ? impl_->animation_override
                                                   : std::chrono::steady_clock::now();
    std::vector<DrawItem> items;
    impl_->collect_buildings(camera, items);
    impl_->collect_decorations(camera, items);
    impl_->collect_ambient(camera, now, items);
    impl_->collect_entities(world, camera, items);
    impl_->collect_world_entities(world, camera, items);
    impl_->draw_sorted_items(items);
    impl_->draw_path(world, camera);
    impl_->draw_entity_labels(world, camera);
    impl_->draw_world_entity_labels(world, camera);
    impl_->draw_local_player(world, camera);
    impl_->draw_fireflies(camera, now);
    impl_->draw_effects(world, camera, now);
    impl_->draw_hud(world, camera, ui);
    impl_->draw_war_result(ui, now);
    SDL_RenderPresent(impl_->renderer);
    return {};
}

void SdlRenderer::override_animation_now(std::chrono::steady_clock::time_point now) {
    impl_->has_animation_override = true;
    impl_->animation_override = now;
}

void SdlRenderer::clear_animation_override() {
    impl_->has_animation_override = false;
}

fw::Result<void> SdlRenderer::save_ppm(const std::string& path) const {
    if (!impl_->ready) return fw::make_error(fw::ErrorCode::Internal, "SDL 渲染器未初始化");
    const int w = impl_->width;
    const int h = impl_->height;
    // SDL_RenderReadPixels 读取渲染目标为 RGB24（3 字节/像素，行紧密排列）。
    std::vector<unsigned char> pixels(
        static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 3u);
    if (SDL_RenderReadPixels(impl_->renderer, nullptr, SDL_PIXELFORMAT_RGB24,
                             pixels.data(), w * 3) != 0) {
        return fw::make_error(fw::ErrorCode::Internal,
                              std::string("读取像素失败: ") + SDL_GetError());
    }
    std::FILE* fp = std::fopen(path.c_str(), "wb");
    if (fp == nullptr) {
        return fw::make_error(fw::ErrorCode::Internal, "无法写入截图文件: " + path);
    }
    // PPM P6：头部 + 自下而上的 RGB 像素（SDL 原点在左上，PPM 亦左上，直接写）。
    std::fprintf(fp, "P6\n%d %d\n255\n", w, h);
    std::fwrite(pixels.data(), 1, pixels.size(), fp);
    std::fclose(fp);
    return {};
}

int SdlRenderer::width() const { return impl_->width; }

int SdlRenderer::height() const { return impl_->height; }

} // namespace game::client
