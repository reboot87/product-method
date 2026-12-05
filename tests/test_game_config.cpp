// 配置表加载与引用完整性测试。
// 验证真实配置文件（config/game/*.json）能被加载，且引用完整性校验能拦截错误配置。
// 这些测试直接守护「缺字段或非法引用直接启动失败，不带病运行」的契约。

#include <filesystem>
#include <fstream>

#include "game/infrastructure/config_loader.hpp"

#include "test_framework.hpp"

using namespace game;
using namespace game::infrastructure;

namespace {

// 定位仓库根目录：从测试二进制的运行目录向上找 config/game。
std::string locateConfigDirectory() {
    namespace fs = std::filesystem;
    fs::path current = fs::current_path();
    for (int i = 0; i < 6; ++i) {
        const fs::path candidate = current / "config" / "game";
        if (fs::exists(candidate / "classes.json")) {
            return candidate.string();
        }
        if (!current.has_parent_path() || current.parent_path() == current) {
            break;
        }
        current = current.parent_path();
    }
    return {};
}

// 在临时目录写一个配置文件，供失败路径测试使用。
std::string writeTempConfig(const std::string& fileName, const std::string& content) {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "game_config_test";
    fs::create_directories(dir);
    const fs::path path = dir / fileName;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
    out.close();
    return path.string();
}

} // namespace

TEST(config_classes_loads_five_classes) {
    const std::string dir = locateConfigDirectory();
    ASSERT_TRUE(!dir.empty());

    auto table = loadClassTable(dir + "/classes.json");
    ASSERT_TRUE(table.ok());
    ASSERT_EQ(table.value().size(), game::domain::kClassCount);

    // 5 个职业必须全部存在且属性非空。
    for (int i = 0; i < static_cast<int>(game::domain::kClassCount); ++i) {
        const auto id = static_cast<game::domain::ClassId>(i);
        ASSERT_TRUE(table.value().contains(id));
        const auto* config = table.value().find(id);
        ASSERT_TRUE(config != nullptr);
        ASSERT_TRUE(config->baseStats.get(game::domain::StatType::MaxHp) > 0);
        ASSERT_TRUE(config->attributePointsPerLevel > 0);
    }
}

TEST(config_classes_rejects_wrong_class_count) {
    const std::string path = writeTempConfig("bad_classes.json", R"({
        "classes": [
            {"id":"warrior","name":"战士","attributePointsPerLevel":5,"skillPointsPerLevel":1}
        ]
    })");

    auto table = loadClassTable(path);
    ASSERT_TRUE(!table.ok());
    ASSERT_EQ(table.error().code, fw::ErrorCode::ProtocolError);
}

TEST(config_classes_rejects_missing_required_field) {
    const std::string path = writeTempConfig("missing_field.json", R"({
        "classes": [
            {"id":"warrior","name":"战士","skillPointsPerLevel":1}
        ]
    })");

    auto table = loadClassTable(path);
    ASSERT_TRUE(!table.ok());
    ASSERT_TRUE(table.error().message.find("attributePointsPerLevel") != std::string::npos);
}

TEST(config_classes_rejects_unknown_class_id) {
    const std::string path = writeTempConfig("unknown_class.json", R"({
        "classes": [
            {"id":"necromancer","name":"亡灵","attributePointsPerLevel":5,"skillPointsPerLevel":1}
        ]
    })");

    auto table = loadClassTable(path);
    ASSERT_TRUE(!table.ok());
}

TEST(config_classes_rejects_malformed_json) {
    const std::string path = writeTempConfig("malformed.json", R"({ not json )");
    auto table = loadClassTable(path);
    ASSERT_TRUE(!table.ok());
}

TEST(config_skills_load_and_validate_prerequisites) {
    const std::string dir = locateConfigDirectory();
    ASSERT_TRUE(!dir.empty());

    auto table = loadSkillTable(dir + "/skills.json");
    ASSERT_TRUE(table.ok());
    ASSERT_TRUE(table.value().size() >= game::domain::kClassCount * 3);

    // 5 职业各有初始技能，且全部存在于技能表中。
    auto classes = loadClassTable(dir + "/classes.json");
    ASSERT_TRUE(classes.ok());
    for (const auto& classConfig : classes.value().all()) {
        for (const auto skillId : classConfig.initialSkills) {
            ASSERT_TRUE(table.value().contains(skillId));
        }
    }

    // 抽查几个已知技能。
    const auto* skill = table.value().find(101);
    ASSERT_TRUE(skill != nullptr);
    ASSERT_EQ(skill->ownerClass, game::domain::ClassId::Warrior);
    ASSERT_EQ(static_cast<int>(skill->rankCosts.size()), skill->maxRank);
}

TEST(config_skills_rejects_dangling_prerequisite) {
    const std::string path = writeTempConfig("bad_skills.json", R"({
        "skills": [
            {"id":1,"name":"甲","class":"warrior","maxRank":1,"rankCosts":[1]},
            {"id":2,"name":"乙","class":"warrior","maxRank":1,"rankCosts":[1],"prerequisites":[999]}
        ]
    })");

    auto table = loadSkillTable(path);
    ASSERT_TRUE(!table.ok());
    ASSERT_TRUE(table.error().message.find("999") != std::string::npos);
}

TEST(config_skills_rejects_rankcost_mismatch) {
    const std::string path = writeTempConfig("mismatch_skills.json", R"({
        "skills": [
            {"id":1,"name":"甲","class":"warrior","maxRank":5,"rankCosts":[1,2]}
        ]
    })");

    auto table = loadSkillTable(path);
    ASSERT_TRUE(!table.ok());
}

TEST(config_progression_curve_covers_max_level) {
    const std::string dir = locateConfigDirectory();
    ASSERT_TRUE(!dir.empty());

    auto rules = loadProgressionRules(dir + "/progression.json");
    ASSERT_TRUE(rules.ok());
    ASSERT_TRUE(rules.value().curve.maxLevel > 0);
    ASSERT_TRUE(static_cast<int>(rules.value().curve.expToNext.size()) >= rules.value().curve.maxLevel);
}

TEST(config_progression_rejects_short_curve) {
    const std::string path = writeTempConfig("short_curve.json", R"({
        "maxLevel": 100, "expToNext": [100, 200, 300]
    })");

    auto rules = loadProgressionRules(path);
    ASSERT_TRUE(!rules.ok());
}

TEST(config_combat_rules_load_and_sanity_check) {
    const std::string dir = locateConfigDirectory();
    ASSERT_TRUE(!dir.empty());

    auto rules = loadCombatRules(dir + "/combat.json");
    ASSERT_TRUE(rules.ok());
    ASSERT_TRUE(rules.value().minVariance <= rules.value().maxVariance);
    ASSERT_TRUE(rules.value().critMultiplier > game::domain::kPerMille);
}

TEST(config_combat_rejects_inverted_variance) {
    const std::string path = writeTempConfig("bad_combat.json", R"({
        "minVariance": 1200, "maxVariance": 800
    })");

    auto rules = loadCombatRules(path);
    ASSERT_TRUE(!rules.ok());
}

TEST(config_equipment_rules_cover_all_star_transitions) {
    const std::string dir = locateConfigDirectory();
    ASSERT_TRUE(!dir.empty());

    auto rules = loadEquipmentRules(dir + "/equipment.json");
    ASSERT_TRUE(rules.ok());
    ASSERT_EQ(rules.value().maxStar, 15);

    // 1→2 到 14→15 的规则必须齐全。
    for (int star = 1; star < rules.value().maxStar; ++star) {
        bool found = false;
        for (const auto& rule : rules.value().starUpgrades) {
            if (rule.fromStar == star) {
                found = true;
                break;
            }
        }
        ASSERT_TRUE(found);
    }

    // 星级倍率必须齐全。
    for (int star = 1; star <= rules.value().maxStar; ++star) {
        bool found = false;
        for (const auto& rule : rules.value().starMultipliers) {
            if (rule.star == star) {
                found = true;
                break;
            }
        }
        ASSERT_TRUE(found);
    }
}

TEST(config_war_rules_load) {
    const std::string dir = locateConfigDirectory();
    ASSERT_TRUE(!dir.empty());

    auto rules = loadWarRules(dir + "/war.json");
    ASSERT_TRUE(rules.ok());
    ASSERT_TRUE(rules.value().officeKing > rules.value().officeGeneral);
    ASSERT_TRUE(rules.value().officeGeneral > rules.value().officeCaptain);
    ASSERT_TRUE(rules.value().officeCaptain > rules.value().officeSoldier);
}

TEST(config_full_load_succeeds_and_validates) {
    const std::string dir = locateConfigDirectory();
    ASSERT_TRUE(!dir.empty());

    auto config = loadGameConfig(dir);
    ASSERT_TRUE(config.ok());

    std::string error;
    ASSERT_TRUE(validateConfig(config.value(), &error));
    ASSERT_TRUE(error.empty());
}

TEST(config_quests_load_all_types) {
    const std::string dir = locateConfigDirectory();
    ASSERT_TRUE(!dir.empty());

    auto machine = loadQuestTable(dir + "/quests.json");
    ASSERT_TRUE(machine.ok());
    ASSERT_TRUE(machine.value().size() > 0);

    // 5 种任务类型必须都出现在配置里（需求 3.5）。
    bool hasMain = false;
    bool hasSide = false;
    bool hasDaily = false;
    bool hasActivity = false;
    bool hasGuild = false;
    for (const auto& definition : machine.value().all()) {
        switch (definition.type) {
        case game::domain::QuestType::Main: hasMain = true; break;
        case game::domain::QuestType::Side: hasSide = true; break;
        case game::domain::QuestType::Daily: hasDaily = true; break;
        case game::domain::QuestType::Activity: hasActivity = true; break;
        case game::domain::QuestType::Guild: hasGuild = true; break;
        }
    }
    ASSERT_TRUE(hasMain);
    ASSERT_TRUE(hasSide);
    ASSERT_TRUE(hasDaily);
    ASSERT_TRUE(hasActivity);
    ASSERT_TRUE(hasGuild);
}

TEST(config_quests_reject_missing_objectives) {
    const std::string path = writeTempConfig("bad_quests.json", R"({
        "quests": [
            {"id":1,"name":"无目标","type":"main","requiredLevel":1}
        ]
    })");

    auto machine = loadQuestTable(path);
    ASSERT_TRUE(!machine.ok());
}

TEST(config_quests_reject_dangling_prerequisite) {
    const std::string path = writeTempConfig("dangling_prereq.json", R"({
        "quests": [
            {"id":1,"name":"甲","type":"main","requiredLevel":1,"prerequisite":99,
             "objectives":[{"kind":"kill_monster","target":1,"required":1}]}
        ]
    })");

    auto machine = loadQuestTable(path);
    ASSERT_TRUE(!machine.ok());
    ASSERT_TRUE(machine.error().message.find("99") != std::string::npos);
}

TEST(config_quests_reject_unknown_objective_kind) {
    const std::string path = writeTempConfig("bad_objective.json", R"({
        "quests": [
            {"id":1,"name":"甲","type":"main","requiredLevel":1,
             "objectives":[{"kind":"tame_dragon","target":1,"required":1}]}
        ]
    })");

    auto machine = loadQuestTable(path);
    ASSERT_TRUE(!machine.ok());
}

TEST(config_quests_reject_unknown_quest_type) {
    const std::string path = writeTempConfig("bad_quest_type.json", R"({
        "quests": [
            {"id":1,"name":"甲","type":"epic","requiredLevel":1,
             "objectives":[{"kind":"kill_monster","target":1,"required":1}]}
        ]
    })");

    auto machine = loadQuestTable(path);
    ASSERT_TRUE(!machine.ok());
}
