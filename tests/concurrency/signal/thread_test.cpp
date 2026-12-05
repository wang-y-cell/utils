// signal/thread.h 的测试：功能 + 压力
//
// 覆盖：start/stop 生命周期、投递转发、阻塞投递、定时器、TLS 标记、identity、
//      自停保护、并发 stop、重启换代
// 压力：多生产者投递、并发阻塞投递、反复重启、重启期间的"零丢失"不变式
// 浸泡（UTILS_SOAK=1）：超大投递量、大量重启、长时间零丢失校验
//
// 注意：Windows 上 sleep_for(>=1ms) 会被对齐到 15.6ms 系统节拍，
//      所以这里的轮询一律用 50us。

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include "concurrency/signal/work_thread.h"

#include <gtest/gtest.h>

namespace {

using namespace std::chrono_literals;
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

/// start() 只是把线程拉起来，loop 进入 run() 还需要一点时间；
/// 这里反复投递空任务，直到真的投递成功。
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

} // namespace

// ===========================================================================
// 生命周期
// ===========================================================================

TEST(WorkThread, TypeAliasesAndNonCopyable) {
    static_assert(std::is_same_v<work_thread::clock, std::chrono::steady_clock>);
    static_assert(!std::is_copy_constructible_v<work_thread>);
    static_assert(!std::is_copy_assignable_v<work_thread>);
    SUCCEED();
}

TEST(WorkThread, ConstructAndDestructWithoutStart) {
    EXPECT_NO_THROW({ work_thread wt; });
}

TEST(WorkThread, NotRunningBeforeStart) {
    work_thread wt;
    EXPECT_FALSE(wt.is_running());
}

TEST(WorkThread, StartMakesRunningAndStopMakesNotRunning) {
    work_thread wt;
    wt.start();
    EXPECT_TRUE(wait_until([&] { return wt.is_running(); }));

    EXPECT_TRUE(wt.stop());
    EXPECT_FALSE(wt.is_running());
}

TEST(WorkThread, StartTwiceIsRejected) {
    work_thread wt;
    wt.start();
    ASSERT_TRUE(wait_postable(wt));

    wt.start(); // 第二次应当被忽略
    std::atomic<int> ran{0};
    EXPECT_TRUE(wt.post([&] { ran.fetch_add(1); }));
    EXPECT_TRUE(wait_until([&] { return ran.load() == 1; }));

    EXPECT_TRUE(wt.stop());
}

TEST(WorkThread, StopIsIdempotent) {
    work_thread wt;
    wt.start();
    ASSERT_TRUE(wait_postable(wt));

    EXPECT_TRUE(wt.stop());
    EXPECT_TRUE(wt.stop()); // 再停一次：没有线程可停，返回 true
    EXPECT_FALSE(wt.is_running());
}

TEST(WorkThread, StopWithoutStartIsHarmless) {
    work_thread wt;
    EXPECT_TRUE(wt.stop());
    EXPECT_FALSE(wt.is_running());
}

TEST(WorkThread, DestructorStopsRunningThread) {
    std::atomic<int> ran{0};
    {
        work_thread wt;
        wt.start();
        ASSERT_TRUE(wait_postable(wt));
        EXPECT_TRUE(wt.post([&] { ran.fetch_add(1); }));
        EXPECT_TRUE(wait_until([&] { return ran.load() == 1; }));
    } // 析构里 stop + join
    SUCCEED();
}

TEST(WorkThread, ConcurrentStopIsSafe) {
    work_thread wt;
    wt.start();
    ASSERT_TRUE(wait_postable(wt));

    std::atomic<int> ok{0};
    std::thread a([&] { if (wt.stop()) ok.fetch_add(1); });
    std::thread b([&] { if (wt.stop()) ok.fetch_add(1); });
    a.join();
    b.join();

    EXPECT_EQ(ok.load(), 2) << "两个 stop() 都应安全返回 true";
    EXPECT_FALSE(wt.is_running());
}

// ===========================================================================
// 投递转发
// ===========================================================================

TEST(WorkThread, PostFailsBeforeStart) {
    work_thread wt;
    EXPECT_FALSE(wt.post([] {}));
    EXPECT_FALSE(wt.post_blocking([] {}));
}

TEST(WorkThread, PostFailsAfterStop) {
    work_thread wt;
    wt.start();
    ASSERT_TRUE(wait_postable(wt));
    ASSERT_TRUE(wt.stop());

    EXPECT_FALSE(wt.post([] {}));
    EXPECT_FALSE(wt.post_blocking([] {}));
}

TEST(WorkThread, PostRunsTask) {
    work_thread wt;
    wt.start();
    ASSERT_TRUE(wait_postable(wt));

    std::atomic<bool> ran{false};
    EXPECT_TRUE(wt.post([&] { ran.store(true); }));
    EXPECT_TRUE(wait_until([&] { return ran.load(); }));
}

TEST(WorkThread, PostBlockingExecutesExactlyOnce) {
    work_thread wt;
    wt.start();
    ASSERT_TRUE(wait_postable(wt));

    std::atomic<int> calls{0};
    EXPECT_TRUE(wt.post_blocking([&] { calls.fetch_add(1); }));
    EXPECT_EQ(calls.load(), 1);
}

TEST(WorkThread, PostBlockingRethrowsTaskException) {
    work_thread wt;
    wt.start();
    ASSERT_TRUE(wait_postable(wt));

    EXPECT_THROW(wt.post_blocking([] { throw std::runtime_error("boom"); }),
                 std::runtime_error);
}

TEST(WorkThread, PostBlockingFromTaskDoesNotDeadlock) {
    // 任务里再调用投递接口：转发层不能持锁等待，否则死锁
    work_thread wt;
    wt.start();
    ASSERT_TRUE(wait_postable(wt));

    std::atomic<bool> nested_result{false};
    const bool outer = wt.post_blocking([&] {
        nested_result.store(wt.post([] {}));
    });

    EXPECT_TRUE(outer);
    EXPECT_TRUE(nested_result.load()) << "任务内部再 post 必须成功，不能死锁";
}

// ===========================================================================
// TLS / identity
// ===========================================================================

TEST(WorkThread, CurrentThreadInsideTaskIsThis) {
    work_thread wt;
    wt.start();
    ASSERT_TRUE(wait_postable(wt));

    std::atomic<work_thread *> seen{nullptr};
    EXPECT_TRUE(wt.post([&] { seen.store(utils::current_thread()); }));
    EXPECT_TRUE(wait_until([&] { return seen.load() != nullptr; }));
    EXPECT_EQ(seen.load(), &wt);

    EXPECT_EQ(utils::current_thread(), nullptr) << "主线程不应看到工作线程的 TLS";
}

TEST(WorkThread, IdentityIsAliveThenExpires) {
    std::weak_ptr<void> id;
    {
        work_thread wt;
        id = wt.identity();
        EXPECT_FALSE(id.expired());
    }
    EXPECT_TRUE(id.expired()) << "对象销毁后 identity 应当失效";
}

// ===========================================================================
// 定时器
// ===========================================================================

TEST(WorkThread, TimersWork) {
    work_thread wt;
    wt.start();
    ASSERT_TRUE(wait_postable(wt));

    std::atomic<int> delayed{0};
    std::atomic<int> periodic{0};

    const auto d = wt.post_delayed(10ms, [&] { delayed.fetch_add(1); });
    const auto p = wt.post_periodic(5ms, [&] { periodic.fetch_add(1); });
    ASSERT_NE(d, 0u);
    ASSERT_NE(p, 0u);

    EXPECT_TRUE(wait_until([&] { return delayed.load() == 1; }));
    EXPECT_TRUE(wait_until([&] { return periodic.load() >= 3; }));

    wt.cancel_timer(p);
    std::this_thread::sleep_for(20ms);
    const int after_cancel = periodic.load();
    std::this_thread::sleep_for(50ms);
    EXPECT_EQ(periodic.load(), after_cancel) << "取消后不应继续触发";

    EXPECT_TRUE(wt.stop());
}

TEST(WorkThread, CancelTimerBeforeStartIsHarmless) {
    work_thread wt;
    EXPECT_NO_THROW(wt.cancel_timer(1));
    EXPECT_NO_THROW(wt.cancel_timer(0));
}

// ===========================================================================
// 自停保护（Debug 构建里 stop() 会 assert abort，所以只在 Release 验证）
// ===========================================================================

#ifndef NDEBUG

TEST(WorkThread, SelfStopReturnsFalse) {
    GTEST_SKIP() << "Debug 构建中自停会触发 assert abort，请在 Release(NDEBUG) 下验证";
}

TEST(WorkThread, RejectedSelfStopKeepsRunning) {
    GTEST_SKIP() << "Debug 构建中自停会触发 assert abort，请在 Release(NDEBUG) 下验证";
}

#else

TEST(WorkThread, SelfStopReturnsFalse) {
    work_thread wt;
    wt.start();
    ASSERT_TRUE(wait_postable(wt));

    std::atomic<int> ret{-1};
    EXPECT_TRUE(wt.post([&] { ret.store(static_cast<int>(wt.stop())); }));
    ASSERT_TRUE(wait_until([&] { return ret.load() != -1; }));

    EXPECT_EQ(ret.load(), 0) << "自停应被拒绝，返回 false";
    EXPECT_TRUE(wt.stop()) << "被拒之后主线程仍能正常停止";
}

TEST(WorkThread, RejectedSelfStopKeepsRunning) {
    work_thread wt;
    wt.start();
    ASSERT_TRUE(wait_postable(wt));

    std::atomic<int> ret{-1};
    EXPECT_TRUE(wt.post([&] { ret.store(static_cast<int>(wt.stop())); }));
    ASSERT_TRUE(wait_until([&] { return ret.load() != -1; }));
    ASSERT_EQ(ret.load(), 0);

    // 自停被拒之后：线程其实还在跑，状态必须如实反映
    EXPECT_TRUE(wt.is_running()) << "被拒绝的自停不应把状态改成 stopping";

    std::atomic<bool> still_works{false};
    EXPECT_TRUE(wt.post([&] { still_works.store(true); }));
    EXPECT_TRUE(wait_until([&] { return still_works.load(); }));

    EXPECT_TRUE(wt.stop());
}

#endif

// ===========================================================================
// 重启
// ===========================================================================

TEST(WorkThread, RestartWorks) {
    work_thread wt;
    std::atomic<int> ran{0};

    for (int i = 0; i < 3; ++i) {
        wt.start();
        ASSERT_TRUE(wait_postable(wt)) << "cycle " << i;
        EXPECT_TRUE(wt.post_blocking([&] { ran.fetch_add(1); })) << "cycle " << i;
        EXPECT_TRUE(wt.stop()) << "cycle " << i;
        EXPECT_FALSE(wt.is_running()) << "cycle " << i;
    }
    EXPECT_EQ(ran.load(), 3);
}

// ===========================================================================
// 压力测试（约 1~2 秒）
// ===========================================================================

TEST(WorkThreadStress, ManyProducersThroughWorkThread) {
    constexpr int kProducers = 4;
    constexpr int kPerProducer = 25000; // 合计 10 万

    work_thread wt;
    wt.start();
    ASSERT_TRUE(wait_postable(wt));

    std::atomic<long long> ran{0};
    const auto t0 = std::chrono::steady_clock::now();

    std::vector<std::thread> producers;
    for (int p = 0; p < kProducers; ++p) {
        producers.emplace_back([&] {
            for (int i = 0; i < kPerProducer; ++i) {
                wt.post([&] { ran.fetch_add(1, std::memory_order_relaxed); });
            }
        });
    }
    for (auto &t : producers) {
        t.join();
    }
    ASSERT_TRUE(wt.post_blocking([] {}));

    const auto ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
    const long long total = static_cast<long long>(kProducers) * kPerProducer;
    EXPECT_EQ(ran.load(), total);
    std::printf("    [度量] 经 work_thread 投递 %lld 个: %.1f ms (%.2f M ops/s)\n", total,
                ms, static_cast<double>(total) / ms / 1000.0);

    EXPECT_TRUE(wt.stop());
}

TEST(WorkThreadStress, ConcurrentPostBlocking) {
    constexpr int kThreads = 4;
    constexpr int kPerThread = 200;

    work_thread wt;
    wt.start();
    ASSERT_TRUE(wait_postable(wt));

    std::atomic<int> executed{0};
    std::atomic<int> succeeded{0};

    std::vector<std::thread> callers;
    for (int t = 0; t < kThreads; ++t) {
        callers.emplace_back([&] {
            for (int i = 0; i < kPerThread; ++i) {
                if (wt.post_blocking([&] {
                        executed.fetch_add(1, std::memory_order_relaxed);
                    })) {
                    succeeded.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }
    for (auto &t : callers) {
        t.join();
    }

    EXPECT_EQ(succeeded.load(), kThreads * kPerThread);
    EXPECT_EQ(executed.load(), kThreads * kPerThread);
    EXPECT_TRUE(wt.stop());
}

TEST(WorkThreadStress, RestartChurn) {
    constexpr int kCycles = 100;

    work_thread wt;
    std::atomic<int> ran{0};

    for (int cycle = 0; cycle < kCycles; ++cycle) {
        wt.start();
        ASSERT_TRUE(wait_postable(wt)) << "cycle " << cycle;
        wt.post([&] { ran.fetch_add(1, std::memory_order_relaxed); });
        EXPECT_TRUE(wt.stop()) << "cycle " << cycle;
    }
    EXPECT_EQ(ran.load(), kCycles);
}

TEST(WorkThreadStress, ZeroLossUnderRestartChurn) {
    // 核心不变式：post() 返回 true 的任务，最终一定会被执行
    constexpr int kProducers = 4;
    constexpr int kCycles = 50;

    work_thread wt;
    std::atomic<long long> posted{0};
    std::atomic<long long> executed{0};
    std::atomic<bool> quit{false};

    std::vector<std::thread> producers;
    for (int i = 0; i < kProducers; ++i) {
        producers.emplace_back([&] {
            while (!quit.load(std::memory_order_relaxed)) {
                if (wt.post([&] {
                        executed.fetch_add(1, std::memory_order_relaxed);
                    })) {
                    posted.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }

    for (int cycle = 0; cycle < kCycles; ++cycle) {
        wt.start();
        std::this_thread::sleep_for(2ms);
        (void)wt.stop();
    }

    quit.store(true);
    for (auto &t : producers) {
        t.join();
    }

    // 最后一轮把残留排空
    wt.start();
    ASSERT_TRUE(wait_postable(wt));
    ASSERT_TRUE(wt.post_blocking([] {}));
    EXPECT_TRUE(wt.stop());

    EXPECT_EQ(posted.load(), executed.load()) << "已成功投递的任务丢失了";
    EXPECT_GT(posted.load(), 0);
    std::printf("    [度量] 重启抖动: 投递 %lld / 执行 %lld\n", posted.load(),
                executed.load());
}

// ===========================================================================
// 浸泡测试（默认跳过；UTILS_SOAK=1 才运行）
// ===========================================================================

TEST(WorkThreadSoak, SustainedPostThroughput) {
    UTILS_SOAK_ONLY();
    constexpr int kProducers = 4;
    constexpr int kPerProducer = 1000000; // 400 万

    work_thread wt;
    wt.start();
    ASSERT_TRUE(wait_postable(wt));

    std::atomic<long long> ran{0};
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<std::thread> producers;
    for (int p = 0; p < kProducers; ++p) {
        producers.emplace_back([&] {
            for (int i = 0; i < kPerProducer; ++i) {
                wt.post([&] { ran.fetch_add(1, std::memory_order_relaxed); });
            }
        });
    }
    for (auto &t : producers) {
        t.join();
    }
    ASSERT_TRUE(wt.post_blocking([] {}));
    const auto ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - t0)
                        .count();

    const long long total = static_cast<long long>(kProducers) * kPerProducer;
    EXPECT_EQ(ran.load(), total);
    std::printf("    [浸泡] 经 work_thread 投递 %lld 个: %.0f ms = %.2f M ops/s\n",
                total, ms, static_cast<double>(total) / ms / 1000.0);
    EXPECT_TRUE(wt.stop());
}

TEST(WorkThreadSoak, RestartChurnHeavy) {
    UTILS_SOAK_ONLY();
    constexpr int kCycles = 2000;

    work_thread wt;
    std::atomic<int> ran{0};
    const auto t0 = std::chrono::steady_clock::now();

    for (int cycle = 0; cycle < kCycles; ++cycle) {
        wt.start();
        ASSERT_TRUE(wait_postable(wt)) << "cycle " << cycle;
        wt.post([&] { ran.fetch_add(1, std::memory_order_relaxed); });
        EXPECT_TRUE(wt.stop()) << "cycle " << cycle;
    }
    const auto ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
    EXPECT_EQ(ran.load(), kCycles);
    std::printf("    [浸泡] %d 轮 start/stop: %.0f ms (%.0f us/轮)\n", kCycles, ms,
                ms * 1000.0 / kCycles);
}

TEST(WorkThreadSoak, ZeroLossHeavy) {
    UTILS_SOAK_ONLY();
    constexpr int kProducers = 4;
    constexpr int kCycles = 300;

    work_thread wt;
    std::atomic<long long> posted{0};
    std::atomic<long long> executed{0};
    std::atomic<bool> quit{false};

    std::vector<std::thread> producers;
    for (int i = 0; i < kProducers; ++i) {
        producers.emplace_back([&] {
            while (!quit.load(std::memory_order_relaxed)) {
                if (wt.post([&] {
                        executed.fetch_add(1, std::memory_order_relaxed);
                    })) {
                    posted.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }

    for (int cycle = 0; cycle < kCycles; ++cycle) {
        wt.start();
        std::this_thread::sleep_for(1ms);
        (void)wt.stop();
    }

    quit.store(true);
    for (auto &t : producers) {
        t.join();
    }

    wt.start();
    ASSERT_TRUE(wait_postable(wt));
    ASSERT_TRUE(wt.post_blocking([] {}));
    EXPECT_TRUE(wt.stop());

    EXPECT_EQ(posted.load(), executed.load());
    std::printf("    [浸泡] 300 轮重启抖动: 投递 %lld / 执行 %lld\n", posted.load(),
                executed.load());
}
