#pragma once

// 国战系统：宣战 → 报名 → 战场开启 → 攻城/夺旗 → 结算。
// 需求 3.6：三国、贡献积分、官职、胜负与奖励。
// 领域层负责积分与结算的纯计算，不含 IO 与定时器。

#include <string>
#include <vector>
#include <ostream>

#include "game/domain/value_types.hpp"

namespace game::domain {

// 国战阶段。
enum class WarPhase : std::uint8_t {
    Idle = 0,      // 未宣战
    Declared,      // 已宣战，等待报名
    Signup,        // 报名期
    Battle,        // 战场进行中
    Settling,      // 结算中
    Closed,        // 已结束
};

// 官职（由国战贡献产生）。
enum class Office : std::uint8_t {
    None = 0,
    Soldier,
    Captain,
    General,
    King,
};

// 战场目标点类型。
enum class ObjectiveKind2 : std::uint8_t {
    Gate = 0,     // 城门
    Flag,         // 旗帜
    Boss,         // BOSS
};

// 战场目标定义。
struct WarObjective {
    TemplateId id{0};
    std::string name;
    ObjectiveKind2 kind{ObjectiveKind2::Gate};
    // 所属国家；Neutral 表示中立。
    Nation owner{Nation::Neutral};
    // 占领所需击杀数（攻城/夺旗）。
    int captureKillsRequired{100};
    // 每次占领事件提供的国家积分。
    int captureScore{50};
    // 击杀该目标驻守 BOSS 的个人积分。
    int killScore{20};
};

// 国战规则（配置驱动）。
struct WarRules {
    // 每点个人贡献对应的积分。
    int contributionToScore{1};
    // 击杀积分。
    int killScore{10};
    // 助攻积分（按伤害占比判定）。
    int assistScore{5};
    // 击杀所需贡献。
    int killContribution{10};
    // 助攻所需贡献。
    int assistContribution{3};
    // 官职门槛：贡献下限。
    int officeSoldier{100};
    int officeCaptain{500};
    int officeGeneral{2000};
    int officeKing{10000};
};

// 单个参战者的战场贡献。
struct WarParticipant {
    PlayerId playerId{0};
    Nation nation{Nation::Neutral};
    // 击杀数。
    int kills{0};
    // 助攻数。
    int assists{0};
    // 占领次数。
    int captures{0};
    // BOSS 击杀数。
    int bossKills{0};
    // 累计贡献。
    int contribution{0};
};

// 一个国家的战场状态。
struct NationWarState {
    Nation nation{Nation::Neutral};
    // 总积分。
    int score{0};
    // 占领的目标点 id 列表。
    std::vector<TemplateId> ownedObjectives;
    // 参战者。
    std::vector<WarParticipant> participants;
};

// 一场国战。
struct WarState {
    WarPhase phase{WarPhase::Idle};
    std::vector<WarObjective> objectives;
    std::vector<NationWarState> nations;
    std::vector<WarParticipant> participants;
    // 报名截止后参战的国家。
    std::vector<Nation> signedUpNations;
};

// 计算单个贡献项带来的积分。
int contributionScore(const WarRules& rules, int contribution);

// 记录一次击杀：累加双方贡献与积分。
// killerNation 为空表示无效事件。
void recordKill(WarState& state, const WarRules& rules, PlayerId killer, Nation killerNation, int killerContribution);

// 记录一次助攻。
void recordAssist(WarState& state, const WarRules& rules, PlayerId killer, Nation killerNation, int contribution);

// 记录一次占领：目标归属转移，国家积分增加。
// 若目标已有归属，则原归属国家失去该目标（需扣分）。
void recordCapture(WarState& state, const WarRules& rules, TemplateId objectiveId, Nation capturingNation);

// 按贡献排名确定官职。
Office officeForContribution(const WarRules& rules, int contribution);

// 结算：返回每个国家的最终积分与胜者。
// 平分时胜者为 Neutral。
Nation settleWar(const WarState& state, std::vector<int>& nationScores);

// 阶段推进：按顺序推进国战阶段。非法转换返回 false。
bool advancePhase(WarState& state, WarPhase expected, WarPhase next);

// 枚举的流式输出：便于日志与测试断言。
inline std::ostream& operator<<(std::ostream& out, WarPhase phase) {
    return out << static_cast<int>(phase);
}
inline std::ostream& operator<<(std::ostream& out, Office office) {
    return out << static_cast<int>(office);
}
inline std::ostream& operator<<(std::ostream& out, ObjectiveKind2 kind) {
    return out << static_cast<int>(kind);
}

} // namespace game::domain
