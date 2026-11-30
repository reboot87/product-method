#include "test_framework.hpp"

#include "app/application/use_case.hpp"
#include "app/infrastructure/memory_repository.hpp"

TEST(usecase_create_and_list) {
    app::infrastructure::InMemoryTaskRepository repo;
    app::application::TaskUseCases use_cases(repo);

    auto created = use_cases.create_task({"实现登录"});
    ASSERT_TRUE(created.ok());
    ASSERT_EQ(created.value().id, 1u);
    ASSERT_EQ(created.value().status, std::string("todo"));

    auto listed = use_cases.list_tasks();
    ASSERT_TRUE(listed.ok());
    ASSERT_EQ(listed.value().items.size(), std::size_t(1));
}

TEST(usecase_complete_task) {
    app::infrastructure::InMemoryTaskRepository repo;
    app::application::TaskUseCases use_cases(repo);

    auto created = use_cases.create_task({"修复缺陷"});
    ASSERT_TRUE(created.ok());

    auto done = use_cases.complete_task(created.value().id);
    ASSERT_TRUE(done.ok());
    ASSERT_EQ(done.value().status, std::string("done"));
}

TEST(usecase_complete_missing_task) {
    app::infrastructure::InMemoryTaskRepository repo;
    app::application::TaskUseCases use_cases(repo);

    auto done = use_cases.complete_task(999);
    ASSERT_TRUE(!done.ok());
    ASSERT_TRUE(done.error().code == app::shared::ErrorCode::NotFound);
}
