#ifndef AFFINITY_H
#define AFFINITY_H

#include <memory>
#include <unordered_map>
#include <mutex>
#include "method_key.h"
#include "fwd.h"
#include "work_thread.h"

namespace utils {

namespace detail {

struct affinity_value {
    bool has_receiver_alive = false; //是否存在接收者
    std::weak_ptr<void> receiver_alive; //接收者的生存状态
    work_thread* target = nullptr; //目标线程
    std::weak_ptr<void> target_alive; //目标线程的生存状态
};


using method_affinity_map =  
    std::unordered_map<method_key, affinity_value, method_key_hash>;



//双层hash亲和表,第一层指向接收者对象, 第二层指向这个对象的成员函数
//亲和表的作用是,在connect可以指定成员函数运行在哪个线程,在connect时会更新亲和表
//如果connect没有指定需要运行的线程,会默认查找亲和表
using affinity_map = std::unordered_map<const void*, method_affinity_map>;


inline std::mutex& affinity_mutex() {
    static std::mutex m;
    return m;
}

//获得双重hash表
inline affinity_map& affinity_bindings() {
    static affinity_map m;
    return m;
}


/// @brief 更新亲和表,根据接收者和成员函数更新表
/// @param receiver 接收者对象
/// @param method 成员函数
/// @param target 目标线程
/// @param target_alive 目标线程的生存状态,weak_ptr指向目标线程的对象
/// @param has_receiver_alive 有没有可用的「接收者寿命」弱引用
/// @param receiver_alive 接收者对象的生存状态,weak_ptr指向接收者对象(weak_ptr<recv>(receiver))
template<class M>
void affinity_upsert(const void* receiver, M method, work_thread* t,
    std::weak_ptr<void> target_alive, bool has_receiver_alive,
    std::weak_ptr<void> receiver_alive) {
        auto& outer = affinity_bindings();
        auto& inner = outer[receiver];
        affinity_value& v = inner[make_method_key(method)];
        v.target = t;
        v.target_alive = std::move(target_alive);
        v.has_receiver_alive = has_receiver_alive;
        if(has_receiver_alive) {
            v.receiver_alive = std::move(receiver_alive);
        }else {
            v.receiver_alive.reset();
        }
    
}


}



/// @brief 查找某个 (接收者, 成员函数) 绑定的目标线程；已失效返回 nullptr
template<class M>
work_thread* find_slot_affinity(const void* receiver, M method) {
    if(!receiver) return nullptr;
    std::lock_guard<std::mutex> lock(detail::affinity_mutex());
    auto& outer = detail::affinity_bindings();
    auto it = outer.find(receiver);
    if(it == outer.end()) return nullptr;
    auto jt = it->second.find(detail::make_method_key(method));
    if(jt == it->second.end()) return nullptr;
    const detail::affinity_value& v = jt->second;
    if(!v.target) return nullptr;
    if(v.has_receiver_alive && v.receiver_alive.expired()) return nullptr;
    if(v.target_alive.expired()) return nullptr;
    return v.target;
}

template<class Recv, class M>
work_thread* find_slot_affinity(const std::shared_ptr<Recv>& receiver, M method) {
    return receiver ? find_slot_affinity(static_cast<const void*>(receiver.get()), method) : nullptr;
}

template<class Recv, class M>
work_thread* find_slot_affinity(const std::weak_ptr<Recv>& receiver, M method) {
    auto locked = receiver.lock();
    return locked ? find_slot_affinity(static_cast<const void*>(locked.get()), method) : nullptr;
}

/// @brief 绑定槽函数与目标线程（unordered_map；已存在则覆盖 target）
/// @param receiver 接收者对象裸指针
/// @param method 成员函数
/// @param target 目标线程
/// @return 连接对象
template <class method_pointer>
void bind_slot_affinity(const void *receiver, method_pointer method, work_thread *t) {
	if (!receiver || !method)
		return;
	std::weak_ptr<void> target_alive =
		t ? t->identity() : std::weak_ptr<void>{};
	std::lock_guard<std::mutex> lock(detail::affinity_mutex());
	detail::affinity_upsert(receiver, method, t, std::move(target_alive),
		false, {});
}

/// @brief 绑定槽函数与目标线程（unordered_map；已存在则覆盖 target）
/// @param receiver 接收者对象shared_ptr
/// @param method 成员函数
/// @param target 目标线程
/// @return 连接对象
template<class Recv, class method_pointer>
void bind_slot_affinity(const sptr<Recv>& receiver, method_pointer method, work_thread* target) {
    if(!receiver || !method) return;
    const void* raw = receiver.get();
    std::weak_ptr<void> life(std::static_pointer_cast<void>(sptr<Recv>(receiver)));
    std::weak_ptr<void> target_alive = target ? target->identity() : std::weak_ptr<void>{};
    std::lock_guard<std::mutex> lock(detail::affinity_mutex());
    detail::affinity_upsert(raw, method, target, std::move(target_alive), true, std::move(life));
}

    /// @brief 绑定槽函数与目标线程（unordered_map；已存在则覆盖 target）
    /// @param receiver 接收者对象弱指针引用
    /// @param method 成员函数
    /// @param target 目标线程
    /// @return 连接对象
    template <class Recv, class M>
    void bind_slot_affinity(const wptr<Recv> &receiver, M method, work_thread *t) {
    auto locked = receiver.lock();
    if (!locked)
    return;
    bind_slot_affinity(locked, method, t);
    }

/// @brief 清除某个接收者的所有槽绑定，并顺手回收已失效的条目
inline void clear_slot_affinity(const void* receiver) {
    std::lock_guard<std::mutex> lock(detail::affinity_mutex());
    auto& outer = detail::affinity_bindings();
    if(receiver) outer.erase(receiver);

    for(auto oit = outer.begin(); oit != outer.end();) {
        auto& inner = oit->second;
        for(auto mit = inner.begin(); mit != inner.end();) {
            const detail::affinity_value& v = mit->second;
            const bool dead_receiver = v.has_receiver_alive && v.receiver_alive.expired();
            const bool dead_target = v.target_alive.expired();
            if(dead_receiver || dead_target) mit = inner.erase(mit);
            else ++mit;
        }
        if(inner.empty()) oit = outer.erase(oit);
        else ++oit;
    }
}

template<class Recv>
void clear_slot_affinity(const std::shared_ptr<Recv>& receiver) {
    if(receiver) clear_slot_affinity(static_cast<const void*>(receiver.get()));
}

template<class Recv>
void clear_slot_affinity(const std::weak_ptr<Recv>& receiver) {
    if(auto locked = receiver.lock()) clear_slot_affinity(static_cast<const void*>(locked.get()));
}
} //namespace utils

#endif
