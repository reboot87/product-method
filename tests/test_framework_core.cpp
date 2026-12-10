#include "test_framework.hpp"

#include <stdexcept>
#include <string>

#include <cstdlib>
#include <csignal>

#include "framework/core/config.hpp"
#include "framework/core/result.hpp"
#include "framework/core/signals.hpp"
#include "framework/net/envelope.hpp"
#include "framework/serial/json.hpp"

TEST(json_parses_all_types) {
    auto parsed = fw::Json::parse(R"({"name":"产品","count":3,"ok":true,"items":[1,2],"extra":null})");
    ASSERT_TRUE(parsed.ok());
    ASSERT_EQ(parsed.value().at("name").as_string(), std::string("产品"));
    ASSERT_EQ(parsed.value().at("count").as_int(), 3);
    ASSERT_TRUE(parsed.value().at("ok").as_bool());
    ASSERT_EQ(parsed.value().at("items").as_array().size(), std::size_t(2));
    ASSERT_TRUE(parsed.value().at("extra").is_null());
}

TEST(json_handles_escapes_and_unicode) {
    auto parsed = fw::Json::parse(R"({"text":"line1\nline2\t\"引号\"","emoji":"\u4e2d\u6587"})");
    ASSERT_TRUE(parsed.ok());
    ASSERT_EQ(parsed.value().at("text").as_string(), std::string("line1\nline2\t\"引号\""));
    ASSERT_EQ(parsed.value().at("emoji").as_string(), std::string("中文"));
}

TEST(json_rejects_malformed_input) {
    ASSERT_TRUE(!fw::Json::parse("{bad json}").ok());
    ASSERT_TRUE(!fw::Json::parse(R"({"a":1,)").ok());
}

TEST(json_roundtrip) {
    fw::Json obj;
    obj["id"] = static_cast<std::uint64_t>(42);
    obj["title"] = "往返测试";
    obj["tags"] = fw::Json::Array{fw::Json("a"), fw::Json("b")};
    const auto text = obj.dump();
    auto parsed = fw::Json::parse(text);
    ASSERT_TRUE(parsed.ok());
    ASSERT_EQ(parsed.value().at("id").as_uint(), 42u);
    ASSERT_EQ(parsed.value().at("title").as_string(), std::string("往返测试"));
}

TEST(envelope_success_and_failure) {
    fw::Json data;
    data["value"] = 7;
    const auto ok = fw::ApiEnvelope::success(data);
    ASSERT_TRUE(ok.ok());
    ASSERT_EQ(ok.code, 0);

    const auto fail = fw::ApiEnvelope::failure(fw::ErrorCode::NotFound, "not found");
    ASSERT_TRUE(!fail.ok());
    ASSERT_EQ(fail.code, static_cast<int>(fw::ErrorCode::NotFound));

    auto parsed = fw::ApiEnvelope::parse(fw::Json::parse(ok.to_json().dump()).value());
    ASSERT_TRUE(parsed.ok());
    ASSERT_EQ(parsed.value().data.at("value").as_int(), 7);
}

TEST(result_void_and_value) {
    fw::Result<int> value{42};
    ASSERT_TRUE(value.ok());
    ASSERT_EQ(value.value(), 42);

    fw::Result<int> failed{fw::make_error(fw::ErrorCode::InvalidArgument, "bad")};
    ASSERT_TRUE(!failed.ok());
    ASSERT_EQ(failed.error().message, std::string("bad"));

    fw::Result<void> ok;
    ASSERT_TRUE(ok.ok());
}

namespace {
void setTestEnv(const char* name, const char* value) {
#ifdef _WIN32
    // Windows CRT 缓存环境块，SetEnvironmentVariableA 不会反映到 std::getenv。
    if (value == nullptr) {
        _putenv_s(name, "");
    } else {
        _putenv_s(name, value);
    }
#else
    if (value == nullptr) {
        unsetenv(name);
    } else {
        setenv(name, value, 1);
    }
#endif
}
} // namespace

TEST(config_env_reads_explicit_keys_containing_underscores) {
    // 回归：APP_ 反推默认把 '_' 当 '.'，键名自带下划线时必须显式注册。
    const char* name = "APP_SERVER_GAME_LISTEN_ENDPOINT";
    setTestEnv(name, "tcp://0.0.0.0:19090");

    fw::Config config;
    config.load_environment({"server.game_listen_endpoint"});
    ASSERT_EQ(config.get("server.game_listen_endpoint"),
              std::string("tcp://0.0.0.0:19090"));

    setTestEnv(name, nullptr);
}

TEST(ignore_sigpipe_is_idempotent) {
    // 统一工具必须幂等：多次调用（入口 + 库级兜底）不能相互破坏。
    fw::ignore_sigpipe();
    fw::ignore_sigpipe();
#ifndef _WIN32
    // 验证信号确实处于忽略状态；若被改回 SIG_DFL，向断开 socket 写会杀进程。
    void* previous = reinterpret_cast<void*>(std::signal(SIGPIPE, SIG_IGN));
    ASSERT_TRUE(previous == SIG_IGN || previous == reinterpret_cast<void*>(SIG_IGN));
#endif
}
