# 内存主题（utils/memory/*.h）：固定块池、SGI 多档分配器、对象池
utils_add_test(memory_tests
  memory_pool_test.cpp
  memory_allocator_test.cpp
  object_pool_test.cpp)
