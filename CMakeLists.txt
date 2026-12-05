cmake_minimum_required(VERSION 3.28)
project(utils VERSION 0.1.0 DESCRIPTION "header only utils" LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF) # 严格遵循iso c++标准
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(GNUInstallDirs)
include(UtilsOptions) # 开关
include(UtilsTargets) # 函数

add_subdirectory(utils)
if(UTILS_BUILD_TESTS) 
  enable_testing()
  add_subdirectory(third_party)
  add_subdirectory(tests)
endif()

if(MAIN_TEST)
  add_executable(main_test main.cpp)
  target_link_libraries(main_test PRIVATE utils::utils)
  utils_set_warnings(main_test)
endif()

if(UTILS_BUILD_BENCH)
  add_subdirectory(bench/signal_vs_qt)
endif()
