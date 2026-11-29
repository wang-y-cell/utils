utils_add_exe(time_signal signal_and_slots.cpp)
utils_add_exe(time_memory memory.cpp)

# Tools/runtime_test.h 与 demo/memory/sgi_alloc.h 在库目录之外，显式声明，
# 不要依赖"根目录恰好是 include 根"这种隐式约定
foreach(t time_signal time_memory)
  target_include_directories(${t} PRIVATE ${PROJECT_SOURCE_DIR})
endforeach()

add_custom_target(time_tests DEPENDS time_signal time_memory)

if(UTILS_ENABLE_QT_BENCH)
  if(UTILS_QT_PREFIX)
    list(PREPEND CMAKE_PREFIX_PATH "${UTILS_QT_PREFIX}")
  endif()
  find_package(Qt6 QUIET COMPONENTS Core)
  if(Qt6_FOUND)
    add_executable(time_qt_signal qt_signal_and_slots.cpp qt_signal_bench.h)
    set_target_properties(time_qt_signal PROPERTIES AUTOMOC ON)
    target_include_directories(time_qt_signal PRIVATE
      ${PROJECT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(time_qt_signal PRIVATE Qt6::Core utils::utils)
    target_compile_features(time_qt_signal PRIVATE cxx_std_20)
    add_dependencies(time_tests time_qt_signal)
  else()
    message(STATUS "time_qt_signal: skipped (Qt6 Core not found)")
  endif()
endif()