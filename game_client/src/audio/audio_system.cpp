#include "game_client/audio/audio_system.hpp"

#include <SDL_mixer.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "game_client/constants.hpp"

namespace game::client {

namespace {

constexpr double kPi = 3.14159265358979323846;

std::vector<Uint8> tone(double frequency_hz, int duration_ms, double volume = 1.0) {
    const std::size_t sample_count =
        static_cast<std::size_t>(kAudioSampleRate) * static_cast<std::size_t>(duration_ms) / 1000;
    std::vector<Uint8> bytes(sample_count * sizeof(Uint16));
    for (std::size_t i = 0; i < sample_count; ++i) {
        const double t = static_cast<double>(i) / kAudioSampleRate;
        const double envelope = 1.0 - static_cast<double>(i) / static_cast<double>(sample_count);
        const double amplitude = 12000.0 * volume * envelope * envelope;
        const auto sample = static_cast<std::int16_t>(std::sin(2.0 * kPi * frequency_hz * t) *
                                                      amplitude);
        const Uint16 encoded = static_cast<Uint16>(sample);
        bytes[i * 2] = static_cast<Uint8>(encoded & 0xffu);
        bytes[i * 2 + 1] = static_cast<Uint8>((encoded >> 8) & 0xffu);
    }
    return bytes;
}

std::vector<Uint8> background_loop() {
    constexpr double kChord[] = {220.0, 261.63, 329.63, 293.66};
    constexpr int kSegmentMs = kBgmDurationMs / 4;
    std::vector<Uint8> bytes;
    for (double frequency : kChord) {
        std::vector<Uint8> segment = tone(frequency, kSegmentMs, 0.35);
        bytes.insert(bytes.end(), segment.begin(), segment.end());
    }
    return bytes;
}

double cue_frequency(AudioCue cue) {
    switch (cue) {
    case AudioCue::Connected: return 660.0;
    case AudioCue::Disconnected: return 220.0;
    case AudioCue::Move: return 330.0;
    case AudioCue::Skill: return 520.0;
    case AudioCue::Damage: return 140.0;
    case AudioCue::Loot: return 880.0;
    case AudioCue::QuestComplete: return 990.0;
    }
    return 440.0;
}

} // namespace

fw::Result<void> NullAudio::init() {
    ready_ = true;
    return {};
}

void NullAudio::shutdown() { ready_ = false; }

bool NullAudio::ready() const { return ready_; }

void NullAudio::play(AudioCue) {
    if (ready_) ++play_count_;
}

struct MixerAudio::Impl {
    bool ready{false};
    std::map<AudioCue, std::vector<Uint8>> buffers;
    std::vector<Uint8> bgm_buffer;
    std::map<AudioCue, Mix_Chunk*> chunks;
    Mix_Chunk* bgm{nullptr};

    ~Impl() { shutdown(); }

    void shutdown() {
        if (Mix_QuerySpec(nullptr, nullptr, nullptr) != 0) {
            Mix_HaltChannel(-1);
        }
        for (auto& entry : chunks) {
            if (entry.second != nullptr) Mix_FreeChunk(entry.second);
        }
        chunks.clear();
        if (bgm != nullptr) Mix_FreeChunk(bgm);
        bgm = nullptr;
        buffers.clear();
        bgm_buffer.clear();
        if (ready) Mix_CloseAudio();
        ready = false;
    }
};

MixerAudio::MixerAudio() : impl_(std::make_unique<Impl>()) {}

MixerAudio::~MixerAudio() = default;

fw::Result<void> MixerAudio::init() {
    impl_->shutdown();
    if (Mix_OpenAudio(kAudioSampleRate, AUDIO_S16SYS, 1, kAudioChunkSamples) != 0) {
        return fw::make_error(fw::ErrorCode::Internal,
                              std::string("SDL_mixer 初始化失败: ") + Mix_GetError());
    }
    impl_->ready = true;

    const AudioCue cues[] = {AudioCue::Connected,      AudioCue::Disconnected,
                             AudioCue::Move,          AudioCue::Skill,
                             AudioCue::Damage,        AudioCue::Loot,
                             AudioCue::QuestComplete};
    for (AudioCue cue : cues) {
        auto& buffer = impl_->buffers[cue] = tone(cue_frequency(cue), kAudioCueDurationMs);
        Mix_Chunk* chunk = Mix_QuickLoad_RAW(buffer.data(),
                                             static_cast<Uint32>(buffer.size()));
        if (chunk == nullptr) {
            return fw::make_error(fw::ErrorCode::Internal,
                                  std::string("音效合成失败: ") + Mix_GetError());
        }
        Mix_VolumeChunk(chunk, kAudioCueVolume);
        impl_->chunks[cue] = chunk;
    }

    impl_->bgm_buffer = background_loop();
    impl_->bgm = Mix_QuickLoad_RAW(impl_->bgm_buffer.data(),
                                   static_cast<Uint32>(impl_->bgm_buffer.size()));
    if (impl_->bgm == nullptr) {
        return fw::make_error(fw::ErrorCode::Internal,
                              std::string("背景音乐合成失败: ") + Mix_GetError());
    }
    Mix_VolumeChunk(impl_->bgm, kBgmVolume);
    (void)Mix_PlayChannel(kBgmChannel, impl_->bgm, -1);
    return {};
}

void MixerAudio::shutdown() { impl_->shutdown(); }

bool MixerAudio::ready() const { return impl_->ready; }

void MixerAudio::play(AudioCue cue) {
    if (!impl_->ready) return;
    const auto found = impl_->chunks.find(cue);
    if (found == impl_->chunks.end() || found->second == nullptr) return;
    (void)Mix_PlayChannel(-1, found->second, 0);
}

} // namespace game::client
