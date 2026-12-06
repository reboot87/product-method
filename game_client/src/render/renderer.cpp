#include "game_client/render/renderer.hpp"

#include <SDL.h>
#include <SDL_ttf.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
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

enum class Terrain { Grass, Road, Water };

Terrain terrain_at(int tx, int ty) {
    const int river_offset = static_cast<int>(tile_hash(tx, 0, 0x51u) % 3u);
    if ((ty + river_offset) % kWaterPatchPeriod == 0) return Terrain::Water;
    if (tx % kRoadStripePeriod == 0) return Terrain::Road;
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
    std::map<std::string, SDL_Texture*> textures;
    int width{0};
    int height{0};
    bool ready{false};

    ~Impl() { shutdown(); }

    void shutdown() {
        for (auto& entry : textures) {
            if (entry.second != nullptr) SDL_DestroyTexture(entry.second);
        }
        textures.clear();
        if (font != nullptr) TTF_CloseFont(font);
        if (small_font != nullptr) TTF_CloseFont(small_font);
        if (title_font != nullptr) TTF_CloseFont(title_font);
        font = nullptr;
        small_font = nullptr;
        title_font = nullptr;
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
            if (kind == Terrain::Road) {
                rect_px(px, w, h, 0, 0, w, h, alternate ? color(kColorRoadAlt)
                                                        : color(kColorRoad), fmt);
                for (int y = 0; y < h; y += 8) {
                    for (int x = 0; x < w; ++x) {
                        if (y == 0 || x % 8 == 0) {
                            put_pixel(px, w, h, x, y, shade(color(kColorRoad), 0.78), fmt);
                        }
                    }
                }
                return;
            }
            rect_px(px, w, h, 0, 0, w, h, alternate ? color(kColorGrassAlt)
                                                    : color(kColorGrass), fmt);
            std::uint32_t seed = 0x1234u + static_cast<std::uint32_t>(variant) * 7919u;
            for (int i = 0; i < 22; ++i) {
                seed = seed * 1664525u + 1013904223u;
                const int x = static_cast<int>(seed >> 16) % w;
                seed = seed * 1664525u + 1013904223u;
                const int y = static_cast<int>(seed >> 16) % h;
                put_pixel(px, w, h, x, y, color(kColorGrassBlade), fmt);
                put_pixel(px, w, h, x, y - 1, color(kColorGrassBlade), fmt);
            }
        });
    }

    SDL_Texture* decoration_texture(const std::string& kind) {
        const std::string key = "decor_" + kind;
        if (kind == "tree") {
            return build_texture(key, kTreePixels, kTreePixels,
                                 [](Uint32* px, int w, int h, const SDL_PixelFormat* fmt) {
                circle_px(px, w, h, w / 2, h - 11, 10, color(kColorShadow), fmt, true);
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

    SDL_Texture* text_texture(const std::string& value, SDL_Color fg, int size,
                              bool outline = false) {
        const std::string key = "text_" + std::to_string(size) + "_" +
                                (outline ? "o_" : "") + color_key(fg) + "_" + value;
        const auto found = textures.find(key);
        if (found != textures.end()) return found->second;
        TTF_Font* selected = size <= kSmallFontPointSize
                                 ? small_font
                                 : (size >= kTitleFontPointSize ? title_font : font);
        if (selected == nullptr) return nullptr;
        SDL_Surface* surface = nullptr;
        if (outline) {
            SDL_Surface* base = TTF_RenderUTF8_Blended(selected, value.c_str(), fg);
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
            surface = TTF_RenderUTF8_Blended(selected, value.c_str(), fg);
        }
        if (surface == nullptr) return nullptr;
        SDL_Texture* texture = SDL_CreateTextureFromSurface(renderer, surface);
        SDL_FreeSurface(surface);
        textures[key] = texture;
        return texture;
    }

    void draw_text(int x, int y, const std::string& value,
                   SDL_Color fg = color(kColorText), int size = kDefaultFontPointSize,
                   bool outline = false) {
        SDL_Texture* texture = text_texture(value, fg, size, outline);
        if (texture == nullptr) return;
        int w = 0;
        int h = 0;
        if (SDL_QueryTexture(texture, nullptr, nullptr, &w, &h) != 0) return;
        const SDL_Rect target{static_cast<int>(x), static_cast<int>(y), w, h};
        SDL_RenderCopy(renderer, texture, nullptr, &target);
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

    void round_panel(SDL_Rect rect, SDL_Color fill, SDL_Color border) {
        const int r = std::min(kPanelCornerRadius, std::min(rect.w, rect.h) / 2);
        fill_circle(rect.x + r, rect.y + r, r, fill);
        fill_circle(rect.x + rect.w - r - 1, rect.y + r, r, fill);
        fill_circle(rect.x + r, rect.y + rect.h - r - 1, r, fill);
        fill_circle(rect.x + rect.w - r - 1, rect.y + rect.h - r - 1, r, fill);
        fill_rect(SDL_Rect{rect.x + r, rect.y, rect.w - r * 2, rect.h}, fill);
        fill_rect(SDL_Rect{rect.x, rect.y + r, rect.w, rect.h - r * 2}, fill);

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
            const int text_w = static_cast<int>(label.size()) * 6;
            draw_text(rect.x + (rect.w - text_w) / 2, rect.y - 1, label,
                      color(kColorText), kSmallFontPointSize, true);
        }
    }

    void draw_terrain(const Camera& camera) {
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
                if (terrain_at(tx, ty) != Terrain::Grass) continue;
                const std::uint32_t roll = tile_hash(tx, ty, 0x9e3779b9u);
                const char* kind = nullptr;
                if (roll % kTreeDensityDivisor == 0) kind = "tree";
                else if (roll % kRockDensityDivisor == 0) kind = "rock";
                else if (roll % kFlowerDensityDivisor == 0) kind = "flower";
                if (kind == nullptr) continue;
                SDL_Texture* texture = decoration_texture(kind);
                if (texture == nullptr) continue;
                const int size = std::string(kind) == "tree"
                                     ? kTreePixels
                                     : (std::string(kind) == "rock" ? kRockPixels : 14);
                const double sx = origin_x + (static_cast<double>(tx) + 0.5) * tile;
                const double sy = origin_y + (static_cast<double>(ty) + 0.9) * tile;
                items.push_back(DrawItem{texture, sx - size / 2.0, sy - size, size, size,
                                         static_cast<double>(ty) + 0.9});
            }
        }
    }

    void collect_entities(const WorldState& world, const Camera& camera,
                          std::vector<DrawItem>& items) {
        for (const EntityState& entity : world.entities()) {
            if (!entity.local && world.visible_ids().count(entity.id) == 0) continue;
            SDL_Texture* texture = character_texture(entity.class_id, entity.local);
            if (texture == nullptr) continue;
            const double sx = camera.world_to_screen_x(entity.render_x, width);
            const double sy = camera.world_to_screen_y(entity.render_y, height);
            items.push_back(DrawItem{texture, sx - kDefaultTilePixels / 2.0,
                                     sy - kCharacterPixels + 4, kDefaultTilePixels,
                                     kCharacterPixels, entity.render_y});
        }
    }

    void draw_entities(const WorldState& world, const Camera& camera,
                       const std::vector<DrawItem>& items) {
        std::vector<const DrawItem*> ordered;
        ordered.reserve(items.size());
        for (const DrawItem& item : items) ordered.push_back(&item);
        std::stable_sort(ordered.begin(), ordered.end(),
                         [](const DrawItem* left, const DrawItem* right) {
            return left->sort_y < right->sort_y;
        });
        for (const DrawItem* item : ordered) {
            const SDL_Rect dst{static_cast<int>(item->x), static_cast<int>(item->y),
                               item->width, item->height};
            SDL_RenderCopy(renderer, item->texture, nullptr, &dst);
        }
        for (const EntityState& entity : world.entities()) {
            if (!entity.local && world.visible_ids().count(entity.id) == 0) continue;
            const double sx = camera.world_to_screen_x(entity.render_x, width);
            const double sy = camera.world_to_screen_y(entity.render_y, height);
            const SDL_Rect bar{static_cast<int>(sx) - 14, static_cast<int>(sy) - kCharacterPixels,
                               28, 4};
            fill_rect(bar, color(kColorHpBackground));
            fill_rect(SDL_Rect{bar.x, bar.y, static_cast<int>(bar.w * 0.85), bar.h},
                      color(kColorHpForeground));
            outline_rect(bar, color(kColorOutline));
            if (!entity.local) {
                draw_text(static_cast<int>(sx) - 12, bar.y - 14,
                          std::to_string(entity.id), color(kColorDim), kSmallFontPointSize);
            }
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

    void draw_minimap(const WorldState& world, const Camera& camera,
                      const UiState& ui, int top) {
        const SDL_Rect panel{width - kQuestPanelWidth - kHudPadding, top,
                             kQuestPanelWidth, kMinimapPanelHeight};
        round_panel(panel, color(kColorPanel), color(kColorPanelBorder));
        panel_title(panel, "小地图 / 世界");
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
                const Terrain kind = terrain_at(tx, ty);
                SDL_Color tile = color(kColorGrass);
                if (kind == Terrain::Road) tile = color(kColorRoad);
                if (kind == Terrain::Water) tile = color(kColorWater);
                fill_rect(SDL_Rect{map.x + col * cell_size, map.y + row * cell_size,
                                   cell_size, cell_size}, tile);
            }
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
        (void)ui;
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

        // 任务追踪。
        if (ui.quest_tracker_open) {
            const SDL_Rect quest{kHudPadding + 320 + 12, kHudPadding,
                                 kQuestPanelWidth, 148};
            round_panel(quest, panel, border);
            panel_title(quest, "任务追踪");
            int y = quest.y + kPanelTitleHeight + 10;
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
            if (ui.quests.empty()) {
                draw_text(quest.x + 10, y, "暂无进行中的任务", color(kColorDim),
                          kSmallFontPointSize);
            }
        }

        draw_minimap(world, camera, ui, kHudPadding + 160);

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

        // 聊天面板。
        const SDL_Rect chat{kHudPadding,
                            height - kChatPanelHeight - kSkillSlotSize - kHudPadding * 3,
                            kChatPanelWidth, kChatPanelHeight};
        round_panel(chat, panel, border);
        panel_title(chat, "世界频道 [Y 输入]");
        int y = chat.y + kPanelTitleHeight + 8;
        for (const ChatLine& line : ui.chat) {
            if (y + 16 > chat.y + chat.h - 6) break;
            draw_text(chat.x + 9, y, "[" + line.channel + "] ", color(kColorAccent),
                      kSmallFontPointSize);
            draw_text(chat.x + 62, y, line.sender + ": " + line.text, text_color,
                      kSmallFontPointSize);
            y += 17;
        }
        if (ui.chat.empty()) {
            draw_text(chat.x + 9, y, "暂无消息", color(kColorDim), kSmallFontPointSize);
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
            const SDL_Rect box{width / 2 - text_w / 2, kHudPadding + 4, text_w, 28};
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

    const Uint32 window_flags = SDL_WINDOW_SHOWN;
    impl_->window = SDL_CreateWindow("War Realm Client", SDL_WINDOWPOS_CENTERED,
                                     SDL_WINDOWPOS_CENTERED, config.width, config.height,
                                     window_flags);
    if (impl_->window == nullptr) {
        return fw::make_error(fw::ErrorCode::Internal,
                              std::string("SDL 窗口创建失败: ") + SDL_GetError());
    }
    Uint32 renderer_flags = SDL_RENDERER_ACCELERATED;
    if (config.vsync) renderer_flags |= SDL_RENDERER_PRESENTVSYNC;
    impl_->renderer = SDL_CreateRenderer(impl_->window, -1, renderer_flags);
    if (impl_->renderer == nullptr) {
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
    if (impl_->font == nullptr || impl_->small_font == nullptr || impl_->title_font == nullptr) {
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
    impl_->draw_terrain(camera);

    std::vector<DrawItem> items;
    impl_->collect_decorations(camera, items);
    impl_->collect_entities(world, camera, items);
    impl_->draw_entities(world, camera, items);
    impl_->draw_effects(world, camera, std::chrono::steady_clock::now());
    impl_->draw_hud(world, camera, ui);
    SDL_RenderPresent(impl_->renderer);
    return {};
}

int SdlRenderer::width() const { return impl_->width; }

int SdlRenderer::height() const { return impl_->height; }

} // namespace game::client
