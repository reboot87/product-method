#include "game_client/render/renderer.hpp"

#include <SDL.h>
#include <SDL_ttf.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "game_client/constants.hpp"

namespace game::client {

namespace {

SDL_Color color(const unsigned char rgba[4]) {
    return SDL_Color{rgba[0], rgba[1], rgba[2], rgba[3]};
}

SDL_Color class_color(std::uint32_t class_id, bool local) {
    if (local) return color(kColorLocal);
    switch (class_id % 5) {
    case 0: return SDL_Color{220, 90, 80, 255};
    case 1: return SDL_Color{130, 110, 235, 255};
    case 2: return SDL_Color{110, 210, 120, 255};
    case 3: return SDL_Color{235, 210, 110, 255};
    default: return SDL_Color{230, 130, 210, 255};
    }
}

std::string color_key(SDL_Color value) {
    return std::to_string(value.r) + "_" + std::to_string(value.g) + "_" +
           std::to_string(value.b) + "_" + std::to_string(value.a);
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
        font = nullptr;
        small_font = nullptr;
        if (renderer != nullptr) SDL_DestroyRenderer(renderer);
        if (window != nullptr) SDL_DestroyWindow(window);
        renderer = nullptr;
        window = nullptr;
        ready = false;
    }

    SDL_Texture* sprite(std::uint32_t class_id, bool local) {
        const std::string key = "sprite_" + std::to_string(class_id) + (local ? "_local" : "");
        const auto found = textures.find(key);
        if (found != textures.end()) return found->second;

        SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormat(
            0, kDefaultTilePixels, kDefaultTilePixels, 32, SDL_PIXELFORMAT_RGBA8888);
        if (surface == nullptr) return nullptr;
        if (SDL_LockSurface(surface) == 0) {
            const SDL_Color fill = class_color(class_id, local);
            const double center = kDefaultTilePixels / 2.0;
            const double radius = center - 3.0;
            auto* pixels = static_cast<Uint32*>(surface->pixels);
            for (int y = 0; y < surface->h; ++y) {
                for (int x = 0; x < surface->w; ++x) {
                    const double dx = static_cast<double>(x) + 0.5 - center;
                    const double dy = static_cast<double>(y) + 0.5 - center;
                    const bool inside = std::hypot(dx, dy) <= radius;
                    const auto value = inside ? SDL_MapRGBA(surface->format, fill.r, fill.g,
                                                             fill.b, fill.a)
                                              : SDL_MapRGBA(surface->format, 0, 0, 0, 0);
                    pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(surface->w) +
                           static_cast<std::size_t>(x)] = value;
                }
            }
            SDL_UnlockSurface(surface);
        }
        SDL_Texture* texture = SDL_CreateTextureFromSurface(renderer, surface);
        SDL_FreeSurface(surface);
        textures[key] = texture;
        return texture;
    }

    SDL_Texture* text_texture(const std::string& value, SDL_Color fg, int size) {
        const std::string key = "text_" + std::to_string(size) + "_" + color_key(fg) + "_" + value;
        const auto found = textures.find(key);
        if (found != textures.end()) return found->second;
        TTF_Font* selected = size <= kSmallFontPointSize ? small_font : font;
        if (selected == nullptr) return nullptr;
        SDL_Surface* surface = TTF_RenderUTF8_Blended(selected, value.c_str(), fg);
        if (surface == nullptr) return nullptr;
        SDL_Texture* texture = SDL_CreateTextureFromSurface(renderer, surface);
        SDL_FreeSurface(surface);
        textures[key] = texture;
        return texture;
    }

    void draw_text(int x, int y, const std::string& value,
                   SDL_Color fg = color(kColorText), int size = kDefaultFontPointSize) {
        SDL_Texture* texture = text_texture(value, fg, size);
        if (texture == nullptr) return;
        int w = 0;
        int h = 0;
        if (SDL_QueryTexture(texture, nullptr, nullptr, &w, &h) != 0) return;
        const SDL_Rect target{x, y, w, h};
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

    void draw_grid(const Camera& camera) {
        const SDL_Color line = color(kColorGrid);
        SDL_SetRenderDrawColor(renderer, line.r, line.g, line.b, line.a);
        const double origin_x = width / 2.0 - camera.x() * kDefaultTilePixels;
        const double origin_y = height / 2.0 - camera.y() * kDefaultTilePixels;
        int offset_x = static_cast<int>(origin_x) % kDefaultTilePixels;
        int offset_y = static_cast<int>(origin_y) % kDefaultTilePixels;
        if (offset_x < 0) offset_x += kDefaultTilePixels;
        if (offset_y < 0) offset_y += kDefaultTilePixels;
        for (int x = offset_x; x < width; x += kDefaultTilePixels) {
            SDL_RenderDrawLine(renderer, x, 0, x, height);
        }
        for (int y = offset_y; y < height; y += kDefaultTilePixels) {
            SDL_RenderDrawLine(renderer, 0, y, width, y);
        }
    }

    void draw_world(const WorldState& world, const Camera& camera) {
        std::vector<DrawItem> items;
        for (const EntityState& entity : world.entities()) {
            if (!entity.local && world.visible_ids().count(entity.id) == 0) continue;
            SDL_Texture* texture = sprite(entity.class_id, entity.local);
            if (texture == nullptr) continue;
            const double sx = camera.world_to_screen_x(entity.render_x, width);
            const double sy = camera.world_to_screen_y(entity.render_y, height);
            DrawItem item;
            item.texture = texture;
            item.x = sx - kDefaultTilePixels / 2.0;
            item.y = sy - kDefaultTilePixels / 2.0;
            item.width = kDefaultTilePixels;
            item.height = kDefaultTilePixels;
            item.sort_y = entity.render_y;
            items.push_back(item);
        }
        std::stable_sort(items.begin(), items.end(),
                         [](const DrawItem& left, const DrawItem& right) {
                             if (left.texture != right.texture) {
                                 return left.texture < right.texture;
                             }
                             return left.sort_y < right.sort_y;
                         });
        for (const DrawItem& item : items) {
            const SDL_Rect dst{static_cast<int>(item.x), static_cast<int>(item.y),
                               item.width, item.height};
            SDL_RenderCopy(renderer, item.texture, nullptr, &dst);
            fill_rect(SDL_Rect{dst.x, dst.y - 6, dst.w, 3}, color(kColorHpBackground));
            fill_rect(SDL_Rect{dst.x, dst.y - 6, dst.w, 3}, color(kColorHpForeground));
        }

        const EntityState* local = world.find_entity(world.local_player_id());
        if (local != nullptr) {
            const double tx = camera.world_to_screen_x(local->target_x, width);
            const double ty = camera.world_to_screen_y(local->target_y, height);
            outline_rect(SDL_Rect{static_cast<int>(tx) - 6, static_cast<int>(ty) - 6, 12, 12},
                         color(kColorTarget));
        }

        const SDL_Color text_color = color(kColorText);
        for (const FloatingText& entry : world.floating_texts()) {
            const double sx = camera.world_to_screen_x(entry.x, width);
            const double sy = camera.world_to_screen_y(entry.y, height) - kDefaultTilePixels;
            draw_text(static_cast<int>(sx), static_cast<int>(sy), entry.text, text_color,
                      kSmallFontPointSize);
        }
    }

    void draw_hud(const UiState& ui) {
        const SDL_Color panel = color(kColorPanel);
        const SDL_Color text_color = color(kColorText);
        const SDL_Color accent = color(kColorAccent);

        fill_rect(SDL_Rect{kHudPadding, kHudPadding, 300, kHudPanelHeight}, panel);
        outline_rect(SDL_Rect{kHudPadding, kHudPadding, 300, kHudPanelHeight}, accent);
        draw_text(kHudPadding + 8, kHudPadding + 6,
                  "Lv " + std::to_string(ui.level) + "  Player " +
                      std::to_string(ui.player_id));
        draw_text(kHudPadding + 8, kHudPadding + 28,
                  "EXP " + std::to_string(ui.experience) + "  Silver " +
                      std::to_string(ui.silver),
                  text_color, kSmallFontPointSize);
        fill_rect(SDL_Rect{kHudPadding + 8, kHudPadding + 50, 280, 8},
                  color(kColorHpBackground));
        fill_rect(SDL_Rect{kHudPadding + 8, kHudPadding + 50, 280, 8},
                  color(kColorHpForeground));
        draw_text(kHudPadding + 8, kHudPadding + 64, ui.connection_text, text_color,
                  kSmallFontPointSize);

        const int slot_total = kSkillSlotCount * kSkillSlotSize +
                               (kSkillSlotCount + 1) * kSkillSlotGap;
        const int bar_x = width / 2 - slot_total / 2;
        const int bar_y = height - kSkillSlotSize - kHudPadding;
        for (int slot = 0; slot < kSkillSlotCount; ++slot) {
            const SDL_Rect cell{bar_x + kSkillSlotGap +
                                    slot * (kSkillSlotSize + kSkillSlotGap),
                                bar_y, kSkillSlotSize, kSkillSlotSize};
            fill_rect(cell, panel);
            outline_rect(cell, accent);
            draw_text(cell.x + 10, cell.y + 12, std::to_string(slot + 1), text_color,
                      kSmallFontPointSize);
        }

        if (ui.quest_tracker_open) {
            const SDL_Rect quest_panel{width - kQuestPanelWidth - kHudPadding, kHudPadding,
                                       kQuestPanelWidth, 120};
            fill_rect(quest_panel, panel);
            outline_rect(quest_panel, accent);
            draw_text(quest_panel.x + 8, quest_panel.y + 6, "QUEST TRACKER",
                      text_color, kSmallFontPointSize);
            int y = quest_panel.y + 26;
            for (const QuestTrackerEntry& entry : ui.quests) {
                draw_text(quest_panel.x + 8, y,
                          "Q" + std::to_string(entry.quest_id) + "  " +
                              std::to_string(entry.current) + "/" +
                              std::to_string(entry.required),
                          text_color, kSmallFontPointSize);
                y += 18;
                if (y > quest_panel.y + quest_panel.h - 18) break;
            }
        }

        const SDL_Rect chat_panel{kHudPadding, height - kChatPanelHeight - kSkillSlotSize -
                                                   kHudPadding * 2,
                                  360, kChatPanelHeight};
        fill_rect(chat_panel, panel);
        outline_rect(chat_panel, accent);
        draw_text(chat_panel.x + 8, chat_panel.y + 6, "CHAT", text_color, kSmallFontPointSize);
        int y = chat_panel.y + 26;
        for (const ChatLine& line : ui.chat) {
            draw_text(chat_panel.x + 8, y, "[" + line.channel + "] " + line.sender + ": " +
                                               line.text,
                      text_color, kSmallFontPointSize);
            y += 16;
            if (y > chat_panel.y + chat_panel.h - 18) break;
        }

        int log_y = kHudPadding + kHudPanelHeight + 10;
        for (const std::string& entry : ui.event_log) {
            draw_text(kHudPadding, log_y, entry, text_color, kSmallFontPointSize);
            log_y += 16;
            if (log_y > height / 2) break;
        }

        if (!ui.error_text.empty()) {
            draw_text(width / 2 - 100, kHudPadding + 4, ui.error_text,
                      SDL_Color{255, 110, 110, 255}, kSmallFontPointSize);
        }

        if (ui.inventory_open) {
            const int cell = kInventoryCellSize;
            const SDL_Rect inventory{width / 2 - (kInventoryColumns * cell) / 2 - 12,
                                     height / 2 - (kInventoryRows * cell) / 2 - 24,
                                     kInventoryColumns * cell + 24,
                                     kInventoryRows * cell + 40};
            fill_rect(inventory, color(kColorPanel));
            outline_rect(inventory, accent);
            draw_text(inventory.x + 8, inventory.y + 8,
                      "INVENTORY " + std::to_string(ui.inventory_count) + "/" +
                          std::to_string(ui.inventory_capacity),
                      text_color, kSmallFontPointSize);
            for (std::size_t i = 0; i < ui.inventory_items.size(); ++i) {
                const int col = static_cast<int>(i % kInventoryColumns);
                const int row = static_cast<int>(i / kInventoryColumns);
                if (row >= kInventoryRows) break;
                const SDL_Rect slot{inventory.x + 12 + col * cell,
                                    inventory.y + 30 + row * cell, cell - 4, cell - 4};
                outline_rect(slot, accent);
                draw_text(slot.x + 8, slot.y + 10,
                          "#" + std::to_string(ui.inventory_items[i]), text_color,
                          kSmallFontPointSize);
            }
        }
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

    // 固定逻辑分辨率：鼠标像素坐标与渲染坐标一一对应，点地寻路不需要额外换算。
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
        // 某些 CI 容器没有硬件加速：退回软件渲染不算功能降级，
        // 因为渲染路径与画面输出完全一致，只是速度较慢。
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
    if (impl_->font == nullptr || impl_->small_font == nullptr) {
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
    impl_->draw_grid(camera);
    impl_->draw_world(world, camera);
    impl_->draw_hud(ui);
    SDL_RenderPresent(impl_->renderer);
    return {};
}

int SdlRenderer::width() const { return impl_->width; }

int SdlRenderer::height() const { return impl_->height; }

} // namespace game::client
