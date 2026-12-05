#ifndef UTILS_INVOKE_H
#define UTILS_INVOKE_H

#include <functional>
#include <memory>
#include <system_error>
#include <tuple>
#include <type_traits>
#include <utility>

#include "../../reliability/expected.h"
#include "affinity.h"
#include "fwd.h"
#include "work_thread.h"

namespace utils {

namespace detail {

/// 一次 invoke 的投递方式
struct invoke_route {
    bool use_direct = false;   // 直接在当前线程调用
    bool use_blocking = false; // 投递到目标线程并等待结果
    std::errc error = std::errc{};
    bool failed() const noexcept { return error != std::errc{}; }
};

/// 决定这次 invoke 怎么走：queued 拿到不到结果 → operation_in_progress
inline invoke_route resolve_invoke_route(work_thread *target, connection_type type) {
    invoke_route r;
    const bool same_thread = (target != nullptr && target == current_thread());

    if (type == connection_type::queued) {
        if (!target) {
            r.error = std::errc::operation_not_permitted;
            return r;
        }
        // 异步投递拿不到同步返回值
        r.error = std::errc::operation_in_progress;
        return r;
    }

    if (type == connection_type::blocking_queued) {
        if (!target) {
            r.error = std::errc::operation_not_permitted;
            return r;
        }
        if (same_thread) {
            r.use_direct = true;   // 自己线程上阻塞自己会死锁 → 直接调
        } else {
            r.use_blocking = true;
        }
        return r;
    }

    if (type == connection_type::direct) {
        r.use_direct = true;
        return r;
    }

    // automatic：无绑定或同线程 → Direct；跨线程 → 异步，取不到结果
    if (!target || same_thread) {
        r.use_direct = true;
    } else {
        r.error = std::errc::operation_in_progress;
    }
    return r;
}

/// 成员函数槽的 invoke 实现
template <class Recv, class Method, class... Args>
result<std::invoke_result_t<Method, Recv &, Args...>>
invoke_slot(const sptr<Recv> &receiver, Method method, work_thread *target,
            connection_type type, Args &&...args) {
    using R = std::invoke_result_t<Method, Recv &, Args...>;
    if (!receiver || !method) {
        return err(std::errc::invalid_argument);
    }

    const invoke_route route = resolve_invoke_route(target, type);
    if (route.failed()) {
        return err(route.error);
    }

    const wptr<Recv> weak = receiver;
    auto call = [&]() -> result<R> {
        auto locked = weak.lock();
        if (!locked) {
            return err(std::errc::owner_dead);
        }
        if constexpr (std::is_void_v<R>) {
            ((*locked).*method)(std::forward<Args>(args)...);
            return {};
        } else {
            return ((*locked).*method)(std::forward<Args>(args)...);
        }
    };

    if (route.use_direct) {
        return call();
    }
    if (!route.use_blocking || !target) {
        return err(std::errc::operation_not_permitted);
    }

    auto out = std::make_shared<result<R>>(err(std::errc::operation_canceled));
    std::tuple<std::decay_t<Args>...> bound_args{std::forward<Args>(args)...};
    const bool posted = target->post_blocking(
        [weak, method, bound_args = std::move(bound_args), out]() mutable {
            auto locked = weak.lock();
            if (!locked) {
                *out = err(std::errc::owner_dead);
                return;
            }
            if constexpr (std::is_void_v<R>) {
                std::apply(
                    [&](auto &&...a) {
                        ((*locked).*method)(std::forward<decltype(a)>(a)...);
                    },
                    std::move(bound_args));
                *out = result<R>{};
            } else {
                *out = std::apply(
                    [&](auto &&...a) {
                        return ((*locked).*method)(std::forward<decltype(a)>(a)...);
                    },
                    std::move(bound_args));
            }
        });

    if (!posted) {
        return err(std::errc::operation_not_permitted);
    }
    return std::move(*out);
}

template <class F, class... Args>
using invoke_callable_result_t =
    std::decay_t<std::invoke_result_t<std::decay_t<F> &, Args...>>;

/// 任意可调用对象的 invoke 实现
template <class F, class... Args>
result<invoke_callable_result_t<F, Args...>>
invoke_callable(work_thread *target, connection_type type, F &&fn, Args &&...args) {
    using R = invoke_callable_result_t<F, Args...>;
    const invoke_route route = resolve_invoke_route(target, type);
    if (route.failed()) {
        return err(route.error);
    }

    auto fn_store = std::decay_t<F>(std::forward<F>(fn));

    auto call = [&]() -> result<R> {
        if constexpr (std::is_void_v<R>) {
            std::invoke(fn_store, std::forward<Args>(args)...);
            return {};
        } else {
            return std::invoke(fn_store, std::forward<Args>(args)...);
        }
    };

    if (route.use_direct) {
        return call();
    }
    if (!route.use_blocking || !target) {
        return err(std::errc::operation_not_permitted);
    }

    auto out = std::make_shared<result<R>>(err(std::errc::operation_canceled));
    std::tuple<std::decay_t<Args>...> bound_args{std::forward<Args>(args)...};
    const bool posted = target->post_blocking(
        [fn_store = std::move(fn_store), bound_args = std::move(bound_args), out]() mutable {
            if constexpr (std::is_void_v<R>) {
                std::apply(
                    [&](auto &&...a) {
                        std::invoke(fn_store, std::forward<decltype(a)>(a)...);
                    },
                    std::move(bound_args));
                *out = result<R>{};
            } else {
                *out = std::apply(
                    [&](auto &&...a) {
                        return std::invoke(fn_store, std::forward<decltype(a)>(a)...);
                    },
                    std::move(bound_args));
            }
        });

    if (!posted) {
        return err(std::errc::operation_not_permitted);
    }
    return std::move(*out);
}

} // namespace detail

// ===========================================================================
// 成员槽 invoke：返回类型由 invoke_result_t 推导
// ===========================================================================

template <class Recv, class Method, class... SlotArgs>
    requires std::is_member_function_pointer_v<Method>
auto invoke(const sptr<Recv> &receiver, Method method, work_thread *target,
            connection_type type, SlotArgs &&...args)
    -> result<std::invoke_result_t<Method, Recv &, SlotArgs...>> {
    return detail::invoke_slot(receiver, method, target, type,
                               std::forward<SlotArgs>(args)...);
}

template <class Recv, class Method, class... SlotArgs>
    requires std::is_member_function_pointer_v<Method>
auto invoke(const sptr<Recv> &receiver, Method method, connection_type type,
            SlotArgs &&...args)
    -> result<std::invoke_result_t<Method, Recv &, SlotArgs...>> {
    return invoke(receiver, method, find_slot_affinity(receiver, method), type,
                  std::forward<SlotArgs>(args)...);
}

template <class Recv, class Method, class... SlotArgs>
    requires std::is_member_function_pointer_v<Method>
auto invoke(const sptr<Recv> &receiver, Method method, SlotArgs &&...args)
    -> result<std::invoke_result_t<Method, Recv &, SlotArgs...>> {
    return invoke(receiver, method, connection_type::automatic,
                  std::forward<SlotArgs>(args)...);
}

template <class Recv, class Method, class... SlotArgs>
    requires std::is_member_function_pointer_v<Method>
auto invoke(const wptr<Recv> &receiver, Method method, work_thread *target,
            connection_type type, SlotArgs &&...args)
    -> result<std::invoke_result_t<Method, Recv &, SlotArgs...>> {
    auto locked = receiver.lock();
    if (!locked) {
        return err(std::errc::owner_dead);
    }
    return invoke(locked, method, target, type, std::forward<SlotArgs>(args)...);
}

template <class Recv, class Method, class... SlotArgs>
    requires std::is_member_function_pointer_v<Method>
auto invoke(const wptr<Recv> &receiver, Method method, connection_type type,
            SlotArgs &&...args)
    -> result<std::invoke_result_t<Method, Recv &, SlotArgs...>> {
    auto locked = receiver.lock();
    if (!locked) {
        return err(std::errc::owner_dead);
    }
    return invoke(locked, method, type, std::forward<SlotArgs>(args)...);
}

template <class Recv, class Method, class... SlotArgs>
    requires std::is_member_function_pointer_v<Method>
auto invoke(const wptr<Recv> &receiver, Method method, SlotArgs &&...args)
    -> result<std::invoke_result_t<Method, Recv &, SlotArgs...>> {
    auto locked = receiver.lock();
    if (!locked) {
        return err(std::errc::owner_dead);
    }
    return invoke(locked, method, std::forward<SlotArgs>(args)...);
}

// ===========================================================================
// 可调用对象 invoke
// ===========================================================================

/**
 * @brief 在显式 thread 上调用可调用对象并取回返回值
 * @note queued / 跨线程 automatic 无法同步取值 → operation_in_progress
 */
template <class F, class... Args,
          std::enable_if_t<std::is_invocable_v<std::decay_t<F> &, Args...> &&
                               !std::is_member_pointer_v<std::decay_t<F>>,
                           int> = 0>
auto invoke(work_thread *target, connection_type type, F &&fn, Args &&...args)
    -> result<detail::invoke_callable_result_t<F, Args...>> {
    return detail::invoke_callable(target, type, std::forward<F>(fn),
                                   std::forward<Args>(args)...);
}

/// 把无返回值任务投递到显式 thread（fire-and-forget）
inline void invoke(work_thread *target, std::function<void()> fn,
                   connection_type type = connection_type::automatic) {
    if (!fn) {
        return;
    }

    const detail::invoke_route route = detail::resolve_invoke_route(target, type);
    if (route.use_direct) {
        fn();
        return;
    }
    if (!target) {
        return;
    }
    if (route.use_blocking) {
        (void)target->post_blocking(std::move(fn));
    } else if (type == connection_type::queued ||
               type == connection_type::automatic) {
        (void)target->post(std::move(fn));
    }
}

} // namespace utils

#endif
