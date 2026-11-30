option(ENABLE_SANITIZERS "Enable AddressSanitizer + UndefinedBehaviorSanitizer" OFF)

# ASan/UBSan 在部分 Windows MinGW 发行版上缺少运行库（-lasan / -lubsan）。
# 这种情况下自动降级为关闭，保证工程在任意环境都能编译通过。
function(apply_sanitizers target)
  if(NOT ENABLE_SANITIZERS OR MSVC)
    return()
  endif()

  if(NOT DEFINED SANITIZERS_AVAILABLE)
    include(CheckCXXSourceCompiles)
    set(CMAKE_REQUIRED_LINK_OPTIONS -fsanitize=address,undefined)
    check_cxx_source_compiles("int main() { return 0; }" SANITIZERS_LINK_OK)
    unset(CMAKE_REQUIRED_LINK_OPTIONS)

    if(SANITIZERS_LINK_OK)
      set(SANITIZERS_AVAILABLE TRUE CACHE INTERNAL "sanitizer link check")
    else()
      set(SANITIZERS_AVAILABLE FALSE CACHE INTERNAL "sanitizer link check")
      message(WARNING "[${PROJECT_NAME}] ASan/UBSan 运行库不可用，已自动关闭（不影响功能）")
    endif()
  endif()

  if(SANITIZERS_AVAILABLE)
    target_compile_options(${target} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(${target} PRIVATE -fsanitize=address,undefined)
  endif()
endfunction()
