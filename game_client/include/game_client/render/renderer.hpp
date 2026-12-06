#pragma once

// 渲染抽象与 SDL2 实现。
//
// 渲染只消费 WorldState / UiState 的只读视图；消息消费发生在 App 的渲染帧里，
// 渲染器本身不碰网络。NullRenderer 用于无显示器 CI 与帧循环单测，
// SdlRenderer 才是生产路径——两者共用同一接口，便于注入。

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

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace game::client
