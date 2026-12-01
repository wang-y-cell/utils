# 目标：本目录执行结束后存在 GTest::gtest。其他目录不要关心来源。
if(TARGET GTest::gtest)
  return()                                  # 父工程已经 find_package 过了
endif()

find_package(GTest CONFIG QUIET)            # 1. 系统/包管理器
if(TARGET GTest::gtest)
  set_target_properties(GTest::gtest PROPERTIES IMPORTED_GLOBAL TRUE)
  return()
endif()

set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/googletest/CMakeLists.txt")
  message(STATUS "找到")
  add_subdirectory(googletest EXCLUDE_FROM_ALL SYSTEM)   # 2. 本地 vendored（离线可用）
else()
  message(STATUS "没有找到googletest,正在从github上拉取")
  include(FetchContent)                                  # 3. 回退到网络
  FetchContent_Declare(googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG        v1.15.2
    GIT_SHALLOW TRUE
    )
  FetchContent_MakeAvailable(googletest)
endif()