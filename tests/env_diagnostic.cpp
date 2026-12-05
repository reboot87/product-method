#include "env_diagnostic.hpp"

#if defined(_WIN32)
#include <windows.h>
// psapi: EnumProcessModules / GetModuleFileNameA
#include <psapi.h>
#endif

#include <cstring>
#include <string>
#include <vector>

namespace test {

namespace {

// 已知会影响测试稳定性的注入模块标识（子串匹配，忽略大小写）。
const char* const kSandboxMarkers[] = {
    "tsbx.dll",
    "sandbox",
};

bool containsIgnoreCase(const std::string& haystack, const char* needle) {
    const std::size_t needleLength = std::strlen(needle);
    if (needleLength == 0 || haystack.size() < needleLength) {
        return false;
    }
    for (std::size_t i = 0; i + needleLength <= haystack.size(); ++i) {
        std::size_t j = 0;
        while (j < needleLength) {
            char a = haystack[i + j];
            char b = needle[j];
            if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
            if (a != b) {
                break;
            }
            ++j;
        }
        if (j == needleLength) {
            return true;
        }
    }
    return false;
}

} // namespace

std::string detectSandboxInjection() {
#if defined(_WIN32)
    std::vector<HMODULE> modules(1024);
    DWORD needed = 0;
    if (!::EnumProcessModules(::GetCurrentProcess(), modules.data(),
                              static_cast<DWORD>(modules.size() * sizeof(HMODULE)),
                              &needed)) {
        return {};
    }
    const std::size_t count = static_cast<std::size_t>(needed) / sizeof(HMODULE);
    for (std::size_t i = 0; i < count; ++i) {
        char path[MAX_PATH] = {0};
        if (::GetModuleFileNameA(modules[i], path, MAX_PATH) == 0) {
            continue;
        }
        const std::string modulePath(path);
        for (const char* marker : kSandboxMarkers) {
            if (containsIgnoreCase(modulePath, marker)) {
                return modulePath;
            }
        }
    }
#endif
    return {};
}

std::string sandboxInjectionNotice() {
    const std::string modulePath = detectSandboxInjection();
    if (modulePath.empty()) {
        return {};
    }
    return std::string("[env] 检测到进程被注入 ") + modulePath +
           "。该注入 hook 了 Winsock 的 ConnectEx/mswsock 路径，"
           "在 socket 密集场景下可能偶发终止测试进程（表现为进程被杀，"
           "而非断言失败）。这是环境注入缺陷，不是本项目缺陷；"
           "CI 干净环境不受影响。";
}

} // namespace test
