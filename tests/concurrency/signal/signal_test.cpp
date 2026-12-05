// signal/signal.h 的测试：功能 + 压力
//
// 覆盖：直连/自动/排队/阻塞排队、block_signals、断开（句柄/接收者/全部）、
//      weak 接收者过期、unique 去重、lambda 槽、operator()、重入、异常传播、
//      多线程投递、接收者生命周期
// 压力：大量槽位、并发 connect 去重、emit 抖动、跨线程排队投递
// 浸泡（UTILS_SOAK=1）：百万级 emit 吞吐、长时间连接抖动
//
// 注意：Windows 上 sleep_for(>=1ms) 会被对齐到 15.6ms 系统节拍，轮询一律用 50us。

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "concurrency/signal/signal.h"
#include "concurrency/signal/work_thread.h"

#include <gtest/gtest.h>

namespace {

using namespace std::chrono_literals;
using utils::connection;
using utils::connection_type;
using utils::signal;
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

/// 等待工作线程真正能接活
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

struct Receiver {
    int calls = 0;
    int last = 0;
    std::vector<int> history;

    void on_int(int v) {
        ++calls;
        last = v;
        history.push_back(v);
    }
    void on_noarg() { ++calls; }
    void thrower(int) { throw std::runtime_error("slot boom"); }
};

} // namespace

// ===========================================================================
// 基本发射
// ===========================================================================

TEST(Signal, EmitWithoutSlotsIsNoop) {
    signal<int> sig;
    EXPECT_NO_THROW(sig.emit(1));
}

TEST(Signal, MemberSlotReceivesArguments) {
    signal<int, std::string> sig;
    auto r = std::make_shared<Receiver>();

    std::string got;
    // 用 lambda 捕获参数组合，避免额外依赖
    struct Sub : Receiver {
        std::string s;
        void on(int v, std::string text) {
            on_int(v);
            s = std::move(text);
        }
    };
    auto sub = std::make_shared<Sub>();

    auto c = utils::connect(sig, sub, &Sub::on);
    EXPECT_TRUE(c.connected());

    sig.emit(42, "hello");
    EXPECT_EQ(sub->last, 42);
    EXPECT_EQ(sub->s, "hello");
}

TEST(Signal, MultipleSlotsCalledInInsertionOrder) {
    signal<int> sig;
    std::vector<int> order;

    auto r1 = std::make_shared<Receiver>();
    auto r2 = std::make_shared<Receiver>();

    auto c1 = utils::connect(sig, r1, [&order](int) { order.push_back(1); });
    auto c2 = utils::connect(sig, r2, [&order](int) { order.push_back(2); });
    ASSERT_TRUE(c1.connected());
    ASSERT_TRUE(c2.connected());

    sig.emit(0);
    ASSERT_EQ(order.size(), 2u);
    EXPECT_EQ(order[0], 1);
    EXPECT_EQ(order[1], 2);
}

TEST(Signal, LambdaSlotIsCalled) {
    signal<int> sig;
    auto r = std::make_shared<Receiver>();
    int got = 0;

    auto c = utils::connect(sig, r, [&got](int v) { got = v; });
    ASSERT_TRUE(c.connected());

    sig.emit(7);
    EXPECT_EQ(got, 7);
}

TEST(Signal, WeakReceiverSlotIsCalled) {
    signal<int> sig;
    auto r = std::make_shared<Receiver>();
    std::weak_ptr<Receiver> wr = r;
    int got = 0;

    auto c = utils::connect(sig, wr, [&got](int v) { got = v; });
    ASSERT_TRUE(c.connected());

    sig.emit(9);
    EXPECT_EQ(got, 9);
}

TEST(Signal, OperatorParenEmits) {
    signal<int> sig;
    auto r = std::make_shared<Receiver>();
    int got = 0;

    auto c = utils::connect(sig, r, [&got](int v) { got = v; });
    ASSERT_TRUE(c.connected());

    sig(21);
    EXPECT_EQ(got, 21);
}

TEST(Signal, ConstructorWithInitiallyBlocked) {
    signal<int> sig(true);
    EXPECT_TRUE(sig.signals_blocked());

    signal<int> sig2(false);
    EXPECT_FALSE(sig2.signals_blocked());
}

TEST(Signal, SlotExceptionPropagatesToEmitter) {
    signal<int> sig;
    auto r = std::make_shared<Receiver>();
    auto c = utils::connect(sig, r, &Receiver::thrower);
    ASSERT_TRUE(c.connected());

    EXPECT_THROW(sig.emit(1), std::runtime_error);
}

TEST(Signal, EmitIsReentrant) {
    // 槽里再次 emit 同一个信号：快照 + 读者计数必须扛得住
    signal<int> sig;
    auto r = std::make_shared<Receiver>();
    std::atomic<int> depth{0};
    std::atomic<int> total{0};

    auto c = utils::connect(sig, r, [&](int v) {
        depth.fetch_add(1);
        total.fetch_add(1);
        if (v < 3) {
            sig.emit(v + 1);   // 0 -> 1 -> 2 -> 3，共 4 次调用
        }
        depth.fetch_sub(1);
    });
    ASSERT_TRUE(c.connected());

    EXPECT_NO_THROW(sig.emit(0));
    EXPECT_EQ(total.load(), 4); // 0 -> 1 -> 2 -> 3
}

// ===========================================================================
// 阻塞 / 断开
// ===========================================================================

TEST(Signal, BlockSignalsSkipsEmit) {
    signal<int> sig;
    auto r = std::make_shared<Receiver>();
    auto c = utils::connect(sig, r, &Receiver::on_int);
    ASSERT_TRUE(c.connected());

    sig.block_signals(true);
    sig.emit(1);
    EXPECT_EQ(r->calls, 0);

    sig.block_signals(false);
    sig.emit(2);
    EXPECT_EQ(r->calls, 1);
    EXPECT_EQ(r->last, 2);
}

TEST(Signal, DisconnectStopsSlot) {
    signal<int> sig;
    auto r = std::make_shared<Receiver>();
    auto c = utils::connect(sig, r, &Receiver::on_int);
    ASSERT_TRUE(c.connected());

    sig.emit(1);
    EXPECT_EQ(r->calls, 1);

    c.disconnect();
    EXPECT_FALSE(c.connected());

    sig.emit(2);
    EXPECT_EQ(r->calls, 1) << "断开后不应再被调用";
}

TEST(Signal, SignalDisconnectByHandle) {
    signal<int> sig;
    auto r = std::make_shared<Receiver>();
    auto c = utils::connect(sig, r, &Receiver::on_int);
    ASSERT_TRUE(c.connected());

    sig.disconnect(c);
    sig.emit(1);
    EXPECT_EQ(r->calls, 0);
}

TEST(Signal, ScopedConnectionDisconnectsOnDestruction) {
    signal<int> sig;
    auto r = std::make_shared<Receiver>();

    {
        utils::scoped_connection sc(utils::connect(sig, r, &Receiver::on_int));
        ASSERT_TRUE(sc.connected());
        sig.emit(1);
        EXPECT_EQ(r->calls, 1);
    } // 离开作用域自动断开

    sig.emit(2);
    EXPECT_EQ(r->calls, 1);
}

TEST(Signal, DisconnectByReceiver) {
    signal<int> sig;
    auto r = std::make_shared<Receiver>();
    auto other = std::make_shared<Receiver>();

    (void)utils::connect(sig, r, &Receiver::on_int);
    (void)utils::connect(sig, other, &Receiver::on_int);

    sig.disconnect(r);
    sig.emit(1);

    EXPECT_EQ(r->calls, 0) << "被断开的接收者不应再被调用";
    EXPECT_EQ(other->calls, 1);
}

TEST(Signal, DisconnectAllRemovesEverything) {
    signal<int> sig;
    auto r1 = std::make_shared<Receiver>();
    auto r2 = std::make_shared<Receiver>();

    (void)utils::connect(sig, r1, &Receiver::on_int);
    (void)utils::connect(sig, r2, &Receiver::on_int);

    sig.disconnect_all();
    sig.emit(1);

    EXPECT_EQ(r1->calls, 0);
    EXPECT_EQ(r2->calls, 0);
}

TEST(Signal, ReceiverDestroyedSkipsSlot) {
    signal<int> sig;
    auto r = std::make_shared<Receiver>();
    auto c = utils::connect(sig, r, &Receiver::on_int);
    ASSERT_TRUE(c.connected());

    r.reset(); // 接收者销毁

    // connected() 只反映 connection_state（断开标记），不反映接收者寿命；
    // 真正生效的是 weak_ptr 判活：emit 时必须跳过这个槽。
    EXPECT_NO_THROW(sig.emit(1));
    (void)c;
}

TEST(Signal, SignalDestructorDisconnectsAll) {
    auto r = std::make_shared<Receiver>();
    connection c;
    {
        signal<int> sig;
        c = utils::connect(sig, r, &Receiver::on_int);
        ASSERT_TRUE(c.connected());
    }
    EXPECT_FALSE(c.connected()) << "signal 析构后连接应当失效";
}

TEST(Signal, ExpiredWeakReceiverCannotConnect) {
    signal<int> sig;
    std::weak_ptr<Receiver> wr;
    {
        auto r = std::make_shared<Receiver>();
        wr = r;
    } // 已销毁

    auto c = utils::connect(sig, wr, &Receiver::on_int);
    EXPECT_FALSE(c.connected()) << "过期 weak 接收者不应连上";
}

// ===========================================================================
// unique 去重
// ===========================================================================

TEST(Signal, UniquePreventsDuplicateMemberSlot) {
    signal<int> sig;
    auto r = std::make_shared<Receiver>();

    auto c1 = utils::connect(sig, r, &Receiver::on_int,
                             connection_type::automatic, true);
    auto c2 = utils::connect(sig, r, &Receiver::on_int,
                             connection_type::automatic, true);

    ASSERT_TRUE(c1.connected());
    EXPECT_FALSE(c2.connected()) << "unique 应当拒绝重复连接";

    sig.emit(1);
    EXPECT_EQ(r->calls, 1);
}

TEST(Signal, DuplicateAllowedWithoutUnique) {
    signal<int> sig;
    auto r = std::make_shared<Receiver>();

    auto c1 = utils::connect(sig, r, &Receiver::on_int);
    auto c2 = utils::connect(sig, r, &Receiver::on_int);
    ASSERT_TRUE(c1.connected());
    ASSERT_TRUE(c2.connected());

    sig.emit(1);
    EXPECT_EQ(r->calls, 2);
}

TEST(Signal, UniqueReconnectAfterDisconnect) {
    signal<int> sig;
    auto r = std::make_shared<Receiver>();

    auto c1 = utils::connect(sig, r, &Receiver::on_int,
                             connection_type::automatic, true);
    ASSERT_TRUE(c1.connected());
    c1.disconnect();

    auto c2 = utils::connect(sig, r, &Receiver::on_int,
                             connection_type::automatic, true);
    EXPECT_TRUE(c2.connected()) << "断开之后应当允许重新连接";
}

// ===========================================================================
// 跨线程：queued / automatic / blocking_queued
// ===========================================================================

TEST(Signal, QueuedSlotRunsOnTargetThread) {
    signal<int> sig;
    auto r = std::make_shared<Receiver>();
    work_thread w;
    w.start();
    ASSERT_TRUE(wait_postable(w));

    std::atomic<work_thread *> seen{nullptr};
    std::atomic<int> got{-1};
    auto c = utils::connect(sig, r, [&](int v) {
        seen.store(utils::current_thread());
        got.store(v);
    }, &w, connection_type::queued);
    ASSERT_TRUE(c.connected());

    sig.emit(5);
    EXPECT_TRUE(wait_until([&] { return got.load() == 5; }));
    EXPECT_EQ(seen.load(), &w) << "queued 槽应当跑在目标线程";

    w.stop();
}

TEST(Signal, AutomaticWithoutTargetRunsOnEmitterThread) {
    signal<int> sig;
    auto r = std::make_shared<Receiver>();

    std::atomic<work_thread *> seen{reinterpret_cast<work_thread *>(1)};
    auto c = utils::connect(sig, r, [&](int) { seen.store(utils::current_thread()); });
    ASSERT_TRUE(c.connected());

    sig.emit(1);
    EXPECT_EQ(seen.load(), utils::current_thread());
}

TEST(Signal, BlockingQueuedCompletesBeforeEmitReturns) {
    signal<int> sig;
    auto r = std::make_shared<Receiver>();
    work_thread w;
    w.start();
    ASSERT_TRUE(wait_postable(w));

    std::atomic<int> done{0};
    auto c = utils::connect(sig, r, [&](int) { done.fetch_add(1); }, &w,
                            connection_type::blocking_queued);
    ASSERT_TRUE(c.connected());

    sig.emit(1);
    EXPECT_EQ(done.load(), 1) << "blocking_queued 返回时槽必须已经执行完";

    w.stop();
}

TEST(Signal, QueuedToStoppedThreadIsDropped) {
    signal<int> sig;
    auto r = std::make_shared<Receiver>();
    work_thread w;
    w.start();
    ASSERT_TRUE(wait_postable(w));

    std::atomic<int> done{0};
    auto c = utils::connect(sig, r, [&](int) { done.fetch_add(1); }, &w,
                            connection_type::queued);
    ASSERT_TRUE(c.connected());

    w.stop();

    EXPECT_NO_THROW(sig.emit(1));
    std::this_thread::sleep_for(50ms);
    EXPECT_EQ(done.load(), 0) << "目标线程已停，任务应被丢弃而不是执行";
}

TEST(Signal, EmitFromTargetThreadIsDirect) {
    signal<int> sig;
    auto r = std::make_shared<Receiver>();
    work_thread w;
    w.start();
    ASSERT_TRUE(wait_postable(w));

    std::atomic<int> done{0};
    std::atomic<work_thread *> seen{nullptr};

    auto c = utils::connect(sig, r, [&](int) {
        seen.store(utils::current_thread());
        done.fetch_add(1);
    }, &w, connection_type::automatic);
    ASSERT_TRUE(c.connected());

    // 让 emit 在 worker 线程上发生：automatic + 同线程 → 直接调用
    ASSERT_TRUE(w.post([&] { sig.emit(1); }));
    EXPECT_TRUE(wait_until([&] { return done.load() == 1; }));
    EXPECT_EQ(seen.load(), &w);

    w.stop();
}

// ===========================================================================
// 压力测试（约 1~3 秒）
// ===========================================================================

TEST(SignalStress, ManySlotsManyEmits) {
    constexpr int kSlots = 200;
    constexpr int kEmits = 1000;

    signal<int> sig;
    std::vector<std::shared_ptr<Receiver>> receivers;
    std::atomic<long long> calls{0};

    for (int i = 0; i < kSlots; ++i) {
        receivers.push_back(std::make_shared<Receiver>());
        (void)utils::connect(sig, receivers.back(),
                             [&calls](int) { calls.fetch_add(1, std::memory_order_relaxed); });
    }

    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < kEmits; ++i) {
        sig.emit(i);
    }
    const auto ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - t0)
                        .count();

    const long long expected = static_cast<long long>(kSlots) * kEmits;
    EXPECT_EQ(calls.load(), expected);
    std::printf("    [度量] %d 槽 × %d 次 emit: %.1f ms (%.2f M 调用/s)\n", kSlots,
                kEmits, ms, static_cast<double>(expected) / ms / 1000.0);
}

TEST(SignalStress, UniqueUnderConcurrency) {
    constexpr int kThreads = 8;

    signal<int> sig;
    auto r = std::make_shared<Receiver>();
    std::atomic<int> connected{0};
    std::atomic<int> calls{0};

    // 注意：unique 只对成员函数生效（lambda 没有稳定身份）
    std::vector<std::thread> threads;
    for (int i = 0; i < kThreads; ++i) {
        threads.emplace_back([&] {
            auto c = utils::connect(sig, r, &Receiver::on_int,
                                    connection_type::automatic, true);
            if (c.connected()) {
                connected.fetch_add(1);
            }
        });
    }
    for (auto &t : threads) {
        t.join();
    }

    EXPECT_EQ(connected.load(), 1) << "并发 unique connect 必须只成功一个";
    sig.emit(1);
    EXPECT_EQ(r->calls, 1) << "只应有一个槽被调用";
}

TEST(SignalStress, ConcurrentQuuedDelivery) {
    constexpr int kProducers = 4;
    constexpr int kPerProducer = 2000;

    signal<int> sig;
    auto r = std::make_shared<Receiver>();
    work_thread w;
    w.start();
    ASSERT_TRUE(wait_postable(w));

    std::atomic<long long> delivered{0};
    auto c = utils::connect(sig, r, [&delivered](int) {
        delivered.fetch_add(1, std::memory_order_relaxed);
    }, &w, connection_type::queued);
    ASSERT_TRUE(c.connected());

    std::vector<std::thread> producers;
    for (int p = 0; p < kProducers; ++p) {
        producers.emplace_back([&] {
            for (int i = 0; i < kPerProducer; ++i) {
                sig.emit(i);
            }
        });
    }
    for (auto &t : producers) {
        t.join();
    }

    ASSERT_TRUE(w.post_blocking([] {})); // 屏障：所有已投递任务执行完
    EXPECT_EQ(delivered.load(), static_cast<long long>(kProducers) * kPerProducer);

    w.stop();
}

TEST(SignalStress, ConnectDisconnectChurnWhileEmitting) {
    constexpr int kEmitters = 4;
    constexpr int kEmitsPerThread = 5000;
    constexpr int kChurnCycles = 200;

    signal<int> sig;
    auto r = std::make_shared<Receiver>();
    std::atomic<long long> calls{0};
    std::atomic<bool> stop{false};

    std::vector<std::thread> emitters;
    for (int i = 0; i < kEmitters; ++i) {
        emitters.emplace_back([&] {
            for (int k = 0; k < kEmitsPerThread; ++k) {
                sig.emit(k);
            }
        });
    }

    for (int i = 0; i < kChurnCycles; ++i) {
        auto c = utils::connect(sig, r, [&calls](int) {
            calls.fetch_add(1, std::memory_order_relaxed);
        });
        std::this_thread::sleep_for(50us);
        c.disconnect();
    }

    for (auto &t : emitters) {
        t.join();
    }

    // 只要没崩、计数非零即可（并发下每次 emit 看到的槽集合不同）
    EXPECT_GT(calls.load(), 0);
    std::printf("    [度量] 并发 emit + %d 次连接抖动: 调用 %lld 次\n", kChurnCycles,
                calls.load());
}

TEST(SignalStress, ReceiverLifetimeRace) {
    // 接收者在 emit 期间被销毁：靠 weak_ptr 判活，不允许崩
    signal<int> sig;
    std::atomic<long long> calls{0};
    auto r = std::make_shared<Receiver>();

    (void)utils::connect(sig, r, [&calls](int) {
        calls.fetch_add(1, std::memory_order_relaxed);
    });

    std::vector<std::thread> emitters;
    for (int i = 0; i < 4; ++i) {
        emitters.emplace_back([&] {
            for (int k = 0; k < 20000; ++k) {
                sig.emit(k);
            }
        });
    }
    std::this_thread::sleep_for(2ms);
    r.reset(); // 并发销毁接收者
    for (auto &t : emitters) {
        t.join();
    }
    EXPECT_GE(calls.load(), 0); // 不崩即可
}

// ===========================================================================
// 浸泡测试（默认跳过；UTILS_SOAK=1 才运行）
// ===========================================================================

TEST(SignalSoak, SustainedEmitThroughput) {
    UTILS_SOAK_ONLY();
    constexpr int kSlots = 10;
    constexpr int kEmits = 1000000;

    signal<int> sig;
    std::atomic<long long> calls{0};
    std::vector<std::shared_ptr<Receiver>> receivers;
    for (int i = 0; i < kSlots; ++i) {
        receivers.push_back(std::make_shared<Receiver>());
        (void)utils::connect(sig, receivers.back(),
                             [&calls](int) { calls.fetch_add(1, std::memory_order_relaxed); });
    }

    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < kEmits; ++i) {
        sig.emit(i);
    }
    const auto ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - t0)
                        .count();

    const long long expected = static_cast<long long>(kSlots) * kEmits;
    EXPECT_EQ(calls.load(), expected);
    std::printf("    [浸泡] %d 槽 × %d 次 emit: %.0f ms = %.2f M emit/s (%.1f M 调用/s)\n",
                kSlots, kEmits, ms, kEmits / ms / 1000.0, expected / ms / 1000.0);
}

TEST(SignalSoak, QueuedThroughput) {
    UTILS_SOAK_ONLY();
    constexpr int kEmits = 200000;

    signal<int> sig;
    auto r = std::make_shared<Receiver>();
    work_thread w;
    w.start();
    ASSERT_TRUE(wait_postable(w));

    std::atomic<long long> delivered{0};
    auto c = utils::connect(sig, r, [&delivered](int) {
        delivered.fetch_add(1, std::memory_order_relaxed);
    }, &w, connection_type::queued);
    ASSERT_TRUE(c.connected());

    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < kEmits; ++i) {
        sig.emit(i);
    }
    ASSERT_TRUE(w.post_blocking([] {}));
    const auto ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - t0)
                        .count();

    EXPECT_EQ(delivered.load(), kEmits);
    std::printf("    [浸泡] 跨线程 queued %d 次: %.0f ms (%.2f us/次)\n", kEmits, ms,
                ms * 1000.0 / kEmits);

    w.stop();
}

TEST(SignalSoak, ConnectChurnHeavy) {
    UTILS_SOAK_ONLY();
    constexpr int kCycles = 2000;

    signal<int> sig;
    auto r = std::make_shared<Receiver>();
    std::atomic<long long> calls{0};

    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < kCycles; ++i) {
        auto c = utils::connect(sig, r, [&calls](int) {
            calls.fetch_add(1, std::memory_order_relaxed);
        });
        ASSERT_TRUE(c.connected());
        sig.emit(i);
        c.disconnect();
    }
    const auto ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - t0)
                        .count();

    EXPECT_EQ(calls.load(), kCycles);
    std::printf("    [浸泡] %d 轮 connect/emit/disconnect: %.0f ms (%.0f us/轮)\n",
                kCycles, ms, ms * 1000.0 / kCycles);
}
