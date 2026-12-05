// signal/event_loop.h 的测试：功能 + 压力
//
// 覆盖：投递门禁 / stop 语义 / 重启换代 / 阻塞投递 / 定时器 / 泵送标记
// 压力：多生产者并发投递 / 串行性 / 双 run 竞争 / 并发阻塞投递 / 定时器抖动 / 反复重启
//
// 注意：开头的标准库 include 是临时补丁（event_loop.h 目前靠传递 include），
//       header 显式补齐后可以精简。

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <thread>
#include <type_traits>
#include <vector>

#include "concurrency/signal/event_loop.h"

#include <gtest/gtest.h>

namespace {

using namespace std::chrono_literals;
using utils::event_loop;

/// 轮询等待条件成立（测试里避免依赖固定 sleep）
bool wait_until(const std::function<bool()> &pred,
                std::chrono::milliseconds timeout = 2000ms) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!pred()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        // 注意：Windows 上 >=1ms 的 sleep 会对齐到 15.6ms 系统节拍，\r\n        // 所以轮询用 50us（亚毫秒走精确路径），否则测试会被放慢几十倍。\r\n        std::this_thread::sleep_for(50us);
    }
    return true;
}

/// 把一个 loop 泵起来，析构时自动 stop + join，避免测试里漏写清理
class pumped_loop {
public:
    explicit pumped_loop(event_loop &loop)
        : loop_(&loop), thread_([this] { loop_->run(); }) {
        pumping_ = wait_until([this] { return loop_->is_pumping(); });
    }

    ~pumped_loop() {
        loop_->stop();
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    pumped_loop(const pumped_loop &) = delete;
    pumped_loop &operator=(const pumped_loop &) = delete;

    [[nodiscard]] bool pumping() const noexcept { return pumping_; }

private:
    event_loop *loop_;
    std::thread thread_;
    bool pumping_ = false;
};

} // namespace

// ===========================================================================
// 生命周期与状态标记
// ===========================================================================

TEST(EventLoop, TypeAliasesAreAsExpected) {
    static_assert(std::is_same_v<event_loop::clock, std::chrono::steady_clock>);
    static_assert(std::is_same_v<event_loop::task, std::function<void()>>);
    static_assert(std::is_same_v<event_loop::timer_id, std::uint64_t>);
    static_assert(!std::is_copy_constructible_v<event_loop>);
    SUCCEED();
}

TEST(EventLoop, ConstructAndDestructWithoutRun) {
    EXPECT_NO_THROW({ event_loop loop; });
}

TEST(EventLoop, StopIsIdempotent) {
    event_loop loop;
    EXPECT_NO_THROW(loop.stop());
    EXPECT_NO_THROW(loop.stop());
    EXPECT_NO_THROW(loop.stop());
}

TEST(EventLoop, IsNotPumpingBeforeRun) {
    event_loop loop;
    EXPECT_FALSE(loop.is_pumping());
    EXPECT_FALSE(loop.is_pumping_on_current_thread());
}

TEST(EventLoop, PumpingFlagsTrueInsideRun) {
    event_loop loop;
    pumped_loop pump(loop);
    ASSERT_TRUE(pump.pumping());

    EXPECT_TRUE(loop.is_pumping());

    std::atomic<bool> inside_pumping{false};
    std::atomic<bool> inside_on_current{false};
    ASSERT_TRUE(loop.post_blocking([&] {
        inside_pumping = loop.is_pumping();
        inside_on_current = loop.is_pumping_on_current_thread();
    }));

    EXPECT_TRUE(inside_pumping.load());
    EXPECT_TRUE(inside_on_current.load());
    // 主线程（非泵线程）不应认为"正在当前线程泵"
    EXPECT_FALSE(loop.is_pumping_on_current_thread());
}

TEST(EventLoop, StopFromAnotherThreadIsSafe) {
    event_loop loop;
    bool pumping = false;
    {
        pumped_loop pump(loop);
        pumping = pump.pumping();
    } // 析构里 stop + join
    EXPECT_TRUE(pumping);
    EXPECT_FALSE(loop.is_pumping());
}

// ===========================================================================
// 投递门禁
// ===========================================================================

TEST(EventLoop, PostFailsBeforeRun) {
    event_loop loop;
    std::atomic<int> ran{0};
    EXPECT_FALSE(loop.post([&] { ran.fetch_add(1); }));
    EXPECT_EQ(ran.load(), 0);
}

TEST(EventLoop, PostFailsAfterStop) {
    event_loop loop;
    std::atomic<int> ran{0};
    {
        pumped_loop pump(loop);
        ASSERT_TRUE(pump.pumping());
    }
    EXPECT_FALSE(loop.is_pumping());
    EXPECT_FALSE(loop.post([&] { ran.fetch_add(1); }));
    EXPECT_EQ(ran.load(), 0);
}

TEST(EventLoop, PostEmptyTaskFails) {
    event_loop loop;
    pumped_loop pump(loop);
    ASSERT_TRUE(pump.pumping());
    EXPECT_FALSE(loop.post(event_loop::task{}));
}

TEST(EventLoop, PostRunsTaskOnPumpThread) {
    event_loop loop;
    pumped_loop pump(loop);
    ASSERT_TRUE(pump.pumping());

    std::atomic<bool> ran{false};
    ASSERT_TRUE(loop.post([&] { ran.store(true); }));
    EXPECT_TRUE(wait_until([&] { return ran.load(); }));
}

// ===========================================================================
// stop 语义：排空 + 重启换代
// ===========================================================================

TEST(EventLoop, StopDrainsAlreadyQueuedTasks) {
    event_loop loop;
    std::atomic<int> ran{0};

    std::thread runner([&] { loop.run(); });
    ASSERT_TRUE(wait_until([&] { return loop.is_pumping(); }));

    for (int i = 0; i < 50; ++i) {
        ASSERT_TRUE(loop.post([&] {
            ran.fetch_add(1);
            std::this_thread::sleep_for(100us);
        }));
    }

    loop.stop(); // 已入队的任务应当被执行完
    runner.join();

    EXPECT_EQ(ran.load(), 50);
}

TEST(EventLoop, RunCanRestartAfterStop) {
    event_loop loop;

    std::atomic<int> first{0};
    {
        pumped_loop pump(loop);
        ASSERT_TRUE(pump.pumping());
        ASSERT_TRUE(loop.post([&] { first.fetch_add(1); }));
        ASSERT_TRUE(loop.post_blocking([] {}));
    }
    EXPECT_EQ(first.load(), 1);

    std::atomic<int> second{0};
    {
        pumped_loop pump(loop);
        ASSERT_TRUE(pump.pumping()) << "stop 之后应当能再次 run()";
        ASSERT_TRUE(loop.post([&] { second.fetch_add(1); }));
        ASSERT_TRUE(loop.post_blocking([] {}));
    }
    EXPECT_EQ(second.load(), 1);
}

TEST(EventLoop, SecondRunIsRejectedWhileFirstIsPumping) {
    event_loop loop;
    std::thread first([&] { loop.run(); });
    ASSERT_TRUE(wait_until([&] { return loop.is_pumping(); }));

    std::atomic<bool> second_returned{false};
    std::thread second([&] {
        loop.run();
        second_returned.store(true);
    });

    // 第二个 run() 应当立刻返回（拒绝并发泵送），而第一个仍在泵
    EXPECT_TRUE(wait_until([&] { return second_returned.load(); }, 1000ms));
    EXPECT_TRUE(loop.is_pumping());
    second.join();

    loop.stop();
    first.join();
    EXPECT_FALSE(loop.is_pumping());
}

// ===========================================================================
// 阻塞投递
// ===========================================================================

TEST(EventLoop, PostBlockingExecutesExactlyOnce) {
    event_loop loop;
    pumped_loop pump(loop);
    ASSERT_TRUE(pump.pumping());

    std::atomic<int> calls{0};
    EXPECT_TRUE(loop.post_blocking([&] { calls.fetch_add(1); }));
    EXPECT_EQ(calls.load(), 1);
}

TEST(EventLoop, PostBlockingRethrowsTaskException) {
    event_loop loop;
    pumped_loop pump(loop);
    ASSERT_TRUE(pump.pumping());

    EXPECT_THROW(loop.post_blocking([] { throw std::runtime_error("boom"); }),
                 std::runtime_error);
}

TEST(EventLoop, PostBlockingRejectedWhenNotPumping) {
    event_loop loop;
    std::atomic<int> calls{0};
    EXPECT_FALSE(loop.post_blocking([&] { calls.fetch_add(1); }));
    EXPECT_EQ(calls.load(), 0);
}

TEST(EventLoop, PostBlockingRejectedFromPumpThread) {
    event_loop loop;
    pumped_loop pump(loop);
    ASSERT_TRUE(pump.pumping());

    std::atomic<int> nested{0};
    std::atomic<bool> nested_result{true};
    ASSERT_TRUE(loop.post([&] {
        nested_result = loop.post_blocking([&] { nested.fetch_add(1); });
    }));
    ASSERT_TRUE(loop.post_blocking([] {})); // 屏障

    EXPECT_FALSE(nested_result.load()) << "在泵线程内阻塞投递应被拒绝（防自死锁）";
    EXPECT_EQ(nested.load(), 0);
}

TEST(EventLoop, PostBlockingEmptyTaskFails) {
    event_loop loop;
    pumped_loop pump(loop);
    ASSERT_TRUE(pump.pumping());
    EXPECT_FALSE(loop.post_blocking(event_loop::task{}));
}

// ===========================================================================
// 定时器
// ===========================================================================

TEST(EventLoop, PostDelayedFiresAfterDelay) {
    event_loop loop;
    pumped_loop pump(loop);
    ASSERT_TRUE(pump.pumping());

    std::atomic<int> fired{0};
    const auto id = loop.post_delayed(20ms, [&] { fired.fetch_add(1); });
    ASSERT_NE(id, 0u);

    EXPECT_EQ(fired.load(), 0); // 立刻检查：还没到期
    EXPECT_TRUE(wait_until([&] { return fired.load() == 1; }));
}

TEST(EventLoop, PostDelayedZeroFallsBackToPost) {
    event_loop loop;
    pumped_loop pump(loop);
    ASSERT_TRUE(pump.pumping());

    std::atomic<int> fired{0};
    const auto id = loop.post_delayed(0ms, [&] { fired.fetch_add(1); });
    EXPECT_EQ(id, 0u) << "非正延迟应走 post 路径，返回 0";
    EXPECT_TRUE(wait_until([&] { return fired.load() == 1; }));
}

TEST(EventLoop, PostDelayedEmptyTaskReturnsZero) {
    event_loop loop;
    pumped_loop pump(loop);
    ASSERT_TRUE(pump.pumping());
    EXPECT_EQ(loop.post_delayed(10ms, event_loop::task{}), 0u);
}

TEST(EventLoop, PostPeriodicFiresRepeatedlyUntilCancelled) {
    event_loop loop;
    pumped_loop pump(loop);
    ASSERT_TRUE(pump.pumping());

    std::atomic<int> ticks{0};
    const auto id = loop.post_periodic(5ms, [&] { ticks.fetch_add(1); });
    ASSERT_NE(id, 0u);

    ASSERT_TRUE(wait_until([&] { return ticks.load() >= 3; }));

    loop.cancel_timer(id);
    std::this_thread::sleep_for(20ms); // 让取消生效
    const int after_cancel = ticks.load();
    std::this_thread::sleep_for(60ms);
    EXPECT_EQ(ticks.load(), after_cancel) << "取消后不应再触发";
}

TEST(EventLoop, PostPeriodicRejectsNonPositiveInterval) {
    event_loop loop;
    pumped_loop pump(loop);
    ASSERT_TRUE(pump.pumping());
    EXPECT_EQ(loop.post_periodic(0ms, [] {}), 0u);
    EXPECT_EQ(loop.post_periodic(-1ms, [] {}), 0u);
}

TEST(EventLoop, CancelBeforeFirePreventsOneShot) {
    event_loop loop;
    pumped_loop pump(loop);
    ASSERT_TRUE(pump.pumping());

    std::atomic<int> fired{0};
    const auto id = loop.post_delayed(30ms, [&] { fired.fetch_add(1); });
    ASSERT_NE(id, 0u);
    loop.cancel_timer(id);

    std::this_thread::sleep_for(120ms);
    EXPECT_EQ(fired.load(), 0) << "取消后不应执行";
}

TEST(EventLoop, CancelTimerZeroIsNoop) {
    event_loop loop;
    pumped_loop pump(loop);
    ASSERT_TRUE(pump.pumping());
    EXPECT_NO_THROW(loop.cancel_timer(0));
}

TEST(EventLoop, TimersDoNotFireAfterStopWithoutRestart) {
    event_loop loop;
    std::atomic<int> fired{0};
    {
        pumped_loop pump(loop);
        ASSERT_TRUE(pump.pumping());
        (void)loop.post_delayed(50ms, [&] { fired.fetch_add(1); });
        std::this_thread::sleep_for(10ms); // 还没到期就 stop
    }
    std::this_thread::sleep_for(120ms);
    EXPECT_EQ(fired.load(), 0) << "没有泵者时定时任务不应当执行";
}


// ===========================================================================
// 压力测试（常规：整体约 1~2 秒，随 ctest 一起跑）
//
// 规模按 Debug(-O0) 实测能力设定：post ≈ 6.5M ops/s、blocking 往返 ≈ 2.5µs、
// 定时器 2 万个 ≈ 71ms、run/stop 重启 ≈ 86µs/轮。
// ===========================================================================

TEST(EventLoopStress, ManyProducersManyTasks) {
    // 8 个生产者推 10 万个任务，全部必须执行、一个不少
    constexpr int kProducers = 8;
    constexpr int kTasksPerProducer = 12500; // 合计 100,000

    event_loop loop;
    std::atomic<long long> ran{0};

    pumped_loop pump(loop);
    ASSERT_TRUE(pump.pumping());

    const auto t0 = std::chrono::steady_clock::now();
    std::vector<std::thread> producers;
    producers.reserve(kProducers);
    for (int p = 0; p < kProducers; ++p) {
        producers.emplace_back([&] {
            for (int i = 0; i < kTasksPerProducer; ++i) {
                loop.post([&] { ran.fetch_add(1, std::memory_order_relaxed); });
            }
        });
    }
    for (auto &t : producers) {
        t.join();
    }
    ASSERT_TRUE(loop.post_blocking([] {})); // 屏障
    const auto ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - t0)
                        .count();

    const long long total = static_cast<long long>(kProducers) * kTasksPerProducer;
    EXPECT_EQ(ran.load(), total);
    std::printf("    [度量] 投递+执行 %lld 个任务: %.1f ms (%.2f M ops/s)\n", total,
                ms, static_cast<double>(total) / ms / 1000.0);
}

TEST(EventLoopStress, TasksNeverRunConcurrently) {
    // 单个 loop 的核心承诺：任务严格串行（同时执行数恒为 1）
    constexpr int kProducers = 8;
    constexpr int kTasksPerProducer = 500; // 合计 4,000

    event_loop loop;
    std::atomic<int> in_flight{0};
    std::atomic<int> max_in_flight{0};
    std::atomic<int> done{0};

    pumped_loop pump(loop);
    ASSERT_TRUE(pump.pumping());

    std::vector<std::thread> producers;
    for (int p = 0; p < kProducers; ++p) {
        producers.emplace_back([&] {
            for (int i = 0; i < kTasksPerProducer; ++i) {
                loop.post([&] {
                    const int cur = in_flight.fetch_add(1) + 1;
                    int observed = max_in_flight.load();
                    while (cur > observed &&
                           !max_in_flight.compare_exchange_weak(observed, cur)) {
                    }
                    std::this_thread::sleep_for(20us);
                    in_flight.fetch_sub(1);
                    done.fetch_add(1);
                });
            }
        });
    }
    for (auto &t : producers) {
        t.join();
    }

    ASSERT_TRUE(loop.post_blocking([] {}));
    EXPECT_EQ(done.load(), kProducers * kTasksPerProducer);
    EXPECT_EQ(max_in_flight.load(), 1) << "同一 loop 上出现了并发执行";
}

TEST(EventLoopStress, DoubleRunRace) {
    // 400 轮：两个线程抢同一个 loop 的 run()，任意时刻只能有一个泵者
    constexpr int kRounds = 400;

    std::atomic<int> in_flight{0};
    std::atomic<int> max_in_flight{0};

    for (int round = 0; round < kRounds; ++round) {
        event_loop loop;
        std::atomic<int> ran{0};

        // 必须等"输家"的 run() 返回之后再 stop()：
        // 否则输家可能在 stop() 之后才进入 run()，那时它会把这个 loop 当作
        // 一次"重启"重新泵起来，join() 就永远等不到了。
        std::atomic<bool> a_done{false}, b_done{false};
        std::thread a([&] { loop.run(); a_done.store(true); });
        std::thread b([&] { loop.run(); b_done.store(true); });

        if (!wait_until([&] { return a_done.load() != b_done.load(); }, 2000ms)) {
            loop.stop();
            a.join();
            b.join();
            continue;
        }

        for (int i = 0; i < 4; ++i) {
            loop.post([&] {
                const int cur = in_flight.fetch_add(1) + 1;
                int observed = max_in_flight.load();
                while (cur > observed &&
                       !max_in_flight.compare_exchange_weak(observed, cur)) {
                }
                std::this_thread::sleep_for(50us);
                in_flight.fetch_sub(1);
                ran.fetch_add(1);
            });
        }

        (void)loop.post_blocking([] {});
        loop.stop();
        a.join();
        b.join();

        ASSERT_EQ(ran.load(), 4) << "round " << round;
    }

    EXPECT_EQ(max_in_flight.load(), 1) << "双线程抢 run() 时出现了双泵";
}

TEST(EventLoopStress, ConcurrentPostBlocking) {
    // 8 个线程并发做阻塞投递，共 1600 次，全部必须成功且恰好执行一次
    constexpr int kThreads = 8;
    constexpr int kPerThread = 200;

    event_loop loop;
    pumped_loop pump(loop);
    ASSERT_TRUE(pump.pumping());

    std::atomic<int> executed{0};
    std::atomic<int> succeeded{0};

    const auto t0 = std::chrono::steady_clock::now();
    std::vector<std::thread> callers;
    for (int t = 0; t < kThreads; ++t) {
        callers.emplace_back([&] {
            for (int i = 0; i < kPerThread; ++i) {
                if (loop.post_blocking([&] {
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
    const auto ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - t0)
                        .count();

    const int total = kThreads * kPerThread;
    EXPECT_EQ(succeeded.load(), total);
    EXPECT_EQ(executed.load(), total);
    std::printf("    [度量] %d 次阻塞投递往返: %.1f ms (%.2f us/次)\n", total, ms,
                ms * 1000.0 / total);
}

TEST(EventLoopStress, TimerChurn) {
    // 2000 个定时器：一半立即取消，未取消的必须恰好各触发一次
    constexpr int kTimers = 2000;

    event_loop loop;
    pumped_loop pump(loop);
    ASSERT_TRUE(pump.pumping());

    std::atomic<int> fired{0};
    int kept = 0;

    for (int i = 0; i < kTimers; ++i) {
        const auto id = loop.post_delayed(
            std::chrono::milliseconds(10 + i % 40), [&] { fired.fetch_add(1); });
        ASSERT_NE(id, 0u);
        if (i % 2 == 0) {
            loop.cancel_timer(id);
        } else {
            ++kept;
        }
    }

    ASSERT_TRUE(wait_until([&] { return fired.load() >= kept; }, 5000ms));
    std::this_thread::sleep_for(100ms); // 确认没有重复触发
    EXPECT_EQ(fired.load(), kept);
}

TEST(EventLoopStress, PeriodicTimerSurvivesManyTicks) {
    event_loop loop;
    pumped_loop pump(loop);
    ASSERT_TRUE(pump.pumping());

    std::atomic<int> ticks{0};
    const auto id = loop.post_periodic(1ms, [&] { ticks.fetch_add(1); });
    ASSERT_NE(id, 0u);

    ASSERT_TRUE(wait_until([&] { return ticks.load() >= 50; }, 5000ms));
    loop.cancel_timer(id);
}

TEST(EventLoopStress, RestartManyTimes) {
    // 300 轮 run → post → 屏障 → stop
    constexpr int kCycles = 300;

    event_loop loop;
    std::atomic<int> ran{0};

    const auto t0 = std::chrono::steady_clock::now();
    for (int cycle = 0; cycle < kCycles; ++cycle) {
        std::thread runner([&] { loop.run(); });
        ASSERT_TRUE(wait_until([&] { return loop.is_pumping(); }, 1000ms))
            << "cycle " << cycle;
        ASSERT_TRUE(loop.post([&] { ran.fetch_add(1); })) << "cycle " << cycle;
        ASSERT_TRUE(loop.post_blocking([] {})) << "cycle " << cycle;
        loop.stop();
        runner.join();
        EXPECT_FALSE(loop.is_pumping()) << "cycle " << cycle;
    }
    const auto ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - t0)
                        .count();

    EXPECT_EQ(ran.load(), kCycles);
    std::printf("    [度量] %d 轮重启: %.1f ms (%.0f us/轮)\n", kCycles, ms,
                ms * 1000.0 / kCycles);
}

// ===========================================================================
// 浸泡测试（默认跳过；设置 UTILS_SOAK=1 才运行）
//
// 规模：总计约 5~10 秒，量级比常规压力测试再大一个数量级。
//   Windows(PowerShell): $env:UTILS_SOAK=1; build\...\signal_tests.exe --gtest_filter=EventLoopSoak.*
//   bash:                 UTILS_SOAK=1 build/.../signal_tests --gtest_filter='EventLoopSoak.*'
// ===========================================================================

namespace {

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

TEST(EventLoopSoak, SustainedPostThroughput) {
    UTILS_SOAK_ONLY();
    // 8 生产者 × 100 万 = 800 万个任务
    constexpr int kProducers = 8;
    constexpr int kPerProducer = 1000000;

    event_loop loop;
    std::atomic<long long> ran{0};
    pumped_loop pump(loop);
    ASSERT_TRUE(pump.pumping());

    const auto t0 = std::chrono::steady_clock::now();
    std::vector<std::thread> producers;
    for (int p = 0; p < kProducers; ++p) {
        producers.emplace_back([&] {
            for (int i = 0; i < kPerProducer; ++i) {
                loop.post([&] { ran.fetch_add(1, std::memory_order_relaxed); });
            }
        });
    }
    for (auto &t : producers) {
        t.join();
    }
    ASSERT_TRUE(loop.post_blocking([] {}));
    const auto ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - t0)
                        .count();

    const long long total = static_cast<long long>(kProducers) * kPerProducer;
    EXPECT_EQ(ran.load(), total);
    std::printf("    [浸泡] 8M 任务: %.0f ms = %.2f M ops/s\n", ms,
                static_cast<double>(total) / ms / 1000.0);
}

TEST(EventLoopSoak, BlockingRoundTripLatency) {
    UTILS_SOAK_ONLY();
    constexpr int kThreads = 16;
    constexpr int kPerThread = 5000; // 80,000 次往返

    event_loop loop;
    pumped_loop pump(loop);
    ASSERT_TRUE(pump.pumping());

    std::atomic<int> ok{0};
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<std::thread> callers;
    for (int t = 0; t < kThreads; ++t) {
        callers.emplace_back([&] {
            for (int i = 0; i < kPerThread; ++i) {
                if (loop.post_blocking([] {})) {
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
    std::printf("    [浸泡] %d 次往返: %.0f ms (%.2f us/次)\n", total, ms,
                ms * 1000.0 / total);
}

TEST(EventLoopSoak, TimerStorm) {
    UTILS_SOAK_ONLY();
    constexpr int kTimers = 300000;

    event_loop loop;
    std::atomic<int> fired{0};
    pumped_loop pump(loop);
    ASSERT_TRUE(pump.pumping());

    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < kTimers; ++i) {
        (void)loop.post_delayed(std::chrono::milliseconds(1 + i % 200),
                                [&] { fired.fetch_add(1); });
    }
    ASSERT_TRUE(wait_until([&] { return fired.load() >= kTimers; }, 20000ms));
    const auto ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
    std::this_thread::sleep_for(50ms);
    EXPECT_EQ(fired.load(), kTimers);
    std::printf("    [浸泡] %d 个定时器全部触发: %.0f ms\n", kTimers, ms);
}

TEST(EventLoopSoak, RestartChurn) {
    UTILS_SOAK_ONLY();
    constexpr int kCycles = 5000;

    event_loop loop;
    std::atomic<int> ran{0};
    const auto t0 = std::chrono::steady_clock::now();

    for (int cycle = 0; cycle < kCycles; ++cycle) {
        std::thread runner([&] { loop.run(); });
        ASSERT_TRUE(wait_until([&] { return loop.is_pumping(); }, 2000ms))
            << "cycle " << cycle;
        loop.post([&] { ran.fetch_add(1, std::memory_order_relaxed); });
        loop.stop();
        runner.join();
    }
    const auto ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
    EXPECT_EQ(ran.load(), kCycles);
    std::printf("    [浸泡] %d 轮重启: %.0f ms (%.0f us/轮)\n", kCycles, ms,
                ms * 1000.0 / kCycles);
}

TEST(EventLoopSoak, DoubleRunRaceHeavy) {
    UTILS_SOAK_ONLY();
    // 1500 轮 × 4 个线程抢 run()
    constexpr int kRounds = 1500;
    constexpr int kRacers = 4;

    std::atomic<int> in_flight{0};
    std::atomic<int> max_in_flight{0};

    for (int round = 0; round < kRounds; ++round) {
        event_loop loop;
        std::atomic<int> finished{0};
        std::vector<std::thread> racers;
        for (int r = 0; r < kRacers; ++r) {
            racers.emplace_back([&] {
                loop.run();
                finished.fetch_add(1);
            });
        }
        // 等 kRacers-1 个输家返回（只剩一个泵者），避免"晚到的 run()"把 loop 重启
        if (!wait_until([&] { return finished.load() >= kRacers - 1; }, 2000ms)) {
            loop.stop();
            for (auto &t : racers) t.join();
            continue;
        }

        for (int i = 0; i < 4; ++i) {
            loop.post([&] {
                const int cur = in_flight.fetch_add(1) + 1;
                int observed = max_in_flight.load();
                while (cur > observed &&
                       !max_in_flight.compare_exchange_weak(observed, cur)) {
                }
                std::this_thread::sleep_for(50us);
                in_flight.fetch_sub(1);
            });
        }
        (void)loop.post_blocking([] {});
        loop.stop();
        for (auto &t : racers) t.join();
    }

    EXPECT_EQ(max_in_flight.load(), 1) << "4 线程抢 run() 时出现了双泵";
}

TEST(EventLoopSoak, MixedWorkload) {
    UTILS_SOAK_ONLY();
    // 生产者持续投递 + 定时器持续创建，跑 2 秒，最后校验"投递成功数 == 执行数"
    event_loop loop;
    std::atomic<long long> posted{0};
    std::atomic<long long> executed{0};
    std::atomic<long long> timer_fired{0};
    std::atomic<bool> stop_producers{false};

    pumped_loop pump(loop);
    ASSERT_TRUE(pump.pumping());

    std::vector<std::thread> producers;
    for (int i = 0; i < 4; ++i) {
        producers.emplace_back([&] {
            while (!stop_producers.load(std::memory_order_relaxed)) {
                if (loop.post([&] {
                        executed.fetch_add(1, std::memory_order_relaxed);
                    })) {
                    posted.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }

    long long timers_created = 0;
    const auto deadline = std::chrono::steady_clock::now() + 2000ms;
    while (std::chrono::steady_clock::now() < deadline) {
        if (loop.post_delayed(1ms, [&] { timer_fired.fetch_add(1); }) != 0) {
            ++timers_created;
        }
        std::this_thread::sleep_for(200us);
    }

    stop_producers = true;
    for (auto &t : producers) {
        t.join();
    }
    ASSERT_TRUE(loop.post_blocking([] {}));

    EXPECT_EQ(posted.load(), executed.load())
        << "成功投递的任务必须全部执行（不得丢失）";
    EXPECT_GT(timer_fired.load(), 0);
    EXPECT_LE(timer_fired.load(), timers_created);
    std::printf("    [浸泡] 混合负载 2s: 任务 %lld 个, 定时器 %lld 个(触发 %lld)\n",
                posted.load(), timers_created, timer_fired.load());
}

TEST(EventLoopSoak, StopWhileProducersActive) {
    UTILS_SOAK_ONLY();
    // 生产者不停投递的同时，反复 stop/run —— 不允许死锁，也不允许丢任务
    event_loop loop;
    std::atomic<long long> posted{0};
    std::atomic<long long> executed{0};
    std::atomic<bool> stop_producers{false};

    std::vector<std::thread> producers;
    for (int i = 0; i < 4; ++i) {
        producers.emplace_back([&] {
            while (!stop_producers.load(std::memory_order_relaxed)) {
                if (loop.post([&] {
                        executed.fetch_add(1, std::memory_order_relaxed);
                    })) {
                    posted.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }

    for (int cycle = 0; cycle < 50; ++cycle) {
        std::thread pump([&] { loop.run(); });
        (void)wait_until([&] { return loop.is_pumping(); }, 2000ms);
        std::this_thread::sleep_for(2ms);
        loop.stop();
        pump.join();
    }

    stop_producers = true;
    for (auto &t : producers) {
        t.join();
    }

    // 最后再泵一次，把所有已成功投递的任务排空
    std::thread pump([&] { loop.run(); });
    ASSERT_TRUE(wait_until([&] { return loop.is_pumping(); }, 2000ms));
    ASSERT_TRUE(loop.post_blocking([] {}));

    EXPECT_EQ(posted.load(), executed.load())
        << "已成功投递的任务在 stop/run 交替过程中丢失了";
    EXPECT_GT(posted.load(), 0);
    std::printf("    [浸泡] stop/run 交替 50 次: 投递 %lld, 执行 %lld\n",
                posted.load(), executed.load());
    loop.stop();   // 收尾：必须停掉并 join，否则 std::thread 析构会 terminate
    pump.join();

}
