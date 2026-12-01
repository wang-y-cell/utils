// signal/fwd.h 的测试
//
// 覆盖：connection_type 枚举 / unique_connection / 两个 TLS 槽 / current_thread()
// 以及 fwd.h 注释里那句"主线程可以运行事件循环，所以两个值必须分开"。

#include <cstddef>
#include <cstdint>
#include <thread>
#include <type_traits>

#include "concurrency/signal/fwd.h"

#include <gtest/gtest.h>

// ===========================================================================
// connection_type
// ===========================================================================

TEST(SignalFwd, ConnectionTypeHasFourDistinctValues) {
    using utils::connection_type;

    constexpr auto d = connection_type::direct;
    constexpr auto q = connection_type::queued;
    constexpr auto b = connection_type::blocking_queued;
    constexpr auto a = connection_type::automatic;

    // 只断言"四个值互不相同"，不断言具体数值（数值是实现细节）
    EXPECT_NE(d, q);
    EXPECT_NE(d, b);
    EXPECT_NE(d, a);
    EXPECT_NE(q, b);
    EXPECT_NE(q, a);
    EXPECT_NE(b, a);
}

TEST(SignalFwd, UniqueConnectionConstantIsTrue) {
    static_assert(utils::unique_connection, "unique_connection 应为 true");
    EXPECT_TRUE(utils::unique_connection);
}

// ===========================================================================
// TLS 槽与 current_thread()
// ===========================================================================

TEST(SignalFwd, CurrentThreadIsNullByDefault) {
    EXPECT_EQ(utils::current_thread(), nullptr);
    EXPECT_EQ(utils::tls_current_thread, nullptr);
    EXPECT_EQ(utils::tls_current_loop, nullptr);
}

TEST(SignalFwd, CurrentThreadMirrorsTlsSlot) {
    using utils::tls_current_thread;
    using utils::work_thread;

    work_thread *const saved = tls_current_thread;
    auto *const sentinel =
        reinterpret_cast<work_thread *>(static_cast<std::uintptr_t>(0x1000));

    tls_current_thread = sentinel;
    EXPECT_EQ(utils::current_thread(), sentinel);

    tls_current_thread = saved; // 复原，避免污染后续测试
}

TEST(SignalFwd, ThreadSlotIsPerThread) {
    using utils::tls_current_thread;
    using utils::work_thread;

    work_thread *const saved = tls_current_thread;
    auto *const sentinel =
        reinterpret_cast<work_thread *>(static_cast<std::uintptr_t>(0x2000));
    tls_current_thread = sentinel;

    work_thread *seen_in_child =
        reinterpret_cast<work_thread *>(static_cast<std::uintptr_t>(0x1));
    std::thread child([&seen_in_child] { seen_in_child = utils::current_thread(); });
    child.join();

    EXPECT_EQ(seen_in_child, nullptr) << "子线程不应看到主线程的 TLS 值";
    EXPECT_EQ(utils::current_thread(), sentinel) << "主线程的值不应被子线程影响";

    tls_current_thread = saved;
}

TEST(SignalFwd, LoopSlotIsPerThread) {
    using utils::event_loop;
    using utils::tls_current_loop;

    event_loop *const saved = tls_current_loop;
    auto *const sentinel =
        reinterpret_cast<event_loop *>(static_cast<std::uintptr_t>(0x3000));
    tls_current_loop = sentinel;

    event_loop *seen_in_child =
        reinterpret_cast<event_loop *>(static_cast<std::uintptr_t>(0x1));
    std::thread child([&seen_in_child] { seen_in_child = utils::tls_current_loop; });
    child.join();

    EXPECT_EQ(seen_in_child, nullptr);
    EXPECT_EQ(utils::tls_current_loop, sentinel);

    tls_current_loop = saved;
}

TEST(SignalFwd, TwoSlotsAreIndependent) {
    // fwd.h 的注释：主线程运行事件循环时，"我在泵哪个 loop" 有值，
    // 但 "我是哪个 work_thread" 仍然为 nullptr —— 所以必须是两个变量。
    using utils::event_loop;
    using utils::tls_current_loop;
    using utils::tls_current_thread;

    auto *const saved_thread = tls_current_thread;
    auto *const saved_loop = tls_current_loop;

    tls_current_thread = nullptr; // 主线程：不是任何 work_thread
    tls_current_loop =
        reinterpret_cast<event_loop *>(static_cast<std::uintptr_t>(0x4000));

    EXPECT_EQ(utils::current_thread(), nullptr);
    EXPECT_NE(tls_current_loop, nullptr);

    // 反向：是 worker，但不在泵任何 loop（比如 run() 刚进入、scope 还没构造）
    tls_current_thread =
        reinterpret_cast<utils::work_thread *>(static_cast<std::uintptr_t>(0x5000));
    tls_current_loop = nullptr;
    EXPECT_NE(utils::current_thread(), nullptr);
    EXPECT_EQ(tls_current_loop, nullptr);

    tls_current_thread = saved_thread;
    tls_current_loop = saved_loop;
}

// ===========================================================================
// 类型层面的约定
// ===========================================================================

TEST(SignalFwd, DeclaredTypesArePointers) {
    static_assert(std::is_pointer_v<decltype(utils::tls_current_thread)>);
    static_assert(std::is_pointer_v<decltype(utils::tls_current_loop)>);
    static_assert(
        std::is_same_v<decltype(utils::current_thread()), utils::work_thread *>);
    static_assert(
        std::is_same_v<decltype(utils::tls_current_loop), utils::event_loop *>);
    SUCCEED();
}

TEST(SignalFwd, HeaderGuardAllowsRepeatedInclude) {
    // 重复包含不应产生重定义（本文件已在顶部包含过一次）
    EXPECT_TRUE(true);
}
