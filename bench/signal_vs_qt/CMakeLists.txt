# Qt 与 utils::signal 的直连发射基准（可选：需要 Qt6::Core）
find_package(Qt6 COMPONENTS Core QUIET)
if(NOT Qt6_FOUND)
  message(STATUS "bench/signal_vs_qt: 未找到 Qt6，跳过（可用 -DCMAKE_PREFIX_PATH=<Qt6 目录> 指定）")
  return()
endif()

set(CMAKE_AUTOMOC ON)

add_executable(signal_vs_qt bench.cpp)
target_link_libraries(signal_vs_qt PRIVATE utils::utils Qt6::Core)
utils_set_warnings(signal_vs_qt)

if(UTILS_BUILD_TESTS)
  add_test(NAME SignalBenchQt COMMAND signal_vs_qt)
endif()