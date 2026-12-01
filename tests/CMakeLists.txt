# 只声明测试产物；gtest 由 third_party/ 保证存在
add_executable(utils_tests
  main.cpp
  channel_test.cpp
  deadline_test.cpp
  expected_test.cpp
  memory_allocator_test.cpp
  memory_pool_test.cpp
  object_pool_test.cpp
  retry_test.cpp
  signal_and_slots_test.cpp
  smoke_glue.cpp
  thread_pool_test.cpp)

target_link_libraries(utils_tests PRIVATE utils::utils GTest::gtest)
target_compile_definitions(utils_tests PRIVATE
  UTILS_POOL_LEAK_CHECK=${UTILS_TEST_LEAK_CHECK})
utils_set_warnings(utils_tests)

include(GoogleTest)
gtest_discover_tests(utils_tests DISCOVERY_MODE PRE_TEST)

# signal/ 子目录：正在重构中的信号与槽模块，独立成 target（见 tests/signal/CMakeLists.txt）
add_subdirectory(signal)