#ifndef METHOD_KEY_H
#define METHOD_KEY_H

#include <array>
#include <cstring>
#include <type_traits>


namespace utils {

namespace detail {


//M作为类型(int,string等)标签,作用是为每个不同的类型生成不同的内存标识
template<class M>
struct type_token {
    static constexpr char id = 0;
};

//获得这个类型生成的唯一的char类型地址
template<class M>
inline const void* type_id_of() noexcept {
    //type_token<int>::id 是一个全局唯一的 char 变量
    //type_token<double>::id 是另一个全局唯一的 char 变量
    //即使它们都是 char 类型，且值都是 0，但它们在内存中的地址绝对不同。
    return &type_token<M>::id;
}

struct method_key {
    const void* type = nullptr; //类型令牌,用作hash值,不同类型的不同,int,string的都不相同,使用type_id_of生成
    std::array<unsigned char,32> bytes{}; //成员函数指针字节,一般成员函数的指针大小不是8字节,而是根据操作系统和编译器ABI决定的,一般不会超过16字节
    std::uint8_t size = 0; //地址原始字节的长度

    bool operator==(const method_key& o) const {
        return type == o.type && size == o.size &&
            std::memcmp(bytes.data(), o.bytes.data(), o.size) == 0;
    }
};

struct method_key_hash {
    std::size_t operator()(const method_key& k) const noexcept {
        ////以类型令牌地址为哈希基准
        std::size_t h = std::hash<const void*>{}(k.type);
        for(std::uint8_t i = 0; i < k.size; i++) {
            h ^= static_cast<std::size_t>(k.bytes[i]) + 0x9e3779b9u + (h << 6) + (h >> 2);
        }
        return h;
    }
};


/// @brief 将成员函数转换成method_key,用于亲和表的查找
template <class M>
method_key make_method_key(M method) {
    //在编译期间检查M是否是非静态成员函数指针
    static_assert(std::is_member_function_pointer_v<M>);
    static_assert(sizeof(M) <= 32); //不得超过32字节,因为bytes我设定为32大小
    //成员函数指针的大小根据操作系统和编译器不同而不同,一般不会超过16字节,32字节足够 

    method_key k;
    k.type = type_id_of<M>();
    std::memcpy(k.bytes.data(), &method, sizeof(M));
    k.size = static_cast<std::uint8_t>(sizeof(M));
    return k;
}



} //namespace detail


}



#endif