# macOS Clang 工具链：部署目标与 libc++ 标准库
set(CMAKE_SYSTEM_NAME Darwin)
set(CMAKE_CXX_COMPILER clang++)

if(NOT DEFINED MACOSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "macOS minimum version")
endif()

set(CMAKE_CXX_FLAGS_INIT "-stdlib=libc++")
