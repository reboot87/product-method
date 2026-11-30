#include "framework/core/platform.hpp"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

namespace fw {

void init_console_utf8() {
#ifdef _WIN32
    SetConsoleCP(CP_UTF8);
    SetConsoleOutputCP(CP_UTF8);
#endif
}

std::vector<std::string> command_line_args(int argc, char** argv) {
#ifdef _WIN32
    int wide_argc = 0;
    LPWSTR* wide_argv = CommandLineToArgvW(GetCommandLineW(), &wide_argc);
    if (wide_argv == nullptr) return std::vector<std::string>(argv, argv + argc);

    std::vector<std::string> result;
    result.reserve(static_cast<std::size_t>(wide_argc));
    for (int i = 0; i < wide_argc; ++i) {
        const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide_argv[i], -1,
                                              nullptr, 0, nullptr, nullptr);
        std::string arg(static_cast<std::size_t>(bytes > 0 ? bytes - 1 : 0), '\0');
        if (bytes > 1) {
            WideCharToMultiByte(CP_UTF8, 0, wide_argv[i], -1, arg.data(), bytes, nullptr, nullptr);
            arg.resize(static_cast<std::size_t>(bytes - 1));
        }
        result.push_back(std::move(arg));
    }
    LocalFree(wide_argv);
    return result;
#else
    return std::vector<std::string>(argv, argv + argc);
#endif
}

} // namespace fw
