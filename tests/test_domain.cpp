#include "test_framework.hpp"

#include "app/domain/domain_service.hpp"
#include "app/domain/entity.hpp"
#include "app/infrastructure/memory_repository.hpp"

TEST(domain_rejects_empty_title) {
    auto result = app::domain::Task::create(app::domain::TaskId{1}, "");
    ASSERT_TRUE(!result.ok());
    ASSERT_TRUE(result.error().code == app::shared::ErrorCode::InvalidArgument);
}

TEST(domain_creates_valid_task) {
    auto result = app::domain::Task::create(app::domain::TaskId{7}, "写设计文档");
    ASSERT_TRUE(result.ok());
    ASSERT_EQ(result.value().id().value, 7u);
    ASSERT_EQ(result.value().title(), std::string("写设计文档"));
    ASSERT_EQ(std::string(app::domain::status_name(result.value().status())), std::string("todo"));
}

TEST(domain_service_rejects_duplicate_title) {
    app::infrastructure::InMemoryTaskRepository repo;
    auto first = app::domain::Task::create(app::domain::TaskId{1}, "晨会");
    ASSERT_TRUE(first.ok());
    ASSERT_TRUE(repo.save(first.value()).ok());

    app::domain::TaskDomainService service(repo);
    auto duplicate = service.create_unique(app::domain::TaskId{2}, "晨会");
    ASSERT_TRUE(!duplicate.ok());
    ASSERT_TRUE(duplicate.error().code == app::shared::ErrorCode::AlreadyExists);
}
