#ifndef EVENT_LOOP_H
#define EVENT_LOOP_H

#include <chrono>
#include <functional>
#include <mutex>
#include <queue>
#include <unordered_set>
#include <condition_variable>

#include "fwd.h"


namespace utils {


namespace detail {

struct event_loop_pump_scope {
	event_loop *self; //当前正在泵的event_loop
	event_loop *prev_pumping; //之前正在泵的event_loop
	explicit event_loop_pump_scope(event_loop *loop) noexcept;
	~event_loop_pump_scope();
	event_loop_pump_scope(const event_loop_pump_scope &) = delete;
	event_loop_pump_scope &operator=(const event_loop_pump_scope &) = delete;
};

}

//在某个线程上按顺序执行别人投递过来的任务"的执行器
// 它不创建线程，也不拥有线程
class event_loop {
public:
    using clock = std::chrono::steady_clock;
    using task = std::function<void()>;
    using timer_id = std::uint64_t;

    event_loop() = default;
    event_loop(const event_loop&) = delete;
    event_loop &operator=(const event_loop&) = delete;

    ~event_loop() {stop();}

    //stop执行后会将任务队列中的剩余任务全部执行完,没有到时间的定时任务全部清空
    void stop() {
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _running = false;
            ++_stop_epoch;
            _timers = {};
            _cancelled.clear();
        }
        _cv.notify_all();
    }

    //开始运行事件循环
    //stop之后可以继续run开启
    void run() {
        std::uint64_t epoch = 0; //本次run的对_stop_epoch的快照

        std::unique_lock<std::mutex> lc(_mutex);
        if(is_pumping()) return;
        detail::event_loop_pump_scope pump(this);
        _run_stop = std::stop_source{}; //// 新的一代泵送，换一个干净的 stop 状态
        _running = true;
        epoch = _stop_epoch;
        lc.unlock();

        while(true) {
            task task_;
            {
                std::unique_lock<std::mutex> lock(_mutex);
                while(true) {
                    flush_due_timers_unlocked();
                    if(!_tasks.empty()) {
                        task_ = std::move(_tasks.front());
                        _tasks.pop();
                        break;
                    }
                    if(_stop_epoch != epoch) {
                        return;
                    }
                    //如果有定时任务,就将程序挂起等到下一个时间点或者有任务
                    if(!_timers.empty()) {
                        const auto when = _timers.top()._when;
                        _cv.wait_until(lock, when, [this, when, epoch]() {
                            return !_running || _stop_epoch != epoch ||
                                !_tasks.empty() || (!_timers.empty() && _timers.top()._when < when);
                        });
                    } else {
                        _cv.wait(lock, [this, epoch]() {
                            return !_running || _stop_epoch != epoch ||
                                !_tasks.empty() || !_timers.empty();
                        });
                    }
                }
            }
            if(task_) {
                try{
                    task_();
                } catch(...) {

                }
            }
        }
    }


    //将任务投递到任务队列中,如果_running为false,就放弃投递
    bool post(task task_) {return post_impl(std::move(task_));}

    //阻塞投递：成功入队则等待执行完成
    //当前线程正在泵本 loop 时拒绝（防自死锁）；目标未泵时失败
    bool post_blocking(task task_) {
        if(!task_) 
            return false;
        //如果当前任务投递的事件循环在当前线程就退出
        if(tls_current_loop == this)
            return false;
        if(!is_pumping())
            return false;
        //执行的任务状态,可以从这里获得任务执行的情况,是否结束,锁,异常
        auto state = std::make_shared<blocking_post_state>();
        std::stop_token token;
        bool queued = false; //是否投递阻塞任务
        auto func = [task_ = std::move(task_), state]() mutable {
           //此处是执行的任务,以及任务状态定义
            {
                std::lock_guard<std::mutex> lock(state->_mutex);
                if(state->_st == blocking_post_state::phase::cancelled)
                    return;
                state->_st = blocking_post_state::phase::running;
            }
            try {
                task_();
            }catch(...) {
                std::lock_guard<std::mutex> lock(state->_mutex);
                state->error = std::current_exception();
                state->_st = blocking_post_state::phase::done;
                state->_cv.notify_one();
                return;
            }
            std::lock_guard<std::mutex> lock(state->_mutex);
            state->_st = blocking_post_state::phase::done;
            state->_cv.notify_one(); 
        };
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if(!_running || !is_pumping()) return false;
            token = _run_stop.get_token();
            _tasks.push(func);
            queued = true;
        }
        if(!queued)return false;
        _cv.notify_one();

        using phase = blocking_post_state::phase;
        std::unique_lock<std::mutex> lock(state->_mutex);

        for(;;) {
            //开始等待
            if(state->_cv.wait(lock, token, [&]{
                return state->_st == phase::done || state->_st == phase::cancelled;
            })) {break;}
            //函数执行结束或者收到结束通知

            //开没开始,就不要开始了,直接终止
            if(state->_st == phase::pending) {
                state->_st = phase::cancelled;
                return false;
            }
            //如果已经在执行了,就执行完
            if(state->_st == phase::running) {
                state->_cv.wait(lock, [&]{
                    return state->_st == phase::done || state->_st == phase::cancelled;
                });
                break;
            }
        }
        if(state->_st == phase::cancelled) return false;
        if(state->error) std::rethrow_exception(state->error);
        return true;
    }

    //延迟执行。delay <= 0 等价于 post。返回可用 cancel_timer 取消的 id（post 路径为 0）。
    timer_id post_delayed(clock::duration delay, task task_) {
        if(!task_) return 0;
        if(delay <= clock::duration::zero()){
            post(std::move(task_));
            return 0;
        }
        timer_id id = 0;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if(!_running || !is_pumping()) return 0;
            id = _next_timer_id++;
            _timers.push(timer_item{clock::now() + delay, id, std::move(task_), clock::duration::zero()});
        }
        _cv.notify_one();
        return id;
    }

    //周期执行任务,首次在interval 之后触发
    timer_id post_periodic(clock::duration interval, task task_) {
        if(!task_ || interval <= clock::duration::zero()) return 0;
        timer_id id = 0;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if(!_running || !is_pumping()) return 0;
            id = _next_timer_id++;
            _timers.push(timer_item{clock::now()+ interval, id, std::move(task_), interval});
        }
        _cv.notify_one();
        return id;
    }

    void cancel_timer(timer_id id) {
        if(id == 0) return;
        std::lock_guard<std::mutex> lock(_mutex);
        _cancelled.insert(id);
    }

    bool is_pumping() const noexcept {
        return _pumping_depth.load(std::memory_order_acquire) > 0;
    }

    bool is_pumping_on_current_thread() const noexcept {
        return tls_current_loop == this;
    }

private:

    friend struct detail::event_loop_pump_scope;
    struct blocking_post_state {
        enum class phase {pending, running, done, cancelled};
        std::mutex _mutex;
        std::condition_variable_any _cv;
        phase _st = phase::pending; //初始为还在等待队列中
        std::exception_ptr error; //指向异常的指针,一般用来处理子线程的异常
    };

    //定时任务结构体
    struct timer_item {
        clock::time_point _when; //定时器到期时间
        timer_id _id; //定时器id
        task _task; //定时器任务
        clock::duration _interval; //定时器周期,如果为0表示这是一次性定时器,否则表示这是一个循环任务,这里记录的是循环的间隔

        bool operator>(const timer_item& o) const {
            return _when > o._when;
        }
    };

    //从时间任务队列中获得到期的任务并执行,如果这个任务是循环任务就定好下次执行的时间并将他放入待到期优先队列中
    void flush_due_timers_unlocked() {
        const auto now = clock::now();
        while(!_timers.empty() && _timers.top()._when <= now) {
            //拿到时间到期的任务
            timer_item item = _timers.top(); //拿到到期的定时任务
            _timers.pop();
            if(_cancelled.erase(item._id) > 0) {
                continue;
            }
            //如果任务是间隔任务
            if(item._interval > clock::duration::zero()) {
                task body = std::move(item._task);
                const timer_id id = item._id;
                const clock::duration interval = item._interval;
                _tasks.push([this, body = std::move(body),id, interval]()
                mutable {
                    {
                        std::lock_guard<std::mutex> lock(_mutex);
                        if(_cancelled.erase(id) > 0) //如果定时器已取消, 则跳过
                            return;
                    }
                    try {
                        body();
                    }catch(...){
                    }
                    std::lock_guard<std::mutex> lock(_mutex);
                    if(!_running)
                        return;
                    if(_cancelled.count(id) > 0) {
                        _cancelled.erase(id);
                        return;
                    }
                    _timers.push(timer_item{clock::now() + interval, id, std::move(body), interval});
                    _cv.notify_one();

                });
            } else {
                //如果是单次任务
                const timer_id id = item._id;
                task body = std::move(item._task);
                _tasks.push([this, id, body = std::move(body)]() mutable {
                    {
                        std::lock_guard<std::mutex> lock(_mutex);
                        if(_cancelled.erase(id) > 0)
                            return;
                    }
                    body();
                });
            }

        }
    }

    bool post_impl(task task_) {
        if(!task_) 
            return false;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if(!_running || !is_pumping())
                return false;
            _tasks.push(std::move(task_));
        }
        _cv.notify_one();
        return true;
    }

    

private:
    mutable std::mutex _mutex;
    std::condition_variable _cv;
    std::queue<task> _tasks; //将要执行的任务队列
    std::priority_queue<timer_item, std::vector<timer_item>, std::greater<timer_item>> _timers; //一些有定时的任务,时间到的任务将会放_task队列中
    std::unordered_set<timer_id> _cancelled; //存放已经删除定时任务

    std::uint64_t _stop_epoch = 0;

    bool _running = false; //run函数循环检测,要不要继续泵任务

    std::atomic<int> _pumping_depth = 0;
    std::stop_source _run_stop;
    timer_id _next_timer_id = 1; //定时任务id
};

inline detail::event_loop_pump_scope::event_loop_pump_scope(
    event_loop* loop
) noexcept : self(loop), prev_pumping(tls_current_loop){
    if(self) {
        self->_pumping_depth.fetch_add(1, std::memory_order_relaxed);
    tls_current_loop = self;
    }
}

inline detail::event_loop_pump_scope::~event_loop_pump_scope() {
    if(self) {
        self->_pumping_depth.fetch_sub(1, std::memory_order_release);
        self->_run_stop.request_stop();
    }
    tls_current_loop = prev_pumping; //回到记录的上次记录的循环或者nullptr(空表示父线程)
}



}


#endif