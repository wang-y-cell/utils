find_package(Threads REQUIRED)

add_library(utils INTERFACE)
add_library(utils::utils ALIAS utils)

target_sources(utils INTERFACE
    FILE_SET HEADERS 
    BASE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}
    FILES 
    utils.h
    concurrency/concurrency.h
    concurrency/signal/fwd.h
    concurrency/signal/method_key.h
    concurrency/signal/affinity.h
    concurrency/signal/connection.h
    concurrency/signal/event_loop.h
    concurrency/signal/thread.h
    concurrency/signal/signal.h
    concurrency/thread_pool/thread_pool.h
    concurrency/channel/channel.h
    reliability/reliability.h
    reliability/expected.h
    reliability/try.h
    reliability/retry.h
    reliability/deadline.h
    memory/memory.h
    memory/memory_pool.h
    memory/memory_allocator.h
    memory/object_pool.h
    memory/typed_alloc.h
    memory/memory_resource.h
    memory/byte_literals.h
)

target_include_directories(utils INTERFACE 
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

target_compile_features(utils INTERFACE cxx_std_20)
target_link_libraries(utils INTERFACE Threads::Threads)

if(UTILS_POOL_LEAK_CHECK)
    target_compile_definitions(
        utils INTERFACE 
        UTILS_POOL_LEAK_CHECK=${UTILS_POOL_LEAK_CHECK}
    )
endif()

if(UTILS_INSTALL)
    include(UtilsPackage)
    utils_install_library(utils)
endif()

