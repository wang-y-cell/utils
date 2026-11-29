utils_add_exe(demo_expected    reliability/result/expected_demo.cpp)
utils_add_exe(demo_retry       reliability/retry/demo.cpp)
utils_add_exe(demo_deadline    reliability/time/demo.cpp)
utils_add_exe(demo_executor    concurrency/executor/demo.cpp)
utils_add_exe(demo_thread_pool concurrency/thread_pool/demo.cpp)
utils_add_exe(demo_signal      concurrency/signal_and_slots/sample.cpp)
utils_add_exe(demo_channel     concurrency/channel/demo.cpp)
utils_add_exe(demo_memory      memory/demo.cpp)

add_custom_target(demos DEPENDS
  demo_expected demo_retry demo_deadline demo_executor
  demo_thread_pool demo_signal demo_channel demo_memory)