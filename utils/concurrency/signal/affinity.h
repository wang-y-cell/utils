#ifndef AFFINITY_H
#define AFFINITY_H

#include <memory>
#include <unordered_map>
#include <mutex>
#include "method_key.h"
#include "fwd.h"
#include "thread"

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



//双层hash表,第一层指向接收者对象, 第二层指向这个对象的成员函数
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
/// @param receiver_alive 接收者的生存状态,weak_ptr指向接收者对象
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


} //namespace utils

#endif