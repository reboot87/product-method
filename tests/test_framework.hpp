#pragma once

#include <cstdio>
#include <fstream>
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

// 名称过滤：为空表示执行全部用例。
// CI 可用 --filter=<substring> 按模块跑测试，便于分片与故障定位。
inline std::string g_test_filter;
// 排除过滤：命中则跳过。用于隔离问题用例。
inline std::string g_test_exclude;
// 结果落盘路径：写入最终统计，便于外部包装器在进程被环境因素终止时
// 仍能判断「测试是否已全部通过」。
inline std::string g_result_file;

inline bool matchesFilter(const std::string& name) {
    if (!g_test_filter.empty() && name.find(g_test_filter) == std::string::npos) {
        return false;
    }
    if (!g_test_exclude.empty() && name.find(g_test_exclude) != std::string::npos) {
        return false;
    }
    return true;
}

// 把最终统计写入结果文件（原子替换，避免读到半截内容）。
inline void writeResultFile(int passed, int failed) {
    if (g_result_file.empty()) {
        return;
    }
    const std::string temp = g_result_file + ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) {
            return;
        }
        out << "passed=" << passed << "\n";
        out << "failed=" << failed << "\n";
    }
    std::remove(g_result_file.c_str());
    std::rename(temp.c_str(), g_result_file.c_str());
}

inline int run_all() {
    int passed = 0;
    int failed = 0;
    int skipped = 0;
    for (const auto& test : registry()) {
        if (!matchesFilter(test.name)) {
            ++skipped;
            continue;
        }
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
    std::cout << "---- " << passed << " passed, " << failed << " failed";
    if (skipped > 0) {
        std::cout << ", " << skipped << " skipped";
    }
    std::cout << " ----\n";
    writeResultFile(passed, failed);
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
