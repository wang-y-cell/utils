#ifndef UTILS_THREAD_H
#define UTILS_THREAD_H

#include <mutex>
#include <thread>
#include <cassert>
#include <atomic>
#include <memory>
#include <chrono>
#include "event_loop.h"

namespace utils {

class work_thread {
public:
    using clock = std::chrono::steady_clock;
    work_thread() = default;
    work_thread(const work_thread&) = delete;
    work_thread& operator=(const work_thread&) = delete;
    ~work_thread() {
        if(_std_thread.joinable() && _std_thread.get_id() == std::this_thread::get_id()) {
            _std_thread.detach();
            return;
        }
        (void)stop();
    }

    void start() {
        std::lock_guard<std::mutex> lock(_mutex);
        if (_state.load(std::memory_order_acquire) != state::idle) return;  // 已在跑/正在停
        _state.store(state::starting);
        _loop = std::make_shared<event_loop>();
        auto loop = _loop;
        try {
            _std_thread = std::thread([this, loop] {
                tls_current_thread = this;
                loop->run();
                tls_current_thread = nullptr;
            });
        } catch (...) {
            _loop.reset();
            _state.store(state::idle);
            throw;
        }
        // 必须等 run() 真正开始泵送再返回，否则会出现"stop 被吞掉"的竞态：
        //   start() 返回后线程可能还没进 run()；此时 stop() 已把 _running 置 false 并 ++epoch，
        //   随后 run() 又打开 _running、抓取"stop 之后"的 epoch → 永不退出 → join() 卡死。
        while(!loop->is_pumping()) {
            std::this_thread::yield();
        }
        _state.store(state::running);
    }


    bool stop() {
        std::shared_ptr<event_loop> loop_;
        std::thread th;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            //如果在本线程调用stop就返还loop和thread,并发出警告,stop失败
            if(_std_thread.joinable() && _std_thread.get_id() == std::this_thread::get_id()) {
                assert(false && "thread::stop() 不可以在本线程调用");
                return false;
            }
            _state.store(state::stopping);
            loop_ = std::move(_loop);
            th = std::move(_std_thread);
        }
        if(loop_) loop_->stop();
        if(th.joinable()) th.join();
        _state.store(state::idle);
        return true;
    }

    bool post(event_loop::task task) {
        auto loop = loop_snapshot();
        return loop && loop->post(std::move(task));
    }

    bool post_blocking(event_loop::task task) {
        auto loop = loop_snapshot();
        return loop && loop->post_blocking(std::move(task));
    }

    event_loop::timer_id post_delayed(clock::duration delay, event_loop::task task) {
        auto loop = loop_snapshot();
        return loop ? loop->post_delayed(delay, std::move(task)) : 0;
    }

    event_loop::timer_id post_periodic(clock::duration interval, event_loop::task task) {
        auto loop = loop_snapshot();
        return loop ? loop->post_periodic(interval, std::move(task)) : 0;
    }

    void cancel_timer(event_loop::timer_id id) {
        auto loop = loop_snapshot();
        if(loop) loop->cancel_timer(id);
    }
    
    bool is_running() const {
        return _state.load(std::memory_order_acquire) == state::running;
    }

    std::weak_ptr<void> identity() const noexcept {
        return _identity;
    }
private:
    std::shared_ptr<event_loop> loop_snapshot() {
        std::lock_guard<std::mutex> lock(_mutex);
        return _loop;
    }
private:
    enum class state {idle, starting, running, stopping};
    std::mutex _mutex;
    std::thread _std_thread; //线程本体
    std::shared_ptr<event_loop> _loop; //当前线程持有的事件循环
    std::atomic<state> _state{state::idle};
    std::shared_ptr<void> _identity {std::make_shared<char>('\0')};
};


}
#endif
