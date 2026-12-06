#pragma once

// 音频抽象与 SDL_mixer 实现。
//
// 音效在内存中合成，不引入外部素材；SDL_mixer 是必需链接依赖，
// 明确要求静音测试时通过 --no-audio 关闭设备，但构建仍然依赖 SDL_mixer。

#include <cstdint>
#include <memory>

#include "framework/core/result.hpp"

namespace game::client {

enum class AudioCue {
    Connected,
    Disconnected,
    Move,
    Skill,
    Damage,
    Loot,
    QuestComplete,
};

class IAudio {
public:
    virtual ~IAudio() = default;
    virtual fw::Result<void> init() = 0;
    virtual void shutdown() = 0;
    virtual bool ready() const = 0;
    virtual void play(AudioCue cue) = 0;
};

class NullAudio final : public IAudio {
public:
    fw::Result<void> init() override;
    void shutdown() override;
    bool ready() const override;
    void play(AudioCue cue) override;
    std::uint64_t play_count() const noexcept { return play_count_; }

private:
    bool ready_{false};
    std::uint64_t play_count_{0};
};

class MixerAudio final : public IAudio {
public:
    MixerAudio();
    ~MixerAudio() override;
    MixerAudio(const MixerAudio&) = delete;
    MixerAudio& operator=(const MixerAudio&) = delete;

    fw::Result<void> init() override;
    void shutdown() override;
    bool ready() const override;
    void play(AudioCue cue) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace game::client
