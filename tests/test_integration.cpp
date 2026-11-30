#include "test_framework.hpp"

#include <filesystem>

#include "app/application/use_case.hpp"
#include "app/infrastructure/auth.hpp"
#include "app/infrastructure/file_repository.hpp"
#include "app/infrastructure/http_server.hpp"
#include "app/infrastructure/router.hpp"

TEST(integration_repository_swap_keeps_usecases_unchanged) {
    const std::string path = "data/test-tasks.tsv";
    std::filesystem::remove(path);
    std::filesystem::create_directories("data");

    {
        app::infrastructure::FileTaskRepository repo(path);
        app::application::TaskUseCases use_cases(repo);
        ASSERT_TRUE(use_cases.create_task({"持久化任务"}).ok());
    }

    // 重新打开，数据应该还在
    app::infrastructure::FileTaskRepository repo(path);
    app::application::TaskUseCases use_cases(repo);
    auto listed = use_cases.list_tasks();
    ASSERT_TRUE(listed.ok());
    ASSERT_EQ(listed.value().items.size(), std::size_t(1));
    ASSERT_EQ(listed.value().items[0].title, std::string("持久化任务"));

    std::filesystem::remove(path);
}

TEST(integration_router_matches_params) {
    app::infrastructure::Router router;
    router.add("GET", "/api/tasks/{id}", [](const app::infrastructure::RouteContext& ctx) {
        return app::infrastructure::HttpResponse::json(200, ctx.params.at("id"));
    });

    app::infrastructure::HttpRequest request;
    request.method = "GET";
    request.path = "/api/tasks/42";
    const auto response = router.dispatch(request);
    ASSERT_EQ(response.status, 200);
    ASSERT_EQ(response.body, std::string("42"));
}

TEST(integration_bearer_auth) {
    app::infrastructure::BearerAuth auth("secret");
    app::infrastructure::HttpRequest request;
    request.headers["authorization"] = "Bearer secret";
    ASSERT_TRUE(auth.check(request));
    request.headers["authorization"] = "Bearer wrong";
    ASSERT_TRUE(!auth.check(request));
}
