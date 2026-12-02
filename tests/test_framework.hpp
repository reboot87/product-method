#pragma once

#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace test {

// 独立 stdio RPC helper 的路径：由 --stdio-helper=<path> 注入。
// 测试二进制不再 self-exec（ASan runtime 下 fork+exec 自身会假崩）。
inline std::string g_stdio_helper_path;

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> tests;
    return tests;
}

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) {
        registry().push_back({name, std::move(fn)});
    }
};

inline int run_all() {
    int passed = 0;
    int failed = 0;
    for (const auto& test : registry()) {
        // 进度标记：卡死/超时时能从输出确定停在哪个用例（ctest 捕获输出亦可见）。
        std::cerr << "[RUN] " << test.name << std::endl;
        try {
            test.fn();
            std::cout << "[PASS] " << test.name << '\n';
            ++passed;
        } catch (const std::exception& e) {
            std::cerr << "[FAIL] " << test.name << ": " << e.what() << '\n';
            ++failed;
        } catch (...) {
            std::cerr << "[FAIL] " << test.name << ": unknown exception\n";
            ++failed;
        }
    }
    std::cout << "---- " << passed << " passed, " << failed << " failed ----\n";
    return failed == 0 ? 0 : 1;
}

class AssertionError : public std::exception {
public:
    explicit AssertionError(std::string message) : message_(std::move(message)) {}
    const char* what() const noexcept override { return message_.c_str(); }

private:
    std::string message_;
};

template <class A, class B>
void check_equal(const A& actual, const B& expected,
                 const char* expr, const char* file, int line) {
    if (!(actual == expected)) {
        std::ostringstream oss;
        oss << file << ':' << line << "  " << expr
            << "  (expected " << expected << ", got " << actual << ')';
        throw AssertionError(oss.str());
    }
}

inline void check_true(bool condition, const char* expr, const char* file, int line) {
    if (!condition) {
        std::ostringstream oss;
        oss << file << ':' << line << "  " << expr << "  is false";
        throw AssertionError(oss.str());
    }
}

} // namespace test

#define TEST(name)                                                       \
    static void name();                                                  \
    static ::test::Registrar registrar_##name(#name, name);              \
    static void name()

#define ASSERT_EQ(actual, expected) \
    ::test::check_equal((actual), (expected), #actual " == " #expected, __FILE__, __LINE__)
#define ASSERT_TRUE(expr) ::test::check_true((expr), #expr, __FILE__, __LINE__)
