# 游戏依赖接入：SDL2 与 SQLite。
#
# 决策依据（技术方案第 1 条）：
#   * SDL2：Windows 用 vendor 化锁定版本（MinGW + MSVC 两个官方包），
#     Linux/macOS 用系统包；三平台 CI 都必须构建并运行客户端，
#     不接受「拿不到就退化 DirectX」或「仅在本地可用」。
#   * SQLite：使用 vendor 的 amalgamation 源码，三平台行为完全一致，
#     不受系统包版本差异影响。
#
# 契约：**依赖缺失一律构建失败**，给出明确的缺失项与安装方式，
# 绝不静默降级或跳过——缺依赖的「绿色构建」比红色构建危险得多。

# ----------------------------------------------------------------------
# SQLite
# ----------------------------------------------------------------------
# 产出目标 fw_sqlite：静态库 + 头文件。
#
# amalgamation 是单个 sqlite3.c，必须以 **C** 编译：
# SQLite 内部使用了名为 new 的宏（C++ 的 new 运算符），
# 用 C++ 编译会与宏冲突导致大量编译错误。
function(add_vendor_sqlite target)
    set(sqlite_dir "${CMAKE_SOURCE_DIR}/third_party/vendor/sqlite-amalgamation-3450200")
    set(sqlite_src "${sqlite_dir}/sqlite3.c")
    set(sqlite_hdr "${sqlite_dir}/sqlite3.h")

    if(NOT EXISTS "${sqlite_src}" OR NOT EXISTS "${sqlite_hdr}")
        message(FATAL_ERROR
            "SQLite 源码未就绪：缺少 ${sqlite_src}\n"
            "请先运行：bash tools/prepare_vendor.sh")
    endif()

    add_library(${target} STATIC "${sqlite_src}")
    target_include_directories(${target} PUBLIC "${sqlite_dir}")

    # THREADSAFE=1：多线程连接各自使用独立状态。
    # ENABLE_COLUMN_METADATA：让 sqlite3_column_metadata 可用。
    # SQLITE_ENABLE_FTS5：启用全文检索，为后续社交/聊天搜索预留。
    # SQLITE_OMIT_LOAD_EXTENSION：禁用动态扩展加载，缩小攻击面。
    target_compile_definitions(${target} PUBLIC
        SQLITE_THREADSAFE=1
        SQLITE_ENABLE_COLUMN_METADATA=1
        SQLITE_ENABLE_FTS5=1
        SQLITE_OMIT_LOAD_EXTENSION=1
        SQLITE_DQS=0
        SQLITE_DEFAULT_FOREIGN_KEYS=1
        SQLITE_ENABLE_COLUMN_METADATA=1)

    # SQLite 源码本身带有大量未使用参数与符号转换告警，
    # 第三方代码不适用本项目的告警标准。
    if(MSVC)
        target_compile_options(${target} PRIVATE /W0)
    else()
        target_compile_options(${target} PRIVATE -w)
    endif()

    set_target_properties(${target} PROPERTIES
        POSITION_INDEPENDENT_CODE ON
        C_STANDARD 99)
endfunction()

# ----------------------------------------------------------------------
# SDL2
# ----------------------------------------------------------------------
# 产出目标 fw_sdl2：导入库/静态库 + 头文件。
#
# Windows：优先用 vendor 化归档（版本锁定、哈希校验），
#          MinGW 与 MSVC 两套库分别对应各自的工具链。
# Linux/macOS：用系统包（apt / brew）。
#
# 缺失时 FATAL_ERROR，明确告知安装方式。
function(find_or_vendor_sdl2 target)
    set(sdl_root "${CMAKE_SOURCE_DIR}/third_party/vendor/SDL2-2.30.12")

    if(WIN32)
        if(MSVC)
            # MSVC：使用 VC 官方包（扁平 include/ 布局 + lib/x64 导入库）。
            set(sdl_include_dir "${sdl_root}/include")
            set(sdl_lib_dir "${sdl_root}/lib/x64")
        else()
            # MinGW：使用 mingw 官方包（include/SDL2/ 布局 + 工具链前缀 lib）。
            # 必须用本包自己的头文件，不能混用 VC 包的头文件：
            # 两个包的 SDL_config.h 与平台宏可能不一致，混用会在运行时出问题。
            set(sdl_include_dir "${sdl_root}/x86_64-w64-mingw32/include/SDL2")
            set(sdl_lib_dir "${sdl_root}/x86_64-w64-mingw32/lib")
        endif()

        if(NOT EXISTS "${sdl_include_dir}/SDL.h")
            message(FATAL_ERROR
                "SDL2 头文件未就绪：缺少 ${sdl_include_dir}/SDL.h\n"
                "请先运行：bash tools/prepare_vendor.sh")
        endif()
        if(NOT EXISTS "${sdl_lib_dir}")
            message(FATAL_ERROR
                "SDL2 库目录缺失：${sdl_lib_dir}\n"
                "请先运行：bash tools/prepare_vendor.sh")
        endif()

        add_library(${target} INTERFACE)
        target_include_directories(${target} INTERFACE "${sdl_include_dir}")
        target_link_directories(${target} INTERFACE "${sdl_lib_dir}")

        target_link_libraries(${target} INTERFACE SDL2 SDL2main)

        # SDL2 静态库需要链接 Windows 媒体与输入库。
        if(NOT MSVC)
            target_link_libraries(${target} INTERFACE
                mingw32 winmm imm32 version setupapi ole32 oleaut32 uuid)
        endif()
        message(STATUS "[${PROJECT_NAME}] SDL2: vendor 化版本（${sdl_lib_dir}）")
        return()
    endif()
    # Linux / macOS：系统包。
    # 优先用 CMake 自带的 FindSDL2（较新 CMake 提供）。
    find_package(SDL2 QUIET)
    if(SDL2_FOUND)
        add_library(${target} INTERFACE)
        if(TARGET SDL2::SDL2)
            target_link_libraries(${target} INTERFACE SDL2::SDL2)
        else()
            target_include_directories(${target} INTERFACE ${SDL2_INCLUDE_DIRS})
            target_link_libraries(${target} INTERFACE ${SDL2_LIBRARIES})
        endif()
        message(STATUS "[${PROJECT_NAME}] SDL2: 系统包（FindSDL2）")
        return()
    endif()

    # 回退一：pkg-config。brew 的 sdl2 与 Ubuntu 的 libsdl2-dev 都提供
    # .pc 文件，pkg-config 能正确处理各自的安装前缀差异
    # （brew 前缀不是 /usr，find_library 找不到）。
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        include(FindPkgConfig)
        pkg_check_modules(SDL2_PC QUIET sdl2)
        if(SDL2_PC_FOUND)
            add_library(${target} INTERFACE)
            target_include_directories(${target} INTERFACE ${SDL2_PC_INCLUDE_DIRS})
            target_link_directories(${target} INTERFACE ${SDL2_PC_LIBRARY_DIRS})
            target_link_libraries(${target} INTERFACE ${SDL2_PC_LIBRARIES})
            message(STATUS "[${PROJECT_NAME}] SDL2: 系统包（pkg-config）")
            return()
        endif()
    endif()

    # 回退二：手工查找。覆盖标准系统路径
    # （Ubuntu: /usr/include/SDL2 + /usr/lib/x86_64-linux-gnu）。
    find_path(SDL2_INCLUDE_DIR SDL.h PATH_SUFFIXES SDL2)
    find_library(SDL2_LIBRARY NAMES SDL2)
    if(NOT SDL2_INCLUDE_DIR OR NOT SDL2_LIBRARY)
        if(APPLE)
            set(hint "brew install sdl2")
        else()
            set(hint "apt-get install libsdl2-dev")
        endif()
        message(FATAL_ERROR
            "未找到 SDL2。请安装后重试：${hint}\n"
            "（技术方案要求三平台都必须构建客户端，不接受缺失即降级）")
    endif()

    add_library(${target} INTERFACE)
    target_include_directories(${target} INTERFACE ${SDL2_INCLUDE_DIR})
    target_link_libraries(${target} INTERFACE ${SDL2_LIBRARY})
    message(STATUS "[${PROJECT_NAME}] SDL2: 系统包（${SDL2_LIBRARY}）")
endfunction()

# ----------------------------------------------------------------------
# SDL2_ttf / SDL2_mixer
# ----------------------------------------------------------------------
# 与 SDL2 本体同策略：Windows 用官方 vendor 包锁定版本，
# Linux/macOS 用系统包；缺失即 FATAL_ERROR，不允许「没有字体/音频就静默降级」。
function(find_or_vendor_sdl2_ttf target)
    set(root "${CMAKE_SOURCE_DIR}/third_party/vendor/SDL2_ttf-2.24.0")
    if(WIN32)
        if(MSVC)
            set(include_dir "${root}/include")
            set(lib_dir "${root}/lib/x64")
            set(lib_name SDL2_ttf)
        else()
            set(include_dir "${root}/x86_64-w64-mingw32/include/SDL2")
            set(lib_dir "${root}/x86_64-w64-mingw32/lib")
            set(lib_name SDL2_ttf)
        endif()
        if(NOT EXISTS "${include_dir}/SDL_ttf.h" OR NOT EXISTS "${lib_dir}")
            message(FATAL_ERROR
                "SDL2_ttf 未就绪，请运行：bash tools/prepare_vendor.sh")
        endif()
        add_library(${target} INTERFACE)
        target_include_directories(${target} INTERFACE "${include_dir}")
        target_link_directories(${target} INTERFACE "${lib_dir}")
        target_link_libraries(${target} INTERFACE ${lib_name} fw_sdl2)
        message(STATUS "[${PROJECT_NAME}] SDL2_ttf: vendor 化版本（${lib_dir}）")
        return()
    endif()

    find_package(SDL2_ttf QUIET)
    if(SDL2_ttf_FOUND)
        add_library(${target} INTERFACE)
        if(TARGET SDL2_ttf::SDL2_ttf)
            target_link_libraries(${target} INTERFACE SDL2_ttf::SDL2_ttf)
        else()
            target_include_directories(${target} INTERFACE ${SDL2_TTF_INCLUDE_DIRS})
            target_link_libraries(${target} INTERFACE ${SDL2_TTF_LIBRARIES})
        endif()
        message(STATUS "[${PROJECT_NAME}] SDL2_ttf: 系统包（FindSDL2_ttf）")
        return()
    endif()

    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        include(FindPkgConfig)
        pkg_check_modules(SDL2_TTF_PC QUIET SDL2_ttf)
        if(SDL2_TTF_PC_FOUND)
            add_library(${target} INTERFACE)
            target_include_directories(${target} INTERFACE ${SDL2_TTF_PC_INCLUDE_DIRS})
            target_link_directories(${target} INTERFACE ${SDL2_TTF_PC_LIBRARY_DIRS})
            target_link_libraries(${target} INTERFACE ${SDL2_TTF_PC_LIBRARIES})
            message(STATUS "[${PROJECT_NAME}] SDL2_ttf: 系统包（pkg-config）")
            return()
        endif()
    endif()

    find_path(SDL2_TTF_INCLUDE_DIR SDL_ttf.h PATH_SUFFIXES SDL2)
    find_library(SDL2_TTF_LIBRARY NAMES SDL2_ttf)
    if(NOT SDL2_TTF_INCLUDE_DIR OR NOT SDL2_TTF_LIBRARY)
        if(APPLE)
            set(hint "brew install sdl2_ttf")
        else()
            set(hint "apt-get install libsdl2-ttf-dev")
        endif()
        message(FATAL_ERROR "未找到 SDL2_ttf。请安装后重试：${hint}")
    endif()
    add_library(${target} INTERFACE)
    target_include_directories(${target} INTERFACE ${SDL2_TTF_INCLUDE_DIR})
    target_link_libraries(${target} INTERFACE ${SDL2_TTF_LIBRARY})
    message(STATUS "[${PROJECT_NAME}] SDL2_ttf: 系统包（${SDL2_TTF_LIBRARY}）")
endfunction()

function(find_or_vendor_sdl2_mixer target)
    set(root "${CMAKE_SOURCE_DIR}/third_party/vendor/SDL2_mixer-2.8.0")
    if(WIN32)
        if(MSVC)
            set(include_dir "${root}/include")
            set(lib_dir "${root}/lib/x64")
        else()
            set(include_dir "${root}/x86_64-w64-mingw32/include/SDL2")
            set(lib_dir "${root}/x86_64-w64-mingw32/lib")
        endif()
        if(NOT EXISTS "${include_dir}/SDL_mixer.h" OR NOT EXISTS "${lib_dir}")
            message(FATAL_ERROR
                "SDL2_mixer 未就绪，请运行：bash tools/prepare_vendor.sh")
        endif()
        add_library(${target} INTERFACE)
        target_include_directories(${target} INTERFACE "${include_dir}")
        target_link_directories(${target} INTERFACE "${lib_dir}")
        target_link_libraries(${target} INTERFACE SDL2_mixer fw_sdl2)
        message(STATUS "[${PROJECT_NAME}] SDL2_mixer: vendor 化版本（${lib_dir}）")
        return()
    endif()

    find_package(SDL2_mixer QUIET)
    if(SDL2_mixer_FOUND)
        add_library(${target} INTERFACE)
        if(TARGET SDL2_mixer::SDL2_mixer)
            target_link_libraries(${target} INTERFACE SDL2_mixer::SDL2_mixer)
        else()
            target_include_directories(${target} INTERFACE ${SDL2_MIXER_INCLUDE_DIRS})
            target_link_libraries(${target} INTERFACE ${SDL2_MIXER_LIBRARIES})
        endif()
        message(STATUS "[${PROJECT_NAME}] SDL2_mixer: 系统包（FindSDL2_mixer）")
        return()
    endif()

    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        include(FindPkgConfig)
        pkg_check_modules(SDL2_MIXER_PC QUIET SDL2_mixer)
        if(SDL2_MIXER_PC_FOUND)
            add_library(${target} INTERFACE)
            target_include_directories(${target} INTERFACE ${SDL2_MIXER_PC_INCLUDE_DIRS})
            target_link_directories(${target} INTERFACE ${SDL2_MIXER_PC_LIBRARY_DIRS})
            target_link_libraries(${target} INTERFACE ${SDL2_MIXER_PC_LIBRARIES})
            message(STATUS "[${PROJECT_NAME}] SDL2_mixer: 系统包（pkg-config）")
            return()
        endif()
    endif()

    find_path(SDL2_MIXER_INCLUDE_DIR SDL_mixer.h PATH_SUFFIXES SDL2)
    find_library(SDL2_MIXER_LIBRARY NAMES SDL2_mixer)
    if(NOT SDL2_MIXER_INCLUDE_DIR OR NOT SDL2_MIXER_LIBRARY)
        if(APPLE)
            set(hint "brew install sdl2_mixer")
        else()
            set(hint "apt-get install libsdl2-mixer-dev")
        endif()
        message(FATAL_ERROR "未找到 SDL2_mixer。请安装后重试：${hint}")
    endif()
    add_library(${target} INTERFACE)
    target_include_directories(${target} INTERFACE ${SDL2_MIXER_INCLUDE_DIR})
    target_link_libraries(${target} INTERFACE ${SDL2_MIXER_LIBRARY})
    message(STATUS "[${PROJECT_NAME}] SDL2_mixer: 系统包（${SDL2_MIXER_LIBRARY}）")
endfunction()

# ----------------------------------------------------------------------
# Windows 运行时 DLL 部署
# ----------------------------------------------------------------------
# SDL2 官方包提供的是动态库：可执行文件启动时找不到 SDL2.dll 会直接
# 静默退出（Windows 加载器在进入 main 之前失败，无任何错误输出）。
# 因此必须把 DLL 复制到可执行文件同目录，否则「测试通过」只是因为
# 开发机 PATH 里恰好有它，而部署到别的机器就会崩溃。
function(deploy_sdl2_runtime target)
    if(NOT WIN32)
        return()
    endif()

    if(MSVC)
        set(dll_sources
            "${CMAKE_SOURCE_DIR}/third_party/vendor/SDL2-2.30.12/lib/x64/SDL2.dll"
            "${CMAKE_SOURCE_DIR}/third_party/vendor/SDL2_ttf-2.24.0/lib/x64/SDL2_ttf.dll"
            "${CMAKE_SOURCE_DIR}/third_party/vendor/SDL2_mixer-2.8.0/lib/x64/SDL2_mixer.dll")
    else()
        set(dll_sources
            "${CMAKE_SOURCE_DIR}/third_party/vendor/SDL2-2.30.12/x86_64-w64-mingw32/bin/SDL2.dll"
            "${CMAKE_SOURCE_DIR}/third_party/vendor/SDL2_ttf-2.24.0/x86_64-w64-mingw32/bin/SDL2_ttf.dll"
            "${CMAKE_SOURCE_DIR}/third_party/vendor/SDL2_mixer-2.8.0/x86_64-w64-mingw32/bin/SDL2_mixer.dll")
    endif()

    foreach(dll_source IN LISTS dll_sources)
        if(NOT EXISTS "${dll_source}")
            message(FATAL_ERROR
                "SDL2 运行时 DLL 缺失：${dll_source}\n"
                "程序将无法启动。请运行：bash tools/prepare_vendor.sh")
        endif()
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${dll_source}" "$<TARGET_FILE_DIR:${target}>"
            COMMENT "部署 SDL 运行时 DLL 到 $<TARGET_FILE_DIR:${target}>")
    endforeach()
endfunction()
