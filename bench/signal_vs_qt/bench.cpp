// Qt 信号槽 vs utils::signal 的**直连发射**性能对比
//
// 对比口径（两边语义尽量对齐）：
//   Qt  : QObject::connect(..., Qt::DirectConnection) + emit
//   ours: utils::connect(..., connection_type::direct) + sig.emit()
// 两者都是"同线程同步调用槽"，差别只在于各自的实现机制。
//
// 注意：ours 每次发射额外做了「连接表快照 + 读者计数 + 每个槽的接收者存活检查」，
//       Qt 的 DirectConnection 不做接收者存活检查（由 QObject 生命周期保证）。
//       这是两者设计取舍的体现，不是不公平。

#include <QCoreApplication>
#include <QObject>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <vector>

// Qt 把 emit 定义成空宏，会吃掉 utils::signal::emit —— 先取消掉再引入 utils
#undef emit
#include "utils.h"

// ---------------------------------------------------------------------------
// Qt 侧
// ---------------------------------------------------------------------------
class QtSender : public QObject {
    Q_OBJECT
public:
    void fire(int v) { Q_EMIT value(v); }   // Qt 的 emit 是空宏，这里用 Q_EMIT 避免冲突
signals:
    void value(int v);
};

class QtReceiver : public QObject {
    Q_OBJECT
public:
    std::atomic<long long> hits{0};
public slots:
    void on_value(int) { hits.fetch_add(1, std::memory_order_relaxed); }
};

// ---------------------------------------------------------------------------
// utils 侧
// ---------------------------------------------------------------------------
struct MyReceiver {
    std::atomic<long long> hits{0};
    void on_value(int) { hits.fetch_add(1, std::memory_order_relaxed); }
};

// ---------------------------------------------------------------------------
// 计时
// ---------------------------------------------------------------------------
template <class F>
double ns_per_emit(F&& f, long long iters) {
    for (int i = 0; i < 10000; ++i) f();  // 预热
    const auto t0 = std::chrono::steady_clock::now();
    for (long long i = 0; i < iters; ++i) f();
    const double ns = std::chrono::duration<double, std::nano>(
                          std::chrono::steady_clock::now() - t0).count();
    return ns / static_cast<double>(iters);
}

static void report(const char* name, double ours_ns, double qt_ns) {
    std::printf("%-22s ours %8.1f ns/emit | Qt %8.1f ns/emit | ours/Qt = %.2fx\n",
                name, ours_ns, qt_ns, ours_ns / qt_ns);
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);

    // ---- 1 个槽 ----
    {
        QtSender sender;
        QtReceiver qrecv;
        QObject::connect(&sender, &QtSender::value, &qrecv, &QtReceiver::on_value,
                         Qt::DirectConnection);

        utils::signal<int> sig;
        auto mrecv = std::make_shared<MyReceiver>();
        (void)utils::connect(sig, mrecv, &MyReceiver::on_value,
                             utils::connection_type::direct);

        const long long iters = 3000000;
        const double qt_ns = ns_per_emit([&] { sender.fire(1); }, iters);
        const double my_ns = ns_per_emit([&] { sig.emit(1); }, iters);
        report("1 slot (direct)", my_ns, qt_ns);
    }

    // ---- 10 个槽 ----
    {
        constexpr int kSlots = 10;
        QtSender sender;
        std::vector<std::unique_ptr<QtReceiver>> qrecv;
        for (int i = 0; i < kSlots; ++i) {
            qrecv.push_back(std::make_unique<QtReceiver>());
            QObject::connect(&sender, &QtSender::value, qrecv.back().get(),
                             &QtReceiver::on_value, Qt::DirectConnection);
        }

        utils::signal<int> sig;
        std::vector<std::shared_ptr<MyReceiver>> mrecv;
        for (int i = 0; i < kSlots; ++i) {
            mrecv.push_back(std::make_shared<MyReceiver>());
            (void)utils::connect(sig, mrecv.back(), &MyReceiver::on_value,
                                 utils::connection_type::direct);
        }

        const long long iters = 500000;
        const double qt_ns = ns_per_emit([&] { sender.fire(1); }, iters);
        const double my_ns = ns_per_emit([&] { sig.emit(1); }, iters);
        report("10 slots (direct)", my_ns, qt_ns);
        std::printf("%-22s ours %8.1f ns/slot  | Qt %8.1f ns/slot\n", "", my_ns / kSlots,
                    qt_ns / kSlots);
    }

    // ---- utils 空发射参考 ----
    {
        utils::signal<int> sig;
        const long long iters = 3000000;
        const double my_ns = ns_per_emit([&] { sig.emit(1); }, iters);
        std::printf("%-22s ours %8.1f ns/emit (无槽)\n", "0 slot", my_ns);
    }

    return 0;
}

#include "bench.moc"