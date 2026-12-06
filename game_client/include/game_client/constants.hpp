#pragma once

// 客户端结构性常量与可调显示参数。
//
// 与 game/domain/constants.hpp 的约定一致：这里只放协议/渲染/输入结构参数与
// 客户端表现参数，不放伤害、掉落、任务奖励等服务端权威游戏数值。
// 所有影响手感的数值集中在此，便于配置化与测试复现。

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace game::client {

// ---- 客户端身份 ----
inline constexpr std::string_view kDefaultClientBuild = "sdl2-1.0.0";

// ---- 会话与重连 ----
inline constexpr std::uint64_t kFirstRequestSeq = 1;
inline constexpr std::size_t kDefaultMaxInboxMessages = 4096;
inline constexpr int kDefaultReconnectBaseMs = 500;
inline constexpr int kDefaultReconnectMaxMs = 8000;
inline constexpr int kDefaultHeartbeatIntervalMs = 5000;
inline constexpr int kDefaultHeartbeatTimeoutMs = 15000;
inline constexpr std::size_t kDefaultMaxFrameBytes = 1u << 20;

// ---- 逻辑帧与渲染 ----
inline constexpr int kDefaultTargetFps = 60;
inline constexpr int kDefaultTicksPerSecond = 60;
inline constexpr int kRenderFrameBudgetUs = 16600;
inline constexpr std::int64_t kMaxFrameDeltaMs = 100;
inline constexpr std::int64_t kSelfTestFrameLimit = 1800;
inline constexpr double kSelfTestMoveX = 12.0;
inline constexpr double kSelfTestMoveY = 18.0;

// ---- 窗口与视图 ----
inline constexpr int kDefaultWindowWidth = 1024;
inline constexpr int kDefaultWindowHeight = 640;
inline constexpr int kDefaultTilePixels = 32;
inline constexpr int kDefaultFontPointSize = 16;
inline constexpr int kSmallFontPointSize = 12;
inline constexpr std::string_view kDefaultFontPath = "assets/fonts/DejaVuSans.ttf";

// ---- 颜色（SDL RGBA） ----
inline constexpr unsigned char kColorBackground[] = {18, 22, 30, 255};
inline constexpr unsigned char kColorGrid[] = {34, 42, 54, 255};
inline constexpr unsigned char kColorLocal[] = {90, 200, 250, 255};
inline constexpr unsigned char kColorRemote[] = {240, 190, 90, 255};
inline constexpr unsigned char kColorTarget[] = {120, 240, 150, 255};
inline constexpr unsigned char kColorText[] = {235, 240, 245, 255};
inline constexpr unsigned char kColorPanel[] = {12, 16, 24, 210};
inline constexpr unsigned char kColorAccent[] = {80, 150, 230, 255};
inline constexpr unsigned char kColorHpBackground[] = {90, 30, 35, 255};
inline constexpr unsigned char kColorHpForeground[] = {70, 205, 110, 255};

// ---- 移动预测与插值 ----
// 世界坐标单位与服务端 schema 的 target_x/target_y 一致，渲染时再乘 kDefaultTilePixels。
inline constexpr double kDefaultMoveSpeedPerSecond = 160.0;
inline constexpr double kDefaultInterpolationSpeedPerSecond = 240.0;
inline constexpr double kArrivalEpsilon = 0.5;
inline constexpr std::int64_t kFloatingTextLifetimeMs = 900;
inline constexpr std::int64_t kChatHistoryLimit = 40;
inline constexpr std::int64_t kEventLogLimit = 20;
inline constexpr std::size_t kVisibleEntityHardLimit = 500;

// ---- UI 布局 ----
inline constexpr int kHudPadding = 12;
inline constexpr int kHudPanelHeight = 88;
inline constexpr int kSkillSlotCount = 8;
inline constexpr int kSkillSlotSize = 44;
inline constexpr int kSkillSlotGap = 6;
inline constexpr int kQuestPanelWidth = 260;
inline constexpr int kChatPanelHeight = 120;
inline constexpr int kInventoryColumns = 4;
inline constexpr int kInventoryRows = 4;
inline constexpr int kInventoryCellSize = 40;

// ---- 输入 ----
inline constexpr int kKeyboardMoveStep = 96;
inline constexpr int kGamepadDeadzone = 8000;
inline constexpr int kGamepadMoveScale = 160;
inline constexpr int kMoveIntentIntervalMs = 200;

// ---- 音频（合成 PCM，无外部素材） ----
inline constexpr int kAudioSampleRate = 44100;
inline constexpr int kAudioChunkSamples = 4096;
inline constexpr int kAudioCueDurationMs = 160;
inline constexpr int kBgmDurationMs = 2000;
inline constexpr int kAudioCueVolume = 72;
inline constexpr int kBgmVolume = 20;
inline constexpr int kBgmChannel = 0;

} // namespace game::client
