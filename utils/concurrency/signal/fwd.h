#ifndef FWD_H
#define FWD_H

#include <memory>

namespace utils {

template<class T> using sptr = std::shared_ptr<T>;
template<class T> using wptr = std::weak_ptr<T>;

class work_thread;
class event_loop;
class connection;
struct connection_state;

enum class connection_type {
	direct,          // 同步：始终在 emit 线程执行（跨线程亦然，调用方自担安全）
	queued,          // 异步：投递到连接固定的 target thread 的 event_loop
	blocking_queued, // 跨线程投递并等待目标线程执行完成（要求目标 loop 正在 run）
	automatic        // 同线程或无绑定 → Direct；跨线程有绑定 → Queued
};


inline constexpr bool unique_connection = true;
//表示当前os线程指向哪个work_thread线程对象,为nullptr表示主线程
inline thread_local work_thread* tls_current_thread = nullptr;
//表示当前os线程正在运行的event_pool对象,为nullptr表示没有事件循环
inline thread_local event_loop* tls_current_loop = nullptr;

/*
当主线程: main()运行一个事件循环,上面两个值就不同,所以要分开
*/

////返回当前os线程指向哪个work_thread线程对象,为nullptr表示主线程
inline work_thread* current_thread() noexcept {
    return tls_current_thread;
}


}

#endif
