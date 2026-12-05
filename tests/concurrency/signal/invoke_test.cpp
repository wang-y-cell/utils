// signal/invoke.h 的测试：功能 + 压力
//
// 覆盖：成员槽 / 可调用对象 invoke、direct / automatic / blocking_queued / queued 路由、
//      返回值与错误码（invalid_argument / owner_dead / operation_in_progress /
//      operation_not_permitted）、fire-and-forget、亲和表路由
// 压力：多线程并发 blocking invoke、目标线程重启期间的调用
// 浸泡（UTILS_SOAK=1）：十万级 blocking invoke 吞吐

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "concurrency/signal/invoke.h"
#include "concurrency/signal/work_thread.h"

#include <gtest/gtest.h>

namespace {

using namespace std::chrono_literals;
using utils::connection_type;
using utils::result;
using utils::work_thread;

constexpr auto kPoll = 50us;

bool wait_until(const std::function<bool()> &pred,
                std::chrono::milliseconds timeout = 2000ms) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!pred()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(kPoll);
    }
    return true;
}

bool wait_postable(work_thread &wt, std::chrono::milliseconds timeout = 3000ms) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (wt.is_running() && wt.post([] {})) {
            return true;
        }
        std::this_thread::sleep_for(kPoll);
    }
    return false;
}

bool soak_enabled() {
    static const bool on = [] {
        const char *v = std::getenv("UTILS_SOAK");
        return v != nullptr && *v != '\0' && std::string(v) != "0";
    }();
    return on;
}

#define UTILS_SOAK_ONLY()                                              \
    do {                                                               \
        if (!soak_enabled()) {                                         \
            GTEST_SKIP() << "浸泡测试：设置 UTILS_SOAK=1 后运行";       \
        }                                                              \
    } while (0)

using ec = std::error_code;

bool is_errc(const ec &e, std::errc want) {
    return e == std::make_error_code(want);
}

struct Probe {
    int base = 5;
    std::atomic<work_thread *> seen{nullptr};
    std::atomic<int> calls{0};

    int add(int a, int b) { return base + a + b; }
    void noop(int) { calls.fetch_add(1); }

    int which_thread() {
        seen.store(utils::current_thread());
        calls.fetch_add(1);
        return 7;
    }
};

} // namespace

// ===========================================================================
// 成员槽 invoke
// ===========================================================================

TEST(Invoke, DirectReturnsValue) {
    auto p = std::make_shared<Probe>();
    auto r = utils::invoke(p, &Probe::add, 1, 2);
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(*r, 8);
}

TEST(Invoke, DirectVoidReturnsOk) {
    auto p = std::make_shared<Probe>();
    auto r = utils::invoke(p, &Probe::noop, 1);
    EXPECT_TRUE(r.has_value());
    EXPECT_EQ(p->calls.load(), 1);
}

TEST(Invoke, BlockingQueuedRunsOnTargetThread) {
    auto p = std::make_shared<Probe>();
    work_thread w;
    w.start();
    ASSERT_TRUE(wait_postable(w));

    auto r = utils::invoke(p, &Probe::which_thread, &w,
                           connection_type::blocking_queued);
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(*r, 7);
    EXPECT_EQ(p->seen.load(), &w) << "blocking_queued 必须跑在目标线程";
    EXPECT_EQ(p->calls.load(), 1);

    w.stop();
}

TEST(Invoke, BlockingQueuedCarriesArguments) {
    auto p = std::make_shared<Probe>();
    work_thread w;
    w.start();
    ASSERT_TRUE(wait_postable(w));

    auto r = utils::invoke(p, &Probe::add, &w, connection_type::blocking_queued,
                           10, 20);
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(*r, 35);

    w.stop();
}

TEST(Invoke, QueuedCannotReturnValue) {
    auto p = std::make_shared<Probe>();
    work_thread w;
    w.start();
    ASSERT_TRUE(wait_postable(w));

    auto r = utils::invoke(p, &Probe::add, &w, connection_type::queued, 1, 2);
    EXPECT_FALSE(r.has_value());
    EXPECT_TRUE(is_errc(r.error(), std::errc::operation_in_progress));

    w.stop();
}

TEST(Invoke, AutomaticCrossThreadCannotReturnValue) {
    auto p = std::make_shared<Probe>();
    work_thread w;
    w.start();
    ASSERT_TRUE(wait_postable(w));

    // 显式给跨线程 target + automatic → 异步，取不到同步结果
    auto r = utils::invoke(p, &Probe::add, &w, connection_type::automatic, 1, 2);
    EXPECT_FALSE(r.has_value());
    EXPECT_TRUE(is_errc(r.error(), std::errc::operation_in_progress));

    w.stop();
}

TEST(Invoke, NullReceiverReturnsInvalidArgument) {
    std::shared_ptr<Probe> p;
    auto r = utils::invoke(p, &Probe::add, 1, 2);
    EXPECT_FALSE(r.has_value());
    EXPECT_TRUE(is_errc(r.error(), std::errc::invalid_argument));
}

TEST(Invoke, ExpiredWeakReceiverReturnsOwnerDead) {
    std::weak_ptr<Probe> wp;
    {
        auto p = std::make_shared<Probe>();
        wp = p;
    }
    auto r = utils::invoke(wp, &Probe::add, 1, 2);
    EXPECT_FALSE(r.has_value());
    EXPECT_TRUE(is_errc(r.error(), std::errc::owner_dead));
}

TEST(Invoke, WeakReceiverAliveWorks) {
    auto p = std::make_shared<Probe>();
    std::weak_ptr<Probe> wp = p;
    auto r = utils::invoke(wp, &Probe::add, 1, 2);
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(*r, 8);
}

TEST(Invoke, StoppedTargetReturnsError) {
    auto p = std::make_shared<Probe>();
    work_thread w;
    w.start();
    ASSERT_TRUE(wait_postable(w));
    ASSERT_TRUE(w.stop());

    auto r = utils::invoke(p, &Probe::add, &w, connection_type::blocking_queued,
                           1, 2);
    EXPECT_FALSE(r.has_value());
    EXPECT_TRUE(is_errc(r.error(), std::errc::operation_not_permitted));
}

TEST(Invoke, AffinityRoutesToBoundThread) {
    auto p = std::make_shared<Probe>();
    work_thread w;
    w.start();
    ASSERT_TRUE(wait_postable(w));

    utils::bind_slot_affinity(p.get(), &Probe::which_thread, &w);

    // automatic：跨线程绑定 → 拿不到同步结果
    auto async = utils::invoke(p, &Probe::which_thread);
    EXPECT_FALSE(async.has_value());
    EXPECT_TRUE(is_errc(async.error(), std::errc::operation_in_progress));

    // blocking_queued：查表命中 → 在目标线程执行并取回结果
    auto sync = utils::invoke(p, &Probe::which_thread,
                              connection_type::blocking_queued);
    ASSERT_TRUE(sync.has_value());
    EXPECT_EQ(*sync, 7);
    EXPECT_EQ(p->seen.load(), &w) << "亲和表应当把调用路由到绑定的线程";

    w.stop();
}

// ===========================================================================
// 可调用对象 invoke
// ===========================================================================

TEST(Invoke, CallableDirect) {
    auto r = utils::invoke(nullptr, connection_type::direct, [](int a, int b) {
        return a * b;
    }, 6, 7);
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(*r, 42);
}

TEST(Invoke, CallableBlockingQueued) {
    work_thread w;
    w.start();
    ASSERT_TRUE(wait_postable(w));

    auto r = utils::invoke(&w, connection_type::blocking_queued,
                           [](int x) { return x * 2; }, 21);
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(*r, 42);

    w.stop();
}

TEST(Invoke, CallableVoid) {
    work_thread w;
    w.start();
    ASSERT_TRUE(wait_postable(w));

    std::atomic<int> ran{0};
    auto r = utils::invoke(&w, connection_type::blocking_queued,
                           [&ran] { ran.fetch_add(1); });
    EXPECT_TRUE(r.has_value());
    EXPECT_EQ(ran.load(), 1);

    w.stop();
}

TEST(Invoke, CallableQueuedFails) {
    work_thread w;
    w.start();
    ASSERT_TRUE(wait_postable(w));

    auto r = utils::invoke(&w, connection_type::queued, [] { return 1; });
    EXPECT_FALSE(r.has_value());
    EXPECT_TRUE(is_errc(r.error(), std::errc::operation_in_progress));

    w.stop();
}

TEST(Invoke, FireAndForgetQueued) {
    work_thread w;
    w.start();
    ASSERT_TRUE(wait_postable(w));

    std::atomic<work_thread *> seen{nullptr};
    utils::invoke(&w, std::function<void()>([&] {
        seen.store(utils::current_thread());
    }));
    EXPECT_TRUE(wait_until([&] { return seen.load() != nullptr; }));
    EXPECT_EQ(seen.load(), &w);

    w.stop();
}

TEST(Invoke, FireAndForgetDirect) {
    work_thread w;
    std::atomic<work_thread *> seen{reinterpret_cast<work_thread *>(1)};
    utils::invoke(&w, [&] { seen.store(utils::current_thread()); },
                  connection_type::direct);
    EXPECT_EQ(seen.load(), nullptr) << "direct 应当走当前线程（主线程 → nullptr）";
}

// ===========================================================================
// 压力测试（约 1~3 秒）
// ===========================================================================

TEST(InvokeStress, ManyBlockingInvokes) {
    constexpr int kThreads = 4;
    constexpr int kPerThread = 300;

    auto p = std::make_shared<Probe>();
    work_thread w;
    w.start();
    ASSERT_TRUE(wait_postable(w));

    std::atomic<long long> sum{0};
    std::atomic<int> ok{0};

    const auto t0 = std::chrono::steady_clock::now();
    std::vector<std::thread> callers;
    for (int t = 0; t < kThreads; ++t) {
        callers.emplace_back([&] {
            for (int i = 0; i < kPerThread; ++i) {
                auto r = utils::invoke(p, &Probe::add, &w,
                                       connection_type::blocking_queued, 1, 2);
                if (r.has_value()) {
                    sum.fetch_add(*r, std::memory_order_relaxed);
                    ok.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }
    for (auto &t : callers) {
        t.join();
    }
    const auto ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - t0)
                        .count();

    const int total = kThreads * kPerThread;
    EXPECT_EQ(ok.load(), total);
    EXPECT_EQ(sum.load(), static_cast<long long>(total) * 8);
    std::printf("    [度量] %d 次跨线程 invoke: %.1f ms (%.2f us/次)\n", total, ms,
                ms * 1000.0 / total);

    w.stop();
}

TEST(InvokeStress, InvokesWhileTargetRestarts) {
    auto p = std::make_shared<Probe>();
    work_thread w;

    std::atomic<long long> attempts{0};
    std::atomic<long long> succeeded{0};
    std::atomic<bool> quit{false};

    std::vector<std::thread> callers;
    for (int t = 0; t < 4; ++t) {
        callers.emplace_back([&] {
            while (!quit.load(std::memory_order_relaxed)) {
                attempts.fetch_add(1, std::memory_order_relaxed);
                auto r = utils::invoke(p, &Probe::add, &w,
                                       connection_type::blocking_queued, 1, 2);
                if (r.has_value()) {
                    succeeded.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }

    for (int cycle = 0; cycle < 50; ++cycle) {
        w.start();
        std::this_thread::sleep_for(100us);
        (void)w.stop();
        std::this_thread::sleep_for(100us);
    }

    quit.store(true);
    for (auto &t : callers) {
        t.join();
    }

    EXPECT_GT(attempts.load(), 0);
    std::printf("    [度量] 目标重启抖动: 尝试 %lld, 成功 %lld\n", attempts.load(),
                succeeded.load());
}

// ===========================================================================
// 浸泡测试（默认跳过；UTILS_SOAK=1 才运行）
// ===========================================================================

TEST(InvokeSoak, BlockingInvokeThroughput) {
    UTILS_SOAK_ONLY();
    constexpr int kInvokes = 100000;

    auto p = std::make_shared<Probe>();
    work_thread w;
    w.start();
    ASSERT_TRUE(wait_postable(w));

    long long sum = 0;
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < kInvokes; ++i) {
        auto r = utils::invoke(p, &Probe::add, &w,
                               connection_type::blocking_queued, 1, 2);
        if (r.has_value()) {
            sum += *r;
        }
    }
    const auto ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - t0)
                        .count();

    EXPECT_EQ(sum, static_cast<long long>(kInvokes) * 8);
    std::printf("    [浸泡] %d 次 blocking invoke: %.0f ms (%.2f us/次)\n", kInvokes,
                ms, ms * 1000.0 / kInvokes);

    w.stop();
}
