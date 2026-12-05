#ifndef UTILS_SIGNAL
#define UTILS_SIGNAL

#include "connection.h"
#include <mutex>
#include "work_thread.h"
#include "affinity.h"
#include <type_traits>

namespace utils {









template<class... Args>
class signal {
    friend struct detail::signal_connecter;

public:
    using slot = std::function<void(Args...)>;


    signal() noexcept = default;
    explicit signal(bool initially_blocked) noexcept : _blocked(initially_blocked) {}
    signal(const signal& ) = default;
    signal& operator=(const signal&) = delete;
    ~signal() {disconnect_all();}

    void block_signals(bool block) noexcept {
        _blocked.store(block, std::memory_order_release);
    }

    [[nodiscard]] bool signals_blocked() const noexcept {
        return _blocked.load(std::memory_order_acquire);
    }

    void disconnect(connection& c) {c.disconnect();}

    template<class Recv>
    void disconnect(const sptr<Recv>& receiver) {
        disconnect_receiver(static_cast<void*>(receiver.get()));
    }

    template<class Recv>
    void disconnect(const wptr<Recv>& receiver) {
        auto locked = receiver.lock();
        disconnect_receiver(static_cast<void*>(locked.get()));
    }

    void disconnect_all() {
        std::vector<std::shared_ptr<connection_state>> states;
        {
            std::lock_guard<std::mutex> lock(_ctl->mutex);
            auto cur = _ctl->load_list();
            states.reserve(cur->size());
            for(const auto& e: *cur) {
                if(e._state) states.push_back(e._state);
            }
            _ctl->store_list(std::make_shared<entry_list>());
        }
        for(auto& s: states) {
            if(!s) continue;
            if(!s->_alive.exchange(false, std::memory_order_acq_rel)) 
                continue;
            if(s->_disconnect_fn)
                s->_disconnect_fn();
        }
    }


    void emit(Args... args) const {
        if(signals_blocked()) return;

        _ctl->readers.fetch_add(1, std::memory_order_acquire);
        struct reader_guard {
            control* c;
            ~reader_guard() {
                c->readers.fetch_sub(1, std::memory_order_relaxed);
            }
        } guard{_ctl.get()};

        const entry_list* snap = _ctl->published.load(std::memory_order_acquire);
        if(!snap || snap->empty()) return;

        auto make_bound_args = [&] {
            if constexpr ((std::is_copy_constructible_v<Args> &&...)) {
                return std::make_tuple(args...);
            } else {
                return std::make_tuple(std::move(args)...);
            }
        };

        auto invoke_queued = [](const std::shared_ptr<slot>& bound_slot, auto&& bound_args, const std::weak_ptr<void>& weak) {
            auto gate = weak.lock();
            if(!gate) return;
            std::apply(*bound_slot, std::move(bound_args));
        };

        work_thread* const self_thread = current_thread();
        for(const auto& e: *snap) {
            if(!e._state || !e._slot || !e._state->_alive.load(std::memory_order_acquire))
                continue;

            {
                auto gate = e._receiver_alive.lock();
                if(!gate) continue;
            }

            if(e._type == connection_type::direct) {
                (*e._slot)(args...);
                continue;
            }

            work_thread* target = nullptr;
            if(e._target && e._target_alive.lock())
                target = e._target;

            const bool same_thread = (target != nullptr && target == self_thread);

            auto post_task = [&]() {
                (void)target->post(
                    [bound_slot = e._slot, bound_args = make_bound_args(),
                    weak = e._receiver_alive,
                    invoke_queued]() mutable {
                        invoke_queued(bound_slot, std::move(bound_args), weak);
                    });
            };

            auto post_block_queue_task = [&]() {
                (void)target->post_blocking(
					[bound_slot = e._slot, bound_args = make_bound_args(),
						weak = e._receiver_alive,
						invoke_queued]() mutable {
						invoke_queued(bound_slot, std::move(bound_args), weak);
					});
            };

            if(e._type == connection_type::automatic) {
                if(!target || same_thread) {
                    (*e._slot)(args...);
                    continue;
                }
                if(!target) continue;
                post_task();
                continue;
            }

            if(e._type == connection_type::queued) {
                if(!target) continue;
                post_task();
                continue; 
            }

            if(e._type == connection_type::blocking_queued) {
                if(!target) continue;
                if(same_thread) {
                    (*e._slot)(args...);
                    continue;
                }

                if(!target) continue;
                if(target && !target->is_running()) continue;
                post_block_queue_task();
            }
        }
    }

    void operator()(Args... args) const { emit(std::move(args)...);}
private:

    //指定线程的connect,指定线程会修改亲和表,表示当前对象当前成员函数所在的线程
    template<class Recv, class method_pointer>
    requires std::is_member_function_pointer_v<method_pointer>
    connection connect(
        const sptr<Recv>& receiver, 
        method_pointer method, 
        work_thread* target,
        connection_type type = connection_type::automatic,
        bool unique = false
    ) {
        return connect_pmf_shared(receiver, method, target, type, unique, true);
    }


    template<class Recv, class method_pointer>
        requires std::is_member_function_pointer_v<method_pointer>
    connection connect(
        const sptr<Recv>& receiver, 
        method_pointer method,
        connection_type type = connection_type::automatic,
        bool unique = false     
    ) {
        work_thread* target = find_slot_affinity(receiver, method);
        return connect_pmf_shared(receiver, method, target, type, unique, false);
    }

    // lambda 指定work_thread
    template<class Recv, class function, std::enable_if_t<
        std::is_invocable_v<std::decay_t<function> &, const Args&...> &&
        !std::is_member_function_pointer_v<std::decay_t<function>>,int> = 0>
        connection connect(
            const sptr<Recv>& receiver,
            function&& func, 
            work_thread* target,
            connection_type type = connection_type::automatic,
            bool unique = false
        ) {
            (void)unique;
            if(!receiver) return {};
            Recv* raw = receiver.get();
            wptr<Recv> weak = receiver;
            std::weak_ptr<void> life(
                std::static_pointer_cast<void>(sptr<Recv>(receiver))
            );
            return add_connection(raw, std::move(life), target, 
                [weak, fn = std::decay_t<function>(std::forward<function>(func))](
                    const Args&... args
                ) mutable {
                    auto locked = weak.lock();
                    if(!locked) return ;
                    (void)fn(args...);
                },type, false, slot_key{});
        }

    //lambda不指定线程
    template<class Recv, class function,
        std::enable_if_t<
            std::is_invocable_v<std::decay_t<function>&, const Args&...> &&
                !std::is_member_function_pointer_v<std::decay_t<function>>,
                int> =0>
    connection connect(
        const sptr<Recv>& receiver, function&& func,
        connection_type type = connection_type::automatic,
        bool unique = false) {
            return connect(receiver, std::forward<function>(func), nullptr, type, unique);
        }

    
    template <typename Recv, typename Method>
		requires std::is_member_function_pointer_v<Method>
	connection connect(const wptr<Recv> &receiver, Method method, work_thread *target,
		connection_type type = connection_type::automatic, bool unique = false) {
		auto locked = receiver.lock();
		return connect(locked, method, target, type, unique);
	}

	template <typename Recv, typename method_pointer>
		requires std::is_member_function_pointer_v<method_pointer>
	connection connect(const wptr<Recv> &receiver, method_pointer method,
		connection_type type = connection_type::automatic, bool unique = false) {
		auto locked = receiver.lock();
		return connect(locked, method, type, unique);
	}

    template<class Recv, class function, 
        std::enable_if_t<std::is_invocable_v<std::decay_t<function>&, const Args&...> &&
            !std::is_member_function_pointer_v<std::decay_t<function>>,int> = 0>
    connection connect(
        const wptr<Recv>& receiver, function&& func, work_thread* target,
        connection_type type = connection_type::automatic,
        bool unique = false
    ) {
        auto locked = receiver.lock();
        return connect(locked, std::forward<function>(func), target, type, unique);
    }

    template<class Recv, class function, std::enable_if_t<
        std::is_invocable_v<std::decay_t<function>&, const Args&...> && 
            !std::is_member_function_pointer_v<std::decay_t<function>>,
        int> = 0>
    connection connect(
        const wptr<Recv>& receiver, function&& func,
        connection_type type = connection_type::automatic,
        bool unique = false
    ) {
        auto locked = receiver.lock();
        return connect(locked, std::forward<function>(func), type, unique);
    }

    void disconnect_receiver(void* receiver) {
        if(!receiver) return;
        std::vector<std::shared_ptr<connection_state>> state;
        {
            std::lock_guard<std::mutex> lock(_ctl->mutex);
            auto cur = _ctl->load_list();
            auto draft = std::make_shared<entry_list>();
            draft->reserve(cur->size());
            for(const auto& e: *cur)  {
                if(e._receiver == receiver) {
                    if(e._state && e._state->_alive.exchange(false,std::memory_order_acq_rel)) {
                        state.push_back(e._state);
                    }
                }
                draft->push_back(e);
            }
            _ctl->store_list(std::move(draft));
        }
        for(auto& s: state) {
            if(s && s->_disconnect_fn)
                s->_disconnect_fn();
        }
    }


    /// @brief 连接成员函数,将成员函数绑定到信号上,并返回一个连接对象
	/// @param receiver 接收者对象
	/// @param method 成员函数
	/// @param target 目标线程
	/// @param type 连接类型
	/// @param unique 是否唯一
	/// @param bind_affinity 是否绑定亲和表,不绑定表示先查看亲和表,没有找到再emit线程运行
	/// @return 连接对象
    template<class Recv, class method_pointer>
    connection connect_pmf_shared(
        const sptr<Recv>& receiver, 
        method_pointer method, 
        work_thread* target,
        connection_type type,
        bool unique,
        bool bind_affinity
    ) {
        if(!receiver || !method) return {};
        Recv* raw = receiver.get(); //获得接收者对象原指针
        if(bind_affinity && target) bind_slot_affinity(receiver, method, target);
        wptr<Recv> weak = receiver;
        std::weak_ptr<void> life(std::static_pointer_cast<void>(sptr<Recv>(receiver)));
        return add_connection(raw, life, target, [weak, method](const Args&...args){
            auto locked = weak.lock();
            if(!locked) return;
            (void)((*locked).*method)(args...);
        },type, unique, make_pmf_key(raw, method));
    }


private:

    struct slot_key {
        void* receiver = nullptr; //接收者对象
        const void* pmf_type = nullptr; //识别成员对象的唯一内存地址
        std::shared_ptr<void> pmf; //指向成员函数指针
        bool (*equal)(const void*, const void*) = nullptr; //判断是否是同一个成员函数的函数指针

        bool matches(const slot_key& other) const noexcept {
            if(receiver != other.receiver || !equal || !other.equal)
                return false;
            if(pmf_type != other.pmf_type || !pmf || !other.pmf)
                return false;
            return equal(pmf.get(), other.pmf.get());
        }
    };

    //连接项,保存连接的详细信息,包括这个连接的接收者,槽函数,存活状态,目标线程等,连接方式
    struct entry {
        std::shared_ptr<connection_state> _state;
        void* _receiver = nullptr;
        std::weak_ptr<void> _receiver_alive;
        work_thread* _target = nullptr;
        std::weak_ptr<void> _target_alive;
        std::shared_ptr<slot> _slot;
        connection_type _type = connection_type::automatic;
        slot_key _key;
    };


    using entry_list = std::vector<entry>;


    struct control {
        mutable std::mutex mutex;
        std::atomic<const entry_list*> published{nullptr};
        std::shared_ptr<const entry_list> current;
        std::vector<std::shared_ptr<const entry_list>> graveyard; //垃圾列表,保存已废弃的连接项列表
        std::atomic<std::uint32_t> readers{0}; //读者计数, 用来管理连接 项列表的并发访问,emit时加1
        std::uint64_t next_id = 1;

        control() {
            current = std::make_shared<const entry_list>();
            published.store(current.get(), std::memory_order_release);
        }

        std::shared_ptr<const entry_list> load_list() const {
            return current;
        }

        void store_list(std::shared_ptr<entry_list> draft) {
            std::shared_ptr<const entry_list> next(std::move(draft));
            const entry_list* raw = next.get();
            auto old = std::move(current);
            current = std::move(next);
            published.store(raw, std::memory_order_relaxed);
            if(old) {
                if(readers.load(std::memory_order_acquire) == 0) {
                    old.reset();
                }else {
                    graveyard.push_back(std::move(old));
                }
            }
            if(readers.load(std::memory_order_acquire) == 0 && !graveyard.empty()) {
                graveyard.clear();
            }
        }

    };

    template<class method_pointer>
    static slot_key make_pmf_key(void* receiver, method_pointer method) {
        slot_key key;
        key.receiver = receiver;
        key.pmf_type = detail::type_id_of<method_pointer>();
        key.pmf = std::make_shared<method_pointer>(method);
        key.equal = [](const void* a, const void* b) {
            return *static_cast<const method_pointer*>(a) == *static_cast<const method_pointer*>(b);
        };
        return key;
    }

    connection add_connection(void* receiver, std::weak_ptr<void> lifetime, work_thread* target, slot slot_, connection_type type, bool unique, slot_key key) {
        if(!lifetime.lock())  return {};

        auto state = std::make_shared<connection_state>();
        std::uint64_t id = 0;
        {
            std::lock_guard<std::mutex> lock(_ctl->mutex);
            auto cur = _ctl->load_list();
            //如果当前添加连接的属性时unique时,就是如果存在相同的连接就不重复连接
            if(unique && key.equal) {
                for(const auto& e: *cur) {
                    if(e._state && e._state->_alive.load(std::memory_order_acquire) && e._key.matches(key)) {
                        return {};
                    }
                }
            }
            id = _ctl->next_id++;
            state->_id = id;
            std::weak_ptr<control> wctl = _ctl;
            state->_disconnect_fn = [wctl, id]() {
                if(auto ctl = wctl.lock()) {
                    std::lock_guard<std::mutex> lock(ctl->mutex);
                    auto cur = ctl->load_list();
                    auto draft = std::make_shared<entry_list>();
                    draft->reserve(cur->size());
                    for(const auto& e: *cur) {
                        if(e._state && e._state->_id == id)
                            continue;
                        draft->push_back(e);
                    }
                    ctl->store_list(std::move(draft));
                }
            };

            auto draft = std::make_shared<entry_list>(*cur);
            entry e;
            e._state = state;
            e._receiver = receiver;
            e._receiver_alive = std::move(lifetime);
            e._target = target;
            if(target)
                e._target_alive = target->identity();
            e._slot = std::make_shared<slot>(std::move(slot_));
            e._type = type;
            e._key = std::move(key);
            draft->push_back(std::move(e));
            _ctl->store_list(std::move(draft));
        }
        return connection{std::move(state)};
    }
private:
    std::shared_ptr<control> _ctl = std::make_shared<control>();
    std::atomic<bool> _blocked{false};
};



/// @brief 连接信号和槽函数；槽可以是任意成员函数（返回类型不限，含 noexcept / const）
template <typename... Args, typename Recv, typename Method>
	requires std::is_member_function_pointer_v<Method>
connection connect(signal<Args...> &signal_, const sptr<Recv> &receiver,
	Method method, work_thread *target,
	connection_type type = connection_type::automatic, bool unique = false) {
	return detail::signal_connecter::connect(signal_, receiver, method, target,
		type, unique);
}
template <typename... Args, typename Recv, typename Method>
	requires std::is_member_function_pointer_v<Method>
connection connect(signal<Args...> &signal_, const sptr<Recv> &receiver,
	Method method, connection_type type = connection_type::automatic,
	bool unique = false) {
	return detail::signal_connecter::connect(signal_, receiver, method, type,
		unique);
}
template <typename... Args, typename Recv, typename Method>
	requires std::is_member_function_pointer_v<Method>
connection connect(signal<Args...> &signal_, const wptr<Recv> &receiver,
	Method method, work_thread *target,
	connection_type type = connection_type::automatic, bool unique = false) {
	return detail::signal_connecter::connect(signal_, receiver, method, target,
		type, unique);
}
template <typename... Args, typename Recv, typename Method>
	requires std::is_member_function_pointer_v<Method>
connection connect(signal<Args...> &signal_, const wptr<Recv> &receiver,
	Method method, connection_type type = connection_type::automatic,
	bool unique = false) {
	return detail::signal_connecter::connect(signal_, receiver, method, type,
		unique);
}

template <typename... Args, typename Recv, typename F,
	std::enable_if_t<
		std::is_invocable_v<std::decay_t<F> &, const Args &...> &&
			!std::is_member_function_pointer_v<std::decay_t<F>>,
		int> = 0>
connection connect(signal<Args...> &signal_, const sptr<Recv> &receiver,
	F &&func, work_thread *target, connection_type type = connection_type::automatic,
	bool unique = false) {
	return detail::signal_connecter::connect(signal_, receiver,
		std::forward<F>(func), target, type, unique);
}
template <typename... Args, typename Recv, typename F,
	std::enable_if_t<
		std::is_invocable_v<std::decay_t<F> &, const Args &...> &&
			!std::is_member_function_pointer_v<std::decay_t<F>>,
		int> = 0>
connection connect(signal<Args...> &signal_, const sptr<Recv> &receiver,
	F &&func, connection_type type = connection_type::automatic,
	bool unique = false) {
	return detail::signal_connecter::connect(signal_, receiver,
		std::forward<F>(func), type, unique);
}
template <typename... Args, typename Recv, typename F,
	std::enable_if_t<
		std::is_invocable_v<std::decay_t<F> &, const Args &...> &&
			!std::is_member_function_pointer_v<std::decay_t<F>>,
		int> = 0>
connection connect(signal<Args...> &signal_, const wptr<Recv> &receiver,
	F &&func, work_thread *target, connection_type type = connection_type::automatic,
	bool unique = false) {
	return detail::signal_connecter::connect(signal_, receiver,
		std::forward<F>(func), target, type, unique);
}
template <typename... Args, typename Recv, typename F,
	std::enable_if_t<
		std::is_invocable_v<std::decay_t<F> &, const Args &...> &&
			!std::is_member_function_pointer_v<std::decay_t<F>>,
		int> = 0>
connection connect(signal<Args...> &signal_, const wptr<Recv> &receiver,
	F &&func, connection_type type = connection_type::automatic,
	bool unique = false) {
	return detail::signal_connecter::connect(signal_, receiver,
		std::forward<F>(func), type, unique);
}


}

#endif
