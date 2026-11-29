# 作为顶层工程时默认全开；被别人 add_subdirectory 时默认只给库
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  set(_utils_default ON)
else()
  set(_utils_default OFF)
endif()

option(UTILS_BUILD_TESTS "Build utils_tests"       ${_utils_default})
option(UTILS_BUILD_DEMOS "Build demo_*"             ${_utils_default})
option(UTILS_BUILD_BENCH "Build time_*"             ${_utils_default})
option(UTILS_INSTALL     "Generate install/export"  ${_utils_default})
option(UTILS_ENABLE_QT_BENCH "Qt6 对照基准"          OFF)
option(UTILS_WERROR      "Warnings as errors (CI)"  OFF)

set(UTILS_POOL_LEAK_CHECK 0 CACHE STRING "对外档位 0/1/2")
set(UTILS_TEST_LEAK_CHECK 2 CACHE STRING "测试档位 0/1/2")
set(UTILS_QT_PREFIX "" CACHE PATH "Qt6 prefix")
unset(_utils_default)