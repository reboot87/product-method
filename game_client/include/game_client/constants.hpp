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
inline constexpr int kTitleFontPointSize = 22;
inline constexpr int kHugeFontPointSize = 30;
inline constexpr std::string_view kDefaultFontPath = "assets/fonts/DejaVuSans.ttf";

// ---- 程序化美术尺寸 ----
inline constexpr int kCharacterPixels = 40;
inline constexpr int kTreePixels = 48;
inline constexpr int kRockPixels = 26;
inline constexpr int kMinimapSize = 160;
inline constexpr int kMinimapWorldRadius = 14;
inline constexpr int kPanelCornerRadius = 8;
inline constexpr int kPanelTitleHeight = 22;
inline constexpr int kTextureCacheLimit = 2048;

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

// ---- 程序化美术配色 ----
// 地形：草地/道路/水域
inline constexpr unsigned char kColorGrass[] = {46, 78, 54, 255};
inline constexpr unsigned char kColorGrassAlt[] = {52, 88, 60, 255};
inline constexpr unsigned char kColorGrassBlade[] = {72, 118, 78, 255};
inline constexpr unsigned char kColorRoad[] = {124, 106, 82, 255};
inline constexpr unsigned char kColorRoadAlt[] = {138, 118, 92, 255};
inline constexpr unsigned char kColorWater[] = {44, 96, 146, 255};
inline constexpr unsigned char kColorWaterAlt[] = {56, 116, 170, 255};
inline constexpr unsigned char kColorWaterFoam[] = {130, 190, 220, 255};
// 装饰：树/岩石/花朵
inline constexpr unsigned char kColorTrunk[] = {86, 62, 40, 255};
inline constexpr unsigned char kColorLeaves[] = {54, 112, 62, 255};
inline constexpr unsigned char kColorLeavesLight[] = {76, 146, 78, 255};
inline constexpr unsigned char kColorRock[] = {110, 116, 124, 255};
inline constexpr unsigned char kColorRockLight[] = {146, 152, 160, 255};
inline constexpr unsigned char kColorFlower[] = {226, 138, 188, 255};
inline constexpr unsigned char kColorFlowerGold[] = {240, 206, 110, 255};
// 角色：职业服色与轮廓
inline constexpr unsigned char kColorSkin[] = {238, 202, 170, 255};
inline constexpr unsigned char kColorOutline[] = {16, 20, 26, 255};
inline constexpr unsigned char kColorShadow[] = {8, 12, 18, 96};
inline constexpr unsigned char kColorWeapon[] = {200, 210, 222, 255};
// 特效与 HUD
inline constexpr unsigned char kColorGlowLocal[] = {110, 220, 255, 120};
inline constexpr unsigned char kColorCast[] = {255, 220, 120, 220};
inline constexpr unsigned char kColorHit[] = {255, 110, 90, 230};
inline constexpr unsigned char kColorGold[] = {240, 200, 96, 255};
inline constexpr unsigned char kColorPanelBorder[] = {70, 110, 150, 255};
inline constexpr unsigned char kColorPanelHeader[] = {30, 54, 78, 235};
inline constexpr unsigned char kColorExp[] = {120, 160, 245, 255};
inline constexpr unsigned char kColorDim[] = {150, 166, 182, 255};
// 地形与装饰确定性参数
inline constexpr std::uint32_t kTerrainHashScale = 2654435761u;
inline constexpr std::uint32_t kTerrainHashShift = 13u;
inline constexpr int kTerrainTileVariants = 4;
inline constexpr int kRoadStripePeriod = 9;
inline constexpr int kWaterPatchPeriod = 17;
inline constexpr int kTreeDensityDivisor = 11;
inline constexpr int kRockDensityDivisor = 13;
inline constexpr int kFlowerDensityDivisor = 7;

// ---- 场景布局（程序化城镇） ----
// 装饰性内容全部由客户端本地按确定性规则生成，不参与网络同步、不是服务端权威实体。
inline constexpr int kPlazaRadius = 5;
inline constexpr int kRoadHalfWidth = 1;
inline constexpr int kRoadLength = 26;
inline constexpr double kRiverBaseY = 20.0;
inline constexpr double kRiverAmplitude = 3.0;
inline constexpr double kRiverFrequency = 0.11;
inline constexpr double kRiverHalfWidth = 1.5;
inline constexpr double kForestStartRadius = 17.0;
inline constexpr double kTreeClusterScale = 0.16;
inline constexpr double kTreeClusterThreshold = 0.42;
// 建筑：宽高以瓦片计，纹理由 style 确定。
inline constexpr int kBuildingTileWidthMin = 3;
inline constexpr int kBuildingTileWidthMax = 5;
inline constexpr int kBuildingTileHeightMin = 3;
inline constexpr int kBuildingTileHeightMax = 4;
inline constexpr int kBuiltStructureCount = 11;
// 本地主角：放大绘制并加光环/标签，确保在任何场景里都是视觉焦点。
inline constexpr int kLocalPlayerScale = 2;
inline constexpr int kLocalHaloRadius = 18;
// 装饰性镇民与野兽：环形锚点（避开中心广场）+ 时间驱动的微小位移。
inline constexpr int kAmbientVillagerCount = 7;
inline constexpr int kAmbientCritterCount = 6;
inline constexpr double kAmbientVillagerRing = 8.5;
inline constexpr double kAmbientCritterRing = 12.0;
inline constexpr double kAmbientBobAmplitude = 1.6;
inline constexpr double kAmbientBobSpeed = 1.1;
// 喷泉偏离出生点，避免遮挡主角。
inline constexpr double kFountainOffsetX = 3.0;
inline constexpr double kFountainOffsetY = 3.0;
// 氛围粒子（萤火虫）：只做视觉，不承载任何游戏状态。
inline constexpr int kFireflyCount = 26;
inline constexpr double kFireflyRadius = 9.0;
inline constexpr double kFireflyDriftSpeed = 0.35;

// ---- 场景配色 ----
inline constexpr unsigned char kColorStone[] = {118, 122, 116, 255};
inline constexpr unsigned char kColorStoneAlt[] = {132, 136, 128, 255};
inline constexpr unsigned char kColorStoneSeam[] = {86, 90, 86, 255};
inline constexpr unsigned char kColorPlazaBase[] = {150, 146, 132, 255};
inline constexpr unsigned char kColorBank[] = {168, 152, 112, 255};
inline constexpr unsigned char kColorGrassDeep[] = {32, 62, 42, 255};
inline constexpr unsigned char kColorWall[] = {206, 190, 156, 255};
inline constexpr unsigned char kColorWallShade[] = {168, 152, 122, 255};
inline constexpr unsigned char kColorWallBrick[] = {186, 170, 138, 255};
inline constexpr unsigned char kColorRoofRed[] = {152, 62, 54, 255};
inline constexpr unsigned char kColorRoofBlue[] = {64, 92, 140, 255};
inline constexpr unsigned char kColorRoofBrown[] = {110, 74, 52, 255};
inline constexpr unsigned char kColorRoofTile[] = {236, 206, 178, 255};
inline constexpr unsigned char kColorWindow[] = {255, 214, 122, 235};
inline constexpr unsigned char kColorWindowFrame[] = {72, 48, 34, 255};
inline constexpr unsigned char kColorDoor[] = {92, 58, 38, 255};
inline constexpr unsigned char kColorFountain[] = {62, 132, 178, 255};
inline constexpr unsigned char kColorFountainStone[] = {156, 160, 150, 255};
inline constexpr unsigned char kColorFirefly[] = {224, 246, 132, 220};
inline constexpr unsigned char kColorAmbientTint[] = {168, 168, 156, 230};

// 权威怪物与掉落物配色（与纯视觉装饰严格区分）。
inline constexpr unsigned char kColorMonsterBody[] = {176, 58, 62, 255};
inline constexpr unsigned char kColorMonsterDark[] = {108, 32, 38, 255};
inline constexpr unsigned char kColorMonsterEye[] = {255, 226, 120, 255};
inline constexpr unsigned char kColorDropGlow[] = {255, 220, 96, 150};
inline constexpr unsigned char kColorDropCore[] = {255, 240, 180, 255};

// ---- 移动预测与插值 ----
// 世界坐标单位与服务端 schema 的 target_x/target_y 一致，渲染时再乘 kDefaultTilePixels。
// 必须与服务端 kDefaultMoveSpeedPerSecond 一致：客户端本地预测以同样速度
// 朝目标推进，服务端每帧推送权威坐标，两者同步才不会出现拉扯或瞬移。
inline constexpr double kDefaultMoveSpeedPerSecond = 12.0;
inline constexpr double kDefaultInterpolationSpeedPerSecond = 240.0;
inline constexpr double kArrivalEpsilon = 0.5;
// 和解阈值：权威坐标与本地渲染位置的偏差超过此值才拉回（世界单位）。
// 服务端逐帧推的是"当前进度点"而非终点，正常网络延迟下本地预测会略微领先，
// 阈值内不干预，避免每帧把目标拉回导致角色原地踏步。
inline constexpr double kReconcileErrorThreshold = 12.0;
inline constexpr std::int64_t kFloatingTextLifetimeMs = 900;
// 国战结算面板动画时间轴（毫秒）：弹出回弹 -> 停留 -> 淡出。
inline constexpr double kWarResultPopInMs = 520.0;
inline constexpr double kWarResultHoldMs = 3200.0;
inline constexpr double kWarResultFadeOutMs = 700.0;
inline constexpr double kWarResultEntryStaggerMs = 130.0;
inline constexpr std::int64_t kChatHistoryLimit = 40;
inline constexpr std::int64_t kEventLogLimit = 20;
inline constexpr std::size_t kVisibleEntityHardLimit = 500;

// ---- UI 布局 ----
inline constexpr int kHudPadding = 12;
inline constexpr int kHudPanelHeight = 88;
inline constexpr int kPlayerPanelHeight = 112;
inline constexpr int kChatPanelWidth = 400;
inline constexpr int kMinimapPanelHeight = 188;
inline constexpr int kBarHeight = 10;
inline constexpr int kPortraitSize = 56;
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
