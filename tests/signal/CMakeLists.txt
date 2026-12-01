# signal 子模块的独立测试目标
#
# 独立成 target 的原因：tests/ 下的 signal_and_slots_test.cpp 还锁在重构前的旧头文件上，
# 把它和新测试放进同一个可执行文件会连累这里编不过。等旧测试迁移过来（或删掉）之后，
# 这个 target 可以合并回 utils_tests。
add_executable(signal_tests
  ${CMAKE_CURRENT_SOURCE_DIR}/../main.cpp
  fwd_test.cpp
  method_key_test.cpp
  affinity_test.cpp
  event_loop_test.cpp
  thread_test.cpp)

target_link_libraries(signal_tests PRIVATE utils::utils GTest::gtest)
utils_set_warnings(signal_tests)

gtest_discover_tests(signal_tests DISCOVERY_MODE PRE_TEST)
