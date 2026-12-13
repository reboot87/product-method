// 服务端权威移动推进测试。
//
// 守护"点地移动必须看得到走路过程"这一行为：
//   * 目标点不会在收到请求时一步到位；
//   * 位置按 tick 产生连续中间点；
//   * 到达后停止推进；
//   * 顺序稳定（确定性），可复现。

#include <cstdint>
#include <vector>

#include "game/server/movement_system.hpp"

#include "test_framework.hpp"

using namespace game::server;

TEST(movement_advances_in_steps_not_teleport) {
    MovementSystem system(10.0, 10);  // 10 单位/秒，10 tick/s => 每帧 1 单位。
    system.place(1, 0.0, 0.0);
    ASSERT_TRUE(system.set_target(1, 5.0, 0.0));

    const auto start = system.find(1);
    ASSERT_TRUE(start.has_value());
    ASSERT_EQ(start->x, 0.0);

    const std::vector<MovementStep> first = system.advance();
    ASSERT_EQ(first.size(), 1u);
    ASSERT_TRUE(first[0].x > 0.0);
    ASSERT_TRUE(first[0].x < 5.0);
    ASSERT_TRUE(!first[0].arrived);

    // 连续推进：每帧都在前进，且没有一步跨到终点。
    double previous = first[0].x;
    int frames = 0;
    bool arrived = false;
    while (frames < 20 && !arrived) {
        const auto steps = system.advance();
        ASSERT_EQ(steps.size(), 1u);
        ASSERT_TRUE(steps[0].x >= previous);
        ASSERT_TRUE(steps[0].x <= 5.0);
        previous = steps[0].x;
        arrived = steps[0].arrived;
        ++frames;
    }
    ASSERT_TRUE(arrived);
    ASSERT_TRUE(frames >= 3);  // 至少三帧才到达，不是瞬移。
    ASSERT_EQ(system.find(1)->x, 5.0);
    ASSERT_TRUE(!system.find(1)->moving);
}

TEST(movement_stops_after_arrival) {
    MovementSystem system(10.0, 10);
    system.place(2, 0.0, 0.0);
    ASSERT_TRUE(system.set_target(2, 2.0, 0.0));
    for (int i = 0; i < 5; ++i) {
        (void)system.advance();
    }
    ASSERT_TRUE(system.advance().empty());
}

TEST(movement_rejects_untracked_and_same_target) {
    MovementSystem system;
    ASSERT_TRUE(!system.set_target(99, 1.0, 1.0));
    system.place(3, 4.0, 5.0);
    ASSERT_TRUE(!system.set_target(3, 4.0, 5.0));
    ASSERT_TRUE(!system.find(3)->moving);
}

TEST(movement_uses_diagonal_distance) {
    MovementSystem system(10.0, 10);  // 每帧 1 单位。
    system.place(4, 0.0, 0.0);
    ASSERT_TRUE(system.set_target(4, 3.0, 4.0));  // 距离 5。
    (void)system.advance();  // 推进一帧。
    const auto state = system.find(4);
    ASSERT_TRUE(state.has_value());
    ASSERT_TRUE(state->x > 0.0);
    ASSERT_TRUE(state->y > 0.0);
    // 对角线按欧氏距离推进：两轴分量都小于满步长 1。
    ASSERT_TRUE(state->x < 1.0);
    ASSERT_TRUE(state->y < 1.0);
}

TEST(movement_order_is_stable) {
    MovementSystem system(10.0, 10);
    system.place(30, 0.0, 0.0);
    system.place(10, 0.0, 0.0);
    system.place(20, 0.0, 0.0);
    (void)system.set_target(30, 5.0, 0.0);
    (void)system.set_target(10, 5.0, 0.0);
    (void)system.set_target(20, 5.0, 0.0);
    const auto steps = system.advance();
    ASSERT_EQ(steps.size(), 3u);
    ASSERT_EQ(steps[0].entity_id, 10u);
    ASSERT_EQ(steps[1].entity_id, 20u);
    ASSERT_EQ(steps[2].entity_id, 30u);
}

TEST(movement_place_clears_inflight_target) {
    MovementSystem system(10.0, 10);
    system.place(5, 0.0, 0.0);
    ASSERT_TRUE(system.set_target(5, 10.0, 0.0));
    (void)system.advance();
    system.place(5, 50.0, 50.0);
    ASSERT_TRUE(!system.find(5)->moving);
    ASSERT_TRUE(system.advance().empty());
}

TEST(movement_follows_waypoints_in_order) {
    MovementSystem system(10.0, 10);  // 每帧 1 单位。
    system.place(1, 0.0, 0.0);
    const std::vector<Waypoint> path = {
        {0.0, 0.0}, {3.0, 0.0}, {3.0, 3.0}, {6.0, 3.0},
    };
    ASSERT_TRUE(system.set_path(1, path));

    bool saw_corner = false;
    bool arrived = false;
    for (int frame = 0; frame < 30 && !arrived; ++frame) {
        const auto steps = system.advance();
        if (steps.empty()) continue;
        const auto state = system.find(1);
        // 路径拐角：(3,0) 必须先走到，不能直接斜穿到 (6,3)。
        if (state->x <= 3.01 && state->y >= 2.99) saw_corner = true;
        arrived = steps[0].arrived;
    }
    ASSERT_TRUE(saw_corner);
    ASSERT_TRUE(arrived);
    ASSERT_EQ(system.find(1)->x, 6.0);
    ASSERT_EQ(system.find(1)->y, 3.0);
    ASSERT_TRUE(!system.find(1)->moving);
}

TEST(movement_path_rejects_empty_and_untracked) {
    MovementSystem system;
    ASSERT_TRUE(!system.set_path(99, {{1.0, 1.0}}));
    system.place(1, 0.0, 0.0);
    ASSERT_TRUE(!system.set_path(1, {}));
    ASSERT_TRUE(!system.set_path(1, {{0.0, 0.0}}));
    ASSERT_TRUE(!system.find(1)->moving);
}

TEST(movement_replaced_path_discards_old_waypoints) {
    MovementSystem system(10.0, 10);
    system.place(1, 0.0, 0.0);
    ASSERT_TRUE(system.set_path(1, {{5.0, 5.0}, {10.0, 10.0}}));
    ASSERT_TRUE(system.set_path(1, {{2.0, 0.0}}));
    int frames = 0;
    for (; frames < 10 && system.find(1)->moving; ++frames) {
        (void)system.advance();
    }
    ASSERT_EQ(system.find(1)->x, 2.0);
    ASSERT_EQ(system.find(1)->y, 0.0);
}
