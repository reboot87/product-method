#pragma once

// 渲染抽象与 SDL2 实现。
//
// 渲染只消费 WorldState / UiState 的只读视图；消息消费发生在 App 的渲染帧里，
// 渲染器本身不碰网络。NullRenderer 用于无显示器 CI 与帧循环单测，
// SdlRenderer 才是生产路径——两者共用同一接口，便于注入。

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>

#include "framework/core/result.hpp"
#include "game_client/scene/camera.hpp"
#include "game_client/scene/world_state.hpp"

namespace game::client {

struct RendererConfig {
    int width{1024};
    int height{640};
    std::string font_path;
    bool vsync{false};
    // 离屏渲染：隐藏窗口 + 软件渲染，供无显示器的截图/demo 使用。
    bool offscreen{false};
};

class IRenderer {
public:
    virtual ~IRenderer() = default;
    virtual fw::Result<void> init(const RendererConfig& config) = 0;
    virtual void shutdown() = 0;
    virtual bool ready() const = 0;
    virtual fw::Result<void> render(const WorldState& world, const Camera& camera,
                                    const UiState& ui) = 0;
    virtual int width() const = 0;
    virtual int height() const = 0;
};

class NullRenderer final : public IRenderer {
public:
    fw::Result<void> init(const RendererConfig& config) override;
    void shutdown() override;
    bool ready() const override;
    fw::Result<void> render(const WorldState& world, const Camera& camera,
                            const UiState& ui) override;
    int width() const override;
    int height() const override;
    std::uint64_t frame_count() const noexcept { return frame_count_; }

private:
    RendererConfig config_;
    bool ready_{false};
    std::uint64_t frame_count_{0};
};

class SdlRenderer final : public IRenderer {
public:
    SdlRenderer();
    ~SdlRenderer() override;
    SdlRenderer(const SdlRenderer&) = delete;
    SdlRenderer& operator=(const SdlRenderer&) = delete;

    fw::Result<void> init(const RendererConfig& config) override;
    void shutdown() override;
    bool ready() const override;
    fw::Result<void> render(const WorldState& world, const Camera& camera,
                            const UiState& ui) override;
    int width() const override;
    int height() const override;

    // 把当前帧像素导出为 24-bit PPM（可被 PIL/ImageMagick 读取），
    // 仅用于离线演示与视觉验收；不参与正常游戏渲染流程。
    fw::Result<void> save_ppm(const std::string& path) const;

    // 覆盖结算动画的时钟，供离线逐帧导出 GIF；置空则回到实时时钟。
    void override_animation_now(std::chrono::steady_clock::time_point now);
    void clear_animation_override();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace game::client
