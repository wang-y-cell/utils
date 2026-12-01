# 测试总入口：只做分发，测试产物由各模块子目录声明
#
# 目录结构与库一一对应：
#   tests/concurrency/signal/        ← utils/concurrency/signal/*.h
#   tests/concurrency/thread_pool/   ← utils/concurrency/thread_pool/thread_pool.h
#   tests/concurrency/channel/       ← utils/concurrency/channel/channel.h
#   tests/reliability/               ← utils/reliability/*.h
#   tests/memory/                    ← utils/memory/*.h
#   tests/smoke/                     ← 伞头 utils.h 的接线冒烟
#
# main() 由 GTest::gtest_main 提供，不要再放 main.cpp。
# gtest 的目标由 third_party/ 保证存在（见 cmake/UtilsTargets.cmake 的 utils_add_test）。

include(GoogleTest)

add_subdirectory(concurrency/signal)
add_subdirectory(concurrency/thread_pool)
add_subdirectory(concurrency/channel)
add_subdirectory(reliability)
add_subdirectory(memory)
add_subdirectory(smoke)
